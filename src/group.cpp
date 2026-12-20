// ============================================================================
// group.cpp —— 群体层：木/肉/铁三套压力的纯函数翻译（v3）
// ============================================================================
#include "group.h"

#include <algorithm>
#include <array>
#include <cstddef>

#include "decision.h"

namespace tk {
namespace {

using FitRow = std::array<double, kResidentStateCount>;

static_assert(static_cast<int>(ResidentState::Idle) == 0, "fit 表列顺序：Idle");
static_assert(static_cast<int>(ResidentState::Work) == 1, "fit 表列顺序：Work");
static_assert(static_cast<int>(ResidentState::Return) == 2, "fit 表列顺序：Return");
static_assert(static_cast<int>(ResidentState::Rest) == 3, "fit 表列顺序：Rest");
static_assert(static_cast<int>(GroupTask::Standby) == 0, "fit 表行顺序：Standby");
static_assert(static_cast<int>(GroupTask::Harvest) == 1, "fit 表行顺序：Harvest");
static_assert(static_cast<int>(GroupTask::Hunt) == 2, "fit 表行顺序：Hunt");
static_assert(static_cast<int>(GroupTask::Mine) == 3, "fit 表行顺序：Mine");
static_assert(static_cast<int>(GroupTask::Build) == 4, "fit 表行顺序：Build");
static_assert(static_cast<int>(GroupTask::Farm) == 5, "fit 表行顺序：Farm");

// 行 = GroupTask(Standby, Harvest, Hunt, Mine, Build, Farm)；列 = Idle, Work, Return, Rest。
// 五种干活任务共用同一张 {0.20, 0.85, 1.00, 0.00} 契合度表。
constexpr std::array<FitRow, 6> kFitTable = {{
    /* Standby */ FitRow{0.70, 0.00, 1.00, 0.40},
    /* Harvest */ FitRow{0.20, 0.85, 1.00, 0.00},
    /* Hunt    */ FitRow{0.20, 0.85, 1.00, 0.00},
    /* Mine    */ FitRow{0.20, 0.85, 1.00, 0.00},
    /* Build   */ FitRow{0.20, 0.85, 1.00, 0.00},
    /* Farm    */ FitRow{0.20, 0.85, 1.00, 0.00},
}};

std::size_t taskIndex(GroupTask task) { return static_cast<std::size_t>(task); }
std::size_t stateIndex(ResidentState state) { return static_cast<std::size_t>(state); }

int pressureFor(const KingdomDemand& demand, GroupTask duty) {
    switch (duty) {
        case GroupTask::Hunt: return demand.meatPressure;
        case GroupTask::Mine: return demand.ironPressure;
        case GroupTask::Build: return demand.buildPressure;
        case GroupTask::Farm: return demand.farmPressure;
        case GroupTask::Harvest:
        case GroupTask::Standby: break;
    }
    return demand.woodPressure;
}

}  // namespace

const char* groupTaskName(GroupTask task) {
    switch (task) {
        case GroupTask::Standby: return "Standby [待命]";
        case GroupTask::Harvest: return "Harvest [伐木]";
        case GroupTask::Hunt: return "Hunt [狩猎]";
        case GroupTask::Mine: return "Mine [采矿]";
        case GroupTask::Build: return "Build [建造]";
        case GroupTask::Farm: return "Farm [农耕]";
    }
    return "?";
}

double GroupOrder::fit(ResidentState state) const {
    const std::size_t row = taskIndex(task);
    const std::size_t col = stateIndex(state);
    if (row >= kFitTable.size() || col >= kResidentStateCount) return 0.0;
    return kFitTable[row][col];
}

GroupOrder KingdomGroup::buildOrder(const KingdomDemand& demand, const GroupConfig& cfg,
                                    GroupTask duty) const {
    // Standby 不是干活任务：调用方若误传则按木材处理。
    const GroupTask activeDuty = duty == GroupTask::Standby ? GroupTask::Harvest : duty;
    GroupOrder order;
    const int pressure = std::clamp(pressureFor(demand, activeDuty), 0, 100);
    if (pressure > 0 && pressure >= cfg.harvestPressureThreshold) {
        order.task = activeDuty;
        order.weight = clamp01(static_cast<double>(pressure) / 100.0);
    } else {
        order.task = GroupTask::Standby;
        order.weight = 1.0;
    }
    return order;
}

}  // namespace tk
