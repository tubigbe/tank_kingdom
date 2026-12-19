// ============================================================================
// kingdom.h —— 王国层：需求（压力）+ 目标库存 + 王国据点
// ----------------------------------------------------------------------------
// 王国层不再直接维护一个"手扭的压力旋钮"，而是维护：
//   * targetWood_      本批要攒到多少木材
//   * orderBatchSize_  一批是多少根，也是缺口比例的参考分母
//   * base_            王国据点（3x3，中心 / 等级 / 半径）
// 玩家按 1/2 仍然只是"缸外的手"注入需求：按 1 增加一批目标，按 2 把目标
// 降到当前库存。压力永远由缺口重新计算，不单独漂移。
//
// 【一个事实只有一个权威副本】
// 木材库存记在内核的 game.wood 上，Kingdom 不私存第二份库存。
// 每次需要"当前有多少木头"时由编排层传进来；交货时也是编排层先在 ⑥
// 落账，再调用 onWoodDelivered 让王国按剩余缺口重算压力。
//
// 【王国实体的组成】
//   KingdomBase（据点，见 kingdom_base.h）+ 2 名 Resident（由 Game 持有）。
//   契约仍然只有 KingdomDemand（压力）往下发；个体通过据点空间位置
//   自行决定是否同步命令，不需要上层直接改个体状态。
// ============================================================================
#pragma once

#include <cstdint>

#include "config.h"
#include "contract.h"
#include "kingdom_base.h"

namespace tk {

class Fingerprint;  // 前置声明

class Kingdom {
public:
    // 一局开始时复位：清空目标与压力，放置据点。
    // level 从 1 开始，radius 取 KingdomConfig::baseRadius（默认 1 => 3x3）。
    void reset(const Vec2& baseCenter, const KingdomConfig& cfg);

    // 玩家按 1：在 max(现有目标, 当前库存) 之上再加一批；
    // 随后按剩余缺口比例重算压力。
    void requestWoodBatch(int currentWood, const KingdomConfig& cfg);

    // 玩家按 2：把目标降到当前库存，缺口与压力归零。
    void stopWork(int currentWood, const KingdomConfig& cfg);

    // ⑥ 结算段：伐木工交回木材、game.wood 已入账后调用。
    // 王国不记库存，只用最新库存重算剩余缺口比例压力。
    void onWoodDelivered(int currentWood, const KingdomConfig& cfg);

    // 这一 tick 发给群体层的东西（只读）。
    const KingdomDemand& demand() const { return demand_; }

    // 只读查询（渲染面板与自检用）。
    int targetWood() const { return targetWood_; }
    int deficit(int currentWood) const;
    int orderBatchSize() const { return orderBatchSize_; }
    const KingdomBase& base() const { return base_; }

    // 面板上显示"这一批目标是谁给的"。
    const char* sourceLabel() const { return source_; }
    std::uint64_t manualInjections() const { return injections_; }

    // 把自己的全部行为状态折进指纹。injections_/source_ 只是观测信息，不折。
    void mixInto(Fingerprint& fp) const;

private:
    void recalcPressure(int currentWood, const KingdomConfig& cfg);

    KingdomDemand demand_{};
    int targetWood_ = 0;
    int orderBatchSize_ = 0;
    KingdomBase base_{};
    const char* source_ = "尚未下达需求";
    std::uint64_t injections_ = 0;
};

}  // namespace tk
