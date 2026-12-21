// ============================================================================
// contract.h —— 层与层之间的唯一契约（v5 三层双向压缩架构）
// ----------------------------------------------------------------------------
//   下行：王国层 ──KingdomDirective(6 压力)──▶ 三大群体层 ──GroupOrder(2 字段)──▶ 个体层
//   上行：个体层 ──MemberReport(仅据点内)──▶ 三大群体层 ──O(1) GroupSummary──▶ 王国层
//   申报：个体层 ──ActionResult(交货/吃粮/事件)──▶ 内核 ⑥ 权威落盘
//
// 依赖铁律：本文件只依赖 decision.h / vec2.h；严禁包含 resident.h / building.h / kingdom.h。
// 非法状态不可表示：KingdomActionKind 绝不包含任何分配/招募猎人的动作。
// ============================================================================
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "decision.h"
#include "vec2.h"

namespace tk {

// ===========================================================================
// 零、三大群体与轻量子专业标签（避免群体层反向依赖 resident.h）
// ===========================================================================
enum class GroupKind {
    Civilian,  // 居民群体：无职业自由人口（所有新增人口默认出生在此）
    Worker,    // 工作群体：伐木/猎人/矿工/工匠/农民
    Soldier,   // 士兵群体：独立非生产作战群体（预留骨架）
};

const char* groupKindName(GroupKind kind);

// v6 Round 5：近期窗口死亡的真实死因（供群体层 O(1) 分类上报、王国层只把 Combat 计入防御压力）。
//   Starve   ：饥饿扣血致死（非猎人 Starving 扣血至 hp<=0，或士兵等非免疫职业饿死）
//   Homeless ：无家可归每 tick 扣血致死
//   Combat   ：被怪物击杀（战斗阵亡；饿死/无房死绝不混入，避免误触发狂招士兵）
enum class DeathCause {
    Starve,
    Homeless,
    Combat,
};

const char* deathCauseName(DeathCause cause);

enum class WorkSpecialty {
    None,        // 居民（无生产职业）
    Woodcutter,  // 伐木工
    Hunter,      // 猎人（仅开局存在，永不新增）
    Miner,       // 矿工
    Builder,     // 工匠
    Farmer,      // 农民
    Soldier,     // 士兵（预留骨架）
};

constexpr int kWorkerSpecialtyCount = 5;  // [Woodcutter, Hunter, Miner, Builder, Farmer]

const char* workSpecialtyName(WorkSpecialty specialty);
// 仅 5 个工作工种返回 0..4（Woodcutter=0, Hunter=1, Miner=2, Builder=3, Farmer=4）；其余返回 -1。
[[nodiscard]] int workerSpecialtySlot(WorkSpecialty specialty);

// ===========================================================================
// 一、王国层 -> 群体层：6 路压力指令（替代原 KingdomDemand）
// ===========================================================================
struct KingdomDirective {
    int woodPressure = 0;     // 0..100，手动催木 + 计划建筑/配装缺木自动压力
    int foodPressure = 0;     // 0..100，替代原 meatPressure：饥饿上报 + 自治周转储备 + 手动肉类订单缺口
    int ironPressure = 0;     // 0..100，手动催铁 + 计划造物（农场/住房）/配装缺铁自动压力
    int buildPressure = 0;    // 0..100，存在 UnderConstruction 工地时拉满，工匠读它
    int farmPressure = 0;     // 0..100，存在待播种/待收获格时 >= farmPressureFloor，农民读它
    int defensePressure = 0;  // 0..100，v6 Round 5：仅由近期战斗阵亡 + 造物受损/被毁汇总（饿死/无房死不计）
};

// ===========================================================================
// 二、可携带资源（个体背负 / ActionResult.deliveredType）
// ===========================================================================
enum class CarryResource {
    None,
    Wood,
    Meat,
    Iron,
    Wheat,  // 小麦（农民收获入库的新食物；吃一份恢复 +3 饱食度）
};

const char* carryResourceName(CarryResource resource);

// ===========================================================================
// 三、个体层状态与正交生理三态
// ===========================================================================
enum class ResidentState {
    Idle,    // 待命：在据点内站着不动
    Work,    // 工作：按职业伐木 / 狩猎 / 采矿 / 施工 / 农耕（河里半速）
    Return,  // 返回：回到据点内有空容量的格，踏入即交货
    Rest,    // 休息：在据点内进食/回血休养
};

// 顺序必须与群体层 kFitTable 的列顺序一致：Idle, Work, Return, Rest。
constexpr int kResidentStateCount = 4;

const char* residentStateName(ResidentState state);

// ---- v6 Round 6：士兵独立三态（§1.4；ResidentState 保持 4 态不变）----
//   Alert    ：巡逻警戒（按群体层分派的 Patrol / AreaAlert 航点行动，可边巡逻边回血）
//   Combat   ：5x5 内发现怪物 -> 追击/近战，脱战回到 prevSoldierState（Alert 或 Resupply）
//   Resupply ：随身粮袋不足返航阈值 -> 回据点补粮（途中遇怪同样先切 Combat 再继续返航）
enum class SoldierState {
    Alert,
    Combat,
    Resupply,
};

const char* soldierStateName(SoldierState state);

// v6 Round 6：士兵群体层双重调度任务类型（Patrol 绕造物/据点外围；AreaAlert 前往最高权重区域警戒）。
enum class SoldierMissionKind {
    Patrol,
    AreaAlert,
};

const char* soldierMissionKindName(SoldierMissionKind kind);

// 群体层 -> 个体层：一份确定性的士兵任务指派（仅士兵在据点内转化/补粮结算完成时领取）。
struct SoldierAssignment {
    SoldierMissionKind kind = SoldierMissionKind::Patrol;
    int zoneId = -1;             // AreaAlert 目标区域；Patrol 恒 -1
    int routeTicks = 0;          // 本次闭合巡逻/警戒路线耗时（平地 2 tick/格、水里 4 tick/格）
    std::vector<Vec2> waypoints; // 闭合航点（野外沿用到下次返航补粮）
};

enum class ResidentCondition {
    Healthy,   // 正常（satiety_ > 0；有房时可在据点 Rest 回血）
    Weakened,  // 虚弱（免疫饥饿扣血职业饿到 0：不回血、不扣血、仍可 Work/Return）
    Starving,  // 饥饿（非免疫职业饿到 0：不回血、按间隔持续扣血至死亡、不可 Work、野外冻结）
};

const char* residentConditionName(ResidentCondition condition);

// ===========================================================================
// 四、群体层 -> 个体层（保持 2 字段）
// ===========================================================================
enum class GroupTask {
    Standby,  // 0: 待命（居民群体恒下发 Standby）
    Harvest,  // 1: 伐木（木压力）
    Hunt,     // 2: 狩猎（粮压力）
    Mine,     // 3: 采矿（铁压力）
    Build,    // 4: 建造（建造压力）
    Farm,     // 5: 农耕（农耕压力）
    Defend,   // 6: 防御（防御压力，士兵预留骨架）
};

const char* groupTaskName(GroupTask task);

struct GroupOrder {
    GroupTask task = GroupTask::Standby;
    double weight = 1.0;  // 命令权重 = beta（随缺口比例变化；Standby=1.0）

    // 这个任务下，某个状态有多值得做（0..1）。表在 group.cpp。
    double fit(ResidentState state) const;
};

// ===========================================================================
// 五、个体层 -> 内核（申报）
// ===========================================================================
struct ActionResult {
    CarryResource deliveredType = CarryResource::None;
    int deliveredAmount = 0;

    bool treeFell = false;
    bool preyKilled = false;
    bool oreMined = false;
    bool oreDepleted = false;

    // ---- 生理契约 ----
    bool requestEatFood = false;     // 据点内 Idle/Rest 且有房、冷却结束、饱食<=触发线；内核 ⑥-2 审批
    bool enteredWeakened = false;    // 本 tick 刚进入 Weakened（免疫职业首次 satiety<=0）
    bool enteredStarving = false;    // 本 tick 刚进入 Starving（非免疫职业首次 satiety<=0）
    bool tookStarveDamage = false;   // 本 tick 因 Starving 扣血且 hp 实际下降
    bool tookHomelessDamage = false; // 本 tick 因 Homeless 无家可归扣血且 hp 实际下降
    bool healedInRest = false;       // 本 tick 在据点 Rest 态恢复了血量（仅 Healthy && satiety>restExitSatiety && !homeless）

    // ---- 建造 / 农耕事件标记 ----
    bool farmConstructed = false;
    bool houseConstructed = false;
    bool treeFarmConstructed = false;  // v6 Round 2：完工的是一座树场（与农场/住房事件分离）
    bool cropSowed = false;
    bool cropHarvested = false;

    // ---- v6 Round 3：工匠修复申报 ----
    // 非 0：工匠在 ⑤ 已站上合法边缘邻格，申报对本 tick 对该受损造物执行 1 tick 修复；
    // 内核 ⑥ 按 BuildingField::quoteRepairTick 唯一权威报价扣料并调用 repairBuilding 落盘。
    // 个体层绝不直接扣库存或改造物 hp（AGENTS.md #6：一个事实只有一个权威副本）。
    std::uint64_t requestRepairBuildingId = 0;

    // ---- v6 Round 4：统一攻击模块 · 个体层 -> 内核的攻怪申报 ----
    // 工人在 ⑤ 主动迎击时只申报"对哪只怪物造成多少伤害"；怪物受伤/击杀/移除与
    // 观测计数全部由内核 ⑥ 权威落盘（attackMonsterId==0 表示本 tick 未攻击怪物）。
    std::uint64_t attackMonsterId = 0;
    int attackMonsterDamage = 0;

    // ---- v6 Round 6：士兵随身补粮申报（个体层只申报，内核 ⑥-2b 权威扣小麦/肉并回填）----
    bool requestSoldierResupply = false;
    int soldierResupplyTarget = 0;
};

// ===========================================================================
// 六、个体层 -> 所属群体层（上行，仅据点内上报）
// ===========================================================================
struct MemberReport {
    std::uint64_t id = 0;
    GroupKind group = GroupKind::Worker;
    WorkSpecialty specialty = WorkSpecialty::None;
    int satiety = 0;
    int maxSatiety = 0;
    ResidentCondition condition = ResidentCondition::Healthy;
    bool homeless = false;
    bool reassignable = false;  // 非元老且在据点内空手、未绑定农田、可被转职或撤回
    // ---- v6 Round 6 ----
    SoldierState soldierState = SoldierState::Alert;  // 士兵当前行为三态（士兵群体层可见；王国层只见 O(1) 摘要）
    bool hasRecentCombatInjury = false;               // 工人受怪物攻击受伤待上报（仅群体层消费坐标）
    Vec2 lastInjuryPos{};                             // 最近一次受击坐标（王国层绝不读取）
    bool draftableToSoldier = false;                  // 非元老、非猎人、据点内可强转士兵的工人（含已绑定农民）

    [[nodiscard]] bool isWeakened() const { return condition == ResidentCondition::Weakened; }
    [[nodiscard]] bool isStarving() const { return condition == ResidentCondition::Starving; }
};

// ===========================================================================
// 七、群体层 -> 王国层（严格 O(1) 定长压缩摘要）
// ===========================================================================
struct GroupSummary {
    int headcount = 0;           // 该群体当前存活总人数（权威计数）
    int starvingCount = 0;       // 处于 Starving 的人数
    int weakenedCount = 0;       // 处于 Weakened 的人数（用于零库存急救与观测）
    int hungryCount = 0;         // satiety <= hungerReportThreshold 的人数
    int homelessCount = 0;       // 处于 Homeless 的人数
    int dyingCount = 0;          // (Starving || Homeless) 并集去重人数
    int foodNeedSatiety = 0;     // 该群体上报饥饿成员的总缺粮饱食度
    int foodNeedMeatBlocks = 0;  // 兼容非自治 wheat==0 的按职业 meatRestore 向上取整块数之和
    int avgSatietyPct = 100;     // 该群体平均饱食百分比 (0..100)
    int reassignableCount = 0;   // 该群体内据点空手可调配的非元老人数

    // ---- v6 Round 5：近期窗口死因区分计数（严格 O(1) 标量；由群体层维护的计数表直接给出，不遍历明细）----
    // 三组计数彼此互斥、只统计最近 casualtyWindowTicks 内、pruneCasualties 尚未裁剪掉的死亡记录。
    int recentStarveDeaths = 0;    // 近期饿死人数（严禁计入防御压力）
    int recentHomelessDeaths = 0;  // 近期无家可归死人数（严禁计入防御压力）
    int recentCombatDeaths = 0;    // 近期被怪物击杀人数（战斗阵亡；防御压力唯一死亡来源）
};

struct CivilianGroupSummary {
    GroupSummary base;
};

struct WorkerGroupSummary {
    GroupSummary base;
    std::array<int, kWorkerSpecialtyCount> roleCounts{};          // [Woodcutter, Hunter, Miner, Builder, Farmer]
    std::array<int, kWorkerSpecialtyCount> reassignableByRole{};  // 各工种据点空手可调配/可撤回非元老人数
    int draftableToSoldierCount = 0;  // 据点内非元老、非猎人、可强转士兵的工人数（含已绑定农田/树场农民）
};

struct SoldierGroupSummary {
    GroupSummary base;
    int readyCount = 0;     // 健康且有房的可战人数
    int combatCount = 0;    // 当前处于 Combat 的士兵数（O(1) 计数）
    int resupplyCount = 0;  // 当前处于 Resupply 的士兵数（O(1) 计数）
};

struct ThreeGroupSummaries {
    CivilianGroupSummary civilians;
    WorkerGroupSummary workers;
    SoldierGroupSummary soldiers;
};

// ===========================================================================
// 八、王国层自主演化经济契约
// ---------------------------------------------------------------------------
// 猎人是开局限定特殊职业：本枚举绝不包含任何分配/招募猎人的动作（非法状态不可表示）。
// ===========================================================================
enum class KingdomActionKind {
    Hold,              // 维持现状
    PlanFarm,          // 规划 3x3 农场（据点外）
    PlanHouse,         // 规划 1x1 住房（据点内，单格容量 1 -> 4）
    AssignWoodcutter,  // 调配为伐木工（免费）
    AssignMiner,       // 调配为矿工（一次性耗木）
    AssignBuilder,     // 调配为工匠（一次性耗铁）
    AssignFarmer,      // 调配为农民（一次性耗木 + 铁）
    AssignSoldier,     // 调配为士兵（预留骨架）
    DismissToCivilian, // 将闲置过剩非元老工人免费撤回居民群体
};

const char* kingdomActionName(KingdomActionKind action);

// 一次性职业装备消耗（木 + 铁）。
struct EquipmentCost {
    int wood = 0;
    int iron = 0;
};

// 内核 -> 王国 的世界账本与三群体定长上行摘要（替代原 KingdomEconomySnapshot）。
struct WorldEconomyFacts {
    // 权威库存
    int wood = 0;
    int meat = 0;
    int iron = 0;
    int wheat = 0;

    // 住房容量与人口增长时钟
    int housingCapacity = 100;
    int maxPopulationCap = 400;
    int ticksToNextBirth = 100;

    // 建筑工地现状
    int plannedFarms = 0;
    int buildingFarms = 0;
    int completedFarms = 0;
    int plannedHouses = 0;
    int buildingHouses = 0;
    int completedHouses = 0;
    bool hasAvailableFarmSite = false;
    bool hasAvailableHouseSite = false;
    int damagedBuildings = 0;  // v6 Round 3：已开工/已完工且 0 < hp < maxHp 的受损造物数（无受损=0）

    // ---- v6 Round 5：宏观战损与士兵阵亡事实（全部 O(1) 标量）----
    int recentBuildingDamageHp = 0;   // 近期窗口内造物受怪物攻击实际损失的总 HP
    int recentBuildingsDestroyed = 0; // 近期窗口内被怪物摧毁的造物数
    int totalSoldierDeaths = 0;       // 累计士兵阵亡数（供王国判断是否补兵）

    // 三群体定长压缩上行摘要
    CivilianGroupSummary civilians;
    WorkerGroupSummary workers;
    SoldierGroupSummary soldiers;
};

// 王国层决策候选（复用 ScoreTerms；买不起的候选 feasible=false 且 total()=0）。
struct KingdomCandidate {
    KingdomActionKind action = KingdomActionKind::Hold;
    ScoreTerms terms;
    bool feasible = true;
    const char* note = "";
    [[nodiscard]] double total() const;
};

// 王国层决策账本（仅观测/渲染/自检；由 lastEconomyDecision() 返回，不进指纹）。
struct KingdomDecisionRecord {
    std::uint64_t tick = 0;
    KingdomActionKind chosen = KingdomActionKind::Hold;
    double chosenScore = 0.0;  // 被选中动作的总分（只读观测；Hold 为基准分）
    const char* reason = "";
    std::vector<KingdomCandidate> top;
};

}  // namespace tk
