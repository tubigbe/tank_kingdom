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
     "尚未绑定已完工的农场或树场", "已完工农场/树场均已被其他农民绑定"},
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

// v6 Round 2：工作造物通用判定（已完成 Farm / TreeFarm）与农民按绑定造物取参数。
bool isCompletedWorkBuilding(const Building& b) {
    return buildingInfo(b.type).category == BuildingCategory::Work &&
           b.status == BuildingStatus::Completed;
}

bool isTreeFarmBuilding(const Building& b) { return b.type == BuildingType::TreeFarm; }

int farmerHarvestTicksFor(const Building& b, const ResidentConfig& rcfg) {
    return std::max(1, isTreeFarmBuilding(b) ? rcfg.farmerTreeHarvestTicks
                                              : rcfg.farmerHarvestTicks);
}

int farmerSowTicksFor(const ResidentConfig& rcfg) { return std::max(1, rcfg.farmerSowTicks); }

int farmerEffectiveCarryCap(const Building& b, const ResidentConfig& rcfg,
                            int baseCarryCapacity) {
    return isTreeFarmBuilding(b) ? std::max(1, rcfg.farmerTreeCarryCapacity) : baseCarryCapacity;
}

CarryResource farmerCargoFor(const Building& b) {
    return isTreeFarmBuilding(b) ? CarryResource::Wood : CarryResource::Wheat;
}

int farmerYieldPerTileFor(const Building& b, const BuildingConfig& bcfg) {
    return std::max(0, isTreeFarmBuilding(b) ? bcfg.treeFarmYieldPerTile : bcfg.wheatYieldPerTile);
}

// 通用站位合法性（居民造物住房沿用）：界内可走、未达容量上限（普通格 1 人 / 完工住房格 4 人），
// 且在建筑占地内或与其某格正交相邻。工匠按建筑类型分派的入口见 validBuilderStand（工作造物只允许中心格）。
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

// 工作造物施工站位唯一：占地中心格 origin + (width/2, height/2)
// （Farm 3x3 => origin+(1,1)；TreeFarm 2x3 => origin+(1,1)）。
Vec2 builderRequiredStandPos(const Building& b) {
    return Vec2{b.origin.x + b.width / 2, b.origin.y + b.height / 2};
}

// 工匠站位合法性（按建筑类型分派；候选探测 / 保留旧目标 / 首次接单 / 执行校验共用同一口径）：
//   * 工作造物（Farm / TreeFarm）：唯一合法站位是中心格，且须界内、可走、未满格；
//     占地内其余格与四邻一律非法。
//   * 居民造物（1x1 House）：原样沿用 validBuildingStand（占地内任意格或与其正交相邻），不收窄。
template <typename BlockedFn>
bool validBuilderStand(const GameMap& map, const Building& b, const Vec2& s,
                       BlockedFn&& isBlocked) {
    if (buildingInfo(b.type).category == BuildingCategory::Work) {
        return s == builderRequiredStandPos(b) && map.inBounds(s) && map.isWalkable(s) &&
               !isBlocked(s);
    }
    return validBuildingStand(map, b, s, isBlocked);
}

// 工匠候选站位（按建筑类型分派）：
//   * 工作造物（Farm / TreeFarm）：只产出中心格这一个候选（被占 / 不可走时为空），不再枚举其余占地格或四邻；
//     不可达由调用方 quoteTrip 的精确往返报价过滤，不在这里另立标准。
//   * 非工作造物（House）：保留旧的“占地内每格 + 其四邻（不与占地重复）”枚举顺序，调用方再按距离排序。
template <typename BlockedFn>
std::vector<Vec2> builderStandCandidates(const GameMap& map, const Building& b,
                                         BlockedFn&& isBlocked) {
    std::vector<Vec2> stands;
    auto addStand = [&](const Vec2& s) {
        if (!validBuilderStand(map, b, s, isBlocked)) return;
        if (std::find(stands.begin(), stands.end(), s) != stands.end()) return;
        stands.push_back(s);
    };
    if (buildingInfo(b.type).category == BuildingCategory::Work) {
        addStand(builderRequiredStandPos(b));
        return stands;
    }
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
    return stands;
}

// ---- v6 Round 3：工匠修复的边缘相邻站位工具 ----
// 合法修复站位：严格在造物占地外、在地图内且可通行、无人占位/未满格，并且与占地内至少一格
// 曼哈顿距离恰为 1（即造物外缘四邻格；与农场/树场的中心施工站位完全不同）。
template <typename BlockedFn>
bool validRepairStandImpl(const GameMap& map, const Building& b, const Vec2& pos,
                          BlockedFn&& isBlocked) {
    if (b.contains(pos)) return false;
    if (!map.inBounds(pos) || !map.isWalkable(pos) || isBlocked(pos)) return false;
    for (const Vec2& d : kCardinalDirs) {
        if (b.contains(pos + d)) return true;
    }
    return false;
}

// 按 y 升序 -> x 升序枚举造物外缘外扩 1 格的包围盒内全部合法修复站位（无重复）。
template <typename BlockedFn>
std::vector<Vec2> repairStandCandidatesImpl(const GameMap& map, const Building& b,
                                            BlockedFn&& isBlocked) {
    std::vector<Vec2> stands;
    for (int y = b.origin.y - 1; y <= b.origin.y + b.height; ++y) {
        for (int x = b.origin.x - 1; x <= b.origin.x + b.width; ++x) {
            const Vec2 p{x, y};
            if (validRepairStandImpl(map, b, p, isBlocked)) stands.push_back(p);
        }
    }
    return stands;
}

// ---- v6 Round 3：工匠“新建 vs 修复”动态打分（无硬阈值、无硬优先级）----
// proximity = 1 / (1 + T_trip / refTicks)，T_trip 越小（越近/读条越短）越高，范围 (0, 1]。
double taskProximity(long long tripTicks, int refTicks) {
    const double ref = static_cast<double>(std::max(1, refTicks));
    const double trip = static_cast<double>(std::max(0LL, tripTicks));
    return 1.0 / (1.0 + trip / ref);
}

double constructionPriorityScore(const Building& site, long long tripTicks,
                                 const BuildingConfig& bcfg) {
    const double progressRatio = std::clamp(
        static_cast<double>(site.buildProgress) /
            static_cast<double>(std::max(1, site.buildNeeded)),
        0.0, 1.0);
    return bcfg.buildUrgencyWeight *
               (bcfg.buildBaseUrgency + bcfg.buildProgressBonus * progressRatio) +
           bcfg.buildProximityWeight * taskProximity(tripTicks, bcfg.builderTaskDistanceRefTicks);
}

double repairPriorityScore(const Building& site, long long tripTicks, const BuildingConfig& bcfg) {
    const double missing = static_cast<double>(std::max(0, site.maxHp - site.hp));
    const double damageSeverity =
        std::clamp(missing / static_cast<double>(std::max(1, site.maxHp)), 0.0, 1.0);
    return bcfg.repairDamageWeight * damageSeverity +
           bcfg.repairProximityWeight * taskProximity(tripTicks, bcfg.builderTaskDistanceRefTicks);
}

// 修复往返饱食门控的 T_work：把当前缺口修满预计需要的 tick 数（至少 1 tick）。
int repairEstimatedTicks(const Building& site, const BuildingConfig& bcfg) {
    const long long hpPerTick = static_cast<long long>(std::max(1, bcfg.repairHpPerTick));
    const long long missing = static_cast<long long>(std::max(0, site.maxHp - site.hp));
    const long long ticks = (missing + hpPerTick - 1) / hpPerTick;
    return static_cast<int>(std::clamp(ticks, 1LL, 2147483647LL));
}

template <typename BlockedFn>
std::vector<Vec2> findPathAvoiding(const GameMap& map, const Vec2& from, const Vec2& to,
                                   BlockedFn&& isBlocked) {
    return map.findPath(from, to, [&](const Vec2& p) {
        if (isBlocked(p)) return 0;
        return Resident::terrainMoveCost(map.at(p));
    });
}

// v6 Round 6：士兵从当前位置到据点 10x10 内最近可通行格的步行耗时（平地 2 tick/格、水里 4；
// 返回含首步冷却的完整估算；据点内返回 0；不可达返回 -1）。
long long soldierTicksToNearestBase(const GameMap& map, const KingdomBase& base, const Vec2& from,
                                    const ResidentConfig& rcfg) {
    if (base.contains(from)) return 0;
    if (!map.inBounds(from) || !map.isWalkable(from)) return -1;
    const int w = map.width();
    const int h = map.height();
    if (w <= 0 || h <= 0) return -1;
    const std::size_t cells = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    constexpr long long kInf = std::numeric_limits<long long>::max() / 4;
    std::vector<long long> dist(cells, kInf);
    using QueueItem = std::pair<long long, std::size_t>;
    std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>> open;
    auto indexOf = [w](const Vec2& p) {
        return static_cast<std::size_t>(p.y) * static_cast<std::size_t>(w) +
               static_cast<std::size_t>(p.x);
    };
    const long long interval = std::max(1, rcfg.moveIntervalTicks);
    const std::size_t start = indexOf(from);
    dist[start] = 0;
    open.push({0, start});
    while (!open.empty()) {
        const QueueItem top = open.top();
        open.pop();
        const long long du = top.first;
        const std::size_t ui = top.second;
        if (du != dist[ui]) continue;
        const Vec2 u{static_cast<int>(ui % static_cast<std::size_t>(w)),
                     static_cast<int>(ui / static_cast<std::size_t>(w))};
        if (base.contains(u)) return du;
        for (const Vec2& d : kCardinalDirs) {
            const Vec2 v = u + d;
            if (!map.inBounds(v) || !map.isWalkable(v)) continue;
            const int factor = Resident::terrainMoveCost(map.at(v));
            if (factor <= 0) continue;
            const long long cand = du + interval * factor;
            const std::size_t vi = indexOf(v);
            if (cand < dist[vi]) {
                dist[vi] = cand;
                open.push({cand, vi});
            }
        }
    }
    return -1;
}

}  // namespace

bool Resident::validRepairStand(const GameMap& map, const Building& building, const Vec2& pos,
                                const std::function<bool(const Vec2&)>& isBlocked) {
    return validRepairStandImpl(map, building, pos, isBlocked);
}

std::vector<Vec2> Resident::repairStandCandidates(
    const GameMap& map, const Building& building,
    const std::function<bool(const Vec2&)>& isBlocked) {
    return repairStandCandidatesImpl(map, building, isBlocked);
}

bool Resident::isRepairingWork() const { return workKind_ == WorkOption::Kind::Repair; }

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

RoleTraits roleTraits(ResidentRole role, const ResidentConfig& rcfg, const CombatConfig& combat) {
    RoleTraits t;
    t.info = &roleInfo(role);
    const int baseMeatRestore = std::max(0, rcfg.meatSatietyRestore);
    // v6 Round 4 统一伤害表（唯一基准 CombatConfig）：
    //   猎人 20 / 其余工人 4 / 士兵 20（预留）/ 平民 0。负重、免疫与生肉恢复仍读 rcfg。
    const int workerAttack = std::max(0, combat.workerAttack);
    switch (role) {
        case ResidentRole::Woodcutter:
            t.attack = workerAttack;
            t.carryCapacity = std::max(0, rcfg.carryCapacity);
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
        case ResidentRole::Hunter:
            t.attack = std::max(0, combat.hunterAttack);
            t.carryCapacity = std::max(0, rcfg.hunterCarryCapacity);
            t.immuneToHungerWeakening = rcfg.hunterImmuneToHungerWeakening;
            t.meatSatietyRestore =
                baseMeatRestore * std::max(1, rcfg.hunterMeatSatietyMultiplier);
            break;
        case ResidentRole::Miner:
            t.attack = workerAttack;
            t.carryCapacity = std::max(0, rcfg.minerCarryCapacity);
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
        case ResidentRole::Builder:
            // 工匠：修一切建筑；非免疫，饱食消耗 1x/3x、Starving 扣血与精确门控与普通工人完全一致。
            t.attack = workerAttack;
            t.carryCapacity = 1;
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
        case ResidentRole::Farmer:
            // 农民：1 对 1 种收自有农场；非免疫，饱食消耗 1x/3x、Starving 扣血与精确门控与普通工人一致。
            t.attack = workerAttack;
            t.carryCapacity = std::max(0, rcfg.farmerCarryCapacity);
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
        case ResidentRole::Civilian:
            // 平民：不可攻击（0），不参与生产采集，背负上限 0，非免疫。
            t.attack = std::max(0, combat.civilianAttack);
            t.carryCapacity = 0;
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
        case ResidentRole::Soldier:
            // 士兵（预留骨架）：本轮不改士兵本体，仅按统一伤害表预留攻击力配置位。
            t.attack = std::max(0, combat.soldierAttack);
            t.carryCapacity = 0;
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
    }
    return t;
}

int maxHpForRole(ResidentRole role, const ResidentConfig& rcfg) {
    // v6 Round 6：士兵 150，其余职业 100（取 rcfg.maxHp）；负数配置钳制为 1。
    if (role == ResidentRole::Soldier) return std::max(1, rcfg.soldierMaxHp);
    return std::max(1, rcfg.maxHp);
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
                   std::uint64_t id, bool roleLocked, const CombatConfig& combat)
    : id_(id == 0 ? 1u : id),
      role_(role),
      roleLocked_(roleLocked),
      position_(spawn),
      hp_(maxHpForRole(role, cfg)),
      satiety_(cfg.maxSatiety),
      armor_(cfg.maxArmor) {
    const RoleTraits traits = roleTraits(role_, cfg, combat);
    attack_ = traits.attack;
    carryCapacity_ = traits.carryCapacity;
    // 初始饱食 <=0：免疫饥饿扣血的职业直接以 Weakened 开局，非免疫职业以 Starving 开局。
    if (satiety_ <= 0) {
        condition_ = traits.immuneToHungerWeakening ? ResidentCondition::Weakened
                                                    : ResidentCondition::Starving;
    }
}

bool Resident::reassignRole(ResidentRole newRole, const ResidentConfig& rcfg,
                            TargetClaimTable& claims, BuildingField* buildings,
                            const CombatConfig& combat) {
    // v6 Round 6 §1.1 不可逆性：士兵绝不转为任何其他职业（硬禁，先于一切其它判定）。
    if (role_ == ResidentRole::Soldier) return false;
    // 猎人是开局限定特殊职业：绝不作为任何转职来源（含不可转士兵），即使夹具未锁职。
    if (role_ == ResidentRole::Hunter) return false;
    // 初始 4 元老终身锁职；猎人是开局限定特殊职业，永不分配给新增人口；背货中不转职（不丢货）。
    if (roleLocked_) return false;
    if (newRole == ResidentRole::Hunter) return false;
    if (newRole == role_) return false;
    const bool toSoldier = newRole == ResidentRole::Soldier;
    // 士兵强转允许清空正在背负的货物（已绑定农民可被直接强转；不残留绑定/认领/货物）。
    if (isCarrying() && !toSoldier) return false;
    if (toSoldier) {
        carryingType_ = CarryResource::None;
        carryingAmount_ = 0;
    }

    releaseClaim(claims);
    if (role_ == ResidentRole::Farmer && buildings != nullptr) {
        buildings->unassignFarmer(id_);
    }

    role_ = newRole;
    const RoleTraits traits = roleTraits(role_, rcfg, combat);
    attack_ = traits.attack;
    carryCapacity_ = traits.carryCapacity;
    attackCooldown_ = 0;
    clearTarget();
    if (toSoldier) {
        // v6 Round 6 §1.1：转化当刻最大生命值提升至 soldierMaxHp，并按差值同步提升当前 HP
        // （满血居民 100 -> 150/150；受伤者保留同等损伤比例）。士兵专属状态全部初始化为 Alert。
        const int newMax = maxHpForRole(ResidentRole::Soldier, rcfg);
        const int baseMax = std::max(1, rcfg.maxHp);
        hp_ = std::clamp(hp_ + (newMax - baseMax), 0, newMax);
        homeless_ = false;  // 士兵豁免无家可归（§1.6 方案 B）
        satietyDrainAccum_ = 0;
        starveDamageCooldown_ = 0;
        eatCooldown_ = 0;
        restHealAccum_ = 0;
        moveCooldown_ = 0;
        soldierState_ = SoldierState::Alert;
        prevSoldierState_ = SoldierState::Alert;
        carriedFood_ = 0;
        combatTargetMonsterId_ = 0;
        missionKind_ = SoldierMissionKind::Patrol;
        alertZoneId_ = -1;
        patrolRouteTicks_ = 0;
        patrolWaypointIndex_ = 0;
        patrolWaypoints_.clear();
        soldierResupplyBlockedEmpty_ = false;
        state_ = ResidentState::Idle;
    } else if (state_ != ResidentState::Rest) {
        state_ = ResidentState::Idle;
    }
    return true;
}

// v6 Round 4：内核 ⑥ 权威战斗伤害落盘（怪物打居民）。只扣血，不做移除/释放认领；
// hp<=0 的原子清理由 tickWorld ⑥-1a 与饿死/无房死走同一路径完成。
int Resident::applyCombatDamage(int amount) {
    const int before = std::max(0, hp_);
    hp_ = std::max(0, before - std::max(0, amount));
    return before - hp_;
}

void Resident::applySoldierAssignment(const SoldierAssignment& assignment) {
    if (role_ != ResidentRole::Soldier) return;
    missionKind_ = assignment.kind;
    alertZoneId_ = assignment.zoneId;
    patrolRouteTicks_ = std::max(0, assignment.routeTicks);
    patrolWaypoints_ = assignment.waypoints;
    patrolWaypointIndex_ = 0;
}

void Resident::finishSoldierResupply(int actualAdded) {
    if (role_ != ResidentRole::Soldier) return;
    soldierResupplyBlockedEmpty_ = (actualAdded <= 0);
    soldierState_ = SoldierState::Alert;
    prevSoldierState_ = SoldierState::Alert;
    combatTargetMonsterId_ = 0;
}

int Resident::resupplyFromStock(int& stockWheat, int& stockMeat, int& wheatEatenTotal,
                                int& meatEatenTotal, int target, const ResidentConfig& rcfg) {
    if (role_ != ResidentRole::Soldier || hp_ <= 0) return 0;
    const int maxSatiety = std::max(0, rcfg.maxSatiety);
    const int pouchCap = std::max(0, rcfg.soldierFoodPouchCap);
    const int wheatRestore = std::max(0, rcfg.wheatSatietyRestore);
    const int meatRestore = std::max(0, rcfg.meatSatietyRestore);
    const int clampedTarget = std::clamp(target, 0, pouchCap);
    const int satietyBefore = satiety_;
    const int carriedBefore = carriedFood_;

    auto feedSelfToFull = [&](bool useMeat) {
        int& stock = useMeat ? stockMeat : stockWheat;
        int& eaten = useMeat ? meatEatenTotal : wheatEatenTotal;
        const int restore = useMeat ? meatRestore : wheatRestore;
        while (stock > 0 && satiety_ < maxSatiety) {
            --stock;
            ++eaten;
            satiety_ = std::min(maxSatiety, satiety_ + restore);
        }
    };
    // ⑥-2b 权威顺序：先扣小麦（+3）再扣肉（+5），优先把自身饱食补满 100。
    feedSelfToFull(/*useMeat=*/false);
    feedSelfToFull(/*useMeat=*/true);
    if (satiety_ > 0) {
        // 士兵从 Starving/Weakened 被喂回 >0 立即恢复 Healthy（与 applyMeal 同口径）。
        condition_ = ResidentCondition::Healthy;
        starveDamageCooldown_ = 0;
    }
    // 再补随身粮袋至 target：同样先小麦后肉，允许溢出但封顶 pouchCap（能补多少补多少）。
    auto fillPouch = [&](bool useMeat) {
        int& stock = useMeat ? stockMeat : stockWheat;
        int& eaten = useMeat ? meatEatenTotal : wheatEatenTotal;
        const int restore = useMeat ? meatRestore : wheatRestore;
        while (stock > 0 && carriedFood_ < clampedTarget) {
            --stock;
            ++eaten;
            carriedFood_ = std::min(pouchCap, carriedFood_ + restore);
        }
    };
    fillPouch(/*useMeat=*/false);
    fillPouch(/*useMeat=*/true);
    return (satiety_ - satietyBefore) + (carriedFood_ - carriedBefore);
}

void Resident::recordCombatInjury() {
    if (role_ == ResidentRole::Soldier || hp_ <= 0) return;
    hasRecentCombatInjury_ = true;
    lastInjuryPos_ = position_;
}

void Resident::acknowledgeInjuryReport() {
    hasRecentCombatInjury_ = false;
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
    workKind_ = WorkOption::Kind::None;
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
    } else if (kind == WorkOption::Kind::Construction || kind == WorkOption::Kind::Repair ||
               kind == WorkOption::Kind::Harvest || kind == WorkOption::Kind::Sow) {
        // Round 2：工匠施工 / 农民收获、播种的读条全部按“本次还需要的 tick 数”精确报价
        // （由探测方按建筑剩余进度或当前格剩余读条传入；至少 1 tick，绝不 0 读条）。
        // Round 3：工匠修复同样按本次预计修复 tick 数（至少 1）精确报价。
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
                                        TravelTables* outTables, int availWood,
                                        int availIron) const {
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
        // ---- 工匠（v6 Round 3）：在同一候选集合中同时枚举全部可行的
        //   * Construction：未被他人认领的 UnderConstruction 工地（Farm/TreeFarm 只认中心格；House 沿用旧站位），
        //     T_work = 剩余施工 tick；
        //   * Repair：已开工/已完工且受损（0 < hp < maxHp）的造物，只枚举占地外缘相邻可通行格，
        //     T_work = 预计修满所需 tick 数（至少 1）。
        // 动态打分自由竞争（无硬阈值/无硬优先级）：
        //   Repair       = repairDamageWeight * damageSeverity + repairProximityWeight * proximity
        //   Construction = buildUrgencyWeight * (buildBaseUrgency + buildProgressBonus * progressRatio)
        //                  + buildProximityWeight * proximity
        // 分数严格更高者胜；同分按 tripTicks 升序 -> entityId 升序 -> 确定性枚举顺序。
        // 买不起 = 根本不许赢：satiety 不足的候选不进分；修复材料不足（quoteRepairTick 不能修）不入候选。
        // 无受损造物时只剩 Construction，且进度为 0 时分数与 T_trip 单调负相关，保持既有行为。
        if (buildings != nullptr && bcfg != nullptr) {
            bool hasBuilderBest = false;
            WorkOption builderBest{};
            bool sawRepairMaterialShortage = false;
            auto betterBuilderOption = [](const WorkOption& candidate, const WorkOption& incumbent) {
                if (candidate.score > incumbent.score) return true;
                if (candidate.score < incumbent.score) return false;
                if (candidate.tripTicks != incumbent.tripTicks) {
                    return candidate.tripTicks < incumbent.tripTicks;
                }
                if (candidate.entityId != incumbent.entityId) {
                    return candidate.entityId < incumbent.entityId;
                }
                // 同分/同往返/同建筑：保留先出现者（建筑 id 升序；站位由近到远、y/x 确定排序）。
                return false;
            };
            auto considerBuilder = [&](const WorkOption& option) {
                if (!hasBuilderBest || betterBuilderOption(option, builderBest)) {
                    builderBest = option;
                    hasBuilderBest = true;
                }
            };
            for (const Building& b : buildings->all()) {
                if (b.status == BuildingStatus::UnderConstruction) {
                    probe.anyResource = true;
                    const OwnerId owner = claims.ownerOf(TargetKey::building(b.id));
                    if (owner != 0 && owner != id_) {
                        probe.sawClaimedByOther = true;
                    } else {
                        sawFreeCandidate = true;
                        const int remaining = std::max(1, b.remainingBuildTicks());
                        std::vector<Vec2> stands = builderStandCandidates(map, b, isBlocked);
                        sortByDistanceFrom(stands, position_);
                        for (const Vec2& s : stands) {
                            WorkOption option;
                            option.kind = WorkOption::Kind::Construction;
                            option.entityId = b.id;
                            option.position = b.origin;
                            option.standPos = s;
                            option.distance = manhattan(position_, s);
                            const TripQuote quote = quoteTrip(
                                map, base, rcfg, ensureTables(), WorkOption::Kind::Construction,
                                b.id, b.origin, s, remaining);
                            if (!acceptQuote(option, quote)) continue;
                            option.score = constructionPriorityScore(b, option.tripTicks, *bcfg);
                            considerBuilder(option);
                        }
                    }
                }
                if (b.status != BuildingStatus::Planned && b.hp > 0 && b.isDamaged()) {
                    probe.anyResource = true;
                    const OwnerId owner = claims.ownerOf(TargetKey::building(b.id));
                    if (owner != 0 && owner != id_) {
                        probe.sawClaimedByOther = true;
                        continue;
                    }
                    sawFreeCandidate = true;
                    const int missingHp = b.maxHp - b.hp;
                    const BuildingField::RepairTickQuote materialQuote =
                        BuildingField::quoteRepairTick(b.type, missingHp, availWood, availIron,
                                                       *bcfg);
                    if (!materialQuote.canRepair()) {
                        // 买不起修复材料：不加入可行候选（工匠不出门白跑），仅记录诊断原因。
                        sawRepairMaterialShortage = true;
                        continue;
                    }
                    std::vector<Vec2> stands = repairStandCandidates(map, b, isBlocked);
                    sortByDistanceFrom(stands, position_);
                    const int repairTicks = repairEstimatedTicks(b, *bcfg);
                    for (const Vec2& s : stands) {
                        WorkOption option;
                        option.kind = WorkOption::Kind::Repair;
                        option.entityId = b.id;
                        option.position = b.origin;
                        option.standPos = s;
                        option.distance = manhattan(position_, s);
                        const TripQuote trip =
                            quoteTrip(map, base, rcfg, ensureTables(), WorkOption::Kind::Repair,
                                      b.id, b.origin, s, repairTicks);
                        if (!acceptQuote(option, trip)) continue;
                        option.score = repairPriorityScore(b, option.tripTicks, *bcfg);
                        considerBuilder(option);
                    }
                }
            }
            if (hasBuilderBest) {
                probe.found = true;
                probe.best = builderBest;
            } else if (probe.unavailableReason[0] == '\0' && sawRepairMaterialShortage) {
                probe.unavailableReason = "修复材料不足";
            }
        }
    } else if (role_ == ResidentRole::Farmer) {
        // ---- 农民：只服务自己 1 对 1 绑定的已完工工作造物（Farm / TreeFarm；绑定在 decide 开头完成）。----
        // 已有背负：满载 / 无 Mature 格 -> Work 不可行（直接回据点交货）；
        // 仍有 Mature 且买得起下一格 -> 继续批量收割。
        // 无背负：优先 Mature（收获），其次 Empty（播种）；全 Growing -> 生长中，回据点休整。
        if (buildings != nullptr && bcfg != nullptr) {
            const std::uint64_t farmId = buildings->findFarmByFarmer(id_);
            const Building* farm = farmId != 0 ? buildings->findById(farmId) : nullptr;
            if (farm == nullptr || !isCompletedWorkBuilding(*farm)) {
                probe.unavailableReason = "尚未绑定已完工的农场或树场";
            } else {
                probe.anyResource = true;
                const bool treeFarm = isTreeFarmBuilding(*farm);
                const CarryResource cargo = farmerCargoFor(*farm);
                const int effectiveCarryCap =
                    farmerEffectiveCarryCap(*farm, rcfg, carryCapacity_);
                const bool carrying = carryingAmount_ > 0;
                const int matureCount = farm->countStage(CropStage::Mature);
                const int emptyCount = farm->countStage(CropStage::Empty);
                if (carrying && carryingAmount_ >= effectiveCarryCap) {
                    probe.unavailableReason = "已满载，先回据点交货";
                } else if (carrying && carryingType_ != cargo) {
                    probe.unavailableReason = "背负非本场产物，先回据点交货";
                } else if (carrying && matureCount == 0) {
                    probe.unavailableReason =
                        treeFarm ? "树场已无成熟树，先回据点交货" : "农田已无成熟作物，先回据点交货";
                } else {
                    const bool wantHarvest = matureCount > 0;
                    if (!wantHarvest && emptyCount == 0) {
                        probe.unavailableReason = treeFarm ? "树场树苗生长中" : "农田作物生长中";
                    } else {
                        const CropStage targetStage = wantHarvest ? CropStage::Mature : CropStage::Empty;
                        const WorkOption::Kind kind =
                            wantHarvest ? WorkOption::Kind::Harvest : WorkOption::Kind::Sow;
                        const int fullTicks = wantHarvest ? farmerHarvestTicksFor(*farm, rcfg)
                                                          : farmerSowTicksFor(rcfg);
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
                      BuildingField* buildings, const BuildingConfig* bcfg, int availWood,
                      int availIron) {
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
    const WorkProbe probe = probeWork(map, field, claims, base, rcfg, blocked, buildings, bcfg,
                                      &sharedTables, availWood, availIron);
    const std::vector<Candidate> candidates =
        buildAndScore(map, base, dcfg, rcfg, probe, baseHasFood);
    choose(candidates, dcfg);

    if (state_ == ResidentState::Work) {
        ensureWorkTarget(map, field, claims, base, probe, rcfg, blocked, buildings, bcfg,
                         sharedTables.sumGo.empty() ? nullptr : &sharedTables, availWood, availIron);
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
                                         static_cast<double>(maxHpForRole(role_, cfg)));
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
                                                 static_cast<double>(maxHpForRole(role_, cfg)));
            return traits.immuneToHungerWeakening ? hurt : selfUrgency(cfg);
        }
        case ResidentState::Rest: {
            // 已在 Rest 中且尚未满血时保留 healFloor=0.25（仅是留态地板，不代表一定满足回血门槛；
            // 实际回血资格由 Rest 可行性与 actRest 的 satiety > restExitSatiety 判定）：
            // R7 当前 alpha=3.20 / beta=1.0 / lambda=0.20：待命期该地板贡献 3.20*0.25 = 0.80；
            // 满压期有效 alpha=2.56，仅贡献 2.56*0.25 = 0.64（低于 Work 的 0.85），切态仍由总打分决定。
            const double healFloor =
                (state_ == ResidentState::Rest && hp_ < maxHpForRole(role_, cfg)) ? 0.25 : 0.0;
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
        (hp_ < maxHpForRole(role_, rcfg));
    // 只有 Starving 在野外被冻结、Return 不可行；Weakened 猎人仍可归巢。
    const bool canReturn = !(isStarving() && outside) && (groupWantsReturn || (outside && needsBaseCare));

    // v6 全职业统一 Rest 可行性（买不起 = 不许赢）：
    //   1) 必须在据点内且有房（homeless_==true 时禁食禁回血，Rest 不可行）；
    //   2) 仓库有粮（肉或小麦）且饱食低于进食线（satiety < restExitSatiety），
    //      或需要回血且 Healthy && satiety > restExitSatiety && hp < maxHp。
    //      回血只属于 Healthy：Weakened 与 Starving 均不回血（Rest 仍可进食）。
    //   回血门槛必须与 actRest 完全一致（satiety > rcfg.restExitSatiety），否则会出现
    //   “Rest 可行但 actRest 不回血、累计器永远清零”的死状态。
    //   饱食恰为 restExitSatiety（默认 90）时两条门都不满足：有粮也只能走 execute 末尾
    //   satiety <= eatTriggerSatiety 的进食申请（Idle/Rest 均可），无粮更不能靠回血进 Rest。
    // 空仓且满血时 Rest 不可行，保证饥饿猎人不会卡在空仓库里躺平。
    const bool needsEatInRest = !homeless_ && baseHasFood && (satiety_ < rcfg.restExitSatiety);
    const bool needsHealInRest = !homeless_ && (condition_ == ResidentCondition::Healthy) &&
                                 (satiety_ > rcfg.restExitSatiety) &&
                                 (hp_ < maxHpForRole(role_, rcfg));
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
                    if (!baseHasFood && satiety_ < rcfg.restExitSatiety) {
                        candidate.note = "据点内无肉可吃";
                    } else if (hp_ < maxHpForRole(role_, rcfg) &&
                               satiety_ <= rcfg.restExitSatiety) {
                        // 与 actRest 同一门槛：饱食未高于休养线时即使受伤也不回血
                        // （典型：satiety 恰为 restExitSatiety 且仓中无粮），不能误报“血量已充足”。
                        candidate.note = "饱食未高于休养线，无法回血";
                    } else if (hp_ < maxHpForRole(role_, rcfg)) {
                        // 仅非 Healthy 会落到这里：回血只属于 Healthy，有粮也不能靠回血进 Rest。
                        candidate.note = "非 Healthy 状态无法回血";
                    } else {
                        candidate.note = "饱食与血量已充足，无需休养";
                    }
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
                                const TravelTables* cachedTables, int availWood,
                                int availIron) {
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
    bool builderHeld = false;       // 当前锁是工匠工地/修复任务（用于新建 vs 修复动态切换判定）
    double builderHeldScore = 0.0;  // 当前锁在本 tick 动态打分下的分数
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
        // 工匠（v6 Round 3）：区分当前锁是 Repair 还是 Construction，只有全部条件仍成立且买得起才保留。
        //   * Repair：目标仍存在、非 Planned、仍受损（0<hp<maxHp）、报价可修、边缘邻格站位仍合法、
        //     按预计修满 tick 数仍买得起往返饱食 -> 保留旧锁继续修复；
        //   * Construction：目标仍 UnderConstruction、按类型站位仍合法且按剩余进度仍买得起 -> 保留旧锁。
        const Building* site = buildings->findById(claimedEntityId_);
        if (site != nullptr && bcfg != nullptr && workKind_ == WorkOption::Kind::Repair) {
            const bool stillDamaged = site->status != BuildingStatus::Planned && site->hp > 0 &&
                                      site->isDamaged();
            const BuildingField::RepairTickQuote quote = BuildingField::quoteRepairTick(
                site->type, site->maxHp - site->hp, availWood, availIron, *bcfg);
            const bool standOk = stillDamaged && validRepairStand(map, *site, workStandPos_, isBlocked);
            if (stillDamaged && quote.canRepair() && standOk) {
                const int repairTicks = repairEstimatedTicks(*site, *bcfg);
                const TripQuote trip =
                    quoteTrip(map, base, rcfg, tables, WorkOption::Kind::Repair, site->id,
                              site->origin, workStandPos_, repairTicks);
                if (trip.reachable && static_cast<TripTicks>(satiety_) >= trip.satietyRequired) {
                    keep = true;
                    builderHeld = true;
                    builderHeldScore = repairPriorityScore(*site, trip.tTrip, *bcfg);
                }
            }
        } else if (site != nullptr && workKind_ != WorkOption::Kind::Repair &&
                   site->status == BuildingStatus::UnderConstruction) {
            const bool standOk = validBuilderStand(map, *site, workStandPos_, isBlocked);
            if (standOk) {
                const TripQuote trip = quoteTrip(
                    map, base, rcfg, tables, WorkOption::Kind::Construction, site->id,
                    site->origin, workStandPos_, std::max(1, site->remainingBuildTicks()));
                if (trip.reachable && static_cast<TripTicks>(satiety_) >= trip.satietyRequired) {
                    keep = true;
                    builderHeld = true;
                    if (bcfg != nullptr) {
                        builderHeldScore = constructionPriorityScore(*site, trip.tTrip, *bcfg);
                    }
                }
            }
        }
    } else if (role_ == ResidentRole::Farmer && hasTarget_ && buildings != nullptr &&
               bcfg != nullptr) {
        // 农民：自己工作造物（Farm / TreeFarm）的当前格仍处于预期阶段、站位未被占用且按剩余读条仍买得起
        // -> 保留进度继续读条；读条时长按建筑类型动态取（小麦收 1 / 树场砍 6，播种均 1）。
        const std::uint64_t farmId = buildings->findFarmByFarmer(id_);
        const Building* farm = farmId != 0 ? buildings->findById(farmId) : nullptr;
        if (farm != nullptr && isCompletedWorkBuilding(*farm)) {
            const int effectiveCarryCap = farmerEffectiveCarryCap(*farm, rcfg, carryCapacity_);
            const CarryResource cargo = farmerCargoFor(*farm);
            const int idx = farm->tileIndex(target_);
            if (idx >= 0) {
                const CropStage stage = farm->crops[static_cast<std::size_t>(idx)].stage;
                WorkOption::Kind kind = WorkOption::Kind::None;
                int fullTicks = 0;
                if (stage == CropStage::Mature && carryingAmount_ < effectiveCarryCap &&
                    (carryingAmount_ == 0 || carryingType_ == cargo)) {
                    kind = WorkOption::Kind::Harvest;
                    fullTicks = farmerHarvestTicksFor(*farm, rcfg);
                } else if (stage == CropStage::Empty && carryingAmount_ == 0) {
                    kind = WorkOption::Kind::Sow;
                    fullTicks = farmerSowTicksFor(rcfg);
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
    if (keep) {
        // v6 Round 3：仅当锁定的作业类型仍是 Construction/Repair 之一、且出现“另一类”可行候选在动态打分中
        // 严格更高时才切换（例如前往新建途中出现更危急的受损造物，或反之）；同类候选之间保留旧锁语义，
        // 确保无受损场景（全 Construction）与既有行为逐位一致。
        const WorkOption::Kind heldKind = workKind_ == WorkOption::Kind::Repair
                                              ? WorkOption::Kind::Repair
                                              : WorkOption::Kind::Construction;
        const bool challengerIsBuilderTask =
            probe.found && (probe.best.kind == WorkOption::Kind::Construction ||
                            probe.best.kind == WorkOption::Kind::Repair);
        const bool switchByDynamicCompetition =
            role_ == ResidentRole::Builder && builderHeld && bcfg != nullptr &&
            challengerIsBuilderTask && probe.best.kind != heldKind &&
            probe.best.score > builderHeldScore;
        if (!switchByDynamicCompetition) return;
    }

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
        // 首次接单前按同一口径复核所选站位（工作造物必须是中心格且当前未被占 / 可走），非法则不认领、不落状态。
        if (site == nullptr || site->status != BuildingStatus::UnderConstruction ||
            !validBuilderStand(map, *site, choice.standPos, isBlocked) ||
            !claims.claim(TargetKey::building(site->id), id_)) {
            return;
        }
        claimedEntityId_ = site->id;
        hasTarget_ = true;
        target_ = site->origin;
        workStandPos_ = choice.standPos;
        progress_ = 0;
        neededTicks_ = std::max(1, site->remainingBuildTicks());
        workKind_ = WorkOption::Kind::Construction;
    } else if (choice.kind == WorkOption::Kind::Repair) {
        // v6 Round 3：首次接单前按同一权威口径复核：目标仍在且受损、仍买得起修复材料、边缘站位合法。
        if (buildings == nullptr || bcfg == nullptr) return;
        Building* site = buildings->findById(choice.entityId);
        if (site == nullptr || site->status == BuildingStatus::Planned || site->hp <= 0 ||
            !site->isDamaged()) {
            return;
        }
        const BuildingField::RepairTickQuote quote = BuildingField::quoteRepairTick(
            site->type, site->maxHp - site->hp, availWood, availIron, *bcfg);
        if (!quote.canRepair()) return;
        if (!validRepairStand(map, *site, choice.standPos, isBlocked)) return;
        if (!claims.claim(TargetKey::building(site->id), id_)) return;
        claimedEntityId_ = site->id;
        hasTarget_ = true;
        target_ = site->origin;
        workStandPos_ = choice.standPos;
        progress_ = 0;
        neededTicks_ = 1;
        workKind_ = WorkOption::Kind::Repair;
    } else if (choice.kind == WorkOption::Kind::Harvest || choice.kind == WorkOption::Kind::Sow) {
        if (buildings == nullptr || bcfg == nullptr) return;
        const Building* farm = buildings->findById(choice.entityId);
        if (farm == nullptr || !isCompletedWorkBuilding(*farm) ||
            farm->assignedWorkerId != id_) {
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
        neededTicks_ = choice.kind == WorkOption::Kind::Harvest ? farmerHarvestTicksFor(*farm, rcfg)
                                                                : farmerSowTicksFor(rcfg);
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
    if (role_ == ResidentRole::Soldier) {
        settleSoldierPhysiology(rcfg, result);
        (void)base;
        (void)claims;
        return;
    }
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
            // 绝不因饥饿扣血、不打断 Work 打猎与 Return 归巢；Weakened 期间不回血（actRest 只认 Healthy 且 satiety>restExitSatiety）。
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

void Resident::settleSoldierPhysiology(const ResidentConfig& rcfg, ActionResult& result) {
    // v6 Round 6 §1.2/§1.3：士兵所有存活状态饱食消耗点恒为 soldierSatietyDrain (6)；
    // 每累计满 satietyCostPerPoint (36) 点该掉 1 点饱食时，先扣随身粮袋，粮袋归零才扣自身饱食。
    const int drain = std::max(0, rcfg.soldierSatietyDrain);
    const int cost = std::max(1, rcfg.satietyCostPerPoint);
    if (carriedFood_ > 0) carriedFood_ = std::clamp(carriedFood_, 0, std::max(0, rcfg.soldierFoodPouchCap));
    if (satiety_ > 0 || carriedFood_ > 0) {
        satietyDrainAccum_ += drain;
        while (satietyDrainAccum_ >= cost && (satiety_ > 0 || carriedFood_ > 0)) {
            satietyDrainAccum_ -= cost;
            if (carriedFood_ > 0) {
                --carriedFood_;
            } else if (satiety_ > 0) {
                --satiety_;
            }
        }
    }
    if (satiety_ <= 0) {
        // 士兵无猎人饥饿免疫：饿到 0 进入 Starving，每 starveDamageIntervalTicks 扣血直至死亡。
        if (condition_ != ResidentCondition::Starving) {
            condition_ = ResidentCondition::Starving;
            result.enteredStarving = true;
            starveDamageCooldown_ = std::max(1, rcfg.starveDamageIntervalTicks);
        } else {
            if (starveDamageCooldown_ > 0) --starveDamageCooldown_;
            if (starveDamageCooldown_ <= 0) {
                const int before = hp_;
                hp_ = std::max(0, hp_ - std::max(0, rcfg.starveDamageAmount));
                if (hp_ < before) result.tookStarveDamage = true;
                starveDamageCooldown_ = std::max(1, rcfg.starveDamageIntervalTicks);
            }
        }
    }
    // 士兵豁免无家可归（refreshHomelessStatus 强制 false）；防御性保留通用无房扣血分支。
    if (homeless_ && hp_ > 0) {
        const int dmg = std::max(0, rcfg.homelessDamagePerTick);
        if (dmg > 0) {
            const int before = hp_;
            hp_ = std::max(0, hp_ - dmg);
            if (hp_ < before) result.tookHomelessDamage = true;
        }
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
    const bool isSoldier = role_ == ResidentRole::Soldier;
    // v6 Round 6：士兵永远 reassignable=false（不可逆）；draftableToSoldier 只对据点内非元老、
    // 非猎人、空手的工人为 true（含已绑定农田/树场的农民），与 reassignable 的绑定门控互不影响。
    report.reassignable =
        !isSoldier && !roleLocked_ && insideBase && !isCarrying() && !boundToFarm;
    report.draftableToSoldier = !isSoldier && !roleLocked_ && insideBase && !isCarrying() &&
                                groupOf(role_) == GroupKind::Worker &&
                                role_ != ResidentRole::Hunter;
    report.soldierState = isSoldier ? soldierState_ : SoldierState::Alert;
    report.hasRecentCombatInjury = !isSoldier && hasRecentCombatInjury_;
    report.lastInjuryPos = report.hasRecentCombatInjury ? lastInjuryPos_ : Vec2{0, 0};
    return report;
}

ActionResult Resident::execute(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                               const ResidentConfig& rcfg, const KingdomBase& base,
                               const std::vector<Vec2>& occupiedByOthers,
                               BuildingField* buildings, const BuildingConfig* bcfg,
                               const std::vector<MonsterSnapshot>* monsters,
                               const CombatConfig& combat, bool baseHasFood) {
    if (moveCooldown_ > 0) --moveCooldown_;
    // v6 Round 4：所有攻击（猎人打动物、猎人/工人打怪物、怪物打居民/造物）共用同一套
    // 统一冷却语义 tickAttackCooldown / triggerAttackCooldown（combat.h）。
    tickAttackCooldown(attackCooldown_);
    if (eatCooldown_ > 0) --eatCooldown_;

    ActionResult result;
    settlePhysiology(rcfg, base, claims, result);
    if (hp_ <= 0) {
        // 已死亡：跳过本 tick 所有动作与吃粮申请，等待内核 ⑥-1a 原子移除与清理。
        return result;
    }
    // v6 Round 6：士兵走独立三态执行管线（Alert/Combat/Resupply + 5x5 侦查 + 随身粮/回血）。
    if (role_ == ResidentRole::Soldier) {
        executeSoldier(map, rcfg, base, occupiedByOthers, buildings, bcfg, monsters, combat,
                       baseHasFood, result);
        return result;
    }

    if (state_ != ResidentState::Rest) restHealAccum_ = 0;

    // ---- v6 Round 4：居民半径 1（3x3）对怪物的统一应对（§5.2/§5.3 本轮简化版）----
    // 五类工人（伐木工/猎人/矿工/工匠/农民）主动迎击；平民 attack=0：既不攻击也不逃跑，
    // 原地挨打（不移动、不回血/不进 Rest 休养、不进食，只承受怪物 ⑥ 的伤害）；
    // 士兵本轮不改本体（不进入此分支）。只要存活（hp_>0）即生效，优先于当 tick 的常规动作：
    //   * 3x3 内有怪物：选曼哈顿最近者，同距按怪物 id 升序；
    //   * 平民：检测到 3x3 内有存活怪物即清空 restHealAccum_ 并直接返回空申报（原地待命挨打）；
    //   * 曼哈顿 <=1：冷却归 0 时申报 attackMonsterId / attackMonsterDamage 并触发统一 5 tick 冷却；
    //     冷却未到则原地等待（不继续伐木/打猎/施工等，也不逃跑）；
    //   * 3x3 对角格（曼哈顿 == 2）：moveCooldown 归 0 时朝怪物走 1 步到正交邻格，避开障碍与占位。
    const bool workerRole = role_ == ResidentRole::Woodcutter || role_ == ResidentRole::Hunter ||
                            role_ == ResidentRole::Miner || role_ == ResidentRole::Builder ||
                            role_ == ResidentRole::Farmer;
    const bool civilianRole = role_ == ResidentRole::Civilian;
    if ((workerRole || civilianRole) && monsters != nullptr && !monsters->empty()) {
        const MonsterSnapshot* nearest = nullptr;
        int nearestDist = 0;
        const int detectRadius = std::max(0, combat.workerDetectRadius);
        for (const MonsterSnapshot& ms : *monsters) {
            if (ms.id == 0) continue;
            if (!inChebyshevRadius(position_, ms.pos, detectRadius)) continue;
            const int dist = manhattan(position_, ms.pos);
            // 距离升序 -> 怪物 id 升序（确定性平局规则）。
            if (nearest == nullptr || dist < nearestDist ||
                (dist == nearestDist && ms.id < nearest->id)) {
                nearest = &ms;
                nearestDist = dist;
            }
        }
        if (nearest != nullptr) {
            if (civilianRole) {
                // 平民受击原地挨打：不反击、不逃跑、不借 Rest 回血，也不叠做吃粮/其它动作。
                // 生理消耗与 ⑥ 怪物伤害结算照常；怪物离开 3x3 后自动恢复正常 Idle/Rest 行为。
                restHealAccum_ = 0;
                return result;
            }
            restHealAccum_ = 0;  // 迎击当 tick 不处于真正休养状态
            if (inMeleeRange(position_, nearest->pos)) {
                if (attackCooldown_ == 0) {
                    result.attackMonsterId = nearest->id;
                    result.attackMonsterDamage =
                        std::max(0, roleTraits(role_, rcfg, combat).attack);
                    triggerAttackCooldown(attackCooldown_, combat.attackIntervalTicks);
                }
                return result;  // 近战回合：出刀或等待冷却，不叠做工作动作
            }
            // 3x3 内且不在近战范围 => 只可能是对角格（|dx|=|dy|=1，曼哈顿 2）。
            if (moveCooldown_ == 0) {
                const BlockedGrid blocked =
                    buildBlockedGrid(map, occupiedByOthers, base, buildings, bcfg);
                stepTowardMonster(map, *nearest, *monsters, rcfg, blocked);
            }
            return result;  // 迎击/接近回合：不叠做工作动作
        }
    }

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
                        action = actWorkHunter(map, field, claims, rcfg, blocked, combat);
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
        result.treeFarmConstructed = action.treeFarmConstructed;
        result.cropSowed = action.cropSowed;
        result.cropHarvested = action.cropHarvested;
        result.requestRepairBuildingId = action.requestRepairBuildingId;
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

// ---------------------------------------------------------------------------
// v6 Round 6：士兵独立执行管线（§1.2~§1.5）
//   ① 5x5（切比雪夫半径 soldierDetectRadius=2）扫描存活怪物快照，选曼哈顿最近（同距 id 升序）；
//   ② 有怪：非 Combat 记录 prevSoldierState_ 并切 Combat；近战（曼哈顿<=1）冷却归 0 时申报 20 伤害
//      并触发统一 5 tick 冷却；否则冷却归 0 时朝怪走 1 步（禁止踏入据点，遵守占位互斥）；
//   ③ 无怪：若原为 Combat 立刻脱战回 prevSoldierState_（Alert 或 Resupply）；
//      Alert：随身粮 <= returnNeed 时立刻切 Resupply；否则沿群体层航点巡逻/区域警戒；
//      Resupply：朝据点最近合法未满格移动，踏入据点当 tick 申报补粮（⑥-2b 权威扣粮）；
//   ④ 回血：非 Combat && Healthy && satiety>restExitSatiety && hp<maxHp 时每 10 tick +10 HP。
// ---------------------------------------------------------------------------
void Resident::executeSoldier(GameMap& map, const ResidentConfig& rcfg, const KingdomBase& base,
                              const std::vector<Vec2>& occupiedByOthers, const BuildingField* buildings,
                              const BuildingConfig* bcfg, const std::vector<MonsterSnapshot>* monsters,
                              const CombatConfig& combat, bool baseHasFood, ActionResult& result) {
    const int maxHpValue = maxHpForRole(ResidentRole::Soldier, rcfg);
    const int pouchCap = std::max(0, rcfg.soldierFoodPouchCap);
    const int ticksPerPoint = std::max(1, rcfg.soldierTicksPerFoodPoint());
    const int detectRadius = std::max(0, rcfg.soldierDetectRadius);

    auto markBaseBlocked = [&](BlockedGrid& grid) {
        if (grid.width <= 0 || grid.height <= 0) return;
        const int x0 = std::max(0, base.minX());
        const int x1 = std::min(grid.width - 1, base.maxX());
        const int y0 = std::max(0, base.minY());
        const int y1 = std::min(grid.height - 1, base.maxY());
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                grid.blocked[static_cast<std::size_t>(y) * static_cast<std::size_t>(grid.width) +
                             static_cast<std::size_t>(x)] = 1;
            }
        }
    };
    auto routeNeed = [&](int routeTicks) {
        const long long rt = std::max(0, routeTicks);
        const long long need = (rt + ticksPerPoint - 1) / ticksPerPoint;
        return static_cast<int>(std::min<long long>(pouchCap, need));
    };
    auto requestResupplyNow = [&]() {
        result.requestSoldierResupply = true;
        result.soldierResupplyTarget = routeNeed(patrolRouteTicks_);
    };

    // ---- ① 5x5 侦查：曼哈顿最近 -> 怪物 id 升序 ----
    const MonsterSnapshot* nearest = nullptr;
    int nearestDist = 0;
    if (monsters != nullptr) {
        for (const MonsterSnapshot& ms : *monsters) {
            if (ms.id == 0) continue;
            if (!inChebyshevRadius(position_, ms.pos, detectRadius)) continue;
            const int dist = manhattan(position_, ms.pos);
            if (nearest == nullptr || dist < nearestDist ||
                (dist == nearestDist && ms.id < nearest->id)) {
                nearest = &ms;
                nearestDist = dist;
            }
        }
    }

    // ---- ② 有怪：Combat ----
    if (nearest != nullptr) {
        if (soldierState_ != SoldierState::Combat) {
            prevSoldierState_ = soldierState_;
            soldierState_ = SoldierState::Combat;
        }
        combatTargetMonsterId_ = nearest->id;
        if (manhattan(position_, nearest->pos) <= 1) {
            if (attackCooldown_ == 0) {
                result.attackMonsterId = nearest->id;
                result.attackMonsterDamage = std::max(0, combat.soldierAttack);
                triggerAttackCooldown(attackCooldown_, combat.attackIntervalTicks);
            }
        } else if (moveCooldown_ == 0) {
            BlockedGrid blocked = buildBlockedGrid(map, occupiedByOthers, base, buildings, bcfg);
            // 除非补粮返航，士兵绝不踏入据点 10x10；已在据点内（刚补粮）则允许先走出。
            if (!base.contains(position_)) markBaseBlocked(blocked);
            stepTowardMonster(map, *nearest, *monsters, rcfg, blocked);
        }
        restHealAccum_ = 0;
        return;
    }

    // ---- ③ 无怪：脱战回到原状态 ----
    if (soldierState_ == SoldierState::Combat) {
        soldierState_ = prevSoldierState_;
        combatTargetMonsterId_ = 0;
    }

    if (soldierState_ == SoldierState::Alert) {
        const long long tReturn = soldierTicksToNearestBase(map, base, position_, rcfg);
        int returnNeed = pouchCap;
        if (tReturn >= 0) {
            const long long need =
                tReturn <= 0 ? 0LL : (tReturn + ticksPerPoint - 1) / ticksPerPoint;
            returnNeed = static_cast<int>(std::min<long long>(pouchCap, need));
        }
        bool allowed = !soldierResupplyBlockedEmpty_;
        if (!allowed && baseHasFood) {
            // 刚在零库存据点补 0 出发：一旦据点后来有粮且确实可补（自身未满或粮袋少于需求）允许再入。
            const int routeNeedNow = routeNeed(patrolRouteTicks_);
            allowed = satiety_ < rcfg.maxSatiety || carriedFood_ < routeNeedNow;
        }
        if (carriedFood_ <= returnNeed && allowed) {
            soldierState_ = SoldierState::Resupply;
        }
    }

    if (soldierState_ == SoldierState::Alert) {
        // 沿当前任务航点行动：到达当前航点即顺时针推进到下一个（闭合回绕）。
        const std::size_t n = patrolWaypoints_.size();
        if (n > 0) {
            if (patrolWaypointIndex_ >= n) patrolWaypointIndex_ = 0;
            for (std::size_t guard = 0; guard < n; ++guard) {
                if (position_ != patrolWaypoints_[patrolWaypointIndex_ % n]) break;
                patrolWaypointIndex_ = (patrolWaypointIndex_ + 1) % n;
            }
            if (moveCooldown_ == 0) {
                BlockedGrid blocked =
                    buildBlockedGrid(map, occupiedByOthers, base, buildings, bcfg);
                // 据点外巡逻/警戒绝不进入据点内部；若此刻人在据点内（刚补粮）则允许先走出。
                if (!base.contains(position_)) markBaseBlocked(blocked);
                stepToward(map, patrolWaypoints_[patrolWaypointIndex_ % n], rcfg, blocked);
            }
        }
    } else if (soldierState_ == SoldierState::Resupply) {
        if (base.contains(position_)) {
            requestResupplyNow();
        } else if (moveCooldown_ == 0) {
            BlockedGrid blocked = buildBlockedGrid(map, occupiedByOthers, base, buildings, bcfg);
            std::vector<Vec2> slots;
            for (int y = base.minY(); y <= base.maxY(); ++y) {
                for (int x = base.minX(); x <= base.maxX(); ++x) {
                    const Vec2 slot{x, y};
                    if (!map.inBounds(slot) || !map.isWalkable(slot)) continue;
                    if (blocked.isBlocked(slot)) continue;
                    slots.push_back(slot);
                }
            }
            sortByDistanceFrom(slots, position_);
            for (const Vec2& slot : slots) {
                if (stepToward(map, slot, rcfg, blocked)) break;
            }
            if (base.contains(position_)) requestResupplyNow();
        }
    }

    // ---- ④ 恢复不是独立状态：非 Combat 且 Healthy && satiety>90 && hp<150 每 10 tick +10 HP ----
    if (soldierState_ != SoldierState::Combat && condition_ == ResidentCondition::Healthy &&
        satiety_ > rcfg.restExitSatiety && hp_ < maxHpValue) {
        ++restHealAccum_;
        const int interval = std::max(1, rcfg.restHealIntervalTicks);
        if (restHealAccum_ >= interval) {
            restHealAccum_ -= interval;
            const int before = hp_;
            hp_ = std::min(maxHpValue, hp_ + std::max(0, rcfg.restHealAmount));
            if (hp_ > before) result.healedInRest = true;
        }
    } else {
        restHealAccum_ = 0;
    }
}

ActionResult Resident::actRest(const ResidentConfig& rcfg, const KingdomBase& base) {
    ActionResult result;
    // 回血只允许据点内 !homeless_ && Healthy && satiety > rcfg.restExitSatiety && hp < maxHp；
    // 无家可归、Weakened、Starving、饱食未高于休养线、已满血均不回血，且清空 restHealAccum_。
    if (!homeless_ && base.contains(position_) && condition_ == ResidentCondition::Healthy &&
        satiety_ > rcfg.restExitSatiety && hp_ < maxHpForRole(role_, rcfg)) {
        ++restHealAccum_;
        const int interval = std::max(1, rcfg.restHealIntervalTicks);
        if (restHealAccum_ >= interval) {
            restHealAccum_ -= interval;
            const int before = hp_;
            hp_ = std::min(maxHpForRole(role_, rcfg), hp_ + std::max(0, rcfg.restHealAmount));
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
                                     const BlockedGrid& blocked, const CombatConfig& combat) {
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
        // v6 Round 4：猎人打动物与打怪物统一伤害表（20）与统一攻击间隔（5 tick/次）。
        const int hunterDamage = std::max(0, roleTraits(role_, rcfg, combat).attack);
        int outYield = 0;
        if (!field.damageById(claimedEntityId_, hunterDamage, outYield)) {
            abandonWork(claims);
            return result;
        }
        triggerAttackCooldown(attackCooldown_, combat.attackIntervalTicks);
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
                                      BuildingField* buildings, const BuildingConfig* bcfg) {
    ActionResult result;
    if (buildings == nullptr) return result;
    if (!hasTarget_ || claimedEntityId_ == 0) return result;
    Building* site = buildings->findById(claimedEntityId_);
    if (site == nullptr) {
        abandonWork(claims);
        return result;
    }

    auto isBlocked = [&blocked](const Vec2& p) { return blocked.isBlocked(p); };

    // ---- v6 Round 3：修复模式（只申报，不扣料/不直接改 hp；材料与落盘唯一权威在内核 ⑥）----
    if (workKind_ == WorkOption::Kind::Repair) {
        if (site->status == BuildingStatus::Planned || site->hp <= 0 || !site->isDamaged()) {
            // 已满血 / 被毁 / 退回规划：放弃认领并清目标，下 tick 由 decide 重新选态回据点。
            abandonWork(claims);
            return result;
        }
        (void)bcfg;  // 个体层不按配置自行扣料；内核 ⑥ 用同一权威报价复核。
        if (position_ != workStandPos_) {
            // 赶路前校验：锁定站位必须是合法边缘邻格（占地外/可通行/未占/与占地四邻）否则放弃。
            if (!validRepairStand(map, *site, workStandPos_, isBlocked)) {
                abandonWork(claims);
                return result;
            }
            if (moveCooldown_ > 0) return result;
            stepToward(map, workStandPos_, rcfg, blocked);
            return result;
        }
        // 已站上锁定站位：硬校验。即使被异常布置到占地内部/被占格，也绝不申报修复。
        if (!validRepairStand(map, *site, workStandPos_, isBlocked)) {
            abandonWork(claims);
            return result;
        }
        result.requestRepairBuildingId = site->id;
        return result;
    }

    // ---- 既有 Construction 行为完全保持不变（Farm/TreeFarm 只认中心格；House 沿用旧规则）----
    if (site->status != BuildingStatus::UnderConstruction) {
        abandonWork(claims);
        return result;
    }
    if (position_ != workStandPos_) {
        if (moveCooldown_ > 0) return result;
        // 赶路前按建筑类型校验锁定站位：工作造物（Farm / TreeFarm）只认中心格；
        // 中心被占 / 不可走则放弃认领，绝不改站边缘或四邻。
        if (!validBuilderStand(map, *site, workStandPos_, isBlocked)) {
            abandonWork(claims);
            return result;
        }
        stepToward(map, workStandPos_, rcfg, blocked);
        return result;
    }

    // 已站上锁定站位：工作造物再硬校验锁定站位就是中心格——只有 position_ == workStandPos_ == 中心才向下推进；
    // 若状态被异常布置成非中心的 locked stand，即使 position_ == workStandPos_ 也放弃，绝不在边缘/邻格远程施工。
    // 住房保持原行为：站上锁定站位即推进。
    if (buildingInfo(site->type).category == BuildingCategory::Work &&
        workStandPos_ != builderRequiredStandPos(*site)) {
        abandonWork(claims);
        return result;
    }

    // 已站上工地：每 tick 推进 1 点施工进度；进度保存在建筑上，任何时刻折返都不丢失。
    ++progress_;
    const BuildingType completedType = site->type;
    if (buildings->advanceConstruction(site->id, 1)) {
        // 完工当 tick：按建筑类型置事件标记 + 释放工地认领 + 清目标（下 tick 无工地自动回据点）。
        if (completedType == BuildingType::House) {
            result.houseConstructed = true;
        } else if (completedType == BuildingType::TreeFarm) {
            result.treeFarmConstructed = true;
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
    if (farm == nullptr || !isCompletedWorkBuilding(*farm)) {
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
        // 按绑定造物类型决定产物/单棵产量/单趟背负上限：
        // Farm 背小麦（yield=wheatYieldPerTile=3，上限 carryCapacity_=12）；
        // TreeFarm 背木材（yield=treeFarmYieldPerTile=1，上限 farmerTreeCarryCapacity=1），
        // 砍下 1 棵即达上限，立刻结束本趟转 Return，回据点交货入 game.wood。
        const CarryResource cargo = farmerCargoFor(*farm);
        const int effectiveCarryCap =
            farmerEffectiveCarryCap(*farm, rcfg, carryCapacity_);
        const int yield = farmerYieldPerTileFor(*farm, *bcfg);
        carryingType_ = cargo;
        carryingAmount_ += yield;
        if (carryingAmount_ >= effectiveCarryCap) {
            // 背满：立刻结束本趟并转 Return，回据点整份交货。
            finishWorkAndReturn(claims, cargo, 0);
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

// v6 Round 4：工人主动迎击时从 3x3 对角格朝怪物走 1 步到正交邻格。
// 寻路终点是怪物所在格（目标本身不算障碍），路径天然不含起点、含终点；
// 我们只取 path.front() 作为本 tick 的一步，并把"其它怪物"也视为不可踏入的占位。
bool Resident::stepTowardMonster(const GameMap& map, const MonsterSnapshot& target,
                                 const std::vector<MonsterSnapshot>& monsters,
                                 const ResidentConfig& rcfg, const BlockedGrid& blocked) {
    auto isBlocked = [&](const Vec2& p) {
        if (blocked.isBlocked(p)) return true;
        for (const MonsterSnapshot& other : monsters) {
            if (other.id == target.id) continue;
            if (other.pos == p) return true;
        }
        return false;
    };
    const std::vector<Vec2> path = map.findPath(position_, target.pos, [&](const Vec2& p) {
        if (isBlocked(p)) return 0;
        return Resident::terrainMoveCost(map.at(p));
    });
    if (path.empty()) return false;
    const Vec2 next = path.front();
    // 执行层二次硬校验：不越界、可走、未满格、不叠到其它怪物身上。
    if (!map.inBounds(next) || !map.isWalkable(next) || isBlocked(next)) return false;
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
    // v6 Round 3：工匠作业类型（Construction / Repair / None）是行为状态，必须进指纹。
    fp.mix(static_cast<int>(workKind_));

    // ---- v6 Round 6：士兵全部行为状态 + 工人受击上报字段（一个都不能漏）----
    fp.mix(static_cast<int>(soldierState_));
    fp.mix(static_cast<int>(prevSoldierState_));
    fp.mix(carriedFood_);
    fp.mix(combatTargetMonsterId_);
    fp.mix(static_cast<int>(missionKind_));
    fp.mix(alertZoneId_);
    fp.mix(patrolRouteTicks_);
    fp.mix(static_cast<std::uint64_t>(patrolWaypointIndex_));
    fp.mix(static_cast<std::uint64_t>(patrolWaypoints_.size()));
    for (const Vec2& wp : patrolWaypoints_) {
        fp.mix(wp.x);
        fp.mix(wp.y);
    }
    fp.mix(soldierResupplyBlockedEmpty_ ? 1 : 0);
    fp.mix(hasRecentCombatInjury_ ? 1 : 0);
    fp.mix(lastInjuryPos_.x);
    fp.mix(lastInjuryPos_.y);
}

}  // namespace tk
