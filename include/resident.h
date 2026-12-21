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
#include <functional>
#include <optional>
#include <vector>

#include "color.h"
#include "combat.h"
#include "config.h"
#include "contract.h"
#include "decision.h"
#include "kingdom_base.h"
#include "vec2.h"

namespace tk {

class GameMap;
class ResourceField;
class BuildingField;
struct Building;
class TargetClaimTable;
class Fingerprint;
enum class Tile;
enum class ResourceType;
struct Resource;

// v6 Round 4：只读怪物快照（id + 位置）。个体层据此在 ⑤ 主动迎击半径内怪物，
// 不反向 include monster.h（依赖单向：monster 层不认识 Resident，resident 层也不认识 MonsterField）。
struct MonsterSnapshot {
    std::uint64_t id = 0;
    Vec2 pos{};
};

enum class ResidentRole {
    Woodcutter,  // 伐木工：attack=combat.workerAttack（4），砍树 6 tick，背 1 木材
    Hunter,      // 猎人：attack=combat.hunterAttack（20），免疫饥饿扣血（进 Weakened），吃肉恢复 2x(+10)
    Miner,       // 矿工：attack=4，站在矿脉相邻可通行格读条 10 tick，背 3 铁矿
    Builder,     // 工匠：attack=4，背 1，修一切建筑；独占认领 UnderConstruction 工地逐 tick 施工
    Farmer,      // 农民：attack=4，背 farmerCarryCapacity（默认 12）小麦；1 对 1 绑定 1 座完工农场种收
    Civilian,    // 居民（v5）：无职业自由人口，在据点吃粮休息，不生产、不作战（attack=0，不迎击不逃跑）
    Soldier,     // 士兵（v5 预留骨架）：非生产作战群体，不参与采集/建造/农耕（attack=20 预留配置位）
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
// v6 Round 4：攻击力统一取自 CombatConfig（唯一伤害表）；rcfg 仍负责负重/免疫/生肉恢复等。
// combat 默认取 CombatConfig{}，旧调用点不传时与生产默认同源。
RoleTraits roleTraits(ResidentRole role, const ResidentConfig& rcfg,
                      const CombatConfig& combat = CombatConfig{});
const char* residentRoleName(ResidentRole role);
// v6 Round 6：统一角色最大生命值（士兵取 rcfg.soldierMaxHp=150，其余 rcfg.maxHp=100）。
[[nodiscard]] int maxHpForRole(ResidentRole role, const ResidentConfig& rcfg);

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
             bool roleLocked = false, const CombatConfig& combat = CombatConfig{});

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
                BuildingField* buildings = nullptr, const BuildingConfig* bcfg = nullptr,
                int availWood = 0, int availIron = 0);

    // ⑤ 执行：可改 map（采矿枯竭）/field（砍、杀）/claims（释放）。
    // occupiedByOthers 是本 tick ⑤ 按固定顺序维护的实时其他王国实体占位。
    ActionResult execute(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                         const ResidentConfig& rcfg, const KingdomBase& base,
                         const std::vector<Vec2>& occupiedByOthers = {},
                         BuildingField* buildings = nullptr, const BuildingConfig* bcfg = nullptr,
                         const std::vector<MonsterSnapshot>* monsters = nullptr,
                         const CombatConfig& combat = CombatConfig{}, bool baseHasFood = false);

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
    // v6 Round 3：当前工匠锁定的作业类型是否为修复（边缘邻格站位；仅供只读观测/自检）。
    bool isRepairingWork() const;

    // v6 Round 3 边缘邻格站位工具（工匠修复唯一合法站位：占地外、可通行、未被占、与占地某格曼哈顿距离恰 1）。
    // validRepairStand 校验单个格；repairStandCandidates 按 y 升序 -> x 升序去重枚举造物外缘所有合法格。
    [[nodiscard]] static bool validRepairStand(const GameMap& map, const Building& building,
                                               const Vec2& pos,
                                               const std::function<bool(const Vec2&)>& isBlocked);
    [[nodiscard]] static std::vector<Vec2> repairStandCandidates(
        const GameMap& map, const Building& building,
        const std::function<bool(const Vec2&)>& isBlocked);

    int hp() const { return hp_; }
    int satiety() const { return satiety_; }
    bool isAlive() const { return hp_ > 0; }
    bool isHomeless() const { return homeless_; }
    void setHomeless(bool homeless) { homeless_ = homeless; }
    int attackCooldown() const { return attackCooldown_; }

    // v6 Round 4：内核 ⑥ 对居民的唯一战斗伤害入口。扣减 hp_ = max(0, hp_ - max(0, amount))，
    // 返回实际扣血量（已死亡/amount<=0 返回 0）；hp<=0 的原子清理由内核 ⑥-1a 统一执行。
    int applyCombatDamage(int amount);

    // ---- v6 Round 6：士兵本体只读查询（全部行为状态进指纹）----
    [[nodiscard]] int maxHp(const ResidentConfig& rcfg) const { return maxHpForRole(role_, rcfg); }
    [[nodiscard]] int carriedFood() const { return carriedFood_; }
    [[nodiscard]] SoldierState soldierState() const { return soldierState_; }
    [[nodiscard]] SoldierState previousSoldierState() const { return prevSoldierState_; }
    [[nodiscard]] std::uint64_t combatTargetMonsterId() const { return combatTargetMonsterId_; }
    [[nodiscard]] SoldierMissionKind missionKind() const { return missionKind_; }
    [[nodiscard]] int alertZoneId() const { return alertZoneId_; }
    [[nodiscard]] int patrolRouteTicks() const { return patrolRouteTicks_; }
    [[nodiscard]] std::size_t patrolWaypointIndex() const { return patrolWaypointIndex_; }
    [[nodiscard]] const std::vector<Vec2>& patrolWaypoints() const { return patrolWaypoints_; }
    [[nodiscard]] bool soldierResupplyBlockedEmpty() const { return soldierResupplyBlockedEmpty_; }
    [[nodiscard]] bool hasPendingInjuryReport() const { return hasRecentCombatInjury_; }
    [[nodiscard]] const Vec2& lastInjuryPos() const { return lastInjuryPos_; }

    // v6 Round 6：士兵群体层任务回填（仅士兵在据点内转化/补粮结算完成时调用）。
    void applySoldierAssignment(const SoldierAssignment& assignment);
    // 内核 ⑥-2b 权威补粮落盘：士兵从传入库存（引用 game.wheat/game.meat）先小麦后肉补粮，
    // 优先补满自身饱食至 100，再补 carriedFood_ 至 target（允许溢出封顶 pouchCap）；
    // 每消耗 1 份同步累加 wheatEatenTotal / meatEatenTotal；返回本次实际增加的等效饱食度。
    int resupplyFromStock(int& stockWheat, int& stockMeat, int& wheatEatenTotal,
                          int& meatEatenTotal, int target, const ResidentConfig& rcfg);
    // 补粮结算收尾：actualAdded<=0 标记“空仓补0出发”防重入；立刻切回 Alert 并清战斗锁定。
    void finishSoldierResupply(int actualAdded);
    // 工人受怪物真实伤害时记录最近受击坐标（待回据点随 MemberReport 上报群体层）。
    void recordCombatInjury();
    void acknowledgeInjuryReport();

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
                      BuildingField* buildings = nullptr,
                      const CombatConfig& combat = CombatConfig{});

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
        // Construction：工匠在工地站位施工；Repair：工匠站造物边缘相邻格修复；
        // Harvest/Sow：农民站上自家农场的 Mature/Empty 格读条。
        enum class Kind { None, Tree, Animal, Ore, Construction, Harvest, Sow, Repair };
        Kind kind = Kind::None;
        std::uint64_t entityId = 0;
        Vec2 position{};   // 树/动物当前位置，或矿脉格
        Vec2 standPos{};   // 矿工读条站位；树=目标格
        int distance = 0;  // 到目标（或矿石）的曼哈顿距离，用于代价特征
        long long tripTicks = 0;         // 精确物理往返 T_trip（仅非免疫职业门控用）
        long long satietyRequired = 0;   // 该目标/站位的精确饱食门槛 S_req
        double score = 0.0;              // 工匠“新建 vs 修复”动态打分（仅 Builder 候选使用）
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
                        TravelTables* outTables = nullptr, int availWood = 0,
                        int availIron = 0) const;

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
                          const TravelTables* cachedTables = nullptr, int availWood = 0,
                          int availIron = 0);

    ActionResult actWorkWoodcutter(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                                   const ResidentConfig& rcfg, const BlockedGrid& blocked);
    ActionResult actWorkHunter(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                               const ResidentConfig& rcfg, const BlockedGrid& blocked,
                               const CombatConfig& combat);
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
    // 士兵专用生理结算：恒 6 点消耗，每满 36 点优先扣 carriedFood_ 1 点（自身饱食保持 100），
    // 粮袋归零后才扣自身饱食进入 Starving（无猎人免疫）。
    void settleSoldierPhysiology(const ResidentConfig& rcfg, ActionResult& result);
    // 士兵独立执行管线（Alert / Combat / Resupply 三态 + 5x5 侦查 + 边巡逻边回血）。
    void executeSoldier(GameMap& map, const ResidentConfig& rcfg, const KingdomBase& base,
                        const std::vector<Vec2>& occupiedByOthers, const BuildingField* buildings,
                        const BuildingConfig* bcfg, const std::vector<MonsterSnapshot>* monsters,
                        const CombatConfig& combat, bool baseHasFood, ActionResult& result);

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
    // v6 Round 4：对角格（3x3 内非近战）主动迎击怪物时，朝目标走 1 步到正交邻格；
    // 避开障碍（地形/占位建筑容量）与其它怪物（目标怪物本身是终点，不算阻挡）。
    bool stepTowardMonster(const GameMap& map, const MonsterSnapshot& target,
                           const std::vector<MonsterSnapshot>& monsters,
                           const ResidentConfig& rcfg, const BlockedGrid& blocked);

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
    int restHealAccum_ = 0;           // v6 全职业统一：据点 Rest 态回血累计器（仅 !homeless_ && Healthy && satiety_ > restExitSatiety && hp_ < maxHp 时累加；满 restHealIntervalTicks(10) 回 +restHealAmount(10) 血，封顶 maxHp；不满足即清零）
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
    // v6 Round 3：当前工匠锁定的作业类型（Construction / Repair / None）；其它职业恒 None。
    // 行为状态：决定工匠 ⑤ 是中心读条施工还是边缘邻格申报修复，必须进指纹。
    WorkOption::Kind workKind_ = WorkOption::Kind::None;

    // ---- v6 Round 6：士兵全部行为状态（全部必须进指纹）----
    SoldierState soldierState_ = SoldierState::Alert;
    SoldierState prevSoldierState_ = SoldierState::Alert;  // Combat 脱战回到 Alert 或 Resupply
    int carriedFood_ = 0;                                  // 随身粮袋点数 [0, soldierFoodPouchCap]
    std::uint64_t combatTargetMonsterId_ = 0;              // Combat 锁定的怪物 id（脱战清 0）
    SoldierMissionKind missionKind_ = SoldierMissionKind::Patrol;
    int alertZoneId_ = -1;
    int patrolRouteTicks_ = 0;
    std::size_t patrolWaypointIndex_ = 0;
    std::vector<Vec2> patrolWaypoints_;                    // 群体层分派的闭合航点
    bool soldierResupplyBlockedEmpty_ = false;             // 刚在零库存据点补 0 出发 -> 未再回补前不重入 Resupply
    bool hasRecentCombatInjury_ = false;                   // 工人受击待上报（回据点随 MemberReport 消费）
    Vec2 lastInjuryPos_{};                                 // 最近一次受击坐标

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
