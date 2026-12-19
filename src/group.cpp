// ============================================================================
// group.cpp
// ============================================================================
#include "group.h"

#include <algorithm>
#include <array>
#include <cstddef>

#include "decision.h"

namespace tk {
namespace {

// ---------------------------------------------------------------------------
// ★ 契合度表 —— 群体 -> 个体契约的具体内容
//
// 行 = 群体任务（GroupTask 顺序 Standby, Harvest）
// 列 = 个体状态（ResidentState 顺序 Idle, Work, Return, Rest）
//
//   Standby: Idle .70 | Work .00 | Return 1.00 | Rest .40
//   Harvest: Idle .20 | Work .85 | Return 1.00 | Rest .00
//
// 待命时 Return 最高：只要 Return 可行（人在野外 / 身上有木），就先把人
// 和货带回据点。处在野外还拿着旧 Harvest 令的个体不会因为新令 Standby
// 立刻改分——它根本没同步到新令；等它回据点同步后才会看到 Standby 表。
//
// Harvest 时 Return 也略高于 Work：背着木材（或已满载）的个体优先交货。
// 当前 carryCapacity=1，砍到一根就满载，Work 不可行，Return 自然接管。
//
// 数字是契约内容，改动必须同步 verify 的断言。
// ---------------------------------------------------------------------------
using FitRow = std::array<double, kResidentStateCount>;

static_assert(static_cast<int>(ResidentState::Idle) == 0, "fit 表列顺序：Idle");
static_assert(static_cast<int>(ResidentState::Work) == 1, "fit 表列顺序：Work");
static_assert(static_cast<int>(ResidentState::Return) == 2, "fit 表列顺序：Return");
static_assert(static_cast<int>(ResidentState::Rest) == 3, "fit 表列顺序：Rest");

constexpr std::array<FitRow, 2> kFitTable = {{
    /* Standby */ FitRow{0.70, 0.00, 1.00, 0.40},
    /* Harvest */ FitRow{0.20, 0.85, 1.00, 0.00},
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
    const int pressure = std::clamp(demand.woodPressure, 0, 100);

    if (pressure > 0 && pressure >= cfg.harvestPressureThreshold) {
        order.task = GroupTask::Harvest;
        // beta 随缺口比例动态变化：压力 100 -> 1.000，80 -> 0.800 ... 1 -> 0.010。
        order.weight = clamp01(static_cast<double>(pressure) / 100.0);
        reason_ = "有木头缺口，按压力比例派伐木";
    } else {
        order.task = GroupTask::Standby;
        // 没压力时权重固定 1.0：既让据点内外都用同一张 Standby 表，
        // 也避免旧的 beta 把 Return 分压低而回不了家。
        order.weight = 1.0;
        reason_ = "无木头缺口，全员待命并返回据点";
    }
    return order;
}

}  // namespace tk
