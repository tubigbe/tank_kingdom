// ============================================================================
// resident.cpp —— 个体层：伐木工 / 猎人 / 矿工 三职业共用四状态骨架（v4 Stage 2 Round 1）
// ============================================================================
#include "resident.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <limits>
#include <queue>
#include <utility>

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
}};

static_assert(static_cast<int>(ResidentRole::Woodcutter) == 0, "kRoleTable 顺序：Woodcutter");
static_assert(static_cast<int>(ResidentRole::Hunter) == 1, "kRoleTable 顺序：Hunter");
static_assert(static_cast<int>(ResidentRole::Miner) == 2, "kRoleTable 顺序：Miner");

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

bool hasOccupied(const Vec2& p, const std::vector<Vec2>& occupiedByOthers) {
    return std::find(occupiedByOthers.begin(), occupiedByOthers.end(), p) !=
           occupiedByOthers.end();
}

std::vector<Vec2> findPathAvoiding(const GameMap& map, const Vec2& from, const Vec2& to,
                                   const std::vector<Vec2>& occupiedByOthers) {
    return map.findPath(from, to, [&](const Vec2& p) {
        if (hasOccupied(p, occupiedByOthers)) return 0;
        return Resident::terrainMoveCost(map.at(p));
    });
}

}  // namespace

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
            t.attackIntervalTicks = std::max(1, rcfg.hunterAttackIntervalTicks);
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
    }
    return t;
}

const char* residentRoleName(ResidentRole role) { return roleInfo(role).name; }
const char* residentStateName(ResidentState state) { return infoOf(state).name; }
const char* residentStateGlyph(ResidentState state) { return &infoOf(state).glyph; }
Color residentStateColor(ResidentState state) { return infoOf(state).color; }

const char* residentConditionName(ResidentCondition condition) {
    switch (condition) {
        case ResidentCondition::Healthy: return "Healthy";
        case ResidentCondition::Weakened: return "Weakened";
    }
    return "?";
}

const char* carryResourceName(CarryResource resource) {
    switch (resource) {
        case CarryResource::None: return "None";
        case CarryResource::Wood: return "Wood";
        case CarryResource::Meat: return "Meat";
        case CarryResource::Iron: return "Iron";
    }
    return "?";
}

Resident::Resident(const Vec2& spawn, const ResidentConfig& cfg, ResidentRole role,
                   std::uint64_t id)
    : id_(id == 0 ? 1u : id),
      role_(role),
      position_(spawn),
      hp_(cfg.maxHp),
      satiety_(cfg.maxSatiety),
      armor_(cfg.maxArmor) {
    const RoleTraits traits = roleTraits(role_, cfg);
    attack_ = traits.attack;
    carryCapacity_ = traits.carryCapacity;
    weakened_ = (satiety_ <= 0 && !traits.immuneToHungerWeakening);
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

bool Resident::occupiedByOther(const Vec2& p, const std::vector<Vec2>& occupiedByOthers) {
    return hasOccupied(p, occupiedByOthers);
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

// ---------------------------------------------------------------------------
// ④a 目标探测：只看世界 + 认领表 + 其他王国实体当前占位；不修改任何东西。
// 严格跳过他人已认领目标；本职业自己的有效旧锁视为可用。
// 非免疫职业另按“精确物理往返饱食门控”过滤：只有 satiety_ >= S_req 的目标/站位
// 才买得起，并在买得起的集合中按 T_trip 严格更小择优（零人为缓冲）。
// ---------------------------------------------------------------------------
Resident::TravelTables Resident::buildTravelTables(const GameMap& map, const KingdomBase& base,
                                                   const ResidentConfig& rcfg,
                                                   const std::vector<Vec2>& occupiedByOthers) const {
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
            if (hasOccupied(v, occupiedByOthers)) continue;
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
            if (!map.inBounds(p) || !map.isWalkable(p)) continue;
            const std::size_t pi = indexOf(p);
            if (tables.sumBack[pi] != 0) {
                tables.sumBack[pi] = 0;
                open.push({0, pi});
            }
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
                                         const Vec2& targetPos, const Vec2& standPos) const {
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
                                        const std::vector<Vec2>& occupiedByOthers) const {
    WorkProbe probe;
    const bool gated = !roleTraits(role_, rcfg).immuneToHungerWeakening;
    TravelTables tables;
    if (gated) tables = buildTravelTables(map, base, rcfg, occupiedByOthers);
    bool sawFreeCandidate = false;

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
            if (requireUnoccupied && occupiedByOther(r.position, occupiedByOthers)) continue;
            WorkOption option;
            option.kind = kind;
            option.entityId = r.id;
            option.position = r.position;
            option.standPos = r.position;
            option.distance = manhattan(position_, r.position);
            if (gated) {
                const TripQuote quote = quoteTrip(map, base, rcfg, tables, kind, r.id,
                                                   r.position, r.position);
                if (!quote.reachable) continue;
                if (static_cast<TripTicks>(satiety_) < quote.satietyRequired) {
                    probe.sawUnaffordable = true;
                    continue;
                }
                option.tripTicks = quote.tTrip;
                option.satietyRequired = quote.satietyRequired;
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
    } else {  // Miner：矿格行优先；非免疫按每个可买得起站位的精确 T_trip 择优，免疫回退旧可达规则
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
                if (!map.isWalkable(s) || occupiedByOther(s, occupiedByOthers)) continue;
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
                    const TripQuote quote = quoteTrip(map, base, rcfg, tables,
                                                       WorkOption::Kind::Ore, 0, orePos, s);
                    if (!quote.reachable) continue;
                    if (static_cast<TripTicks>(satiety_) < quote.satietyRequired) {
                        probe.sawUnaffordable = true;
                        continue;
                    }
                    option.tripTicks = quote.tTrip;
                    option.satietyRequired = quote.satietyRequired;
                    if (!hasOreOption || option.tripTicks < oreBest.tripTicks) {
                        oreBest = option;
                        hasOreOption = true;
                    }
                } else if (s == position_ ||
                           !findPathAvoiding(map, position_, s, occupiedByOthers).empty()) {
                    oreBest = option;
                    hasOreOption = true;
                    break;
                }
            }
            if (!hasOreOption) continue;
            if (gated) {
                if (!probe.found || oreBest.tripTicks < probe.best.tripTicks) {
                    probe.found = true;
                    probe.best = oreBest;
                }
            } else if (!probe.found || oreBest.distance < probe.best.distance) {
                probe.found = true;
                probe.best = oreBest;
            }
        }
    }

    if (!probe.found) {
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
                      const std::vector<Vec2>& occupiedByOthers, bool baseHasMeat) {
    ++tick_;

    // 禁止心灵感应：只有站在 10x10 据点矩形内才同步本职业最新命令。
    if (base.contains(position_)) heldOrder_ = latestOrder;

    const WorkProbe probe = probeWork(map, field, claims, base, rcfg, occupiedByOthers);
    const std::vector<Candidate> candidates =
        buildAndScore(map, base, dcfg, rcfg, probe, baseHasMeat);
    choose(candidates, dcfg);

    if (state_ == ResidentState::Work) {
        ensureWorkTarget(map, field, claims, base, probe, rcfg, occupiedByOthers);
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
            // 仅受伤时触发野外回巢，回据点有肉时再由 Rest 吃肉补满。
            const RoleTraits traits = roleTraits(role_, cfg);
            const double hurt = normalizeInverse(static_cast<double>(hp_), 0.0,
                                                 static_cast<double>(cfg.maxHp));
            return traits.immuneToHungerWeakening ? hurt : selfUrgency(cfg);
        }
        case ResidentState::Rest: {
            // 已在 Rest 中回血且尚未满血时保留 healFloor=0.25：
            // 待命期 0.40 + 1.5*0.25 = 0.775 > Idle 0.700；
            // 满压期有效 alpha=0.60，0.60*0.25 = 0.150 << Work 0.850。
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
                                               bool baseHasMeat) const {
    const bool inside = base.contains(position_);
    const bool outside = !inside;
    const bool hasCapacity = carryingAmount_ < carryCapacity_;
    const bool hasLoad = isCarrying();
    const bool passiveOrder = heldOrder_.task == GroupTask::Standby;
    const bool workPossible = !weakened_ && hasCapacity && probe.found;

    // 群体希望回据点：满载/背货、野外待命或无活可干。
    const bool groupWantsReturn = hasLoad || (outside && (passiveOrder || !workPossible));
    // 自身需求希望回据点（Stage 2 α 博弈）：非免疫职业野外空手饥饿，或任何职业不满血。
    const RoleTraits traits = roleTraits(role_, rcfg);
    const bool needsBaseCare =
        (!traits.immuneToHungerWeakening && satiety_ <= rcfg.hungryReturnThreshold) ||
        (hp_ < rcfg.maxHp);
    const bool canReturn = !(weakened_ && outside) && (groupWantsReturn || (outside && needsBaseCare));

    // Stage 2 Rest 可行性（买不起 = 不许赢）：
    //   1) 必须在据点内；
    //   2) 仓库有肉且饱食低于退出线（<90），或需要回血且饱食 > 0。
    // 空仓且满血时 Rest 不可行，保证饥饿猎人不会卡在空仓库里躺平。
    const bool needsEatInRest = baseHasMeat && (satiety_ < rcfg.restExitSatiety);
    const bool needsHealInRest = (hp_ < rcfg.maxHp) && (satiety_ > 0);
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
                // 虚弱优先级最高：只要 weakened_ 为真，无论是否满载/有没有目标都不可工作。
                if (weakened_) {
                    candidate.feasible = false;
                    candidate.note = "虚弱饥饿，无法工作";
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
                if (weakened_ && outside) {
                    candidate.feasible = false;
                    candidate.note = "野外虚弱，原地待命";
                } else if (!canReturn) {
                    candidate.feasible = false;
                    candidate.note = hasLoad ? "-" : (outside ? "尚有可用目标，继续旧令" : "在据点内且无背负");
                }
                break;
            case ResidentState::Rest:
                if (outside) {
                    candidate.feasible = false;
                    candidate.note = "需先回据点才能进食休息";
                } else if (!canRest) {
                    candidate.feasible = false;
                    candidate.note = (!baseHasMeat && satiety_ < rcfg.restExitSatiety && !needsHealInRest)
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
                                const std::vector<Vec2>& occupiedByOthers) {
    if (state_ != ResidentState::Work) return;

    // 旧锁必须在本次精确账本里仍然买得起；否则立即放弃，不能凭旧进度白干到饿弱。
    const bool gated = !roleTraits(role_, rcfg).immuneToHungerWeakening;
    TravelTables tables;
    if (gated) tables = buildTravelTables(map, base, rcfg, occupiedByOthers);
    auto affordable = [&](WorkOption::Kind kind, std::uint64_t entityId,
                          const Vec2& targetPos, const Vec2& standPos) {
        if (!gated) return true;
        const TripQuote quote = quoteTrip(map, base, rcfg, tables, kind, entityId,
                                          targetPos, standPos);
        return quote.reachable && static_cast<TripTicks>(satiety_) >= quote.satietyRequired;
    };

    bool keep = false;
    if (role_ == ResidentRole::Woodcutter && hasTarget_ && claimedEntityId_ != 0 &&
        claims.ownerOf(TargetKey::entity(claimedEntityId_)) == id_) {
        const Resource* tree = field.findById(claimedEntityId_);
        if (tree != nullptr && tree->type == ResourceType::Tree &&
            !occupiedByOther(tree->position, occupiedByOthers) &&
            affordable(WorkOption::Kind::Tree, tree->id, tree->position, tree->position)) {
            target_ = tree->position;
            keep = true;
        }
    } else if (role_ == ResidentRole::Hunter && hasTarget_ && claimedEntityId_ != 0 &&
               claims.ownerOf(TargetKey::entity(claimedEntityId_)) == id_) {
        const Resource* prey = field.findById(claimedEntityId_);
        if (prey != nullptr && resourceIsAnimal(prey->type) && prey->hp > 0 &&
            affordable(WorkOption::Kind::Animal, prey->id, prey->position, prey->position)) {
            target_ = prey->position;
            keep = true;
        }
    } else if (role_ == ResidentRole::Miner && hasTarget_ && hasOreClaim_ &&
               claims.ownerOf(TargetKey::ore(target_)) == id_) {
        const bool oreAlive = map.at(target_) == Tile::Ore && map.oreReserveAt(target_) > 0;
        const bool standValid = map.isWalkable(workStandPos_) &&
                                manhattan(workStandPos_, target_) == 1 &&
                                !occupiedByOther(workStandPos_, occupiedByOthers);
        if (oreAlive && standValid &&
            affordable(WorkOption::Kind::Ore, 0, target_, workStandPos_)) {
            keep = true;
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
            // 猎人特质：不会因饥饿进入虚弱或扣血，可继续正常打猎与归巢。
            weakened_ = false;
            starveDamageCooldown_ = 0;
            satietyDrainAccum_ = 0;
            return;
        }

        if (!weakened_) {
            weakened_ = true;
            result.enteredWeakened = true;
            starveDamageCooldown_ = std::max(1, rcfg.starveDamageIntervalTicks);
            if (state_ == ResidentState::Work) {
                releaseClaim(claims);
                clearTarget();
                state_ = ResidentState::Idle;
            }
        } else {
            if (starveDamageCooldown_ > 0) --starveDamageCooldown_;
            if (starveDamageCooldown_ <= 0) {
                const int before = hp_;
                hp_ = std::max(rcfg.minHpFloor, hp_ - std::max(0, rcfg.starveDamageAmount));
                if (hp_ < before) result.tookStarveDamage = true;
                starveDamageCooldown_ = std::max(1, rcfg.starveDamageIntervalTicks);
            }
        }
    }
}

int Resident::applyMeal(const ResidentConfig& rcfg) {
    const RoleTraits traits = roleTraits(role_, rcfg);
    const int before = satiety_;
    satiety_ = std::min(rcfg.maxSatiety, satiety_ + traits.meatSatietyRestore);
    if (satiety_ > 0) {
        weakened_ = false;
        starveDamageCooldown_ = 0;
    }
    eatCooldown_ = rcfg.eatCooldownTicks;
    return satiety_ - before;
}

ResidentStatusReport Resident::makeStatusReport(const ResidentConfig& rcfg) const {
    const RoleTraits traits = roleTraits(role_, rcfg);
    ResidentStatusReport report;
    report.residentId = id_;
    report.satiety = satiety_;
    report.maxSatiety = rcfg.maxSatiety;
    report.hp = hp_;
    report.maxHp = rcfg.maxHp;
    report.weakened = weakened_;
    report.meatSatietyRestore = traits.meatSatietyRestore;
    return report;
}

ActionResult Resident::execute(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                               const ResidentConfig& rcfg, const KingdomBase& base,
                               const std::vector<Vec2>& occupiedByOthers) {
    if (moveCooldown_ > 0) --moveCooldown_;
    if (attackCooldown_ > 0) --attackCooldown_;
    if (eatCooldown_ > 0) --eatCooldown_;

    ActionResult result;
    settlePhysiology(rcfg, base, claims, result);

    if (state_ != ResidentState::Rest) restHealAccum_ = 0;

    const bool inside = base.contains(position_);
    // 野外虚弱：原地待命，不移动、不工作、不归巢（扣血已在上面结算）。
    if (!(weakened_ && !inside)) {
        ActionResult action;
        switch (state_) {
            case ResidentState::Idle:
                break;
            case ResidentState::Rest:
                action = actRest(rcfg, base);
                break;
            case ResidentState::Return:
                action = actReturn(map, claims, rcfg, base, occupiedByOthers);
                break;
            case ResidentState::Work:
                switch (role_) {
                    case ResidentRole::Woodcutter:
                        action = actWorkWoodcutter(map, field, claims, rcfg, occupiedByOthers);
                        break;
                    case ResidentRole::Hunter:
                        action = actWorkHunter(map, field, claims, rcfg, occupiedByOthers);
                        break;
                    case ResidentRole::Miner:
                        action = actWorkMiner(map, claims, rcfg, occupiedByOthers);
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
    }

    // ⑤ 吃生肉申请：仅据点内 Idle/Rest、冷却结束、饱食度 <= 触发线。
    // 这里只申报，不扣库存、不加饱食度；等 ⑥ 内核确认扣掉 1 块肉后回调 applyMeal。
    if (base.contains(position_) &&
        (state_ == ResidentState::Idle || state_ == ResidentState::Rest) &&
        eatCooldown_ == 0 && satiety_ <= rcfg.eatTriggerSatiety) {
        result.requestEatMeat = true;
    }
    return result;
}

ActionResult Resident::actRest(const ResidentConfig& rcfg, const KingdomBase& base) {
    ActionResult result;
    if (base.contains(position_) && satiety_ > 0 && hp_ < rcfg.maxHp) {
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
    if (satiety_ >= rcfg.restExitSatiety && hp_ >= rcfg.maxHp) {
        // Rest 退出由下一次 choose() 的可行性即时判定（饱食/血量充足时 Rest 不可行），
        // 不再保留任何完成标记或承诺期。
    }
    return result;
}

ActionResult Resident::actWorkWoodcutter(GameMap& map, ResourceField& field,
                                         TargetClaimTable& claims, const ResidentConfig& rcfg,
                                         const std::vector<Vec2>& occupiedByOthers) {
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
    stepToward(map, target_, rcfg, occupiedByOthers);
    return result;
}

ActionResult Resident::actWorkHunter(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                                     const ResidentConfig& rcfg,
                                     const std::vector<Vec2>& occupiedByOthers) {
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
    if (!occupiedByOther(target_, occupiedByOthers)) {
        stepToward(map, target_, rcfg, occupiedByOthers);
        return result;
    }
    // 猎物格恰好被队友占着：走到它相邻的空格继续接近（仍不侵占队友格）。
    std::vector<Vec2> goals;
    for (const Vec2& d : kCardinalDirs) {
        const Vec2 n = target_ + d;
        if (!map.isWalkable(n) || occupiedByOther(n, occupiedByOthers)) continue;
        goals.push_back(n);
    }
    sortByDistanceFrom(goals, position_);
    for (const Vec2& goal : goals) {
        if (stepToward(map, goal, rcfg, occupiedByOthers)) break;
    }
    return result;
}

ActionResult Resident::actWorkMiner(GameMap& map, TargetClaimTable& claims,
                                    const ResidentConfig& rcfg,
                                    const std::vector<Vec2>& occupiedByOthers) {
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
            occupiedByOther(workStandPos_, occupiedByOthers)) {
            abandonWork(claims);
            return result;
        }
        stepToward(map, workStandPos_, rcfg, occupiedByOthers);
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
                                 const std::vector<Vec2>& occupiedByOthers) {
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
            if (occupiedByOther(slot, occupiedByOthers)) continue;
            slots.push_back(slot);
        }
    }
    if (slots.empty()) return result;
    sortByDistanceFrom(slots, position_);
    for (const Vec2& slot : slots) {
        if (stepToward(map, slot, rcfg, occupiedByOthers)) break;
    }
    if (base.contains(position_)) {
        releaseClaim(claims);
        deliverAtBase(result);
    }
    return result;
}

bool Resident::stepToward(const GameMap& map, const Vec2& goal, const ResidentConfig& rcfg,
                          const std::vector<Vec2>& occupiedByOthers) {
    const std::vector<Vec2> path = findPathAvoiding(map, position_, goal, occupiedByOthers);
    if (path.empty()) return false;

    const Vec2 next = path.front();
    // 执行层二次硬校验：目标格绝不允许被任何其他王国实体占用。
    if (occupiedByOther(next, occupiedByOthers) || !map.isWalkable(next)) return false;
    const int cost = terrainMoveCost(map.at(next));
    if (cost <= 0) return false;

    position_ = next;
    moveCooldown_ = std::max(1, rcfg.moveIntervalTicks) * cost;
    return true;
}

void Resident::mixInto(Fingerprint& fp) const {
    fp.mix(id_);
    fp.mix(static_cast<int>(role_));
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

    // v4 生理状态：一个都不能漏。
    fp.mix(satietyDrainAccum_);
    fp.mix(starveDamageCooldown_);
    fp.mix(eatCooldown_);
    fp.mix(restHealAccum_);
    fp.mix(weakened_ ? 1 : 0);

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
