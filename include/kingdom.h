// ============================================================================
// kingdom.h —— 王国层（v5 三层压缩架构：消费 O(1) 三群体摘要 + 6 路压力 + 装备消耗配装）
// ----------------------------------------------------------------------------
// 依赖铁律：绝不 include resident.h / building.h，也不持有任何按 residentId 索引的个体表。
// 上行输入严格限定为三份 O(1) 定长 GroupSummary 与 WorldEconomyFacts；
// 下行输出为 6 路压力 KingdomDirective 与单条结构动作 KingdomActionKind。
// ============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "config.h"
#include "contract.h"
#include "kingdom_base.h"
#include "pressure.h"

namespace tk {

// 查询指定分配/转职动作的一次性装备消耗（木 + 铁）；非配装/撤回动作返回 {0, 0}。
[[nodiscard]] EquipmentCost professionEquipCost(KingdomActionKind action,
                                                const ProfessionCostConfig& costs);

// v6 Round 5：近期造物战斗受损/被毁记录（只保留 tick/damageHp/destroyed 三个标量）。
// 由内核 ⑥ 在怪物对造物造成真实伤害（damageDealt > 0 或 destroyed）时权威落盘；
// 决定 recentBuildingDamageHp()/recentBuildingsDestroyed() 与 defensePressure，必须进指纹。
struct BuildingCombatLoss {
    std::uint64_t tick = 0;
    int damageHp = 0;
    bool destroyed = false;
};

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
                             const ResidentConfig& rcfg);

    // 木压 = manualWood + autoWood（plannedWoodNeeded + 受阻配装需木）。
    // 调用方须把待建农场意向与待建树场意向的木料需求一并加入 plannedWoodNeeded
    // （pendingFarmWoodRequired + pendingTreeFarmWoodRequired）。
    void refreshWoodPressure(int currentWood, int plannedWoodNeeded, const KingdomConfig& kcfg);

    // 铁压 = manualIron + autoIron（plannedIronNeeded + 受阻配装需铁）。
    // 调用方须把待建农场意向的铁料需求一并加入 plannedIronNeeded（pendingFarmIronRequired）。
    void refreshIronPressure(int currentIron, int plannedIronNeeded, const KingdomConfig& kcfg);

    // 建造/农耕压力（v6 Round 5 起不再改写 defensePressure —— 它只由 refreshDefensePressure 负责）。
    // v6 Round 3：maxBuildingDamageRatio > 0 时，任何受损（即使仅 1 HP）都产生 >=1 的修复建造压，
    // 随受损度线性（ceil）拉满到 pressureMax；与在建工地满压取 max。默认 0.0 兼容旧调用。
    void refreshBuildAndFarmPressure(bool hasUnderConstruction, bool hasFarmWork, int foodPressure,
                                     double maxBuildingDamageRatio = 0.0);

    // ---- v6 Round 5：王国战损窗口 + 防御压力（§6.1/§6.2）----
    // 内核 ⑥ 权威登记：怪物对造物造成真实伤害（damageHp > 0 或 destroyed）时追加一条确定性记录。
    // 非法调用（damageHp <= 0 && !destroyed）直接忽略，不产生幽灵战损。
    void recordBuildingCombatLoss(std::uint64_t tick, int damageHp, bool destroyed);

    // 窗口裁剪：移除 currentTick > rec.tick && (currentTick - rec.tick) > windowTicks 的过期记录。
    void pruneCombatLosses(std::uint64_t currentTick, int windowTicks);

    // 只读查询：当前窗口内造物累计承受的战斗伤害 HP 与被怪物摧毁的造物数（均 O(1) 维护）。
    [[nodiscard]] int recentBuildingDamageHp() const { return recentBuildingDamageHp_; }
    [[nodiscard]] int recentBuildingsDestroyed() const { return recentBuildingsDestroyed_; }
    [[nodiscard]] const std::vector<BuildingCombatLoss>& buildingCombatLosses() const {
        return buildingCombatLosses_;
    }

    // 防御压力唯一权威刷新：只消费 O(1) 三群体摘要的 recentCombatDeaths 与本层近期造物战损窗口。
    // 严禁把 recentStarveDeaths / recentHomelessDeaths 计入：饿死/无房死绝不触发征兵。
    //   combatDeathPts = 三群体近期战斗阵亡总数 * defenseCombatDeathWeight
    //   destroyedPts   = 近期被毁造物数 * defenseBuildingDestroyedWeight
    //   damagePts      = 近期受损 HP > 0 时 max(1, ceil(HP / defenseBuildingDamageHpScale))
    //   defensePressure = clamp(combatDeathPts + destroyedPts + damagePts, 0, pressureMax)
    void refreshDefensePressure(const ThreeGroupSummaries& summaries, const KingdomConfig& kcfg);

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

    // ---- 只读观测：三压力来源拆分（合计恒等于对应总压；不参与决策/不进指纹）----
    [[nodiscard]] const PressureSources& pressureSources() const { return pressureSources_; }

    // ---- 待建农场意向：同时产生合法的木料与铁料需求并预留选址，真正扣料开工时才生成农场实体 ----
    // 不计入 BuildingField 的 规/施/完，不生成建筑实体；为 0 时开局没有任何农场计划。
    [[nodiscard]] int pendingFarmPlans() const {
        return static_cast<int>(pendingFarmSites_.size());
    }
    [[nodiscard]] const std::vector<Vec2>& pendingFarmSites() const { return pendingFarmSites_; }
    [[nodiscard]] int pendingFarmWoodRequired(const BuildingConfig& bcfg) const {
        return pendingFarmPlans() * std::max(0, bcfg.farmWoodCost);
    }
    [[nodiscard]] int pendingFarmIronRequired(const BuildingConfig& bcfg) const {
        return pendingFarmPlans() * std::max(0, bcfg.farmIronCost);
    }
    // 王国层立项：登记一条意向及其预留 origin（由经济决策/手动按键4在找到未预留合法选址后调用）。
    void addPendingFarmPlan(const Vec2& reservedOrigin) {
        pendingFarmSites_.push_back(reservedOrigin);
    }
    // ⑥-1b 真正备齐木料与铁料、按预留选址生成农场实体并开工时消费最早一条意向；无意向返回 false。
    bool consumePendingFarmPlan() {
        if (pendingFarmSites_.empty()) return false;
        pendingFarmSites_.erase(pendingFarmSites_.begin());
        return true;
    }

    // ---- 待建树场意向（v6 Round 2）：与农场意向并列且独立统计 ----
    // TreeFarm 2x3、造价 20 木（0 铁）；只产生木压、不产生铁压，不计入农场 totalFarms/maxFarmsCap。
    // 同样不生成建筑实体，真正备齐 20 木时才在 ⑥-1b 原子扣木、按预留选址生成并开工。
    [[nodiscard]] int pendingTreeFarmPlans() const {
        return static_cast<int>(pendingTreeFarmSites_.size());
    }
    [[nodiscard]] const std::vector<Vec2>& pendingTreeFarmSites() const {
        return pendingTreeFarmSites_;
    }
    [[nodiscard]] int pendingTreeFarmWoodRequired(const BuildingConfig& bcfg) const {
        return pendingTreeFarmPlans() * std::max(0, bcfg.treeFarmWoodCost);
    }
    // 王国层/手动按键5 立项：登记一条树场意向及其预留 origin（2x3 矩形）。
    void addPendingTreeFarmPlan(const Vec2& reservedOrigin) {
        pendingTreeFarmSites_.push_back(reservedOrigin);
    }
    // ⑥-1b 真正备齐 20 木、按预留选址生成 TreeFarm 并开工时消费最早一条意向。
    bool consumePendingTreeFarmPlan() {
        if (pendingTreeFarmSites_.empty()) return false;
        pendingTreeFarmSites_.erase(pendingTreeFarmSites_.begin());
        return true;
    }

    // ---- v5 Step 2 基因式宏观状态奖励函数 R in [0, 1]（彻底移除边界往返指标）----
    // R = clamp01((N - N_dying) / N_max)，上限 1.0 对应 400 存活且无正在掉血者（王国胜利）。
    [[nodiscard]] double computeKingdomReward(const WorldEconomyFacts& facts) const;

    // 固定周期外生人口增长时钟：!autonomousEconomy 返回 false 且不改状态；
    // 否则每 tick 递减倒计时，归零时重装 populationGrowthIntervalTicks 并返回 true（挨饿照涨）。
    bool tickPopulationGrowth(const KingdomConfig& kcfg);

    // 生成 9 个王国候选动作，按 4 类尺度无关瓶颈与 KingdomWeights 打分（Hold = 1 - B_max）；
    // 买不起装备的候选 feasible=false 且 total()=0，并把受阻木/铁需求写入 outBlockedWood / outBlockedIron。
    [[nodiscard]] std::vector<KingdomCandidate> economyCandidates(
        const WorldEconomyFacts& facts, const KingdomConfig& kcfg,
        const ResidentConfig& rcfg, const BuildingConfig& bcfg,
        int* outBlockedWood = nullptr, int* outBlockedIron = nullptr) const;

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
    void rebuildWoodSources();
    void rebuildFoodSources();
    void rebuildIronSources();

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

    // ---- 只读来源拆分（观测缓存；由总压同源输入派生，不参与行为/不进指纹）----
    PressureSources pressureSources_{};
    int woodAutoBuildPart_ = 0;   // 自动木压原始点中归「建造」的份额
    int woodAutoProfPart_ = 0;    // 自动木压原始点中归「职业」的份额
    int ironAutoBuildPart_ = 0;   // 自动铁压原始点中归「建造」的份额
    int ironAutoProfPart_ = 0;    // 自动铁压原始点中归「职业」的份额
    int foodAutoHungerPart_ = 0;  // 自动食物压原始点中归「饥饿」的份额（含应急）
    int foodAutoTurnoverPart_ = 0;  // 自动食物压原始点中归「周转」的份额

    // ---- 待建农场意向（行为状态：预留选址、产生木压/铁压与后续实体，必须进指纹）----
    std::vector<Vec2> pendingFarmSites_;
    // ---- 待建树场意向（行为状态：预留 2x3 选址、产生木压与后续实体，必须进指纹）----
    std::vector<Vec2> pendingTreeFarmSites_;

    // ---- v6 Round 5：近期造物战斗受损/被毁窗口（行为状态，全部进指纹）----
    std::vector<BuildingCombatLoss> buildingCombatLosses_;
    int recentBuildingDamageHp_ = 0;    // 窗口内累计实际受损 HP（O(1) 增量维护）
    int recentBuildingsDestroyed_ = 0;  // 窗口内被毁造物数（O(1) 增量维护）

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
