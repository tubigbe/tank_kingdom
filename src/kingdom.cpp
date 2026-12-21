// ============================================================================
// kingdom.cpp —— 王国层实现（v5 Step 1：消费 O(1) 三群体摘要 + 6 路压力 + 装备消耗与撤回）
// ============================================================================
#include "kingdom.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "fingerprint.h"

namespace tk {
namespace {

int clampedBatch(int configured) { return std::max(1, configured); }

int computePressure(long long gap, int batch, int pressureMax) {
    const int safeBatch = std::max(1, batch);
    const int safeMax = std::max(0, pressureMax);
    const long long pct = std::max(0LL, gap) * 100LL / safeBatch;
    return static_cast<int>(std::clamp<long long>(pct, 0, safeMax));
}

int combinedPressure(int manual, int extra, int pressureMax) {
    return static_cast<int>(std::clamp<long long>(static_cast<long long>(manual) + extra, 0,
                                                pressureMax));
}

// 把 total 个整数点按 raw 权重分成三等份：最大余数法（Hamilton 法）。
//   * 每个分量 floor(total * w_i / sumW)，余下的点依次给小数余数最大者；
//   * 余数相同按分量下标升序（固定平局顺序，完全确定，可复现）；
//   * sum=0 或 total<=0 时全 0；结果恒 >=0 且合计严格等于 total。
// 仅服务右栏来源观测，不参与任何游戏决策。
std::array<int, 3> allocatePressurePoints(int total, int w0, int w1, int w2) {
    std::array<int, 3> out{0, 0, 0};
    const int target = std::max(0, total);
    const std::array<long long, 3> weight{
        static_cast<long long>(std::max(0, w0)),
        static_cast<long long>(std::max(0, w1)),
        static_cast<long long>(std::max(0, w2)),
    };
    const long long sum = weight[0] + weight[1] + weight[2];
    if (target <= 0 || sum <= 0) return out;

    std::array<long long, 3> remainder{0, 0, 0};
    int used = 0;
    for (std::size_t i = 0; i < weight.size(); ++i) {
        const long long numerator = static_cast<long long>(target) * weight[i];
        out[i] = static_cast<int>(numerator / sum);
        remainder[i] = numerator % sum;
        used += out[i];
    }
    std::array<std::size_t, 3> order{0, 1, 2};
    std::sort(order.begin(), order.end(), [&remainder](std::size_t a, std::size_t b) {
        if (remainder[a] != remainder[b]) return remainder[a] > remainder[b];
        return a < b;
    });
    int left = target - used;
    for (std::size_t k = 0; k < order.size() && left > 0; ++k) {
        if (weight[order[k]] <= 0) continue;
        ++out[order[k]];
        --left;
    }
    return out;
}

// 自动通道按两路权重先拆出原始点；随后 rebuild* 再把「手动 + 两路自动」合成总压。
std::array<int, 2> splitAutoPressure(int autoPoints, long long mainWeight,
                                     long long secondaryWeight) {
    const auto clampWeight = [](long long value) {
        return static_cast<int>(std::clamp<long long>(std::max(0LL, value), 0LL, 1000000000LL));
    };
    const std::array<int, 3> parts = allocatePressurePoints(
        autoPoints, clampWeight(mainWeight), clampWeight(secondaryWeight), 0);
    return {parts[0], parts[1]};
}

// 仅凭 O(1) 三群体摘要判断是否存在可调配为目标工作工种（0..4，不含猎人 1）的人选：
//   1) 居民群体有据点空手可调配成员；或
//   2) 工作群体有零压力/无工地/未绑定农田的非元老空手工人可转职；
//   3) 目标为农民时，允许从其他非元老空手工人转职。
bool hasDonorForWorkerSlot(const WorldEconomyFacts& facts, const KingdomDirective& dir,
                           int targetSlot, int pendingFarms) {
    if (targetSlot < 0 || targetSlot >= kWorkerSpecialtyCount || targetSlot == 1) return false;
    if (facts.civilians.base.reassignableCount > 0) return true;
    const int unfinishedBuildings =
        std::max(0, facts.plannedFarms) + std::max(0, facts.buildingFarms) +
        std::max(0, facts.plannedHouses) + std::max(0, facts.buildingHouses) +
        std::max(0, pendingFarms);
    const auto& byRole = facts.workers.reassignableByRole;
    if (targetSlot != 0 && dir.woodPressure <= 0 && byRole[0] > 0) return true;
    if (targetSlot != 2 && dir.ironPressure <= 0 && byRole[2] > 0) return true;
    if (targetSlot != 3 && unfinishedBuildings == 0 && byRole[3] > 0) return true;
    if (targetSlot != 4 && byRole[4] > 0) return true;
    if (targetSlot == 4) {
        for (int s = 0; s < kWorkerSpecialtyCount; ++s) {
            if (s != 4 && s != 1 && byRole[static_cast<std::size_t>(s)] > 0) return true;
        }
    }
    return false;
}

// 统计当前处于零压且过剩产线的非元老据点空手工人数（用于 DismissToCivilian）。
int countExcessIdleWorkers(const WorldEconomyFacts& facts, const KingdomDirective& dir,
                           int pendingFarms) {
    const int unfinishedBuildings =
        std::max(0, facts.plannedFarms) + std::max(0, facts.buildingFarms) +
        std::max(0, facts.plannedHouses) + std::max(0, facts.buildingHouses) +
        std::max(0, pendingFarms);
    const auto& byRole = facts.workers.reassignableByRole;
    int excess = 0;
    if (dir.woodPressure <= 0) excess += std::max(0, byRole[0]);
    if (dir.ironPressure <= 0) excess += std::max(0, byRole[2]);
    if (unfinishedBuildings == 0) excess += std::max(0, byRole[3]);
    // 农民只有未绑定农田时才会上报 reassignable=true，因此 byRole[4] 全是无田可绑的过剩农民。
    excess += std::max(0, byRole[4]);
    return excess;
}

}  // namespace

EquipmentCost professionEquipCost(KingdomActionKind action, const ProfessionCostConfig& costs) {
    switch (action) {
        case KingdomActionKind::AssignWoodcutter:
            return EquipmentCost{std::max(0, costs.woodcutterWoodCost),
                                 std::max(0, costs.woodcutterIronCost)};
        case KingdomActionKind::AssignMiner:
            return EquipmentCost{std::max(0, costs.minerWoodCost),
                                 std::max(0, costs.minerIronCost)};
        case KingdomActionKind::AssignBuilder:
            return EquipmentCost{std::max(0, costs.builderWoodCost),
                                 std::max(0, costs.builderIronCost)};
        case KingdomActionKind::AssignFarmer:
            return EquipmentCost{std::max(0, costs.farmerWoodCost),
                                 std::max(0, costs.farmerIronCost)};
        case KingdomActionKind::AssignSoldier:
            return EquipmentCost{std::max(0, costs.soldierWoodCost),
                                 std::max(0, costs.soldierIronCost)};
        case KingdomActionKind::Hold:
        case KingdomActionKind::PlanFarm:
        case KingdomActionKind::PlanHouse:
        case KingdomActionKind::DismissToCivilian:
            break;
    }
    return EquipmentCost{0, 0};
}

std::size_t Kingdom::slotOf(CarryResource resource) {
    switch (resource) {
        case CarryResource::Wood: return 0;
        case CarryResource::Meat: return 1;
        case CarryResource::Iron: return 2;
        case CarryResource::Wheat:
        case CarryResource::None: break;
    }
    return 0;
}

void Kingdom::reset(const Vec2& baseCenter, const KingdomConfig& cfg) {
    directive_ = KingdomDirective{};
    manualWoodPressure_ = 0;
    autoWoodPressure_ = 0;
    manualFoodPressure_ = 0;
    hungerFoodPressure_ = 0;
    manualIronPressure_ = 0;
    autoIronPressure_ = 0;
    blockedEquipWoodNeed_ = 0;
    blockedEquipIronNeed_ = 0;
    pressureMax_ = std::max(0, cfg.pressureMax);
    farmPressureFloor_ = cfg.farmPressureFloor;
    plans_[0] = TargetPlan{0, clampedBatch(cfg.woodBatchSize)};
    plans_[1] = TargetPlan{0, clampedBatch(cfg.meatBatchSize)};
    plans_[2] = TargetPlan{0, clampedBatch(cfg.ironBatchSize)};
    base_.center = baseCenter;
    base_.level = 1;
    base_.width = std::max(0, cfg.baseWidth);
    base_.height = std::max(0, cfg.baseHeight);
    injections_ = 0;
    decisionCooldown_ = 0;
    populationGrowthCountdown_ = std::max(1, cfg.populationGrowthIntervalTicks);
    populationGrowthCount_ = 0;
    economyDecisionCount_ = 0;
    economyPlanCount_ = 0;
    economyReassignCount_ = 0;
    lastEconomyDecision_.reset();
    pendingFarmSites_.clear();
    pendingTreeFarmSites_.clear();
    buildingCombatLosses_.clear();
    recentBuildingDamageHp_ = 0;
    recentBuildingsDestroyed_ = 0;
    pressureSources_ = PressureSources{};
    woodAutoBuildPart_ = 0;
    woodAutoProfPart_ = 0;
    ironAutoBuildPart_ = 0;
    ironAutoProfPart_ = 0;
    foodAutoHungerPart_ = 0;
    foodAutoTurnoverPart_ = 0;
}

void Kingdom::refreshBatchSizes(const KingdomConfig& cfg) {
    plans_[0].batchSize = clampedBatch(cfg.woodBatchSize);
    plans_[1].batchSize = clampedBatch(cfg.meatBatchSize);
    plans_[2].batchSize = clampedBatch(cfg.ironBatchSize);
    pressureMax_ = std::max(0, cfg.pressureMax);
    farmPressureFloor_ = cfg.farmPressureFloor;
}

int Kingdom::target(CarryResource resource) const {
    if (resource == CarryResource::None || resource == CarryResource::Wheat) return 0;
    return plans_[slotOf(resource)].target;
}

int Kingdom::batchSize(CarryResource resource) const {
    if (resource == CarryResource::None || resource == CarryResource::Wheat) return 1;
    return plans_[slotOf(resource)].batchSize;
}

int Kingdom::deficit(CarryResource resource, int currentStock) const {
    if (resource == CarryResource::None || resource == CarryResource::Wheat) return 0;
    const int stock = std::max(0, currentStock);
    return std::max(0, target(resource) - stock);
}

void Kingdom::recalcPressure(CarryResource resource, int currentStock,
                             const KingdomConfig& cfg) {
    if (resource == CarryResource::None || resource == CarryResource::Wheat) return;
    const std::size_t slot = slotOf(resource);
    const int pressureMax = std::max(0, cfg.pressureMax);
    const int pressure = computePressure(deficit(resource, currentStock), plans_[slot].batchSize,
                                         pressureMax);
    switch (resource) {
        case CarryResource::Wood:
            manualWoodPressure_ = pressure;
            directive_.woodPressure =
                combinedPressure(manualWoodPressure_, autoWoodPressure_, pressureMax);
            rebuildWoodSources();
            break;
        case CarryResource::Meat:
            manualFoodPressure_ = pressure;
            directive_.foodPressure =
                combinedPressure(manualFoodPressure_, hungerFoodPressure_, pressureMax);
            rebuildFoodSources();
            break;
        case CarryResource::Iron:
            manualIronPressure_ = pressure;
            directive_.ironPressure =
                combinedPressure(manualIronPressure_, autoIronPressure_, pressureMax);
            rebuildIronSources();
            break;
        case CarryResource::Wheat:
        case CarryResource::None: break;
    }
}

void Kingdom::rebuildWoodSources() {
    const std::array<int, 3> parts = allocatePressurePoints(
        directive_.woodPressure, manualWoodPressure_, woodAutoBuildPart_, woodAutoProfPart_);
    pressureSources_.wood.manual = parts[0];
    pressureSources_.wood.construction = parts[1];
    pressureSources_.wood.profession = parts[2];
}

void Kingdom::rebuildFoodSources() {
    // 三项原始点数做一次最大余数分摊，保证封顶取整后三路之和仍严格等于总压。
    //   手动原始点 = manualFoodPressure_；饥饿 = foodAutoHungerPart_；周转 = foodAutoTurnoverPart_
    const std::array<int, 3> finalParts = allocatePressurePoints(
        directive_.foodPressure, manualFoodPressure_, foodAutoHungerPart_, foodAutoTurnoverPart_);
    pressureSources_.food.manual = finalParts[0];
    pressureSources_.food.hunger = finalParts[1];
    pressureSources_.food.turnover = finalParts[2];
}

void Kingdom::rebuildIronSources() {
    const std::array<int, 3> parts = allocatePressurePoints(
        directive_.ironPressure, manualIronPressure_, ironAutoBuildPart_, ironAutoProfPart_);
    pressureSources_.iron.manual = parts[0];
    pressureSources_.iron.construction = parts[1];
    pressureSources_.iron.profession = parts[2];
}

void Kingdom::refreshFoodPressure(int currentMeat, int currentWheat,
                                  const CivilianGroupSummary& civilians,
                                  const WorkerGroupSummary& workers,
                                  const SoldierGroupSummary& soldiers,
                                  const KingdomConfig& kcfg, const ResidentConfig& rcfg) {
    refreshBatchSizes(kcfg);

    const long long meatRestore = std::max(1, rcfg.meatSatietyRestore);
    const int totalHeadcount =
        std::max(0, civilians.base.headcount) + std::max(0, workers.base.headcount) +
        std::max(0, soldiers.base.headcount);
    const bool anyStarvingOrWeakened =
        (civilians.base.starvingCount + workers.base.starvingCount + soldiers.base.starvingCount +
         civilians.base.weakenedCount + workers.base.weakenedCount + soldiers.base.weakenedCount) >
        0;

    const int batch = plans_[slotOf(CarryResource::Meat)].batchSize;
    const int pressureMax = std::max(0, kcfg.pressureMax);
    int normalAutoPressure = 0;
    std::array<int, 2> normalParts{0, 0};
    if (!kcfg.autonomousEconomy && currentWheat <= 0) {
        // 非自治且无小麦：直接消费三群体 O(1) 聚合的肉块缺口，与旧肉压公式逐位一致。
        const long long hungerMeatNeed =
            static_cast<long long>(std::max(0, civilians.base.foodNeedMeatBlocks)) +
            static_cast<long long>(std::max(0, workers.base.foodNeedMeatBlocks)) +
            static_cast<long long>(std::max(0, soldiers.base.foodNeedMeatBlocks));
        const long long autoMeatDeficit = std::max(0LL, hungerMeatNeed - std::max(0, currentMeat));
        normalAutoPressure = computePressure(autoMeatDeficit, batch, pressureMax);
        // 整路都是上报饥饿缺口：没有自治周转储备项。
        normalParts = splitAutoPressure(normalAutoPressure, autoMeatDeficit, 0);
    } else {
        const long long hungerNeedSatiety =
            static_cast<long long>(std::max(0, civilians.base.foodNeedSatiety)) +
            static_cast<long long>(std::max(0, workers.base.foodNeedSatiety)) +
            static_cast<long long>(std::max(0, soldiers.base.foodNeedSatiety));
        long long bufferSatiety = 0;
        if (kcfg.autonomousEconomy) {
            // v5 Step 2：仅叠加极小稳态口粮周转余量 N * S_buffer（它是储备目标，不代表有人饿）。
            const int residentCount = std::max(1, totalHeadcount);
            bufferSatiety = static_cast<long long>(residentCount) *
                            static_cast<long long>(std::max(0, kcfg.foodBufferSatietyPerPop));
        }
        const long long needSatiety = hungerNeedSatiety + bufferSatiety;
        const long long wheatRestore =
            static_cast<long long>(std::max(0, rcfg.wheatSatietyRestore));
        const long long suppliedSatiety =
            static_cast<long long>(std::max(0, currentMeat)) * meatRestore +
            static_cast<long long>(std::max(0, currentWheat)) * wheatRestore;
        const long long remainingSatiety = std::max(0LL, needSatiety - suppliedSatiety);
        const long long remainingBlocks =
            remainingSatiety <= 0 ? 0 : (remainingSatiety + meatRestore - 1) / meatRestore;
        normalAutoPressure = computePressure(remainingBlocks, batch, pressureMax);
        // 观测归因：库存供能先覆盖上报饥饿缺口，剩余才覆盖稳态周转储备。
        // 权重是未满足的饱食点；不改上面的总压公式，只决定自动压力点怎么分给两路。
        long long hungerUnmet = 0;
        long long turnoverUnmet = 0;
        if (suppliedSatiety < hungerNeedSatiety) {
            hungerUnmet = hungerNeedSatiety - suppliedSatiety;
            turnoverUnmet = bufferSatiety;
        } else {
            const long long afterHunger = suppliedSatiety - hungerNeedSatiety;
            turnoverUnmet = std::max(0LL, bufferSatiety - afterHunger);
        }
        normalParts = splitAutoPressure(normalAutoPressure, hungerUnmet, turnoverUnmet);
    }

    hungerFoodPressure_ = normalAutoPressure;
    int emergencyExtra = 0;
    if (anyStarvingOrWeakened && currentMeat <= 0 && currentWheat <= 0) {
        hungerFoodPressure_ = pressureMax;
        // 应急抬升超过正常公式的部分全部归「饥饿」：它由饥饿/虚弱上报直接触发。
        emergencyExtra = std::max(0, hungerFoodPressure_ - normalAutoPressure);
    }
    foodAutoHungerPart_ = normalParts[0] + emergencyExtra;
    foodAutoTurnoverPart_ = normalParts[1];
    recalcPressure(CarryResource::Meat, currentMeat, kcfg);
}

double Kingdom::computeKingdomReward(const WorldEconomyFacts& facts) const {
    const int nCiv = std::max(0, facts.civilians.base.headcount);
    const int nWrk = std::max(0, facts.workers.base.headcount);
    const int nSld = std::max(0, facts.soldiers.base.headcount);
    const int totalN = nCiv + nWrk + nSld;
    const int dyingN = std::max(0, facts.civilians.base.dyingCount) +
                       std::max(0, facts.workers.base.dyingCount) +
                       std::max(0, facts.soldiers.base.dyingCount);
    const int maxCap = std::max(1, facts.maxPopulationCap);
    return clamp01(static_cast<double>(totalN - dyingN) / static_cast<double>(maxCap));
}

void Kingdom::recordBuildingCombatLoss(std::uint64_t tick, int damageHp, bool destroyed) {
    const int dmg = std::max(0, damageHp);
    // 没有任何真实战损的空调用直接忽略（内核仅在 damageDealt > 0 || destroyed 时登记）。
    if (dmg <= 0 && !destroyed) return;
    buildingCombatLosses_.push_back(BuildingCombatLoss{tick, dmg, destroyed});
    recentBuildingDamageHp_ += dmg;
    if (destroyed) ++recentBuildingsDestroyed_;
}

void Kingdom::pruneCombatLosses(std::uint64_t currentTick, int windowTicks) {
    const std::uint64_t window =
        windowTicks <= 0 ? 0ULL : static_cast<std::uint64_t>(windowTicks);
    // 稳定保序压缩：仅移除严格过期的记录（currentTick > tick 且 age > window），同步回退 O(1) 累计量。
    std::size_t write = 0;
    for (std::size_t read = 0; read < buildingCombatLosses_.size(); ++read) {
        const BuildingCombatLoss& rec = buildingCombatLosses_[read];
        const bool expired =
            currentTick > rec.tick && (currentTick - rec.tick) > window;
        if (expired) {
            recentBuildingDamageHp_ = std::max(0, recentBuildingDamageHp_ - rec.damageHp);
            if (rec.destroyed) recentBuildingsDestroyed_ = std::max(0, recentBuildingsDestroyed_ - 1);
            continue;
        }
        if (write != read) buildingCombatLosses_[write] = rec;
        ++write;
    }
    buildingCombatLosses_.resize(write);
}

void Kingdom::refreshDefensePressure(const ThreeGroupSummaries& summaries,
                                     const KingdomConfig& kcfg) {
    // 只汇总「近期战斗阵亡 + 造物受损 + 造物被毁」。饿死 / 无家可归死绝不参与：
    // 它们属于经济/住房问题，若误计入会让粮荒/房荒反而触发狂招士兵，违背 §6.1 死因区分。
    const long long recentCombatDeaths =
        static_cast<long long>(std::max(0, summaries.civilians.base.recentCombatDeaths)) +
        static_cast<long long>(std::max(0, summaries.workers.base.recentCombatDeaths)) +
        static_cast<long long>(std::max(0, summaries.soldiers.base.recentCombatDeaths));
    const long long combatDeathPts =
        recentCombatDeaths * static_cast<long long>(std::max(0, kcfg.defenseCombatDeathWeight));
    const long long destroyedPts =
        static_cast<long long>(std::max(0, recentBuildingsDestroyed_)) *
        static_cast<long long>(std::max(0, kcfg.defenseBuildingDestroyedWeight));
    const long long damageHp = static_cast<long long>(std::max(0, recentBuildingDamageHp_));
    const long long scale = static_cast<long long>(std::max(1, kcfg.defenseBuildingDamageHpScale));
    long long damagePts = 0;
    if (damageHp > 0) {
        // 只要造物因怪物攻击掉了至少 1 HP，就至少贡献 1 点防御压力（造物受损必然计入战损信号）。
        damagePts = std::max(1LL, (damageHp + scale - 1) / scale);
    }
    const long long pressureMax = static_cast<long long>(std::max(0, kcfg.pressureMax));
    directive_.defensePressure =
        static_cast<int>(std::clamp<long long>(combatDeathPts + destroyedPts + damagePts, 0LL,
                                               pressureMax));
}

bool Kingdom::tickPopulationGrowth(const KingdomConfig& kcfg) {
    if (!kcfg.autonomousEconomy) return false;
    const int interval = std::max(1, kcfg.populationGrowthIntervalTicks);
    if (populationGrowthCountdown_ <= 0) populationGrowthCountdown_ = interval;
    --populationGrowthCountdown_;
    if (populationGrowthCountdown_ <= 0) {
        populationGrowthCountdown_ = interval;
        ++populationGrowthCount_;
        return true;
    }
    return false;
}

std::vector<KingdomCandidate> Kingdom::economyCandidates(
    const WorldEconomyFacts& facts, const KingdomConfig& kcfg,
    const ResidentConfig& rcfg, const BuildingConfig& bcfg,
    int* outBlockedWood, int* outBlockedIron) const {
    const Weights weights{1.0, 1.0, 1.0, 1.0};
    const KingdomWeights& kw = kcfg.weights;
    auto cube = [](double x) {
        const double c = clamp01(x);
        return c * c * c;
    };

    const int nCiv = std::max(0, facts.civilians.base.headcount);
    const int nWrk = std::max(0, facts.workers.base.headcount);
    const int nSld = std::max(0, facts.soldiers.base.headcount);
    const int totalN = nCiv + nWrk + nSld;
    const int nStarve = std::max(0, facts.civilians.base.starvingCount) +
                        std::max(0, facts.workers.base.starvingCount) +
                        std::max(0, facts.soldiers.base.starvingCount);
    const int nHomeless = std::max(0, facts.civilians.base.homelessCount) +
                          std::max(0, facts.workers.base.homelessCount) +
                          std::max(0, facts.soldiers.base.homelessCount);

    const int plannedFarms = std::max(0, facts.plannedFarms);
    const int buildingFarms = std::max(0, facts.buildingFarms);
    const int completedFarms = std::max(0, facts.completedFarms);
    // 待建农场意向也是王国规划的一部分：计入总农场/未完工农场，避免冷却后重复立项，
    // 但它不是 BuildingField 里的农场实体，不占地图格、不进 规/施/完。
    const int pendingFarms = pendingFarmPlans();
    const int totalFarms = plannedFarms + buildingFarms + completedFarms + pendingFarms;
    const int unfinishedFarms = plannedFarms + buildingFarms + pendingFarms;
    const int maxFarmsCap = std::max(0, kcfg.maxFarmsCap);

    const int plannedHouses = std::max(0, facts.plannedHouses);
    const int buildingHouses = std::max(0, facts.buildingHouses);
    const int unfinishedHouses = plannedHouses + buildingHouses;
    const int maxConcurrentHouses = std::max(1, bcfg.maxConcurrentHouses);
    const int extraPerHouse = std::max(1, std::max(1, bcfg.houseTileCapacity) - 1);
    const int maxPopCap = std::max(1, facts.maxPopulationCap);
    const int housingCap = std::max(0, facts.housingCapacity);
    const int cProj = std::min(maxPopCap, housingCap + extraPerHouse * unfinishedHouses);

    const int woodcutterCount = std::max(0, facts.workers.roleCounts[0]);
    const int minerCount = std::max(0, facts.workers.roleCounts[2]);
    const int builderCount = std::max(0, facts.workers.roleCounts[3]);
    const int farmerCount = std::max(0, facts.workers.roleCounts[4]);

    // ---- 4 类尺度无关物理瓶颈（全部归一化到 [0, 1]）----
    // 1) 粮食瓶颈 B_food（无边界往返项）
    double avgSatiety = 1.0;
    if (totalN > 0) {
        const long long weightedPct =
            static_cast<long long>(nCiv) * std::clamp(facts.civilians.base.avgSatietyPct, 0, 100) +
            static_cast<long long>(nWrk) * std::clamp(facts.workers.base.avgSatietyPct, 0, 100) +
            static_cast<long long>(nSld) * std::clamp(facts.soldiers.base.avgSatietyPct, 0, 100);
        avgSatiety =
            clamp01(static_cast<double>(weightedPct) / (100.0 * static_cast<double>(totalN)));
    }
    const long long fStock =
        static_cast<long long>(std::max(0, facts.meat)) * std::max(1, rcfg.meatSatietyRestore) +
        static_cast<long long>(std::max(0, facts.wheat)) * std::max(1, rcfg.wheatSatietyRestore);
    const long long fCycle = static_cast<long long>(std::max(1, totalN)) *
                             static_cast<long long>(std::max(1, kcfg.foodCycleSatietyPerPop));
    const double stockCov = clamp01(static_cast<double>(fStock) / static_cast<double>(fCycle));
    const double bFood = clamp01(0.4 * (1.0 - avgSatiety) + 0.6 * (1.0 - stockCov) +
                                 (nStarve > 0 ? 0.5 : 0.0));

    // 2) 住房瓶颈 B_house（单格 4 人，理论上限 400）
    const int headroom = cProj - totalN;
    const int leadPop = std::max(1, kcfg.houseLeadPop);
    double bHouse = 0.0;
    if (cProj >= maxPopCap && nHomeless == 0) {
        bHouse = 0.0;
    } else if (nHomeless > 0 || headroom <= 0) {
        bHouse = 1.0;
    } else {
        bHouse = clamp01(1.0 - static_cast<double>(headroom) / static_cast<double>(leadPop));
    }

    // 3) 施工瓶颈 B_build
    // v6 Round 3：受损造物同样需要工匠（修复），计入在建工地占用；无受损时 damagedBuildings=0，
    // 既有自治决策/统计逐位不变。
    const int activeSites = buildingFarms + buildingHouses + std::max(0, facts.damagedBuildings);
    const double bBuild =
        (activeSites <= builderCount || activeSites <= 0)
            ? 0.0
            : clamp01(static_cast<double>(activeSites - builderCount) /
                      static_cast<double>(activeSites));

    // 4) 木 / 铁 / 防御瓶颈 + 空置已完工农场瓶颈（建成农场未配农民时必须立即配人，不让基建闲置）
    const double bWood = clamp01(static_cast<double>(std::max(0, directive_.woodPressure)) / 100.0);
    const double bIron = clamp01(static_cast<double>(std::max(0, directive_.ironPressure)) / 100.0);
    // v6 Round 5 防御瓶颈：随 defensePressure（战斗阵亡/造物受损/被毁）升高，
    // 随当前已有士兵数柔和衰减 1/(1 + saturation*N)，避免满压时无上限狂招。
    // 参数全部来自 KingdomConfig（soldierDefenseSaturation / pressureMax），零魔法数字。
    const double pressureNorm =
        clamp01(static_cast<double>(std::max(0, directive_.defensePressure)) /
                static_cast<double>(std::max(1, kcfg.pressureMax)));
    const double soldierDecay =
        1.0 / (1.0 + std::max(0.0, kcfg.soldierDefenseSaturation) * static_cast<double>(nSld));
    const double bDef = pressureNorm * soldierDecay;
    const double fVacantFarm = (completedFarms > farmerCount) ? 1.0 : 0.0;

    const double bMax = std::max({bFood, bHouse, bBuild, bWood, bIron, bDef, fVacantFarm});

    int blockedWood = 0;
    int blockedIron = 0;
    const auto recordBlocked = [&](const EquipmentCost& cost) {
        if (cost.wood > 0 && facts.wood < cost.wood) blockedWood = std::max(blockedWood, cost.wood);
        if (cost.iron > 0 && facts.iron < cost.iron) blockedIron = std::max(blockedIron, cost.iron);
    };
    const auto equipBurden = [&](const EquipmentCost& cost) -> double {
        double sum = 0.0;
        int terms = 0;
        if (cost.wood > 0) {
            sum += static_cast<double>(cost.wood) /
                   static_cast<double>(std::max(1, std::max(0, facts.wood) + cost.wood));
            ++terms;
        }
        if (cost.iron > 0) {
            sum += static_cast<double>(cost.iron) /
                   static_cast<double>(std::max(1, std::max(0, facts.iron) + cost.iron));
            ++terms;
        }
        return terms > 0 ? (sum / static_cast<double>(terms)) : 0.0;
    };

    std::vector<KingdomCandidate> candidates;
    candidates.reserve(9);

    // 1) Hold（尺度无关基准：1 - B_max）
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::Hold;
        c.feasible = true;
        c.note = "维持现状：仅靠压力调度";
        c.terms = weigh(1.0 - bMax, 0.0, 0.0, 0.0, weights);
        candidates.push_back(c);
    }
    // 2) PlanHouse（1x1 据点内住房）
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::PlanHouse;
        c.feasible = facts.hasAvailableHouseSite && cProj < maxPopCap &&
                     unfinishedHouses < maxConcurrentHouses;
        c.terms = weigh(0.0, kw.wHouse * bHouse, kw.wCrisis * cube(bHouse), 0.0, weights);
        if (cProj >= maxPopCap) {
            c.note = "规划住房容量已达 400 上限";
        } else if (!facts.hasAvailableHouseSite) {
            c.note = "据点内已无空余 1x1 住房地块";
        } else if (unfinishedHouses >= maxConcurrentHouses) {
            c.note = "在途未完工住房已达并发上限";
        } else {
            c.note = "住房余量偏低：自主规划 1x1 住房";
        }
        candidates.push_back(c);
    }
    // 3) PlanFarm（3x3 据点外农场；造价 10 木 + 10 铁，立项后由两路自动压力催料）
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::PlanFarm;
        // 仅在存在真实粮食缺口/周转不足/低饱食/饥饿或尚未建成首座农场时允许规划，
        // 避免木压/房压压低 Hold 后在粮食严重过剩时继续空耗木材狂建农场。
        const bool needsMoreFood =
            (totalFarms == 0) || (fStock < fCycle) || (avgSatiety < 0.85) || (nStarve > 0);
        c.feasible = facts.hasAvailableFarmSite && totalFarms < maxFarmsCap &&
                     unfinishedFarms < 2 && needsMoreFood;
        c.terms = weigh(0.0, kw.wFood * bFood, kw.wCrisis * cube(bFood), 0.0, weights);
        if (!facts.hasAvailableFarmSite) {
            c.note = "据点外围无合法 3x3 农场地";
        } else if (totalFarms >= maxFarmsCap) {
            c.note = "农场数已达上限";
        } else if (unfinishedFarms >= 2) {
            c.note = "同时在途未完工农场已达 2 座";
        } else if (!needsMoreFood) {
            c.note = "粮食库存与饱食充足，暂无需新建农场";
        } else {
            c.note = "粮食瓶颈上升：自主规划 3x3 农场";
        }
        candidates.push_back(c);
    }
    // 4) AssignFarmer（一次性耗木+铁；买不起 feasible=false 且自动推高木/铁压力）
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::AssignFarmer;
        const bool needsFarmer = farmerCount < completedFarms;
        const bool hasDonor = hasDonorForWorkerSlot(facts, directive_, 4, pendingFarms);
        const EquipmentCost cost =
            professionEquipCost(KingdomActionKind::AssignFarmer, kcfg.professionCosts);
        const bool canAfford = facts.wood >= cost.wood && facts.iron >= cost.iron;
        if (needsFarmer && hasDonor && !canAfford) recordBlocked(cost);
        c.feasible = needsFarmer && hasDonor && canAfford;
        c.terms = weigh(0.0, kw.wRole * std::max(bFood, fVacantFarm), kw.wCrisis * cube(bFood),
                        -kw.wEquipCost * equipBurden(cost), weights);
        c.note = !needsFarmer ? "已完工农场农民已配齐（1 农民对 1 农场）"
                 : !hasDonor  ? "据点内暂无可调配的非元老空手人口"
                 : !canAfford ? "装备材料不足（需木+铁），等待工人攒料"
                              : "有完工农场缺农民：配装转职农民";
        candidates.push_back(c);
    }
    // 5) AssignBuilder（一次性耗铁；买不起 feasible=false 且自动催铁）
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::AssignBuilder;
        const bool needsBuilder = activeSites > builderCount;
        const bool hasDonor = hasDonorForWorkerSlot(facts, directive_, 3, pendingFarms);
        const EquipmentCost cost =
            professionEquipCost(KingdomActionKind::AssignBuilder, kcfg.professionCosts);
        const bool canAfford = facts.wood >= cost.wood && facts.iron >= cost.iron;
        if (needsBuilder && hasDonor && !canAfford) recordBlocked(cost);
        c.feasible = needsBuilder && hasDonor && canAfford;
        c.terms = weigh(0.0, kw.wRole * bBuild, kw.wCrisis * cube(std::max(bFood, bHouse)),
                        -kw.wEquipCost * equipBurden(cost), weights);
        c.note = !needsBuilder ? "现有工匠足以覆盖在建工地"
                 : !hasDonor   ? "据点内暂无可调配的非元老空手人口"
                 : !canAfford  ? "装备铁矿不足，等待矿工攒料"
                               : "多工地并发施工：配装转职工匠";
        candidates.push_back(c);
    }
    // 6) AssignWoodcutter（免费）
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::AssignWoodcutter;
        // 待建农场意向也要算进劳动力需求：旧流程用 Planned 农场数，新流程实体未落地时
        // plannedFarms=0，若不并入 pendingFarms 会退化成永远只目标 2 名伐木工。
        const int targetWoodcutters = std::min(
            3, std::max(2, plannedFarms + pendingFarms + (plannedHouses > 0 ? 1 : 0)));
        const bool needsWoodcutter =
            directive_.woodPressure > 0 && woodcutterCount < targetWoodcutters;
        const bool hasDonor = hasDonorForWorkerSlot(facts, directive_, 0, pendingFarms);
        const EquipmentCost cost =
            professionEquipCost(KingdomActionKind::AssignWoodcutter, kcfg.professionCosts);
        const bool canAfford = facts.wood >= cost.wood && facts.iron >= cost.iron;
        if (needsWoodcutter && hasDonor && !canAfford) recordBlocked(cost);
        c.feasible = needsWoodcutter && hasDonor && canAfford;
        c.terms = weigh(0.0, kw.wRole * bWood, 0.0, -kw.wEquipCost * equipBurden(cost), weights);
        c.note = directive_.woodPressure <= 0 ? "当前无木材压力"
                 : !needsWoodcutter           ? "伐木人力已满足当前规划需求"
                 : !hasDonor                  ? "据点内暂无可调配的非元老空手人口"
                 : !canAfford                 ? "装备材料不足"
                                              : "木材缺口催单：调配伐木工（免费）";
        candidates.push_back(c);
    }
    // 7) AssignMiner（一次性耗木；买不起 feasible=false 且自动催木）
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::AssignMiner;
        const bool needsMiner = directive_.ironPressure > 0 && minerCount < 3;
        const bool hasDonor = hasDonorForWorkerSlot(facts, directive_, 2, pendingFarms);
        const EquipmentCost cost =
            professionEquipCost(KingdomActionKind::AssignMiner, kcfg.professionCosts);
        const bool canAfford = facts.wood >= cost.wood && facts.iron >= cost.iron;
        if (needsMiner && hasDonor && !canAfford) recordBlocked(cost);
        c.feasible = needsMiner && hasDonor && canAfford;
        c.terms = weigh(0.0, kw.wRole * bIron, 0.0, -kw.wEquipCost * equipBurden(cost), weights);
        c.note = directive_.ironPressure <= 0 ? "当前无铁矿压力"
                 : !needsMiner                ? "矿工人数已足够"
                 : !hasDonor                  ? "据点内暂无可调配的非元老空手人口"
                 : !canAfford                 ? "装备木材不足，等待伐木工攒料"
                                              : "铁矿缺口催单：配装转职矿工";
        candidates.push_back(c);
    }
    // 8) AssignSoldier（v6 Round 5：动态效用竞争，不钉死固定阈值）
    //    仅当 defensePressure > 0 才产生征兵需求；目标士兵数随压力平滑增长
    //    ceil(pressure / soldierTargetDivisor)，并叠加累计士兵阵亡折算的补员目标（有上限）。
    //    v6 Round 6：hasDonor = 居民群体可征召平民 reassignableCount>0 或 工人群体据点内可强转士兵
    //    draftableToSoldierCount>0（含已绑定农田/树场农民；非元老非猎人）；canAfford 按 1木+1铁新造价；
    //    转化不要求粮仓有食物；买不起 = feasible=false 且登记 blockedEquip 需求催产木/铁。
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::AssignSoldier;
        const int defensePressure = std::max(0, directive_.defensePressure);
        const int divisor = std::max(1, kcfg.soldierTargetDivisor);
        const int pressureTarget = (defensePressure + divisor - 1) / divisor;  // 压力>0 时 >=1
        const int replacementTarget = std::min(
            std::max(0, facts.totalSoldierDeaths), std::max(0, kcfg.soldierReplacementCap));
        const int desiredSoldiers = std::max(1, pressureTarget + replacementTarget);
        const bool needsSoldier = defensePressure > 0 && nSld < desiredSoldiers;
        const bool hasDonor = facts.civilians.base.reassignableCount > 0 ||
                              facts.workers.draftableToSoldierCount > 0;
        const EquipmentCost cost =
            professionEquipCost(KingdomActionKind::AssignSoldier, kcfg.professionCosts);
        const bool canAfford = facts.wood >= cost.wood && facts.iron >= cost.iron;
        if (needsSoldier && hasDonor && !canAfford) recordBlocked(cost);
        c.feasible = needsSoldier && hasDonor && canAfford;
        c.terms = weigh(0.0, kw.wRole * bDef, kw.wCrisis * cube(bDef),
                        -kw.wEquipCost * equipBurden(cost), weights);
        c.note = defensePressure <= 0 ? "当前无防御压力"
                 : !needsSoldier      ? "现有士兵已覆盖防御压力目标"
                 : !hasDonor   ? "居民/工人群体暂无可征召人员"
                 : !canAfford  ? "士兵装备材料不足"
                               : "防御压力上升：配装征召士兵";
        candidates.push_back(c);
    }
    // 9) DismissToCivilian（免费撤回零压过剩非元老工人回居民群体，不退装备）
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::DismissToCivilian;
        const int excess = countExcessIdleWorkers(facts, directive_, pendingFarms);
        int totalReassignableWorkers = 0;
        for (int n : facts.workers.reassignableByRole) totalReassignableWorkers += std::max(0, n);
        const double rExcess =
            clamp01(static_cast<double>(excess) /
                    static_cast<double>(std::max(1, totalReassignableWorkers)));
        c.feasible = excess > 0;
        c.terms = weigh(0.0, 0.0, kw.wDismiss * rExcess, 0.0, weights);
        c.note = excess > 0 ? "零压产线存在过剩非元老工人：免费撤回居民群体"
                            : "当前无可撤回的零压过剩工人";
        candidates.push_back(c);
    }

    if (outBlockedWood != nullptr) *outBlockedWood = blockedWood;
    if (outBlockedIron != nullptr) *outBlockedIron = blockedIron;
    return candidates;
}

KingdomActionKind Kingdom::decideEconomy(std::uint64_t tick, const WorldEconomyFacts& facts,
                                         const KingdomConfig& kcfg, const ResidentConfig& rcfg,
                                         const BuildingConfig& bcfg) {
    if (!kcfg.autonomousEconomy) return KingdomActionKind::Hold;
    if (decisionCooldown_ > 0) {
        --decisionCooldown_;
        return KingdomActionKind::Hold;
    }
    decisionCooldown_ = std::max(1, kcfg.kingdomDecisionIntervalTicks);
    ++economyDecisionCount_;

    int blockedWood = 0;
    int blockedIron = 0;
    const std::vector<KingdomCandidate> candidates =
        economyCandidates(facts, kcfg, rcfg, bcfg, &blockedWood, &blockedIron);
    blockedEquipWoodNeed_ = blockedWood;
    blockedEquipIronNeed_ = blockedIron;

    std::vector<double> scores;
    scores.reserve(candidates.size());
    for (const KingdomCandidate& c : candidates) scores.push_back(c.total());
    const std::vector<Ranked> ranked = rankTop(scores, scores.size());

    std::vector<KingdomCandidate> top;
    top.reserve(3);
    for (std::size_t i = 0; i < ranked.size() && i < 3; ++i) {
        top.push_back(candidates[ranked[i].index]);
    }

    const KingdomCandidate* best = nullptr;
    for (const Ranked& rk : ranked) {
        const KingdomCandidate& c = candidates[rk.index];
        if (c.feasible) {
            best = &c;
            break;
        }
    }
    double holdScore = 0.0;
    for (const KingdomCandidate& c : candidates) {
        if (c.action == KingdomActionKind::Hold) {
            holdScore = c.total();
            break;
        }
    }

    KingdomActionKind chosen = KingdomActionKind::Hold;
    double chosenScore = holdScore;
    const char* reason = "保持现状：纯奖励充足";
    if (best != nullptr && best->action != KingdomActionKind::Hold) {
        if (shouldSwitch(holdScore, best->total(), kcfg.kingdomSwitchMargin)) {
            chosen = best->action;
            chosenScore = best->total();
            switch (chosen) {
                case KingdomActionKind::PlanFarm: reason = "粮食压力上升：自主规划 3x3 农场"; break;
                case KingdomActionKind::PlanHouse: reason = "住房瓶颈上升：自主规划 1x1 住房"; break;
                case KingdomActionKind::AssignFarmer:
                    reason = "有完工农场缺农民：配装转职农民";
                    break;
                case KingdomActionKind::AssignBuilder:
                    reason = "多工地并发施工：配装转职工匠";
                    break;
                case KingdomActionKind::AssignWoodcutter:
                    reason = "木材缺口催单：调配伐木工";
                    break;
                case KingdomActionKind::AssignMiner:
                    reason = "铁矿缺口催单：配装转职矿工";
                    break;
                case KingdomActionKind::AssignSoldier:
                    reason = "防御压力上升：配装征召士兵";
                    break;
                case KingdomActionKind::DismissToCivilian:
                    reason = "产线零压过剩：免费撤回居民群体";
                    break;
                case KingdomActionKind::Hold: break;
            }
            if (chosen == KingdomActionKind::PlanFarm || chosen == KingdomActionKind::PlanHouse) {
                ++economyPlanCount_;
            } else {
                ++economyReassignCount_;
            }
        } else {
            reason = "挑战者优势不足切换余量：保持现状";
        }
    }

    KingdomDecisionRecord record;
    record.tick = tick;
    record.chosen = chosen;
    record.chosenScore = chosenScore;
    record.reason = reason;
    record.top = std::move(top);
    lastEconomyDecision_ = std::move(record);
    return chosen;
}

void Kingdom::refreshWoodPressure(int currentWood, int plannedWoodNeeded,
                                  const KingdomConfig& kcfg) {
    refreshBatchSizes(kcfg);
    const int pressureMax = std::max(0, kcfg.pressureMax);
    const int buildNeed = std::max(0, plannedWoodNeeded);
    const int profNeed = std::max(0, blockedEquipWoodNeed_);
    const long long totalAutoNeed = static_cast<long long>(buildNeed) + profNeed;
    const long long autoDeficit = std::max(0LL, totalAutoNeed - std::max(0, currentWood));
    const int batch = plans_[slotOf(CarryResource::Wood)].batchSize;
    autoWoodPressure_ = computePressure(autoDeficit, batch, pressureMax);
    directive_.woodPressure = combinedPressure(manualWoodPressure_, autoWoodPressure_, pressureMax);
    // 来源拆分只读：自动点按待建建材需求 : 受阻配装需求的原始权重分摊（自动为0则两路全0）。
    const std::array<int, 2> autoParts = splitAutoPressure(autoWoodPressure_, buildNeed, profNeed);
    woodAutoBuildPart_ = autoParts[0];
    woodAutoProfPart_ = autoParts[1];
    rebuildWoodSources();
}

void Kingdom::refreshIronPressure(int currentIron, int plannedIronNeeded,
                                  const KingdomConfig& kcfg) {
    refreshBatchSizes(kcfg);
    const int pressureMax = std::max(0, kcfg.pressureMax);
    const int buildNeed = std::max(0, plannedIronNeeded);
    const int profNeed = std::max(0, blockedEquipIronNeed_);
    const long long totalAutoNeed = static_cast<long long>(buildNeed) + profNeed;
    const long long autoDeficit = std::max(0LL, totalAutoNeed - std::max(0, currentIron));
    const int batch = plans_[slotOf(CarryResource::Iron)].batchSize;
    autoIronPressure_ = computePressure(autoDeficit, batch, pressureMax);
    directive_.ironPressure = combinedPressure(manualIronPressure_, autoIronPressure_, pressureMax);
    // 来源拆分只读：自动点按待建造物（农场/住房）需铁 : 受阻职业配装需铁的原始权重分摊。
    const std::array<int, 2> autoParts = splitAutoPressure(autoIronPressure_, buildNeed, profNeed);
    ironAutoBuildPart_ = autoParts[0];
    ironAutoProfPart_ = autoParts[1];
    rebuildIronSources();
}

void Kingdom::refreshBuildAndFarmPressure(bool hasUnderConstruction, bool hasFarmWork,
                                          int foodPressure, double maxBuildingDamageRatio) {
    const int pressureMax = std::max(0, pressureMax_);
    int repairPressure = 0;
    if (pressureMax > 0 && maxBuildingDamageRatio > 0.0) {
        // 无硬阈值：任何正受损度都 ceil 到 >=1（微弱受损 1/200 也产生正压力），线性拉满到 pressureMax。
        repairPressure = std::clamp(
            static_cast<int>(std::ceil(maxBuildingDamageRatio * static_cast<double>(pressureMax))),
            1, pressureMax);
    }
    directive_.buildPressure = std::max(hasUnderConstruction ? pressureMax : 0, repairPressure);
    if (hasFarmWork) {
        directive_.farmPressure = std::max(foodPressure, farmPressureFloor_);
    } else {
        directive_.farmPressure = 0;
    }
    // v6 Round 5：defensePressure 只由 refreshDefensePressure（近期战损窗口）权威更新，
    // 本函数不再清零它，否则每次 ⑥-3 都会把刚汇总的战损信号抹掉。
}

void Kingdom::requestBatch(CarryResource resource, int currentStock, const KingdomConfig& cfg) {
    if (resource == CarryResource::None || resource == CarryResource::Wheat) return;
    refreshBatchSizes(cfg);
    const std::size_t slot = slotOf(resource);
    const int stock = std::max(0, currentStock);
    plans_[slot].target = std::max(plans_[slot].target, stock) + plans_[slot].batchSize;
    recalcPressure(resource, stock, cfg);
    ++injections_;
}

void Kingdom::requestWoodBatch(int currentWood, const KingdomConfig& cfg) {
    requestBatch(CarryResource::Wood, currentWood, cfg);
}

void Kingdom::requestMeatBatch(int currentMeat, const KingdomConfig& cfg) {
    requestBatch(CarryResource::Meat, currentMeat, cfg);
}

void Kingdom::requestIronBatch(int currentIron, const KingdomConfig& cfg) {
    requestBatch(CarryResource::Iron, currentIron, cfg);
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
    fp.mix(directive_.woodPressure);
    fp.mix(directive_.foodPressure);
    fp.mix(directive_.ironPressure);
    fp.mix(directive_.buildPressure);
    fp.mix(directive_.farmPressure);
    fp.mix(directive_.defensePressure);
    fp.mix(manualWoodPressure_);
    fp.mix(autoWoodPressure_);
    fp.mix(manualFoodPressure_);
    fp.mix(hungerFoodPressure_);
    fp.mix(manualIronPressure_);
    fp.mix(autoIronPressure_);
    fp.mix(blockedEquipWoodNeed_);
    fp.mix(blockedEquipIronNeed_);
    fp.mix(pressureMax_);
    fp.mix(farmPressureFloor_);
    fp.mix(decisionCooldown_);
    fp.mix(populationGrowthCountdown_);
    fp.mix(populationGrowthCount_);
    fp.mix(economyDecisionCount_);
    fp.mix(economyPlanCount_);
    fp.mix(economyReassignCount_);
    // 待建农场意向（数量 + 预留选址）影响木压与后续实体，属于行为状态。
    fp.mix(static_cast<std::uint64_t>(pendingFarmSites_.size()));
    for (const Vec2& site : pendingFarmSites_) {
        fp.mix(site.x);
        fp.mix(site.y);
    }
    // 待建树场意向（v6 Round 2）：数量 + 每个预留 2x3 origin 同样必须进指纹。
    fp.mix(static_cast<std::uint64_t>(pendingTreeFarmSites_.size()));
    for (const Vec2& site : pendingTreeFarmSites_) {
        fp.mix(site.x);
        fp.mix(site.y);
    }
    // v6 Round 5：近期造物战斗受损/被毁窗口（长度 + 每条 tick/damageHp/destroyed）必须进指纹：
    // 它决定 recentBuildingDamageHp()/recentBuildingsDestroyed() 与 defensePressure，进而影响征兵决策。
    fp.mix(static_cast<std::uint64_t>(buildingCombatLosses_.size()));
    for (const BuildingCombatLoss& loss : buildingCombatLosses_) {
        fp.mix(loss.tick);
        fp.mix(loss.damageHp);
        fp.mix(loss.destroyed ? 1 : 0);
    }
}

}  // namespace tk
