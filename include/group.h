// ============================================================================
// group.h —— 群体层：把王国的木头压力翻译成群体命令
// ----------------------------------------------------------------------------
// 群体层仍是无记忆的纯函数：输入 KingdomDemand，输出 GroupOrder。
//   * pressure == 0                 -> Standby，weight = 1.0
//   * pressure 达到阈值（默认 1）  -> Harvest，weight = clamp01(pressure / 100)
// weight 就是个体效用公式里 beta 的动态部分；它随交货后的缺口下降而下降，
// 且只有在个体回到据点同步命令后才会影响该个体的评分。
//
// 契合度表见 group.cpp：Standby {Idle .70, Work .00, Return 1.00, Rest .40}；
// Harvest {Idle .20, Work .85, Return 1.00, Rest .00}。
// 表列顺序与 ResidentState 枚举顺序严格一致。
// ============================================================================
#pragma once

#include "config.h"
#include "contract.h"

namespace tk {

class WoodcutterGroup {
public:
    // 一局开始时清空面板理由。群体没有行为状态，因此不进指纹。
    void reset();

    // 纯函数：只读需求，返回值类型 GroupOrder（含任务、契合度表和 beta）。
    [[nodiscard]] GroupOrder buildOrder(const KingdomDemand& demand,
                                        const GroupConfig& cfg) const;

    // 上一次判断的理由（面板用；观测信息，不属于世界状态）。
    const char* lastReason() const { return reason_; }

private:
    // mutable 只为记录面板理由，不改变纯函数的输出。
    mutable const char* reason_ = "";
};

}  // namespace tk
