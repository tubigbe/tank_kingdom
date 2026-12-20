// ============================================================================
// kingdom.cpp —— 三类资源目标/缺口比例压力、10x10 据点、v4 自主饥饿肉压与 Round 2 统一粮食/建筑压力
// ============================================================================
#include "kingdom.h"

#include <algorithm>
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

}  // namespace

// 手动目标只覆盖 Wood/Meat/Iron；Wheat 是新食物库存（无手动目标），None 是非资源。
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
    demand_ = KingdomDemand{};
    lastReports_.clear();
    manualWoodPressure_ = 0;
    autoWoodPressure_ = 0;
    manualMeatPressure_ = 0;
    hungerMeatPressure_ = 0;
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
    economyDecisionCount_ = 0;
    economyPlanCount_ = 0;
    economyRecruitCount_ = 0;
    lastEconomyDecision_.reset();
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
            // Round 2：手动木压与建筑自动催木两路直接相加后夹到上限。
            manualWoodPressure_ = pressure;
            demand_.woodPressure = static_cast<int>(std::clamp<long long>(
                static_cast<long long>(manualWoodPressure_) + autoWoodPressure_, 0, pressureMax));
            break;
        case CarryResource::Meat:
            // v4：这里算的是手动一路；最终肉压 = 手动 + 饥饿（Round 2 起为统一粮食压力），直接叠加后夹到上限。
            manualMeatPressure_ = pressure;
            demand_.meatPressure = static_cast<int>(std::clamp<long long>(
                static_cast<long long>(manualMeatPressure_) + hungerMeatPressure_, 0, pressureMax));
            break;
        case CarryResource::Iron: demand_.ironPressure = pressure; break;
        case CarryResource::Wheat:
        case CarryResource::None: break;
    }
}

void Kingdom::receiveReport(const ResidentStatusReport& report) {
    lastReports_[report.residentId] = report;  // 同一居民只保留最后一次据点内上报
}

void Kingdom::refreshMeatPressure(int currentMeat, const KingdomConfig& kcfg,
                                  const ResidentConfig& rcfg) {
    // 兼容入口：小麦为 0 时与旧两路肉压逐位一致。
    refreshFoodPressure(currentMeat, 0, kcfg, rcfg);
}

void Kingdom::refreshFoodPressure(int currentMeat, int currentWheat, const KingdomConfig& kcfg,
                                  const ResidentConfig& rcfg, int mapWidth, int mapHeight,
                                  int totalResidents) {
    refreshBatchSizes(kcfg);

    const long long fallbackRestore = std::max(1, rcfg.meatSatietyRestore);
    bool anyStarvingOrWeakened = false;
    for (const auto& entry : lastReports_) {
        const ResidentStatusReport& report = entry.second;
        // 三态：Weakened（虚弱）或 Starving（饥饿）任一上报都视为已陷入饥饿危象。
        anyStarvingOrWeakened =
            anyStarvingOrWeakened || report.isWeakened() || report.isStarving();
    }

    const int batch = plans_[slotOf(CarryResource::Meat)].batchSize;
    const int pressureMax = std::max(0, kcfg.pressureMax);
    if (kcfg.autonomousEconomy) {
        // ---- Round 3 选项 B：自治模式粮食需求 = 上报饥饿缺口 + 全员边界往返储备目标 ----
        // 储备目标按当前在编人数（无有效人数时退回据点内上报人数）与边界精确饱食预算计算；
        // 库存等效饱食池（肉*肉恢复 + 小麦*小麦恢复）先抵扣总需求，剩余缺口折算肉块并生成压力。
        const BoundaryReachMetrics boundary =
            computeBoundaryMetrics(mapWidth, mapHeight, rcfg, kcfg);
        const int residentCount =
            totalResidents > 0 ? totalResidents : std::max(1, static_cast<int>(lastReports_.size()));
        const long long expeditionTarget =
            static_cast<long long>(std::max(1, residentCount)) *
            static_cast<long long>(std::max(1, boundary.boundarySatietyRequired));
        const long long meatRestore = fallbackRestore;
        const long long wheatRestore = static_cast<long long>(std::max(0, rcfg.wheatSatietyRestore));
        long long needSatiety = expeditionTarget;
        for (const auto& entry : lastReports_) {
            const ResidentStatusReport& report = entry.second;
            if (report.satiety <= kcfg.hungerReportThreshold) {
                needSatiety += static_cast<long long>(
                    std::max(1, kcfg.hungerTargetSatiety - report.satiety));
            }
        }
        const long long suppliedSatiety =
            static_cast<long long>(std::max(0, currentMeat)) * meatRestore +
            static_cast<long long>(std::max(0, currentWheat)) * wheatRestore;
        const long long remainingSatiety = std::max(0LL, needSatiety - suppliedSatiety);
        const long long remainingBlocks =
            remainingSatiety <= 0 ? 0 : (remainingSatiety + meatRestore - 1) / meatRestore;
        hungerMeatPressure_ = computePressure(remainingBlocks, batch, pressureMax);
    } else if (currentWheat <= 0) {
        // ---- 旧肉压公式（逐位兼容）：按每名上报者的恢复量估算所需肉块数（向上取整）。----
        long long hungerMeatNeed = 0;
        for (const auto& entry : lastReports_) {
            const ResidentStatusReport& report = entry.second;
            if (report.satiety <= kcfg.hungerReportThreshold) {
                // 按居民上报自带的每块恢复量估算（如猎人 10、其余 5），缺省回退基础值，保持单向依赖。
                const long long restore = report.meatSatietyRestore > 0
                                              ? static_cast<long long>(report.meatSatietyRestore)
                                              : fallbackRestore;
                const long long gap = std::max(1, kcfg.hungerTargetSatiety - report.satiety);
                hungerMeatNeed += (gap + restore - 1) / restore;
            }
        }
        const long long autoMeatDeficit = std::max(0LL, hungerMeatNeed - std::max(0, currentMeat));
        hungerMeatPressure_ = computePressure(autoMeatDeficit, batch, pressureMax);
    } else {
        // ---- Round 2：小麦入库后按等效饱食度统一折算，抵扣全体上报饥饿居民的总缺口饱食度。----
        // 总缺口：每名上报 satiety <= hungerReportThreshold 的居民补到 hungerTargetSatiety 的饱食度差
        // （与旧口径一致，至少 1 点）。库存粮食可提供的饱食度 = 肉*基础肉恢复 + 小麦*每份小麦恢复。
        // 剩余缺口饱食度向上取整换算为“还差几块肉”的整数块缺口，再按同一压力公式折算。
        const long long meatRestore = fallbackRestore;
        const long long wheatRestore = static_cast<long long>(std::max(0, rcfg.wheatSatietyRestore));
        long long needSatiety = 0;
        for (const auto& entry : lastReports_) {
            const ResidentStatusReport& report = entry.second;
            if (report.satiety <= kcfg.hungerReportThreshold) {
                needSatiety += static_cast<long long>(std::max(1, kcfg.hungerTargetSatiety - report.satiety));
            }
        }
        const long long suppliedSatiety =
            static_cast<long long>(std::max(0, currentMeat)) * meatRestore +
            static_cast<long long>(currentWheat) * wheatRestore;
        const long long remainingSatiety = std::max(0LL, needSatiety - suppliedSatiety);
        const long long remainingBlocks =
            remainingSatiety <= 0 ? 0 : (remainingSatiety + meatRestore - 1) / meatRestore;
        hungerMeatPressure_ = computePressure(remainingBlocks, batch, pressureMax);
    }
    // 王国知道有人已经虚弱(Weakened)或饥饿(Starving)且在据点内上报过，同时肉和小麦一块都没有：
    // 直接拉满急救肉压（Round 2 起必须两种粮食都为 0；有小麦时交由上面的统一折算处理）。
    if (anyStarvingOrWeakened && currentMeat <= 0 && currentWheat <= 0) {
        hungerMeatPressure_ = pressureMax;
    }

    // 重算手动一路肉压，再与上面的饥饿/粮食压力直接相加。
    recalcPressure(CarryResource::Meat, currentMeat, kcfg);
}

// ---------------------------------------------------------------------------
// Round 3：选项 B —— 尺度无关边界物理 + 纯饱食/边界储备奖励 + 自主经济决策
// ---------------------------------------------------------------------------
BoundaryReachMetrics Kingdom::computeBoundaryMetrics(int mapW, int mapH,
                                                     const ResidentConfig& rcfg,
                                                     const KingdomConfig& kcfg) const {
    BoundaryReachMetrics metrics;
    const int w = std::max(1, mapW);
    const int h = std::max(1, mapH);
    const int right = std::max(1, w - 2);
    const int bottom = std::max(1, h - 2);
    const Vec2 corners[4] = {Vec2{1, 1}, Vec2{right, 1}, Vec2{1, bottom}, Vec2{right, bottom}};
    int maxBoundary = 0;
    for (const Vec2& corner : corners) {
        const int dx = std::max(0, std::max(base_.minX() - corner.x, corner.x - base_.maxX()));
        const int dy = std::max(0, std::max(base_.minY() - corner.y, corner.y - base_.maxY()));
        maxBoundary = std::max(maxBoundary, dx + dy);
    }
    metrics.mapBoundaryRadius = maxBoundary;

    // 满饱食油箱最大可用工时：satiety_>=1 才能干活/回家，扣除 1 点保底饱食后按消耗点换算 tick 数。
    const long long maxWorkTicks =
        (static_cast<long long>(std::max(0, rcfg.maxSatiety - 1)) *
         static_cast<long long>(std::max(1, rcfg.satietyCostPerPoint))) /
        static_cast<long long>(std::max(1, rcfg.satietyDrainWork));
    // 参照作业读条取矿工一次挖掘耗时（与个体层精确门控同源参数）。
    const long long workRef = std::max(1, rcfg.minerMineTicks);
    const long long roundTripTicksPerTile = 2LL * std::max(1, rcfg.moveIntervalTicks);
    const long long detour = std::max(100, kcfg.boundaryDetourPercent);
    const long long tankRadiusValue =
        std::max(0LL, ((maxWorkTicks - workRef) * 100LL) / (roundTripTicksPerTile * detour));
    metrics.tankRadius = static_cast<int>(std::min<long long>(tankRadiusValue, 2147483647LL));
    metrics.targetRadius = std::min(metrics.mapBoundaryRadius, metrics.tankRadius);
    metrics.tankCoversBoundary = metrics.tankRadius >= metrics.mapBoundaryRadius;

    // 完成 R_target 单程到边界并往返 + 参照作业读条的有效工时（绕行系数按百分比向上取整）。
    const long long tripTicks =
        (static_cast<long long>(metrics.targetRadius) * roundTripTicksPerTile * detour + 99) / 100 +
        workRef;
    const long long satietyRequired =
        (tripTicks * static_cast<long long>(std::max(0, rcfg.satietyDrainWork))) /
            static_cast<long long>(std::max(1, rcfg.satietyCostPerPoint)) +
        1;
    metrics.boundarySatietyRequired = static_cast<int>(
        std::min<long long>(static_cast<long long>(std::max(0, rcfg.maxSatiety)), satietyRequired));
    return metrics;
}

double Kingdom::computeKingdomReward(const KingdomEconomySnapshot& snap,
                                     const BoundaryReachMetrics& boundary,
                                     const ResidentConfig& rcfg) const {
    // 居民平均饱食归一化：只看据点内上报（lastReports_），无上报按满分 1.0。
    double satietyHealth = 1.0;
    bool anyStarving = false;
    if (!lastReports_.empty()) {
        double sum = 0.0;
        for (const auto& entry : lastReports_) {
            const ResidentStatusReport& report = entry.second;
            const double maxSatiety = static_cast<double>(std::max(1, report.maxSatiety));
            sum += clamp01(static_cast<double>(report.satiety) / maxSatiety);
            if (report.isStarving()) anyStarving = true;
        }
        satietyHealth = sum / static_cast<double>(lastReports_.size());
    }
    // 仓库粮食等效饱食池（肉按基础肉恢复、小麦按小麦恢复折算）。
    const long long stockSatiety =
        static_cast<long long>(std::max(0, snap.currentMeat)) *
            std::max(1, rcfg.meatSatietyRestore) +
        static_cast<long long>(std::max(0, snap.currentWheat)) *
            std::max(1, rcfg.wheatSatietyRestore);
    // 全员一次地图边界往返储备目标（每名在编居民一份精确边界饱食预算）。
    const long long expeditionTarget =
        static_cast<long long>(std::max(1, snap.totalResidents)) *
        static_cast<long long>(std::max(1, boundary.boundarySatietyRequired));
    const double reserveCoverage =
        clamp01(static_cast<double>(stockSatiety) / static_cast<double>(expeditionTarget));
    const double starveFactor = anyStarving ? 0.0 : 1.0;
    // 纯奖励：只随饱食度/边界储备单调上升；不含任何闲置、过建或建筑数量惩罚项。
    return (0.5 * satietyHealth + 0.5 * reserveCoverage) * (0.5 + 0.5 * starveFactor);
}

bool Kingdom::canAffordRecruit(int currentMeat, int currentWheat, const KingdomConfig& kcfg,
                               const ResidentConfig& rcfg) {
    const long long foodSatiety =
        static_cast<long long>(std::max(0, currentMeat)) *
            std::max(1, rcfg.meatSatietyRestore) +
        static_cast<long long>(std::max(0, currentWheat)) *
            std::max(1, rcfg.wheatSatietyRestore);
    return foodSatiety >= static_cast<long long>(std::max(0, kcfg.recruitFoodSatietyCost));
}

std::vector<KingdomCandidate> Kingdom::economyCandidates(
    const KingdomEconomySnapshot& snap, double rewardScore, const KingdomConfig& kcfg,
    const ResidentConfig& rcfg) const {
    // 打分机制复用 decision.h：所有候选都经 tk::weigh 计算四项 ScoreTerms；
    // 特征均归一化到 0..1，deficit = 1 - rewardScore，shortfall = urgency(reward,0,1) = deficit^3。
    const Weights weights{1.0, 1.0, 1.0, 1.0};
    const double reward = clamp01(rewardScore);
    const double deficit = 1.0 - reward;
    const double shortfall = urgency(reward, 0.0, 1.0);

    const int plannedFarms = std::max(0, snap.plannedFarms);
    const int buildingFarms = std::max(0, snap.buildingFarms);
    const int completedFarms = std::max(0, snap.completedFarms);
    const int totalFarms = plannedFarms + buildingFarms + completedFarms;
    const int unfinishedFarms = plannedFarms + buildingFarms;
    const int maxFarmsCap = std::max(0, kcfg.maxFarmsCap);
    const int maxResidentsCap = std::max(0, kcfg.maxResidentsCap);
    const bool affordable =
        canAffordRecruit(snap.currentMeat, snap.currentWheat, kcfg, rcfg);
    const bool hasSpawnCapacity = snap.hasAvailableSpawnTile && snap.totalResidents < maxResidentsCap;
    const bool canRecruit = hasSpawnCapacity && affordable;

    std::vector<KingdomCandidate> candidates;
    candidates.reserve(5);

    // 1) Hold：恒可行，得分 = 纯奖励（奖励越接近 1，越倾向维持现状）。
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::Hold;
        c.feasible = true;
        c.note = "维持现状：仅靠压力调度";
        c.terms = weigh(reward, 0.0, 0.0, 0.0, weights);
        candidates.push_back(c);
    }
    // 2) PlanFarm：首个农场（常驻立项动机）或按缺口急迫度扩建；最多同时排队 2 座未完工。
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::PlanFarm;
        c.feasible = snap.hasAvailableFarmSite && totalFarms < maxFarmsCap && unfinishedFarms < 2;
        if (totalFarms == 0) {
            // 尚无任何农场：self=1.0 常驻基线 + 缺口 + 环境(有地)0.5 + 急迫度。
            c.terms = weigh(1.0, deficit, 0.5, shortfall, weights);
            c.note = "尚无农场：自主立项首座 3x3 农场";
        } else {
            // 已有农场：仅随缺粮缺口与急迫度上升（0.65 环境基线保证缺粮明显时胜过 Hold）。
            c.terms = weigh(0.0, deficit, 0.65, 0.5 * shortfall, weights);
            c.note = "粮食储备偏低：扩建 3x3 农场";
        }
        if (!snap.hasAvailableFarmSite) {
            c.note = "据点外围无合法 3x3 农场地";
        } else if (totalFarms >= maxFarmsCap) {
            c.note = "农场数已达工程防 OOM 上限";
        } else if (unfinishedFarms >= 2) {
            c.note = "同时在途未完工农场已达 2 座";
        }
        candidates.push_back(c);
    }
    // 3) RecruitBuilder：有未完工农场（Planned/施工）且没有工匠；可行时得分最高 4.0。
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::RecruitBuilder;
        c.feasible = canRecruit && snap.builderCount == 0 && unfinishedFarms > 0;
        c.terms = weigh(1.0, 1.0, 1.0, 1.0, weights);
        c.note = !hasSpawnCapacity ? "据点内无空闲出生格或已达人口工程上限"
                  : !affordable   ? "粮食不足，买不起招募口粮"
                  : snap.builderCount > 0 ? "已有工匠在编"
                  : unfinishedFarms <= 0 ? "当前没有待建/施工中农场"
                                          : "有农场待建却无工匠：优先招募工匠";
        candidates.push_back(c);
    }
    // 4) RecruitFarmer：严格 1 农民 : 1 农场（farmerCount < totalFarms）；有空缺时得分恒高于 Hold。
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::RecruitFarmer;
        c.feasible = canRecruit && snap.farmerCount < totalFarms;
        // self=1.0 空缺基线 + 0.4*deficit + env=0.05 农场岗位 + 0.3*急迫度。
        c.terms = weigh(1.0, 0.4 * deficit, 0.05, 0.3 * shortfall, weights);
        c.note = !hasSpawnCapacity ? "据点内无空闲出生格或已达人口工程上限"
                  : !affordable   ? "粮食不足，买不起招募口粮"
                  : snap.farmerCount >= totalFarms ? "农场岗位已满（1 农民对 1 农场）"
                                                   : "有农场缺农民：优先招募农民";
        candidates.push_back(c);
    }
    // 5) RecruitHunter：可行只受出生格/工程人口上限/买得起约束，无任何人为上限惩罚；
    //    得分 = deficit + deficit^3 严格随即时粮食缺口上升。
    {
        KingdomCandidate c;
        c.action = KingdomActionKind::RecruitHunter;
        c.feasible = canRecruit;
        c.terms = weigh(deficit, 0.0, 0.0, shortfall, weights);
        c.note = !hasSpawnCapacity ? "据点内无空闲出生格或已达人口工程上限"
                  : !affordable   ? "粮食不足，买不起招募口粮"
                                  : "缺口紧迫/无农场空缺：招募猎人补肉";
        candidates.push_back(c);
    }
    return candidates;
}

KingdomActionKind Kingdom::decideEconomy(std::uint64_t tick, const KingdomEconomySnapshot& snap,
                                          const KingdomConfig& kcfg, const ResidentConfig& rcfg,
                                          const BuildingConfig& /*bcfg*/) {
    if (!kcfg.autonomousEconomy) return KingdomActionKind::Hold;
    if (decisionCooldown_ > 0) {
        --decisionCooldown_;
        return KingdomActionKind::Hold;
    }
    decisionCooldown_ = std::max(1, kcfg.kingdomDecisionIntervalTicks);
    ++economyDecisionCount_;

    const BoundaryReachMetrics boundary =
        computeBoundaryMetrics(snap.mapWidth, snap.mapHeight, rcfg, kcfg);
    const double reward = computeKingdomReward(snap, boundary, rcfg);
    const std::vector<KingdomCandidate> candidates = economyCandidates(snap, reward, kcfg, rcfg);
    std::vector<double> scores;
    scores.reserve(candidates.size());
    for (const KingdomCandidate& c : candidates) scores.push_back(c.total());
    const std::vector<Ranked> ranked = rankTop(scores, scores.size());

    // Top-3 账本：与个体层同一 rankTop 机制（降序、同分按候选序号稳定）。
    std::vector<KingdomCandidate> top;
    top.reserve(3);
    for (std::size_t i = 0; i < ranked.size() && i < 3; ++i) {
        top.push_back(candidates[ranked[i].index]);
    }

    // 当前基准固定为 Hold（恒可行）；挑战者必须通过 decision.h 的 shouldSwitch 余量。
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
    const char* reason = "保持现状：纯奖励充足";
    if (best != nullptr && best->action != KingdomActionKind::Hold) {
        if (shouldSwitch(holdScore, best->total(), kcfg.kingdomSwitchMargin)) {
            chosen = best->action;
            switch (chosen) {
                case KingdomActionKind::PlanFarm: reason = "奖励不足：自主立项 3x3 农场"; break;
                case KingdomActionKind::RecruitBuilder:
                    reason = "有农场待建却无工匠：自主招募工匠";
                    break;
                case KingdomActionKind::RecruitFarmer:
                    reason = "有农场缺农民：自主招募农民";
                    break;
                case KingdomActionKind::RecruitHunter:
                    reason = "粮食缺口紧迫：自主招募猎人";
                    break;
                case KingdomActionKind::Hold: break;
            }
            if (chosen == KingdomActionKind::PlanFarm) {
                ++economyPlanCount_;
            } else {
                ++economyRecruitCount_;
            }
        } else {
            reason = "挑战者优势不足切换余量：保持现状";
        }
    }

    KingdomDecisionRecord record;
    record.tick = tick;
    record.chosen = chosen;
    record.rewardScore = reward;
    record.boundary = boundary;
    record.reason = reason;
    record.top = std::move(top);
    lastEconomyDecision_ = std::move(record);
    return chosen;
}

void Kingdom::refreshWoodPressure(int currentWood, int plannedWoodNeeded,
                                  const KingdomConfig& kcfg) {
    refreshBatchSizes(kcfg);
    const int pressureMax = std::max(0, kcfg.pressureMax);
    const long long autoDeficit =
        std::max(0LL, static_cast<long long>(plannedWoodNeeded) - std::max(0, currentWood));
    const int batch = plans_[slotOf(CarryResource::Wood)].batchSize;
    autoWoodPressure_ = computePressure(autoDeficit, batch, pressureMax);
    demand_.woodPressure = static_cast<int>(std::clamp<long long>(
        static_cast<long long>(manualWoodPressure_) + autoWoodPressure_, 0, pressureMax));
}

void Kingdom::refreshBuildAndFarmPressure(bool hasUnderConstruction, bool hasFarmWork,
                                          int hungerPressure) {
    const int pressureMax = std::max(0, pressureMax_);
    demand_.buildPressure = hasUnderConstruction ? pressureMax : 0;
    if (hasFarmWork) {
        // 规格公式：max(hungerPressure, 50) —— 不因 pressureMax 配置偏小而压低农活基线。
        demand_.farmPressure = std::max(hungerPressure, farmPressureFloor_);
    } else {
        demand_.farmPressure = 0;
    }
}

int Kingdom::reportedHungryCount(const KingdomConfig& kcfg) const {
    int count = 0;
    for (const auto& entry : lastReports_) {
        if (entry.second.satiety <= kcfg.hungerReportThreshold) ++count;
    }
    return count;
}

int Kingdom::reportedWeakenedCount() const {
    int count = 0;
    for (const auto& entry : lastReports_) {
        if (entry.second.isWeakened()) ++count;
    }
    return count;
}

int Kingdom::reportedStarvingCount() const {
    int count = 0;
    for (const auto& entry : lastReports_) {
        if (entry.second.isStarving()) ++count;
    }
    return count;
}

const ResidentStatusReport* Kingdom::lastReportOf(std::uint64_t residentId) const {
    const auto it = lastReports_.find(residentId);
    if (it == lastReports_.end()) return nullptr;
    return &it->second;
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
    // v4：停的只是“手动催单”。手动肉压清零后，仍按真实据点上报的饥饿肉压重算叠加值；
    // lastReports_ 与 hungerMeatPressure_ 绝不被 stopAll 抹掉。
    // Round 2：手动木压清零后仍保留 autoWoodPressure_（建筑规划产生的自动催木不会被停工取消）。
    manualWoodPressure_ = 0;
    manualMeatPressure_ = 0;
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
    fp.mix(demand_.woodPressure);
    fp.mix(demand_.meatPressure);
    fp.mix(demand_.ironPressure);
    // Round 2：建筑/农耕两路压力、木压两路、配置镜像全部进指纹。
    fp.mix(demand_.buildPressure);
    fp.mix(demand_.farmPressure);
    fp.mix(manualWoodPressure_);
    fp.mix(autoWoodPressure_);
    fp.mix(pressureMax_);
    fp.mix(farmPressureFloor_);
    // Round 3：自主经济全部行为状态（决策冷却/历史计数）进指纹；决策账本仅观测不进指纹。
    fp.mix(decisionCooldown_);
    fp.mix(economyDecisionCount_);
    fp.mix(economyPlanCount_);
    fp.mix(economyRecruitCount_);

    // v4：两路肉压与每一条上行上报的每个字段都进指纹（std::map 按 residentId 升序，确定性）。
    fp.mix(manualMeatPressure_);
    fp.mix(hungerMeatPressure_);
    fp.mix(static_cast<std::uint64_t>(lastReports_.size()));
    for (const auto& entry : lastReports_) {
        const ResidentStatusReport& report = entry.second;
        fp.mix(report.residentId);
        fp.mix(report.satiety);
        fp.mix(report.maxSatiety);
        fp.mix(report.hp);
        fp.mix(report.maxHp);
        fp.mix(static_cast<int>(report.condition));
        fp.mix(report.meatSatietyRestore);
    }
}

}  // namespace tk
