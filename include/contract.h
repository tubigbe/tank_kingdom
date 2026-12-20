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
    int foodPressure = 0;     // 0..100，替代原 meatPressure，由三群体缺粮汇总算出 + 手动肉压
    int ironPressure = 0;     // 0..100，手动催铁 + 计划住房/配装缺铁自动压力
    int buildPressure = 0;    // 0..100，存在 UnderConstruction 工地时拉满，工匠读它
    int farmPressure = 0;     // 0..100，存在待播种/待收获格时 >= farmPressureFloor，农民读它
    int defensePressure = 0;  // 0..100，预留给 Soldier 群体，现阶段恒 0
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
    bool healedInRest = false;       // 本 tick 在据点 Rest 态恢复了血量（仅 Healthy && satiety>0 && !homeless）

    // ---- 建造 / 农耕事件标记 ----
    bool farmConstructed = false;
    bool cropSowed = false;
    bool cropHarvested = false;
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
};

struct CivilianGroupSummary {
    GroupSummary base;
};

struct WorkerGroupSummary {
    GroupSummary base;
    std::array<int, kWorkerSpecialtyCount> roleCounts{};          // [Woodcutter, Hunter, Miner, Builder, Farmer]
    std::array<int, kWorkerSpecialtyCount> reassignableByRole{};  // 各工种据点空手可调配/可撤回非元老人数
};

struct SoldierGroupSummary {
    GroupSummary base;
    int readyCount = 0;  // 健康且有房的可战人数（现阶段占位）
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
    PlanHouse,         // 规划 1x1 住房（据点内，单格容量 1 -> 4；Step 1 暂不可行）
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
    int mapWidth = 50;   // Step 1 过渡保留（边界指标）；Step 2 删除边界指标后仅作尺寸参考
    int mapHeight = 50;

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

    // 三群体定长压缩上行摘要
    CivilianGroupSummary civilians;
    WorkerGroupSummary workers;
    SoldierGroupSummary soldiers;
};

// Step 1 过渡保留的边界可达指标（Step 2 将彻底删除）。
struct BoundaryReachMetrics {
    int mapBoundaryRadius = 0;
    int tankRadius = 0;
    int targetRadius = 0;
    bool tankCoversBoundary = false;
    int boundarySatietyRequired = 0;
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
    const char* reason = "";
    std::vector<KingdomCandidate> top;
};

}  // namespace tk
