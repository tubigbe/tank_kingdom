// ============================================================================
// kingdom.cpp —— 三类资源目标/缺口比例压力、10x10 据点与 v4 自主饥饿肉压
// ============================================================================
#include "kingdom.h"

#include <algorithm>

#include "fingerprint.h"

namespace tk {
namespace {

int clampedBatch(int configured) { return std::max(1, configured); }

}  // namespace

std::size_t Kingdom::slotOf(CarryResource resource) {
    switch (resource) {
        case CarryResource::Wood: return 0;
        case CarryResource::Meat: return 1;
        case CarryResource::Iron: return 2;
        case CarryResource::None: break;
    }
    return 0;
}

void Kingdom::reset(const Vec2& baseCenter, const KingdomConfig& cfg) {
    demand_ = KingdomDemand{};
    lastReports_.clear();
    manualMeatPressure_ = 0;
    hungerMeatPressure_ = 0;
    plans_[0] = TargetPlan{0, clampedBatch(cfg.woodBatchSize)};
    plans_[1] = TargetPlan{0, clampedBatch(cfg.meatBatchSize)};
    plans_[2] = TargetPlan{0, clampedBatch(cfg.ironBatchSize)};
    base_.center = baseCenter;
    base_.level = 1;
    base_.width = std::max(0, cfg.baseWidth);
    base_.height = std::max(0, cfg.baseHeight);
    source_ = "尚未下达需求";
    injections_ = 0;
}

void Kingdom::refreshBatchSizes(const KingdomConfig& cfg) {
    plans_[0].batchSize = clampedBatch(cfg.woodBatchSize);
    plans_[1].batchSize = clampedBatch(cfg.meatBatchSize);
    plans_[2].batchSize = clampedBatch(cfg.ironBatchSize);
}

int Kingdom::target(CarryResource resource) const {
    if (resource == CarryResource::None) return 0;
    return plans_[slotOf(resource)].target;
}

int Kingdom::batchSize(CarryResource resource) const {
    if (resource == CarryResource::None) return 1;
    return plans_[slotOf(resource)].batchSize;
}

int Kingdom::deficit(CarryResource resource, int currentStock) const {
    if (resource == CarryResource::None) return 0;
    const int stock = std::max(0, currentStock);
    return std::max(0, target(resource) - stock);
}

void Kingdom::recalcPressure(CarryResource resource, int currentStock,
                             const KingdomConfig& cfg) {
    if (resource == CarryResource::None) return;
    const std::size_t slot = slotOf(resource);
    const int batch = std::max(1, plans_[slot].batchSize);
    const long long gap = static_cast<long long>(deficit(resource, currentStock));
    const long long pct = gap * 100LL / batch;
    const int pressureMax = std::max(0, cfg.pressureMax);
    const int pressure = static_cast<int>(std::clamp<long long>(pct, 0, pressureMax));
    switch (resource) {
        case CarryResource::Wood: demand_.woodPressure = pressure; break;
        case CarryResource::Meat:
            // v4：这里算的是手动一路；最终肉压 = 手动 + 饥饿，直接叠加后夹到上限。
            manualMeatPressure_ = pressure;
            demand_.meatPressure = static_cast<int>(std::clamp<long long>(
                static_cast<long long>(manualMeatPressure_) + hungerMeatPressure_, 0, pressureMax));
            break;
        case CarryResource::Iron: demand_.ironPressure = pressure; break;
        case CarryResource::None: break;
    }
}

void Kingdom::receiveReport(const ResidentStatusReport& report) {
    lastReports_[report.residentId] = report;  // 同一居民只保留最后一次据点内上报
}

void Kingdom::refreshMeatPressure(int currentMeat, const KingdomConfig& kcfg,
                                  const ResidentConfig& rcfg) {
    refreshBatchSizes(kcfg);

    const long long restore = std::max(1, rcfg.meatSatietyRestore);
    long long hungerMeatNeed = 0;  // 王国估算：让所有上报饥饿的居民补到目标线所需生肉块数
    bool anyWeakened = false;
    for (const auto& entry : lastReports_) {
        const ResidentStatusReport& report = entry.second;
        if (report.satiety <= kcfg.hungerReportThreshold) {
            const long long gap = std::max(1, kcfg.hungerTargetSatiety - report.satiety);
            hungerMeatNeed += (gap + restore - 1) / restore;  // 向上取整：少一口都不算补够
        }
        anyWeakened = anyWeakened || report.weakened;
    }

    const long long autoMeatDeficit = std::max(0LL, hungerMeatNeed - std::max(0, currentMeat));
    const int batch = std::max(1, plans_[slotOf(CarryResource::Meat)].batchSize);
    const int pressureMax = std::max(0, kcfg.pressureMax);
    const long long pct = autoMeatDeficit * 100LL / batch;
    hungerMeatPressure_ = static_cast<int>(std::clamp<long long>(pct, 0, pressureMax));
    // 王国知道有人已经虚弱且在据点内上报过，同时一块肉都没有：直接拉满急救。
    if (anyWeakened && currentMeat <= 0) hungerMeatPressure_ = pressureMax;

    // 重算手动一路肉压，再与上面的自治饥饿肉压直接相加。
    recalcPressure(CarryResource::Meat, currentMeat, kcfg);
}

int Kingdom::reportedHungryCount(const KingdomConfig& kcfg) const {
    int count = 0;
    for (const auto& entry : lastReports_) {
        if (entry.second.satiety <= kcfg.hungerReportThreshold) ++count;
    }
    return count;
}

int Kingdom::reportedWeakenedCount() const {
    int count = 0;
    for (const auto& entry : lastReports_) {
        if (entry.second.weakened) ++count;
    }
    return count;
}

const ResidentStatusReport* Kingdom::lastReportOf(std::uint64_t residentId) const {
    const auto it = lastReports_.find(residentId);
    if (it == lastReports_.end()) return nullptr;
    return &it->second;
}

void Kingdom::requestWoodBatch(int currentWood, const KingdomConfig& cfg) {
    refreshBatchSizes(cfg);
    const std::size_t slot = slotOf(CarryResource::Wood);
    const int stock = std::max(0, currentWood);
    plans_[slot].target = std::max(plans_[slot].target, stock) + plans_[slot].batchSize;
    recalcPressure(CarryResource::Wood, stock, cfg);
    ++injections_;
    source_ = "玩家按 1 催木材: 目标 = max(旧目标, 库存) + 一批";
}

void Kingdom::requestMeatBatch(int currentMeat, const KingdomConfig& cfg) {
    refreshBatchSizes(cfg);
    const std::size_t slot = slotOf(CarryResource::Meat);
    const int stock = std::max(0, currentMeat);
    plans_[slot].target = std::max(plans_[slot].target, stock) + plans_[slot].batchSize;
    recalcPressure(CarryResource::Meat, stock, cfg);
    ++injections_;
    source_ = "玩家按 2 催肉类: 目标 = max(旧目标, 库存) + 一批";
}

void Kingdom::requestIronBatch(int currentIron, const KingdomConfig& cfg) {
    refreshBatchSizes(cfg);
    const std::size_t slot = slotOf(CarryResource::Iron);
    const int stock = std::max(0, currentIron);
    plans_[slot].target = std::max(plans_[slot].target, stock) + plans_[slot].batchSize;
    recalcPressure(CarryResource::Iron, stock, cfg);
    ++injections_;
    source_ = "玩家按 3 催铁矿: 目标 = max(旧目标, 库存) + 一批";
}

void Kingdom::stopAll(int currentWood, int currentMeat, int currentIron,
                      const KingdomConfig& cfg) {
    refreshBatchSizes(cfg);
    plans_[0].target = std::max(0, currentWood);
    plans_[1].target = std::max(0, currentMeat);
    plans_[2].target = std::max(0, currentIron);
    // v4：停的只是“手动催单”。手动肉压清零后，仍按真实据点上报的饥饿肉压重算叠加值；
    // lastReports_ 与 hungerMeatPressure_ 绝不被 stopAll 抹掉。
    manualMeatPressure_ = 0;
    recalcPressure(CarryResource::Wood, currentWood, cfg);
    recalcPressure(CarryResource::Meat, currentMeat, cfg);
    recalcPressure(CarryResource::Iron, currentIron, cfg);
    ++injections_;
    source_ = "玩家按 0/S 全部停工: 三目标 = 当前库存, 三缺口归零";
}

void Kingdom::onDelivered(CarryResource resource, int currentStock,
                          const KingdomConfig& cfg) {
    recalcPressure(resource, currentStock, cfg);
}

void Kingdom::mixInto(Fingerprint& fp) const {
    base_.mixInto(fp);
    for (const TargetPlan& plan : plans_) {
        fp.mix(plan.target);
        fp.mix(plan.batchSize);
    }
    fp.mix(demand_.woodPressure);
    fp.mix(demand_.meatPressure);
    fp.mix(demand_.ironPressure);

    // v4：两路肉压与每一条上行上报的每个字段都进指纹（std::map 按 residentId 升序，确定性）。
    fp.mix(manualMeatPressure_);
    fp.mix(hungerMeatPressure_);
    fp.mix(static_cast<std::uint64_t>(lastReports_.size()));
    for (const auto& entry : lastReports_) {
        const ResidentStatusReport& report = entry.second;
        fp.mix(report.residentId);
        fp.mix(report.satiety);
        fp.mix(report.maxSatiety);
        fp.mix(report.hp);
        fp.mix(report.maxHp);
        fp.mix(report.weakened ? 1 : 0);
    }
}

}  // namespace tk
