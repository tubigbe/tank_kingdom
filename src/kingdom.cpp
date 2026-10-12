// ============================================================================
// kingdom.cpp
// ============================================================================
#include "kingdom.h"

#include <algorithm>

#include "fingerprint.h"

namespace tk {

void Kingdom::reset() {
    demand_ = KingdomDemand{};
    injections_ = 0;
}

void Kingdom::addWoodPressure(int delta, const KingdomConfig& cfg) {
    setWoodPressure(demand_.woodPressure + delta, cfg);
}

void Kingdom::setWoodPressure(int value, const KingdomConfig& cfg) {
    // 夹取是必须的：压力值直接进打分公式，
    // 一个意外的 10000 会让所有其它项看起来都不存在，而且不会报错。
    demand_.woodPressure = std::clamp(value, 0, std::max(0, cfg.pressureMax));
    ++injections_;
}

void Kingdom::mixInto(Fingerprint& fp) const {
    // 注意只折 demand_，不折 injections_。
    // injections_ 只是个统计量，它变了不会导致后面的行为不同 ——
    // 把它折进去反而会让"同一个世界状态"因为按了几次键而指纹不同。
    // 这就是那条判据的实际应用：**行为会不同吗？**
    fp.mix(demand_.woodPressure);
}

}  // namespace tk
