// ============================================================================
// group.cpp —— 三大群体中间层实现（下行 2 字段 GroupOrder + 上行 O(1) 压缩摘要）
// ============================================================================
#include "group.h"

#include <algorithm>
#include <array>
#include <cstddef>

#include "decision.h"
#include "fingerprint.h"

namespace tk {
namespace {

using FitRow = std::array<double, kResidentStateCount>;

static_assert(static_cast<int>(ResidentState::Idle) == 0, "fit 表列顺序：Idle");
static_assert(static_cast<int>(ResidentState::Work) == 1, "fit 表列顺序：Work");
static_assert(static_cast<int>(ResidentState::Return) == 2, "fit 表列顺序：Return");
static_assert(static_cast<int>(ResidentState::Rest) == 3, "fit 表列顺序：Rest");
static_assert(static_cast<int>(GroupTask::Standby) == 0, "fit 表行顺序：Standby");
static_assert(static_cast<int>(GroupTask::Harvest) == 1, "fit 表行顺序：Harvest");
static_assert(static_cast<int>(GroupTask::Hunt) == 2, "fit 表行顺序：Hunt");
static_assert(static_cast<int>(GroupTask::Mine) == 3, "fit 表行顺序：Mine");
static_assert(static_cast<int>(GroupTask::Build) == 4, "fit 表行顺序：Build");
static_assert(static_cast<int>(GroupTask::Farm) == 5, "fit 表行顺序：Farm");
static_assert(static_cast<int>(GroupTask::Defend) == 6, "fit 表行顺序：Defend");

// 行 = GroupTask(Standby, Harvest, Hunt, Mine, Build, Farm, Defend)；列 = Idle, Work, Return, Rest。
constexpr std::array<FitRow, 7> kFitTable = {{
    /* Standby */ FitRow{0.70, 0.00, 1.00, 0.40},
    /* Harvest */ FitRow{0.20, 0.85, 1.00, 0.00},
    /* Hunt    */ FitRow{0.20, 0.85, 1.00, 0.00},
    /* Mine    */ FitRow{0.20, 0.85, 1.00, 0.00},
    /* Build   */ FitRow{0.20, 0.85, 1.00, 0.00},
    /* Farm    */ FitRow{0.20, 0.85, 1.00, 0.00},
    /* Defend  */ FitRow{0.20, 0.85, 1.00, 0.00},
}};

std::size_t taskIndex(GroupTask task) { return static_cast<std::size_t>(task); }
std::size_t stateIndex(ResidentState state) { return static_cast<std::size_t>(state); }

int pressureFor(const KingdomDirective& directive, GroupTask duty) {
    switch (duty) {
        case GroupTask::Harvest: return directive.woodPressure;
        case GroupTask::Hunt: return directive.foodPressure;
        case GroupTask::Mine: return directive.ironPressure;
        case GroupTask::Build: return directive.buildPressure;
        case GroupTask::Farm: return directive.farmPressure;
        case GroupTask::Defend: return directive.defensePressure;
        case GroupTask::Standby: break;
    }
    return 0;
}

GroupSummary summarizeMap(const std::map<std::uint64_t, MemberReport>& reports,
                          const KingdomConfig& kcfg, const ResidentConfig& rcfg) {
    GroupSummary out;
    out.headcount = static_cast<int>(reports.size());
    if (reports.empty()) {
        out.avgSatietyPct = 100;
        return out;
    }
    const long long baseMeatRestore = std::max(1, rcfg.meatSatietyRestore);
    const long long hunterMeatRestore =
        baseMeatRestore * std::max(1, rcfg.hunterMeatSatietyMultiplier);
    long long pctSum = 0;
    for (const auto& entry : reports) {
        const MemberReport& r = entry.second;
        if (r.isStarving()) ++out.starvingCount;
        if (r.isWeakened()) ++out.weakenedCount;
        if (r.homeless) ++out.homelessCount;
        if (r.isStarving() || r.homeless) ++out.dyingCount;
        if (r.reassignable) ++out.reassignableCount;
        if (r.satiety <= kcfg.hungerReportThreshold) {
            ++out.hungryCount;
            const long long gap = std::max(1, kcfg.hungerTargetSatiety - r.satiety);
            out.foodNeedSatiety += static_cast<int>(gap);
            const long long restore =
                (r.specialty == WorkSpecialty::Hunter) ? hunterMeatRestore : baseMeatRestore;
            out.foodNeedMeatBlocks += static_cast<int>((gap + restore - 1) / restore);
        }
        const int maxSat = std::max(1, r.maxSatiety);
        const int clampedSat = std::clamp(r.satiety, 0, maxSat);
        pctSum += static_cast<long long>(clampedSat) * 100LL / maxSat;
    }
    out.avgSatietyPct = static_cast<int>(pctSum / out.headcount);
    return out;
}

void mixReportMap(Fingerprint& fp, const std::map<std::uint64_t, MemberReport>& reports) {
    fp.mix(static_cast<std::uint64_t>(reports.size()));
    for (const auto& entry : reports) {
        const MemberReport& r = entry.second;
        fp.mix(r.id);
        fp.mix(static_cast<int>(r.group));
        fp.mix(static_cast<int>(r.specialty));
        fp.mix(r.satiety);
        fp.mix(r.maxSatiety);
        fp.mix(static_cast<int>(r.condition));
        fp.mix(r.homeless ? 1 : 0);
        fp.mix(r.reassignable ? 1 : 0);
    }
}

}  // namespace

const char* groupTaskName(GroupTask task) {
    switch (task) {
        case GroupTask::Standby: return "Standby [待命]";
        case GroupTask::Harvest: return "Harvest [伐木]";
        case GroupTask::Hunt: return "Hunt [狩猎]";
        case GroupTask::Mine: return "Mine [采矿]";
        case GroupTask::Build: return "Build [建造]";
        case GroupTask::Farm: return "Farm [农耕]";
        case GroupTask::Defend: return "Defend [防御]";
    }
    return "?";
}

double GroupOrder::fit(ResidentState state) const {
    const std::size_t row = taskIndex(task);
    const std::size_t col = stateIndex(state);
    if (row >= kFitTable.size() || col >= kResidentStateCount) return 0.0;
    return kFitTable[row][col];
}

void KingdomGroup::reset() {
    civilianReports_.clear();
    workerReports_.clear();
    soldierReports_.clear();
}

void KingdomGroup::receiveMemberReport(const MemberReport& report) {
    // 若成员跨群体转职/撤回，先清除其他群体的旧记录，保证每个 id 全局只属于一个群体。
    if (report.group != GroupKind::Civilian) civilianReports_.erase(report.id);
    if (report.group != GroupKind::Worker) workerReports_.erase(report.id);
    if (report.group != GroupKind::Soldier) soldierReports_.erase(report.id);

    switch (report.group) {
        case GroupKind::Civilian: civilianReports_[report.id] = report; break;
        case GroupKind::Worker: workerReports_[report.id] = report; break;
        case GroupKind::Soldier: soldierReports_[report.id] = report; break;
    }
}

void KingdomGroup::onMemberDied(std::uint64_t id) {
    civilianReports_.erase(id);
    workerReports_.erase(id);
    soldierReports_.erase(id);
}

ThreeGroupSummaries KingdomGroup::summarize(const KingdomConfig& kcfg,
                                            const ResidentConfig& rcfg) const {
    ThreeGroupSummaries out;
    out.civilians.base = summarizeMap(civilianReports_, kcfg, rcfg);
    out.workers.base = summarizeMap(workerReports_, kcfg, rcfg);
    for (const auto& entry : workerReports_) {
        const MemberReport& r = entry.second;
        const int slot = workerSpecialtySlot(r.specialty);
        if (slot >= 0 && slot < kWorkerSpecialtyCount) {
            ++out.workers.roleCounts[static_cast<std::size_t>(slot)];
            if (r.reassignable) {
                ++out.workers.reassignableByRole[static_cast<std::size_t>(slot)];
            }
        }
    }
    out.soldiers.base = summarizeMap(soldierReports_, kcfg, rcfg);
    for (const auto& entry : soldierReports_) {
        const MemberReport& r = entry.second;
        if (r.condition == ResidentCondition::Healthy && !r.homeless) {
            ++out.soldiers.readyCount;
        }
    }
    return out;
}

GroupOrder KingdomGroup::buildOrder(const KingdomDirective& directive, const GroupConfig& cfg,
                                    GroupTask duty) const {
    GroupOrder order;
    if (duty == GroupTask::Standby) {
        order.task = GroupTask::Standby;
        order.weight = 1.0;
        return order;
    }
    const int pressure = std::clamp(pressureFor(directive, duty), 0, 100);
    if (pressure > 0 && pressure >= cfg.harvestPressureThreshold) {
        order.task = duty;
        order.weight = clamp01(static_cast<double>(pressure) / 100.0);
    } else {
        order.task = GroupTask::Standby;
        order.weight = 1.0;
    }
    return order;
}

const MemberReport* KingdomGroup::lastReportOf(std::uint64_t id) const {
    if (const auto it = civilianReports_.find(id); it != civilianReports_.end()) return &it->second;
    if (const auto it = workerReports_.find(id); it != workerReports_.end()) return &it->second;
    if (const auto it = soldierReports_.find(id); it != soldierReports_.end()) return &it->second;
    return nullptr;
}

std::size_t KingdomGroup::reportCount() const {
    return civilianReports_.size() + workerReports_.size() + soldierReports_.size();
}

void KingdomGroup::mixInto(Fingerprint& fp) const {
    mixReportMap(fp, civilianReports_);
    mixReportMap(fp, workerReports_);
    mixReportMap(fp, soldierReports_);
}

}  // namespace tk
