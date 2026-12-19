// ============================================================================
// contract.h —— 层与层之间的契约（v4 Stage 2）
// ----------------------------------------------------------------------------
// 王国层 ──KingdomDemand{木/肉/铁压力}──▶ 群体层 ──GroupOrder{任务,权重,契合度}──▶ 个体层
//   ▲                                                                              │
//   └──── ActionResult{交货/吃生肉请求 + 事件标记} ◀────────────────────────────────┘
//   ▲                                                                              │
//   └──── ResidentStatusReport{饱食/血量/虚弱} ◀── 仅在据点内上报（双向禁止心灵感应）───┘
//
// 两条原则不变：只读快照进、申报值出来；非法状态不可表示。
// ============================================================================
#pragma once

#include <cstdint>

#include "vec2.h"

namespace tk {

// ===========================================================================
// 一、王国层 -> 群体层：三类资源的缺口比例压力
// ===========================================================================
struct KingdomDemand {
    int woodPressure = 0;  // 0..100，越高越缺木材
    int meatPressure = 0;  // 0..100，越高越缺肉
    int ironPressure = 0;  // 0..100，越高越缺铁矿
};

// ===========================================================================
// 二、三类可携带资源（个体背负 / ActionResult.deliveredType）
// ===========================================================================
enum class CarryResource {
    None,
    Wood,
    Meat,
    Iron,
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
// 三·二 正交生理状态（v4）：与 ResidentState 四态正交。
//   Healthy  ：satiety_ > 0
//   Weakened ：satiety_ == 0 的虚弱扣血态（不可工作；野外只能原地待命）
// ---------------------------------------------------------------------------
enum class ResidentCondition {
    Healthy,
    Weakened,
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
    bool requestEatMeat = false;   // 本 tick 在据点内请求消费 1 块肉；内核 ⑥ 权威扣 game.meat
    bool enteredWeakened = false;  // 本 tick 刚进入虚弱（satiety 首次跌到 0；免疫职业不触发）
    bool tookStarveDamage = false; // 本 tick 虚弱扣血确实扣掉了 hp（到 minHpFloor 后不再置真）
    bool healedInRest = false;     // 本 tick 在据点 Rest 态恢复了血量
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
    bool weakened = false;
    int meatSatietyRestore = 0;  // 0 时由王国回退到 ResidentConfig::meatSatietyRestore
};

}  // namespace tk
