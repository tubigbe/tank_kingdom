// ============================================================================
// kingdom.cpp —— 三类资源目标/缺口比例压力与 10x10 据点状态（v3）
// ============================================================================
#include "kingdom.h"

#include <algorithm>

#include "fingerprint.h"

namespace tk {
namespace {

int clampedBatch(int configured) { return std::max(1, configured); }

}  // namespace

std::size_t Kingdom::slotOf(CarryResource resource) {
    switch (resource) {
        case CarryResource::Wood: return 0;
        case CarryResource::Meat: return 1;
        case CarryResource::Iron: return 2;
        case CarryResource::None: break;
    }
    return 0;
}

void Kingdom::reset(const Vec2& baseCenter, const KingdomConfig& cfg) {
    demand_ = KingdomDemand{};
    plans_[0] = TargetPlan{0, clampedBatch(cfg.woodBatchSize)};
    plans_[1] = TargetPlan{0, clampedBatch(cfg.meatBatchSize)};
    plans_[2] = TargetPlan{0, clampedBatch(cfg.ironBatchSize)};
    base_.center = baseCenter;
    base_.level = 1;
    base_.width = std::max(0, cfg.baseWidth);
    base_.height = std::max(0, cfg.baseHeight);
    source_ = "尚未下达需求";
    injections_ = 0;
}

void Kingdom::refreshBatchSizes(const KingdomConfig& cfg) {
    plans_[0].batchSize = clampedBatch(cfg.woodBatchSize);
    plans_[1].batchSize = clampedBatch(cfg.meatBatchSize);
    plans_[2].batchSize = clampedBatch(cfg.ironBatchSize);
}

int Kingdom::target(CarryResource resource) const {
    if (resource == CarryResource::None) return 0;
    return plans_[slotOf(resource)].target;
}

int Kingdom::batchSize(CarryResource resource) const {
    if (resource == CarryResource::None) return 1;
    return plans_[slotOf(resource)].batchSize;
}

int Kingdom::deficit(CarryResource resource, int currentStock) const {
    if (resource == CarryResource::None) return 0;
    const int stock = std::max(0, currentStock);
    return std::max(0, target(resource) - stock);
}

void Kingdom::recalcPressure(CarryResource resource, int currentStock,
                             const KingdomConfig& cfg) {
    if (resource == CarryResource::None) return;
    const std::size_t slot = slotOf(resource);
    const int batch = std::max(1, plans_[slot].batchSize);
    const long long gap = static_cast<long long>(deficit(resource, currentStock));
    const long long pct = gap * 100LL / batch;
    const int pressureMax = std::max(0, cfg.pressureMax);
    const int pressure = static_cast<int>(std::clamp<long long>(pct, 0, pressureMax));
    switch (resource) {
        case CarryResource::Wood: demand_.woodPressure = pressure; break;
        case CarryResource::Meat: demand_.meatPressure = pressure; break;
        case CarryResource::Iron: demand_.ironPressure = pressure; break;
        case CarryResource::None: break;
    }
}

void Kingdom::requestWoodBatch(int currentWood, const KingdomConfig& cfg) {
    refreshBatchSizes(cfg);
    const std::size_t slot = slotOf(CarryResource::Wood);
    const int stock = std::max(0, currentWood);
    plans_[slot].target = std::max(plans_[slot].target, stock) + plans_[slot].batchSize;
    recalcPressure(CarryResource::Wood, stock, cfg);
    ++injections_;
    source_ = "玩家按 1 催木材: 目标 = max(旧目标, 库存) + 一批";
}

void Kingdom::requestMeatBatch(int currentMeat, const KingdomConfig& cfg) {
    refreshBatchSizes(cfg);
    const std::size_t slot = slotOf(CarryResource::Meat);
    const int stock = std::max(0, currentMeat);
    plans_[slot].target = std::max(plans_[slot].target, stock) + plans_[slot].batchSize;
    recalcPressure(CarryResource::Meat, stock, cfg);
    ++injections_;
    source_ = "玩家按 2 催肉类: 目标 = max(旧目标, 库存) + 一批";
}

void Kingdom::requestIronBatch(int currentIron, const KingdomConfig& cfg) {
    refreshBatchSizes(cfg);
    const std::size_t slot = slotOf(CarryResource::Iron);
    const int stock = std::max(0, currentIron);
    plans_[slot].target = std::max(plans_[slot].target, stock) + plans_[slot].batchSize;
    recalcPressure(CarryResource::Iron, stock, cfg);
    ++injections_;
    source_ = "玩家按 3 催铁矿: 目标 = max(旧目标, 库存) + 一批";
}

void Kingdom::stopAll(int currentWood, int currentMeat, int currentIron,
                      const KingdomConfig& cfg) {
    refreshBatchSizes(cfg);
    plans_[0].target = std::max(0, currentWood);
    plans_[1].target = std::max(0, currentMeat);
    plans_[2].target = std::max(0, currentIron);
    recalcPressure(CarryResource::Wood, currentWood, cfg);
    recalcPressure(CarryResource::Meat, currentMeat, cfg);
    recalcPressure(CarryResource::Iron, currentIron, cfg);
    ++injections_;
    source_ = "玩家按 0/S 全部停工: 三目标 = 当前库存, 三缺口归零";
}

void Kingdom::onDelivered(CarryResource resource, int currentStock,
                          const KingdomConfig& cfg) {
    recalcPressure(resource, currentStock, cfg);
}

void Kingdom::mixInto(Fingerprint& fp) const {
    base_.mixInto(fp);
    for (const TargetPlan& plan : plans_) {
        fp.mix(plan.target);
        fp.mix(plan.batchSize);
    }
    fp.mix(demand_.woodPressure);
    fp.mix(demand_.meatPressure);
    fp.mix(demand_.ironPressure);
}

}  // namespace tk
