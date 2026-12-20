// ============================================================================
// contract.h —— 层与层之间的契约（v4 生理三态：Healthy / Weakened / Starving）
// ----------------------------------------------------------------------------
// 王国层 ──KingdomDemand{木/肉/铁压力}──▶ 群体层 ──GroupOrder{任务,权重,契合度}──▶ 个体层
//   ▲                                                                              │
//   └──── ActionResult{交货/吃生肉请求 + 事件标记} ◀────────────────────────────────┘
//   ▲                                                                              │
//   └──── ResidentStatusReport{饱食/血量/生理三态} ◀── 仅在据点内上报（双向禁止心灵感应）───┘
//
// 两条原则不变：只读快照进、申报值出来；非法状态不可表示。
// ============================================================================
#pragma once

#include <cstdint>
#include <vector>

#include "decision.h"
#include "vec2.h"

namespace tk {

// ===========================================================================
// 一、王国层 -> 群体层：三类资源的缺口比例压力
// ===========================================================================
struct KingdomDemand {
    int woodPressure = 0;  // 0..100，越高越缺木材
    int meatPressure = 0;  // 0..100，越高越缺肉
    int ironPressure = 0;  // 0..100，越高越缺铁矿
    // ---- Round 2：建筑与农耕两路压力 ----
    int buildPressure = 0; // 0..pressureMax：存在 UnderConstruction 工地时拉满，工匠读它
    int farmPressure = 0;  // 0..pressureMax：存在待播种/待收获格时至少 farmPressureFloor，农民读它
};

// ===========================================================================
// 二、三类可携带资源（个体背负 / ActionResult.deliveredType）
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
// 三、个体层状态
// ===========================================================================
enum class ResidentState {
    Idle,    // 待命：在据点内站着不动
    Work,    // 工作：按职业伐木 / 狩猎 / 采矿（河里半速）
    Return,  // 返回：回到 10x10 据点内未被占用的空格，踏入即交货
    Rest,    // 休息：在据点内进食/回血休养（v4 Stage 2 随 α 启用）
};

// 顺序必须与群体层 kFitTable 的列顺序一致：Idle, Work, Return, Rest。
constexpr int kResidentStateCount = 4;

const char* residentStateName(ResidentState state);

// ---------------------------------------------------------------------------
// 三·二 正交生理状态（v4 三态拆分）：与 ResidentState 四态正交。
//   Healthy  ：正常（satiety_ > 0；可在据点 Rest 中回血）
//   Weakened ：虚弱（免疫饥饿扣血的职业，如猎人，饥饿到 0 时进入）：
//              不回血、不扣血、仍可正常 Work 打猎与 Return 归巢
//   Starving ：饥饿（非免疫职业，如伐木工/矿工，饥饿到 0 时进入）：
//              不回血、按间隔持续扣血至 minHpFloor、不可 Work、野外原地待命
// ---------------------------------------------------------------------------
enum class ResidentCondition {
    Healthy,
    Weakened,
    Starving,
};

const char* residentConditionName(ResidentCondition condition);

// ===========================================================================
// 四、群体层 -> 个体层
// ===========================================================================
// 任务按资源分成三类干活 + Standby。个体不查表猜任务，只读 fit(state)。
enum class GroupTask {
    Standby,  // 待命：没缺口
    Harvest,  // 伐木（木群体命令）
    Hunt,     // 狩猎（肉群体命令）
    Mine,     // 采矿（铁群体命令）
    Build,    // 建造（建筑群体命令：buildPressure）
    Farm,     // 农耕（农场群体命令：farmPressure）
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
// 只申报，不自己记库存：交货只在 Return 踏入据点时发生。
//   deliveredType/Amount：本 tick 回到据点入库的单一资源（None/0 = 未交货）。
//   事件标记：供 ⑥ 生成事件消息与自检；砍倒/击杀/采矿本身不入库。
struct ActionResult {
    CarryResource deliveredType = CarryResource::None;
    int deliveredAmount = 0;

    bool treeFell = false;    // 本 tick 砍倒一棵树（+1 Wood 已记入背负）
    bool preyKilled = false;  // 本 tick 击杀一只动物（全部产肉已记入背负）
    bool oreMined = false;    // 本 tick 挖出一趟铁矿（产量已记入背负）
    bool oreDepleted = false; // 本 tick 的挖掘使该矿脉格储量归零并变为 Floor

    // ---- v4 生理契约 ----
    // Round 2：requestEatFood 统一升级为 requestEatFood——只申报“我想吃一份粮”，
    // 吃哪种由 ⑥-2 按职业与库存优先级决定后扣库存（肉或小麦）再回调 applyMeal。
    bool requestEatFood = false;   // 本 tick 在据点内 Idle/Rest 请求进食；内核 ⑥-2 权威审批
    bool enteredWeakened = false;  // 本 tick 刚进入 Weakened（免疫饥饿扣血的职业首次 satiety<=0；不扣血）
    bool enteredStarving = false;  // 本 tick 刚进入 Starving（非免疫职业首次 satiety<=0；开始按间隔扣血）
    bool tookStarveDamage = false; // 本 tick 仅 Starving 触发扣血且 hp 实际下降（到 minHpFloor 后不再置真）
    bool healedInRest = false;     // 本 tick 在据点 Rest 态恢复了血量（仅 Healthy && satiety>0）

    // ---- Round 2：建造/农耕事件标记 ----
    bool farmConstructed = false;  // 工匠本 tick 施工使建筑完工转 Completed（CarryResource::None，不背货）
    bool cropSowed = false;        // 农民本 tick 完成一格播种（Empty -> Growing(0)）
    bool cropHarvested = false;    // 农民本 tick 完成一格收获（Mature -> Empty，小麦已入背）
};

// ===========================================================================
// 六、个体层 -> 王国层（上行）：仅在据点内上报的生理状态快照（v4）
// ---------------------------------------------------------------------------
// 王国只认这份“居民回到据点亲口报上来”的副本；野外状态绝不上报，
// 所以王国不会心灵感应野外个体的饱食度，反之野外个体也沿用旧令、不接最新命令。
// meatSatietyRestore 由个体按自身职业特质填写（如猎人 10、其余 5），
// 使王国无需依赖 ResidentRole 就能准确估算需肉块数（保持单向依赖）。
struct ResidentStatusReport {
    std::uint64_t residentId = 0;
    int satiety = 0;
    int maxSatiety = 0;
    int hp = 0;
    int maxHp = 0;
    ResidentCondition condition = ResidentCondition::Healthy;  // 生理三态（健康/虚弱/饥饿）
    int meatSatietyRestore = 0;  // 0 时由王国回退到 ResidentConfig::meatSatietyRestore

    // 可读性 helper：报告只携带三态 condition，派生判断一律由它派生，不另存布尔副本。
    [[nodiscard]] bool isWeakened() const { return condition == ResidentCondition::Weakened; }
    [[nodiscard]] bool isStarving() const { return condition == ResidentCondition::Starving; }
};

// ===========================================================================
// 七、王国层自主演化经济契约（外生人口增长 + 压力驱动建农场 + 新增人口动态转职）
// ---------------------------------------------------------------------------
// 王国层只读快照由编排层在 ⑥-3 组装后传入；Kingdom 绝不 include resident.h /
// building.h，也不读取野外个体或野生动物位置（双向禁止心灵感应）。
// 王国层只输出 KingdomActionKind 申报；实际规划农场与据点内转职由内核 ⑥ 权威落盘。
// 猎人是开局限定特殊职业：本枚举不包含任何分配/招募猎人的动作（非法状态不可表示）。
// ===========================================================================
enum class KingdomActionKind {
    Hold,              // 维持现状（仅靠压力调度）
    PlanFarm,          // 规划一座新 3x3 农场
    AssignWoodcutter,  // 调配/转职 1 名新增人口为伐木工
    AssignBuilder,     // 调配/转职 1 名新增人口为工匠
    AssignFarmer,      // 调配/转职 1 名新增人口为农民
    AssignMiner,       // 调配/转职 1 名新增人口为矿工
};

const char* kingdomActionName(KingdomActionKind action);

// 王国层自主经济只读快照：地图尺寸、库存、在编人数/职业计数、建筑计数、压力与可转职性。
struct KingdomEconomySnapshot {
    int mapWidth = 50;
    int mapHeight = 50;
    int currentWood = 0;
    int currentMeat = 0;
    int currentWheat = 0;
    int totalResidents = 0;
    int woodcutterCount = 0;
    int hunterCount = 0;
    int minerCount = 0;
    int builderCount = 0;
    int farmerCount = 0;
    int plannedFarms = 0;
    int buildingFarms = 0;
    int completedFarms = 0;
    int boundFarmers = 0;              // 已绑定完工农场的农民数
    int woodPressure = 0;              // 当前木材压力（0..100）
    int ironPressure = 0;              // 当前铁矿压力（0..100）
    int buildPressure = 0;             // 当前建造压力（0..100）
    bool canReassignToWoodcutter = false;
    bool canReassignToBuilder = false;
    bool canReassignToFarmer = false;
    bool canReassignToMiner = false;
    bool hasAvailableFarmSite = false;
    bool hasAvailableSpawnTile = false;
};

// 尺度无关的边界可达物理指标：王国据点 -> 地图内边界最远角。
struct BoundaryReachMetrics {
    int mapBoundaryRadius = 0;      // R_map_boundary：四内角到据点矩形最大曼哈顿距离
    int tankRadius = 0;             // R_tank：满饱食扣除参照作业读条后物理可安全往返的最大单程半径
    int targetRadius = 0;           // R_target = min(R_map_boundary, R_tank)
    bool tankCoversBoundary = false; // R_tank >= R_map_boundary
    int boundarySatietyRequired = 0; // 完成 R_target 往返 + 参照作业并保留 satiety>=1 的精确饱食预算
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
    double rewardScore = 0.0;
    BoundaryReachMetrics boundary{};
    const char* reason = "";
    std::vector<KingdomCandidate> top;
};

}  // namespace tk
