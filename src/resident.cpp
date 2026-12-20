// ============================================================================
// resident.cpp —— 个体层：伐木工 / 猎人 / 矿工 / 工匠 / 农民 五职业共用四状态骨架（Round 2）
// ============================================================================
#include "resident.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <limits>
#include <queue>
#include <utility>

#include "building.h"
#include "claim.h"
#include "fingerprint.h"
#include "map.h"
#include "resource.h"

namespace tk {
namespace {

using TripTicks = long long;
constexpr TripTicks kUnreachableTicks = std::numeric_limits<TripTicks>::max() / 4;

// 饱和算术：极端配置（超大移动间隔/消耗倍率）下也绝不有符号溢出 UB。
// 达到 kUnreachableTicks 的路径视作不可达/买不起，不参与择优。
TripTicks satAdd(TripTicks a, TripTicks b) {
    if (a >= kUnreachableTicks || b >= kUnreachableTicks) return kUnreachableTicks;
    if (a > kUnreachableTicks - b) return kUnreachableTicks;
    return a + b;
}
TripTicks satMul(TripTicks a, TripTicks b) {
    if (a <= 0 || b <= 0) return 0;
    if (a > kUnreachableTicks / b) return kUnreachableTicks;
    return a * b;
}

struct StateInfo {
    const char* name;
    char glyph;
    Color color;
};

constexpr std::array<StateInfo, kResidentStateCount> kStateTable = {{
    {"Idle",   'o', Color::BrightBlack},
    {"Work",   '@', Color::BrightYellow},
    {"Return", 'R', Color::BrightGreen},
    {"Rest",   'z', Color::BrightCyan},
}};

constexpr std::array<RoleStaticInfo, kResidentRoleCount> kRoleTable = {{
    {"Woodcutter", "伐木工", CarryResource::Wood, GroupTask::Harvest,
     "地图上没有树了", "所有树已被队友锁定"},
    {"Hunter",     "猎人",   CarryResource::Meat, GroupTask::Hunt,
     "地图上没有可狩猎的动物", "所有猎物已被队友锁定"},
    {"Miner",      "矿工",   CarryResource::Iron, GroupTask::Mine,
     "地图上没有可开采的矿脉", "所有矿脉已被队友锁定"},
    {"Builder",    "工匠",   CarryResource::None, GroupTask::Build,
     "当前没有待施工的工地", "所有工地已被其他工匠锁定"},
    {"Farmer",     "农民",   CarryResource::Wheat, GroupTask::Farm,
     "尚未绑定已完工的农场", "已完工农场均已被其他农民绑定"},
    {"Civilian",   "居民",   CarryResource::None, GroupTask::Standby,
     "无职业居民不外出生产", "无职业居民不外出生产"},
    {"Soldier",    "士兵",   CarryResource::None, GroupTask::Defend,
     "当前无防御任务", "当前无防御任务"},
}};

static_assert(static_cast<int>(ResidentRole::Woodcutter) == 0, "kRoleTable 顺序：Woodcutter");
static_assert(static_cast<int>(ResidentRole::Hunter) == 1, "kRoleTable 顺序：Hunter");
static_assert(static_cast<int>(ResidentRole::Miner) == 2, "kRoleTable 顺序：Miner");
static_assert(static_cast<int>(ResidentRole::Builder) == 3, "kRoleTable 顺序：Builder");
static_assert(static_cast<int>(ResidentRole::Farmer) == 4, "kRoleTable 顺序：Farmer");
static_assert(static_cast<int>(ResidentRole::Civilian) == 5, "kRoleTable 顺序：Civilian");
static_assert(static_cast<int>(ResidentRole::Soldier) == 6, "kRoleTable 顺序：Soldier");

const StateInfo& infoOf(ResidentState state) {
    const std::size_t i = static_cast<std::size_t>(state);
    return kStateTable[i < kStateTable.size() ? i : 0];
}

void mixDouble(Fingerprint& fp, double value) {
    static_assert(sizeof(double) == sizeof(std::uint64_t), "64-bit IEEE double expected");
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    fp.mix(bits);
}

void sortByDistanceFrom(std::vector<Vec2>& pts, const Vec2& origin) {
    std::sort(pts.begin(), pts.end(), [&](const Vec2& a, const Vec2& b) {
        const int da = manhattan(origin, a);
        const int db = manhattan(origin, b);
        if (da != db) return da < db;
        if (a.y != b.y) return a.y < b.y;
        return a.x < b.x;
    });
}

// 工匠站位合法性：界内可走、未达容量上限（普通格 1 人 / 完工住房格 4 人），且在建筑占地内或与其某格正交相邻。
template <typename BlockedFn>
bool validBuildingStand(const GameMap& map, const Building& b, const Vec2& s,
                        BlockedFn&& isBlocked) {
    if (!map.inBounds(s) || !map.isWalkable(s) || isBlocked(s)) return false;
    if (b.contains(s)) return true;
    for (const Vec2& d : kCardinalDirs) {
        if (b.contains(s + d)) return true;  // 与占地某格正交相邻
    }
    return false;
}

template <typename BlockedFn>
std::vector<Vec2> findPathAvoiding(const GameMap& map, const Vec2& from, const Vec2& to,
                                   BlockedFn&& isBlocked) {
    return map.findPath(from, to, [&](const Vec2& p) {
        if (isBlocked(p)) return 0;
        return Resident::terrainMoveCost(map.at(p));
    });
}

}  // namespace

GroupKind groupOf(ResidentRole role) {
    switch (role) {
        case ResidentRole::Civilian: return GroupKind::Civilian;
        case ResidentRole::Soldier: return GroupKind::Soldier;
        case ResidentRole::Woodcutter:
        case ResidentRole::Hunter:
        case ResidentRole::Miner:
        case ResidentRole::Builder:
        case ResidentRole::Farmer: break;
    }
    return GroupKind::Worker;
}

WorkSpecialty specialtyOf(ResidentRole role) {
    switch (role) {
        case ResidentRole::Woodcutter: return WorkSpecialty::Woodcutter;
        case ResidentRole::Hunter: return WorkSpecialty::Hunter;
        case ResidentRole::Miner: return WorkSpecialty::Miner;
        case ResidentRole::Builder: return WorkSpecialty::Builder;
        case ResidentRole::Farmer: return WorkSpecialty::Farmer;
        case ResidentRole::Soldier: return WorkSpecialty::Soldier;
        case ResidentRole::Civilian: break;
    }
    return WorkSpecialty::None;
}

const RoleStaticInfo& roleInfo(ResidentRole role) {
    const std::size_t i = static_cast<std::size_t>(role);
    return kRoleTable[i < kRoleTable.size() ? i : 0];
}

RoleTraits roleTraits(ResidentRole role, const ResidentConfig& rcfg) {
    RoleTraits t;
    t.info = &roleInfo(role);
    const int baseMeatRestore = std::max(0, rcfg.meatSatietyRestore);
    switch (role) {
        case ResidentRole::Woodcutter:
            t.attack = 0;
            t.carryCapacity = std::max(0, rcfg.carryCapacity);
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
        case ResidentRole::Hunter:
            t.attack = std::max(0, rcfg.hunterAttack);
            t.carryCapacity = std::max(0, rcfg.hunterCarryCapacity);
            t.immuneToHungerWeakening = rcfg.hunterImmuneToHungerWeakening;
            t.meatSatietyRestore =
                baseMeatRestore * std::max(1, rcfg.hunterMeatSatietyMultiplier);
            break;
        case ResidentRole::Miner:
            t.attack = 0;
            t.carryCapacity = std::max(0, rcfg.minerCarryCapacity);
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
        case ResidentRole::Builder:
            // 工匠：修一切建筑；非免疫，饱食消耗 1x/3x、Starving 扣血与精确门控与普通工人完全一致。
            t.attack = 0;
            t.carryCapacity = 1;
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
        case ResidentRole::Farmer:
            // 农民：1 对 1 种收自有农场；非免疫，饱食消耗 1x/3x、Starving 扣血与精确门控与普通工人一致。
            t.attack = 0;
            t.carryCapacity = std::max(0, rcfg.farmerCarryCapacity);
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
        case ResidentRole::Civilian:
        case ResidentRole::Soldier:
            // 居民与士兵（预留骨架）：不参与生产采集，背负上限 0，非免疫。
            t.attack = 0;
            t.carryCapacity = 0;
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
    }
    return t;
}

const char* residentRoleName(ResidentRole role) { return roleInfo(role).name; }
const char* residentStateName(ResidentState state) { return infoOf(state).name; }
const char* residentStateGlyph(ResidentState state) { return &infoOf(state).glyph; }
Color residentStateColor(ResidentState state) { return infoOf(state).color; }

const char* residentConditionName(ResidentCondition condition) {
    switch (condition) {
        case ResidentCondition::Healthy: return "Healthy [健康]";
        case ResidentCondition::Weakened: return "Weakened [虚弱]";
        case ResidentCondition::Starving: return "Starving [饥饿]";
    }
    return "?";
}

const char* carryResourceName(CarryResource resource) {
    switch (resource) {
        case CarryResource::None: return "None";
        case CarryResource::Wood: return "Wood";
        case CarryResource::Meat: return "Meat";
        case CarryResource::Iron: return "Iron";
        case CarryResource::Wheat: return "Wheat [小麦]";
    }
    return "?";
}

Resident::Resident(const Vec2& spawn, const ResidentConfig& cfg, ResidentRole role,
                   std::uint64_t id, bool roleLocked)
    : id_(id == 0 ? 1u : id),
      role_(role),
      roleLocked_(roleLocked),
      position_(spawn),
      hp_(cfg.maxHp),
      satiety_(cfg.maxSatiety),
      armor_(cfg.maxArmor) {
    const RoleTraits traits = roleTraits(role_, cfg);
    attack_ = traits.attack;
    carryCapacity_ = traits.carryCapacity;
    // 初始饱食 <=0：免疫饥饿扣血的职业直接以 Weakened 开局，非免疫职业以 Starving 开局。
    if (satiety_ <= 0) {
        condition_ = traits.immuneToHungerWeakening ? ResidentCondition::Weakened
                                                    : ResidentCondition::Starving;
    }
}

bool Resident::reassignRole(ResidentRole newRole, const ResidentConfig& rcfg,
                            TargetClaimTable& claims, BuildingField* buildings) {
    // 初始 4 元老终身锁职；猎人是开局限定特殊职业，永不分配给新增人口；背货中不转职（不丢货）。
    if (roleLocked_) return false;
    if (newRole == ResidentRole::Hunter) return false;
    if (newRole == role_) return false;
    if (isCarrying()) return false;

    releaseClaim(claims);
    if (role_ == ResidentRole::Farmer && buildings != nullptr) {
        buildings->unassignFarmer(id_);
    }

    role_ = newRole;
    const RoleTraits traits = roleTraits(role_, rcfg);
    attack_ = traits.attack;
    carryCapacity_ = traits.carryCapacity;
    attackCooldown_ = 0;
    clearTarget();
    if (state_ != ResidentState::Rest) {
        state_ = ResidentState::Idle;
    }
    return true;
}

int Resident::terrainMoveCost(Tile tile) {
    switch (tile) {
        case Tile::Floor: return 1;
        case Tile::Water: return 2;  // 河里耗时是平地的 2 倍 => 速度减半
        case Tile::Wall:  return 0;
        case Tile::Ore:   return 0;
    }
    return 0;
}

void Resident::clearTarget() {
    hasTarget_ = false;
    target_ = Vec2{0, 0};
    progress_ = 0;
    neededTicks_ = 1;
    workStandPos_ = Vec2{0, 0};
}

void Resident::releaseClaim(TargetClaimTable& claims) {
    claims.releaseByOwner(id_);
    claimedEntityId_ = 0;
    hasOreClaim_ = false;
    claimedOrePos_ = Vec2{0, 0};
}

void Resident::abandonWork(TargetClaimTable& claims) {
    releaseClaim(claims);
    clearTarget();
}

void Resident::finishWorkAndReturn(TargetClaimTable& claims, CarryResource type, int amount) {
    carryingType_ = type;
    carryingAmount_ += amount;
    abandonWork(claims);
    state_ = ResidentState::Return;
}

Resident::BlockedGrid Resident::buildBlockedGrid(const GameMap& map,
                                                 const std::vector<Vec2>& occupiedByOthers,
                                                 const KingdomBase& base,
                                                 const BuildingField* buildings,
                                                 const BuildingConfig* bcfg) {
    BlockedGrid grid;
    grid.width = map.width();
    grid.height = map.height();
    if (grid.width <= 0 || grid.height <= 0) return grid;
    const std::size_t cells =
        static_cast<std::size_t>(grid.width) * static_cast<std::size_t>(grid.height);
    grid.blocked.assign(cells, 0);
    if (occupiedByOthers.empty()) return grid;

    std::vector<int> counts(cells, 0);
    for (const Vec2& p : occupiedByOthers) {
        if (!map.inBounds(p)) continue;
        const std::size_t idx =
            static_cast<std::size_t>(p.y) * static_cast<std::size_t>(grid.width) +
            static_cast<std::size_t>(p.x);
        ++counts[idx];
    }
    std::vector<int> caps(cells, 1);
    if (buildings != nullptr && bcfg != nullptr) {
        const int houseCap = std::max(1, bcfg->houseTileCapacity);
        for (const Building& b : buildings->all()) {
            if (b.type != BuildingType::House || b.status != BuildingStatus::Completed) continue;
            for (int dy = 0; dy < b.height; ++dy) {
                for (int dx = 0; dx < b.width; ++dx) {
                    const Vec2 p{b.origin.x + dx, b.origin.y + dy};
                    if (!base.contains(p) || !map.inBounds(p)) continue;
                    const std::size_t idx =
                        static_cast<std::size_t>(p.y) * static_cast<std::size_t>(grid.width) +
                        static_cast<std::size_t>(p.x);
                    caps[idx] = std::max(caps[idx], houseCap);
                }
            }
        }
    }
    for (std::size_t i = 0; i < cells; ++i) {
        if (counts[i] >= caps[i]) grid.blocked[i] = 1;
    }
    return grid;
}

// ---------------------------------------------------------------------------
// ④a 目标探测：只看世界 + 认领表 + 容量感知占位；不修改任何东西。
// 严格跳过他人已认领目标；本职业自己的有效旧锁视为可用。
// 非免疫职业另按“精确物理往返饱食门控”过滤：只有 satiety_ >= S_req 的目标/站位
// 才买得起，并在买得起的集合中按 T_trip 严格更小择优（零人为缓冲）。
// ---------------------------------------------------------------------------
Resident::TravelTables Resident::buildTravelTables(const GameMap& map, const KingdomBase& base,
                                                   const ResidentConfig& rcfg,
                                                   const BlockedGrid& blocked) const {
    TravelTables tables;
    tables.interval = static_cast<TripTicks>(std::max(1, rcfg.moveIntervalTicks));
    const int w = map.width();
    const int h = map.height();
    if (w <= 0 || h <= 0) return tables;
    const std::size_t cellCount = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    tables.sumGo.assign(cellCount, kUnreachableTicks);
    tables.sumBack.assign(cellCount, kUnreachableTicks);
    auto indexOf = [w](const Vec2& p) -> std::size_t {
        return static_cast<std::size_t>(p.y) * static_cast<std::size_t>(w) +
               static_cast<std::size_t>(p.x);
    };
    using QueueItem = std::pair<TripTicks, std::size_t>;  // (sumCost, rowMajorIndex)
    std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>> open;

    // 前向单源加权 Dijkstra：从 position_ 出发，occupiedByOthers 视为不可走。
    // 离开 position_ 的第一条边免费；之后每条 u->v 边记 I * terrainMoveCost(u)，
    // 因此到达 s 的 sumGo 恰好是途经中间格（不含 s）的加权代价和。
    if (map.inBounds(position_) && map.isWalkable(position_)) {
        const std::size_t start = indexOf(position_);
        tables.sumGo[start] = 0;
        open.push({0, start});
    }
    while (!open.empty()) {
        const QueueItem top = open.top();
        open.pop();
        const TripTicks du = top.first;
        const std::size_t ui = top.second;
        if (du != tables.sumGo[ui]) continue;  // 过期项
        const Vec2 u{static_cast<int>(ui % static_cast<std::size_t>(w)),
                     static_cast<int>(ui / static_cast<std::size_t>(w))};
        const TripTicks edge = (u == position_)
                                   ? 0
                                   : satMul(tables.interval, static_cast<TripTicks>(terrainMoveCost(map.at(u))));
        for (const Vec2& d : kCardinalDirs) {
            const Vec2 v = u + d;
            if (!map.inBounds(v) || !map.isWalkable(v)) continue;
            if (blocked.isBlocked(v)) continue;
            const std::size_t vi = indexOf(v);
            const TripTicks cand = satAdd(du, edge);
            if (cand < tables.sumGo[vi]) {  // 仅严格更小才更新 => 确定性
                tables.sumGo[vi] = cand;
                open.push({cand, vi});
            }
        }
    }

    // 反向多源加权 Dijkstra：据点矩形内所有界内可走格为种子 sumBack=0。
    // 反向 v->u 对应正向从据点外 u 踏入 v：u 必须可走且不在据点内；
    // 边权取正向离开 v 的冷却代价（v 在据点内则免费）。
    open = std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>>();
    for (int y = std::max(0, base.minY()); y <= std::min(h - 1, base.maxY()); ++y) {
        for (int x = std::max(0, base.minX()); x <= std::min(w - 1, base.maxX()); ++x) {
            const Vec2 p{x, y};
            if (!map.isWalkable(p)) continue;
            // Round 2 修复：回程表也必须避开其他王国实体当前占位（与去程 sumGo 对称）。
            // 否则站位旁唯一的据点入口被队友占着时 tBack 会低估实际绕行/等待，
            // 非免疫新职业（工匠/农民）在低饱食下会因门控算错而回不到据点就 Starving。
            if (blocked.isBlocked(p)) continue;
            const std::size_t pi = indexOf(p);
            tables.sumBack[pi] = 0;  // 每个界内据点格只作一次种子（初值均为 kUnreachableTicks）
            open.push({0, pi});
        }
    }
    while (!open.empty()) {
        const QueueItem top = open.top();
        open.pop();
        const TripTicks dv = top.first;
        const std::size_t vi = top.second;
        if (dv != tables.sumBack[vi]) continue;
        const Vec2 v{static_cast<int>(vi % static_cast<std::size_t>(w)),
                     static_cast<int>(vi / static_cast<std::size_t>(w))};
        const TripTicks edge = base.contains(v)
                                   ? 0
                                   : satMul(tables.interval, static_cast<TripTicks>(terrainMoveCost(map.at(v))));
        for (const Vec2& d : kCardinalDirs) {
                const Vec2 u = v + d;
                if (!map.inBounds(u) || !map.isWalkable(u)) continue;
                if (base.contains(u)) continue;  // 据点内格只作种子，不再向外反向扩展
                if (blocked.isBlocked(u)) continue;  // 回程不可踏入已满格
                const std::size_t ui = indexOf(u);
            const TripTicks cand = satAdd(dv, edge);
            if (cand < tables.sumBack[ui]) {
                tables.sumBack[ui] = cand;
                open.push({cand, ui});
            }
        }
    }
    return tables;
}

Resident::TripQuote Resident::quoteTrip(const GameMap& map, const KingdomBase& base,
                                         const ResidentConfig& rcfg, const TravelTables& tables,
                                         WorkOption::Kind kind, std::uint64_t entityId,
                                         const Vec2& targetPos, const Vec2& standPos,
                                         int workTicksOverride) const {
    TripQuote quote;
    const int w = map.width();
    const int h = map.height();
    if (w <= 0 || h <= 0) return quote;
    if (!map.inBounds(position_) || !map.isWalkable(position_)) return quote;
    if (!map.inBounds(standPos) || !map.isWalkable(standPos)) return quote;
    const std::size_t standIndex = static_cast<std::size_t>(standPos.y) * static_cast<std::size_t>(w) +
                                   static_cast<std::size_t>(standPos.x);
    if (standIndex >= tables.sumGo.size() || standIndex >= tables.sumBack.size()) return quote;

    // 去程：站在目标格上时 T_go=0 且到达冷却就是当前 moveCooldown_。
    TripTicks cdArrive = 0;
    if (standPos == position_) {
        quote.tGo = 0;
        cdArrive = std::max<TripTicks>(0, static_cast<TripTicks>(moveCooldown_));
    } else {
        const TripTicks sumGo = tables.sumGo[standIndex];
        if (sumGo >= kUnreachableTicks) return quote;
        const TripTicks firstWait = std::max<TripTicks>(1, static_cast<TripTicks>(moveCooldown_));
        quote.tGo = satAdd(firstWait, sumGo);
        if (quote.tGo >= kUnreachableTicks) return quote;
        cdArrive = satMul(tables.interval, static_cast<TripTicks>(terrainMoveCost(map.at(standPos))));
    }

    // 读条：只有已经锁定且正站在对应树格/矿工站位时才扣减已完成的 progress_。
    if (kind == WorkOption::Kind::Tree) {
        const TripTicks needed = static_cast<TripTicks>(std::max(1, resourceInfo(ResourceType::Tree).harvestTicks));
        if (hasTarget_ && claimedEntityId_ == entityId && position_ == targetPos) {
            quote.tWork = std::max<TripTicks>(1, static_cast<TripTicks>(neededTicks_) - progress_);
        } else {
            quote.tWork = needed;
        }
    } else if (kind == WorkOption::Kind::Ore) {
        const TripTicks needed = static_cast<TripTicks>(std::max(1, rcfg.minerMineTicks));
        if (hasTarget_ && hasOreClaim_ && claimedOrePos_ == targetPos && position_ == standPos) {
            quote.tWork = std::max<TripTicks>(1, static_cast<TripTicks>(neededTicks_) - progress_);
        } else {
            quote.tWork = needed;
        }
    } else if (kind == WorkOption::Kind::Construction || kind == WorkOption::Kind::Harvest ||
               kind == WorkOption::Kind::Sow) {
        // Round 2：工匠施工 / 农民收获、播种的读条全部按“本次还需要的 tick 数”精确报价
        // （由探测方按建筑剩余进度或当前格剩余读条传入；至少 1 tick，绝不 0 读条）。
        // 每 tick decide 都以当时剩余量复算 T_trip/S_req：买不起完整剩余+回程就立即回据点吃饭。
        quote.tWork = std::max<TripTicks>(1, static_cast<TripTicks>(workTicksOverride));
    } else {
        // 猎人默认免疫，不进入本门控；若特质关闭则仅计精确往返路程，不臆造战斗读条。
        quote.tWork = 0;
    }

    // 回程：据点内 1 tick 后直接交货；据点外按到达冷却在工作期间衰减后的剩余等待。
    if (base.contains(standPos)) {
        quote.tBack = 1;
    } else {
        const TripTicks sumBack = tables.sumBack[standIndex];
        if (sumBack >= kUnreachableTicks) return quote;
        const TripTicks cRet = std::max<TripTicks>(0, cdArrive - quote.tWork);
        quote.tBack = satAdd(std::max<TripTicks>(1, cRet), sumBack);
        if (quote.tBack >= kUnreachableTicks) return quote;
    }
    quote.reachable = true;
    quote.tTrip = satAdd(satAdd(quote.tGo, quote.tWork), quote.tBack);
    if (quote.tTrip >= kUnreachableTicks) return quote;
    quote.satietyRequired = 0;
    if (rcfg.satietyCostPerPoint > 0 && rcfg.satietyDrainWork > 0) {
        const TripTicks drain = satAdd(static_cast<TripTicks>(satietyDrainAccum_),
                                       satMul(quote.tTrip, static_cast<TripTicks>(rcfg.satietyDrainWork)));
        const TripTicks deltaS = drain / static_cast<TripTicks>(rcfg.satietyCostPerPoint);
        quote.satietyRequired = deltaS >= kUnreachableTicks - 1 ? kUnreachableTicks : deltaS + 1;  // 终态 satiety>=1，饱和则必然买不起
    }
    return quote;
}

Resident::WorkProbe Resident::probeWork(const GameMap& map, const ResourceField& field,
                                        const TargetClaimTable& claims, const KingdomBase& base,
                                        const ResidentConfig& rcfg,
                                        const BlockedGrid& blocked,
                                        const BuildingField* buildings,
                                        const BuildingConfig* bcfg,
                                        TravelTables* outTables) const {
    WorkProbe probe;
    if (role_ == ResidentRole::Civilian || role_ == ResidentRole::Soldier) {
        probe.unavailableReason = roleInfo(role_).noResourceReason;
        return probe;
    }
    const bool gated = !roleTraits(role_, rcfg).immuneToHungerWeakening;
    TravelTables localTables;
    TravelTables& tables = outTables != nullptr ? *outTables : localTables;
    bool tablesReady = false;
    auto ensureTables = [&]() -> const TravelTables& {
        if (!tablesReady) {
            tables = buildTravelTables(map, base, rcfg, blocked);
            tablesReady = true;
        }
        return tables;
    };
    auto isBlocked = [&blocked](const Vec2& p) { return blocked.isBlocked(p); };
    bool sawFreeCandidate = false;

    // 精确门控统一受理：不可达 -> 跳过；买不起 -> 记诊断并跳过；买得起 -> 写入精确账本字段。
    auto acceptQuote = [&](WorkOption& option, const TripQuote& quote) {
        if (!quote.reachable) return false;
        if (static_cast<TripTicks>(satiety_) < quote.satietyRequired) {
            probe.sawUnaffordable = true;
            return false;
        }
        option.tripTicks = quote.tTrip;
        option.satietyRequired = quote.satietyRequired;
        return true;
    };

    // 非免疫职业按精确 T_trip 严格更小择优（平局保留先出现者）；免疫猎人仍按曼哈顿距离。
    auto consider = [&](const WorkOption& option) {
        if (gated) {
            if (!probe.found || option.tripTicks < probe.best.tripTicks) {
                probe.found = true;
                probe.best = option;
            }
            return;
        }
        if (!probe.found || option.distance < probe.best.distance) {
            probe.found = true;
            probe.best = option;
        }
    };

    auto scanWorldEntity = [&](WorkOption::Kind kind, bool requireUnoccupied, auto&& matches) {
        for (const Resource& r : field.all()) {
            if (!matches(r)) continue;
            probe.anyResource = true;
            const OwnerId owner = claims.ownerOf(TargetKey::entity(r.id));
            if (owner != 0 && owner != id_) {
                probe.sawClaimedByOther = true;
                continue;
            }
            sawFreeCandidate = true;
            if (requireUnoccupied && blocked.isBlocked(r.position)) continue;
            WorkOption option;
            option.kind = kind;
            option.entityId = r.id;
            option.position = r.position;
            option.standPos = r.position;
            option.distance = manhattan(position_, r.position);
            if (gated) {
                const TripQuote quote = quoteTrip(map, base, rcfg, ensureTables(), kind, r.id,
                                                   r.position, r.position);
                if (!acceptQuote(option, quote)) continue;
            }
            consider(option);
        }
    };

    if (role_ == ResidentRole::Woodcutter) {
        scanWorldEntity(WorkOption::Kind::Tree, /*requireUnoccupied=*/true,
                        [](const Resource& r) { return r.type == ResourceType::Tree; });
    } else if (role_ == ResidentRole::Hunter) {
        scanWorldEntity(WorkOption::Kind::Animal, /*requireUnoccupied=*/false,
                        [](const Resource& r) { return resourceIsAnimal(r.type) && r.hp > 0; });
    } else if (role_ == ResidentRole::Miner) {  // Miner：矿格行优先；非免疫按每个可买得起站位的精确 T_trip 择优
        for (const Vec2& orePos : map.allOreTiles()) {
            if (map.at(orePos) != Tile::Ore || map.oreReserveAt(orePos) <= 0) continue;
            probe.anyResource = true;
            const OwnerId owner = claims.ownerOf(TargetKey::ore(orePos));
            if (owner != 0 && owner != id_) {
                probe.sawClaimedByOther = true;
                continue;
            }
            sawFreeCandidate = true;

            std::vector<Vec2> stands;
            for (const Vec2& d : kCardinalDirs) {
                const Vec2 s = orePos + d;
                if (!map.isWalkable(s) || blocked.isBlocked(s)) continue;
                stands.push_back(s);
            }
            sortByDistanceFrom(stands, position_);

            bool hasOreOption = false;
            WorkOption oreBest{};
            for (const Vec2& s : stands) {
                WorkOption option;
                option.kind = WorkOption::Kind::Ore;
                option.entityId = 0;
                option.position = orePos;
                option.standPos = s;
                option.distance = manhattan(position_, orePos);
                if (gated) {
                    const TripQuote quote = quoteTrip(map, base, rcfg, ensureTables(),
                                                       WorkOption::Kind::Ore, 0, orePos, s);
                    if (!acceptQuote(option, quote)) continue;
                    if (!hasOreOption || option.tripTicks < oreBest.tripTicks) {
                        oreBest = option;
                        hasOreOption = true;
                    }
                } else if (s == position_ ||
                           !findPathAvoiding(map, position_, s, isBlocked).empty()) {
                    oreBest = option;
                    hasOreOption = true;
                    break;
                }
            }
            if (!hasOreOption) continue;
            consider(oreBest);
        }
    } else if (role_ == ResidentRole::Builder) {
        // ---- 工匠：探测未被他人认领的 UnderConstruction 工地；在该建筑占地内及四邻中，
        // 枚举可通行且未被其他王国实体占用的站位，逐站位按精确往返 T_trip 择优（非免疫门控）。
        // T_work = 该建筑当前剩余施工 tick（每 tick decide 复算，买不起就立即回据点吃饭）。
        if (buildings != nullptr && bcfg != nullptr) {
            for (const Building& b : buildings->all()) {
                if (b.status != BuildingStatus::UnderConstruction) continue;
                probe.anyResource = true;
                const OwnerId owner = claims.ownerOf(TargetKey::building(b.id));
                if (owner != 0 && owner != id_) {
                    probe.sawClaimedByOther = true;
                    continue;
                }
                sawFreeCandidate = true;
                const int remaining = std::max(1, b.remainingBuildTicks());

                std::vector<Vec2> stands;
                auto addStand = [&](const Vec2& s) {
                    if (!validBuildingStand(map, b, s, isBlocked)) return;
                    if (std::find(stands.begin(), stands.end(), s) != stands.end()) return;
                    stands.push_back(s);
                };
                for (int dy = 0; dy < b.height; ++dy) {
                    for (int dx = 0; dx < b.width; ++dx) {
                        const Vec2 p{b.origin.x + dx, b.origin.y + dy};
                        addStand(p);
                        for (const Vec2& d : kCardinalDirs) {
                            const Vec2 n = p + d;
                            if (!b.contains(n)) addStand(n);
                        }
                    }
                }
                sortByDistanceFrom(stands, position_);

                for (const Vec2& s : stands) {
                    WorkOption option;
                    option.kind = WorkOption::Kind::Construction;
                    option.entityId = b.id;
                    option.position = b.origin;
                    option.standPos = s;
                    option.distance = manhattan(position_, s);
                    if (gated) {
                        const TripQuote quote = quoteTrip(map, base, rcfg, ensureTables(),
                                                           WorkOption::Kind::Construction, b.id,
                                                           b.origin, s, remaining);
                        if (!acceptQuote(option, quote)) continue;
                        consider(option);
                    } else if (s == position_ ||
                               !findPathAvoiding(map, position_, s, isBlocked).empty()) {
                        consider(option);
                        break;
                    }
                }
            }
        }
    } else if (role_ == ResidentRole::Farmer) {
        // ---- 农民：只服务自己 1 对 1 绑定的已完工农场（绑定在 decide 开头完成）。----
        // 已有背负：满载 / 无 Mature 格 -> Work 不可行（直接回据点交货）；
        // 仍有 Mature 且买得起下一格 -> 继续批量收割。
        // 无背负：优先 Mature（收获），其次 Empty（播种）；全 Growing -> 生长中，回据点休整。
        if (buildings != nullptr && bcfg != nullptr) {
            const std::uint64_t farmId = buildings->findFarmByFarmer(id_);
            const Building* farm = farmId != 0 ? buildings->findById(farmId) : nullptr;
            if (farm == nullptr || farm->type != BuildingType::Farm ||
                farm->status != BuildingStatus::Completed) {
                probe.unavailableReason = "尚未绑定已完工的农场";
            } else {
                probe.anyResource = true;
                const bool carrying = carryingAmount_ > 0;
                const int matureCount = farm->countStage(CropStage::Mature);
                const int emptyCount = farm->countStage(CropStage::Empty);
                if (carrying && carryingAmount_ >= carryCapacity_) {
                    probe.unavailableReason = "已满载，先回据点交货";
                } else if (carrying && matureCount == 0) {
                    probe.unavailableReason = "农田已无成熟作物，先回据点交货";
                } else {
                    const bool wantHarvest = matureCount > 0;
                    if (!wantHarvest && emptyCount == 0) {
                        probe.unavailableReason = "农田作物生长中";
                    } else {
                        const CropStage targetStage = wantHarvest ? CropStage::Mature : CropStage::Empty;
                        const WorkOption::Kind kind =
                            wantHarvest ? WorkOption::Kind::Harvest : WorkOption::Kind::Sow;
                        const int fullTicks = std::max(1, wantHarvest ? rcfg.farmerHarvestTicks
                                                                       : rcfg.farmerSowTicks);
                        const int area = std::clamp(farm->width * farm->height, 0, kFarmTileCount);
                        for (int idx = 0; idx < area; ++idx) {
                            if (farm->crops[static_cast<std::size_t>(idx)].stage != targetStage) continue;
                            const Vec2 tile = farm->tilePos(idx);
                            if (!map.inBounds(tile) || !map.isWalkable(tile)) continue;
                            if (blocked.isBlocked(tile)) continue;  // 未满格
                            WorkOption option;
                            option.kind = kind;
                            option.entityId = farm->id;
                            option.position = tile;
                            option.standPos = tile;
                            option.distance = manhattan(position_, tile);
                            if (gated) {
                                int remaining = fullTicks;
                                if (hasTarget_ && target_ == tile && position_ == tile &&
                                    progress_ > 0 && neededTicks_ == fullTicks) {
                                    remaining = std::max(1, fullTicks - progress_);
                                }
                                const TripQuote quote = quoteTrip(map, base, rcfg, ensureTables(), kind,
                                                                   farm->id, tile, tile, remaining);
                                if (!acceptQuote(option, quote)) continue;
                                consider(option);
                            } else if (tile == position_ ||
                                       !findPathAvoiding(map, position_, tile, isBlocked).empty()) {
                                consider(option);
                            }
                        }
                    }
                }
            }
        }
    }

    if (!probe.found && probe.unavailableReason[0] == '\0') {
        const RoleStaticInfo& info = roleInfo(role_);
        if (!probe.anyResource) {
            probe.unavailableReason = info.noResourceReason;
        } else if (!sawFreeCandidate && probe.sawClaimedByOther) {
            probe.unavailableReason = info.allClaimedReason;
        } else if (probe.sawUnaffordable) {
            probe.unavailableReason = "饱食不足以完成往返";
        } else {
            probe.unavailableReason = "无可用未锁定资源";
        }
    }
    return probe;
}

// ---------------------------------------------------------------------------
// ③④ 只读阶段：同步命令（仅据点内）-> 探测 -> 打分选择 -> 认领/释放目标
// ---------------------------------------------------------------------------
void Resident::decide(const GameMap& map, const ResourceField& field, TargetClaimTable& claims,
                      const GroupOrder& latestOrder, const KingdomBase& base,
                      const DecisionConfig& dcfg, const ResidentConfig& rcfg,
                      const std::vector<Vec2>& occupiedByOthers, bool baseHasFood,
                      BuildingField* buildings, const BuildingConfig* bcfg) {
    ++tick_;

    // 禁止心灵感应：只有站在 10x10 据点矩形内才同步本职业最新命令。
    if (base.contains(position_)) heldOrder_ = latestOrder;

    // Round 2：农民尚未绑定农场时，自动 1 对 1 绑定编号最小的未分配 Completed Farm。
    // 绑定是行为状态（写入 BuildingField 并进指纹）；之后该农民只服务自己的农场。
    if (role_ == ResidentRole::Farmer && buildings != nullptr && bcfg != nullptr &&
        buildings->findFarmByFarmer(id_) == 0) {
        const std::uint64_t farmId = buildings->findUnassignedCompletedFarm();
        if (farmId != 0) buildings->assignFarmer(farmId, id_);
    }

    BlockedGrid blocked;
    if (role_ != ResidentRole::Civilian && role_ != ResidentRole::Soldier) {
        blocked = buildBlockedGrid(map, occupiedByOthers, base, buildings, bcfg);
    }

    TravelTables sharedTables;
    const WorkProbe probe =
        probeWork(map, field, claims, base, rcfg, blocked, buildings, bcfg, &sharedTables);
    const std::vector<Candidate> candidates =
        buildAndScore(map, base, dcfg, rcfg, probe, baseHasFood);
    choose(candidates, dcfg);

    if (state_ == ResidentState::Work) {
        ensureWorkTarget(map, field, claims, base, probe, rcfg, blocked, buildings, bcfg,
                         sharedTables.sumGo.empty() ? nullptr : &sharedTables);
    } else {
        // 离开 Work（含完成后转 Return、停工回 Idle、饥饿转 Rest/Return）立即释放自己的认领。
        releaseClaim(claims);
    }
}

double Resident::selfUrgency(const ResidentConfig& cfg) const {
    // 动态注意力 B2：自身需求与血量都用线性 inverse（不再三次方压弯）。
    const double hungry = normalizeInverse(static_cast<double>(satiety_), 0.0,
                                           static_cast<double>(cfg.maxSatiety));
    const double hurt = normalizeInverse(static_cast<double>(hp_), 0.0,
                                         static_cast<double>(cfg.maxHp));
    return std::max(hungry, hurt);
}

double Resident::selfFit(ResidentState state, bool outside, const ResidentConfig& cfg) const {
    switch (state) {
        case ResidentState::Work: return 0.0;
        case ResidentState::Idle: return 0.0;
        case ResidentState::Return: {
            if (!outside) return 0.0;
            // 免疫饥饿虚弱的职业（如猎人）在野外不因饥饿空手折返（否则带不回肉，形成空跑抖动）；
            // 仅受伤时触发野外回巢，回据点有粮（肉或小麦）时再由 Rest 进食补满。
            const RoleTraits traits = roleTraits(role_, cfg);
            const double hurt = normalizeInverse(static_cast<double>(hp_), 0.0,
                                                 static_cast<double>(cfg.maxHp));
            return traits.immuneToHungerWeakening ? hurt : selfUrgency(cfg);
        }
        case ResidentState::Rest: {
            // 已在 Rest 中回血且尚未满血时保留 healFloor=0.25：
            // R7 当前 alpha=3.20 / beta=1.0 / lambda=0.20：待命期该地板贡献 3.20*0.25 = 0.80；
            // 满压期有效 alpha=2.56，仅贡献 2.56*0.25 = 0.64（低于 Work 的 0.85），切态仍由总打分决定。
            const double healFloor =
                (state_ == ResidentState::Rest && hp_ < cfg.maxHp) ? 0.25 : 0.0;
            return std::max(selfUrgency(cfg), healFloor);
        }
    }
    return 0.0;
}

std::vector<Candidate> Resident::buildAndScore(const GameMap& map, const KingdomBase& base,
                                               const DecisionConfig& dcfg,
                                               const ResidentConfig& rcfg,
                                               const WorkProbe& probe,
                                               bool baseHasFood) const {
    const bool inside = base.contains(position_);
    const bool outside = !inside;
    const bool hasCapacity = carryingAmount_ < carryCapacity_;
    const bool hasLoad = isCarrying();
    const bool passiveOrder = heldOrder_.task == GroupTask::Standby;
    // 只有 Starving 不可工作；Weakened（如猎人）仍可正常打猎/工作。
    const bool workPossible = !isStarving() && hasCapacity && probe.found;

    // 群体希望回据点：满载/背货、野外待命或无活可干。
    // Round 2 农民批量收割：背着小麦但未满载且农场仍有买得起的 Mature 格（probe.found && hasCapacity）时，
    // 不把“有负重”当作立刻回据点的理由，继续在田里收下一熟格；满载/无熟格/买不起时 probe.found=false
    // 或 hasCapacity=false，立即回到旧规则（Return 可行且吃满群体 Return=1.0）。
    const bool farmerContinuesHarvest =
        role_ == ResidentRole::Farmer && hasLoad && probe.found && hasCapacity &&
        probe.best.kind == WorkOption::Kind::Harvest;
    const bool wantsReturnForLoad = hasLoad && !farmerContinuesHarvest;
    const bool groupWantsReturn = wantsReturnForLoad || (outside && (passiveOrder || !workPossible));
    // 自身需求希望回据点（Stage 2 α 博弈）：非免疫职业野外空手饥饿，或任何职业不满血。
    const RoleTraits traits = roleTraits(role_, rcfg);
    const bool needsBaseCare =
        (!traits.immuneToHungerWeakening && satiety_ <= rcfg.hungryReturnThreshold) ||
        (hp_ < rcfg.maxHp);
    // 只有 Starving 在野外被冻结、Return 不可行；Weakened 猎人仍可归巢。
    const bool canReturn = !(isStarving() && outside) && (groupWantsReturn || (outside && needsBaseCare));

    // Stage 2/v5 Rest 可行性（买不起 = 不许赢）：
    //   1) 必须在据点内且有房（homeless_==true 时禁食禁回血，Rest 不可行）；
    //   2) 仓库有粮（肉或小麦）且饱食低于退出线（<90），或需要回血且 Healthy && satiety>0。
    //      回血只属于 Healthy：Weakened 与 Starving 均不回血（Rest 仍可进食）。
    // 空仓且满血时 Rest 不可行，保证饥饿猎人不会卡在空仓库里躺平。
    const bool needsEatInRest = !homeless_ && baseHasFood && (satiety_ < rcfg.restExitSatiety);
    const bool needsHealInRest = !homeless_ && (condition_ == ResidentCondition::Healthy) &&
                                 (satiety_ > 0) && (hp_ < rcfg.maxHp);
    const bool canRest = inside && (needsEatInRest || needsHealInRest);

    const double workDistance = probe.found ? static_cast<double>(probe.best.distance) : 0.0;
    const double maxDistance = static_cast<double>(std::max(1, map.width() + map.height()));
    // 动态注意力 B2：群体催单越急（heldOrder_.weight 越大），单位个体分给自身的有效 alpha 越小；
    // Standby 不压制（groupUrgency=0）。beta 仍按群体令的原始权重线性缩放。
    const double groupUrgency =
        (heldOrder_.task == GroupTask::Standby) ? 0.0 : clamp01(heldOrder_.weight);
    const double effectiveAlpha =
        dcfg.alpha * clamp01(1.0 - clamp01(dcfg.alphaGroupSuppression) * groupUrgency);
    const Weights weights{effectiveAlpha, dcfg.beta * heldOrder_.weight, dcfg.gamma, dcfg.delta};

    std::vector<Candidate> candidates;
    candidates.reserve(kResidentStateCount);
    for (int i = 0; i < kResidentStateCount; ++i) {
        const ResidentState state = static_cast<ResidentState>(i);
        const double selfFeature = selfFit(state, outside, rcfg);
        // 空手在野外且群体正在催活时，主动回据点不享受群体的 Return=1.0 加成，
        // 迫使 α·自身急迫度 与 β·Work(0.85) 真刀真枪竞争。
        const double groupFeature = (state == ResidentState::Return && !groupWantsReturn)
                                        ? 0.0
                                        : heldOrder_.fit(state);
        const double envFeature = 0.0;
        const double costFeature =
            (state == ResidentState::Work) ? -normalize(workDistance, 0.0, maxDistance) : 0.0;

        Candidate candidate;
        candidate.state = state;
        candidate.terms = weigh(selfFeature, groupFeature, envFeature, costFeature, weights);

        switch (state) {
            case ResidentState::Idle:
                break;
            case ResidentState::Work:
                // 只有 Starving 不可工作；Weakened 猎人仍可正常 Work 打猎。
                if (isStarving()) {
                    candidate.feasible = false;
                    candidate.note = "处于饥饿状态，无法工作";
                } else if (!hasCapacity) {
                    candidate.feasible = false;
                    candidate.note = "已满载，先回据点交货";
                } else if (!probe.found) {
                    candidate.feasible = false;
                    candidate.note = probe.unavailableReason[0] != '\0'
                                         ? probe.unavailableReason
                                         : "无可用未锁定资源";
                }
                break;
            case ResidentState::Return:
                if (isStarving() && outside) {
                    candidate.feasible = false;
                    candidate.note = "野外饥饿，原地待命";
                } else if (!canReturn) {
                    candidate.feasible = false;
                    candidate.note = hasLoad ? "-" : (outside ? "尚有可用目标，继续旧令" : "在据点内且无背负");
                }
                break;
            case ResidentState::Rest:
                if (outside) {
                    candidate.feasible = false;
                    candidate.note = "需先回据点才能进食休息";
                } else if (homeless_) {
                    candidate.feasible = false;
                    candidate.note = "无家可归，无法在据点进食休养";
                } else if (!canRest) {
                    candidate.feasible = false;
                    candidate.note = (!baseHasFood && satiety_ < rcfg.restExitSatiety && !needsHealInRest)
                                         ? "据点内无肉可吃"
                                         : "饱食与血量已充足，无需休养";
                }
                break;
        }
        candidates.push_back(candidate);
    }
    return candidates;
}

void Resident::choose(const std::vector<Candidate>& candidates, const DecisionConfig& dcfg) {
    const ResidentState previous = state_;

    double currentScore = 0.0;
    bool currentFeasible = false;
    const Candidate* best = nullptr;
    for (const Candidate& c : candidates) {
        if (c.state == state_) {
            currentScore = c.total();
            currentFeasible = c.feasible;
        }
        if (!c.feasible) continue;
        if (best == nullptr || c.total() > best->total()) best = &c;
    }
    if (best == nullptr) return;

    bool switchNow = false;
    const char* reason = "";
    if (best->state == state_) {
        reason = "已是最优";
    } else if (!currentFeasible) {
        switchNow = true;
        reason = "当前状态已不可行";
    } else if (!shouldSwitch(currentScore, best->total(), dcfg.switchMargin)) {
        reason = "优势不足切换余量";
    } else {
        switchNow = true;
        reason = "分数更高";
    }

    if (switchNow) {
        state_ = best->state;
        clearTarget();
    }

    lastCandidates_ = candidates;

    DecisionRecord record;
    record.tick = tick_;
    record.from = previous;
    record.to = state_;
    record.switched = switchNow;
    record.reason = reason;

    std::vector<double> scores;
    scores.reserve(candidates.size());
    for (const Candidate& c : candidates) scores.push_back(c.total());
    for (const Ranked& ranked : rankTop(scores, 3)) {
        record.top.push_back(candidates[ranked.index]);
    }
    lastDecision_ = record;
    ++decisionCount_;
}

// ---------------------------------------------------------------------------
// ④b 目标锁定：有效旧锁保留（猎人同步最新坐标）；否则释放旧锁后独占认领 probe 的 best。
// ---------------------------------------------------------------------------
void Resident::ensureWorkTarget(const GameMap& map, const ResourceField& field,
                                TargetClaimTable& claims, const KingdomBase& base,
                                const WorkProbe& probe,
                                const ResidentConfig& rcfg,
                                const BlockedGrid& blocked,
                                BuildingField* buildings, const BuildingConfig* bcfg,
                                const TravelTables* cachedTables) {
    if (state_ != ResidentState::Work) return;

    // 旧锁必须在本次精确账本里仍然买得起；否则立即放弃，不能凭旧进度白干到饿弱。
    const bool gated = !roleTraits(role_, rcfg).immuneToHungerWeakening;
    TravelTables localTables;
    const TravelTables* tablesPtr = cachedTables;
    if (gated && tablesPtr == nullptr) {
        localTables = buildTravelTables(map, base, rcfg, blocked);
        tablesPtr = &localTables;
    }
    const TravelTables& tables = tablesPtr != nullptr ? *tablesPtr : localTables;
    auto isBlocked = [&blocked](const Vec2& p) { return blocked.isBlocked(p); };
    auto affordable = [&](WorkOption::Kind kind, std::uint64_t entityId,
                          const Vec2& targetPos, const Vec2& standPos, int workTicks) {
        if (!gated) return true;
        const TripQuote quote = quoteTrip(map, base, rcfg, tables, kind, entityId,
                                          targetPos, standPos, workTicks);
        return quote.reachable && static_cast<TripTicks>(satiety_) >= quote.satietyRequired;
    };

    bool keep = false;
    if (role_ == ResidentRole::Woodcutter && hasTarget_ && claimedEntityId_ != 0 &&
        claims.ownerOf(TargetKey::entity(claimedEntityId_)) == id_) {
        const Resource* tree = field.findById(claimedEntityId_);
        if (tree != nullptr && tree->type == ResourceType::Tree &&
            !blocked.isBlocked(tree->position) &&
            affordable(WorkOption::Kind::Tree, tree->id, tree->position, tree->position, 0)) {
            target_ = tree->position;
            keep = true;
        }
    } else if (role_ == ResidentRole::Hunter && hasTarget_ && claimedEntityId_ != 0 &&
               claims.ownerOf(TargetKey::entity(claimedEntityId_)) == id_) {
        const Resource* prey = field.findById(claimedEntityId_);
        if (prey != nullptr && resourceIsAnimal(prey->type) && prey->hp > 0 &&
            affordable(WorkOption::Kind::Animal, prey->id, prey->position, prey->position, 0)) {
            target_ = prey->position;
            keep = true;
        }
    } else if (role_ == ResidentRole::Miner && hasTarget_ && hasOreClaim_ &&
               claims.ownerOf(TargetKey::ore(target_)) == id_) {
        const bool oreAlive = map.at(target_) == Tile::Ore && map.oreReserveAt(target_) > 0;
        const bool standValid = map.isWalkable(workStandPos_) &&
                                manhattan(workStandPos_, target_) == 1 &&
                                !blocked.isBlocked(workStandPos_);
        if (oreAlive && standValid &&
            affordable(WorkOption::Kind::Ore, 0, target_, workStandPos_, 0)) {
            keep = true;
        }
    } else if (role_ == ResidentRole::Builder && hasTarget_ && claimedEntityId_ != 0 &&
               buildings != nullptr &&
               claims.ownerOf(TargetKey::building(claimedEntityId_)) == id_) {
        // 工匠：旧工地仍 UnderConstruction、站位仍合法且在最新剩余进度下仍买得起 -> 保留旧锁继续施工。
        const Building* site = buildings->findById(claimedEntityId_);
        if (site != nullptr && site->status == BuildingStatus::UnderConstruction) {
            const bool standOk = validBuildingStand(map, *site, workStandPos_, isBlocked);
            if (standOk && affordable(WorkOption::Kind::Construction, site->id, site->origin,
                                      workStandPos_, std::max(1, site->remainingBuildTicks()))) {
                keep = true;
            }
        }
    } else if (role_ == ResidentRole::Farmer && hasTarget_ && buildings != nullptr &&
               bcfg != nullptr) {
        // 农民：自己农场的当前格仍处于预期阶段、站位未被占用且按剩余读条仍买得起 -> 保留进度继续读条。
        const std::uint64_t farmId = buildings->findFarmByFarmer(id_);
        const Building* farm = farmId != 0 ? buildings->findById(farmId) : nullptr;
        if (farm != nullptr && farm->type == BuildingType::Farm &&
            farm->status == BuildingStatus::Completed) {
            const int idx = farm->tileIndex(target_);
            if (idx >= 0) {
                const CropStage stage = farm->crops[static_cast<std::size_t>(idx)].stage;
                WorkOption::Kind kind = WorkOption::Kind::None;
                int fullTicks = 0;
                if (stage == CropStage::Mature && carryingAmount_ < carryCapacity_) {
                    kind = WorkOption::Kind::Harvest;
                    fullTicks = std::max(1, rcfg.farmerHarvestTicks);
                } else if (stage == CropStage::Empty && carryingAmount_ == 0) {
                    kind = WorkOption::Kind::Sow;
                    fullTicks = std::max(1, rcfg.farmerSowTicks);
                }
                if (kind != WorkOption::Kind::None && workStandPos_ == target_ &&
                    map.isWalkable(workStandPos_) &&
                    !blocked.isBlocked(workStandPos_)) {
                    int remaining = fullTicks;
                    if (position_ == target_ && progress_ > 0 && neededTicks_ == fullTicks) {
                        remaining = std::max(1, fullTicks - progress_);
                    }
                    if (affordable(kind, farm->id, target_, workStandPos_, remaining)) keep = true;
                }
            }
        }
    }
    if (keep) return;

    releaseClaim(claims);
    clearTarget();
    if (!probe.found) return;

    const WorkOption& choice = probe.best;
    if (choice.kind == WorkOption::Kind::Tree) {
        const Resource* tree = field.findById(choice.entityId);
        if (tree == nullptr || tree->type != ResourceType::Tree ||
            !claims.claim(TargetKey::entity(tree->id), id_)) {
            return;
        }
        claimedEntityId_ = tree->id;
        hasTarget_ = true;
        target_ = tree->position;
        workStandPos_ = tree->position;
        progress_ = 0;
        neededTicks_ = std::max(1, resourceInfo(tree->type).harvestTicks);
    } else if (choice.kind == WorkOption::Kind::Animal) {
        const Resource* prey = field.findById(choice.entityId);
        if (prey == nullptr || !resourceIsAnimal(prey->type) || prey->hp <= 0 ||
            !claims.claim(TargetKey::entity(prey->id), id_)) {
            return;
        }
        claimedEntityId_ = prey->id;
        hasTarget_ = true;
        target_ = prey->position;
        progress_ = 0;
        neededTicks_ = 1;
    } else if (choice.kind == WorkOption::Kind::Ore) {
        if (map.at(choice.position) != Tile::Ore || map.oreReserveAt(choice.position) <= 0 ||
            !claims.claim(TargetKey::ore(choice.position), id_)) {
            return;
        }
        hasOreClaim_ = true;
        claimedOrePos_ = choice.position;
        hasTarget_ = true;
        target_ = choice.position;
        workStandPos_ = choice.standPos;
        progress_ = 0;
        neededTicks_ = std::max(1, rcfg.minerMineTicks);
    } else if (choice.kind == WorkOption::Kind::Construction) {
        if (buildings == nullptr) return;
        const Building* site = buildings->findById(choice.entityId);
        if (site == nullptr || site->status != BuildingStatus::UnderConstruction ||
            !claims.claim(TargetKey::building(site->id), id_)) {
            return;
        }
        claimedEntityId_ = site->id;
        hasTarget_ = true;
        target_ = site->origin;
        workStandPos_ = choice.standPos;
        progress_ = 0;
        neededTicks_ = std::max(1, site->remainingBuildTicks());
    } else if (choice.kind == WorkOption::Kind::Harvest || choice.kind == WorkOption::Kind::Sow) {
        if (buildings == nullptr || bcfg == nullptr) return;
        const Building* farm = buildings->findById(choice.entityId);
        if (farm == nullptr || farm->type != BuildingType::Farm ||
            farm->status != BuildingStatus::Completed || farm->assignedWorkerId != id_) {
            return;
        }
        const int idx = farm->tileIndex(choice.position);
        if (idx < 0) return;
        const CropStage stage = farm->crops[static_cast<std::size_t>(idx)].stage;
        if (choice.kind == WorkOption::Kind::Harvest && stage != CropStage::Mature) return;
        if (choice.kind == WorkOption::Kind::Sow && stage != CropStage::Empty) return;
        hasTarget_ = true;
        target_ = choice.position;
        workStandPos_ = choice.standPos;
        progress_ = 0;
        neededTicks_ = std::max(1, choice.kind == WorkOption::Kind::Harvest ? rcfg.farmerHarvestTicks
                                                                           : rcfg.farmerSowTicks);
        // 农民不占用 TargetClaimTable：1 对 1 绑定（assignedWorkerId）已保证自有农场独占。
        claimedEntityId_ = 0;
    } else {
        return;
    }
}

// ---------------------------------------------------------------------------
// ⑤ 执行阶段
// ---------------------------------------------------------------------------
void Resident::settlePhysiology(const ResidentConfig& rcfg, const KingdomBase& base,
                                TargetClaimTable& claims, ActionResult& result) {
    // 只有“据点内且处于 Idle”按 1× 消耗；其余一切状态与位置（Work/Return/Rest 及野外）一律 3×。
    const bool isBaseIdle = base.contains(position_) && state_ == ResidentState::Idle;
    const int drain = isBaseIdle ? std::max(0, rcfg.satietyDrainIdle)
                                 : std::max(0, rcfg.satietyDrainWork);
    const int cost = std::max(1, rcfg.satietyCostPerPoint);

    if (satiety_ > 0) {
        satietyDrainAccum_ += drain;
        while (satietyDrainAccum_ >= cost && satiety_ > 0) {
            satietyDrainAccum_ -= cost;
            --satiety_;
        }
    }

    if (satiety_ <= 0) {
        const RoleTraits traits = roleTraits(role_, rcfg);
        if (traits.immuneToHungerWeakening) {
            // 免疫职业（如猎人）：首次饿到 0 进入 Weakened，而非 Starving。
            // 绝不因饥饿扣血、不打断 Work 打猎与 Return 归巢；Weakened 期间不回血（actRest 只认 Healthy）。
            if (condition_ != ResidentCondition::Weakened) {
                condition_ = ResidentCondition::Weakened;
                result.enteredWeakened = true;
            }
            starveDamageCooldown_ = 0;
            satietyDrainAccum_ = 0;
        } else if (condition_ != ResidentCondition::Starving) {
            // 非免疫职业首次饿到 0：进入 Starving；当 tick 只装填倒计时，不扣血、不递减。
            condition_ = ResidentCondition::Starving;
            result.enteredStarving = true;
            starveDamageCooldown_ = std::max(1, rcfg.starveDamageIntervalTicks);
            // Work 中立即停工：释放认领、清目标并转 Idle（据点在当 tick 动作阶段按 Idle 待命）。
            if (state_ == ResidentState::Work) {
                releaseClaim(claims);
                clearTarget();
                state_ = ResidentState::Idle;
            }
        } else {
            // 已处于 Starving：倒计时到期扣血（v5 移除 minHpFloor，允许降至 0 触发死亡）。
            if (starveDamageCooldown_ > 0) --starveDamageCooldown_;
            if (starveDamageCooldown_ <= 0) {
                const int before = hp_;
                hp_ = std::max(0, hp_ - std::max(0, rcfg.starveDamageAmount));
                if (hp_ < before) result.tookStarveDamage = true;
                starveDamageCooldown_ = std::max(1, rcfg.starveDamageIntervalTicks);
            }
        }
    }

    // v5 无家可归惩罚：全员平等（含免疫饥饿扣血的猎人与 4 元老），每 tick 固定扣血直至死亡。
    if (homeless_ && hp_ > 0) {
        const int dmg = std::max(0, rcfg.homelessDamagePerTick);
        if (dmg > 0) {
            const int before = hp_;
            hp_ = std::max(0, hp_ - dmg);
            if (hp_ < before) result.tookHomelessDamage = true;
        }
    }

    if (hp_ <= 0 && state_ == ResidentState::Work) {
        releaseClaim(claims);
        clearTarget();
        state_ = ResidentState::Idle;
    }
}

int Resident::applyMeal(CarryResource foodType, const ResidentConfig& rcfg) {
    int restore = 0;
    switch (foodType) {
        case CarryResource::Meat:
            // 肉：基础 rcfg.meatSatietyRestore(+5)；猎人职业特质 2x(+10)。
            restore = std::max(0, roleTraits(role_, rcfg).meatSatietyRestore);
            break;
        case CarryResource::Wheat:
            // 小麦：全员一致 +rcfg.wheatSatietyRestore（硬约束 +3），与职业无关。
            restore = std::max(0, rcfg.wheatSatietyRestore);
            break;
        case CarryResource::None:
        case CarryResource::Wood:
        case CarryResource::Iron:
            return 0;  // 非法口粮：不改饱食/三态/冷却
    }
    const int before = satiety_;
    satiety_ = std::min(rcfg.maxSatiety, satiety_ + restore);
    if (satiety_ > 0) {
        // 无论之前是 Weakened 还是 Starving，只要进食使饱食 >0 就立刻恢复 Healthy。
        condition_ = ResidentCondition::Healthy;
        starveDamageCooldown_ = 0;
    }
    eatCooldown_ = rcfg.eatCooldownTicks;
    return satiety_ - before;
}

MemberReport Resident::makeMemberReport(const ResidentConfig& rcfg, bool insideBase,
                                        bool boundToFarm) const {
    MemberReport report;
    report.id = id_;
    report.group = groupOf(role_);
    report.specialty = specialtyOf(role_);
    report.satiety = satiety_;
    report.maxSatiety = rcfg.maxSatiety;
    report.condition = condition_;
    report.homeless = homeless_;
    report.reassignable = !roleLocked_ && insideBase && !isCarrying() && !boundToFarm;
    return report;
}

ActionResult Resident::execute(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                               const ResidentConfig& rcfg, const KingdomBase& base,
                               const std::vector<Vec2>& occupiedByOthers,
                               BuildingField* buildings, const BuildingConfig* bcfg) {
    if (moveCooldown_ > 0) --moveCooldown_;
    if (attackCooldown_ > 0) --attackCooldown_;
    if (eatCooldown_ > 0) --eatCooldown_;

    ActionResult result;
    settlePhysiology(rcfg, base, claims, result);
    if (hp_ <= 0) {
        // 已死亡：跳过本 tick 所有动作与吃粮申请，等待内核 ⑥-1a 原子移除与清理。
        return result;
    }

    if (state_ != ResidentState::Rest) restHealAccum_ = 0;

    const bool inside = base.contains(position_);
    // 野外饥饿（仅 Starving）：原地待命，不移动、不工作、不归巢（扣血已在上面结算）。
    // Weakened（如猎人）不冻结：照常执行 Work 打猎 / Return 归巢。
    if (!(isStarving() && !inside)) {
        const bool needsBlockedGrid =
            (state_ == ResidentState::Work && role_ != ResidentRole::Civilian &&
             role_ != ResidentRole::Soldier) ||
            (state_ == ResidentState::Return && !inside);
        BlockedGrid blocked;
        if (needsBlockedGrid) {
            blocked = buildBlockedGrid(map, occupiedByOthers, base, buildings, bcfg);
        }
        ActionResult action;
        switch (state_) {
            case ResidentState::Idle:
                break;
            case ResidentState::Rest:
                action = actRest(rcfg, base);
                break;
            case ResidentState::Return:
                action = actReturn(map, claims, rcfg, base, blocked);
                break;
            case ResidentState::Work:
                switch (role_) {
                    case ResidentRole::Woodcutter:
                        action = actWorkWoodcutter(map, field, claims, rcfg, blocked);
                        break;
                    case ResidentRole::Hunter:
                        action = actWorkHunter(map, field, claims, rcfg, blocked);
                        break;
                    case ResidentRole::Miner:
                        action = actWorkMiner(map, claims, rcfg, blocked);
                        break;
                    case ResidentRole::Builder:
                        action = actWorkBuilder(map, claims, rcfg, blocked, buildings, bcfg);
                        break;
                    case ResidentRole::Farmer:
                        action = actWorkFarmer(map, claims, rcfg, blocked, buildings, bcfg);
                        break;
                    case ResidentRole::Civilian:
                    case ResidentRole::Soldier:
                        break;
                }
                break;
        }
        result.deliveredType = action.deliveredType;
        result.deliveredAmount = action.deliveredAmount;
        result.treeFell = action.treeFell;
        result.preyKilled = action.preyKilled;
        result.oreMined = action.oreMined;
        result.oreDepleted = action.oreDepleted;
        result.healedInRest = action.healedInRest;
        result.farmConstructed = action.farmConstructed;
        result.houseConstructed = action.houseConstructed;
        result.cropSowed = action.cropSowed;
        result.cropHarvested = action.cropHarvested;
    }

    // ⑤ 吃粮申请：仅据点内 Idle/Rest、存活、有房（!homeless_）、冷却结束、饱食度 <= 触发线。
    // 这里只申报“想吃一份粮”，不扣库存、不加饱食度；等 ⑥-2 按职业优先级权威扣肉/小麦后回调 applyMeal。
    if (!homeless_ && hp_ > 0 && base.contains(position_) &&
        (state_ == ResidentState::Idle || state_ == ResidentState::Rest) &&
        eatCooldown_ == 0 && satiety_ <= rcfg.eatTriggerSatiety) {
        result.requestEatFood = true;
    }
    return result;
}

ActionResult Resident::actRest(const ResidentConfig& rcfg, const KingdomBase& base) {
    ActionResult result;
    // 回血只允许 !homeless_ && Healthy && satiety>0 && hp<maxHp；无家可归、Weakened、Starving 均不回血。
    if (!homeless_ && base.contains(position_) && condition_ == ResidentCondition::Healthy &&
        satiety_ > 0 && hp_ < rcfg.maxHp) {
        ++restHealAccum_;
        const int interval = std::max(1, rcfg.restHealIntervalTicks);
        if (restHealAccum_ >= interval) {
            restHealAccum_ -= interval;
            const int before = hp_;
            hp_ = std::min(rcfg.maxHp, hp_ + std::max(0, rcfg.restHealAmount));
            if (hp_ > before) result.healedInRest = true;
        }
    } else {
        restHealAccum_ = 0;
    }
    return result;
}

ActionResult Resident::actWorkWoodcutter(GameMap& map, ResourceField& field,
                                         TargetClaimTable& claims, const ResidentConfig& rcfg,
                                         const BlockedGrid& blocked) {
    ActionResult result;
    if (!hasTarget_ || claimedEntityId_ == 0) return result;
    const Resource* tree = field.findById(claimedEntityId_);
    if (tree == nullptr || tree->type != ResourceType::Tree) {
        abandonWork(claims);
        return result;
    }
    target_ = tree->position;

    if (position_ == target_) {
        ++progress_;
        if (progress_ >= neededTicks_) {
            result.treeFell = true;
            const int yield = resourceInfo(ResourceType::Tree).yieldAmount;
            field.removeById(claimedEntityId_);
            finishWorkAndReturn(claims, CarryResource::Wood, yield);
        }
        return result;
    }

    if (moveCooldown_ > 0) return result;
    stepToward(map, target_, rcfg, blocked);
    return result;
}

ActionResult Resident::actWorkHunter(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                                     const ResidentConfig& rcfg,
                                     const BlockedGrid& blocked) {
    ActionResult result;
    if (!hasTarget_ || claimedEntityId_ == 0) return result;
    const Resource* prey = field.findById(claimedEntityId_);
    if (prey == nullptr || !resourceIsAnimal(prey->type) || prey->hp <= 0) {
        abandonWork(claims);
        return result;
    }
    target_ = prey->position;

    if (manhattan(position_, target_) <= 1) {
        if (attackCooldown_ > 0) return result;
        int outYield = 0;
        if (!field.damageById(claimedEntityId_, attack_, outYield)) {
            abandonWork(claims);
            return result;
        }
        attackCooldown_ = std::max(1, rcfg.hunterAttackIntervalTicks);
        if (outYield > 0) {
            result.preyKilled = true;
            finishWorkAndReturn(claims, CarryResource::Meat, outYield);
        }
        return result;
    }

    if (moveCooldown_ > 0) return result;
    if (!blocked.isBlocked(target_)) {
        stepToward(map, target_, rcfg, blocked);
        return result;
    }
    // 猎物格已满：走到它相邻未满格继续接近。
    std::vector<Vec2> goals;
    for (const Vec2& d : kCardinalDirs) {
        const Vec2 n = target_ + d;
        if (!map.isWalkable(n) || blocked.isBlocked(n)) continue;
        goals.push_back(n);
    }
    sortByDistanceFrom(goals, position_);
    for (const Vec2& goal : goals) {
        if (stepToward(map, goal, rcfg, blocked)) break;
    }
    return result;
}

ActionResult Resident::actWorkMiner(GameMap& map, TargetClaimTable& claims,
                                    const ResidentConfig& rcfg,
                                    const BlockedGrid& blocked) {
    ActionResult result;
    if (!hasTarget_ || !hasOreClaim_) return result;
    const Vec2 orePos = target_;
    if (map.at(orePos) != Tile::Ore || map.oreReserveAt(orePos) <= 0) {
        abandonWork(claims);
        return result;
    }

    if (!(position_ == workStandPos_)) {
        if (moveCooldown_ > 0) return result;
        if (manhattan(workStandPos_, orePos) != 1 || !map.isWalkable(workStandPos_) ||
            blocked.isBlocked(workStandPos_)) {
            abandonWork(claims);
            return result;
        }
        stepToward(map, workStandPos_, rcfg, blocked);
        return result;
    }

    ++progress_;
    if (progress_ >= neededTicks_) {
        const int actual = map.mineOreAt(orePos, map.oreYieldPerMine());
        if (actual > 0) {
            result.oreMined = true;
            result.oreDepleted = (map.at(orePos) != Tile::Ore || map.oreReserveAt(orePos) <= 0);
            finishWorkAndReturn(claims, CarryResource::Iron, actual);
        } else {
            abandonWork(claims);
        }
    }
    return result;
}

ActionResult Resident::actWorkBuilder(GameMap& map, TargetClaimTable& claims,
                                      const ResidentConfig& rcfg,
                                      const BlockedGrid& blocked,
                                      BuildingField* buildings, const BuildingConfig* /*bcfg*/) {
    ActionResult result;
    if (buildings == nullptr) return result;
    if (!hasTarget_ || claimedEntityId_ == 0) return result;
    Building* site = buildings->findById(claimedEntityId_);
    if (site == nullptr || site->status != BuildingStatus::UnderConstruction) {
        abandonWork(claims);
        return result;
    }

    auto isBlocked = [&blocked](const Vec2& p) { return blocked.isBlocked(p); };
    if (position_ != workStandPos_) {
        if (moveCooldown_ > 0) return result;
        if (!validBuildingStand(map, *site, workStandPos_, isBlocked)) {
            abandonWork(claims);
            return result;
        }
        stepToward(map, workStandPos_, rcfg, blocked);
        return result;
    }

    // 已站上工地：每 tick 推进 1 点施工进度；进度保存在建筑上，任何时刻折返都不丢失。
    ++progress_;
    const BuildingType completedType = site->type;
    if (buildings->advanceConstruction(site->id, 1)) {
        // 完工当 tick：按建筑类型置事件标记 + 释放工地认领 + 清目标（下 tick 无工地自动回据点）。
        if (completedType == BuildingType::House) {
            result.houseConstructed = true;
        } else {
            result.farmConstructed = true;
        }
        releaseClaim(claims);
        clearTarget();
        state_ = ResidentState::Return;
    }
    return result;
}

ActionResult Resident::actWorkFarmer(GameMap& map, TargetClaimTable& claims,
                                    const ResidentConfig& rcfg,
                                    const BlockedGrid& blocked,
                                    BuildingField* buildings, const BuildingConfig* bcfg) {
    ActionResult result;
    if (buildings == nullptr || bcfg == nullptr) return result;
    if (!hasTarget_) return result;
    const std::uint64_t farmId = buildings->findFarmByFarmer(id_);
    const Building* farm = farmId != 0 ? buildings->findById(farmId) : nullptr;
    if (farm == nullptr || farm->type != BuildingType::Farm ||
        farm->status != BuildingStatus::Completed) {
        abandonWork(claims);
        return result;
    }
    const int idx = farm->tileIndex(target_);
    if (idx < 0) {
        abandonWork(claims);
        return result;
    }
    const CropStage stage = farm->crops[static_cast<std::size_t>(idx)].stage;
    if (stage != CropStage::Mature && stage != CropStage::Empty) {
        abandonWork(claims);
        return result;
    }

    if (position_ != workStandPos_) {
        if (moveCooldown_ > 0) return result;
        if (!map.inBounds(workStandPos_) || !map.isWalkable(workStandPos_) ||
            blocked.isBlocked(workStandPos_)) {
            abandonWork(claims);
            return result;
        }
        stepToward(map, workStandPos_, rcfg, blocked);
        return result;
    }

    ++progress_;
    if (progress_ < std::max(1, neededTicks_)) return result;

    if (stage == CropStage::Mature) {
        if (!buildings->harvestTile(farmId, target_)) {
            abandonWork(claims);
            return result;
        }
        result.cropHarvested = true;
        carryingType_ = CarryResource::Wheat;
        carryingAmount_ += std::max(0, bcfg->wheatYieldPerTile);
        if (carryingAmount_ >= carryCapacity_) {
            // 背满：立刻结束本趟并转 Return，回据点整份交货。
            finishWorkAndReturn(claims, CarryResource::Wheat, 0);
        } else {
            // 未满：清目标留在 Work，下 tick 重新按精确 T_trip 择优收获下一熟格（批量收割）。
            releaseClaim(claims);
            clearTarget();
        }
    } else {  // Empty：播种完成，清目标继续播下一空地。
        if (!buildings->sowTile(farmId, target_)) {
            abandonWork(claims);
            return result;
        }
        result.cropSowed = true;
        releaseClaim(claims);
        clearTarget();
    }
    return result;
}

void Resident::deliverAtBase(ActionResult& result) {
    if (isCarrying()) {
        result.deliveredType = carryingType_;
        result.deliveredAmount = carryingAmount_;
    }
    carryingType_ = CarryResource::None;
    carryingAmount_ = 0;
    clearTarget();
}

ActionResult Resident::actReturn(GameMap& map, TargetClaimTable& claims, const ResidentConfig& rcfg,
                                 const KingdomBase& base,
                                 const BlockedGrid& blocked) {
    ActionResult result;
    if (base.contains(position_)) {
        releaseClaim(claims);
        deliverAtBase(result);
        return result;
    }
    if (moveCooldown_ > 0) return result;

    std::vector<Vec2> slots;
    for (int y = base.minY(); y <= base.maxY(); ++y) {
        for (int x = base.minX(); x <= base.maxX(); ++x) {
            const Vec2 slot{x, y};
            if (!map.inBounds(slot) || !map.isWalkable(slot)) continue;
            if (blocked.isBlocked(slot)) continue;
            slots.push_back(slot);
        }
    }
    if (slots.empty()) return result;
    sortByDistanceFrom(slots, position_);
    for (const Vec2& slot : slots) {
        if (stepToward(map, slot, rcfg, blocked)) break;
    }
    if (base.contains(position_)) {
        releaseClaim(claims);
        deliverAtBase(result);
    }
    return result;
}

bool Resident::stepToward(const GameMap& map, const Vec2& goal, const ResidentConfig& rcfg,
                          const BlockedGrid& blocked) {
    auto isBlocked = [&blocked](const Vec2& p) { return blocked.isBlocked(p); };
    const std::vector<Vec2> path = findPathAvoiding(map, position_, goal, isBlocked);
    if (path.empty()) return false;

    const Vec2 next = path.front();
    // 执行层二次硬校验：目标格绝不允许超出容量上限（普通格 1 人，完工住房格 4 人）。
    if (blocked.isBlocked(next) || !map.isWalkable(next)) return false;
    const int cost = terrainMoveCost(map.at(next));
    if (cost <= 0) return false;

    position_ = next;
    moveCooldown_ = std::max(1, rcfg.moveIntervalTicks) * cost;
    return true;
}

void Resident::mixInto(Fingerprint& fp) const {
    fp.mix(id_);
    fp.mix(static_cast<int>(role_));
    fp.mix(roleLocked_ ? 1 : 0);
    fp.mix(attack_);
    fp.mix(attackCooldown_);

    fp.mix(position_.x);
    fp.mix(position_.y);
    fp.mix(static_cast<int>(state_));

    fp.mix(target_.x);
    fp.mix(target_.y);
    fp.mix(hasTarget_ ? 1 : 0);
    fp.mix(progress_);
    fp.mix(neededTicks_);

    fp.mix(hp_);
    fp.mix(satiety_);
    fp.mix(armor_);

    // v4/v5 生理状态：一个都不能漏。
    fp.mix(satietyDrainAccum_);
    fp.mix(starveDamageCooldown_);
    fp.mix(eatCooldown_);
    fp.mix(restHealAccum_);
    fp.mix(static_cast<int>(condition_));
    fp.mix(homeless_ ? 1 : 0);

    fp.mix(moveCooldown_);

    fp.mix(static_cast<int>(heldOrder_.task));
    mixDouble(fp, heldOrder_.weight);
    fp.mix(static_cast<int>(carryingType_));
    fp.mix(carryingAmount_);
    fp.mix(carryCapacity_);

    fp.mix(claimedEntityId_);
    fp.mix(hasOreClaim_ ? 1 : 0);
    fp.mix(claimedOrePos_.x);
    fp.mix(claimedOrePos_.y);
    fp.mix(workStandPos_.x);
    fp.mix(workStandPos_.y);
}

}  // namespace tk
