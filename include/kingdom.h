// ============================================================================
// kingdom.h —— 王国层：三类资源目标/缺口压力 + 10x10 据点 + 自主饥饿肉压 + Round 2 建筑/农场/统一粮食压力
// ----------------------------------------------------------------------------
// Kingdom 对木/肉/铁分别维护一套 {target, batchSize}：
//   木：默认一批 5；肉：6；铁：9。全部 target/batchSize/压力进指纹。
// 玩家按 1/2/3 分别催一批；按 0 或 S 全部停工（三项目标=当前库存，三压力归 0）。
// 压力 = clamp(缺口 * 100 / batchSize, 0, pressureMax)；
// 只有 ⑥ 结算收到对应资源真实交货入库后才重算对应压力；野外砍/猎/挖阶段不动。
//
// 【一个事实一个权威副本】库存只存在内核 Game::wood/meat/iron；Kingdom 不私存库存，
// 每次由编排层传入当前库存，只记目标与压力。
//
// 【v4 上行饥饿肉压】Kingdom 只保存“居民在据点内亲口上报”的最后一份状态
// （lastReports_，按 residentId 覆盖）。refreshMeatPressure 时：
//   manualMeatPressure_ = clamp(floor(手动肉缺口*100/肉批次),0,pressureMax)
//   hungerMeatPressure_ = clamp(floor(自主缺口*100/肉批次),0,pressureMax)
//   自治缺口 = max(0, 所有饥饿上报估算的生肉块数 - max(0,当前肉库存))
//   任一上报 Weakened 或 Starving 且库存肉<=0 -> hungerMeatPressure_ = pressureMax（保底急救）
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

class Fingerprint;

class Kingdom {
public:
    // 一局开始：三套目标清零，批大小取配置，据点 center=baseCenter, level=1,
    // width/height=cfg.baseWidth/baseHeight（默认 10x10）。
    void reset(const Vec2& baseCenter, const KingdomConfig& cfg);

    // 玩家按 1/2/3：对应目标 = max(旧目标, 当前库存) + 该资源一批；重算对应压力。
    void requestWoodBatch(int currentWood, const KingdomConfig& cfg);
    void requestMeatBatch(int currentMeat, const KingdomConfig& cfg);
    void requestIronBatch(int currentIron, const KingdomConfig& cfg);

    // 玩家按 0 / S：三项目标全部降为当前库存，三压力全部重算（缺口 0 => 0）。
    void stopAll(int currentWood, int currentMeat, int currentIron, const KingdomConfig& cfg);

    // ⑥ 结算：对应资源已入库后调用；只按该资源最新库存重算其缺口比例压力。
    // 肉：重算 manualMeatPressure_ 并与当前 hungerMeatPressure_ 直接叠加。
    void onDelivered(CarryResource resource, int currentStock, const KingdomConfig& cfg);

    // ---- v4 上行上报与自主饥饿肉压 ----
    // 按 residentId 覆盖保存居民最后一次在据点内上报的状态（野外绝不上报）。
    void receiveReport(const ResidentStatusReport& report);

    // 用最新肉库存、手动肉目标与 lastReports_ 一起重算两路肉压并直接叠加。
    // Round 2 起是 refreshFoodPressure(currentMeat, 0, ...) 的兼容入口（小麦为 0 时逐位一致）。
    void refreshMeatPressure(int currentMeat, const KingdomConfig& kcfg, const ResidentConfig& rcfg);

    // ---- Round 2：统一粮食压力（肉 + 小麦）----
    // currentWheat == 0：与旧 refreshMeatPressure 逐位一致（含猎人 2x 上报块数估算与零库存急救）。
    // currentWheat > 0 ：把小麦按 wheatSatietyRestore 折算成饱食度，从所有上报饥饿居民的总缺口
    //   饱食度 needSatiety 中扣除 currentMeat*meatSatietyRestore + currentWheat*wheatSatietyRestore，
    //   剩余饱食度向上取整换算为肉块缺口 -> hungerMeatPressure_；只有肉与小 wheat 库存都为 0
    //   且有人上报 Weakened/Starving 时才拉满急救。最后重算手动肉压并与饥饿一路叠加。
    // Round 3：kcfg.autonomousEconomy == true 时，粮食需求总量 = 所有上报饥饿缺口饱食度
    //   + 全员边界往返储备目标 expeditionTarget = max(1,totalResidents)*boundarySatietyRequired；
    //   库存等效饱食池抵扣后剩余缺口折算肉块并生成 hungerMeatPressure_。
    //   mapWidth/mapHeight/totalResidents 仅自治分支使用；默认 50/50/上报人数，旧 4 参调用不变。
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
    // lastReports_ 全部字段。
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
