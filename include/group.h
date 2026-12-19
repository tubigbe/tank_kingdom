// ============================================================================
// group.h —— 群体层：把木/肉/铁压力按职业翻译成群体命令（v3）
// ----------------------------------------------------------------------------
// 群体层仍是无记忆纯函数：KingdomDemand + GroupConfig + 职业任务 -> GroupOrder。
//   * 对应压力 == 0 或 < 阈值 -> Standby，weight=1.0
//   * 对应压力 > 0 且 >= 阈值 -> Harvest/Hunt/Mine，weight=clamp01(pressure/100.0)
// 契合度表四行：Standby {.70,.00,1.00,.40}；
//                Harvest/Hunt/Mine 同样 {.20,.85,1.00,.00}。
// 表列顺序严格对应 ResidentState: Idle, Work, Return, Rest。
// ============================================================================
#pragma once

#include <cstddef>

#include "config.h"
#include "contract.h"

namespace tk {

class KingdomGroup {
public:
    void reset();

    // duty ∈ {Harvest, Hunt, Mine} 决定读哪一项压力；其它值按 Harvest 处理。
    [[nodiscard]] GroupOrder buildOrder(const KingdomDemand& demand, const GroupConfig& cfg,
                                        GroupTask duty) const;
    // 旧接口：等价于 duty=Harvest（木材）。
    [[nodiscard]] GroupOrder buildOrder(const KingdomDemand& demand,
                                        const GroupConfig& cfg) const {
        return buildOrder(demand, cfg, GroupTask::Harvest);
    }

    // 面板用：某一职业最近一次判断理由。lastReason() 返回木材（Harvest）理由。
    const char* lastReason() const { return lastReason(GroupTask::Harvest); }
    const char* lastReason(GroupTask duty) const;

private:
    // mutable 只记面板理由，不改变纯函数输出，不进指纹。
    mutable const char* reasons_[4] = {nullptr, nullptr, nullptr, nullptr};
};

using WoodcutterGroup = KingdomGroup;

}  // namespace tk
