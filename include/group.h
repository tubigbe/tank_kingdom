// ============================================================================
// group.h —— 群体层：把木/肉/铁压力按职业翻译成群体命令
// ----------------------------------------------------------------------------
// 群体层是完全无状态的纯函数：KingdomDemand + GroupConfig + 职业任务 -> GroupOrder。
//   * 对应压力 == 0 或 < 阈值 -> Standby，weight=1.0
//   * 对应压力 > 0 且 >= 阈值 -> Harvest/Hunt/Mine/Build/Farm，weight=clamp01(pressure/100.0)
// 契合度表四行：Standby {.70,.00,1.00,.40}；
//                Harvest/Hunt/Mine/Build/Farm 同样 {.20,.85,1.00,.00}。
// 表列顺序严格对应 ResidentState: Idle, Work, Return, Rest。
// ============================================================================
#pragma once

#include "config.h"
#include "contract.h"

namespace tk {

class KingdomGroup {
public:
    // duty ∈ {Harvest, Hunt, Mine, Build, Farm} 决定读哪一项压力；Standby 按 Harvest 处理。
    [[nodiscard]] GroupOrder buildOrder(const KingdomDemand& demand, const GroupConfig& cfg,
                                        GroupTask duty) const;
};

}  // namespace tk
