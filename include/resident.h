// ============================================================================
// resident.h —— 个体层：王国实体（伐木工/猎人/矿工/工匠/农民）四状态骨架（Round 2 五职业）
// ----------------------------------------------------------------------------
// decide() ③④ 只读世界：据点内同步本职业最新命令 -> 精确往返饱食门控探测
//           （非免疫按买得起候选中 T_trip 最小择优，零缓冲；猎人豁免）->
//           动态注意力 B2（有效 α 按群体紧迫度压制、线性饱食/血量）打分，
//           无承诺期即时选态 -> 独占认领/校验旧锁/释放。
// execute() ⑤ 执行：生理结算(1x/3x 饱食、生理三态 Healthy/Weakened/Starving) ->
//           走 / 砍 / 攻击 / 采矿 / 施工 / 种收 / 回据点交货 / 据点 Rest 回血 -> 申报吃粮（肉或小麦）。
//
// 【可扩展职业特质】RoleStaticInfo + RoleTraits 统一承载五职业的名称、中文标签、
// 主资源、职责任务、不可用提示、攻击/负重、饥饿扣血免疫（进入 Weakened 而非 Starving）与吃肉恢复量，
// 避免在逻辑/渲染/主循环里散落重复 switch 与角色特判。
//
// 【碰撞分层】
//   * 王国实体层内部互斥：寻路代价回调把 occupiedByOthers 中的格返回 0；
//     执行移动前再次校验 next 不被其他王国实体占用，被挡就重算/等待让路。
//   * 世界实体层（ResourceField）内部互斥，但王国实体可与树/动物同格。
//
// 【双向禁止心灵感应】
//   * 下行：heldOrder_ 只在 base.contains(position_) 时同步对应职业命令。
//   * 上行：makeStatusReport() 只在 base.contains(position_) 时由 ⑥ 递交王国。
// 【权威账本】砍/猎/挖/收获只增加 carryingAmount_；吃粮只申报 requestEatFood，
// 内核 ⑥-2 按职业优先级扣肉或小麦库存后才回调 applyMeal。
// ============================================================================
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "color.h"
#include "config.h"
#include "contract.h"
#include "decision.h"
#include "kingdom_base.h"
#include "vec2.h"

namespace tk {

class GameMap;
class ResourceField;
class BuildingField;
class TargetClaimTable;
class Fingerprint;
enum class Tile;
enum class ResourceType;
struct Resource;

enum class ResidentRole {
    Woodcutter,  // 伐木工：attack=0，砍树 6 tick，背 1 木材
    Hunter,      // 猎人：attack=rcfg.hunterAttack（默认 15），免疫饥饿扣血（进 Weakened），吃肉恢复 2x(+10)
    Miner,       // 矿工：attack=0，站在矿脉相邻可通行格读条 10 tick，背 3 铁矿
    Builder,     // 工匠：attack=0，背 1，修一切建筑；独占认领 UnderConstruction 工地逐 tick 施工
    Farmer,      // 农民：attack=0，背 farmerCarryCapacity（默认 12）小麦；1 对 1 绑定 1 座完工农场种收
    Civilian,    // 居民（v5）：无职业自由人口，在据点吃粮休息，不生产、不作战
    Soldier,     // 士兵（v5 预留骨架）：非生产作战群体，不参与采集/建造/农耕
};

constexpr int kResidentRoleCount = 7;

// 职业 -> 所属三大群体 / 轻量子专业标签（供上行 MemberReport 路由，群体层不反向依赖 resident.h）。
[[nodiscard]] GroupKind groupOf(ResidentRole role);
[[nodiscard]] WorkSpecialty specialtyOf(ResidentRole role);

// 职业静态描述表（不含动态数值参数，供个体/渲染/编排共享单一事实源）。
struct RoleStaticInfo {
    const char* name;
    const char* labelZh;
    CarryResource primaryCargo;
    GroupTask dutyTask;
    const char* noResourceReason;
    const char* allClaimedReason;
};

// 结合 ResidentConfig 解析出的职业特质视图（纯函数计算，不额外占状态字段）。
struct RoleTraits {
    const RoleStaticInfo* info = nullptr;
    int attack = 0;
    int carryCapacity = 1;
    bool immuneToHungerWeakening = false;
    int meatSatietyRestore = 5;
};

const RoleStaticInfo& roleInfo(ResidentRole role);
RoleTraits roleTraits(ResidentRole role, const ResidentConfig& rcfg);
const char* residentRoleName(ResidentRole role);

const char* residentStateGlyph(ResidentState state);
Color residentStateColor(ResidentState state);

struct Candidate {
    ResidentState state = ResidentState::Idle;
    ScoreTerms terms;
    bool feasible = true;
    const char* note = "";
    [[nodiscard]] double total() const { return feasible ? terms.total() : 0.0; }
};

struct DecisionRecord {
    std::uint64_t tick = 0;
    ResidentState from = ResidentState::Idle;
    ResidentState to = ResidentState::Idle;
    bool switched = false;
    const char* reason = "";
    std::vector<Candidate> top;
};

class Resident {
public:
    Resident() = default;
    Resident(const Vec2& spawn, const ResidentConfig& cfg,
             ResidentRole role = ResidentRole::Woodcutter, std::uint64_t id = 1,
             bool roleLocked = false);

    // 统一地形移动代价：Floor=1, Water=2（半速）, Wall/Ore=0。
    [[nodiscard]] static int terrainMoveCost(Tile tile);

    // ---- 严格七段钟 ----
    // ③④ 只读：同步命令（仅据点内）、探测未锁定目标、打分、选择、认领/释放。
    // baseHasFood 是内核粮食库存（肉 >0 或 小麦 >0）的只读快照，用于判断据点内 Rest 进食是否可行。
    // buildings/bcfg：Round 2 可选只读/受控入口——工匠探测工地、农民绑定并探测自有农场；
    // 既有三职业与旧测试可不传（默认 nullptr），行为与原签名完全一致。
    void decide(const GameMap& map, const ResourceField& field, TargetClaimTable& claims,
                const GroupOrder& latestOrder, const KingdomBase& base,
                const DecisionConfig& dcfg, const ResidentConfig& rcfg,
                const std::vector<Vec2>& occupiedByOthers = {}, bool baseHasFood = false,
                BuildingField* buildings = nullptr, const BuildingConfig* bcfg = nullptr);

    // ⑤ 执行：可改 map（采矿枯竭）/field（砍、杀）/claims（释放）。
    // occupiedByOthers 是本 tick ⑤ 按固定顺序维护的实时其他王国实体占位。
    ActionResult execute(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                         const ResidentConfig& rcfg, const KingdomBase& base,
                         const std::vector<Vec2>& occupiedByOthers = {},
                         BuildingField* buildings = nullptr, const BuildingConfig* bcfg = nullptr);

    // --- 只读查询 ---
    std::uint64_t id() const { return id_; }
    ResidentRole role() const { return role_; }
    bool isRoleLocked() const { return roleLocked_; }
    int attack() const { return attack_; }
    const Vec2& position() const { return position_; }
    ResidentState state() const { return state_; }

    bool hasTarget() const { return hasTarget_; }
    const Vec2& target() const { return target_; }
    int progress() const { return progress_; }
    int neededTicks() const { return neededTicks_; }
    std::uint64_t claimedEntityId() const { return claimedEntityId_; }
    bool hasOreClaim() const { return hasOreClaim_; }
    const Vec2& claimedOrePos() const { return claimedOrePos_; }
    const Vec2& workStandPos() const { return workStandPos_; }

    int hp() const { return hp_; }
    int satiety() const { return satiety_; }
    bool isAlive() const { return hp_ > 0; }
    bool isHomeless() const { return homeless_; }
    void setHomeless(bool homeless) { homeless_ = homeless; }

    // ---- 生理三态只读查询 ----
    // Healthy 正常 | Weakened 虚弱（免疫职业饿到 0：不回血、不扣血、仍可 Work/Return）|
    // Starving 饥饿（非免疫职业饿到 0：不回血、持续扣血至死亡、不可 Work、野外原地待命）。
    ResidentCondition condition() const { return condition_; }
    bool isWeakened() const { return condition_ == ResidentCondition::Weakened; }
    bool isStarving() const { return condition_ == ResidentCondition::Starving; }
    int satietyDrainAccum() const { return satietyDrainAccum_; }
    int starveDamageCooldown() const { return starveDamageCooldown_; }
    int eatCooldown() const { return eatCooldown_; }
    int restHealAccum() const { return restHealAccum_; }

    // ⑥-2 权威审批：内核已成功扣掉对应库存（肉或小麦）后才调用。
    //   foodType == Meat ：按职业特质恢复 satiety_（基础 +5，猎人 2x=+10）；
    //   foodType == Wheat：全员恢复 rcfg.wheatSatietyRestore（硬约束 +3）；
    // 均封顶 maxSatiety；一旦 satiety_>0 立即从 Weakened 或 Starving 恢复 Healthy 并清
    // starveDamageCooldown_=0，置 eatCooldown_=eatCooldownTicks；返回本次实际增加的饱食度。
    // 其它 foodType 非法：不改任何状态并返回 0。
    int applyMeal(CarryResource foodType, const ResidentConfig& rcfg);

    // 上行快照（v5）：仅在据点内由编排层交给对应群体层的 GroupLayer::receiveMemberReport。
    MemberReport makeMemberReport(const ResidentConfig& rcfg, bool insideBase,
                                  bool boundToFarm = false) const;

    // 编排层在据点内新人口落地或动态转职时立即同步本职业当前群体令（与 decide 同步规则一致）。
    void syncHeldOrder(const GroupOrder& order) { heldOrder_ = order; }

    // 王国按需求为新增人口动态转职：
    //   * roleLocked_（开局 4 元老）终身锁职，永远返回 false；
    //   * newRole == Hunter（开局限定特殊职业）永远返回 false；
    //   * 同职业或背负资源中（不丢货）返回 false；
    //   * 成功时释放认领表与农民农场绑定、更新职业特质、清空旧目标（Rest 态保持休息，其余归 Idle）。
    bool reassignRole(ResidentRole newRole, const ResidentConfig& rcfg, TargetClaimTable& claims,
                      BuildingField* buildings = nullptr);

    CarryResource carryingType() const { return carryingType_; }
    int carryingAmount() const { return carryingAmount_; }
    int carryingWood() const { return carryingType_ == CarryResource::Wood ? carryingAmount_ : 0; }
    int carryingMeat() const { return carryingType_ == CarryResource::Meat ? carryingAmount_ : 0; }
    int carryingIron() const { return carryingType_ == CarryResource::Iron ? carryingAmount_ : 0; }
    int carryingWheat() const { return carryingType_ == CarryResource::Wheat ? carryingAmount_ : 0; }
    int carryCapacity() const { return carryCapacity_; }
    bool isCarrying() const { return carryingType_ != CarryResource::None && carryingAmount_ > 0; }

    const GroupOrder& heldOrder() const { return heldOrder_; }
    int moveCooldown() const { return moveCooldown_; }

    const std::vector<Candidate>& lastCandidates() const { return lastCandidates_; }
    const std::optional<DecisionRecord>& lastDecision() const { return lastDecision_; }
    std::uint64_t decisionCount() const { return decisionCount_; }

    // 全部行为状态进指纹（包括 id/role/attack/冷却/生理/认领/背负/工作站位等）。
    void mixInto(Fingerprint& fp) const;

private:
    // 精确物理往返估计的只读中间表（每次 decide 现算，不进入行为状态/指纹）。
    // sumGo：从当前位置出发、避开其他王国实体占位的加权最短路；
    // sumBack：从任意站位回到据点矩形的反向多源加权最短路。
    struct TravelTables {
        long long interval = 1;
        std::vector<long long> sumGo;
        std::vector<long long> sumBack;
    };
    struct TripQuote {
        bool reachable = false;
        long long tGo = 0;
        long long tWork = 0;
        long long tBack = 0;
        long long tTrip = 0;
        long long satietyRequired = 0;
    };
    struct WorkOption {
        // Construction：工匠在工地站位施工；Harvest/Sow：农民站上自家农场的 Mature/Empty 格读条。
        enum class Kind { None, Tree, Animal, Ore, Construction, Harvest, Sow };
        Kind kind = Kind::None;
        std::uint64_t entityId = 0;
        Vec2 position{};   // 树/动物当前位置，或矿脉格
        Vec2 standPos{};   // 矿工读条站位；树=目标格
        int distance = 0;  // 到目标（或矿石）的曼哈顿距离，用于代价特征
        long long tripTicks = 0;         // 精确物理往返 T_trip（仅非免疫职业门控用）
        long long satietyRequired = 0;   // 该目标/站位的精确饱食门槛 S_req
    };
    struct WorkProbe {
        bool found = false;
        bool anyResource = false;        // 忽略认领/占位，只看世界中是否还有该类资源
        bool sawClaimedByOther = false;  // 有候选但被别人锁定
        bool sawUnaffordable = false;    // 至少有一个可达且未被他人锁定的候选买不起（用于未选中时的诊断）
        WorkOption best{};
        const char* unavailableReason = "";
    };

    struct BlockedGrid {
        int width = 0;
        int height = 0;
        std::vector<std::uint8_t> blocked;

        [[nodiscard]] bool isBlocked(const Vec2& p) const {
            if (p.x < 0 || p.y < 0 || p.x >= width || p.y >= height) return true;
            return blocked[static_cast<std::size_t>(p.y) * static_cast<std::size_t>(width) +
                           static_cast<std::size_t>(p.x)] != 0;
        }
    };

    [[nodiscard]] static BlockedGrid buildBlockedGrid(const GameMap& map,
                                                      const std::vector<Vec2>& occupiedByOthers,
                                                      const KingdomBase& base,
                                                      const BuildingField* buildings,
                                                      const BuildingConfig* bcfg);

    WorkProbe probeWork(const GameMap& map, const ResourceField& field,
                        const TargetClaimTable& claims,
                        const KingdomBase& base, const ResidentConfig& rcfg,
                        const BlockedGrid& blocked,
                        const BuildingField* buildings, const BuildingConfig* bcfg,
                        TravelTables* outTables = nullptr) const;

    [[nodiscard]] TravelTables buildTravelTables(const GameMap& map, const KingdomBase& base,
                                                 const ResidentConfig& rcfg,
                                                 const BlockedGrid& blocked) const;
    [[nodiscard]] TripQuote quoteTrip(const GameMap& map, const KingdomBase& base,
                                      const ResidentConfig& rcfg, const TravelTables& tables,
                                      WorkOption::Kind kind, std::uint64_t entityId,
                                      const Vec2& targetPos, const Vec2& standPos,
                                      int workTicksOverride = 0) const;

    [[nodiscard]] std::vector<Candidate> buildAndScore(const GameMap& map, const KingdomBase& base,
                                                       const DecisionConfig& dcfg,
                                                       const ResidentConfig& rcfg,
                                                       const WorkProbe& probe,
                                                       bool baseHasFood) const;
    void choose(const std::vector<Candidate>& candidates, const DecisionConfig& dcfg);
    void ensureWorkTarget(const GameMap& map, const ResourceField& field, TargetClaimTable& claims,
                          const KingdomBase& base, const WorkProbe& probe, const ResidentConfig& rcfg,
                          const BlockedGrid& blocked,
                          BuildingField* buildings, const BuildingConfig* bcfg,
                          const TravelTables* cachedTables = nullptr);

    ActionResult actWorkWoodcutter(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                                   const ResidentConfig& rcfg, const BlockedGrid& blocked);
    ActionResult actWorkHunter(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                               const ResidentConfig& rcfg, const BlockedGrid& blocked);
    ActionResult actWorkMiner(GameMap& map, TargetClaimTable& claims, const ResidentConfig& rcfg,
                              const BlockedGrid& blocked);
    // 工匠在工地站位每 tick 推进 1 点进度（完工置 farmConstructed/houseConstructed 并释放认领转 Return）。
    ActionResult actWorkBuilder(GameMap& map, TargetClaimTable& claims, const ResidentConfig& rcfg,
                                const BlockedGrid& blocked, BuildingField* buildings,
                                const BuildingConfig* bcfg);
    // 农民在自有农场格上读条收获（满仓立即回据点交货）或播种（清目标继续下一格）。
    ActionResult actWorkFarmer(GameMap& map, TargetClaimTable& claims, const ResidentConfig& rcfg,
                               const BlockedGrid& blocked, BuildingField* buildings,
                               const BuildingConfig* bcfg);
    ActionResult actReturn(GameMap& map, TargetClaimTable& claims, const ResidentConfig& rcfg,
                           const KingdomBase& base, const BlockedGrid& blocked);
    ActionResult actRest(const ResidentConfig& rcfg, const KingdomBase& base);

    // ⑤ 开头（冷却递减之后）的生理结算：累计消耗 / 扣饱食度 / 三态切换 / Starving 与 Homeless 扣血。
    void settlePhysiology(const ResidentConfig& rcfg, const KingdomBase& base,
                          TargetClaimTable& claims, ActionResult& result);

    void deliverAtBase(ActionResult& result);
    void releaseClaim(TargetClaimTable& claims);
    void abandonWork(TargetClaimTable& claims);
    void finishWorkAndReturn(TargetClaimTable& claims, CarryResource type, int amount);

    // 重新计算加权最短路并走一格；回调把达到容量上限的格视为不可走(0)。
    bool stepToward(const GameMap& map, const Vec2& goal, const ResidentConfig& rcfg,
                    const BlockedGrid& blocked);

    [[nodiscard]] double selfUrgency(const ResidentConfig& rcfg) const;
    [[nodiscard]] double selfFit(ResidentState state, bool outside,
                                 const ResidentConfig& rcfg) const;

    void clearTarget();

    // ---------------- 状态（全部必须进指纹）----------------
    std::uint64_t id_ = 1;
    ResidentRole role_ = ResidentRole::Woodcutter;
    bool roleLocked_ = false;  // 开局 4 位创世元老为 true（终身不可转职）；新增人口为 false
    int attack_ = 0;
    int attackCooldown_ = 0;

    Vec2 position_{};
    ResidentState state_ = ResidentState::Idle;

    Vec2 target_{};
    bool hasTarget_ = false;
    int progress_ = 0;
    int neededTicks_ = 1;

    int hp_ = 100;
    int satiety_ = 100;
    int armor_ = 0;

    // ---- v4 生理状态（全部进指纹）----
    int satietyDrainAccum_ = 0;       // 累计消耗点（满 satietyCostPerPoint 扣 1 点饱食度）
    int starveDamageCooldown_ = 0;    // 仅 Starving 的扣血倒计时（10 -> ... -> 0 扣血并重装）
    int eatCooldown_ = 0;             // 吃粮冷却（applyMeal 置 eatCooldownTicks，默认 4；每 tick execute 开头递减）
    int restHealAccum_ = 0;           // Stage 2：据点 Rest 态回血累计器（满 10 回 +2 血）
    // 生理三态（替代旧 bool weakened_）：satiety_<=0 时免疫职业进 Weakened、非免疫职业进 Starving；
    // 仅 applyMeal 使 satiety_>0 时回到 Healthy。静态类型 int 折入 mixInto()。
    ResidentCondition condition_ = ResidentCondition::Healthy;
    bool homeless_ = false;           // v5：是否处于超容无家可归状态（禁食禁回血、每 tick 扣 1 血；进指纹）

    int moveCooldown_ = 0;

    GroupOrder heldOrder_{};
    CarryResource carryingType_ = CarryResource::None;
    int carryingAmount_ = 0;
    int carryCapacity_ = 1;

    std::uint64_t claimedEntityId_ = 0;
    bool hasOreClaim_ = false;
    Vec2 claimedOrePos_{};
    Vec2 workStandPos_{};

    // ---------------- 观测用（不进指纹）----------------
    std::uint64_t tick_ = 0;
    std::uint64_t decisionCount_ = 0;
    std::vector<Candidate> lastCandidates_;
    std::optional<DecisionRecord> lastDecision_;

    // tools/verify.cpp 的“全字段指纹扰动”探针：仅在测试里直接扰动私有成员，
    // 证明每个新状态位都真的进入 mixInto()；生产代码绝不使用。
    friend struct ResidentFingerprintProbe;
};

}  // namespace tk
