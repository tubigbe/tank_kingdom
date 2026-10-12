// ============================================================================
// group.cpp
// ============================================================================
#include "group.h"

#include <array>
#include <cstddef>

namespace tk {
namespace {

// ---------------------------------------------------------------------------
// ★ 契合度表 —— 这个文件唯一真正的内容
//
// 它回答的问题是：「当群体说"我在要 X"的时候，某个状态有多值得做？」
//
// 行 = 群体任务，列 = 个体状态（顺序必须和 ResidentState 一致）
//
//              Idle   Work   Rest
//   Standby    1.00   0.00   0.60    ← 没活干：待命最好，休息次之，别乱跑
//   Harvest    0.20   1.00   0.00    ← 要木头：干活最高；待命留一点分，
//                                      是为了"暂时没树可砍"时站着等，
//                                      而不是就地躺下（0 分的话会输给 Rest）
//
// 【为什么用表而不是 if-else】
// 加一种任务 = 加一行。加一种状态 = 加一列。
// 写成 if-else 的话，每次加东西都要改一个又长又容易漏的分支。
//
// 【为什么群体不直接说"你去 Work"】
// 因为那样个体就得自己写一张"任务 → 状态"的翻译表，
// 契约就漏进实现里了。传"每个状态的契合度"，个体只管算分，
// 完全不需要知道任务有几种 —— 加任务的时候个体层一行都不用改。
//
// ⚠ 这些数字是**契约的内容**，不是随手填的。
//    改动它们等于改动三层之间的语义，要同步更新 verify 里的断言。
// ---------------------------------------------------------------------------
using FitRow = std::array<double, kResidentStateCount>;

constexpr std::array<FitRow, 2> kFitTable = {{
    /* Standby */ FitRow{1.00, 0.00, 0.60},
    /* Harvest */ FitRow{0.20, 1.00, 0.00},
}};

std::size_t taskIndex(GroupTask task) { return static_cast<std::size_t>(task); }
std::size_t stateIndex(ResidentState state) { return static_cast<std::size_t>(state); }

}  // namespace

const char* groupTaskName(GroupTask task) {
    switch (task) {
        case GroupTask::Standby: return "Standby [待命]";
        case GroupTask::Harvest: return "Harvest [伐木]";
    }
    return "?";
}

double GroupOrder::fit(ResidentState state) const {
    const std::size_t row = taskIndex(task);
    const std::size_t col = stateIndex(state);
    if (row >= kFitTable.size() || col >= kResidentStateCount) return 0.0;
    return kFitTable[row][col];
}

void WoodcutterGroup::reset() { reason_ = ""; }

GroupOrder WoodcutterGroup::buildOrder(const KingdomDemand& demand, const GroupConfig& cfg) const {
    GroupOrder order;

    // ---- 全部逻辑：一条 if ----
    // 压力够高就派伐木，否则让大家待命。
    if (demand.woodPressure >= cfg.harvestPressureThreshold) {
        order.task = GroupTask::Harvest;
        reason_ = "木头压力高于阈值，派伐木";
    } else {
        order.task = GroupTask::Standby;
        reason_ = "木头压力不足，不派活";
    }

    // β。现在是常数 1.0：群体说话就是全部。
    // 将来它可以随压力变化 —— 压力越高越"急"，个体越不敢抗命。
    order.weight = cfg.taskWeight;
    return order;
}

}  // namespace tk
