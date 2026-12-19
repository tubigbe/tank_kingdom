// ============================================================================
// kingdom.h —— 王国层：三类资源目标/缺口压力 + 10x10 据点 + 自主饥饿肉压（v4 Stage 1）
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
//   任一上报虚弱且库存肉<=0 -> hungerMeatPressure_ = pressureMax（保底急救）
//   demand_.meatPressure = clamp(manualMeatPressure_ + hungerMeatPressure_,0,pressureMax)
// 直接叠加、不互相覆盖；stopAll 只清手动目标/手动肉压，保留真实上报算出的饥饿肉压。
// ============================================================================
#pragma once

#include <array>
#include <cstdint>
#include <map>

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
    void refreshMeatPressure(int currentMeat, const KingdomConfig& kcfg, const ResidentConfig& rcfg);

    int manualMeatPressure() const { return manualMeatPressure_; }
    int hungerMeatPressure() const { return hungerMeatPressure_; }
    int reportedHungryCount(const KingdomConfig& kcfg) const;  // satiety <= hungerReportThreshold
    int reportedWeakenedCount() const;                          // 上报 weakened == true
    const ResidentStatusReport* lastReportOf(std::uint64_t residentId) const;  // 无则 nullptr
    std::size_t reportCount() const { return lastReports_.size(); }

    const KingdomDemand& demand() const { return demand_; }

    int targetWood() const { return target(CarryResource::Wood); }
    int targetMeat() const { return target(CarryResource::Meat); }
    int targetIron() const { return target(CarryResource::Iron); }
    int target(CarryResource resource) const;

    int batchSize(CarryResource resource) const;
    int orderBatchSize() const { return batchSize(CarryResource::Wood); }  // 旧面板兼容
    int deficit(CarryResource resource, int currentStock) const;
    int deficit(int currentWood) const { return deficit(CarryResource::Wood, currentWood); }

    const KingdomBase& base() const { return base_; }
    const char* sourceLabel() const { return source_; }
    std::uint64_t manualInjections() const { return injections_; }

    // 全部行为状态进指纹：据点几何、三套目标/批大小、三压力、
    // manualMeatPressure_、hungerMeatPressure_、lastReports_ 全部字段。
    void mixInto(Fingerprint& fp) const;

private:
    struct TargetPlan {
        int target = 0;
        int batchSize = 1;
    };
    static std::size_t slotOf(CarryResource resource);
    void refreshBatchSizes(const KingdomConfig& cfg);
    void recalcPressure(CarryResource resource, int currentStock, const KingdomConfig& cfg);

    KingdomDemand demand_{};
    std::array<TargetPlan, 3> plans_{};  // Wood, Meat, Iron
    KingdomBase base_{};
    const char* source_ = "尚未下达需求";
    std::uint64_t injections_ = 0;

    // ---- v4：全部进指纹 ----
    std::map<std::uint64_t, ResidentStatusReport> lastReports_{};
    int manualMeatPressure_ = 0;
    int hungerMeatPressure_ = 0;

    // tools/verify.cpp 的“全字段指纹扰动”探针：仅测试可逐字段扰动私有成员，
    // 证明每个新状态位都真的进入 mixInto()；生产代码绝不使用。
    friend struct KingdomFingerprintProbe;
};

}  // namespace tk
