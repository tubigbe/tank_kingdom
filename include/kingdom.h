// ============================================================================
// kingdom.h —— 王国层：资源目标/缺口压力 + 默认 10x10 据点 + 饥饿肉压 + Round 2 建筑/农场/统一粮食压力
//                + Round 3 边界物理/自主经济（外生增口/纯饱食边界奖励/新增人口动态转职）
// ----------------------------------------------------------------------------
// Kingdom 对木/肉/铁分别维护一套 {target, batchSize}：
//   木：默认一批 5；肉：6；铁：9。全部 target/batchSize/压力进指纹。
// 玩家按 1/2/3 分别催一批；按 0 或 S 全部停工（三项目标降为当前库存 -> 手动压力清零；
// 自动木压 autoWoodPressure_ 与饥饿/粮食压力 hungerMeatPressure_ 仍然保留并继续叠加）。
// 压力 = clamp(缺口 * 100 / batchSize, 0, pressureMax)；
// 只有 ⑥ 结算收到对应资源真实交货入库后才重算对应压力；野外砍/猎/挖阶段不动。
//
// 【一个事实一个权威副本】库存只存在内核 Game::wood/meat/iron；Kingdom 不私存库存，
// 每次由编排层传入当前库存，只记目标与压力。
//
// 【v4 上行饥饿肉压】Kingdom 只保存“居民在据点内亲口上报”的最后一份状态
// （lastReports_，按 residentId 覆盖）。refreshFoodPressure 时：
//   manualMeatPressure_ = clamp(floor(手动肉缺口*100/肉批次),0,pressureMax)
//   hungerMeatPressure_ = clamp(floor(自主缺口*100/肉批次),0,pressureMax)
//   非自治且小麦<=0（旧肉压公式）：自治缺口 = max(0, 所有饥饿上报估算的生肉块数 - max(0,当前肉库存))
//   小麦>0 或自治模式：按肉+小麦等效饱食池抵扣饥饿缺口（自治另加边界储备目标）折算肉块缺口
//   任一上报 Weakened 或 Starving 且肉与小麦库存都为 0 -> hungerMeatPressure_ = pressureMax（保底急救）
//   demand_.meatPressure = clamp(manualMeatPressure_ + hungerMeatPressure_,0,pressureMax)
// 直接叠加、不互相覆盖；stopAll 只清手动目标/手动肉压，保留真实上报算出的饥饿肉压。
// ============================================================================
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "config.h"
#include "contract.h"
#include "kingdom_base.h"

namespace tk {

class Kingdom {
public:
    // 一局开始：三套目标清零，批大小取配置，据点 center=baseCenter, level=1,
    // width/height=cfg.baseWidth/baseHeight（默认 10x10）。
    void reset(const Vec2& baseCenter, const KingdomConfig& cfg);

    // 玩家按 1/2/3：对应目标 = max(旧目标, 当前库存) + 该资源一批；重算对应压力。
    void requestWoodBatch(int currentWood, const KingdomConfig& cfg);
    void requestMeatBatch(int currentMeat, const KingdomConfig& cfg);
    void requestIronBatch(int currentIron, const KingdomConfig& cfg);

    // 玩家按 0 / S：三项目标全部降为当前库存并重算三路压力（手动木/肉压=0，自动木压与饥饿肉压保留并叠加，铁压=0）。
    void stopAll(int currentWood, int currentMeat, int currentIron, const KingdomConfig& cfg);

    // ⑥ 结算：对应资源已入库后调用；只按该资源最新库存重算其缺口比例压力。
    // 肉：重算 manualMeatPressure_ 并与当前 hungerMeatPressure_ 直接叠加。
    void onDelivered(CarryResource resource, int currentStock, const KingdomConfig& cfg);

    // ---- v4 上行上报与自主饥饿肉压 ----
    // 按 residentId 覆盖保存居民最后一次在据点内上报的状态（野外绝不上报）。
    void receiveReport(const ResidentStatusReport& report);

    // ---- Round 2：统一粮食压力（肉 + 小麦）----
    // 用最新肉/小麦库存、手动肉目标与 lastReports_ 重算统一粮食压力，再重算手动肉压并叠加。
    // 非自治且 currentWheat <= 0：走旧肉压公式，与历史 refreshMeatPressure 口径逐位一致
    //   （含猎人 2x 上报块数估算与零库存急救）；此时 mapWidth/mapHeight/totalResidents 不参与计算。
    // 小麦 > 0 或 kcfg.autonomousEconomy == true：唯一统一饱食度预算分支——
    //   需求 = 所有上报饥饿缺口饱食度（补到 hungerTargetSatiety，至少 1 点）
    //        + 自治时的全员边界往返储备目标 expeditionTarget =
    //          max(1,totalResidents)*boundarySatietyRequired（totalResidents<=0 时退回 max(1,上报人数)）；
    //   库存等效饱食池 = max(0,currentMeat)*meatSatietyRestore + max(0,currentWheat)*wheatSatietyRestore；
    //   剩余缺口向上取整换算为肉块缺口 -> hungerMeatPressure_。
    //   只有肉与小麦库存都为 0 且有人上报 Weakened/Starving 时才拉满急救。
    // mapWidth/mapHeight/totalResidents 仅自治分支使用；默认 50/50/0（以 max(1,上报人数) 兜底）。
    void refreshFoodPressure(int currentMeat, int currentWheat, const KingdomConfig& kcfg,
                             const ResidentConfig& rcfg, int mapWidth = 50, int mapHeight = 50,
                             int totalResidents = 0);

    // ---- Round 2：建筑自动催木（手动木压 + 计划建筑缺口自动木压，两路直接叠加）----
    // autoDeficit = max(0, plannedWoodNeeded - max(0,currentWood));
    // autoWoodPressure_ = clamp(floor(autoDeficit*100 / max(1,woodBatchSize)),0,pressureMax);
    // demand_.woodPressure = clamp(manualWoodPressure_ + autoWoodPressure_,0,max(0,pressureMax))。
    // plannedWoodNeeded==0 时 autoWoodPressure_=0，与旧行为完全一致。
    void refreshWoodPressure(int currentWood, int plannedWoodNeeded, const KingdomConfig& kcfg);

    // ---- Round 2：建筑/农耕群体压力（只读外部传入的两个事实，不反向依赖居民/建筑头）----
    // buildPressure = hasUnderConstruction ? pressureMax : 0；
    // farmPressure  = hasFarmWork ? max(hungerPressure, farmPressureFloor) : 0。
    void refreshBuildAndFarmPressure(bool hasUnderConstruction, bool hasFarmWork, int hungerPressure);

    int manualMeatPressure() const { return manualMeatPressure_; }
    int hungerMeatPressure() const { return hungerMeatPressure_; }
    int manualWoodPressure() const { return manualWoodPressure_; }
    int autoWoodPressure() const { return autoWoodPressure_; }

    // ---- 自主演化经济（外生固定周期人口增长 + 纯饱食/边界储备奖励建农场 + 新增人口动态转职）----
    // 尺度无关边界物理：四内角到据点矩形的最短曼哈顿距离最大值 R_map；满饱食油箱扣除
    // 参照作业读条 minerMineTicks 后按往返间隔与绕行系数折算 R_tank；R_target=min。
    [[nodiscard]] BoundaryReachMetrics computeBoundaryMetrics(int mapW, int mapH,
                                                               const ResidentConfig& rcfg,
                                                               const KingdomConfig& kcfg) const;
    // 纯奖励 R_kingdom ∈ [0,1]：0.5*居民平均饱食归一化 + 0.5*边界储备覆盖度；
    // 有上报 Starving 时乘 (0.5+0.5*starveFactor)=0.5。严格零闲置/过建/建筑数量惩罚。
    [[nodiscard]] double computeKingdomReward(const KingdomEconomySnapshot& snap,
                                              const BoundaryReachMetrics& boundary,
                                              const ResidentConfig& rcfg) const;
    // 固定周期外生人口增长时钟：!autonomousEconomy 返回 false 且不改状态；
    // 否则每 tick 递减倒计时，归零时重装 populationGrowthIntervalTicks 并返回 true（挨饿照涨）。
    bool tickPopulationGrowth(const KingdomConfig& kcfg);
    // 为新出生人口决定初始职业（永远返回 AssignFarmer/AssignBuilder/AssignWoodcutter/AssignMiner 之一，绝不分配猎人）。
    [[nodiscard]] KingdomActionKind chooseRoleForNewcomer(const KingdomEconomySnapshot& snap,
                                                          const KingdomConfig& kcfg,
                                                          const ResidentConfig& rcfg) const;
    // 生成 6 个动作候选（Hold/PlanFarm/AssignFarmer/AssignBuilder/AssignWoodcutter/AssignMiner），
    // 复用 tk::weigh 打分；不可行候选 feasible=false 且 total()=0。无任何猎人分配候选。
    [[nodiscard]] std::vector<KingdomCandidate> economyCandidates(
        const KingdomEconomySnapshot& snap, double rewardScore, const KingdomConfig& kcfg,
        const ResidentConfig& rcfg) const;
    // 自主经济决策：!autonomousEconomy 直接 Hold 且不消耗冷却/不改状态；
    // 冷却>0 递减并 Hold；冷却=0 时完整打分 rankTop Top-3，对 Hold 基准用
    // kingdomSwitchMargin 迟滞判定，重装冷却并记录 lastEconomyDecision_（观测，不进指纹）。
    KingdomActionKind decideEconomy(std::uint64_t tick, const KingdomEconomySnapshot& snap,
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

    int reportedHungryCount(const KingdomConfig& kcfg) const;  // satiety <= hungerReportThreshold
    int reportedWeakenedCount() const;                          // 上报 condition == Weakened（仅虚弱）
    int reportedStarvingCount() const;                          // 上报 condition == Starving（仅饥饿）
    const ResidentStatusReport* lastReportOf(std::uint64_t residentId) const;  // 无则 nullptr
    std::size_t reportCount() const { return lastReports_.size(); }

    const KingdomDemand& demand() const { return demand_; }

    int targetWood() const { return target(CarryResource::Wood); }
    int targetMeat() const { return target(CarryResource::Meat); }
    int targetIron() const { return target(CarryResource::Iron); }
    int target(CarryResource resource) const;

    int batchSize(CarryResource resource) const;
    int deficit(CarryResource resource, int currentStock) const;

    const KingdomBase& base() const { return base_; }
    std::uint64_t manualInjections() const { return injections_; }

    // 全部行为状态进指纹：据点几何、三套目标/批大小、五压力（木/肉/铁/建造/农耕）、
    // manualWoodPressure_、autoWoodPressure_、manualMeatPressure_、hungerMeatPressure_、
    // pressureMax_、farmPressureFloor_ 配置镜像、自主经济时钟/决策计数（decisionCooldown_、
    // populationGrowthCountdown_/Count_、economyDecisionCount_/PlanCount_/ReassignCount_）、
    // lastReports_ 全部字段。观测计数 injections_ 与决策账本 lastEconomyDecision_ 不进指纹。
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

    KingdomDemand demand_{};
    std::array<TargetPlan, 3> plans_{};  // Wood, Meat, Iron
    KingdomBase base_{};
    std::uint64_t injections_ = 0;

    // ---- v4：全部进指纹 ----
    std::map<std::uint64_t, ResidentStatusReport> lastReports_{};
    int pressureMax_ = 100;         // 最近一次 reset/refreshBatchSizes 的 pressureMax 配置镜像
    int farmPressureFloor_ = 50;    // farmPressure 基线（KingdomConfig::farmPressureFloor 镜像）
    int manualWoodPressure_ = 0;
    int autoWoodPressure_ = 0;
    int manualMeatPressure_ = 0;
    int hungerMeatPressure_ = 0;

    // ---- 自主演化经济行为状态（全部进指纹）----
    int decisionCooldown_ = 0;            // 两次完整经济决策间的冷却 tick
    int populationGrowthCountdown_ = 0;   // 距离下次固定周期自然增口的剩余 tick
    int populationGrowthCount_ = 0;       // 历史固定周期增口触发次数
    int economyDecisionCount_ = 0;        // 历史完整决策次数
    int economyPlanCount_ = 0;            // 历史自主立项农场的决策次数
    int economyReassignCount_ = 0;        // 历史自主动态转职的决策次数
    // 最近一次完整决策账本：仅渲染/观测/自检读取，不进指纹（同 Resident::lastDecision_）。
    std::optional<KingdomDecisionRecord> lastEconomyDecision_;

    // tools/verify.cpp 的“全字段指纹扰动”探针：仅测试可逐字段扰动私有成员，
    // 证明每个新状态位都真的进入 mixInto()；生产代码绝不使用。
    friend struct KingdomFingerprintProbe;
};

}  // namespace tk
