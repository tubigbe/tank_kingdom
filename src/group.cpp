// ============================================================================
// group.cpp —— 三大群体中间层实现（下行 2 字段 GroupOrder + 上行 O(1) 压缩摘要）
// ============================================================================
#include "group.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <queue>
#include <utility>

#include "decision.h"
#include "fingerprint.h"
#include "kingdom_base.h"
#include "map.h"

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
static_assert(static_cast<int>(DeathCause::Starve) == 0, "死因计数列顺序：Starve");
static_assert(static_cast<int>(DeathCause::Homeless) == 1, "死因计数列顺序：Homeless");
static_assert(static_cast<int>(DeathCause::Combat) == 2, "死因计数列顺序：Combat");

// ---- v6 Round 6：士兵群体层调度内部工具（确定性、零随机、零现实时间）----
// 士兵航点/路线代价只看 GameMap 地形与据点矩形；造物外廓由轻量 SoldierBuildingView 传入。
int soldierTerrainFactor(Tile tile) {
    switch (tile) {
        case Tile::Floor: return 1;
        case Tile::Water: return 2;  // 水里 2 倍代价 => 平地 2 tick/格、水里 4 tick/格
        case Tile::Wall:
        case Tile::Ore: break;
    }
    return 0;
}

bool insideSolidBuilding(const std::vector<SoldierBuildingView>& bounds, const Vec2& p) {
    for (const SoldierBuildingView& b : bounds) {
        if (!b.solid || b.width <= 0 || b.height <= 0) continue;
        if (p.x >= b.origin.x && p.x < b.origin.x + b.width && p.y >= b.origin.y &&
            p.y < b.origin.y + b.height) {
            return true;
        }
    }
    return false;
}

bool validSoldierWaypoint(const GameMap& map, const KingdomBase& base,
                          const std::vector<SoldierBuildingView>& bounds, const Vec2& p) {
    if (!map.inBounds(p) || !map.isWalkable(p)) return false;
    if (base.contains(p)) return false;
    if (insideSolidBuilding(bounds, p)) return false;
    return true;
}

// 精确估算闭合航点回路的步行耗时：每段走地图最短路（避开据点 10x10 内部），
// 踏入平地代价 moveIntervalTicks(2)、水格 2 倍(4)；任一段不可达返回 -1。
// 与实际 Soldier 移动（moveCooldown_ = max(1, interval) * terrainMoveCost(next)）同口径。
int soldierLoopRouteTicks(const GameMap& map, const KingdomBase& base,
                         const std::vector<Vec2>& waypoints, const ResidentConfig& rcfg) {
    const int n = static_cast<int>(waypoints.size());
    if (n < 2) return -1;
    const int w = map.width();
    const int h = map.height();
    if (w <= 0 || h <= 0) return -1;
    const std::size_t cells = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    const long long interval = std::max(1, rcfg.moveIntervalTicks);
    constexpr long long kInf = std::numeric_limits<long long>::max() / 4;
    std::vector<long long> dist(cells, kInf);
    using QueueItem = std::pair<long long, std::size_t>;
    std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>> open;
    auto indexOf = [w](const Vec2& p) {
        return static_cast<std::size_t>(p.y) * static_cast<std::size_t>(w) +
               static_cast<std::size_t>(p.x);
    };
    long long total = 0;
    for (int i = 0; i < n; ++i) {
        const Vec2 from = waypoints[static_cast<std::size_t>(i)];
        const Vec2 to = waypoints[static_cast<std::size_t>((i + 1) % n)];
        if (from == to) continue;
        if (!validSoldierWaypoint(map, base, {}, from) ||
            !validSoldierWaypoint(map, base, {}, to)) {
            return -1;
        }
        std::fill(dist.begin(), dist.end(), kInf);
        open = std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>>();
        const std::size_t start = indexOf(from);
        const std::size_t goal = indexOf(to);
        dist[start] = 0;
        open.push({0, start});
        while (!open.empty()) {
            const QueueItem top = open.top();
            open.pop();
            const long long du = top.first;
            const std::size_t ui = top.second;
            if (du != dist[ui]) continue;
            if (ui == goal) break;
            const Vec2 u{static_cast<int>(ui % static_cast<std::size_t>(w)),
                         static_cast<int>(ui / static_cast<std::size_t>(w))};
            for (const Vec2& d : kCardinalDirs) {
                const Vec2 v = u + d;
                if (!map.inBounds(v) || !map.isWalkable(v) || base.contains(v)) continue;
                const int factor = soldierTerrainFactor(map.at(v));
                if (factor <= 0) continue;
                const long long cand = du + interval * factor;
                const std::size_t vi = indexOf(v);
                if (cand < dist[vi]) {
                    dist[vi] = cand;
                    open.push({cand, vi});
                }
            }
        }
        if (dist[goal] >= kInf) return -1;
        total += dist[goal];
        if (total > static_cast<long long>(std::numeric_limits<int>::max() / 2)) return -1;
    }
    return static_cast<int>(total);
}

// 据点 10x10 外圈 1 格的顺时针 4 角闭合回路（所有航点严格在据点之外；被山/矿挡住时沿角方向外扩）。
std::vector<Vec2> baseOuterRingWaypoints(const GameMap& map, const KingdomBase& base,
                                         const std::vector<SoldierBuildingView>& bounds) {
    std::vector<Vec2> pts;
    if (base.width <= 0 || base.height <= 0) return pts;
    const int cornersX[4] = {base.minX() - 1, base.maxX() + 1, base.maxX() + 1, base.minX() - 1};
    const int cornersY[4] = {base.minY() - 1, base.minY() - 1, base.maxY() + 1, base.maxY() + 1};
    const int dirX[4] = {-1, 1, 1, -1};
    const int dirY[4] = {-1, -1, 1, 1};
    const int maxR = std::max(1, std::max(map.width(), map.height()));
    for (int k = 0; k < 4; ++k) {
        for (int r = 1; r <= maxR; ++r) {
            const Vec2 p{cornersX[k] + dirX[k] * (r - 1), cornersY[k] + dirY[k] * (r - 1)};
            if (!validSoldierWaypoint(map, base, bounds, p)) continue;
            if (std::find(pts.begin(), pts.end(), p) != pts.end()) continue;
            pts.push_back(p);
            break;
        }
    }
    return pts;
}

// Patrol 航点：非 Planned 工作造物（Farm/TreeFarm）按 id 升序，各自取边缘外相邻四侧顺时针
// 第一个合法锚点（上左->右、右侧上->下、下右->左、左侧下->上），串成闭合回路；
// 无外部造物时回退到绕据点外圈 1 格的四角闭环。所有航点严格在据点外且不在造物内。
std::vector<Vec2> buildPatrolWaypoints(const GameMap& map, const KingdomBase& base,
                                       const std::vector<SoldierBuildingView>& buildingBounds,
                                       const ResidentConfig& rcfg, int& outRouteTicks) {
    outRouteTicks = 0;
    std::vector<SoldierBuildingView> works;
    for (const SoldierBuildingView& b : buildingBounds) {
        if (b.solid && b.workBuilding && b.width > 0 && b.height > 0) works.push_back(b);
    }
    std::sort(works.begin(), works.end(), [](const SoldierBuildingView& a,
                                             const SoldierBuildingView& b) {
        return a.id < b.id;
    });
    std::vector<Vec2> pts;
    for (const SoldierBuildingView& b : works) {
        const int ox = b.origin.x;
        const int oy = b.origin.y;
        auto addIfValid = [&](const Vec2& p) {
            if (!validSoldierWaypoint(map, base, buildingBounds, p)) return;
            if (std::find(pts.begin(), pts.end(), p) != pts.end()) return;
            pts.push_back(p);
        };
        // 上侧：左 -> 右
        for (int x = ox; x < ox + b.width; ++x) {
            const Vec2 p{x, oy - 1};
            if (validSoldierWaypoint(map, base, buildingBounds, p)) { addIfValid(p); break; }
        }
        // 右侧：上 -> 下
        for (int y = oy; y < oy + b.height; ++y) {
            const Vec2 p{ox + b.width, y};
            if (validSoldierWaypoint(map, base, buildingBounds, p)) { addIfValid(p); break; }
        }
        // 下侧：右 -> 左
        for (int x = ox + b.width - 1; x >= ox; --x) {
            const Vec2 p{x, oy + b.height};
            if (validSoldierWaypoint(map, base, buildingBounds, p)) { addIfValid(p); break; }
        }
        // 左侧：下 -> 上
        for (int y = oy + b.height - 1; y >= oy; --y) {
            const Vec2 p{ox - 1, y};
            if (validSoldierWaypoint(map, base, buildingBounds, p)) { addIfValid(p); break; }
        }
    }
    if (pts.size() >= 2) {
        const int ticks = soldierLoopRouteTicks(map, base, pts, rcfg);
        if (ticks >= 0) {
            outRouteTicks = ticks;
            return pts;
        }
    }
    pts = baseOuterRingWaypoints(map, base, buildingBounds);
    if (pts.size() >= 2) {
        const int ticks = soldierLoopRouteTicks(map, base, pts, rcfg);
        outRouteTicks = ticks >= 0 ? ticks : 0;
    }
    return pts;
}

// AreaAlert 航点：目标区域（5x5 划分）内避开据点 10x10 与已落地造物占地的确定性可通行格；
// 行优先枚举，取首尾等距的至多 8 个锚点（覆盖区域边界与内部）作为游荡闭环。
std::vector<Vec2> buildAreaAlertWaypoints(const GameMap& map, const KingdomBase& base,
                                          const std::vector<SoldierBuildingView>& buildingBounds,
                                          const GroupConfig& gcfg, int zoneId) {
    std::vector<Vec2> valid;
    for (int y = 0; y < map.height(); ++y) {
        for (int x = 0; x < map.width(); ++x) {
            const Vec2 p{x, y};
            if (KingdomGroup::zoneIdFor(p, map.width(), map.height(), gcfg) != zoneId) continue;
            if (!validSoldierWaypoint(map, base, buildingBounds, p)) continue;
            valid.push_back(p);
        }
    }
    if (valid.size() < 2) return {};
    constexpr std::size_t kAreaAlertAnchors = 8;
    if (valid.size() <= kAreaAlertAnchors) return valid;
    std::vector<Vec2> pts;
    pts.reserve(kAreaAlertAnchors);
    for (std::size_t i = 0; i < kAreaAlertAnchors; ++i) {
        const std::size_t idx = (i * (valid.size() - 1)) / (kAreaAlertAnchors - 1);
        if (std::find(pts.begin(), pts.end(), valid[idx]) == pts.end()) pts.push_back(valid[idx]);
    }
    return pts;
}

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

constexpr std::size_t kGroupSlotCount = 3;
constexpr std::size_t kDeathCauseSlotCount = 3;

std::size_t groupSlot(GroupKind group) {
    const std::size_t slot = static_cast<std::size_t>(group);
    return slot < kGroupSlotCount ? slot : 0;
}

std::size_t causeSlot(DeathCause cause) {
    const std::size_t slot = static_cast<std::size_t>(cause);
    return slot < kDeathCauseSlotCount ? slot : 0;
}

// 把 O(1) 计数表中某一群体的三路近期死因写入其定长摘要（纯标量搬运，不遍历任何明细）。
void applyRecentDeathCounts(GroupSummary& out, const std::array<std::array<int, 3>, 3>& counts,
                            GroupKind group) {
    const std::array<int, 3>& row = counts[groupSlot(group)];
    out.recentStarveDeaths = row[causeSlot(DeathCause::Starve)];
    out.recentHomelessDeaths = row[causeSlot(DeathCause::Homeless)];
    out.recentCombatDeaths = row[causeSlot(DeathCause::Combat)];
}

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
        // v6 Round 6：士兵状态/工人受击上报/可强转士兵标记（全部为群体层可见行为状态）。
        fp.mix(static_cast<int>(r.soldierState));
        fp.mix(r.hasRecentCombatInjury ? 1 : 0);
        fp.mix(r.lastInjuryPos.x);
        fp.mix(r.lastInjuryPos.y);
        fp.mix(r.draftableToSoldier ? 1 : 0);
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

const char* deathCauseName(DeathCause cause) {
    switch (cause) {
        case DeathCause::Starve: return "Starve [饿死]";
        case DeathCause::Homeless: return "Homeless [无家可归死]";
        case DeathCause::Combat: return "Combat [战斗阵亡]";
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
    deathRecords_.clear();
    for (auto& row : deathCounts_) row.fill(0);
    mapWidth_ = 0;
    mapHeight_ = 0;
    hazardPolicy_ = GroupConfig{};
    currentTick_ = 0;
    workerHazardEvents_.clear();
    zoneHazardWeights_.assign(zoneCount(), 0);
    dispatchSeq_ = 0;
    soldierMissions_.clear();
    soldierReadyCount_ = 0;
    soldierCombatCount_ = 0;
    soldierResupplyCount_ = 0;
}

int KingdomGroup::zoneCount() const {
    const long long cols = std::max(0, hazardPolicy_.alertZoneCols);
    const long long rows = std::max(0, hazardPolicy_.alertZoneRows);
    const long long count = cols * rows;
    return static_cast<int>(std::max(1LL, count));
}

void KingdomGroup::ensureZoneStorage(const GroupConfig& cfg) {
    const long long cols = std::max(0, cfg.alertZoneCols);
    const long long rows = std::max(0, cfg.alertZoneRows);
    const int count = static_cast<int>(std::max(1LL, cols * rows));
    if (static_cast<int>(zoneHazardWeights_.size()) == count) return;
    std::vector<int> next(static_cast<std::size_t>(count), 0);
    const std::size_t keep = std::min(next.size(), zoneHazardWeights_.size());
    for (std::size_t i = 0; i < keep; ++i) next[i] = zoneHazardWeights_[i];
    zoneHazardWeights_.swap(next);
}

void KingdomGroup::configureHazards(int mapW, int mapH, const GroupConfig& cfg) {
    mapWidth_ = std::max(0, mapW);
    mapHeight_ = std::max(0, mapH);
    hazardPolicy_ = cfg;
    zoneHazardWeights_.assign(static_cast<std::size_t>(zoneCount()), 0);
    workerHazardEvents_.clear();
}

int KingdomGroup::zoneIdFor(const Vec2& pos, int mapW, int mapH, const GroupConfig& cfg) {
    const int cols = cfg.alertZoneCols;
    const int rows = cfg.alertZoneRows;
    if (mapW <= 0 || mapH <= 0 || cols <= 0 || rows <= 0) return 0;
    const long long zxRaw = static_cast<long long>(pos.x) * cols / mapW;
    const long long zyRaw = static_cast<long long>(pos.y) * rows / mapH;
    const int zx = static_cast<int>(std::clamp(zxRaw, 0LL, static_cast<long long>(cols - 1)));
    const int zy = static_cast<int>(std::clamp(zyRaw, 0LL, static_cast<long long>(rows - 1)));
    return zy * cols + zx;
}

void KingdomGroup::recordWorkerHazard(std::uint64_t tick, int zoneId, int weight) {
    if (weight <= 0 || zoneId < 0) return;
    if (zoneId >= static_cast<int>(zoneHazardWeights_.size())) return;
    workerHazardEvents_.push_back(WorkerHazardEvent{tick, zoneId, weight});
    zoneHazardWeights_[static_cast<std::size_t>(zoneId)] += weight;
}

int KingdomGroup::zoneHazardWeight(int zoneId) const {
    if (zoneId < 0 || zoneId >= static_cast<int>(zoneHazardWeights_.size())) return 0;
    return zoneHazardWeights_[static_cast<std::size_t>(zoneId)];
}

int KingdomGroup::highestHazardZone() const {
    int bestZone = -1;
    int bestWeight = 0;
    for (std::size_t i = 0; i < zoneHazardWeights_.size(); ++i) {
        if (zoneHazardWeights_[i] > bestWeight) {
            bestWeight = zoneHazardWeights_[i];
            bestZone = static_cast<int>(i);
        }
    }
    return bestZone;
}

void KingdomGroup::applySoldierCounters(const MemberReport& report, int delta) {
    if (report.condition == ResidentCondition::Healthy && !report.homeless) {
        soldierReadyCount_ += delta;
    }
    if (report.soldierState == SoldierState::Combat) soldierCombatCount_ += delta;
    if (report.soldierState == SoldierState::Resupply) soldierResupplyCount_ += delta;
}

void KingdomGroup::storeSoldierReport(const MemberReport& report) {
    const auto it = soldierReports_.find(report.id);
    if (it != soldierReports_.end()) applySoldierCounters(it->second, -1);
    soldierReports_[report.id] = report;
    applySoldierCounters(report, +1);
}

void KingdomGroup::receiveMemberReport(const MemberReport& report) {
    // 若成员跨群体转职/撤回，先清除其他群体的旧记录，保证每个 id 全局只属于一个群体。
    if (report.group != GroupKind::Civilian) civilianReports_.erase(report.id);
    if (report.group != GroupKind::Worker) workerReports_.erase(report.id);
    if (report.group != GroupKind::Soldier) {
        const auto it = soldierReports_.find(report.id);
        if (it != soldierReports_.end()) {
            applySoldierCounters(it->second, -1);
            soldierReports_.erase(it);
        }
        soldierMissions_.erase(report.id);
    }

    switch (report.group) {
        case GroupKind::Civilian: civilianReports_[report.id] = report; break;
        case GroupKind::Worker: workerReports_[report.id] = report; break;
        case GroupKind::Soldier: storeSoldierReport(report); break;
    }

    // v6 Round 6：工人在据点内上报携带最近一次受击坐标 -> 仅群体层换算区域并登记危险权重 +1。
    // 王国层只消费 O(1) 摘要，绝不知道坐标/区域（见 summarize / WorldEconomyFacts）。
    if (report.group == GroupKind::Worker && report.hasRecentCombatInjury &&
        mapWidth_ > 0 && mapHeight_ > 0) {
        recordWorkerHazard(currentTick_,
                           zoneIdFor(report.lastInjuryPos, mapWidth_, mapHeight_, hazardPolicy_),
                           hazardPolicy_.workerInjuryHazardWeight);
    }
}

void KingdomGroup::updateSoldierStatus(const MemberReport& report) {
    MemberReport s = report;
    s.group = GroupKind::Soldier;
    s.specialty = WorkSpecialty::Soldier;
    s.reassignable = false;
    s.draftableToSoldier = false;
    s.hasRecentCombatInjury = false;
    s.lastInjuryPos = Vec2{0, 0};
    receiveMemberReport(s);
}

void KingdomGroup::onMemberDied(std::uint64_t id) {
    civilianReports_.erase(id);
    workerReports_.erase(id);
    const auto it = soldierReports_.find(id);
    if (it != soldierReports_.end()) {
        applySoldierCounters(it->second, -1);
        soldierReports_.erase(it);
    }
    soldierMissions_.erase(id);
}

void KingdomGroup::onMemberDied(std::uint64_t id, std::uint64_t tick, GroupKind group,
                                DeathCause cause) {
    // 先清理上报表（与旧 1 参重载完全同一路径），再登记近期死亡事件。
    onMemberDied(id);
    deathRecords_.push_back(DeathRecord{tick, group, cause});
    ++deathCounts_[groupSlot(group)][causeSlot(cause)];
}

void KingdomGroup::pruneCasualties(std::uint64_t currentTick, int windowTicks) {
    const std::uint64_t window =
        windowTicks <= 0 ? 0ULL : static_cast<std::uint64_t>(windowTicks);
    // 稳定保序压缩：只移除严格过期的记录（currentTick > tick 且 age > window）。
    std::size_t write = 0;
    for (std::size_t read = 0; read < deathRecords_.size(); ++read) {
        const DeathRecord& rec = deathRecords_[read];
        const bool expired =
            currentTick > rec.tick && (currentTick - rec.tick) > window;
        if (expired) {
            --deathCounts_[groupSlot(rec.group)][causeSlot(rec.cause)];
            continue;
        }
        if (write != read) deathRecords_[write] = rec;
        ++write;
    }
    deathRecords_.resize(write);

    // v6 Round 6：危险区域权重事件同窗口裁剪（按每条 weight 从 O(1) 区域权重表扣减）。
    std::size_t hw = 0;
    for (std::size_t hr = 0; hr < workerHazardEvents_.size(); ++hr) {
        const WorkerHazardEvent& ev = workerHazardEvents_[hr];
        const bool expired = currentTick > ev.tick && (currentTick - ev.tick) > window;
        if (expired) {
            if (ev.zoneId >= 0 && ev.zoneId < static_cast<int>(zoneHazardWeights_.size())) {
                int& w = zoneHazardWeights_[static_cast<std::size_t>(ev.zoneId)];
                w = std::max(0, w - ev.weight);
            }
            continue;
        }
        if (hw != hr) workerHazardEvents_[hw] = ev;
        ++hw;
    }
    workerHazardEvents_.resize(hw);
    currentTick_ = currentTick;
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
        if (r.draftableToSoldier) ++out.workers.draftableToSoldierCount;
    }
    out.soldiers.base = summarizeMap(soldierReports_, kcfg, rcfg);
    // O(1) 计数：由士兵群体层在报告更新/死亡清理时增量维护，summarize 只搬运标量。
    out.soldiers.readyCount = soldierReadyCount_;
    out.soldiers.combatCount = soldierCombatCount_;
    out.soldiers.resupplyCount = soldierResupplyCount_;
    // v6 Round 5：三群体近期死因计数严格 O(1) 从维护好的计数表搬运（绝不遍历任何个体/记录）。
    applyRecentDeathCounts(out.civilians.base, deathCounts_, GroupKind::Civilian);
    applyRecentDeathCounts(out.workers.base, deathCounts_, GroupKind::Worker);
    applyRecentDeathCounts(out.soldiers.base, deathCounts_, GroupKind::Soldier);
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

SoldierAssignment KingdomGroup::buildSoldierAssignment(
    std::uint64_t soldierId, const GameMap& map, const KingdomBase& base,
    const std::vector<SoldierBuildingView>& buildingBounds, const GroupConfig& gcfg,
    const ResidentConfig& rcfg) {
    // 区域权重表按最新配置确保容量足够（通常 configureHazards 已分配 25 区）。
    ensureZoneStorage(gcfg);
    ++dispatchSeq_;

    // 任务分布统计（仅兵力充足的同伴；不含本次士兵旧任务）。
    int patrolOthers = 0;
    int alertOthers = 0;
    for (const auto& entry : soldierMissions_) {
        if (entry.first == soldierId) continue;
        if (soldierReports_.find(entry.first) == soldierReports_.end()) continue;
        if (entry.second == SoldierMissionKind::Patrol) {
            ++patrolOthers;
        } else {
            ++alertOthers;
        }
    }
    const int totalSoldiers =
        static_cast<int>(soldierReports_.size()) +
        (soldierReports_.find(soldierId) == soldierReports_.end() ? 1 : 0);
    const int highestZone = highestHazardZone();
    const int highestWeight = highestZone >= 0 ? zoneHazardWeight(highestZone) : 0;

    // ---- 双重派遣策略（§6.3）----
    //   * 无区域危险权重 -> Patrol；
    //   * 已有士兵在 Patrol：派 AreaAlert 去最高权重区；
    //   * 最高区权重 >= 阈值且单兵场景：直接 AreaAlert；
    //   * 多兵且已覆盖均衡：按 dispatchSeq_ 奇偶确定性交替 Patrol / AreaAlert；
    //   * 低权重单兵：先 Patrol。
    bool wantAlert = false;
    if (highestZone >= 0 && highestWeight > 0) {
        if (patrolOthers > alertOthers) {
            wantAlert = true;
        } else if (alertOthers > patrolOthers) {
            wantAlert = false;
        } else if (highestWeight >= std::max(1, gcfg.soldierAreaAlertThreshold)) {
            if (totalSoldiers <= 1) {
                wantAlert = true;
            } else {
                wantAlert = ((dispatchSeq_ & 1ULL) == 0ULL);
            }
        } else {
            wantAlert = false;
        }
    }

    SoldierAssignment assignment;
    if (wantAlert) {
        // 候选区域：有效权重 >0，按权重降序 -> zoneId 升序；跳过区域内无合法航点的区（如整个落在据点内）。
        std::vector<int> zones;
        zones.reserve(zoneHazardWeights_.size());
        for (std::size_t z = 0; z < zoneHazardWeights_.size(); ++z) {
            if (zoneHazardWeights_[z] > 0) zones.push_back(static_cast<int>(z));
        }
        std::sort(zones.begin(), zones.end(), [&](int a, int b) {
            const int wa = zoneHazardWeight(a);
            const int wb = zoneHazardWeight(b);
            if (wa != wb) return wa > wb;
            return a < b;
        });
        for (const int zoneId : zones) {
            const std::vector<Vec2> pts =
                buildAreaAlertWaypoints(map, base, buildingBounds, gcfg, zoneId);
            if (pts.size() < 2) continue;
            const int ticks = soldierLoopRouteTicks(map, base, pts, rcfg);
            if (ticks < 0) continue;
            assignment.kind = SoldierMissionKind::AreaAlert;
            assignment.zoneId = zoneId;
            assignment.routeTicks = ticks;
            assignment.waypoints = pts;
            soldierMissions_[soldierId] = SoldierMissionKind::AreaAlert;
            return assignment;
        }
        // 高危区全部不可用 -> 回退 Patrol（仍消耗 dispatchSeq_，保持确定性）。
    }

    int routeTicks = 0;
    assignment.kind = SoldierMissionKind::Patrol;
    assignment.zoneId = -1;
    assignment.waypoints =
        buildPatrolWaypoints(map, base, buildingBounds, rcfg, routeTicks);
    assignment.routeTicks = routeTicks;
    soldierMissions_[soldierId] = SoldierMissionKind::Patrol;
    return assignment;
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
    // v6 Round 5：近期死亡事件窗口（长度 + 每条 tick/group/cause）确定性折进指纹。
    // 行为状态：它决定 recent*Deaths 计数与 defensePressure，进而影响士兵征召与后续历史。
    fp.mix(static_cast<std::uint64_t>(deathRecords_.size()));
    for (const DeathRecord& rec : deathRecords_) {
        fp.mix(rec.tick);
        fp.mix(static_cast<int>(rec.group));
        fp.mix(static_cast<int>(rec.cause));
    }
    // v6 Round 6：危险区域事件窗口（长度 + 每条 tick/zoneId/weight）与 O(1) 区域权重表。
    fp.mix(static_cast<std::uint64_t>(workerHazardEvents_.size()));
    for (const WorkerHazardEvent& ev : workerHazardEvents_) {
        fp.mix(ev.tick);
        fp.mix(ev.zoneId);
        fp.mix(ev.weight);
    }
    fp.mix(static_cast<std::uint64_t>(zoneHazardWeights_.size()));
    for (const int w : zoneHazardWeights_) fp.mix(w);
    // 士兵群体层调度状态：派发序号、每名士兵任务类型、三项 O(1) 状态计数。
    fp.mix(dispatchSeq_);
    fp.mix(static_cast<std::uint64_t>(soldierMissions_.size()));
    for (const auto& entry : soldierMissions_) {
        fp.mix(entry.first);
        fp.mix(static_cast<int>(entry.second));
    }
    fp.mix(soldierReadyCount_);
    fp.mix(soldierCombatCount_);
    fp.mix(soldierResupplyCount_);
}

}  // namespace tk
