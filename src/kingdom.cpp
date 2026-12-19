// ============================================================================
// kingdom.cpp —— 缺口比例压力与据点状态
// ============================================================================
#include "kingdom.h"

#include <algorithm>

#include "fingerprint.h"

namespace tk {

void Kingdom::reset(const Vec2& baseCenter, const KingdomConfig& cfg) {
    demand_ = KingdomDemand{};
    targetWood_ = 0;
    orderBatchSize_ = std::max(1, cfg.orderBatchSize);
    base_.center = baseCenter;
    base_.level = 1;
    base_.radius = std::max(0, cfg.baseRadius);
    source_ = "尚未下达需求: 目标 0, 压力 0";
    injections_ = 0;
}

int Kingdom::deficit(int currentWood) const {
    return std::max(0, targetWood_ - std::max(0, currentWood));
}

void Kingdom::recalcPressure(int currentWood, const KingdomConfig& cfg) {
    // 缺口比例压力：参考缺口就是一批的规模 orderBatchSize_。
    // 例：目标 5、库存 0..5 -> 缺口 5..0 -> 压力 100,80,60,40,20,0。
    // 只有 ⑥ 收到交货或玩家重新下目标时才会重算；砍树阶段压力不动。
    const int referenceGap = std::max(1, orderBatchSize_);
    const int deficitNow = deficit(currentWood);
    const long long pct = static_cast<long long>(deficitNow) * 100LL / referenceGap;
    const int pressureMax = std::max(0, cfg.pressureMax);
    demand_.woodPressure = static_cast<int>(std::clamp<long long>(pct, 0, pressureMax));
}

void Kingdom::requestWoodBatch(int currentWood, const KingdomConfig& cfg) {
    orderBatchSize_ = std::max(1, cfg.orderBatchSize);
    const int stock = std::max(0, currentWood);
    targetWood_ = std::max(targetWood_, stock) + orderBatchSize_;
    recalcPressure(stock, cfg);
    ++injections_;
    source_ = "玩家按 1 催木材: 目标 = max(旧目标, 库存) + 一批";
}

void Kingdom::stopWork(int currentWood, const KingdomConfig& cfg) {
    orderBatchSize_ = std::max(1, cfg.orderBatchSize);
    targetWood_ = std::max(0, currentWood);
    recalcPressure(currentWood, cfg);
    ++injections_;
    source_ = "玩家按 2 停工: 目标 = 当前库存, 缺口 0";
}

void Kingdom::onWoodDelivered(int currentWood, const KingdomConfig& cfg) {
    recalcPressure(currentWood, cfg);
}

void Kingdom::mixInto(Fingerprint& fp) const {
    fp.mix(demand_.woodPressure);
    fp.mix(targetWood_);
    fp.mix(orderBatchSize_);
    fp.mix(base_.center.x);
    fp.mix(base_.center.y);
    fp.mix(base_.level);
    fp.mix(base_.radius);
}

}  // namespace tk
