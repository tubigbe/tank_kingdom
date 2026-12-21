// ============================================================================
// tools/sim_bench.cpp —— 无头高速多场景平衡性仿真基准（Round 4 基线；Round 6 物理标定；Round 7 权重与余量标定复测；农场施工新模型复测）
// ----------------------------------------------------------------------------
// 目标：在不改动 include/config.h 任何默认平衡参数的前提下，用同一套 C++17 内核
//       对五大赛道各跑 5 颗固定随机种子（7, 13, 42, 101, 2026），产出结构化 JSON 基线。
//       v6 Round 1 口径更新（生产新模型 + 新造价）：农场造价 10 木 + 10 铁；农场不再由开局/手动4/
//       自治 PlanFarm 直接生成 Planned 实体，而是先登记王国层待建意向 kingdom.pendingFarmPlans()
//       （规划即同时计入木压 + 铁压，并计入总/未完工农场与指纹），待 ⑥-1b 备齐并一次性原子扣除
//       10 木 + 10 铁时才生成农场实体并同刻开工。D/E 的农场观察必须同时计入意向。
//
// 【零第三方依赖】JSON 由本文件手写 DOM（Json 类）序列化，严格合法 UTF-8。
// 【共享编排】本工具不链接 main.cpp（main 入口冲突），而是与主程序共同链接
//   src/simulation.cpp：Game / startNewGame / tickWorld / runAutonomousEconomy /
//   buildEconomySnapshot / reportBaseResidentsAndRefresh / fingerprintOf 全项目只有一份实现。
//   本文件只保留四赛道测量、JSON 序列化与汇总；CLI 解析、渲染、终端输入、倍速/帧循环
//   全部留在 main.cpp 与共享模拟层之外。
//   所有世界状态与行为都调用游戏本体的 tk::Kingdom / tk::KingdomGroup / tk::Resident /
//   tk::ResourceField / tk::BuildingField / tk::GameMap / tk::Rng / tk::Fingerprint。
//   每个 tick 调用一次共享 tickWorld；①②③④只读、⑤执行、⑥-1/⑥-1b/⑥-2/⑥-3/⑥-5 落盘完全同源。
//
// 【命令行】
//   sim_bench                    跑全部赛道，JSON 写到 stdout（进度写 stderr）
//   sim_bench --out <jsonPath>   跑全部赛道，UTF-8 JSON 写文件，stdout 打印简明汇总表
//   sim_bench -h | --help        帮助
//
// 【四大赛道】
//   A  单猎人产能压测：1 猎人养 3 名工作中的普通伐木工（4000 tick，稳态窗口 [1000..4000]）
//   B  单农场产能压测：1 农民 + 1 座开局前已通过 BuildingField 公共 API 直接推到 Completed 的
//      3x3 农场（pre-completed fixture，不走待建意向/双压/⑥-1b 原子扣 10 木 + 10 铁开工/Builder 中心施工）养 6 名伐木工（4000 tick）
//   C  50x50 真实地形边界往返物理压测：每种子真实生成含山含河地图；按真实地形加权最短路
//      选真实往返耗时 T_trip 最大的可达内边界 Floor 格放 1 棵树，1 名满饱食伐木工实测往返
//   D  选项 B 纯边界饱食奖励自治压测：autonomousEconomy=true、builderCount=1，零手动输入
//      5000 tick；seed 7 独立跑两遍断言最终状态指纹逐位一致；农场观察含待建意向
//   E  v5 400 人口自主胜利长程压测：同 D 配置，每种子最多 55000 tick，零手动输入；
//      须 5/5 种子真实达成 Game::victory（400 存活）且 seed 7 复跑指纹逐位一致
//
// 【硬纪律】本文件只读 include/config.h 的编译期值，从不修改 config.h；所有“覆盖”只写
//   在栈上的 tk::GameConfig 副本里，并如实写入 JSON 的 configOverrides。
// ============================================================================
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <optional>
#include <queue>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "building.h"
#include "config.h"
#include "contract.h"
#include "kingdom.h"
#include "map.h"
#include "resident.h"
#include "resource.h"
#include "simulation.h"
#include "vec2.h"

namespace {

// ===========================================================================
// 一、共享无头模拟编排层（include/simulation.h + src/simulation.cpp）
// ---------------------------------------------------------------------------
// Game / startNewGame / tickWorld / runAutonomousEconomy / buildEconomySnapshot /
// reportBaseResidentsAndRefresh / fingerprintOf 只在 simulation.cpp 实现一次；
// 本基准与 main.cpp 链接同一份目标文件，不再复制编排代码。
// ===========================================================================
using tk::sim::Game;

// ===========================================================================
// 二、无头基准专用代码（Round 4/5 baseline；零第三方依赖）
// ===========================================================================

// ---------------------------------------------------------------------------
// 2.1 手写 JSON DOM：对象保持插入顺序；数字有限性检查；字符串严格转义。
// ---------------------------------------------------------------------------
class Json {
public:
    enum class Kind { Null, Bool, Int, Double, String, Array, Object };

    Json() = default;

    static Json boolean(bool value) {
        Json j;
        j.kind_ = Kind::Bool;
        j.bool_ = value;
        return j;
    }
    static Json integer(long long value) {
        Json j;
        j.kind_ = Kind::Int;
        j.int_ = value;
        return j;
    }
    static Json real(double value) {
        Json j;
        j.kind_ = Kind::Double;
        j.double_ = value;
        return j;
    }
    static Json string(std::string value) {
        Json j;
        j.kind_ = Kind::String;
        j.string_ = std::move(value);
        return j;
    }
    static Json array() {
        Json j;
        j.kind_ = Kind::Array;
        return j;
    }
    static Json object() {
        Json j;
        j.kind_ = Kind::Object;
        return j;
    }

    Json& push(Json value) {
        if (kind_ == Kind::Array) items_.push_back(std::move(value));
        return *this;
    }
    Json& push(bool value) { return push(boolean(value)); }
    Json& push(int value) { return push(integer(value)); }
    Json& push(long long value) { return push(integer(value)); }
    Json& push(double value) { return push(real(value)); }
    Json& push(const char* value) { return push(string(value)); }
    Json& set(const std::string& key, Json value) {
        if (kind_ == Kind::Object) members_.emplace_back(key, std::move(value));
        return *this;
    }
    Json& set(const std::string& key, bool value) { return set(key, boolean(value)); }
    Json& set(const std::string& key, int value) { return set(key, integer(value)); }
    Json& set(const std::string& key, long long value) { return set(key, integer(value)); }
    Json& set(const std::string& key, unsigned value) { return set(key, integer(static_cast<long long>(value))); }
    Json& set(const std::string& key, double value) { return set(key, real(value)); }
    Json& set(const std::string& key, const char* value) { return set(key, string(value)); }
    Json& set(const std::string& key, const std::string& value) { return set(key, string(value)); }

    std::string dump(int indent = 2) const {
        std::string out;
        dumpTo(out, indent, 0);
        return out;
    }

private:
    static std::string escape(const std::string& text) {
        std::string out;
        out.reserve(text.size() + 2);
        out.push_back('"');
        for (const unsigned char c : text) {
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                        out += buf;
                    } else {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
            }
        }
        out.push_back('"');
        return out;
    }

    static std::string formatDouble(double value) {
        if (!std::isfinite(value)) return "null";
        if (value == 0.0) value = 0.0;  // 规范化 -0.0
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(15) << value;
        return out.str();
    }

    static void appendIndent(std::string& out, int indent, int depth) {
        const int count = std::max(0, indent * depth);
        out.append(static_cast<std::size_t>(count), ' ');
    }

    void dumpTo(std::string& out, int indent, int depth) const {
        switch (kind_) {
            case Kind::Null: out += "null"; break;
            case Kind::Bool: out += (bool_ ? "true" : "false"); break;
            case Kind::Int: out += std::to_string(int_); break;
            case Kind::Double: out += formatDouble(double_); break;
            case Kind::String: out += escape(string_); break;
            case Kind::Array: {
                if (items_.empty()) {
                    out += "[]";
                    break;
                }
                out += "[\n";
                for (std::size_t i = 0; i < items_.size(); ++i) {
                    appendIndent(out, indent, depth + 1);
                    items_[i].dumpTo(out, indent, depth + 1);
                    if (i + 1 < items_.size()) out += ",";
                    out += "\n";
                }
                appendIndent(out, indent, depth);
                out += "]";
                break;
            }
            case Kind::Object: {
                if (members_.empty()) {
                    out += "{}";
                    break;
                }
                out += "{\n";
                for (std::size_t i = 0; i < members_.size(); ++i) {
                    appendIndent(out, indent, depth + 1);
                    out += escape(members_[i].first);
                    out += ": ";
                    members_[i].second.dumpTo(out, indent, depth + 1);
                    if (i + 1 < members_.size()) out += ",";
                    out += "\n";
                }
                appendIndent(out, indent, depth);
                out += "}";
                break;
            }
        }
    }

    Kind kind_ = Kind::Null;
    bool bool_ = false;
    long long int_ = 0;
    double double_ = 0.0;
    std::string string_;
    std::vector<Json> items_;
    std::vector<std::pair<std::string, Json>> members_;
};

// ---------------------------------------------------------------------------
// 2.2 统计工具：均值、线性插值百分位、min/max/mean 描述对象。
//   百分位定义：升序排序后 rank = p * (n - 1)，在相邻次序统计量间线性插值。
// ---------------------------------------------------------------------------
double meanOrZero(const std::vector<double>& values) {
    if (values.empty()) return 0.0;
    double sum = 0.0;
    for (const double v : values) sum += v;
    return sum / static_cast<double>(values.size());
}

double sumOrZero(const std::vector<double>& values) {
    double sum = 0.0;
    for (const double v : values) sum += v;
    return sum;
}

double percentile(std::vector<double> values, double p) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const double rank = p * static_cast<double>(values.size() - 1);
    const std::size_t lo = static_cast<std::size_t>(std::floor(rank));
    const std::size_t hi = std::min(values.size() - 1, lo + 1);
    const double frac = rank - static_cast<double>(lo);
    return values[lo] + (values[hi] - values[lo]) * frac;
}

Json describe(const std::vector<double>& values) {
    Json o = Json::object();
    o.set("count", static_cast<long long>(values.size()));
    if (values.empty()) {
        o.set("mean", 0.0).set("min", 0.0).set("max", 0.0);
        return o;
    }
    double sum = 0.0;
    double lo = values.front();
    double hi = values.front();
    for (const double v : values) {
        sum += v;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    o.set("mean", sum / static_cast<double>(values.size()));
    o.set("min", lo);
    o.set("max", hi);
    return o;
}

std::string conditionShort(tk::ResidentCondition condition) {
    switch (condition) {
        case tk::ResidentCondition::Healthy: return "Healthy";
        case tk::ResidentCondition::Weakened: return "Weakened";
        case tk::ResidentCondition::Starving: return "Starving";
    }
    return "Unknown";
}

// ---------------------------------------------------------------------------
// 2.3 configSnapshot：直接从编译期 tk::GameConfig 默认值序列化全部关键参数，
//     不手抄数字，保证与 include/config.h 的真实值逐项一致。
// ---------------------------------------------------------------------------
Json makeConfigSnapshot(const tk::GameConfig& c) {
    Json root = Json::object();
    root.set("note", "Actual compiled defaults from tk::GameConfig (include/config.h); never modified by sim_bench. Scenario-local overrides (including monster.enabled=false for pure-economy isolation in every scenario) are recorded under each scenario.configOverrides.");

    {
        Json m = Json::object();
        m.set("width", c.map.width);
        m.set("height", c.map.height);
        m.set("wallDensityPercent", c.map.wallDensityPercent);
        m.set("wallSmoothingIterations", c.map.wallSmoothingIterations);
        m.set("generateRiver", c.map.generateRiver);
        m.set("oreClusters", c.map.oreClusters);
        m.set("orePerCluster", c.map.orePerCluster);
        m.set("oreReservePerTile", c.map.oreReservePerTile);
        m.set("oreYieldPerMine", c.map.oreYieldPerMine);
        m.set("baseWidth", c.map.baseWidth);
        m.set("baseHeight", c.map.baseHeight);
        m.set("spawnClearRadius", c.map.spawnClearRadius);
        m.set("seed", c.map.seed);
        root.set("map", m);
    }
    {
        Json rc = Json::object();
        const char* names[4] = {"Tree", "Cow", "Sheep", "Chicken"};
        for (int i = 0; i < 4; ++i) {
            const tk::ResourceSpeciesConfig& sp = c.resource.species[static_cast<std::size_t>(i)];
            Json one = Json::object();
            one.set("initialCount", sp.initialCount);
            one.set("naturalCap", sp.naturalCap);
            one.set("respawnIntervalTicks", sp.respawnIntervalTicks);
            one.set("minSpacing", sp.minSpacing);
            rc.set(names[i], one);
        }
        root.set("resourceSpecies", rc);
    }
    {
        Json b = Json::object();
        // v6 Round 1 造物生命值与新造价：工作造物 200 HP / 住房 100 HP；农场 10 木 + 10 铁（规划双压、⑥-1b 原子扣料）。
        // treeFarmWoodCost=20 仅预留（Round 2 才新增树场）；本工具只如实导出，不改变任何基准场景或指标公式。
        b.set("workBuildingMaxHp", c.building.workBuildingMaxHp);
        b.set("houseMaxHp", c.building.houseMaxHp);
        b.set("farmWidth", c.building.farmWidth);
        b.set("farmHeight", c.building.farmHeight);
        b.set("farmWoodCost", c.building.farmWoodCost);
        b.set("farmIronCost", c.building.farmIronCost);
        b.set("treeFarmWoodCost", c.building.treeFarmWoodCost);
        b.set("farmBuildTicks", c.building.farmBuildTicks);
        b.set("wheatGrowTicks", c.building.wheatGrowTicks);
        b.set("wheatYieldPerTile", c.building.wheatYieldPerTile);
        b.set("houseWoodCost", c.building.houseWoodCost);
        b.set("houseIronCost", c.building.houseIronCost);
        b.set("houseBuildTicks", c.building.houseBuildTicks);
        b.set("houseTileCapacity", c.building.houseTileCapacity);
        b.set("maxConcurrentHouses", c.building.maxConcurrentHouses);
        root.set("building", b);
    }
    {
        Json r = Json::object();
        r.set("maxHp", c.resident.maxHp);
        r.set("maxSatiety", c.resident.maxSatiety);
        r.set("maxArmor", c.resident.maxArmor);
        r.set("moveIntervalTicks", c.resident.moveIntervalTicks);
        r.set("carryCapacity", c.resident.carryCapacity);
        r.set("hunterAttack", c.resident.hunterAttack);
        r.set("hunterAttackIntervalTicks", c.resident.hunterAttackIntervalTicks);
        r.set("hunterCarryCapacity", c.resident.hunterCarryCapacity);
        r.set("minerMineTicks", c.resident.minerMineTicks);
        r.set("minerCarryCapacity", c.resident.minerCarryCapacity);
        r.set("wheatSatietyRestore", c.resident.wheatSatietyRestore);
        r.set("farmerSowTicks", c.resident.farmerSowTicks);
        r.set("farmerHarvestTicks", c.resident.farmerHarvestTicks);
        r.set("farmerCarryCapacity", c.resident.farmerCarryCapacity);
        r.set("satietyCostPerPoint", c.resident.satietyCostPerPoint);
        r.set("satietyDrainIdle", c.resident.satietyDrainIdle);
        r.set("satietyDrainWork", c.resident.satietyDrainWork);
        r.set("homelessDamagePerTick", c.resident.homelessDamagePerTick);
        r.set("starveDamageIntervalTicks", c.resident.starveDamageIntervalTicks);
        r.set("starveDamageAmount", c.resident.starveDamageAmount);
        r.set("meatSatietyRestore", c.resident.meatSatietyRestore);
        r.set("hunterMeatSatietyMultiplier", c.resident.hunterMeatSatietyMultiplier);
        r.set("hunterImmuneToHungerWeakening", c.resident.hunterImmuneToHungerWeakening);
        r.set("eatTriggerSatiety", c.resident.eatTriggerSatiety);
        r.set("eatCooldownTicks", c.resident.eatCooldownTicks);
        r.set("restHealIntervalTicks", c.resident.restHealIntervalTicks);
        r.set("restHealAmount", c.resident.restHealAmount);
        r.set("restExitSatiety", c.resident.restExitSatiety);
        r.set("hungryReturnThreshold", c.resident.hungryReturnThreshold);
        // v6 Round 6：士兵本体参数（150 HP / 6 点消耗 / 粮袋 100 / 5x5 侦查半径 2）。
        r.set("soldierMaxHp", c.resident.soldierMaxHp);
        r.set("soldierSatietyDrain", c.resident.soldierSatietyDrain);
        r.set("soldierFoodPouchCap", c.resident.soldierFoodPouchCap);
        r.set("soldierDetectRadius", c.resident.soldierDetectRadius);
        root.set("resident", r);
    }
    {
        // v6 Round 4：统一攻击模块（伤害表与间隔的唯一基准）；resident.hunterAttack/hunterAttackIntervalTicks 已在 resident 块导出 20/5。
        Json cb = Json::object();
        cb.set("attackIntervalTicks", c.combat.attackIntervalTicks);
        cb.set("soldierAttack", c.combat.soldierAttack);
        cb.set("monsterAttack", c.combat.monsterAttack);
        cb.set("hunterAttack", c.combat.hunterAttack);
        cb.set("workerAttack", c.combat.workerAttack);
        cb.set("civilianAttack", c.combat.civilianAttack);
        cb.set("workerDetectRadius", c.combat.workerDetectRadius);
        root.set("combat", cb);
    }
    {
        // v6 Round 4：怪物层编译期默认值（生产 enabled=true；各场景在栈上副本里覆盖为 false 并写入 configOverrides）。
        Json mo = Json::object();
        mo.set("enabled", c.monster.enabled);
        mo.set("maxHp", c.monster.maxHp);
        mo.set("attack", c.monster.attack);
        mo.set("attackIntervalTicks", c.monster.attackIntervalTicks);
        mo.set("chaseMoveIntervalTicks", c.monster.chaseMoveIntervalTicks);
        mo.set("wanderMoveIntervalTicks", c.monster.wanderMoveIntervalTicks);
        mo.set("detectRadius", c.monster.detectRadius);
        mo.set("spawnIntervalTicks", c.monster.spawnIntervalTicks);
        root.set("monster", mo);
    }
    {
        Json d = Json::object();
        d.set("alpha", c.decision.alpha);
        d.set("beta", c.decision.beta);
        d.set("gamma", c.decision.gamma);
        d.set("delta", c.decision.delta);
        d.set("alphaGroupSuppression", c.decision.alphaGroupSuppression);
        d.set("switchMargin", c.decision.switchMargin);
        root.set("decision", d);
    }
    {
        Json g = Json::object();
        g.set("harvestPressureThreshold", c.group.harvestPressureThreshold);
        // v6 Round 6：5x5 区域划分与工人受伤/阵亡危险权重、单兵高危区域警戒阈值。
        g.set("alertZoneCols", c.group.alertZoneCols);
        g.set("alertZoneRows", c.group.alertZoneRows);
        g.set("workerInjuryHazardWeight", c.group.workerInjuryHazardWeight);
        g.set("workerDeathHazardWeight", c.group.workerDeathHazardWeight);
        g.set("soldierAreaAlertThreshold", c.group.soldierAreaAlertThreshold);
        root.set("group", g);
    }
    {
        Json k = Json::object();
        k.set("pressureMax", c.kingdom.pressureMax);
        k.set("woodBatchSize", c.kingdom.woodBatchSize);
        k.set("meatBatchSize", c.kingdom.meatBatchSize);
        k.set("ironBatchSize", c.kingdom.ironBatchSize);
        k.set("baseWidth", c.kingdom.baseWidth);
        k.set("baseHeight", c.kingdom.baseHeight);
        k.set("woodcutterCount", c.kingdom.woodcutterCount);
        k.set("hunterCount", c.kingdom.hunterCount);
        k.set("minerCount", c.kingdom.minerCount);
        k.set("builderCount", c.kingdom.builderCount);
        k.set("farmerCount", c.kingdom.farmerCount);
        // v6 Round 5：王国战损窗口与防御压力/动态征兵参数（全部集中在 KingdomConfig）。
        k.set("soldierCount", c.kingdom.soldierCount);
        k.set("casualtyWindowTicks", c.kingdom.casualtyWindowTicks);
        k.set("defenseCombatDeathWeight", c.kingdom.defenseCombatDeathWeight);
        k.set("defenseBuildingDestroyedWeight", c.kingdom.defenseBuildingDestroyedWeight);
        k.set("defenseBuildingDamageHpScale", c.kingdom.defenseBuildingDamageHpScale);
        k.set("soldierTargetDivisor", c.kingdom.soldierTargetDivisor);
        k.set("soldierDefenseSaturation", c.kingdom.soldierDefenseSaturation);
        k.set("soldierReplacementCap", c.kingdom.soldierReplacementCap);
        k.set("farmPressureFloor", c.kingdom.farmPressureFloor);
        k.set("hungerReportThreshold", c.kingdom.hungerReportThreshold);
        k.set("hungerTargetSatiety", c.kingdom.hungerTargetSatiety);
        k.set("autonomousEconomy", c.kingdom.autonomousEconomy);
        k.set("foodCycleSatietyPerPop", c.kingdom.foodCycleSatietyPerPop);
        k.set("foodBufferSatietyPerPop", c.kingdom.foodBufferSatietyPerPop);
        k.set("houseLeadPop", c.kingdom.houseLeadPop);
        k.set("kingdomDecisionIntervalTicks", c.kingdom.kingdomDecisionIntervalTicks);
        k.set("populationGrowthIntervalTicks", c.kingdom.populationGrowthIntervalTicks);
        k.set("lv1MaxPopulationCap", c.kingdom.lv1MaxPopulationCap);
        k.set("maxFarmsCap", c.kingdom.maxFarmsCap);
        k.set("kingdomSwitchMargin", c.kingdom.kingdomSwitchMargin);
        k.set("minerWoodCost", c.kingdom.professionCosts.minerWoodCost);
        k.set("builderIronCost", c.kingdom.professionCosts.builderIronCost);
        k.set("farmerWoodCost", c.kingdom.professionCosts.farmerWoodCost);
        k.set("farmerIronCost", c.kingdom.professionCosts.farmerIronCost);
        // v6 Round 6：士兵一次性装备造价 1 木 + 1 铁。
        k.set("soldierWoodCost", c.kingdom.professionCosts.soldierWoodCost);
        k.set("soldierIronCost", c.kingdom.professionCosts.soldierIronCost);
        root.set("kingdom", k);
    }
    {
        Json v = Json::object();
        v.set("width", c.view.width);
        v.set("height", c.view.height);
        root.set("view", v);
    }
    root.set("frameIntervalMs", c.frameIntervalMs);
    return root;
}

Json makeMethodology() {
    Json m = Json::object();
    m.set("tickSampling", "Every metric is sampled at the end of a complete seven-segment tick (after the 6-5 stage), over the real Game state.");
    m.set("percentile", "p10 = linear interpolation between order statistics at rank 0.10*(n-1) after ascending sort, over the pooled resident-tick samples of the stated window/population.");
    m.set("steadyWindow", "Inclusive tick range [1000..4000] for A/B and [1000..5000] for D; full-cycle ranges are inclusive [1..N].");
    m.set("workerSatietyMean", "Arithmetic mean over pooled worker-tick satiety samples (each worker weighted equally per tick).");
    m.set("workerStarvingTicks", "Number of worker-ticks whose end-of-tick condition is Starving (person-ticks; 3 workers for A, 6 for B).");
    m.set("workerHpLossTotal", "Sum over full-cycle worker-ticks of max(0, hp_before_tick - hp_after_tick), i.e. actual hit points lost to starvation damage.");
    m.set("workerWorkRatio", "Fraction of steady-window worker-ticks whose end-of-tick state is Work or Return.");
    m.set("hunterWeakenedTicks", "Number of hunter-ticks (full cycle) whose end-of-tick condition is Weakened.");
    m.set("farmerStarvingTicks", "Number of farmer-ticks (full cycle) whose end-of-tick condition is Starving.");
    m.set("scenarioA", "Default GameConfig + overrides in configOverrides (including monster.enabled=false). Each tick before tickWorld: if kingdom.demand().woodPressure < 50, pass demandWood=true to stage 1 (requestWoodBatch).");
    m.set("scenarioB", "Default GameConfig + overrides in configOverrides (including monster.enabled=false). PRE-COMPLETED FIXTURE: one 3x3 Farm is created directly through the public BuildingField API (planBuilding -> startConstruction -> advanceConstruction(farmBuildTicks)) at findSiteNearBase(...) and is already Completed before tick 1 (9 Empty tiles). It does not exercise the production farm-construction pipeline: no kingdom pending-farm intent is registered, no wood or iron is saved/deducted and no entity is generated in 6-1b (which atomically deducts 10 wood + 10 iron for a real pending farm), and no Builder ever travels to the center. It exists only as a fixed completed farm to measure feeding capacity. Derived pressures are refreshed once with main.cpp's reportBaseResidentsAndRefresh so tick 1 already reflects the completed farm. Each tick: if woodPressure < 50 request a wood batch.");
    m.set("scenarioC_rank", "For each real generated 50x50 map: weighted Dijkstra on walkable terrain (Floor cost 1, Water cost 2; move interval = moveIntervalTicks; entering a tile is charged on leaving the previous walkable tile, mirroring Resident::buildTravelTables). Candidates are inner-boundary tiles (x==1 || x==W-2 || y==1 || y==H-2) with Tile::Floor reachable from the actual woodcutter spawn. T_trip mirrors Resident::quoteTrip for a Tree from a fresh woodcutter (initial moveCooldown=0, satietyDrainAccum=0): T_go = max(1,0) + sumGo; T_work = harvestTicks (6); T_back = max(1, max(0, interval*terrainCost(tile) - T_work)) + sumBack. The candidate with maximum T_trip is farthestTile; ties keep the first in row-major (y, then x) order.");
    m.set("scenarioC_run", "All resources are cleared, exactly one Natural Tree is added at farthestTile, one fresh woodcutter (satiety 100, hp 100) stands at its normal spawn tile, and requestWoodBatch sets woodPressure=100. monster.enabled=false (recorded in configOverrides) isolates this single-woodcutter round trip from v6 Round 4 monsters. The real seven-segment tick then runs up to 1000 ticks; the first tick whose wood delivery reaches the kingdom ledger (woodDeliveredTotal > 0) completes the round trip. tripTicksActual is that tick index (number of tickWorld calls since tick 0). endSatiety is the woodcutter's satiety at the end of the delivery tick. enteredStarving means the woodcutter's condition was Starving at any end-of-tick, or hp dropped, or satiety reached 0 during the trip.");
    m.set("scenarioD", "Default GameConfig + autonomousEconomy=true, builderCount=1, farmerCount=0, monster.enabled=false. 5000 ticks with a zero InputState (no manual keys at all). Reward is recomputed after every tick via buildEconomyFacts + computeKingdomReward, exactly as the renderer/decision observes it.");
    m.set("scenarioD_populationMetrics", "overallIdleRatio = Idle person-ticks / all resident-ticks in [1000..5000], where the denominator uses the dynamically changing resident count at each tick. nonFoodWorkerIdleRatio = same restricted to Woodcutter and Miner roles. meanSatietySteady and p10SatietySteady pool all residents present at each steady tick. minSatietyAll covers every resident at every tick [1..5000]. starvingResidentTicks / weakenedResidentTicks are full-cycle resident-ticks by end-of-tick condition.");
    m.set("scenarioD_farmIntentSemantics", "autoFarmsPlanned (legacy field name; explicit alias autoFarmIntents) = game.totalFarmsAutoPlanned, the cumulative number of autonomous PlanFarm decisions that registered a kingdom-level pending farm intent (kingdom.addPendingFarmPlan with a reserved origin) during the run. It counts intents ever registered, not farm entities and not completions. A pending intent is not a BuildingField farm: it does not occupy a building/map tile, is not part of Planned/UnderConstruction/Completed counts, and only appears in kingdom.pendingFarmPlans()/pendingFarmSites() (plus construction wood pressure and iron pressure from the intent, and the fingerprint). In 6-1b, once both wood and iron are available, an intent is consumed (kingdom.consumePendingFarmPlan): farmWoodCost wood + farmIronCost iron (defaults 10 wood + 10 iron) are deducted atomically in one step, the farm entity is generated directly at the reserved origin in UnderConstruction and construction starts in the same tick. Therefore farmsStartedTotal = cumulative farm starts = autoFarmIntents - finalPendingFarmPlans in D/E (zero manual keys; every farm start consumes one intent). finalPendingFarmPlans = intents still unconsumed at tick 5000 (awaiting wood and iron); finalPendingFarmWoodRequired = pending * farmWoodCost (the corresponding iron requirement is pending * farmIronCost; farmIronCost is exported in configSnapshot.building); finalPendingFarmSites lists their reserved origins. finalCommittedFarms = finalPendingFarmPlans + finalPlannedFarms + finalUnderConstructionFarms + finalCompletedFarms (same totalFarms formula as Kingdom::economyCandidates). farmsCompleted (game.farmsCompletedTotal) = cumulative completed farms; finalCompletedFarms = completed farms at tick 5000.");
    m.set("scenarioD_caps", "hitMaxFarmsCap is true if at any tick end the total committed farms = kingdom.pendingFarmPlans() + BuildingField Planned + UnderConstruction + Completed farms is >= kingdom.maxFarmsCap (same totalFarms formula as Kingdom::economyCandidates). maxFarmsObserved uses this inclusive definition; maxFieldFarmsObserved keeps the old BuildingField-only count and maxPendingFarmPlansObserved keeps the peak outstanding intents. hitMaxResidentsCap is true if at any tick end residents.size() >= kingdom.lv1MaxPopulationCap.");
    m.set("scenarioE", "Default GameConfig + autonomousEconomy=true, builderCount=1, farmerCount=0, monster.enabled=false; seeds 7, 13, 42, 101, 2026 each run up to 55000 ticks with zero manual input, plus an independent seed 7 replay. Victory is the real Game::victory flag set by tickWorld 6-6 when alive residents reach lv1MaxPopulationCap (400); ticksRun is the tick at which the loop stopped (equals victoryTick on victory). Scenario E passes only if all 5 seeds truly reach victory AND the seed 7 replay fingerprint equals the first run. Farm observation: farmsPlanned (alias autoFarmIntents) = cumulative autonomous pending-farm intents registered; farmsStartedTotal = cumulative starts (= intents consumed in 6-1b, since zero manual keys); farmsCompleted / farmsCompletedTotal = completed farm entities at stop; finalPendingFarmPlans = unconsumed intents at stop with finalPendingFarmSites as reserved origins; finalCommittedFarms = pending + Planned + UnderConstruction + Completed. maxCommittedFarmsObserved / maxPendingFarmPlansObserved are tick-end peaks over the whole run. Every number comes from the real shared tickWorld state.");
    m.set("determinism", "Scenario D seed 7 and Scenario E seed 7 are each executed twice from scratch in independent Game instances. finalFingerprint is fingerprintHex(game) after the run ends (tick 5000 for D; the stop tick for E). scenarioDDeterminismPass / determinismPass are full-string bitwise equality of both fingerprints.");
    m.set("monsterIsolation", "v6 Round 4/6: production GameConfig defaults to monster.enabled=true (spawn 1 monster every 100 ticks, no cap) and soldierCount=0. configSnapshot reports those compiled defaults including Round 6 soldier/group parameters. Every sim_bench scenario (A-E) and --trace-e runs with a stack-local cfg copy where monster.enabled=false, recorded as \"monster.enabled\": false in that scenario's configOverrides; these remain pure-economy balance baselines with no monsters and no soldiers, so Round 6 soldier rules are isolated out. Determinism checks (D/E seed 7 replay) remain bitwise fingerprint equality over the full state including MonsterField and Round 6 soldier/group state.");
    m.set("allBalanceGatesPass", "scenarioAPass && scenarioBPass && scenarioCPass && scenarioDDeterminismPass && scenarioEPass. Gate results are reported truthfully and do not change exit status; exit code is nonzero only on CLI/IO failure or determinism failure.");
    return m;
}

// ===========================================================================
// 三、场景 A：单猎人产能压测（1 猎人养 3 名工作中的普通伐木工）
// ===========================================================================
struct ScenarioAResult {
    unsigned seed = 0;
    double workerMeanSatiety = 0.0;
    double workerP10Satiety = 0.0;
    int workerMinSatiety = 0;
    long long workerStarvingTicks = 0;
    long long workerHpLossTotal = 0;
    double workerWorkRatio = 0.0;
    long long hunterWeakenedTicks = 0;
    long long meatDeliveredTotal = 0;
    long long meatEatenTotal = 0;
    int finalMeatStock = 0;
    // extras (context only)
    long long steadyWorkerTicks = 0;
    long long workerWorkOrReturnTicks = 0;
    int finalWoodStock = 0;
    long long woodDeliveredTotal = 0;
    long long woodSpentTotal = 0;
};

bool scenarioASeedPass(const ScenarioAResult& r) {
    return r.workerMeanSatiety >= 50.0 && r.workerP10Satiety >= 35.0 &&
           r.workerStarvingTicks == 0 && r.workerHpLossTotal == 0 && r.workerWorkRatio >= 0.30;
}

ScenarioAResult runScenarioASeed(unsigned seed, const tk::GameConfig& defaults) {
    tk::GameConfig cfg = defaults;
    cfg.monster.enabled = false;  // v6 R4 隔离：纯经济/猎人产能基准，士兵尚未落地（Round 6），不把怪物混入食物与产能标定
    cfg.kingdom.woodcutterCount = 3;
    cfg.kingdom.hunterCount = 1;
    cfg.kingdom.minerCount = 0;
    cfg.kingdom.builderCount = 0;
    cfg.kingdom.farmerCount = 0;
    cfg.kingdom.autonomousEconomy = false;
    // 防砍光树摆烂工作负载保障：仅改 Tree 物种，绝不改动物/猎人/饱食/肉量参数。
    tk::ResourceSpeciesConfig& tree =
        cfg.resource.species[static_cast<std::size_t>(tk::ResourceType::Tree)];
    tree.initialCount = 40;
    tree.naturalCap = 40;
    tree.respawnIntervalTicks = 10;
    tree.minSpacing = 2;

    Game game = tk::sim::startNewGame(cfg, seed);

    ScenarioAResult r;
    r.seed = seed;
    r.workerMinSatiety = cfg.resident.maxSatiety;
    std::vector<double> steadySamples;
    steadySamples.reserve(static_cast<std::size_t>(3 * (4000 - 1000 + 1)));
    double steadySatietySum = 0.0;
    long long steadyWorkerTicks = 0;
    long long steadyWorkOrReturn = 0;
    long long starvingTicks = 0;
    long long hpLoss = 0;
    long long hunterWeak = 0;
    std::vector<int> prevHp;
    prevHp.reserve(game.residents.size());

    for (int tick = 1; tick <= 4000; ++tick) {
        tk::InputState in;
        in.demandWood = game.kingdom.directive().woodPressure < 50;
        prevHp.clear();
        for (const tk::Resident& resident : game.residents) prevHp.push_back(resident.hp());
        tk::sim::tickWorld(game, in, cfg);
        for (std::size_t i = 0; i < game.residents.size(); ++i) {
            const tk::Resident& resident = game.residents[i];
            if (resident.role() == tk::ResidentRole::Woodcutter) {
                const int satiety = resident.satiety();
                if (tick >= 1000) {
                    ++steadyWorkerTicks;
                    steadySatietySum += static_cast<double>(satiety);
                    steadySamples.push_back(static_cast<double>(satiety));
                    if (resident.state() == tk::ResidentState::Work ||
                        resident.state() == tk::ResidentState::Return) {
                        ++steadyWorkOrReturn;
                    }
                }
                if (satiety < r.workerMinSatiety) r.workerMinSatiety = satiety;
                if (resident.condition() == tk::ResidentCondition::Starving) ++starvingTicks;
                if (i < prevHp.size() && prevHp[i] > resident.hp()) {
                    hpLoss += static_cast<long long>(prevHp[i] - resident.hp());
                }
            } else if (resident.role() == tk::ResidentRole::Hunter) {
                if (resident.condition() == tk::ResidentCondition::Weakened) ++hunterWeak;
            }
        }
    }

    r.steadyWorkerTicks = steadyWorkerTicks;
    r.workerMeanSatiety = steadyWorkerTicks > 0
                              ? steadySatietySum / static_cast<double>(steadyWorkerTicks)
                              : 0.0;
    r.workerP10Satiety = percentile(steadySamples, 0.10);
    r.workerStarvingTicks = starvingTicks;
    r.workerHpLossTotal = hpLoss;
    r.workerWorkOrReturnTicks = steadyWorkOrReturn;
    r.workerWorkRatio = steadyWorkerTicks > 0
                            ? static_cast<double>(steadyWorkOrReturn) / static_cast<double>(steadyWorkerTicks)
                            : 0.0;
    r.hunterWeakenedTicks = hunterWeak;
    r.meatDeliveredTotal = game.meatDeliveredTotal;
    r.meatEatenTotal = game.meatEatenTotal;
    r.finalMeatStock = game.meat;
    r.finalWoodStock = game.wood;
    r.woodDeliveredTotal = game.woodDeliveredTotal;
    r.woodSpentTotal = game.woodSpentTotal;
    return r;
}

Json scenarioASeedJson(const ScenarioAResult& r) {
    Json o = Json::object();
    o.set("seed", static_cast<long long>(r.seed));
    o.set("workerMeanSatiety", r.workerMeanSatiety);
    o.set("workerP10Satiety", r.workerP10Satiety);
    o.set("workerMinSatiety", r.workerMinSatiety);
    o.set("workerStarvingTicks", r.workerStarvingTicks);
    o.set("workerHpLossTotal", r.workerHpLossTotal);
    o.set("workerWorkRatio", r.workerWorkRatio);
    o.set("hunterWeakenedTicks", r.hunterWeakenedTicks);
    o.set("meatDeliveredTotal", r.meatDeliveredTotal);
    o.set("meatEatenTotal", r.meatEatenTotal);
    o.set("finalMeatStock", r.finalMeatStock);
    o.set("steadyWorkerTicks", r.steadyWorkerTicks);
    o.set("workerWorkOrReturnTicks", r.workerWorkOrReturnTicks);
    o.set("pass", scenarioASeedPass(r));
    return o;
}

// ===========================================================================
// 四、场景 B：单农场产能压测（1 农民 + 1 座开局已完工 3x3 农场养 6 名伐木工）
// ---------------------------------------------------------------------------
// 【口径】这里的农场是 pre-completed fixture（预完工夹具）：开局前用 BuildingField 的公共
//   API 直接推到 Completed，只用来提供“1 座已完工 3x3 农场”的恒定产能前提。
//   它不走生产新链路：不登记 kingdom.pendingFarmPlans()（不产生木压 + 铁压双压）、
//   不经 ⑥-1b 备齐并一次性原子扣 10 木 + 10 铁开工、
//   不会出现 Planned 实体、没有 Builder 赶路或到中心读条。施工/意向行为由 D/E 的真实 tickWorld 观察。
// ===========================================================================
struct ScenarioBResult {
    unsigned seed = 0;
    double workerMeanSatiety = 0.0;
    double workerP10Satiety = 0.0;
    int workerMinSatiety = 0;
    long long workerStarvingTicks = 0;
    long long farmerStarvingTicks = 0;
    long long workerHpLossTotal = 0;
    double workerWorkRatio = 0.0;
    long long cropsSowedTotal = 0;
    long long cropsHarvestedTotal = 0;
    long long wheatDeliveredTotal = 0;
    long long wheatEatenTotal = 0;
    int finalWheatStock = 0;
    // extras (context only)
    bool farmPlaced = false;
    bool farmCompleted = false;
    int farmOriginX = -1;
    int farmOriginY = -1;
    std::string farmStatusAtStart;
    int farmEmptyTilesAtStart = 0;
    long long steadyWorkerTicks = 0;
    int finalWoodStock = 0;
    long long woodDeliveredTotal = 0;
    long long woodSpentTotal = 0;
    int finalMeatStock = 0;
    int completedFarmsFinal = 0;
};

bool scenarioBSeedPass(const ScenarioBResult& r) {
    return r.workerMeanSatiety >= 60.0 && r.workerP10Satiety >= 45.0 &&
           r.workerStarvingTicks == 0 && r.farmerStarvingTicks == 0 &&
           r.workerHpLossTotal == 0 && r.workerWorkRatio >= 0.35;
}

ScenarioBResult runScenarioBSeed(unsigned seed, const tk::GameConfig& defaults) {
    tk::GameConfig cfg = defaults;
    cfg.monster.enabled = false;  // v6 R4 隔离：纯经济/农场产能基准，士兵尚未落地（Round 6），不把怪物混入食物与产能标定
    cfg.kingdom.woodcutterCount = 6;
    cfg.kingdom.hunterCount = 0;
    cfg.kingdom.minerCount = 0;
    cfg.kingdom.builderCount = 0;
    cfg.kingdom.farmerCount = 1;
    cfg.kingdom.autonomousEconomy = false;
    // 防砍光树工作负载保障：仅改 Tree 物种，绝不改农场/小麦/农民/饱食参数。
    tk::ResourceSpeciesConfig& tree =
        cfg.resource.species[static_cast<std::size_t>(tk::ResourceType::Tree)];
    tree.initialCount = 50;
    tree.naturalCap = 50;
    tree.respawnIntervalTicks = 8;
    tree.minSpacing = 2;

    Game game = tk::sim::startNewGame(cfg, seed);

    ScenarioBResult r;
    r.seed = seed;
    r.workerMinSatiety = cfg.resident.maxSatiety;
    // 开局前放置 1 座直接处于 Completed 状态（9 格 Empty）的 3x3 农场：pre-completed fixture，
    // 只测产能，刻意绕过王国待建意向(木压 + 铁压双压) / ⑥-1b 一次性原子扣 10 木 + 10 铁开工 / Builder 中心站位施工。
    // planBuilding 仅在夹具里直接生成 Planned 实体，随即 startConstruction + advanceConstruction 推到完工。
    const std::optional<tk::Vec2> site = game.buildings.findSiteNearBase(
        game.map, game.kingdom.base(), cfg.building.farmWidth, cfg.building.farmHeight);
    if (site.has_value()) {
        r.farmPlaced = true;
        r.farmOriginX = site->x;
        r.farmOriginY = site->y;
        const std::uint64_t farmId =
            game.buildings.planBuilding(tk::BuildingType::Farm, *site, cfg.building);
        game.buildings.startConstruction(farmId);
        r.farmCompleted = game.buildings.advanceConstruction(farmId, std::max(1, cfg.building.farmBuildTicks));
        const tk::Building* farm = game.buildings.findById(farmId);
        if (farm != nullptr) {
            r.farmStatusAtStart = tk::buildingStatusName(farm->status);
            r.farmEmptyTilesAtStart = farm->countStage(tk::CropStage::Empty);
        }
    }
    game.wheat = 0;
    game.meat = 0;
    // tick-0 派生压力刷新（与共享模拟层开局 reportBaseResidentsAndRefresh 同源）：
    // 让第 1 tick 的 ② 就能看到已完工农场的待耕作格（farmPressure >= farmPressureFloor）。
    tk::sim::reportBaseResidentsAndRefresh(game, cfg);

    std::vector<double> steadySamples;
    steadySamples.reserve(static_cast<std::size_t>(6 * (4000 - 1000 + 1)));
    double steadySatietySum = 0.0;
    long long steadyWorkerTicks = 0;
    long long steadyWorkOrReturn = 0;
    long long workerStarving = 0;
    long long farmerStarving = 0;
    long long hpLoss = 0;
    std::vector<int> prevHp;
    prevHp.reserve(game.residents.size());

    for (int tick = 1; tick <= 4000; ++tick) {
        tk::InputState in;
        in.demandWood = game.kingdom.directive().woodPressure < 50;
        prevHp.clear();
        for (const tk::Resident& resident : game.residents) prevHp.push_back(resident.hp());
        tk::sim::tickWorld(game, in, cfg);
        for (std::size_t i = 0; i < game.residents.size(); ++i) {
            const tk::Resident& resident = game.residents[i];
            if (resident.role() == tk::ResidentRole::Woodcutter) {
                const int satiety = resident.satiety();
                if (tick >= 1000) {
                    ++steadyWorkerTicks;
                    steadySatietySum += static_cast<double>(satiety);
                    steadySamples.push_back(static_cast<double>(satiety));
                    if (resident.state() == tk::ResidentState::Work ||
                        resident.state() == tk::ResidentState::Return) {
                        ++steadyWorkOrReturn;
                    }
                }
                if (satiety < r.workerMinSatiety) r.workerMinSatiety = satiety;
                if (resident.condition() == tk::ResidentCondition::Starving) ++workerStarving;
                if (i < prevHp.size() && prevHp[i] > resident.hp()) {
                    hpLoss += static_cast<long long>(prevHp[i] - resident.hp());
                }
            } else if (resident.role() == tk::ResidentRole::Farmer) {
                if (resident.condition() == tk::ResidentCondition::Starving) ++farmerStarving;
            }
        }
    }

    r.steadyWorkerTicks = steadyWorkerTicks;
    r.workerMeanSatiety = steadyWorkerTicks > 0
                              ? steadySatietySum / static_cast<double>(steadyWorkerTicks)
                              : 0.0;
    r.workerP10Satiety = percentile(steadySamples, 0.10);
    r.workerStarvingTicks = workerStarving;
    r.farmerStarvingTicks = farmerStarving;
    r.workerHpLossTotal = hpLoss;
    r.workerWorkRatio = steadyWorkerTicks > 0
                            ? static_cast<double>(steadyWorkOrReturn) / static_cast<double>(steadyWorkerTicks)
                            : 0.0;
    r.cropsSowedTotal = game.cropsSowedTotal;
    r.cropsHarvestedTotal = game.cropsHarvestedTotal;
    r.wheatDeliveredTotal = game.wheatDeliveredTotal;
    r.wheatEatenTotal = game.wheatEatenTotal;
    r.finalWheatStock = game.wheat;
    r.finalWoodStock = game.wood;
    r.woodDeliveredTotal = game.woodDeliveredTotal;
    r.woodSpentTotal = game.woodSpentTotal;
    r.finalMeatStock = game.meat;
    r.completedFarmsFinal = game.buildings.completedCount(tk::BuildingType::Farm);
    return r;
}

Json scenarioBSeedJson(const ScenarioBResult& r) {
    Json o = Json::object();
    o.set("seed", static_cast<long long>(r.seed));
    o.set("workerMeanSatiety", r.workerMeanSatiety);
    o.set("workerP10Satiety", r.workerP10Satiety);
    o.set("workerMinSatiety", r.workerMinSatiety);
    o.set("workerStarvingTicks", r.workerStarvingTicks);
    o.set("farmerStarvingTicks", r.farmerStarvingTicks);
    o.set("workerHpLossTotal", r.workerHpLossTotal);
    o.set("workerWorkRatio", r.workerWorkRatio);
    o.set("cropsSowedTotal", r.cropsSowedTotal);
    o.set("cropsHarvestedTotal", r.cropsHarvestedTotal);
    o.set("wheatDeliveredTotal", r.wheatDeliveredTotal);
    o.set("wheatEatenTotal", r.wheatEatenTotal);
    o.set("finalWheatStock", r.finalWheatStock);
    o.set("steadyWorkerTicks", r.steadyWorkerTicks);
    o.set("pass", scenarioBSeedPass(r));
    return o;
}

// ===========================================================================
// 五、场景 C：50x50 真实地形内边界往返物理压测
// ===========================================================================
constexpr long long kUnreachableTicks = std::numeric_limits<long long>::max() / 4;

struct TerrainTravelTables {
    long long interval = 1;
    std::vector<long long> sumGo;
    std::vector<long long> sumBack;
};

// 镜像 Resident::buildTravelTables（occupiedByOthers 为空：场景 C 仅 1 名居民）。
TerrainTravelTables buildTerrainTravelTables(const tk::GameMap& map, const tk::KingdomBase& base,
                                             const tk::ResidentConfig& rcfg,
                                             const tk::Vec2& startPos) {
    TerrainTravelTables tables;
    tables.interval = static_cast<long long>(std::max(1, rcfg.moveIntervalTicks));
    const int w = map.width();
    const int h = map.height();
    if (w <= 0 || h <= 0) return tables;
    const std::size_t cellCount = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    tables.sumGo.assign(cellCount, kUnreachableTicks);
    tables.sumBack.assign(cellCount, kUnreachableTicks);
    auto indexOf = [w](const tk::Vec2& p) -> std::size_t {
        return static_cast<std::size_t>(p.y) * static_cast<std::size_t>(w) +
               static_cast<std::size_t>(p.x);
    };
    using QueueItem = std::pair<long long, std::size_t>;
    std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>> open;

    if (map.inBounds(startPos) && map.isWalkable(startPos)) {
        const std::size_t start = indexOf(startPos);
        tables.sumGo[start] = 0;
        open.push({0, start});
    }
    while (!open.empty()) {
        const QueueItem top = open.top();
        open.pop();
        const long long du = top.first;
        const std::size_t ui = top.second;
        if (du != tables.sumGo[ui]) continue;
        const tk::Vec2 u{static_cast<int>(ui % static_cast<std::size_t>(w)),
                         static_cast<int>(ui / static_cast<std::size_t>(w))};
        const long long edge =
            (u == startPos) ? 0
                            : tables.interval *
                                  static_cast<long long>(tk::Resident::terrainMoveCost(map.at(u)));
        for (const tk::Vec2& d : tk::kCardinalDirs) {
            const tk::Vec2 v = u + d;
            if (!map.inBounds(v) || !map.isWalkable(v)) continue;
            const std::size_t vi = indexOf(v);
            const long long cand = du + edge;
            if (cand < tables.sumGo[vi]) {
                tables.sumGo[vi] = cand;
                open.push({cand, vi});
            }
        }
    }

    open = std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>>();
    for (int y = std::max(0, base.minY()); y <= std::min(h - 1, base.maxY()); ++y) {
        for (int x = std::max(0, base.minX()); x <= std::min(w - 1, base.maxX()); ++x) {
            const tk::Vec2 p{x, y};
            if (!map.inBounds(p) || !map.isWalkable(p)) continue;
            const std::size_t pi = indexOf(p);
            if (tables.sumBack[pi] != 0) {
                tables.sumBack[pi] = 0;
                open.push({0, pi});
            }
        }
    }
    while (!open.empty()) {
        const QueueItem top = open.top();
        open.pop();
        const long long dv = top.first;
        const std::size_t vi = top.second;
        if (dv != tables.sumBack[vi]) continue;
        const tk::Vec2 v{static_cast<int>(vi % static_cast<std::size_t>(w)),
                         static_cast<int>(vi / static_cast<std::size_t>(w))};
        const long long edge =
            base.contains(v)
                ? 0
                : tables.interval *
                      static_cast<long long>(tk::Resident::terrainMoveCost(map.at(v)));
        for (const tk::Vec2& d : tk::kCardinalDirs) {
            const tk::Vec2 u = v + d;
            if (!map.inBounds(u) || !map.isWalkable(u)) continue;
            if (base.contains(u)) continue;
            const std::size_t ui = indexOf(u);
            const long long cand = dv + edge;
            if (cand < tables.sumBack[ui]) {
                tables.sumBack[ui] = cand;
                open.push({cand, ui});
            }
        }
    }
    return tables;
}

// 镜像 Resident::quoteTrip(..., Kind::Tree, ...) 对一棵未锁定树从初始状态的 T_trip。
long long estimateTreeTripTicks(const tk::GameMap& map, const TerrainTravelTables& tables,
                                const tk::Vec2& standPos) {
    if (!map.inBounds(standPos) || !map.isWalkable(standPos)) return -1;
    const std::size_t w = static_cast<std::size_t>(map.width());
    const std::size_t idx = static_cast<std::size_t>(standPos.y) * w +
                            static_cast<std::size_t>(standPos.x);
    if (idx >= tables.sumGo.size() || idx >= tables.sumBack.size()) return -1;
    const long long sumGo = tables.sumGo[idx];
    const long long sumBack = tables.sumBack[idx];
    if (sumGo >= kUnreachableTicks || sumBack >= kUnreachableTicks) return -1;
    const long long tGo = std::max(1LL, 0LL) + sumGo;  // fresh Resident: moveCooldown_ == 0
    const long long tWork = static_cast<long long>(
        std::max(1, tk::resourceInfo(tk::ResourceType::Tree).harvestTicks));
    const long long cdArrive =
        tables.interval *
        static_cast<long long>(tk::Resident::terrainMoveCost(map.at(standPos)));
    const long long cRet = std::max(0LL, cdArrive - tWork);
    const long long tBack = std::max(1LL, cRet) + sumBack;
    return tGo + tWork + tBack;
}

struct ScenarioCResult {
    unsigned seed = 0;
    int mapWidth = 0;
    int mapHeight = 0;
    int mapBoundaryRadius = 0;
    int tankRadius = 0;
    int targetRadius = 0;
    bool tankCoversBoundary = false;
    int boundarySatietyRequired = 0;
    int boundaryFloorTiles = 0;
    int boundaryReachableTiles = 0;
    int farthestTileX = -1;
    int farthestTileY = -1;
    long long farthestEstimatedTripTicks = -1;
    long long farthestEstimatedSatietyRequired = -1;
    int spawnX = -1;
    int spawnY = -1;
    int pressureAtStart = 0;
    bool treePlaced = false;
    bool completedRoundTrip = false;
    long long tripTicksActual = -1;
    int endSatiety = 0;
    int hpAtReturn = 0;
    std::string conditionAtReturn;
    bool enteredStarving = false;
    int minSatietyObserved = 0;
    int minHpObserved = 0;
    long long ticksRun = 0;
    long long deliveredWood = 0;
    int finalWoodStock = 0;
};

bool scenarioCSeedPass(const ScenarioCResult& r) {
    return r.tankCoversBoundary && r.completedRoundTrip && r.endSatiety >= 1 && !r.enteredStarving;
}

ScenarioCResult runScenarioCSeed(unsigned seed, const tk::GameConfig& defaults) {
    tk::GameConfig cfg = defaults;
    cfg.monster.enabled = false;  // v6 R4 隔离：单伐木工真实地形往返物理基准，不受怪物干扰
    cfg.kingdom.woodcutterCount = 1;
    cfg.kingdom.hunterCount = 0;
    cfg.kingdom.minerCount = 0;
    cfg.kingdom.builderCount = 0;
    cfg.kingdom.farmerCount = 0;
    cfg.kingdom.autonomousEconomy = false;

    Game game = tk::sim::startNewGame(cfg, seed);

    ScenarioCResult r;
    r.seed = seed;
    r.mapWidth = game.map.width();
    r.mapHeight = game.map.height();
    // v5 Step 2 已从王国层删除 BoundaryReachMetrics；场景 C 仅做真实地形最远内边界物理往返验证。
    {
        const tk::KingdomBase& b = game.kingdom.base();
        const int right = std::max(1, r.mapWidth - 2);
        const int bottom = std::max(1, r.mapHeight - 2);
        const tk::Vec2 corners[4] = {{1, 1}, {right, 1}, {1, bottom}, {right, bottom}};
        for (const tk::Vec2& c : corners) {
            const int dx = std::max(0, std::max(b.minX() - c.x, c.x - b.maxX()));
            const int dy = std::max(0, std::max(b.minY() - c.y, c.y - b.maxY()));
            r.mapBoundaryRadius = std::max(r.mapBoundaryRadius, dx + dy);
        }
        r.tankCoversBoundary = true;
    }

    if (game.residents.empty()) return r;
    const tk::Vec2 spawnPos = game.residents[0].position();
    r.spawnX = spawnPos.x;
    r.spawnY = spawnPos.y;
    const TerrainTravelTables tables =
        buildTerrainTravelTables(game.map, game.kingdom.base(), cfg.resident, spawnPos);

    const int W = game.map.width();
    const int H = game.map.height();
    long long bestTrip = -1;
    tk::Vec2 bestTile{-1, -1};
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            if (!(x == 1 || x == W - 2 || y == 1 || y == H - 2)) continue;
            const tk::Vec2 p{x, y};
            if (game.map.at(p) != tk::Tile::Floor) continue;
            ++r.boundaryFloorTiles;
            const long long estimate = estimateTreeTripTicks(game.map, tables, p);
            if (estimate < 0) continue;
            ++r.boundaryReachableTiles;
            if (estimate > bestTrip) {  // strict: ties keep first in row-major order
                bestTrip = estimate;
                bestTile = p;
            }
        }
    }
    r.farthestTileX = bestTile.x;
    r.farthestTileY = bestTile.y;
    r.farthestEstimatedTripTicks = bestTrip;
    if (bestTrip >= 0) {
        const long long drain =
            bestTrip * static_cast<long long>(std::max(0, cfg.resident.satietyDrainWork));
        const long long delta =
            drain / static_cast<long long>(std::max(1, cfg.resident.satietyCostPerPoint));
        r.farthestEstimatedSatietyRequired = delta + 1;  // fresh satietyDrainAccum_ == 0
    }

    // 清空其它资源，仅在该格放 1 棵 Natural Tree。
    if (bestTile.x >= 0) {
        std::vector<std::uint64_t> ids;
        ids.reserve(game.resources.count());
        for (const tk::Resource& resource : game.resources.all()) ids.push_back(resource.id);
        for (const std::uint64_t id : ids) game.resources.removeById(id);
        r.treePlaced = game.resources.add(tk::ResourceType::Tree, bestTile);
    }

    // 给 woodPressure = 100（Harvest）：一次 requestWoodBatch，库存 0、一批 5 -> 缺口 5/5 = 100%。
    game.kingdom.requestWoodBatch(game.wood, cfg.kingdom);
    r.pressureAtStart = game.kingdom.directive().woodPressure;

    const tk::Resident& woodcutter = game.residents[0];
    r.minSatietyObserved = woodcutter.satiety();
    r.minHpObserved = woodcutter.hp();
    int prevHp = woodcutter.hp();
    r.conditionAtReturn = conditionShort(woodcutter.condition());

    for (int t = 1; t <= 1000; ++t) {
        r.ticksRun = t;
        tk::sim::tickWorld(game, tk::InputState{}, cfg);
        const tk::Resident& resident = game.residents[0];
        const int hpNow = resident.hp();
        if (resident.satiety() < r.minSatietyObserved) r.minSatietyObserved = resident.satiety();
        if (hpNow < r.minHpObserved) r.minHpObserved = hpNow;
        const bool hpDropped = hpNow < prevHp;
        if (resident.isStarving() || resident.satiety() <= 0 || hpDropped) r.enteredStarving = true;
        prevHp = hpNow;
        if (game.woodDeliveredTotal > 0) {
            r.completedRoundTrip = true;
            r.tripTicksActual = t;
            r.endSatiety = resident.satiety();
            r.hpAtReturn = resident.hp();
            r.conditionAtReturn = conditionShort(resident.condition());
            break;
        }
    }
    if (!r.completedRoundTrip) {
        const tk::Resident& resident = game.residents[0];
        r.endSatiety = resident.satiety();
        r.hpAtReturn = resident.hp();
        r.conditionAtReturn = conditionShort(resident.condition());
    }
    r.deliveredWood = game.woodDeliveredTotal;
    r.finalWoodStock = game.wood;
    return r;
}

Json scenarioCSeedJson(const ScenarioCResult& r) {
    Json o = Json::object();
    o.set("seed", static_cast<long long>(r.seed));
    o.set("mapWidth", r.mapWidth);
    o.set("mapHeight", r.mapHeight);
    o.set("mapBoundaryRadius", r.mapBoundaryRadius);
    o.set("tankRadius", r.tankRadius);
    o.set("targetRadius", r.targetRadius);
    o.set("tankCoversBoundary", r.tankCoversBoundary);
    o.set("boundarySatietyRequired", r.boundarySatietyRequired);
    o.set("boundaryFloorTiles", r.boundaryFloorTiles);
    o.set("boundaryReachableTiles", r.boundaryReachableTiles);
    o.set("farthestTile", Json::object().set("x", r.farthestTileX).set("y", r.farthestTileY));
    o.set("farthestEstimatedTripTicks", r.farthestEstimatedTripTicks);
    o.set("farthestEstimatedSatietyRequired", r.farthestEstimatedSatietyRequired);
    o.set("spawnTile", Json::object().set("x", r.spawnX).set("y", r.spawnY));
    o.set("pressureAtStart", r.pressureAtStart);
    o.set("treePlaced", r.treePlaced);
    o.set("completedRoundTrip", r.completedRoundTrip);
    o.set("tripTicksActual", r.tripTicksActual);
    o.set("endSatiety", r.endSatiety);
    o.set("enteredStarving", r.enteredStarving);
    o.set("hpAtReturn", r.hpAtReturn);
    o.set("conditionAtReturn", r.conditionAtReturn);
    o.set("minSatietyObserved", r.minSatietyObserved);
    o.set("minHpObserved", r.minHpObserved);
    o.set("ticksRun", r.ticksRun);
    o.set("deliveredWood", r.deliveredWood);
    o.set("finalWoodStock", r.finalWoodStock);
    o.set("pass", scenarioCSeedPass(r));
    return o;
}

// ===========================================================================
// 六、场景 D：选项 B 纯边界饱食奖励自治压测（零手动输入）
// ===========================================================================
struct ScenarioDResult {
    unsigned seed = 0;
    double finalRewardScore = 0.0;
    double meanRewardScoreSteady = 0.0;
    int autoFarmsPlanned = 0;
    int farmsCompleted = 0;
    bool hitMaxFarmsCap = false;
    int finalResidents = 0;
    int populationGrown = 0;          // 固定周期外生自然新增人口数

    int roleReassignments = 0;        // 新增人口在据点内的动态转职次数
    bool hitMaxResidentsCap = false;
    double overallIdleRatio = 0.0;
    double nonFoodWorkerIdleRatio = 0.0;
    double meanSatietySteady = 0.0;
    double p10SatietySteady = 0.0;
    int minSatietyAll = 0;
    long long starvingResidentTicks = 0;
    long long weakenedResidentTicks = 0;
    int finalWood = 0;
    int finalMeat = 0;
    int finalWheat = 0;
    long long meatDeliveredTotal = 0;
    long long wheatDeliveredTotal = 0;
    std::string finalFingerprint;
    // extras (context only)
    int finalIron = 0;
    // ---- 农场观察（新模型）：待建意向是王国层状态，不是 BuildingField 实体 ----
    int finalPlannedFarms = 0;              // BuildingField 中 Planned 状态的农场实体数
    int finalUnderConstructionFarms = 0;    // BuildingField 中 UnderConstruction 的农场实体数
    int finalCompletedFarms = 0;            // BuildingField 中 Completed 的农场实体数
    int finalPendingFarmPlans = 0;          // tick 5000 仍未被 ⑥-1b 消耗的待建意向数 kingdom.pendingFarmPlans()
    int finalPendingFarmWoodRequired = 0;   // 未消耗意向按 farmWoodCost 折算的木料需求（铁需同口径乘 farmIronCost）
    std::vector<tk::Vec2> finalPendingFarmSites;  // 未消耗意向预留的农场 origin（Kingdom::pendingFarmSites()）
    int finalCommittedFarms = 0;            // pending + Planned + UnderConstruction + Completed（生产 totalFarms 同口径）
    int finalUnfinishedFarms = 0;           // pending + Planned + UnderConstruction（生产 unfinishedFarms 同口径）
    int autoFarmIntentsConsumed = 0;        // 已被 ⑥-1b 消耗并开工的意向数 = autoFarmsPlanned - finalPendingFarmPlans
    int maxFarmsObserved = 0;               // 峰值承诺农场总数（含 pending 意向；生产 totalFarms 口径）
    int maxFieldFarmsObserved = 0;          // 峰值 BuildingField 农场实体数（旧口径，仅上下文中对照）
    int maxPendingFarmPlansObserved = 0;    // 峰值待建意向数
    int maxResidentsObserved = 0;
    long long totalResidentTicksSteady = 0;
    long long totalNonFoodWorkerTicksSteady = 0;
    long long overallIdleTicksSteady = 0;
    long long nonFoodWorkerIdleTicksSteady = 0;
    long long totalResidentTicksAll = 0;
    long long overallIdleTicksAll = 0;
    double overallIdleRatioAll = 0.0;
    long long economyDecisionCount = 0;
    long long economyPlanCount = 0;
    long long economyReassignCount = 0;
    long long farmsStartedTotal = 0;
    long long woodDeliveredTotal = 0;
    long long woodSpentTotal = 0;
    int steadyRewardSamples = 0;
};

double currentKingdomReward(const Game& game, const tk::GameConfig& cfg) {
    const tk::WorldEconomyFacts facts = tk::sim::buildEconomyFacts(game, cfg);
    return game.kingdom.computeKingdomReward(facts);
}

int totalFarmsInField(const tk::BuildingField& buildings) {
    return buildings.plannedCount(tk::BuildingType::Farm) +
           buildings.underConstructionCount(tk::BuildingType::Farm) +
           buildings.completedCount(tk::BuildingType::Farm);
}

// 只读观测：把王国层待建意向预留的 origin 列表序列化为 [{"x":..,"y":..}, ...]。
Json pendingSitesJson(const std::vector<tk::Vec2>& sites) {
    Json a = Json::array();
    for (const tk::Vec2& site : sites) {
        a.push(Json::object().set("x", site.x).set("y", site.y));
    }
    return a;
}

ScenarioDResult runScenarioDSeed(unsigned seed, const tk::GameConfig& defaults) {
    tk::GameConfig cfg = defaults;
    cfg.monster.enabled = false;  // v6 R4 隔离：纯经济自治基准（无士兵），不把怪物混入食物/人口/奖励标定
    cfg.kingdom.autonomousEconomy = true;
    cfg.kingdom.builderCount = 1;
    cfg.kingdom.farmerCount = 0;

    Game game = tk::sim::startNewGame(cfg, seed);

    ScenarioDResult r;
    r.seed = seed;
    r.minSatietyAll = cfg.resident.maxSatiety;
    double steadyRewardSum = 0.0;
    int steadyRewardSamples = 0;
    double steadySatietySum = 0.0;
    long long totalSteady = 0;
    long long idleSteady = 0;
    long long nonFoodSteady = 0;
    long long nonFoodIdleSteady = 0;
    long long totalAll = 0;
    long long idleAll = 0;
    long long starvingTicks = 0;
    long long weakenedTicks = 0;
    int maxFarms = 0;            // pending + Planned + UnderConstruction + Completed
    int maxFieldFarms = 0;       // 仅 BuildingField 农场实体（旧口径）
    int maxPendingPlans = 0;     // 仅 kingdom.pendingFarmPlans()
    int maxResidents = 0;
    std::vector<double> steadySatiety;
    steadySatiety.reserve(static_cast<std::size_t>(std::min(cfg.kingdom.lv1MaxPopulationCap, 100)) * 4001u);

    for (int tick = 1; tick <= 5000; ++tick) {
        tk::sim::tickWorld(game, tk::InputState{}, cfg);  // 全程零手动按键
        const bool steady = tick >= 1000;
        for (const tk::Resident& resident : game.residents) {
            const bool idle = resident.state() == tk::ResidentState::Idle;
            ++totalAll;
            if (idle) ++idleAll;
            if (resident.role() == tk::ResidentRole::Woodcutter ||
                resident.role() == tk::ResidentRole::Miner) {
                if (steady) {
                    ++nonFoodSteady;
                    if (idle) ++nonFoodIdleSteady;
                }
            }
            if (resident.condition() == tk::ResidentCondition::Starving) {
                ++starvingTicks;
            } else if (resident.condition() == tk::ResidentCondition::Weakened) {
                ++weakenedTicks;
            }
            const int satiety = resident.satiety();
            if (satiety < r.minSatietyAll) r.minSatietyAll = satiety;
            if (steady) {
                ++totalSteady;
                if (idle) ++idleSteady;
                steadySatietySum += static_cast<double>(satiety);
                steadySatiety.push_back(static_cast<double>(satiety));
            }
        }
        // 新模型：待建意向与规/施/完实体同属“承诺农场”。生产 Kingdom::economyCandidates 的
        // totalFarms 与手动按键4 的工程上限都是 pending + Planned + UnderConstruction + Completed；
        // 这里按同一口径取峰值与判定上限，另存 field-only / pending-only 两个分量便于核对。
        const int fieldFarmsNow = totalFarmsInField(game.buildings);
        const int pendingNow = game.kingdom.pendingFarmPlans();
        const int farmsNow = fieldFarmsNow + pendingNow;
        if (farmsNow > maxFarms) maxFarms = farmsNow;
        if (fieldFarmsNow > maxFieldFarms) maxFieldFarms = fieldFarmsNow;
        if (pendingNow > maxPendingPlans) maxPendingPlans = pendingNow;
        const int residentsNow = static_cast<int>(game.residents.size());
        if (residentsNow > maxResidents) maxResidents = residentsNow;
        if (steady) {
            steadyRewardSum += currentKingdomReward(game, cfg);
            ++steadyRewardSamples;
        }
    }

    r.finalRewardScore = currentKingdomReward(game, cfg);
    r.steadyRewardSamples = steadyRewardSamples;
    r.meanRewardScoreSteady =
        steadyRewardSamples > 0 ? steadyRewardSum / static_cast<double>(steadyRewardSamples) : 0.0;
    r.autoFarmsPlanned = game.totalFarmsAutoPlanned;
    r.farmsCompleted = game.farmsCompletedTotal;
    r.hitMaxFarmsCap = maxFarms >= cfg.kingdom.maxFarmsCap;
    r.finalResidents = static_cast<int>(game.residents.size());
    r.populationGrown = game.totalPopulationGrown;
    r.roleReassignments = game.totalRoleReassignments;
    r.hitMaxResidentsCap = maxResidents >= cfg.kingdom.lv1MaxPopulationCap;
    r.overallIdleRatio = totalSteady > 0
                             ? static_cast<double>(idleSteady) / static_cast<double>(totalSteady)
                             : 0.0;
    r.nonFoodWorkerIdleRatio =
        nonFoodSteady > 0
            ? static_cast<double>(nonFoodIdleSteady) / static_cast<double>(nonFoodSteady)
            : 0.0;
    r.meanSatietySteady = totalSteady > 0
                              ? steadySatietySum / static_cast<double>(totalSteady)
                              : 0.0;
    r.p10SatietySteady = percentile(steadySatiety, 0.10);
    r.starvingResidentTicks = starvingTicks;
    r.weakenedResidentTicks = weakenedTicks;
    r.finalWood = game.wood;
    r.finalMeat = game.meat;
    r.finalWheat = game.wheat;
    r.finalIron = game.iron;
    r.meatDeliveredTotal = game.meatDeliveredTotal;
    r.wheatDeliveredTotal = game.wheatDeliveredTotal;
    r.finalFingerprint = tk::sim::fingerprintHex(game);
    r.finalPlannedFarms = game.buildings.plannedCount(tk::BuildingType::Farm);
    r.finalUnderConstructionFarms = game.buildings.underConstructionCount(tk::BuildingType::Farm);
    r.finalCompletedFarms = game.buildings.completedCount(tk::BuildingType::Farm);
    r.finalPendingFarmPlans = game.kingdom.pendingFarmPlans();
    r.finalPendingFarmWoodRequired = game.kingdom.pendingFarmWoodRequired(cfg.building);
    r.finalPendingFarmSites = game.kingdom.pendingFarmSites();
    r.finalUnfinishedFarms =
        r.finalPendingFarmPlans + r.finalPlannedFarms + r.finalUnderConstructionFarms;
    r.finalCommittedFarms = r.finalUnfinishedFarms + r.finalCompletedFarms;
    r.autoFarmIntentsConsumed = r.autoFarmsPlanned - r.finalPendingFarmPlans;
    r.maxFarmsObserved = maxFarms;
    r.maxFieldFarmsObserved = maxFieldFarms;
    r.maxPendingFarmPlansObserved = maxPendingPlans;
    r.maxResidentsObserved = maxResidents;
    r.totalResidentTicksSteady = totalSteady;
    r.totalNonFoodWorkerTicksSteady = nonFoodSteady;
    r.overallIdleTicksSteady = idleSteady;
    r.nonFoodWorkerIdleTicksSteady = nonFoodIdleSteady;
    r.totalResidentTicksAll = totalAll;
    r.overallIdleTicksAll = idleAll;
    r.overallIdleRatioAll =
        totalAll > 0 ? static_cast<double>(idleAll) / static_cast<double>(totalAll) : 0.0;
    r.economyDecisionCount = game.kingdom.economyDecisionCount();
    r.economyPlanCount = game.kingdom.economyPlanCount();
    r.economyReassignCount = game.kingdom.economyReassignCount();
    r.farmsStartedTotal = game.farmsStartedTotal;
    r.woodDeliveredTotal = game.woodDeliveredTotal;
    r.woodSpentTotal = game.woodSpentTotal;
    return r;
}

Json scenarioDSeedJson(const ScenarioDResult& r, const std::string* repeatFingerprint) {
    Json o = Json::object();
    o.set("seed", static_cast<long long>(r.seed));
    o.set("finalRewardScore", r.finalRewardScore);
    o.set("meanRewardScoreSteady", r.meanRewardScoreSteady);
    o.set("autoFarmsPlanned", r.autoFarmsPlanned);  // 累计自治立项意向数（保留旧字段名）
    o.set("autoFarmIntents", r.autoFarmsPlanned);   // 显式别名：语义同 totalFarmsAutoPlanned，是意向不是实体
    o.set("farmsCompleted", r.farmsCompleted);
    o.set("hitMaxFarmsCap", r.hitMaxFarmsCap);
    o.set("finalResidents", r.finalResidents);
    o.set("populationGrown", r.populationGrown);
    o.set("roleReassignments", r.roleReassignments);
    o.set("hitMaxResidentsCap", r.hitMaxResidentsCap);
    o.set("overallIdleRatio", r.overallIdleRatio);
    o.set("nonFoodWorkerIdleRatio", r.nonFoodWorkerIdleRatio);
    o.set("meanSatietySteady", r.meanSatietySteady);
    o.set("p10SatietySteady", r.p10SatietySteady);
    o.set("minSatietyAll", r.minSatietyAll);
    o.set("starvingResidentTicks", r.starvingResidentTicks);
    o.set("weakenedResidentTicks", r.weakenedResidentTicks);
    o.set("finalWood", r.finalWood);
    o.set("finalMeat", r.finalMeat);
    o.set("finalWheat", r.finalWheat);
    o.set("meatDeliveredTotal", r.meatDeliveredTotal);
    o.set("wheatDeliveredTotal", r.wheatDeliveredTotal);
    o.set("finalFingerprint", r.finalFingerprint);
    if (repeatFingerprint != nullptr) {
        o.set("repeatFinalFingerprint", *repeatFingerprint);
        o.set("determinismPass", r.finalFingerprint == *repeatFingerprint);
    }
    // extras (context only)
    o.set("finalIron", r.finalIron);
    o.set("autoFarmIntentsConsumed", r.autoFarmIntentsConsumed);
    o.set("farmsStartedTotal", r.farmsStartedTotal);
    o.set("finalPlannedFarms", r.finalPlannedFarms);
    o.set("finalUnderConstructionFarms", r.finalUnderConstructionFarms);
    o.set("finalCompletedFarms", r.finalCompletedFarms);
    o.set("finalPendingFarmPlans", r.finalPendingFarmPlans);
    o.set("finalPendingFarmWoodRequired", r.finalPendingFarmWoodRequired);
    o.set("finalPendingFarmSites", pendingSitesJson(r.finalPendingFarmSites));
    o.set("finalUnfinishedFarms", r.finalUnfinishedFarms);
    o.set("finalCommittedFarms", r.finalCommittedFarms);
    o.set("maxFarmsObserved", r.maxFarmsObserved);
    o.set("maxFieldFarmsObserved", r.maxFieldFarmsObserved);
    o.set("maxPendingFarmPlansObserved", r.maxPendingFarmPlansObserved);
    o.set("maxResidentsObserved", r.maxResidentsObserved);
    o.set("totalResidentTicksSteady", r.totalResidentTicksSteady);
    o.set("totalNonFoodWorkerTicksSteady", r.totalNonFoodWorkerTicksSteady);
    o.set("overallIdleTicksSteady", r.overallIdleTicksSteady);
    o.set("nonFoodWorkerIdleTicksSteady", r.nonFoodWorkerIdleTicksSteady);
    o.set("overallIdleRatioAll", r.overallIdleRatioAll);
    o.set("economyDecisionCount", r.economyDecisionCount);
    o.set("economyPlanCount", r.economyPlanCount);
    o.set("economyReassignCount", r.economyReassignCount);
    o.set("farmsStartedTotal", r.farmsStartedTotal);
    o.set("woodDeliveredTotal", r.woodDeliveredTotal);
    o.set("woodSpentTotal", r.woodSpentTotal);
    return o;
}

// ===========================================================================
// 六·二、场景 E：v5 Step 2 400 人口自主胜利长程标定（零手动输入，最多 55000 tick）
// ===========================================================================
struct ScenarioEResult {
    unsigned seed = 0;
    bool victory = false;
    long long ticksRun = 0;
    long long victoryTick = 0;
    int finalResidents = 0;
    int maxResidents = 0;
    int finalHousingCapacity = 100;
    int housesPlanned = 0;
    int housesCompleted = 0;
    int farmsPlanned = 0;                 // game.totalFarmsAutoPlanned：累计自治农场立项意向数（别名 autoFarmIntents）
    int farmsStarted = 0;                 // game.farmsStartedTotal：累计开工（= 已消耗意向数，D/E 零手动输入）
    int farmsCompleted = 0;               // 停止时 BuildingField 完工农场数
    int farmsCompletedTotal = 0;          // game.farmsCompletedTotal 累计完工观测
    int housesStarted = 0;                // game.housesStartedTotal（上下文）
    int autoFarmIntentsConsumed = 0;      // = farmsPlanned - finalPendingFarmPlans
    int finalPlannedFarms = 0;
    int finalUnderConstructionFarms = 0;
    int finalPendingFarmPlans = 0;        // 停止时仍未被 ⑥-1b 消耗的待建意向数
    int finalPendingFarmWoodRequired = 0;
    std::vector<tk::Vec2> finalPendingFarmSites;  // 未消耗意向预留 origin
    int finalUnfinishedFarms = 0;         // pending + Planned + UnderConstruction
    int finalCommittedFarms = 0;          // pending + Planned + UnderConstruction + Completed
    int maxCommittedFarmsObserved = 0;    // 全程 tick 末峰值（含 pending）
    int maxPendingFarmPlansObserved = 0;  // 全程 tick 末峰值待建意向数
    int totalPopulationGrown = 0;
    int totalRoleReassignments = 0;
    int totalDismissals = 0;
    int starveDeaths = 0;
    int homelessDeaths = 0;
    int finalWood = 0;
    int finalIron = 0;
    int finalWheat = 0;
    int finalMeat = 0;
    int remainingOreReserve = 0;
    double finalReward = 0.0;
    std::string finalFingerprint;
};

ScenarioEResult runScenarioESeed(unsigned seed, const tk::GameConfig& defaults, int maxTicks = 55000) {
    tk::GameConfig cfg = defaults;
    cfg.monster.enabled = false;  // v6 R4 隔离：400 人胜利长程基准（无士兵），不把怪物混入人口/奖励标定
    cfg.kingdom.autonomousEconomy = true;
    cfg.kingdom.builderCount = 1;
    cfg.kingdom.farmerCount = 0;

    Game game = tk::sim::startNewGame(cfg, seed);
    ScenarioEResult r;
    r.seed = seed;
    r.maxResidents = static_cast<int>(game.residents.size());
    int maxCommittedFarms = 0;
    int maxPendingPlans = 0;

    for (int tick = 1; tick <= maxTicks; ++tick) {
        tk::sim::tickWorld(game, tk::InputState{}, cfg);
        r.ticksRun = tick;
        const int n = static_cast<int>(game.residents.size());
        if (n > r.maxResidents) r.maxResidents = n;
        // 农场观察（新模型）：待建意向计入承诺农场总数，与生产 Kingdom::economyCandidates 的
        // totalFarms = pending + Planned + UnderConstruction + Completed 同口径。
        const int pendingNow = game.kingdom.pendingFarmPlans();
        const int committedNow = totalFarmsInField(game.buildings) + pendingNow;
        if (committedNow > maxCommittedFarms) maxCommittedFarms = committedNow;
        if (pendingNow > maxPendingPlans) maxPendingPlans = pendingNow;
        if (game.victory) break;
    }

    r.victory = game.victory;
    r.victoryTick = static_cast<long long>(game.victoryTick);
    r.finalResidents = static_cast<int>(game.residents.size());
    r.finalHousingCapacity = game.buildings.totalHousingCapacity(game.kingdom.base(), cfg.building);
    r.housesPlanned = game.totalHousesAutoPlanned;
    r.housesCompleted = game.buildings.completedCount(tk::BuildingType::House);
    r.housesStarted = game.housesStartedTotal;
    r.farmsPlanned = game.totalFarmsAutoPlanned;
    r.farmsStarted = game.farmsStartedTotal;
    r.farmsCompleted = game.buildings.completedCount(tk::BuildingType::Farm);
    r.farmsCompletedTotal = game.farmsCompletedTotal;
    r.finalPlannedFarms = game.buildings.plannedCount(tk::BuildingType::Farm);
    r.finalUnderConstructionFarms = game.buildings.underConstructionCount(tk::BuildingType::Farm);
    r.finalPendingFarmPlans = game.kingdom.pendingFarmPlans();
    r.finalPendingFarmWoodRequired = game.kingdom.pendingFarmWoodRequired(cfg.building);
    r.finalPendingFarmSites = game.kingdom.pendingFarmSites();
    r.finalUnfinishedFarms =
        r.finalPendingFarmPlans + r.finalPlannedFarms + r.finalUnderConstructionFarms;
    r.finalCommittedFarms = r.finalUnfinishedFarms + r.farmsCompleted;
    r.autoFarmIntentsConsumed = r.farmsPlanned - r.finalPendingFarmPlans;
    r.maxCommittedFarmsObserved = maxCommittedFarms;
    r.maxPendingFarmPlansObserved = maxPendingPlans;
    r.totalPopulationGrown = game.totalPopulationGrown;
    r.totalRoleReassignments = game.totalRoleReassignments;
    r.totalDismissals = game.totalDismissals;
    r.starveDeaths = game.totalStarveDeaths;
    r.homelessDeaths = game.totalHomelessDeaths;
    r.finalWood = game.wood;
    r.finalIron = game.iron;
    r.finalWheat = game.wheat;
    r.finalMeat = game.meat;
    r.remainingOreReserve = game.map.totalOreReserve();
    r.finalReward = currentKingdomReward(game, cfg);
    r.finalFingerprint = tk::sim::fingerprintHex(game);
    return r;
}

Json scenarioESeedJson(const ScenarioEResult& r, const std::string* repeatFingerprint) {
    Json o = Json::object();
    o.set("seed", static_cast<long long>(r.seed));
    o.set("victory", r.victory);
    o.set("ticksRun", r.ticksRun);
    o.set("victoryTick", r.victoryTick);
    o.set("finalResidents", r.finalResidents);
    o.set("maxResidents", r.maxResidents);
    o.set("finalHousingCapacity", r.finalHousingCapacity);
    o.set("housesPlanned", r.housesPlanned);
    o.set("housesCompleted", r.housesCompleted);
    o.set("housesStartedTotal", r.housesStarted);
    // 农场口径（新模型）：farmsPlanned 是累计自治立项意向数（保留旧字段名），不是实体数。
    o.set("farmsPlanned", r.farmsPlanned);
    o.set("autoFarmIntents", r.farmsPlanned);
    o.set("autoFarmIntentsConsumed", r.autoFarmIntentsConsumed);
    o.set("farmsStartedTotal", r.farmsStarted);
    o.set("farmsCompleted", r.farmsCompleted);
    o.set("farmsCompletedTotal", r.farmsCompletedTotal);
    o.set("finalPlannedFarms", r.finalPlannedFarms);
    o.set("finalUnderConstructionFarms", r.finalUnderConstructionFarms);
    o.set("finalPendingFarmPlans", r.finalPendingFarmPlans);
    o.set("finalPendingFarmWoodRequired", r.finalPendingFarmWoodRequired);
    o.set("finalPendingFarmSites", pendingSitesJson(r.finalPendingFarmSites));
    o.set("finalUnfinishedFarms", r.finalUnfinishedFarms);
    o.set("finalCommittedFarms", r.finalCommittedFarms);
    o.set("maxCommittedFarmsObserved", r.maxCommittedFarmsObserved);
    o.set("maxPendingFarmPlansObserved", r.maxPendingFarmPlansObserved);
    o.set("totalPopulationGrown", r.totalPopulationGrown);
    o.set("totalRoleReassignments", r.totalRoleReassignments);
    o.set("totalDismissals", r.totalDismissals);
    o.set("starveDeaths", r.starveDeaths);
    o.set("homelessDeaths", r.homelessDeaths);
    o.set("finalWood", r.finalWood);
    o.set("finalIron", r.finalIron);
    o.set("finalWheat", r.finalWheat);
    o.set("finalMeat", r.finalMeat);
    o.set("remainingOreReserve", r.remainingOreReserve);
    o.set("finalReward", r.finalReward);
    o.set("finalFingerprint", r.finalFingerprint);
    if (repeatFingerprint != nullptr) {
        o.set("repeatFinalFingerprint", *repeatFingerprint);
        o.set("determinismPass", r.finalFingerprint == *repeatFingerprint);
    }
    return o;
}

// ===========================================================================
// 七、CLI 与四赛道总编排
// ===========================================================================
void printUsage(const char* program) {
    std::cout << "sim_bench - headless multi-scenario balance benchmark (Round 4/5 baseline)\n"
                 "Usage:\n  "
              << program
              << " [--out <jsonPath>]\n\n"
                 "  --out <jsonPath>  write UTF-8 JSON baseline to file and print a concise summary table to stdout\n"
                 "                    (without --out the JSON is written to stdout)\n"
                 "  -h, --help        show this help\n\n"
                 "Fixed seeds: 7, 13, 42, 101, 2026. Scenarios: A single-hunter feeding 3 woodcutters; "
                 "B pre-completed 3x3 farm fixture + 1 farmer feeding 6 woodcutters (bypasses construction pipeline); "
                 "C real-terrain 50x50 boundary round-trip physics; D option-B pure boundary-satiety reward autonomous "
                 "economy (zero manual keys, farm observation includes kingdom.pendingFarmPlans()); E 400-pop autonomous "
                 "victory up to 55000 ticks (must truly win on 5/5 seeds and replay identically).\n"
                 "  --v5-only         run only scenario E (5 seeds + seed 7 replay) and print its table\n"
                 "  --trace-e <seed>  print a periodic scenario-E trace for one seed (farm column includes Pend)\n"
                 "Exit code 0 = all scenarios ran and JSON was emitted; balance gate results are reported in JSON "
                 "without failing the process (baseline measurement round). Nonzero only on CLI/IO/determinism failure.\n";
}

// 每条赛道内部各种子（含 D 的 seed 7 复跑）彼此完全独立：各自 new 一个 Game、各自 Rng。
// 用 std::thread 并行跑不同种子，只共享只读 defaults 与纯函数代码；结果按任务下标落位，
// 因此 JSON 的顺序与单线程逐位一致（同种子同状态指纹）。墙钟耗时约等于最慢单种子。
template <typename Result, typename Runner>
std::vector<Result> runInParallel(const std::vector<unsigned>& taskSeeds, Runner runner) {
    std::vector<Result> results(taskSeeds.size());
    std::vector<std::thread> workers;
    workers.reserve(taskSeeds.size());
    for (std::size_t i = 0; i < taskSeeds.size(); ++i) {
        workers.emplace_back([&results, &taskSeeds, &runner, i]() {
            results[i] = runner(taskSeeds[i]);
        });
    }
    for (std::thread& worker : workers) worker.join();
    return results;
}

int runBench(int argc, char** argv) {
    std::string outPath;
    bool v5Only = false;
    unsigned traceSeed = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--out") {
            if (i + 1 >= argc) {
                std::cerr << "sim_bench: --out requires a path\n";
                return 2;
            }
            outPath = argv[++i];
        } else if (arg == "--v5-only") {
            v5Only = true;
        } else if (arg == "--trace-e" && i + 1 < argc) {
            traceSeed = static_cast<unsigned>(std::stoul(argv[++i]));
        } else if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        } else {
            std::cerr << "sim_bench: unknown argument: " << arg << "\n";
            printUsage(argv[0]);
            return 2;
        }
    }

    const tk::GameConfig defaults;  // include/config.h defaults; never modified
    const std::array<unsigned, 5> seeds = {7u, 13u, 42u, 101u, 2026u};
    const auto benchStart = std::chrono::steady_clock::now();

    if (traceSeed != 0) {
        tk::GameConfig cfg = defaults;
        cfg.monster.enabled = false;  // v6 R4 隔离：--trace-e 与场景 E 同口径（纯经济，无怪物）
        cfg.kingdom.autonomousEconomy = true;
        cfg.kingdom.builderCount = 1;
        cfg.kingdom.farmerCount = 0;
        Game game = tk::sim::startNewGame(cfg, traceSeed);
        // farm 列：Pend = kingdom.pendingFarmPlans()（待建意向，不是建筑实体）；P/U/C = BuildingField 农场规/施/完。
        // 覆盖与场景 E 相同的 55000 tick 上限；未胜利时也在最后一 tick 打印一行，便于看残余意向。
        constexpr int kTraceMaxTicks = 55000;
        std::printf("tick  pop/cap  civ/W/H/M/B/F  farm(Pend/P/U/C) house(P/U/C) wood/iron/wheat/meat oreLf  pW/pF/pI  starvD/homelD  act\n");
        for (int t = 1; t <= kTraceMaxTicks; ++t) {
            tk::sim::tickWorld(game, tk::InputState{}, cfg);
            if (t % 2000 == 0 || game.victory || t == kTraceMaxTicks) {
                const tk::ThreeGroupSummaries s = game.group.summarize(cfg.kingdom, cfg.resident);
                const auto& rc = s.workers.roleCounts;
                const char* act = game.kingdom.lastEconomyDecision().has_value()
                                      ? tk::kingdomActionName(game.kingdom.lastEconomyDecision()->chosen)
                                      : "-";
                std::printf("%5d %3zu/%-3d  %3d/%d/%d/%d/%d/%-2d  %2d/%d/%d/%-2d   %d/%d/%-3d      %3d/%3d/%4d/%3d  %4d  %3d/%3d/%3d  %4d/%-4d      %s\n",
                            t, game.residents.size(),
                            game.buildings.totalHousingCapacity(game.kingdom.base(), cfg.building),
                            s.civilians.base.headcount, rc[0], rc[1], rc[2], rc[3], rc[4],
                            game.kingdom.pendingFarmPlans(),
                            game.buildings.plannedCount(tk::BuildingType::Farm),
                            game.buildings.underConstructionCount(tk::BuildingType::Farm),
                            game.buildings.completedCount(tk::BuildingType::Farm),
                            game.buildings.plannedCount(tk::BuildingType::House),
                            game.buildings.underConstructionCount(tk::BuildingType::House),
                            game.buildings.completedCount(tk::BuildingType::House),
                            game.wood, game.iron, game.wheat, game.meat, game.map.totalOreReserve(),
                            game.kingdom.directive().woodPressure,
                            game.kingdom.directive().foodPressure,
                            game.kingdom.directive().ironPressure,
                            game.totalStarveDeaths, game.totalHomelessDeaths, act);
                if (game.victory) break;
            }
        }
        return 0;
    }

    if (v5Only) {
        std::cerr << "[sim_bench] scenario E (v5-only): 400-pop autonomous victory, 5 seeds (+ seed 7 replay) (parallel)...\n";
        const std::vector<unsigned> eTaskSeeds = {7u, 13u, 42u, 101u, 2026u, 7u};
        std::vector<ScenarioEResult> eAll = runInParallel<ScenarioEResult>(
            eTaskSeeds, [&defaults](unsigned seed) { return runScenarioESeed(seed, defaults); });
        std::vector<ScenarioEResult> eResults(eAll.begin(), eAll.begin() + static_cast<std::ptrdiff_t>(seeds.size()));
        const ScenarioEResult& eReplay = eAll[seeds.size()];
        const bool eDetPass = eResults[0].finalFingerprint == eReplay.finalFingerprint;
        int victories = 0;
        std::cout << "[Scenario E] v5 Step 2 400-pop autonomous victory | max 55000 ticks | zero manual input\n";
        std::printf("%-5s %-7s %7s %5s %5s %5s %6s %5s %5s %6s %6s %5s %5s %5s %5s %7s %s\n",
                    "seed", "victory", "ticks", "pop", "maxP", "cap", "house", "farm", "reass",
                    "starvD", "homelD", "wood", "iron", "wheat", "oreLf", "reward", "fp16");
        for (const ScenarioEResult& r : eResults) {
            if (r.victory) ++victories;
            // house = 完工/累计规划；farmDn/Int = 累计完工/累计自治意向；farmSt = 累计开工（=已消耗意向）；farmPend = 停止时未消耗意向。
            std::printf("%-5u %-7s %7lld %5d %5d %5d %3d/%-3d %2d/%-2d %6d %8d %5d %6d %6d %5d %5d %5d %5d %7.4f %s\n",
                        r.seed, r.victory ? "YES" : "NO", r.ticksRun, r.finalResidents, r.maxResidents,
                        r.finalHousingCapacity, r.housesCompleted, r.housesPlanned, r.farmsCompleted,
                        r.farmsPlanned, r.farmsStarted, r.finalPendingFarmPlans, r.totalRoleReassignments,
                        r.starveDeaths, r.homelessDeaths, r.finalWood, r.finalIron, r.finalWheat,
                        r.remainingOreReserve, r.finalReward, r.finalFingerprint.c_str());
        }
        std::cout << "  farm columns: farmDn = completed farm entities at stop; Int = cumulative autonomous farm-plan intents registered (not entities); farmSt = cumulative farm starts (= intents consumed in 6-1b); farmPend = unconsumed pending intents at stop.\n";
        const bool ePass = victories == static_cast<int>(eResults.size()) && eDetPass;
        const double totalMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - benchStart).count();
        std::cout << "  victory: " << victories << "/5 | determinism seed 7: "
                  << (eDetPass ? "PASS" : "FAIL") << " (" << eResults[0].finalFingerprint << " vs "
                  << eReplay.finalFingerprint << ") | gate E -> " << (ePass ? "PASS" : "FAIL")
                  << " | wall=" << std::fixed << std::setprecision(0) << totalMs << " ms\n";
        return eDetPass ? 0 : 3;
    }

    const std::vector<unsigned> seedList(seeds.begin(), seeds.end());

    // ---- Scenario A（5 seeds 并行；各 Game 完全独立）----
    std::cerr << "[sim_bench] scenario A: 1 hunter feeding 3 woodcutters, 5 seeds x 4000 ticks (parallel seeds)...\n";
    const auto tA0 = std::chrono::steady_clock::now();
    std::vector<ScenarioAResult> aResults = runInParallel<ScenarioAResult>(
        seedList, [&defaults](unsigned seed) { return runScenarioASeed(seed, defaults); });
    const double aMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tA0).count();

    // ---- Scenario B ----
    std::cerr << "[sim_bench] scenario B: 1 completed 3x3 farm + farmer feeding 6 woodcutters, 5 seeds x 4000 ticks (parallel seeds)...\n";
    const auto tB0 = std::chrono::steady_clock::now();
    std::vector<ScenarioBResult> bResults = runInParallel<ScenarioBResult>(
        seedList, [&defaults](unsigned seed) { return runScenarioBSeed(seed, defaults); });
    const double bMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tB0).count();

    // ---- Scenario C ----
    std::cerr << "[sim_bench] scenario C: real-terrain boundary round-trip physics, 5 seeds (parallel seeds)...\n";
    const auto tC0 = std::chrono::steady_clock::now();
    std::vector<ScenarioCResult> cResults = runInParallel<ScenarioCResult>(
        seedList, [&defaults](unsigned seed) { return runScenarioCSeed(seed, defaults); });
    const double cMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tC0).count();

    // ---- Scenario D（5 seeds + seed 7 独立复跑 = 6 个任务并行）----
    std::cerr << "[sim_bench] scenario D: autonomous economy, 5 seeds x 5000 ticks (+ seed 7 determinism replay) (parallel seeds)...\n";
    const auto tD0 = std::chrono::steady_clock::now();
    const std::vector<unsigned> dTaskSeeds = {7u, 13u, 42u, 101u, 2026u, 7u};
    std::vector<ScenarioDResult> dAll = runInParallel<ScenarioDResult>(
        dTaskSeeds, [&defaults](unsigned seed) { return runScenarioDSeed(seed, defaults); });
    std::vector<ScenarioDResult> dResults(dAll.begin(), dAll.begin() + static_cast<std::ptrdiff_t>(seeds.size()));
    const ScenarioDResult& dReplay = dAll[seeds.size()];
    const bool determinismPass = dResults[0].finalFingerprint == dReplay.finalFingerprint;
    const double dMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tD0).count();

    // ---- Scenario E（v5 Step 2：400 人胜利 5 seeds + seed 7 复跑）----
    std::cerr << "[sim_bench] scenario E: v5 400-pop autonomous victory, 5 seeds (+ seed 7 replay) (parallel seeds)...\n";
    const auto tE0 = std::chrono::steady_clock::now();
    const std::vector<unsigned> eTaskSeeds = {7u, 13u, 42u, 101u, 2026u, 7u};
    std::vector<ScenarioEResult> eAll = runInParallel<ScenarioEResult>(
        eTaskSeeds, [&defaults](unsigned seed) { return runScenarioESeed(seed, defaults); });
    std::vector<ScenarioEResult> eResults(eAll.begin(), eAll.begin() + static_cast<std::ptrdiff_t>(seeds.size()));
    const ScenarioEResult& eReplay = eAll[seeds.size()];
    const bool eDeterminismPass = eResults[0].finalFingerprint == eReplay.finalFingerprint;
    int eVictoryCount = 0;
    for (const ScenarioEResult& r : eResults) {
        if (r.victory) ++eVictoryCount;
    }
    const bool scenarioEPass = (eVictoryCount == static_cast<int>(eResults.size())) && eDeterminismPass;
    const double eMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tE0).count();
    const double totalMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - benchStart).count();
    std::cerr << "[sim_bench] done in " << std::fixed << std::setprecision(0) << totalMs << " ms (wall; seeds run concurrently)\n";

    // ---- Aggregate vectors ----
    std::vector<double> aMeanSat, aP10Sat, aMinSat, aStarving, aHpLoss, aWorkRatio, aHunterWeak, aMeatDelivered, aMeatEaten, aFinalMeat;
    for (const ScenarioAResult& r : aResults) {
        aMeanSat.push_back(r.workerMeanSatiety);
        aP10Sat.push_back(r.workerP10Satiety);
        aMinSat.push_back(static_cast<double>(r.workerMinSatiety));
        aStarving.push_back(static_cast<double>(r.workerStarvingTicks));
        aHpLoss.push_back(static_cast<double>(r.workerHpLossTotal));
        aWorkRatio.push_back(r.workerWorkRatio);
        aHunterWeak.push_back(static_cast<double>(r.hunterWeakenedTicks));
        aMeatDelivered.push_back(static_cast<double>(r.meatDeliveredTotal));
        aMeatEaten.push_back(static_cast<double>(r.meatEatenTotal));
        aFinalMeat.push_back(static_cast<double>(r.finalMeatStock));
    }
    std::vector<double> bMeanSat, bP10Sat, bMinSat, bWorkerStarving, bFarmerStarving, bHpLoss, bWorkRatio, bSowed, bHarvested, bWheatDelivered, bWheatEaten, bFinalWheat;
    for (const ScenarioBResult& r : bResults) {
        bMeanSat.push_back(r.workerMeanSatiety);
        bP10Sat.push_back(r.workerP10Satiety);
        bMinSat.push_back(static_cast<double>(r.workerMinSatiety));
        bWorkerStarving.push_back(static_cast<double>(r.workerStarvingTicks));
        bFarmerStarving.push_back(static_cast<double>(r.farmerStarvingTicks));
        bHpLoss.push_back(static_cast<double>(r.workerHpLossTotal));
        bWorkRatio.push_back(r.workerWorkRatio);
        bSowed.push_back(static_cast<double>(r.cropsSowedTotal));
        bHarvested.push_back(static_cast<double>(r.cropsHarvestedTotal));
        bWheatDelivered.push_back(static_cast<double>(r.wheatDeliveredTotal));
        bWheatEaten.push_back(static_cast<double>(r.wheatEatenTotal));
        bFinalWheat.push_back(static_cast<double>(r.finalWheatStock));
    }
    std::vector<double> cMapR, cTankR, cTargetR, cBoundarySat, cFloorTiles, cReachableTiles, cEstTrip, cActualTrip, cEndSat, cMinSatObs;
    int cTankCoversCount = 0;
    int cCompletedCount = 0;
    int cEnteredStarvingCount = 0;
    int cPassCount = 0;
    for (const ScenarioCResult& r : cResults) {
        cMapR.push_back(static_cast<double>(r.mapBoundaryRadius));
        cTankR.push_back(static_cast<double>(r.tankRadius));
        cTargetR.push_back(static_cast<double>(r.targetRadius));
        cBoundarySat.push_back(static_cast<double>(r.boundarySatietyRequired));
        cFloorTiles.push_back(static_cast<double>(r.boundaryFloorTiles));
        cReachableTiles.push_back(static_cast<double>(r.boundaryReachableTiles));
        cEstTrip.push_back(static_cast<double>(r.farthestEstimatedTripTicks));
        cActualTrip.push_back(static_cast<double>(r.tripTicksActual));
        cEndSat.push_back(static_cast<double>(r.endSatiety));
        cMinSatObs.push_back(static_cast<double>(r.minSatietyObserved));
        if (r.tankCoversBoundary) ++cTankCoversCount;
        if (r.completedRoundTrip) ++cCompletedCount;
        if (r.enteredStarving) ++cEnteredStarvingCount;
        if (scenarioCSeedPass(r)) ++cPassCount;
    }
    std::vector<double> dFinalReward, dMeanReward, dAutoFarms, dFarmsCompleted, dFinalResidents, dPopulationGrown, dRoleReassignments;
    std::vector<double> dOverallIdle, dNonFoodIdle, dMeanSatSteady, dP10SatSteady, dMinSatAll, dStarvingTicks, dWeakenedTicks;
    std::vector<double> dFinalWood, dFinalMeat, dFinalWheat, dMeatDelivered, dWheatDelivered;
    std::vector<double> dFarmsStarted, dAutoIntentsConsumed, dPendingPlans, dPendingWood, dCommittedFarms;
    std::vector<double> dFinalPlannedFarms, dFinalUnderConstructionFarms, dFinalCompletedFarms;
    std::vector<double> dMaxFarmsObserved, dMaxFieldFarmsObserved, dMaxPendingObserved;
    int dHitMaxFarmsCount = 0;
    int dHitMaxResidentsCount = 0;
    for (const ScenarioDResult& r : dResults) {
        dFinalReward.push_back(r.finalRewardScore);
        dMeanReward.push_back(r.meanRewardScoreSteady);
        dAutoFarms.push_back(static_cast<double>(r.autoFarmsPlanned));
        dFarmsCompleted.push_back(static_cast<double>(r.farmsCompleted));
        dAutoIntentsConsumed.push_back(static_cast<double>(r.autoFarmIntentsConsumed));
        dPendingPlans.push_back(static_cast<double>(r.finalPendingFarmPlans));
        dPendingWood.push_back(static_cast<double>(r.finalPendingFarmWoodRequired));
        dCommittedFarms.push_back(static_cast<double>(r.finalCommittedFarms));
        dFinalPlannedFarms.push_back(static_cast<double>(r.finalPlannedFarms));
        dFinalUnderConstructionFarms.push_back(static_cast<double>(r.finalUnderConstructionFarms));
        dFinalCompletedFarms.push_back(static_cast<double>(r.finalCompletedFarms));
        dMaxFarmsObserved.push_back(static_cast<double>(r.maxFarmsObserved));
        dMaxFieldFarmsObserved.push_back(static_cast<double>(r.maxFieldFarmsObserved));
        dMaxPendingObserved.push_back(static_cast<double>(r.maxPendingFarmPlansObserved));
        dFinalResidents.push_back(static_cast<double>(r.finalResidents));
        dPopulationGrown.push_back(static_cast<double>(r.populationGrown));
        dRoleReassignments.push_back(static_cast<double>(r.roleReassignments));
        dOverallIdle.push_back(r.overallIdleRatio);
        dNonFoodIdle.push_back(r.nonFoodWorkerIdleRatio);
        dMeanSatSteady.push_back(r.meanSatietySteady);
        dP10SatSteady.push_back(r.p10SatietySteady);
        dMinSatAll.push_back(static_cast<double>(r.minSatietyAll));
        dStarvingTicks.push_back(static_cast<double>(r.starvingResidentTicks));
        dWeakenedTicks.push_back(static_cast<double>(r.weakenedResidentTicks));
        dFinalWood.push_back(static_cast<double>(r.finalWood));
        dFinalMeat.push_back(static_cast<double>(r.finalMeat));
        dFinalWheat.push_back(static_cast<double>(r.finalWheat));
        dMeatDelivered.push_back(static_cast<double>(r.meatDeliveredTotal));
        dWheatDelivered.push_back(static_cast<double>(r.wheatDeliveredTotal));
        dFarmsStarted.push_back(static_cast<double>(r.farmsStartedTotal));
        if (r.hitMaxFarmsCap) ++dHitMaxFarmsCount;
        if (r.hitMaxResidentsCap) ++dHitMaxResidentsCount;
    }

    // ---- Gate evaluation ----
    bool aAllSeedsPass = true;
    for (const ScenarioAResult& r : aResults) aAllSeedsPass = aAllSeedsPass && scenarioASeedPass(r);
    const double aMeanSatMean = meanOrZero(aMeanSat);
    const double aP10Mean = meanOrZero(aP10Sat);
    const double aStarvingMean = meanOrZero(aStarving);
    const double aHpLossMean = meanOrZero(aHpLoss);
    const double aWorkRatioMean = meanOrZero(aWorkRatio);
    const bool aAggregatePass = aMeanSatMean >= 50.0 && aP10Mean >= 35.0 && aStarvingMean == 0.0 &&
                                aHpLossMean == 0.0 && aWorkRatioMean >= 0.30;
    const bool scenarioAPass = aAllSeedsPass && aAggregatePass;

    bool bAllSeedsPass = true;
    for (const ScenarioBResult& r : bResults) bAllSeedsPass = bAllSeedsPass && scenarioBSeedPass(r);
    const double bMeanSatMean = meanOrZero(bMeanSat);
    const double bP10Mean = meanOrZero(bP10Sat);
    const double bWorkerStarvingMean = meanOrZero(bWorkerStarving);
    const double bFarmerStarvingMean = meanOrZero(bFarmerStarving);
    const double bHpLossMean = meanOrZero(bHpLoss);
    const double bWorkRatioMean = meanOrZero(bWorkRatio);
    const bool bAggregatePass = bMeanSatMean >= 60.0 && bP10Mean >= 45.0 &&
                                bWorkerStarvingMean == 0.0 && bFarmerStarvingMean == 0.0 &&
                                bHpLossMean == 0.0 && bWorkRatioMean >= 0.35;
    const bool scenarioBPass = bAllSeedsPass && bAggregatePass;

    const bool scenarioCPass = cPassCount == static_cast<int>(cResults.size());
    const bool scenarioDDeterminismPass = determinismPass;
    // 全量门控 = A/B/C 平衡门槛 + D 确定性 + E 真实 5/5 胜利且确定性；不放宽任何既有阈值。
    const bool allBalanceGatesPass =
        scenarioAPass && scenarioBPass && scenarioCPass && scenarioDDeterminismPass && scenarioEPass;

    // ---- Build JSON ----
    Json root = Json::object();
    root.set("round", 7);
    root.set("experimentId", "tank-kingdom-food-autoloop");
    root.set("tool", "sim_bench");
    root.set("toolSource", "tools/sim_bench.cpp");
    root.set("seeds", Json::array().push(7).push(13).push(42).push(101).push(2026));
    root.set("configSnapshot", makeConfigSnapshot(defaults));
    root.set("methodology", makeMethodology());

    // Scenario A JSON
    {
        Json o = Json::object();
        o.set("name", "A: single hunter feeding 3 working woodcutters");
        o.set("ticks", 4000);
        o.set("steadyWindow", Json::array().push(1000).push(4000));
        Json overrides = Json::object();
        overrides.set("kingdom.woodcutterCount", 3);
        overrides.set("kingdom.hunterCount", 1);
        overrides.set("kingdom.minerCount", 0);
        overrides.set("kingdom.builderCount", 0);
        overrides.set("kingdom.farmerCount", 0);
        overrides.set("kingdom.autonomousEconomy", false);
        overrides.set("monster.enabled", false);
        overrides.set("resource.species.Tree.initialCount", 40);
        overrides.set("resource.species.Tree.naturalCap", 40);
        overrides.set("resource.species.Tree.respawnIntervalTicks", 10);
        overrides.set("resource.species.Tree.minSpacing", 2);
        o.set("configOverrides", overrides);
        o.set("workload", "At stage 1 of every tick: if kingdom.demand().woodPressure < 50 then requestWoodBatch (demandWood=true). Animal species and all food/hunter/satiety parameters keep default config.h values.");
        Json perSeed = Json::array();
        for (const ScenarioAResult& r : aResults) perSeed.push(scenarioASeedJson(r));
        o.set("perSeed", perSeed);
        Json agg = Json::object();
        agg.set("workerMeanSatiety", describe(aMeanSat));
        agg.set("workerP10Satiety", describe(aP10Sat));
        agg.set("workerMinSatiety", describe(aMinSat));
        agg.set("workerStarvingTicks", describe(aStarving));
        agg.set("workerHpLossTotal", describe(aHpLoss));
        agg.set("workerWorkRatio", describe(aWorkRatio));
        agg.set("hunterWeakenedTicks", describe(aHunterWeak));
        agg.set("meatDeliveredTotal", describe(aMeatDelivered));
        agg.set("meatEatenTotal", describe(aMeatEaten));
        agg.set("finalMeatStock", describe(aFinalMeat));
        o.set("aggregate", agg);
        Json gate = Json::object();
        gate.set("perSeedAllPass", aAllSeedsPass);
        gate.set("aggregateMeanPass", aAggregatePass);
        gate.set("thresholds", Json::object()
                                   .set("workerMeanSatietyMin", 50.0)
                                   .set("workerP10SatietyMin", 35.0)
                                   .set("workerStarvingTicksMax", 0)
                                   .set("workerHpLossTotalMax", 0)
                                   .set("workerWorkRatioMin", 0.30));
        gate.set("aggregateValues", Json::object()
                                        .set("workerMeanSatietyMean", aMeanSatMean)
                                        .set("workerP10SatietyMean", aP10Mean)
                                        .set("workerStarvingTicksMean", aStarvingMean)
                                        .set("workerHpLossTotalMean", aHpLossMean)
                                        .set("workerWorkRatioMean", aWorkRatioMean));
        o.set("gate", gate);
        o.set("pass", scenarioAPass);
        root.set("scenarioA", o);
    }

    // Scenario B JSON
    {
        Json o = Json::object();
        o.set("name", "B: single completed 3x3 farm + 1 farmer feeding 6 working woodcutters");
        o.set("ticks", 4000);
        o.set("steadyWindow", Json::array().push(1000).push(4000));
        Json overrides = Json::object();
        overrides.set("kingdom.woodcutterCount", 6);
        overrides.set("kingdom.hunterCount", 0);
        overrides.set("kingdom.minerCount", 0);
        overrides.set("kingdom.builderCount", 0);
        overrides.set("kingdom.farmerCount", 1);
        overrides.set("kingdom.autonomousEconomy", false);
        overrides.set("monster.enabled", false);
        overrides.set("resource.species.Tree.initialCount", 50);
        overrides.set("resource.species.Tree.naturalCap", 50);
        overrides.set("resource.species.Tree.respawnIntervalTicks", 8);
        overrides.set("resource.species.Tree.minSpacing", 2);
        o.set("configOverrides", overrides);
        o.set("openingStock", Json::object().set("wood", 0).set("meat", 0).set("iron", 0).set("wheat", 0));
        o.set("fixtureBypassesConstructionPipeline", true);
        o.set("workload", "At stage 1 of every tick: if kingdom.demand().woodPressure < 50 then requestWoodBatch (demandWood=true). PRE-COMPLETED FIXTURE: one 3x3 Farm is placed directly through the BuildingField API at findSiteNearBase(map, base, farmWidth, farmHeight) and driven to Completed before tick 1; it does not register a kingdom pending-farm intent, does not go through 6-1b atomic deduction of 10 wood + 10 iron/start, and no Builder constructs it. All farm/wheat/farmer/satiety parameters keep default config.h values.");
        Json placements = Json::array();
        for (const ScenarioBResult& r : bResults) {
            Json f = Json::object();
            f.set("seed", static_cast<long long>(r.seed));
            f.set("placed", r.farmPlaced);
            f.set("originX", r.farmOriginX);
            f.set("originY", r.farmOriginY);
            f.set("statusAtStart", r.farmStatusAtStart);
            f.set("emptyCropTilesAtStart", r.farmEmptyTilesAtStart);
            f.set("completedFarmsFinal", r.completedFarmsFinal);
            placements.push(f);
        }
        o.set("farmPlacements", placements);
        Json perSeed = Json::array();
        for (const ScenarioBResult& r : bResults) perSeed.push(scenarioBSeedJson(r));
        o.set("perSeed", perSeed);
        Json agg = Json::object();
        agg.set("workerMeanSatiety", describe(bMeanSat));
        agg.set("workerP10Satiety", describe(bP10Sat));
        agg.set("workerMinSatiety", describe(bMinSat));
        agg.set("workerStarvingTicks", describe(bWorkerStarving));
        agg.set("farmerStarvingTicks", describe(bFarmerStarving));
        agg.set("workerHpLossTotal", describe(bHpLoss));
        agg.set("workerWorkRatio", describe(bWorkRatio));
        agg.set("cropsSowedTotal", describe(bSowed));
        agg.set("cropsHarvestedTotal", describe(bHarvested));
        agg.set("wheatDeliveredTotal", describe(bWheatDelivered));
        agg.set("wheatEatenTotal", describe(bWheatEaten));
        agg.set("finalWheatStock", describe(bFinalWheat));
        o.set("aggregate", agg);
        Json gate = Json::object();
        gate.set("perSeedAllPass", bAllSeedsPass);
        gate.set("aggregateMeanPass", bAggregatePass);
        gate.set("thresholds", Json::object()
                                   .set("workerMeanSatietyMin", 60.0)
                                   .set("workerP10SatietyMin", 45.0)
                                   .set("workerStarvingTicksMax", 0)
                                   .set("farmerStarvingTicksMax", 0)
                                   .set("workerHpLossTotalMax", 0)
                                   .set("workerWorkRatioMin", 0.35));
        gate.set("aggregateValues", Json::object()
                                        .set("workerMeanSatietyMean", bMeanSatMean)
                                        .set("workerP10SatietyMean", bP10Mean)
                                        .set("workerStarvingTicksMean", bWorkerStarvingMean)
                                        .set("farmerStarvingTicksMean", bFarmerStarvingMean)
                                        .set("workerHpLossTotalMean", bHpLossMean)
                                        .set("workerWorkRatioMean", bWorkRatioMean));
        o.set("gate", gate);
        o.set("pass", scenarioBPass);
        root.set("scenarioB", o);
    }

    // Scenario C JSON
    {
        Json o = Json::object();
        o.set("name", "C: real-terrain 50x50 inner-boundary round-trip physics");
        o.set("maxTicksPerSeed", 1000);
        Json overrides = Json::object();
        overrides.set("kingdom.woodcutterCount", 1);
        overrides.set("kingdom.hunterCount", 0);
        overrides.set("kingdom.minerCount", 0);
        overrides.set("kingdom.builderCount", 0);
        overrides.set("kingdom.farmerCount", 0);
        overrides.set("kingdom.autonomousEconomy", false);
        overrides.set("monster.enabled", false);
        o.set("configOverrides", overrides);
        o.set("runtimeSetup", "Every seed uses its real default-generated 50x50 mountain+river map. All world resources are cleared; exactly one Natural Tree is added at farthestTile; one fresh woodcutter with satiety=100/hp=100 is at its normal spawn tile; woodPressure set to 100 via requestWoodBatch. Apart from the overrides listed in configOverrides (including monster.enabled=false to isolate this pure-economy measurement from v6 Round 4 monsters), all config values keep compiled defaults.");
        Json perSeed = Json::array();
        for (const ScenarioCResult& r : cResults) perSeed.push(scenarioCSeedJson(r));
        o.set("perSeed", perSeed);
        Json agg = Json::object();
        agg.set("mapBoundaryRadius", describe(cMapR));
        agg.set("tankRadius", describe(cTankR));
        agg.set("targetRadius", describe(cTargetR));
        agg.set("boundarySatietyRequired", describe(cBoundarySat));
        agg.set("boundaryFloorTiles", describe(cFloorTiles));
        agg.set("boundaryReachableTiles", describe(cReachableTiles));
        agg.set("farthestEstimatedTripTicks", describe(cEstTrip));
        agg.set("tripTicksActual", describe(cActualTrip));
        agg.set("endSatiety", describe(cEndSat));
        agg.set("minSatietyObserved", describe(cMinSatObs));
        agg.set("tankCoversBoundarySeeds", cTankCoversCount);
        agg.set("completedRoundTripSeeds", cCompletedCount);
        agg.set("enteredStarvingSeeds", cEnteredStarvingCount);
        o.set("aggregate", agg);
        Json gate = Json::object();
        gate.set("requiredSeeds", static_cast<int>(cResults.size()));
        gate.set("passingSeeds", cPassCount);
        gate.set("tankCoversBoundarySeeds", cTankCoversCount);
        gate.set("completedRoundTripSeeds", cCompletedCount);
        gate.set("enteredStarvingSeeds", cEnteredStarvingCount);
        gate.set("condition", "tankCoversBoundary == true && completedRoundTrip == true && endSatiety >= 1 && enteredStarving == false for every seed");
        o.set("gate", gate);
        o.set("pass", scenarioCPass);
        root.set("scenarioC", o);
    }

    // Scenario D JSON
    {
        Json o = Json::object();
        o.set("name", "D: option-B pure boundary-satiety reward autonomous economy (zero manual input)");
        o.set("ticks", 5000);
        o.set("steadyWindow", Json::array().push(1000).push(5000));
        Json overrides = Json::object();
        overrides.set("kingdom.autonomousEconomy", true);
        overrides.set("kingdom.builderCount", 1);
        overrides.set("kingdom.farmerCount", 0);
        overrides.set("monster.enabled", false);
        o.set("configOverrides", overrides);
        o.set("manualInput", "None. Every tick receives a default-constructed zero InputState{} for all 5000 ticks.");
        Json perSeed = Json::array();
        for (std::size_t i = 0; i < dResults.size(); ++i) {
            const std::string* repeat = i == 0 ? &dReplay.finalFingerprint : nullptr;
            perSeed.push(scenarioDSeedJson(dResults[i], repeat));
        }
        o.set("perSeed", perSeed);
        Json agg = Json::object();
        agg.set("finalRewardScore", describe(dFinalReward));
        agg.set("meanRewardScoreSteady", describe(dMeanReward));
        agg.set("autoFarmsPlanned", describe(dAutoFarms));
        agg.set("autoFarmIntents", describe(dAutoFarms));
        agg.set("autoFarmIntentsConsumed", describe(dAutoIntentsConsumed));
        agg.set("farmsStartedTotal", describe(dFarmsStarted));
        agg.set("farmsCompleted", describe(dFarmsCompleted));
        agg.set("finalPlannedFarms", describe(dFinalPlannedFarms));
        agg.set("finalUnderConstructionFarms", describe(dFinalUnderConstructionFarms));
        agg.set("finalCompletedFarms", describe(dFinalCompletedFarms));
        agg.set("finalPendingFarmPlans", describe(dPendingPlans));
        agg.set("finalPendingFarmWoodRequired", describe(dPendingWood));
        agg.set("finalCommittedFarms", describe(dCommittedFarms));
        agg.set("maxFarmsObserved", describe(dMaxFarmsObserved));
        agg.set("maxFieldFarmsObserved", describe(dMaxFieldFarmsObserved));
        agg.set("maxPendingFarmPlansObserved", describe(dMaxPendingObserved));
        agg.set("finalResidents", describe(dFinalResidents));
        agg.set("populationGrown", describe(dPopulationGrown));
        agg.set("roleReassignments", describe(dRoleReassignments));
        agg.set("overallIdleRatio", describe(dOverallIdle));
        agg.set("nonFoodWorkerIdleRatio", describe(dNonFoodIdle));
        agg.set("meanSatietySteady", describe(dMeanSatSteady));
        agg.set("p10SatietySteady", describe(dP10SatSteady));
        agg.set("minSatietyAll", describe(dMinSatAll));
        agg.set("starvingResidentTicks", describe(dStarvingTicks));
        agg.set("weakenedResidentTicks", describe(dWeakenedTicks));
        agg.set("finalWood", describe(dFinalWood));
        agg.set("finalMeat", describe(dFinalMeat));
        agg.set("finalWheat", describe(dFinalWheat));
        agg.set("meatDeliveredTotal", describe(dMeatDelivered));
        agg.set("wheatDeliveredTotal", describe(dWheatDelivered));
        agg.set("hitMaxFarmsCapSeeds", dHitMaxFarmsCount);
        agg.set("hitMaxResidentsCapSeeds", dHitMaxResidentsCount);
        o.set("aggregate", agg);
        Json det = Json::object();
        det.set("seed", 7);
        det.set("firstRunFinalFingerprint", dResults[0].finalFingerprint);
        det.set("secondRunFinalFingerprint", dReplay.finalFingerprint);
        det.set("bitwiseIdentical", determinismPass);
        det.set("determinismPass", determinismPass);
        o.set("determinism", det);
        o.set("determinismPass", determinismPass);
        o.set("pass", determinismPass);
        root.set("scenarioD", o);
    }

    // Scenario E JSON (v5 Step 2 400-pop victory)
    {
        Json o = Json::object();
        o.set("name", "E: v5 Step 2 400-pop autonomous victory (zero manual input, max 55000 ticks)");
        o.set("maxTicks", 55000);
        Json overrides = Json::object();
        overrides.set("kingdom.autonomousEconomy", true);
        overrides.set("kingdom.builderCount", 1);
        overrides.set("kingdom.farmerCount", 0);
        overrides.set("monster.enabled", false);
        o.set("configOverrides", overrides);
        Json perSeed = Json::array();
        for (std::size_t i = 0; i < eResults.size(); ++i) {
            const std::string* repeat = i == 0 ? &eReplay.finalFingerprint : nullptr;
            perSeed.push(scenarioESeedJson(eResults[i], repeat));
        }
        o.set("perSeed", perSeed);
        o.set("victorySeeds", eVictoryCount);
        o.set("requiredSeeds", static_cast<int>(eResults.size()));
        o.set("determinismPass", eDeterminismPass);
        o.set("determinismDetail", Json::object()
                                      .set("seed", 7)
                                      .set("firstRunFinalFingerprint", eResults[0].finalFingerprint)
                                      .set("secondRunFinalFingerprint", eReplay.finalFingerprint));
        o.set("gate", "all 5 seeds reach real Game::victory (400 alive) within maxTicks AND seed 7 replay finalFingerprint is bitwise identical");
        o.set("pass", scenarioEPass);
        root.set("scenarioE", o);
    }

    // Summary JSON
    {
        Json s = Json::object();
        s.set("scenarioAPass", scenarioAPass);
        s.set("scenarioBPass", scenarioBPass);
        s.set("scenarioCPass", scenarioCPass);
        s.set("scenarioDDeterminismPass", scenarioDDeterminismPass);
        s.set("scenarioD_determinismPass", scenarioDDeterminismPass);
        s.set("scenarioEVictorySeeds", eVictoryCount);
        s.set("scenarioE_victorySeeds", eVictoryCount);
        s.set("scenarioEDeterminismPass", eDeterminismPass);
        s.set("scenarioE_determinismPass", eDeterminismPass);
        s.set("scenarioEPass", scenarioEPass);
        s.set("scenarioE_pass", scenarioEPass);
        s.set("allBalanceGatesPass", allBalanceGatesPass);
        // Flat 5-seed aggregate scalars (means across seeds unless stated otherwise).
        s.set("scenarioA_meanSat", aMeanSatMean);
        s.set("scenarioA_p10Sat", aP10Mean);
        s.set("scenarioA_workerMinSatWorst", *std::min_element(aMinSat.begin(), aMinSat.end()));
        s.set("scenarioA_starvingTicks", aStarvingMean);
        s.set("scenarioA_starvingTicksTotal", sumOrZero(aStarving));
        s.set("scenarioA_hpLossTotal", aHpLossMean);
        s.set("scenarioA_hpLossTotalSum", sumOrZero(aHpLoss));
        s.set("scenarioA_workRatio", aWorkRatioMean);
        s.set("scenarioA_hunterWeakenedTicks", meanOrZero(aHunterWeak));
        s.set("scenarioA_meatDeliveredTotal", meanOrZero(aMeatDelivered));
        s.set("scenarioA_meatEatenTotal", meanOrZero(aMeatEaten));
        s.set("scenarioA_finalMeatStock", meanOrZero(aFinalMeat));
        s.set("scenarioA_pass", scenarioAPass);
        s.set("scenarioB_meanSat", bMeanSatMean);
        s.set("scenarioB_p10Sat", bP10Mean);
        s.set("scenarioB_workerMinSatWorst", *std::min_element(bMinSat.begin(), bMinSat.end()));
        s.set("scenarioB_starvingTicks", bWorkerStarvingMean);
        s.set("scenarioB_starvingTicksTotal", sumOrZero(bWorkerStarving));
        s.set("scenarioB_farmerStarvingTicks", bFarmerStarvingMean);
        s.set("scenarioB_farmerStarvingTicksTotal", sumOrZero(bFarmerStarving));
        s.set("scenarioB_hpLossTotal", bHpLossMean);
        s.set("scenarioB_hpLossTotalSum", sumOrZero(bHpLoss));
        s.set("scenarioB_workRatio", bWorkRatioMean);
        s.set("scenarioB_cropsSowedTotal", meanOrZero(bSowed));
        s.set("scenarioB_cropsHarvestedTotal", meanOrZero(bHarvested));
        s.set("scenarioB_wheatDeliveredTotal", meanOrZero(bWheatDelivered));
        s.set("scenarioB_wheatEatenTotal", meanOrZero(bWheatEaten));
        s.set("scenarioB_finalWheatStock", meanOrZero(bFinalWheat));
        s.set("scenarioB_pass", scenarioBPass);
        s.set("scenarioC_tankCoversBoundarySeeds", cTankCoversCount);
        s.set("scenarioC_completedRoundTripSeeds", cCompletedCount);
        s.set("scenarioC_enteredStarvingSeeds", cEnteredStarvingCount);
        s.set("scenarioC_passCount", cPassCount);
        s.set("scenarioC_tripTicksActualMean", meanOrZero(cActualTrip));
        s.set("scenarioC_tripTicksActualWorst", *std::max_element(cActualTrip.begin(), cActualTrip.end()));
        s.set("scenarioC_endSatietyMean", meanOrZero(cEndSat));
        s.set("scenarioC_endSatietyMin", *std::min_element(cEndSat.begin(), cEndSat.end()));
        s.set("scenarioC_pass", scenarioCPass);
        s.set("scenarioD_idleRatio", meanOrZero(dOverallIdle));
        s.set("scenarioD_nonFoodWorkerIdleRatio", meanOrZero(dNonFoodIdle));
        s.set("scenarioD_farmsCompleted", meanOrZero(dFarmsCompleted));
        s.set("scenarioD_farmsCompletedTotal", sumOrZero(dFarmsCompleted));
        s.set("scenarioD_autoFarmsPlanned", meanOrZero(dAutoFarms));
        s.set("scenarioD_autoFarmIntents", meanOrZero(dAutoFarms));
        s.set("scenarioD_autoFarmIntentsConsumed", meanOrZero(dAutoIntentsConsumed));
        s.set("scenarioD_farmsStartedTotal", meanOrZero(dFarmsStarted));
        s.set("scenarioD_finalPlannedFarms", meanOrZero(dFinalPlannedFarms));
        s.set("scenarioD_finalUnderConstructionFarms", meanOrZero(dFinalUnderConstructionFarms));
        s.set("scenarioD_finalCompletedFarms", meanOrZero(dFinalCompletedFarms));
        s.set("scenarioD_finalPendingFarmPlans", meanOrZero(dPendingPlans));
        s.set("scenarioD_finalPendingFarmWoodRequired", meanOrZero(dPendingWood));
        s.set("scenarioD_finalCommittedFarms", meanOrZero(dCommittedFarms));
        s.set("scenarioD_maxFarmsObserved", meanOrZero(dMaxFarmsObserved));
        s.set("scenarioD_maxFieldFarmsObserved", meanOrZero(dMaxFieldFarmsObserved));
        s.set("scenarioD_maxPendingFarmPlansObserved", meanOrZero(dMaxPendingObserved));
        s.set("scenarioD_populationGrown", meanOrZero(dPopulationGrown));
        s.set("scenarioD_populationGrownTotal", sumOrZero(dPopulationGrown));
        s.set("scenarioD_roleReassignments", meanOrZero(dRoleReassignments));
        s.set("scenarioD_roleReassignmentsTotal", sumOrZero(dRoleReassignments));
        s.set("scenarioD_finalResidents", meanOrZero(dFinalResidents));
        s.set("scenarioD_hitMaxFarmsCapSeeds", dHitMaxFarmsCount);
        s.set("scenarioD_hitMaxResidentsCapSeeds", dHitMaxResidentsCount);
        s.set("scenarioD_finalRewardScore", meanOrZero(dFinalReward));
        s.set("scenarioD_meanRewardScoreSteady", meanOrZero(dMeanReward));
        s.set("scenarioD_meanSatietySteady", meanOrZero(dMeanSatSteady));
        s.set("scenarioD_p10SatietySteady", meanOrZero(dP10SatSteady));
        s.set("scenarioD_minSatietyAllWorst", *std::min_element(dMinSatAll.begin(), dMinSatAll.end()));
        s.set("scenarioD_starvingResidentTicks", meanOrZero(dStarvingTicks));
        s.set("scenarioD_starvingResidentTicksTotal", sumOrZero(dStarvingTicks));
        s.set("scenarioD_weakenedResidentTicks", meanOrZero(dWeakenedTicks));
        s.set("scenarioD_weakenedResidentTicksTotal", sumOrZero(dWeakenedTicks));
        s.set("scenarioD_finalWood", meanOrZero(dFinalWood));
        s.set("scenarioD_finalMeat", meanOrZero(dFinalMeat));
        s.set("scenarioD_finalWheat", meanOrZero(dFinalWheat));
        s.set("scenarioD_meatDeliveredTotal", meanOrZero(dMeatDelivered));
        s.set("scenarioD_wheatDeliveredTotal", meanOrZero(dWheatDelivered));
        s.set("scenarioD_determinismPass", scenarioDDeterminismPass);
        root.set("summary", s);
    }

    const std::string jsonText = root.dump(2) + "\n";

    if (!outPath.empty()) {
        std::error_code ec;
        const std::filesystem::path p(outPath);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream file(outPath, std::ios::binary | std::ios::trunc);
        if (!file) {
            std::cerr << "sim_bench: cannot open output file: " << outPath << "\n";
            return 1;
        }
        file.write(jsonText.data(), static_cast<std::streamsize>(jsonText.size()));
        file.close();
        if (!file) {
            std::cerr << "sim_bench: failed writing output file: " << outPath << "\n";
            return 1;
        }
    } else {
        std::cout << jsonText;
    }

    // ---- Concise stdout summary table (only when --out is used; otherwise stdout is pure JSON) ----
    if (!outPath.empty()) {
        std::cout << "sim_bench | tank-kingdom-food-autoloop | round 7 calibration | config.h compiled defaults\n";
        std::cout << "seeds: 7, 13, 42, 101, 2026\n\n";

        std::cout << "[Scenario A] 1 hunter feeds 3 woodcutters | 4000 ticks | steady [1000..4000]\n";
        std::printf("%-5s %9s %8s %7s %11s %8s %9s %14s %11s %10s %9s %s\n", "seed", "meanSat", "p10Sat", "minSat", "starvingTk", "hpLoss", "workRatio", "hunterWeakTk", "meatDeliv", "meatEaten", "finalMeat", "pass");
        for (const ScenarioAResult& r : aResults) {
            std::printf("%-5u %9.3f %8.3f %7d %11lld %8lld %9.4f %14lld %11lld %10lld %9d %s\n", r.seed, r.workerMeanSatiety, r.workerP10Satiety, r.workerMinSatiety, r.workerStarvingTicks, r.workerHpLossTotal, r.workerWorkRatio, r.hunterWeakenedTicks, r.meatDeliveredTotal, r.meatEatenTotal, r.finalMeatStock, scenarioASeedPass(r) ? "PASS" : "FAIL");
        }
        std::printf("%-5s %9.3f %8.3f %7.0f %11.3f %8.3f %9.4f %14.3f %11.3f %10.3f %9.3f %s\n", "MEAN", aMeanSatMean, aP10Mean, meanOrZero(aMinSat), aStarvingMean, aHpLossMean, aWorkRatioMean, meanOrZero(aHunterWeak), meanOrZero(aMeatDelivered), meanOrZero(aMeatEaten), meanOrZero(aFinalMeat), scenarioAPass ? "PASS" : "FAIL");
        std::cout << "  gate A (every seed & aggregate mean): meanSat>=50 p10Sat>=35 starvingTicks==0 hpLoss==0 workRatio>=0.30 -> " << (scenarioAPass ? "PASS" : "FAIL") << "\n\n";

        std::cout << "[Scenario B] 1 farmer + 1 completed 3x3 farm feeds 6 woodcutters | 4000 ticks | steady [1000..4000]\n";
        std::printf("%-5s %9s %8s %7s %11s %12s %8s %9s %8s %8s %10s %10s %9s %s\n", "seed", "meanSat", "p10Sat", "minSat", "workerStarv", "farmerStarv", "hpLoss", "workRatio", "sowed", "harvest", "wheatDeliv", "wheatEaten", "finalWheat", "pass");
        for (const ScenarioBResult& r : bResults) {
            std::printf("%-5u %9.3f %8.3f %7d %11lld %12lld %8lld %9.4f %8lld %8lld %10lld %10lld %9d %s\n", r.seed, r.workerMeanSatiety, r.workerP10Satiety, r.workerMinSatiety, r.workerStarvingTicks, r.farmerStarvingTicks, r.workerHpLossTotal, r.workerWorkRatio, r.cropsSowedTotal, r.cropsHarvestedTotal, r.wheatDeliveredTotal, r.wheatEatenTotal, r.finalWheatStock, scenarioBSeedPass(r) ? "PASS" : "FAIL");
        }
        std::printf("%-5s %9.3f %8.3f %7.0f %11.3f %12.3f %8.3f %9.4f %8.3f %8.3f %10.3f %10.3f %9.3f %s\n", "MEAN", bMeanSatMean, bP10Mean, meanOrZero(bMinSat), bWorkerStarvingMean, bFarmerStarvingMean, bHpLossMean, bWorkRatioMean, meanOrZero(bSowed), meanOrZero(bHarvested), meanOrZero(bWheatDelivered), meanOrZero(bWheatEaten), meanOrZero(bFinalWheat), scenarioBPass ? "PASS" : "FAIL");
        std::cout << "  gate B (every seed & aggregate mean): meanSat>=60 p10Sat>=45 workerStarving==0 farmerStarving==0 hpLoss==0 workRatio>=0.35 -> " << (scenarioBPass ? "PASS" : "FAIL") << "\n\n";

        std::cout << "[Scenario C] real-terrain 50x50 inner-boundary round-trip | max 1000 ticks/seed\n";
        std::printf("%-5s %5s %5s %7s %7s %8s %6s %12s %11s %9s %7s %10s %8s %8s %s\n", "seed", "mapR", "tankR", "targetR", "covers", "satReq", "bound", "farthest", "estTripTk", "actualTk", "endSat", "minSatObs", "hpRet", "starved", "pass");
        for (const ScenarioCResult& r : cResults) {
            char tile[32];
            std::snprintf(tile, sizeof(tile), "(%d,%d)", r.farthestTileX, r.farthestTileY);
            std::printf("%-5u %5d %5d %7d %7s %8d %6d %12s %11lld %9lld %7d %10d %8d %8s %s\n", r.seed, r.mapBoundaryRadius, r.tankRadius, r.targetRadius, r.tankCoversBoundary ? "true" : "false", r.boundarySatietyRequired, r.boundaryReachableTiles, tile, r.farthestEstimatedTripTicks, r.tripTicksActual, r.endSatiety, r.minSatietyObserved, r.hpAtReturn, r.enteredStarving ? "true" : "false", scenarioCSeedPass(r) ? "PASS" : "FAIL");
        }
        std::cout << "  gate C: 5/5 seeds tankCoversBoundary && completedRoundTrip && endSatiety>=1 && !enteredStarving -> " << (scenarioCPass ? "PASS" : "FAIL") << " (" << cPassCount << "/5)\n\n";

        std::cout << "[Scenario D] option-B autonomous economy | zero manual input | 5000 ticks | steady [1000..5000]\n";
        std::printf("%-5s %9s %9s %8s %8s %8s %7s %8s %5s %8s %8s %7s %9s %8s %8s %7s %5s %8s %8s %8s %7s %7s %7s %8s %9s %s\n", "seed", "finalRwd", "meanRwd", "autoInt", "started", "pending", "farmDn", "hitFarmCap", "res", "natGrow", "reassign", "hitResCap", "idleRatio", "nonFoodIdle", "meanSat", "p10Sat", "minSat", "starvTk", "weakTk", "finalWood", "finalMeat", "finalWheat", "meatDeliv", "wheatDeliv", "fingerprint6", "fp16");
        for (const ScenarioDResult& r : dResults) {
            const std::string fplast = r.finalFingerprint.size() > 6 ? r.finalFingerprint.substr(r.finalFingerprint.size() - 6) : r.finalFingerprint;
            // autoInt = 累计自治立项意向数；started = 累计开工（=已消耗意向）；pending = tick 5000 未消耗意向；farmDn = 累计完工。
            std::printf("%-5u %9.4f %9.4f %8d %8lld %8d %7d %8s %5d %8d %8d %7s %9.4f %8.4f %8.3f %7.3f %5d %8lld %8lld %8d %7d %7d %7lld %8lld %9s %s\n", r.seed, r.finalRewardScore, r.meanRewardScoreSteady, r.autoFarmsPlanned, r.farmsStartedTotal, r.finalPendingFarmPlans, r.farmsCompleted, r.hitMaxFarmsCap ? "true" : "false", r.finalResidents, r.populationGrown, r.roleReassignments, r.hitMaxResidentsCap ? "true" : "false", r.overallIdleRatio, r.nonFoodWorkerIdleRatio, r.meanSatietySteady, r.p10SatietySteady, r.minSatietyAll, r.starvingResidentTicks, r.weakenedResidentTicks, r.finalWood, r.finalMeat, r.finalWheat, r.meatDeliveredTotal, r.wheatDeliveredTotal, fplast.c_str(), r.finalFingerprint.c_str());
        }
        std::cout << "  farm columns: autoInt = cumulative autonomous farm-plan intents registered (totalFarmsAutoPlanned, not entities); started = cumulative farm starts (= intents consumed in 6-1b); pending = unconsumed intents at tick 5000; farmDn = cumulative completions. hitFarmCap uses committed farms = pending + Planned + UnderConstruction + Completed.\n";
        std::cout << "  determinism D seed 7: first=" << dResults[0].finalFingerprint << " second=" << dReplay.finalFingerprint << " -> " << (determinismPass ? "PASS (bitwise identical)" : "FAIL") << "\n";
        std::cout << "  fingerprints (full 16 hex) are in JSON perSeed[].finalFingerprint.\n\n";

        std::cout << "[Scenario E] v5 Step 2 400-pop autonomous victory | max 55000 ticks | zero manual input\n";
        std::printf("%-5s %-7s %7s %5s %5s %5s %7s %10s %6s %8s %5s %6s %6s %5s %5s %5s %5s %7s %s\n",
                    "seed", "victory", "ticks", "pop", "maxP", "cap", "house", "farmDn/Int", "farmSt", "farmPend", "reass",
                    "starvD", "homelD", "wood", "iron", "wheat", "oreLf", "reward", "fp16");
        for (const ScenarioEResult& r : eResults) {
            // house = 完工/累计规划；farmDn/Int = 累计完工/累计自治意向；farmSt = 累计开工（=已消耗意向）；farmPend = 停止时未消耗意向。
            std::printf("%-5u %-7s %7lld %5d %5d %5d %3d/%-3d %2d/%-2d %6d %8d %5d %6d %6d %5d %5d %5d %5d %7.4f %s\n",
                        r.seed, r.victory ? "YES" : "NO", r.ticksRun, r.finalResidents, r.maxResidents,
                        r.finalHousingCapacity, r.housesCompleted, r.housesPlanned, r.farmsCompleted,
                        r.farmsPlanned, r.farmsStarted, r.finalPendingFarmPlans, r.totalRoleReassignments,
                        r.starveDeaths, r.homelessDeaths, r.finalWood, r.finalIron, r.finalWheat,
                        r.remainingOreReserve, r.finalReward, r.finalFingerprint.c_str());
        }
        std::cout << "  farm columns: farmDn = completed farm entities at stop; Int = cumulative autonomous farm-plan intents registered (not entities); farmSt = cumulative farm starts (= intents consumed in 6-1b); farmPend = unconsumed pending intents at stop.\n";
        std::cout << "  gate E: " << eVictoryCount << "/5 victory | determinism seed 7: "
                  << (eDeterminismPass ? "PASS" : "FAIL") << " -> "
                  << (scenarioEPass ? "PASS" : "FAIL") << "\n\n";

        std::cout << "Summary: scenarioAPass=" << (scenarioAPass ? "true" : "false")
                  << " scenarioBPass=" << (scenarioBPass ? "true" : "false")
                  << " scenarioCPass=" << (scenarioCPass ? "true" : "false")
                  << " scenarioDDeterminismPass=" << (scenarioDDeterminismPass ? "true" : "false")
                  << " scenarioEPass=" << (scenarioEPass ? "true" : "false")
                  << " allBalanceGatesPass=" << (allBalanceGatesPass ? "true" : "false") << "\n";
        std::cout << "Elapsed ms: A=" << std::fixed << std::setprecision(0) << aMs << " B=" << bMs << " C=" << cMs << " D=" << dMs << " E=" << eMs << " total=" << totalMs << "\n";
        std::cout << "Wrote JSON baseline: " << outPath << " (" << jsonText.size() << " bytes)\n";
    }

    // 本轮是纯基线测量：平衡门槛未过不影响进程退出码；确定性/IO 失败才返回非零。
    if (!determinismPass || !eDeterminismPass) {
        std::cerr << "sim_bench: FAIL determinism (seed 7 fingerprints differ)\n";
        return 3;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) { return runBench(argc, argv); }
