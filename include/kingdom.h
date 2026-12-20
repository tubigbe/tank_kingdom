// ============================================================================
// kingdom.h —— 王国层（v5 三层压缩架构：消费 O(1) 三群体摘要 + 6 路压力 + 装备消耗配装）
// ----------------------------------------------------------------------------
// 依赖铁律：绝不 include resident.h / building.h，也不持有任何按 residentId 索引的个体表。
// 上行输入严格限定为三份 O(1) 定长 GroupSummary 与 WorldEconomyFacts；
// 下行输出为 6 路压力 KingdomDirective 与单条结构动作 KingdomActionKind。
// ============================================================================
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "config.h"
#include "contract.h"
#include "kingdom_base.h"

namespace tk {

// 查询指定分配/转职动作的一次性装备消耗（木 + 铁）；非配装/撤回动作返回 {0, 0}。
[[nodiscard]] EquipmentCost professionEquipCost(KingdomActionKind action,
                                                const ProfessionCostConfig& costs);

class Kingdom {
public:
    // 一局开始：三套目标清零，批大小取配置，据点 center=baseCenter, level=1, width/height=cfg.base*。
    void reset(const Vec2& baseCenter, const KingdomConfig& cfg);

    // 玩家按 1/2/3：对应目标 = max(旧目标, 当前库存) + 该资源一批；重算对应压力。
    void requestWoodBatch(int currentWood, const KingdomConfig& cfg);
    void requestMeatBatch(int currentMeat, const KingdomConfig& cfg);
    void requestIronBatch(int currentIron, const KingdomConfig& cfg);

    // 玩家按 0 / S：三项目标全部降为当前库存并重算三路手动压力（保留自动木压/饥饿粮压/自动铁压）。
    void stopAll(int currentWood, int currentMeat, int currentIron, const KingdomConfig& cfg);

    // ⑥ 结算：对应资源已入库后调用；只按该资源最新库存重算其手动压力并与自动路叠加。
    void onDelivered(CarryResource resource, int currentStock, const KingdomConfig& cfg);

    // ---- 6 路压力刷新（全部只消费 O(1) 三群体摘要，不触碰任何个体明细）----
    void refreshFoodPressure(int currentMeat, int currentWheat,
                             const CivilianGroupSummary& civilians,
                             const WorkerGroupSummary& workers,
                             const SoldierGroupSummary& soldiers,
                             const KingdomConfig& kcfg,
                             const ResidentConfig& rcfg,
                             int mapWidth = 50, int mapHeight = 50);

    // 木压 = manualWood + autoWood（计划建筑需木 + 受阻配装需木）。
    void refreshWoodPressure(int currentWood, int plannedWoodNeeded, const KingdomConfig& kcfg);

    // 铁压 = manualIron + autoIron（计划住房需铁 + 受阻配装需铁）。
    void refreshIronPressure(int currentIron, int plannedIronNeeded, const KingdomConfig& kcfg);

    // 建造/农耕压力（defensePressure 现阶段恒 0）。
    void refreshBuildAndFarmPressure(bool hasUnderConstruction, bool hasFarmWork, int foodPressure);

    void clearBlockedEquipNeeds() {
        blockedEquipWoodNeed_ = 0;
        blockedEquipIronNeed_ = 0;
    }

    int manualFoodPressure() const { return manualFoodPressure_; }
    int hungerFoodPressure() const { return hungerFoodPressure_; }
    int manualWoodPressure() const { return manualWoodPressure_; }
    int autoWoodPressure() const { return autoWoodPressure_; }
    int manualIronPressure() const { return manualIronPressure_; }
    int autoIronPressure() const { return autoIronPressure_; }
    int blockedEquipWoodNeed() const { return blockedEquipWoodNeed_; }
    int blockedEquipIronNeed() const { return blockedEquipIronNeed_; }

    // ---- Step 1 过渡保留的边界指标与奖励（Step 2 将替换为基因式人口最大化奖励）----
    [[nodiscard]] BoundaryReachMetrics computeBoundaryMetrics(int mapW, int mapH,
                                                               const ResidentConfig& rcfg,
                                                               const KingdomConfig& kcfg) const;
    [[nodiscard]] double computeKingdomReward(const WorldEconomyFacts& facts,
                                              const BoundaryReachMetrics& boundary,
                                              const ResidentConfig& rcfg) const;

    // 固定周期外生人口增长时钟：!autonomousEconomy 返回 false 且不改状态；
    // 否则每 tick 递减倒计时，归零时重装 populationGrowthIntervalTicks 并返回 true（挨饿照涨）。
    bool tickPopulationGrowth(const KingdomConfig& kcfg);

    // 生成 9 个王国候选动作，复用 tk::weigh 打分；买不起装备的候选 feasible=false 且 total()=0，
    // 并把受阻装备所需的木/铁写入 outBlockedWood / outBlockedIron 供自动催料。
    [[nodiscard]] std::vector<KingdomCandidate> economyCandidates(
        const WorldEconomyFacts& facts, double rewardScore, const KingdomConfig& kcfg,
        const ResidentConfig& rcfg, int* outBlockedWood = nullptr,
        int* outBlockedIron = nullptr) const;

    // 自主经济决策：!autonomousEconomy 直接 Hold 且不消耗冷却/不改状态；
    // 冷却>0 递减并 Hold；冷却=0 时完整打分 rankTop Top-3，同步刷新受阻装备木/铁需求，
    // 对 Hold 基准用 kingdomSwitchMargin 迟滞判定，记录 lastEconomyDecision_（观测不进指纹）。
    KingdomActionKind decideEconomy(std::uint64_t tick, const WorldEconomyFacts& facts,
                                    const KingdomConfig& kcfg, const ResidentConfig& rcfg,
                                    const BuildingConfig& bcfg);

    [[nodiscard]] const std::optional<KingdomDecisionRecord>& lastEconomyDecision() const {
        return lastEconomyDecision_;
    }
    [[nodiscard]] int decisionCooldown() const { return decisionCooldown_; }
    [[nodiscard]] int populationGrowthCountdown() const { return populationGrowthCountdown_; }
    [[nodiscard]] int populationGrowthCount() const { return populationGrowthCount_; }
    [[nodiscard]] int economyDecisionCount() const { return economyDecisionCount_; }
    [[nodiscard]] int economyPlanCount() const { return economyPlanCount_; }
    [[nodiscard]] int economyReassignCount() const { return economyReassignCount_; }

    const KingdomDirective& directive() const { return directive_; }

    int targetWood() const { return target(CarryResource::Wood); }
    int targetMeat() const { return target(CarryResource::Meat); }
    int targetIron() const { return target(CarryResource::Iron); }
    int target(CarryResource resource) const;

    int batchSize(CarryResource resource) const;
    int deficit(CarryResource resource, int currentStock) const;

    const KingdomBase& base() const { return base_; }
    std::uint64_t manualInjections() const { return injections_; }

    // 全部行为状态进指纹；群体上报缓存已迁入 KingdomGroup::mixInto()，王国层不再持有个体表。
    void mixInto(Fingerprint& fp) const;

private:
    struct TargetPlan {
        int target = 0;
        int batchSize = 1;
    };
    static std::size_t slotOf(CarryResource resource);
    void refreshBatchSizes(const KingdomConfig& cfg);
    void requestBatch(CarryResource resource, int currentStock, const KingdomConfig& cfg);
    void recalcPressure(CarryResource resource, int currentStock, const KingdomConfig& cfg);

    KingdomDirective directive_{};
    std::array<TargetPlan, 3> plans_{};  // Wood, Meat, Iron
    KingdomBase base_{};
    std::uint64_t injections_ = 0;

    // ---- 压力与受阻配装行为状态（全部进指纹）----
    int pressureMax_ = 100;
    int farmPressureFloor_ = 50;
    int manualWoodPressure_ = 0;
    int autoWoodPressure_ = 0;
    int manualFoodPressure_ = 0;
    int hungerFoodPressure_ = 0;
    int manualIronPressure_ = 0;
    int autoIronPressure_ = 0;
    int blockedEquipWoodNeed_ = 0;
    int blockedEquipIronNeed_ = 0;

    // ---- 自主演化经济行为状态（全部进指纹）----
    int decisionCooldown_ = 0;
    int populationGrowthCountdown_ = 0;
    int populationGrowthCount_ = 0;
    int economyDecisionCount_ = 0;
    int economyPlanCount_ = 0;
    int economyReassignCount_ = 0;
    std::optional<KingdomDecisionRecord> lastEconomyDecision_;

    friend struct KingdomFingerprintProbe;
};

}  // namespace tk
