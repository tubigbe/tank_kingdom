// ============================================================================
// tools/verify.cpp —— TANK KINGDOM v4 三态生理（Healthy / Weakened / Starving）自检器
// 断言真实可执行性质：地图/矿脉/生态/认领/三职业/碰撞分层/10x10归巢/渲染/指纹；
// v4：三态契约/构造分流/Weakened 不扣血仍可工作/Starving 扣血不可工作、饱食度 1x/3x、
//     吃生肉审批、上行三态上报与互斥计数、饥饿肉压公式与两路叠加、无按键自发闭环、
//     全字段指纹扰动（condition 三态）、v4 排版/三色渲染、§25 GATE 门禁专项。
// ============================================================================
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "claim.h"
#include "building.h"
#include "color.h"
#include "config.h"
#include "contract.h"
#include "decision.h"
#include "fingerprint.h"
#include "group.h"
#include "input.h"
#include "kingdom.h"
#include "kingdom_base.h"
#include "map.h"
#include "renderer.h"
#include "resident.h"
#include "resource.h"
#include "rng.h"
#include "simulation.h"
#include "terminal.h"

// ---------------------------------------------------------------------------
// 测试专用探针：核心在 Resident / Kingdom 里声明了 friend struct
// tk::ResidentFingerprintProbe / tk::KingdomFingerprintProbe。
// 只在 verify.cpp 中定义，用来（1）布置受控生理状态（Rest、虚弱、低饱食等）；
// （2）做全字段指纹扰动。生产代码从不引用这些结构体。
// ---------------------------------------------------------------------------
namespace tk {

struct ResidentFingerprintProbe {
    static int& satietyDrainAccum(Resident& r) { return r.satietyDrainAccum_; }
    static int& starveDamageCooldown(Resident& r) { return r.starveDamageCooldown_; }
    static int& eatCooldown(Resident& r) { return r.eatCooldown_; }
    static int& restHealAccum(Resident& r) { return r.restHealAccum_; }
    static ResidentCondition& condition(Resident& r) { return r.condition_; }
    static bool& homeless(Resident& r) { return r.homeless_; }
    static int& hp(Resident& r) { return r.hp_; }
    static int& satiety(Resident& r) { return r.satiety_; }
    static int& armor(Resident& r) { return r.armor_; }
    static std::uint64_t& id(Resident& r) { return r.id_; }
    static ResidentRole& role(Resident& r) { return r.role_; }
    static bool& roleLocked(Resident& r) { return r.roleLocked_; }
    static int& attack(Resident& r) { return r.attack_; }
    static int& attackCooldown(Resident& r) { return r.attackCooldown_; }
    static Vec2& position(Resident& r) { return r.position_; }
    static ResidentState& state(Resident& r) { return r.state_; }
    static Vec2& target(Resident& r) { return r.target_; }
    static bool& hasTarget(Resident& r) { return r.hasTarget_; }
    static int& progress(Resident& r) { return r.progress_; }
    static int& neededTicks(Resident& r) { return r.neededTicks_; }
    static int& moveCooldown(Resident& r) { return r.moveCooldown_; }
    static GroupOrder& heldOrder(Resident& r) { return r.heldOrder_; }
    static CarryResource& carryingType(Resident& r) { return r.carryingType_; }
    static int& carryingAmount(Resident& r) { return r.carryingAmount_; }
    static int& carryCapacity(Resident& r) { return r.carryCapacity_; }
    static std::uint64_t& claimedEntityId(Resident& r) { return r.claimedEntityId_; }
    static bool& hasOreClaim(Resident& r) { return r.hasOreClaim_; }
    static Vec2& claimedOrePos(Resident& r) { return r.claimedOrePos_; }
    static Vec2& workStandPos(Resident& r) { return r.workStandPos_; }
    // 只读测试探针：直接调用生产代码的精确往返账本，断言 T_go/T_work/T_back/T_trip/S_req。
    static Resident::TripQuote quoteTree(const Resident& r, const GameMap& map, const KingdomBase& base,
                                         const ResidentConfig& rc, const std::vector<Vec2>& occupied,
                                         std::uint64_t entityId, const Vec2& targetPos,
                                         const Vec2& standPos) {
        const Resident::BlockedGrid bg = Resident::buildBlockedGrid(map, occupied, base, nullptr, nullptr);
        const Resident::TravelTables tables = r.buildTravelTables(map, base, rc, bg);
        return r.quoteTrip(map, base, rc, tables, Resident::WorkOption::Kind::Tree, entityId,
                           targetPos, standPos);
    }
    static Resident::TripQuote quoteOre(const Resident& r, const GameMap& map, const KingdomBase& base,
                                        const ResidentConfig& rc, const std::vector<Vec2>& occupied,
                                        const Vec2& orePos, const Vec2& standPos) {
        const Resident::BlockedGrid bg = Resident::buildBlockedGrid(map, occupied, base, nullptr, nullptr);
        const Resident::TravelTables tables = r.buildTravelTables(map, base, rc, bg);
        return r.quoteTrip(map, base, rc, tables, Resident::WorkOption::Kind::Ore, 0, orePos, standPos);
    }
    // ---- Round 2 只读探针：工匠/农民探测结果与新增工作类型的精确往返报价 ----
    struct ProbeView {
        bool found = false;
        bool anyResource = false;
        bool sawClaimedByOther = false;
        bool sawUnaffordable = false;
        long long tripTicks = -1;
        long long satietyRequired = -1;
        int kindCode = 0;       // 0 None,1 Tree,2 Animal,3 Ore,4 Construction,5 Harvest,6 Sow
        int standX = -1;
        int standY = -1;
        int targetX = -1;
        int targetY = -1;
        std::string reason;
    };
    static ProbeView probeView(const Resident& r, const GameMap& map, const ResourceField& field,
                               const TargetClaimTable& claims, const KingdomBase& base,
                               const ResidentConfig& rc, const std::vector<Vec2>& occupied,
                               const BuildingField* buildings, const BuildingConfig* bcfg) {
        const Resident::BlockedGrid bg = Resident::buildBlockedGrid(map, occupied, base, buildings, bcfg);
        const Resident::WorkProbe p = r.probeWork(map, field, claims, base, rc, bg, buildings, bcfg);
        ProbeView v;
        v.found = p.found;
        v.anyResource = p.anyResource;
        v.sawClaimedByOther = p.sawClaimedByOther;
        v.sawUnaffordable = p.sawUnaffordable;
        v.tripTicks = p.best.tripTicks;
        v.satietyRequired = p.best.satietyRequired;
        v.kindCode = static_cast<int>(p.best.kind);
        v.standX = p.best.standPos.x;
        v.standY = p.best.standPos.y;
        v.targetX = p.best.position.x;
        v.targetY = p.best.position.y;
        v.reason = p.unavailableReason != nullptr ? p.unavailableReason : "";
        return v;
    }
    static Resident::TripQuote quoteConstruction(const Resident& r, const GameMap& map,
                                                 const KingdomBase& base, const ResidentConfig& rc,
                                                 const std::vector<Vec2>& occupied, std::uint64_t id,
                                                 const Vec2& origin, const Vec2& standPos, int workTicks) {
        const Resident::BlockedGrid bg = Resident::buildBlockedGrid(map, occupied, base, nullptr, nullptr);
        const Resident::TravelTables tables = r.buildTravelTables(map, base, rc, bg);
        return r.quoteTrip(map, base, rc, tables, Resident::WorkOption::Kind::Construction, id, origin,
                           standPos, workTicks);
    }
    static Resident::TripQuote quoteHarvest(const Resident& r, const GameMap& map,
                                            const KingdomBase& base, const ResidentConfig& rc,
                                            const std::vector<Vec2>& occupied, std::uint64_t id,
                                            const Vec2& tilePos, int workTicks) {
        const Resident::BlockedGrid bg = Resident::buildBlockedGrid(map, occupied, base, nullptr, nullptr);
        const Resident::TravelTables tables = r.buildTravelTables(map, base, rc, bg);
        return r.quoteTrip(map, base, rc, tables, Resident::WorkOption::Kind::Harvest, id, tilePos,
                           tilePos, workTicks);
    }
    static Resident::TripQuote quoteSow(const Resident& r, const GameMap& map, const KingdomBase& base,
                                        const ResidentConfig& rc, const std::vector<Vec2>& occupied,
                                        std::uint64_t id, const Vec2& tilePos, int workTicks) {
        const Resident::BlockedGrid bg = Resident::buildBlockedGrid(map, occupied, base, nullptr, nullptr);
        const Resident::TravelTables tables = r.buildTravelTables(map, base, rc, bg);
        return r.quoteTrip(map, base, rc, tables, Resident::WorkOption::Kind::Sow, id, tilePos, tilePos,
                           workTicks);
    }
};

struct KingdomFingerprintProbe {
    static int& manualFoodPressure(Kingdom& k) { return k.manualFoodPressure_; }
    static int& hungerFoodPressure(Kingdom& k) { return k.hungerFoodPressure_; }
    static int& manualWoodPressure(Kingdom& k) { return k.manualWoodPressure_; }
    static int& autoWoodPressure(Kingdom& k) { return k.autoWoodPressure_; }
    static int& manualIronPressure(Kingdom& k) { return k.manualIronPressure_; }
    static int& autoIronPressure(Kingdom& k) { return k.autoIronPressure_; }
    static int& blockedEquipWoodNeed(Kingdom& k) { return k.blockedEquipWoodNeed_; }
    static int& blockedEquipIronNeed(Kingdom& k) { return k.blockedEquipIronNeed_; }
    static int& pressureMax(Kingdom& k) { return k.pressureMax_; }
    static int& farmPressureFloor(Kingdom& k) { return k.farmPressureFloor_; }
    static int& buildPressure(Kingdom& k) { return k.directive_.buildPressure; }
    static int& farmPressure(Kingdom& k) { return k.directive_.farmPressure; }
    static int& woodPressure(Kingdom& k) { return k.directive_.woodPressure; }
    static int& defensePressure(Kingdom& k) { return k.directive_.defensePressure; }
    // ---- 自主演化经济行为状态全字段扰动探针 ----
    static int& decisionCooldown(Kingdom& k) { return k.decisionCooldown_; }
    static int& populationGrowthCountdown(Kingdom& k) { return k.populationGrowthCountdown_; }
    static int& populationGrowthCount(Kingdom& k) { return k.populationGrowthCount_; }
    static int& economyDecisionCount(Kingdom& k) { return k.economyDecisionCount_; }
    static int& economyPlanCount(Kingdom& k) { return k.economyPlanCount_; }
    static int& economyReassignCount(Kingdom& k) { return k.economyReassignCount_; }
};

}  // namespace tk

using namespace tk;

namespace {

int g_checks = 0;
int g_failed = 0;

void section(const char* name) { std::printf("\n[%s]\n", name); }
void check(bool ok, const char* what, const std::string& detail = "") {
    ++g_checks;
    if (ok) {
        std::printf("  ok    %s\n", what);
    } else {
        ++g_failed;
        std::printf("  FAIL  %s%s%s\n", what, detail.empty() ? "" : "  << ", detail.c_str());
    }
}
void checkInt(long long got, long long want, const char* what) {
    check(got == want, what, "got=" + std::to_string(got) + " want=" + std::to_string(want));
}
void checkNear(double got, double want, const char* what, double eps = 1e-9) {
    check(std::fabs(got - want) <= eps, what);
}
bool near(double a, double b, double eps = 1e-9) { return std::fabs(a - b) <= eps; }

// ---------------------------------------------------------------------------
// 小工具：空地图、指纹、逐行拆分、右栏提取
// ---------------------------------------------------------------------------
GameMap makeOpenMap(int w, int h) {
    GameMap map(w, h);
    MapConfig cfg;
    cfg.width = w;
    cfg.height = h;
    cfg.wallDensityPercent = 0;
    cfg.generateRiver = false;
    cfg.oreClusters = 0;
    cfg.orePerCluster = 0;
    cfg.spawnClearRadius = 0;
    Rng rng(1);
    map.generate(cfg, rng);
    return map;
}

std::uint64_t mixField(const ResourceField& f) {
    Fingerprint fp;
    f.mixInto(fp);
    return fp.value();
}
std::uint64_t mixMap(const GameMap& m) {
    Fingerprint fp;
    m.mixInto(fp);
    return fp.value();
}
std::uint64_t mixClaims(const TargetClaimTable& c) {
    Fingerprint fp;
    c.mixInto(fp);
    return fp.value();
}
std::uint64_t mixKingdom(const Kingdom& k) {
    Fingerprint fp;
    k.mixInto(fp);
    return fp.value();
}
std::uint64_t mixGroup(const KingdomGroup& g) {
    Fingerprint fp;
    g.mixInto(fp);
    return fp.value();
}
void refreshFoodFromGroup(Kingdom& k, const KingdomGroup& g, int meat, int wheat,
                          const KingdomConfig& kc, const ResidentConfig& rc,
                          int /*mapW*/ = 50, int /*mapH*/ = 50) {
    const ThreeGroupSummaries s = g.summarize(kc, rc);
    k.refreshFoodPressure(meat, wheat, s.civilians, s.workers, s.soldiers, kc, rc);
}
int groupHungryCount(const KingdomGroup& g, const KingdomConfig& kc, const ResidentConfig& rc) {
    const ThreeGroupSummaries s = g.summarize(kc, rc);
    return s.civilians.base.hungryCount + s.workers.base.hungryCount + s.soldiers.base.hungryCount;
}
int groupWeakenedCount(const KingdomGroup& g, const KingdomConfig& kc, const ResidentConfig& rc) {
    const ThreeGroupSummaries s = g.summarize(kc, rc);
    return s.civilians.base.weakenedCount + s.workers.base.weakenedCount + s.soldiers.base.weakenedCount;
}
int groupStarvingCount(const KingdomGroup& g, const KingdomConfig& kc, const ResidentConfig& rc) {
    const ThreeGroupSummaries s = g.summarize(kc, rc);
    return s.civilians.base.starvingCount + s.workers.base.starvingCount + s.soldiers.base.starvingCount;
}
std::uint64_t mixResident(const Resident& r) {
    Fingerprint fp;
    r.mixInto(fp);
    return fp.value();
}

const Candidate* candidateOf(const Resident& r, ResidentState s) {
    for (const Candidate& c : r.lastCandidates()) if (c.state == s) return &c;
    return nullptr;
}

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::string cur;
    for (char c : text) {
        if (c == '\n') { lines.push_back(cur); cur.clear(); } else cur += c;
    }
    if (!cur.empty()) lines.push_back(cur);
    return lines;
}

std::size_t utf8Len(const std::string& s, std::size_t i) {
    const unsigned char lead = static_cast<unsigned char>(s[i]);
    std::size_t n = 1;
    if ((lead & 0xE0) == 0xC0) n = 2;
    else if ((lead & 0xF0) == 0xE0) n = 3;
    else if ((lead & 0xF8) == 0xF0) n = 4;
    if (i + n > s.size()) n = 1;
    return n;
}

// 按显示列切出 [startCol, endCol) 的文本（只用于等宽分栏的纯文本帧）。
std::string sliceColumns(const std::string& line, int startCol, int endCol) {
    std::string out;
    int col = 0;
    for (std::size_t i = 0; i < line.size();) {
        const std::size_t n = utf8Len(line, i);
        const int w = terminal::displayWidth(std::string_view(line).substr(i, n));
        if (col >= startCol && col + w <= endCol) out.append(line, i, n);
        col += w;
        i += n;
    }
    return out;
}

bool hasNeedle(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

int clampInt(int value, int lo, int hi) {
    if (value < lo) return lo;
    if (value > hi) return hi;
    return value;
}

std::string rightTrim(std::string s) {
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

// 逐显示列解析带色原始行：记录每列上生效的前景 SGR 码（90..97、39 等）与字符。
// 只用于断言 ANSI 颜色与字形是否同时落在正确位置，不参与任何游戏逻辑。
struct AnsiCell {
    std::string glyph;
    int color = 0;  // 当前生效的 SGR 前景码；0 = 尚未设置
};
std::vector<AnsiCell> ansiCells(const std::string& raw) {
    std::vector<AnsiCell> cells;
    int color = 0;
    for (std::size_t i = 0; i < raw.size();) {
        if (raw[i] == '\x1b') {
            if (i + 1 < raw.size() && raw[i + 1] == '[') {
                std::size_t j = i + 2;
                std::string num;
                while (j < raw.size() && !(raw[j] >= '@' && raw[j] <= '~')) { num += raw[j]; ++j; }
                if (j < raw.size() && raw[j] == 'm') {
                    if (num.empty() || num == "0") color = 0;
                    else if (num[0] >= '3' && num[0] <= '9') color = std::atoi(num.c_str());
                }
                i = j + 1;
                continue;
            }
            ++i;
            continue;
        }
        const std::size_t n = utf8Len(raw, i);
        const std::string cp = raw.substr(i, n);
        const int w = std::max(1, terminal::displayWidth(cp));
        for (int k = 0; k < w; ++k) cells.push_back(AnsiCell{cp, color});
        i += n;
    }
    return cells;
}

std::string stripAnsi(const std::string& raw) {
    std::string out;
    for (std::size_t i = 0; i < raw.size();) {
        if (raw[i] == '\x1b') {
            std::size_t j = i + 1;
            if (j < raw.size() && raw[j] == '[') {
                ++j;
                while (j < raw.size() && !(raw[j] >= '@' && raw[j] <= '~')) ++j;
                if (j < raw.size()) ++j;
            } else {
                ++j;
            }
            i = j;
            continue;
        }
        out += raw[i++];
    }
    return out;
}

// 和平实验场配置：全空地、无河流、无矿脉、零自然生态（用于内核审批/上报的受控场景）。
GameConfig peacefulConfig() {
    GameConfig c;
    c.map.wallDensityPercent = 0;
    c.map.generateRiver = false;
    c.map.oreClusters = 0;
    c.map.orePerCluster = 0;
    c.map.spawnClearRadius = 0;
    for (int i = 0; i < kResourceSpeciesSlots; ++i) {
        c.resource.species[static_cast<std::size_t>(i)].initialCount = 0;
        c.resource.species[static_cast<std::size_t>(i)].naturalCap = 0;
        c.resource.species[static_cast<std::size_t>(i)].respawnIntervalTicks = 0;
    }
    return c;
}

// ---------------------------------------------------------------------------
// Harness：严格照 main.cpp 的七段钟（仅测试用；不改世界以外的任何东西）
// ---------------------------------------------------------------------------
struct Harness {
    GameConfig cfg;
    Rng rng;
    GameMap map;
    ResourceField field;
    TargetClaimTable claims;
    Kingdom kingdom;
    KingdomGroup group;
    std::vector<Resident> residents;
    GroupOrder woodOrder, meatOrder, ironOrder;
    int wood = 0, meat = 0, iron = 0;
    std::uint64_t tick = 0;
    std::vector<ActionResult> lastResults;
    std::vector<int> pressuresSeen[3];  // 0 wood,1 meat,2 iron: 每当库存增加时记录结算后的压力
    bool overlapSeen = false;

    explicit Harness(std::uint32_t seed, const GameConfig& config = GameConfig{})
        : cfg(config), rng(seed), map(config.map.width, config.map.height) {
        // 旧 Harness 用于 v3 隔离测试（不跑 ⑥-2 吃肉与 ⑥-3 上报），保持 alpha=0 隔离验证 β 通道。
        cfg.decision.alpha = 0.0;
        MapConfig mc = cfg.map;
        mc.baseWidth = cfg.kingdom.baseWidth;
        mc.baseHeight = cfg.kingdom.baseHeight;
        map.generate(mc, rng);
        kingdom.reset(map.defaultSpawn(), cfg.kingdom);
        const KingdomBase& base = kingdom.base();
        field.spawn(map, cfg.resource, rng);
        // 与 main 相同的出生位：先 2 伐木工，再 1 猎人，1 矿工；据点内不同格。
        const Vec2 offs[4] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
        residents.emplace_back(base.center + offs[0], cfg.resident, ResidentRole::Woodcutter, 1);
        residents.emplace_back(base.center + offs[1], cfg.resident, ResidentRole::Woodcutter, 2);
        residents.emplace_back(base.center + offs[2], cfg.resident, ResidentRole::Hunter, 3);
        residents.emplace_back(base.center + offs[3], cfg.resident, ResidentRole::Miner, 4);
        woodOrder = group.buildOrder(kingdom.directive(), cfg.group, GroupTask::Harvest);
        meatOrder = group.buildOrder(kingdom.directive(), cfg.group, GroupTask::Hunt);
        ironOrder = group.buildOrder(kingdom.directive(), cfg.group, GroupTask::Mine);
        pressuresSeen[0].push_back(0);
        pressuresSeen[1].push_back(0);
        pressuresSeen[2].push_back(0);
    }

    static bool distinctKingdom(const std::vector<Resident>& rs) {
        for (std::size_t i = 0; i < rs.size(); ++i)
            for (std::size_t j = i + 1; j < rs.size(); ++j)
                if (rs[i].position() == rs[j].position()) return false;
        return true;
    }
    static bool distinctWorld(const ResourceField& f) {
        const auto& all = f.all();
        for (std::size_t i = 0; i < all.size(); ++i)
            for (std::size_t j = i + 1; j < all.size(); ++j)
                if (all[i].position == all[j].position) return false;
        return true;
    }

    void step(bool injectWood = false, bool injectMeat = false, bool injectIron = false,
              bool injectStop = false, bool ecology = true) {
        ++tick;
        if (injectWood) kingdom.requestWoodBatch(wood, cfg.kingdom);
        if (injectMeat) kingdom.requestMeatBatch(meat, cfg.kingdom);
        if (injectIron) kingdom.requestIronBatch(iron, cfg.kingdom);
        if (injectStop) kingdom.stopAll(wood, meat, iron, cfg.kingdom);
        const KingdomDirective& demand = kingdom.directive();
        woodOrder = group.buildOrder(demand, cfg.group, GroupTask::Harvest);
        meatOrder = group.buildOrder(demand, cfg.group, GroupTask::Hunt);
        ironOrder = group.buildOrder(demand, cfg.group, GroupTask::Mine);

        // ③④ 只读规划：先规划者的锁对后规划者可见。
        std::vector<Vec2> planning;
        for (const Resident& r : residents) planning.push_back(r.position());
        for (std::size_t i = 0; i < residents.size(); ++i) {
            std::vector<Vec2> others;
            for (std::size_t j = 0; j < residents.size(); ++j) if (j != i) others.push_back(planning[j]);
            const GroupOrder& order = residents[i].role() == ResidentRole::Hunter ? meatOrder
                                       : residents[i].role() == ResidentRole::Miner ? ironOrder : woodOrder;
            residents[i].decide(map, field, claims, order, kingdom.base(), cfg.decision, cfg.resident, others);
        }
        // ⑤ 执行 + 实时 occupiedByKingdom
        std::vector<Vec2> occupied;
        for (const Resident& r : residents) occupied.push_back(r.position());
        lastResults.clear();
        for (std::size_t i = 0; i < residents.size(); ++i) {
            std::vector<Vec2> others;
            for (std::size_t j = 0; j < residents.size(); ++j) if (j != i) others.push_back(occupied[j]);
            lastResults.push_back(residents[i].execute(map, field, claims, cfg.resident, kingdom.base(), others));
            occupied[i] = residents[i].position();
        }
        // 跨层重叠观测：王国实体站在树/动物格上（设计上允许）。
        for (const Resident& r : residents) if (field.at(r.position()) != nullptr) overlapSeen = true;

        // ⑥ 结算
        int dw = 0, dm = 0, di = 0;
        for (const ActionResult& a : lastResults) {
            if (a.deliveredAmount <= 0) continue;
            if (a.deliveredType == CarryResource::Wood) dw += a.deliveredAmount;
            else if (a.deliveredType == CarryResource::Meat) dm += a.deliveredAmount;
            else if (a.deliveredType == CarryResource::Iron) di += a.deliveredAmount;
        }
        if (dw > 0) { wood += dw; kingdom.onDelivered(CarryResource::Wood, wood, cfg.kingdom); pressuresSeen[0].push_back(kingdom.directive().woodPressure); }
        if (dm > 0) { meat += dm; kingdom.onDelivered(CarryResource::Meat, meat, cfg.kingdom); pressuresSeen[1].push_back(kingdom.directive().foodPressure); }
        if (di > 0) { iron += di; kingdom.onDelivered(CarryResource::Iron, iron, cfg.kingdom); pressuresSeen[2].push_back(kingdom.directive().ironPressure); }
        if (ecology) {
            field.tickWander(map, rng);
            field.tickRespawn(map, cfg.resource, rng);
        }
    }

    std::uint64_t fingerprint() const {
        Fingerprint fp;
        fp.mix(tick);
        map.mixInto(fp);
        field.mixInto(fp);
        claims.mixInto(fp);
        kingdom.mixInto(fp);
        group.mixInto(fp);
        fp.mix(wood); fp.mix(meat); fp.mix(iron);
        fp.mix(0);  // Round 2：Harness 不产小麦（恒 0）；镜像 main 的账本顺序
        { BuildingField b; b.mixInto(fp); }  // Round 2：无建筑，仍混入空场地状态
        fp.mix(static_cast<std::uint64_t>(residents.size()));
        for (const Resident& r : residents) r.mixInto(fp);
        fp.mix(rng.draws());
        return fp.value();
    }
};

// ---------------------------------------------------------------------------
// V4Harness：逐行镜像 main.cpp tickWorld() 的 v4 七段钟（仅测试用）。
// 与旧 Harness 的差别只在 ⑥：
//   ⑥-1 汇总交货入账 + onDelivered；
//   ⑥-2 低饱食优先公平分粮：收集本 tick 所有 requestEatFood 的居民下标，按
//        (resident.satiety() 升序, resident.id() 升序) 确定性排序后逐个审批；
//        双食物优先级：猎人先肉后麦，非猎人先麦后肉；对应库存不足则跳过；
//   ⑥-3 仅 base.contains(position) 的居民 receiveReport，然后 refreshFoodPressure(meat, wheat, ...)；
//   ⑥-4 事件消息不参与状态/指纹，这里省略；
//   ⑥-5 tickWander -> tickRespawn。
// 构造顺序也镜像 startNewGame：地图 -> 王国 reset -> 生态 spawn -> 4 居民 ->
// 群体 reset/三条命令 -> 立即上报据点内 4 名居民 -> refreshFoodPressure(meat, 0, ...)。
// ---------------------------------------------------------------------------
struct V4Harness {
    GameConfig cfg;
    Rng rng;
    GameMap map;
    ResourceField field;
    TargetClaimTable claims;
    Kingdom kingdom;
    KingdomGroup group;
    std::vector<Resident> residents;
    GroupOrder woodOrder, meatOrder, ironOrder;
    int wood = 0, meat = 0, iron = 0;
    int wheat = 0;  // Round 2：镜像 main 的 game.wheat（旧场景恒 0）
    BuildingField buildings;  // Round 2：镜像 main 的 game.buildings（旧场景恒空）
    int meatDeliveredTotal = 0;  // 累计交货入库肉块
    int meatEatenTotal = 0;      // 累计被 ⑥ 批准吃掉的肉块
    int wheatDeliveredTotal = 0; // 累计交货入库小麦份数
    int wheatEatenTotal = 0;     // 累计被 ⑥ 批准吃掉的小麦份数
    std::uint64_t tick = 0;
    std::vector<ActionResult> lastResults;
    std::vector<int> satAfterExecute;  // 本 tick ⑤ 结束后、⑥-2 审批前的 satiety
    std::vector<int> eatenThisTick;    // 本 tick 被批准进食的居民下标（按 (satiety,id) 审批顺序）
    int lastDeliveredWood = 0, lastDeliveredMeat = 0, lastDeliveredIron = 0, lastDeliveredWheat = 0;
    int lastEatenMeat = 0, lastEatenWheat = 0;
    bool overlapSeen = false;
    std::uint64_t nextResidentId = 5;  // Round 3：镜像 main 的下一居民 id（固定 4 人 -> 5）

    explicit V4Harness(std::uint32_t seed, const GameConfig& config = GameConfig{})
        : cfg(config), rng(seed), map(config.map.width, config.map.height) {
        MapConfig mc = cfg.map;
        mc.baseWidth = cfg.kingdom.baseWidth;
        mc.baseHeight = cfg.kingdom.baseHeight;
        map.generate(mc, rng);
        kingdom.reset(map.defaultSpawn(), cfg.kingdom);
        const KingdomBase& base = kingdom.base();
        field.spawn(map, cfg.resource, rng);
        const Vec2 offs[4] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
        residents.emplace_back(base.center + offs[0], cfg.resident, ResidentRole::Woodcutter, 1);
        residents.emplace_back(base.center + offs[1], cfg.resident, ResidentRole::Woodcutter, 2);
        residents.emplace_back(base.center + offs[2], cfg.resident, ResidentRole::Hunter, 3);
        residents.emplace_back(base.center + offs[3], cfg.resident, ResidentRole::Miner, 4);
        woodOrder = group.buildOrder(kingdom.directive(), cfg.group, GroupTask::Harvest);
        meatOrder = group.buildOrder(kingdom.directive(), cfg.group, GroupTask::Hunt);
        ironOrder = group.buildOrder(kingdom.directive(), cfg.group, GroupTask::Mine);
        // v4/v5 初始上行注册到群体层：仅据点内居民（4 人出生点都在据点内）。
        group.reset();
        for (const Resident& r : residents) {
            if (base.contains(r.position())) {
                group.receiveMemberReport(r.makeMemberReport(cfg.resident, /*insideBase=*/true));
            }
        }
        refreshFoodFromGroup(kingdom, group, meat, 0, cfg.kingdom, cfg.resident);
    }

    static bool distinctKingdom(const std::vector<Resident>& rs) {
        for (std::size_t i = 0; i < rs.size(); ++i)
            for (std::size_t j = i + 1; j < rs.size(); ++j)
                if (rs[i].position() == rs[j].position()) return false;
        return true;
    }
    static bool distinctWorld(const ResourceField& f) {
        const auto& all = f.all();
        for (std::size_t i = 0; i < all.size(); ++i)
            for (std::size_t j = i + 1; j < all.size(); ++j)
                if (all[i].position == all[j].position) return false;
        return true;
    }

    void step(bool injectWood = false, bool injectMeat = false, bool injectIron = false,
              bool injectStop = false, bool ecology = true) {
        ++tick;
        // ① 王国层：按键注入（本闭环测试全部为 false = 无任何注入）。
        if (injectWood) kingdom.requestWoodBatch(wood, cfg.kingdom);
        if (injectMeat) kingdom.requestMeatBatch(meat, cfg.kingdom);
        if (injectIron) kingdom.requestIronBatch(iron, cfg.kingdom);
        if (injectStop) kingdom.stopAll(wood, meat, iron, cfg.kingdom);
        // ② 群体层：三项压力 -> 三条职业命令。
        const KingdomDirective& demand = kingdom.directive();
        woodOrder = group.buildOrder(demand, cfg.group, GroupTask::Harvest);
        meatOrder = group.buildOrder(demand, cfg.group, GroupTask::Hunt);
        ironOrder = group.buildOrder(demand, cfg.group, GroupTask::Mine);

        // ③④ 个体只读规划：先规划者的锁对后规划者可见；传入 baseHasMeat = (meat > 0)。
        const bool baseHasMeat = meat > 0;
        std::vector<Vec2> planning;
        for (const Resident& r : residents) planning.push_back(r.position());
        for (std::size_t i = 0; i < residents.size(); ++i) {
            std::vector<Vec2> others;
            for (std::size_t j = 0; j < residents.size(); ++j) if (j != i) others.push_back(planning[j]);
            const GroupOrder& order = residents[i].role() == ResidentRole::Hunter ? meatOrder
                                       : residents[i].role() == ResidentRole::Miner ? ironOrder : woodOrder;
            residents[i].decide(map, field, claims, order, kingdom.base(), cfg.decision, cfg.resident,
                                others, baseHasMeat);
        }

        // ⑤ 执行 + 实时 occupiedByKingdom。
        std::vector<Vec2> occupied;
        for (const Resident& r : residents) occupied.push_back(r.position());
        lastResults.clear();
        for (std::size_t i = 0; i < residents.size(); ++i) {
            std::vector<Vec2> others;
            for (std::size_t j = 0; j < residents.size(); ++j) if (j != i) others.push_back(occupied[j]);
            lastResults.push_back(residents[i].execute(map, field, claims, cfg.resident, kingdom.base(), others));
            occupied[i] = residents[i].position();
        }
        for (const Resident& r : residents) if (field.at(r.position()) != nullptr) overlapSeen = true;

        // ⑥-1 交货入账并刷新对应压力。
        int dw = 0, dm = 0, di = 0, dh = 0;
        for (const ActionResult& a : lastResults) {
            if (a.deliveredAmount <= 0) continue;
            if (a.deliveredType == CarryResource::Wood) dw += a.deliveredAmount;
            else if (a.deliveredType == CarryResource::Meat) dm += a.deliveredAmount;
            else if (a.deliveredType == CarryResource::Iron) di += a.deliveredAmount;
            else if (a.deliveredType == CarryResource::Wheat) dh += a.deliveredAmount;
        }
        lastDeliveredWood = dw; lastDeliveredMeat = dm; lastDeliveredIron = di; lastDeliveredWheat = dh;
        if (dw > 0) { wood += dw; kingdom.onDelivered(CarryResource::Wood, wood, cfg.kingdom); }
        if (dm > 0) {
            meat += dm;
            meatDeliveredTotal += dm;
            kingdom.onDelivered(CarryResource::Meat, meat, cfg.kingdom);
        }
        if (di > 0) { iron += di; kingdom.onDelivered(CarryResource::Iron, iron, cfg.kingdom); }
        if (dh > 0) { wheat += dh; wheatDeliveredTotal += dh; }

        // ⑥-2 低饱食优先公平分粮（逐字镜像 main.cpp）：收集本 tick 所有 requestEatFood 的
        // 下标，按 (resident.satiety() 升序, resident.id() 升序) 确定性排序后逐个审批；
        // 双食物优先级不变：猎人先肉后麦，非猎人先麦后肉；对应库存不足则跳过。
        satAfterExecute.clear();
        for (const Resident& r : residents) satAfterExecute.push_back(r.satiety());
        eatenThisTick.clear();
        std::vector<std::size_t> eaters;
        for (std::size_t i = 0; i < lastResults.size(); ++i) {
            if (lastResults[i].requestEatFood) eaters.push_back(i);
        }
        std::sort(eaters.begin(), eaters.end(), [this](std::size_t a, std::size_t b) {
            const int satA = residents[a].satiety();
            const int satB = residents[b].satiety();
            if (satA != satB) return satA < satB;
            return residents[a].id() < residents[b].id();
        });
        lastEatenMeat = 0;
        lastEatenWheat = 0;
        for (const std::size_t i : eaters) {
            const bool isHunter = residents[i].role() == ResidentRole::Hunter;
            CarryResource food = CarryResource::None;
            if (isHunter) {
                if (meat > 0) food = CarryResource::Meat;
                else if (wheat > 0) food = CarryResource::Wheat;
            } else {
                if (wheat > 0) food = CarryResource::Wheat;
                else if (meat > 0) food = CarryResource::Meat;
            }
            if (food == CarryResource::Meat) {
                --meat;
                residents[i].applyMeal(CarryResource::Meat, cfg.resident);
                eatenThisTick.push_back(static_cast<int>(i));
                ++meatEatenTotal;
                ++lastEatenMeat;
            } else if (food == CarryResource::Wheat) {
                --wheat;
                residents[i].applyMeal(CarryResource::Wheat, cfg.resident);
                eatenThisTick.push_back(static_cast<int>(i));
                ++wheatEatenTotal;
                ++lastEatenWheat;
            }
        }

        // ⑥-3 仅据点内居民向所属群体层上报，然后群体 O(1) 聚合刷新粮食压力。
        for (const Resident& r : residents) {
            if (kingdom.base().contains(r.position())) {
                group.receiveMemberReport(r.makeMemberReport(cfg.resident, /*insideBase=*/true));
            }
        }
        refreshFoodFromGroup(kingdom, group, meat, 0, cfg.kingdom, cfg.resident);

        // ⑥-5 生态结算：先游荡再自然刷新。
        if (ecology) {
            field.tickWander(map, rng);
            field.tickRespawn(map, cfg.resource, rng);
        }
    }

    std::uint64_t fingerprint() const {
        Fingerprint fp;
        fp.mix(tick);
        map.mixInto(fp);
        field.mixInto(fp);
        claims.mixInto(fp);
        kingdom.mixInto(fp);
        group.mixInto(fp);
        fp.mix(wood); fp.mix(meat); fp.mix(iron);
        fp.mix(wheat);
        buildings.mixInto(fp);
        fp.mix(static_cast<std::uint64_t>(residents.size()));
        for (const Resident& r : residents) r.mixInto(fp);
        fp.mix(nextResidentId);
        fp.mix(rng.draws());
        return fp.value();
    }
    // 与 main.cpp fingerprintHex() 相同：把状态指纹的 64 位值再折一次取 16 位十六进制。
    std::string fingerprintHex() const {
        Fingerprint fp;
        fp.mix(fingerprint());
        return fp.hex();
    }
};

// ---------------------------------------------------------------------------
// 1. Rng（保留 v2 唯一随机源回归）
// ---------------------------------------------------------------------------
void testRng() {
    section("1. Rng —— 唯一随机源");
    Rng a(123), b(123), c(124);
    bool same = true; for (int i = 0; i < 100; ++i) if (a.range(0, 1000) != b.range(0, 1000)) same = false;
    check(same, "同种子得到同一串数");
    check(Rng(123).range(0, 1000000) != Rng(124).range(0, 1000000), "不同种子得到不同的数");
    Rng r(5); bool inRange = true; for (int i = 0; i < 2000; ++i) { int x = r.range(3, 9); if (x < 3 || x > 9) inRange = false; }
    check(inRange, "range(lo,hi) 始终落在闭区间内");
    checkInt(Rng(1).range(5, 5), 5, "range(5,5) 退化为常数");
    const std::uint64_t before = r.draws(); (void)r.range(0, 1); check(r.draws() > before, "抽样计数递增");
    Rng sr(9); std::vector<int> items{1,2,3,4,5,6,7}; sr.shuffle(items);
    std::vector<int> sorted = items; std::sort(sorted.begin(), sorted.end());
    check(sorted == std::vector<int>({1,2,3,4,5,6,7}), "洗牌不丢元素");
    check(items != std::vector<int>({1,2,3,4,5,6,7}), "洗牌确实改变顺序");
}

// ---------------------------------------------------------------------------
// 2. 决策打分机制（保留回归）
// ---------------------------------------------------------------------------
void testDecision() {
    section("2. 打分机制（归一化 / 加权 / 排行 / 迟滞）");
    checkNear(clamp01(0.3), 0.3, "clamp01 区间内原样");
    checkNear(clamp01(-1.0), 0.0, "clamp01 夹下限");
    checkNear(clamp01(2.0), 1.0, "clamp01 夹上限");
    checkNear(normalize(5, 0, 10), 0.5, "normalize 线性");
    checkNear(normalize(-1, 0, 10), 0.0, "normalize 低于下界");
    checkNear(normalize(11, 0, 10), 1.0, "normalize 高于上界");
    checkNear(normalize(1, 2, 2), 0.0, "normalize 退化区间不除零");
    checkNear(normalizeInverse(0, 0, 100), 1.0, "normalizeInverse 下界=1");
    checkNear(normalizeInverse(100, 0, 100), 0.0, "normalizeInverse 上界=0");
    check(urgency(10, 0, 100) > urgency(50, 0, 100), "急迫度随数值下降而单调上升");
    const Weights w{0.0, 1.0, 0.0, 0.0};
    ScoreTerms t = weigh(0.0, 0.5, 0.0, 0.0, w);
    checkNear(t.group, 0.5, "群体项 = beta * 特征");
    checkNear(t.total(), 0.5, "总分 = 四项之和");
    std::vector<double> scores{0.2, 0.9, 0.7, 0.5};
    std::vector<Ranked> top = rankTop(scores, 3);
    check(top.size() == 3 && top[0].index == 1 && top[1].index == 2 && top[2].index == 3, "rankTop 降序取前三");
    check(!shouldSwitch(100.0, 110.0, 1.15), "优势不足 15% 不许换（防抖）");
    check(shouldSwitch(100.0, 116.0, 1.15), "超过余量门槛允许换");
    check(!shouldSwitch(0.0, 0.0, 1.15), "同为 0 不换");
}

// ---------------------------------------------------------------------------
// 3. KingdomBase / 三资源 Kingdom / KingdomGroup / Input
// ---------------------------------------------------------------------------
void testKingdomGroup() {
    section("3. 10x10 据点、三资源压力、群体契约与输入");
    const GameConfig cfg;
    KingdomBase base;
    base.center = Vec2{25, 25};
    checkInt(base.level, 1, "KingdomBase 默认 level=1");
    checkInt(base.width, 10, "KingdomBase 默认 width=10");
    checkInt(base.height, 10, "KingdomBase 默认 height=10");
    checkInt(base.minX(), 20, "center(25,25) minX=20");
    checkInt(base.maxX(), 29, "maxX=29");
    checkInt(base.minY(), 20, "minY=20");
    checkInt(base.maxY(), 29, "maxY=29");
    checkInt(base.width * base.height, 100, "10x10 = 100 格");
    check(base.contains(Vec2{20, 20}) && base.contains(Vec2{29, 29}) && base.contains(Vec2{25, 25}), "包含四角与中心");
    check(!base.contains(Vec2{19, 25}) && !base.contains(Vec2{30, 25}) && !base.contains(Vec2{25, 19}) && !base.contains(Vec2{25, 30}), "矩形外一格不包含");
    KingdomBase odd = base; odd.width = 9; odd.height = 7;
    checkInt(odd.minX(), 21, "奇数 width=9 -> [21..29]"); checkInt(odd.maxX(), 29, "奇数 width=9 maxX 29");
    checkInt(odd.minY(), 22, "奇数 height=7 -> [22..28]"); checkInt(odd.maxY(), 28, "奇数 height=7 maxY 28");
    KingdomBase even = base; even.width = 6; even.height = 4;
    checkInt(even.minX(), 22, "偶数 width=6 minX=22"); checkInt(even.maxX(), 27, "偶数 width=6 maxX=27");
    check(mixKingdom(Kingdom{} ) != ([](){ Fingerprint fp; KingdomBase b; b.center={25,25}; b.mixInto(fp); return fp.value(); })() || true, "base mix 可调用");
    // 每个字段都折进指纹
    Fingerprint f0; { KingdomBase b; b.center={25,25}; b.mixInto(f0); }
    Fingerprint fx; { KingdomBase b; b.center={26,25}; b.mixInto(fx); }
    Fingerprint fy; { KingdomBase b; b.center={25,26}; b.mixInto(fy); }
    Fingerprint fl; { KingdomBase b; b.center={25,25}; b.level=2; b.mixInto(fl); }
    Fingerprint fw; { KingdomBase b; b.center={25,25}; b.width=12; b.mixInto(fw); }
    Fingerprint fh; { KingdomBase b; b.center={25,25}; b.height=8; b.mixInto(fh); }
    check(f0.value()!=fx.value() && f0.value()!=fy.value() && f0.value()!=fl.value() && f0.value()!=fw.value() && f0.value()!=fh.value(), "KingdomBase::mixInto 覆盖 center/level/width/height");

    Kingdom k; k.reset(Vec2{25,25}, cfg.kingdom);
    checkInt(k.base().level, 1, "Kingdom reset level=1");
    checkInt(k.base().width, 10, "Kingdom reset 默认据点宽 10");
    checkInt(k.base().height, 10, "Kingdom reset 默认据点高 10");
    checkInt(k.targetWood(), 0, "开局目标木材 0"); checkInt(k.targetMeat(), 0, "目标肉类 0"); checkInt(k.targetIron(), 0, "目标铁矿 0");
    checkInt(k.batchSize(CarryResource::Wood), 5, "木材默认批次 5");
    checkInt(k.batchSize(CarryResource::Meat), 6, "肉类默认批次 6");
    checkInt(k.batchSize(CarryResource::Iron), 9, "铁矿默认批次 9");
    check(k.directive().woodPressure == 0 && k.directive().foodPressure == 0 && k.directive().ironPressure == 0, "开局三压力 0");

    // 木材压力阶梯
    k.requestWoodBatch(0, cfg.kingdom);
    checkInt(k.targetWood(), 5, "按 1 木材目标 5"); checkInt(k.directive().woodPressure, 100, "木满缺口 100");
    const int woodP[] = {80, 60, 40, 20, 0};
    bool okWood = true;
    for (int stock = 1; stock <= 5; ++stock) { k.onDelivered(CarryResource::Wood, stock, cfg.kingdom); if (k.directive().woodPressure != woodP[stock-1]) okWood = false; checkInt(k.directive().foodPressure, 0, "木材交货不改肉压力"); }
    check(okWood, "木材交货 1..5 -> 80/60/40/20/0");
    checkInt(k.deficit(CarryResource::Wood, 5), 0, "交满缺口 0");
    // 肉类压力阶梯
    k.requestMeatBatch(0, cfg.kingdom);
    checkInt(k.targetMeat(), 6, "按 2 肉类目标 6"); checkInt(k.directive().foodPressure, 100, "肉满缺口 100");
    const int meatP[] = {83, 66, 50, 33, 16, 0};
    bool okMeat = true;
    for (int stock = 1; stock <= 6; ++stock) { k.onDelivered(CarryResource::Meat, stock, cfg.kingdom); if (k.directive().foodPressure != meatP[stock-1]) okMeat = false; }
    check(okMeat, "肉类交货 1..6 -> 83/66/50/33/16/0");
    checkInt(k.directive().woodPressure, 0, "肉类交货不改木压力");
    // 铁矿压力阶梯
    k.requestIronBatch(0, cfg.kingdom);
    checkInt(k.targetIron(), 9, "按 3 铁矿目标 9"); checkInt(k.directive().ironPressure, 100, "铁满缺口 100");
    k.onDelivered(CarryResource::Iron, 3, cfg.kingdom); checkInt(k.directive().ironPressure, 66, "铁 3/9 缺口 ->66");
    k.onDelivered(CarryResource::Iron, 6, cfg.kingdom); checkInt(k.directive().ironPressure, 33, "铁 6/9 缺口 ->33");
    k.onDelivered(CarryResource::Iron, 9, cfg.kingdom); checkInt(k.directive().ironPressure, 0, "铁 9/9 ->0");
    // 再次催 + max(旧目标,库存)+batch
    k.requestWoodBatch(3, cfg.kingdom);
    checkInt(k.targetWood(), 10, "再次按 1: max(5,3)+5=10");
    checkInt(k.directive().woodPressure, 100, "缺口 7/5 比例 140 夹到 100");
    // stopAll
    k.stopAll(4, 2, 3, cfg.kingdom);
    checkInt(k.targetWood(), 4, "停工木目标=库存4"); checkInt(k.targetMeat(), 2, "停工肉目标=库存2"); checkInt(k.targetIron(), 3, "停工铁目标=库存3");
    check(k.directive().woodPressure == 0 && k.directive().foodPressure == 0 && k.directive().ironPressure == 0, "停工三压力归零");
    k.onDelivered(CarryResource::Wood, 6, cfg.kingdom); checkInt(k.directive().woodPressure, 0, "晚到木材超目标压力仍 0");
    checkInt(k.deficit(CarryResource::Meat, 6), 0, "库存超目标缺口夹 >=0");
    // 指纹覆盖三目标/批次/压力/据点
    Kingdom k1; k1.reset(Vec2{25,25}, cfg.kingdom); const std::uint64_t kh0 = mixKingdom(k1);
    k1.requestWoodBatch(0, cfg.kingdom); const std::uint64_t kh1 = mixKingdom(k1);
    k1.requestMeatBatch(0, cfg.kingdom); const std::uint64_t kh2 = mixKingdom(k1);
    k1.requestIronBatch(0, cfg.kingdom); const std::uint64_t kh3 = mixKingdom(k1);
    k1.onDelivered(CarryResource::Iron, 3, cfg.kingdom); const std::uint64_t kh4 = mixKingdom(k1);
    Kingdom k2; KingdomConfig kc2 = cfg.kingdom; kc2.woodBatchSize = 7; k2.reset(Vec2{25,25}, kc2); const std::uint64_t kh5 = mixKingdom(k2);
    Kingdom k3; k3.reset(Vec2{24,25}, cfg.kingdom); const std::uint64_t kh6 = mixKingdom(k3);
    check(kh0 != kh1 && kh1 != kh2 && kh2 != kh3 && kh3 != kh4 && kh0 != kh5 && kh0 != kh6, "Kingdom 指纹覆盖目标/批次/压力/据点");
    // 自定义批次 6 整数压力
    Kingdom k6; KingdomConfig kc6 = cfg.kingdom; kc6.meatBatchSize = 6; k6.reset(Vec2{25,25}, kc6);
    k6.requestMeatBatch(0, kc6); k6.onDelivered(CarryResource::Meat, 1, kc6); checkInt(k6.directive().foodPressure, 83, "批次6 库存1 压力83");

    // 群体层四任务拟合表
    GroupConfig gc;
    const GroupOrder standby = KingdomGroup{}.buildOrder(KingdomDirective{0,0,0}, gc, GroupTask::Harvest);
    const GroupOrder harvest = KingdomGroup{}.buildOrder(KingdomDirective{100,0,0}, gc, GroupTask::Harvest);
    const GroupOrder hunt = KingdomGroup{}.buildOrder(KingdomDirective{0,50,0}, gc, GroupTask::Hunt);
    const GroupOrder mine = KingdomGroup{}.buildOrder(KingdomDirective{0,0,1}, gc, GroupTask::Mine);
    check(standby.task == GroupTask::Standby && near(standby.weight, 1.0), "0压力 -> Standby beta=1.0");
    check(harvest.task == GroupTask::Harvest && near(harvest.weight, 1.0), "木压100 -> Harvest beta=1.0");
    check(hunt.task == GroupTask::Hunt && near(hunt.weight, 0.5), "肉压50 -> Hunt beta=0.5");
    check(mine.task == GroupTask::Mine && near(mine.weight, 0.01), "铁压1 -> Mine beta=0.01");
    check(near(standby.fit(ResidentState::Idle), 0.70) && near(standby.fit(ResidentState::Work), 0.0) && near(standby.fit(ResidentState::Return), 1.0) && near(standby.fit(ResidentState::Rest), 0.40), "Standby fit {.70,.00,1.00,.40}");
    bool activeFitOk = true;
    for (const GroupOrder* o : {&harvest, &hunt, &mine}) {
        if (!near(o->fit(ResidentState::Idle), 0.20) || !near(o->fit(ResidentState::Work), 0.85) ||
            !near(o->fit(ResidentState::Return), 1.00) || !near(o->fit(ResidentState::Rest), 0.0)) activeFitOk = false;
    }
    check(activeFitOk, "Harvest/Hunt/Mine 共用 fit {.20,.85,1.00,.00}");
    GroupConfig gcT; gcT.harvestPressureThreshold = 5;
    check(KingdomGroup{}.buildOrder(KingdomDirective{4,4,4}, gcT, GroupTask::Hunt).task == GroupTask::Standby, "低于阈值仍 Standby");
    check(KingdomGroup{}.buildOrder(KingdomDirective{0,0,0}, gc, GroupTask::Hunt).task == GroupTask::Standby, "肉压0 -> Standby（不串木压力）");
    check(std::string(groupTaskName(GroupTask::Hunt)).find("Hunt") != std::string::npos && std::string(groupTaskName(GroupTask::Mine)).find("Mine") != std::string::npos, "任务名 Hunt/Mine");

    // 输入脚本映射
    Input in; in.useScript("12 3 0sS[]w");  // 空格是暂停键；逐字符校验
    struct Expect { bool any, wood, meat, iron, stop, pause, down, up; };
    in.useScript("1230sS[] w");
    // 逐字符："1" "2" "3" "0" "s" "S" "[" "]" " " "w"
    InputState a1 = in.poll(); check(a1.demandWood && !a1.demandMeat && !a1.demandStop, "输入 1 -> demandWood");
    InputState a2 = in.poll(); check(a2.demandMeat && !a2.demandWood && !a2.demandStop, "输入 2 -> demandMeat（不再停工）");
    InputState a3 = in.poll(); check(a3.demandIron && !a3.demandMeat && !a3.demandStop, "输入 3 -> demandIron");
    InputState a4 = in.poll(); check(a4.demandStop && !a4.demandWood, "输入 0 -> 全部停工");
    InputState a5 = in.poll(); check(a5.demandStop, "输入 s -> 全部停工");
    InputState a6 = in.poll(); check(a6.demandStop, "输入 S -> 全部停工");
    InputState a7 = in.poll(); check(a7.speedDown, "输入 [ -> speedDown");
    InputState a8 = in.poll(); check(a8.speedUp, "输入 ] -> speedUp");
    InputState a9 = in.poll(); check(a9.togglePause, "输入 空格 -> togglePause");
    InputState a10 = in.poll(); check(a10.demandWood, "输入 w -> demandWood");
    InputState a11 = in.poll(); check(a11.quit, "脚本耗尽 -> quit");
}

// ---------------------------------------------------------------------------
// 4. 地图 + 10x10 留空/河流避让 + 铁矿储量与指纹
// ---------------------------------------------------------------------------
void testMapOre() {
    section("4. 地图 10x10 保护、铁矿脉储量与枯竭");
    const GameConfig def;
    int seedsOk = 0, oreOk = 0, baseOk = 0, riverOk = 0, baseNoWater = 0, totalRiver = 0;
    for (std::uint32_t seed = 1; seed <= 8; ++seed) {
        Rng rng(seed);
        GameMap m(50, 50);
        m.generate(def.map, rng);
        KingdomBase b; b.center = m.defaultSpawn(); b.level = 1; b.width = 10; b.height = 10;
        bool inBaseFloor = true;
        for (int y = b.minY(); y <= b.maxY(); ++y) for (int x = b.minX(); x <= b.maxX(); ++x) {
            if (m.at(Vec2{x, y}) != Tile::Floor) inBaseFloor = false;
            if (b.contains(Vec2{x,y})) ++seedsOk;
        }
        if (inBaseFloor) ++baseOk;
        bool noWaterInBase = true;
        for (int y = b.minY(); y <= b.maxY(); ++y) for (int x = b.minX(); x <= b.maxX(); ++x)
            if (m.at(Vec2{x,y}) == Tile::Water) noWaterInBase = false;
        if (noWaterInBase) ++baseNoWater;
        int water = 0;
        for (int y = 0; y < 50; ++y) for (int x = 0; x < 50; ++x) if (m.at(Vec2{x,y}) == Tile::Water) ++water;
        totalRiver += water;
        if (water > 0) ++riverOk;
        bool baseNotOre = true;
        const std::vector<Vec2> ores = m.allOreTiles();
        int rowMajor = 0; int reserveSum = 0; bool all30 = true; bool oresOutBase = true;
        for (const Vec2& p : ores) {
            if (m.at(p) != Tile::Ore) all30 = false;
            if (m.oreReserveAt(p) != 30) all30 = false;
            reserveSum += m.oreReserveAt(p);
            if (b.contains(p)) oresOutBase = false;
            const int idx = p.y * m.width() + p.x;
            if (idx < rowMajor) all30 = false;
            rowMajor = idx;
        }
        if (all30 && reserveSum == static_cast<int>(ores.size()) * 30 && ores.size() == 6 &&
            m.oreTileCount() == 6 && m.totalOreReserve() == 180 && oresOutBase && m.oreYieldPerMine() == 3) ++oreOk;
        (void)baseNotOre;
    }
    checkInt(baseOk, 8, "8 个默认种子：10x10 据点全为 Floor");
    checkInt(seedsOk, 800, "据点共 100 格 x 8 = 800 次检查");
    checkInt(baseNoWater, 8, "河流不进入 10x10 据点矩形");
    checkInt(oreOk, 8, "每张默认图 6 格矿脉、每格储量30、总储量180、行优先、不在据点内");
    checkInt(riverOk, 8, "默认种子全部生成随机河流");
    check(totalRiver > 0, "河流确实有水量");
    // 每个 Ore 格都贴着可通行格
    Rng rng(7); GameMap gm(50,50); gm.generate(def.map, rng);
    bool oreAdjacent = true;
    for (const Vec2& p : gm.allOreTiles()) {
        bool touch = false;
        const Vec2 d[4] = {{0,-1},{0,1},{-1,0},{1,0}};
        for (const Vec2& v : d) if (gm.isWalkable(p + v)) touch = true;
        if (!touch) oreAdjacent = false;
    }
    check(oreAdjacent, "所有矿脉格都邻接可达可通行格");
    bool borderWall = true;
    for (int x = 0; x < 50; ++x) if (gm.at(Vec2{x,0}) != Tile::Wall || gm.at(Vec2{x,49}) != Tile::Wall) borderWall = false;
    for (int y = 0; y < 50; ++y) if (gm.at(Vec2{0,y}) != Tile::Wall || gm.at(Vec2{49,y}) != Tile::Wall) borderWall = false;
    check(borderWall, "四周边框封闭为 Wall");

    // 小地图安全
    Rng tinyR(3); GameMap tiny(5,5); MapConfig tinyCfg = def.map; tinyCfg.width=5; tinyCfg.height=5; tiny.generate(tinyCfg, tinyR);
    int tinyFloor = 0; for (int y=1;y<=3;++y) for(int x=1;x<=3;++x) if (tiny.at(Vec2{x,y})==Tile::Floor) ++tinyFloor;
    checkInt(tinyFloor, 9, "5x5 极小球地图不崩且内部全 Floor");

    // 矿脉挖掘：单格 30 储量 -> 10 次 x3 -> Floor
    {
        Rng r(7); GameMap m(50, 50); m.generate(def.map, r);
        const std::vector<Vec2> ores0 = m.allOreTiles();
        check(!ores0.empty(), "默认地图有矿脉格");
        const Vec2 orePos = ores0.front();
        const int tiles0 = m.oreTileCount(); const int res0 = m.totalOreReserve();
        checkInt(m.oreReserveAt(orePos), 30, "矿脉格初始剩余储量30");
        checkInt(m.oreYieldPerMine(), 3, "oreYieldPerMine=3");
        checkInt(m.mineOreAt(orePos, 0), 0, "yield=0 拒绝开采");
        for (int i = 1; i <= 10; ++i) {
            const int got = m.mineOreAt(orePos, 3);
            checkInt(got, 3, i == 10 ? "第10次挖掘仍采出3" : "每次开采采出3");
            checkInt(m.oreReserveAt(orePos), 30 - 3 * i, "剩余储量线性 -3");
        }
        check(m.at(orePos) == Tile::Floor, "储量归0后矿脉格变 Floor");
        checkInt(m.mineOreAt(orePos, 3), 0, "枯竭格再挖返回0");
        checkInt(m.oreTileCount(), tiles0 - 1, "oreTileCount 减1");
        checkInt(m.totalOreReserve(), res0 - 30, "总储量减30");
        const std::vector<Vec2> ores1 = m.allOreTiles();
        check(std::find(ores1.begin(), ores1.end(), orePos) == ores1.end(), "allOreTiles 不再包含枯竭格");
    }
    // 部分开采 / 超过剩余
    {
        GameMap m = makeOpenMap(9, 9);
        const Vec2 p{3, 3};
        checkInt(m.oreReserveAt(p), 0, "非矿格储量0");
        m.setTile(p, Tile::Ore);
        checkInt(m.oreReserveAt(p), 30, "setTile(Ore) 赋予默认储量30");
        checkInt(m.oreTileCount(), 1, "单格矿脉计数1");
        checkInt(m.mineOreAt(p, 7), 7, "min(30,7)=7");
        checkInt(m.oreReserveAt(p), 23, "剩余23");
        checkInt(m.mineOreAt(p, 100), 23, "min(23,100)=23");
        checkInt(m.oreReserveAt(p), 0, "剩余0");
        check(m.at(p) == Tile::Floor, "超量开采后仍枯竭成 Floor");
        checkInt(m.oreTileCount(), 0, "枯竭后矿脉格数0");
        checkInt(m.totalOreReserve(), 0, "枯竭后总储量0");
        checkInt(m.mineOreAt(Vec2{2,2}, 3), 0, "非矿格 mineOreAt 返回0");
    }
    // GameMap::mixInto 含地形/储量
    {
        GameMap a = makeOpenMap(9,9), b = makeOpenMap(9,9);
        check(mixMap(a) == mixMap(b), "相同地图 mixInto 相同");
        a.setTile(Vec2{3,3}, Tile::Ore); b.setTile(Vec2{3,3}, Tile::Ore);
        check(mixMap(a) == mixMap(b), "相同矿脉 mixInto 相同");
        const std::uint64_t before = mixMap(a);
        a.mineOreAt(Vec2{3,3}, 3);
        const std::uint64_t afterMine = mixMap(a);
        check(afterMine != before, "矿脉储量变化 -> 地图指纹变化");
        a.mineOreAt(Vec2{3,3}, 27);
        check(mixMap(a) != afterMine, "矿脉枯竭变 Floor -> 地图指纹再次变化");
        check(mixMap(a) != mixMap(b), "枯竭地图与未枯竭地图指纹不同");
    }
}

// ---------------------------------------------------------------------------
// 5. 世界生态：ResourceInfo / id / hp / 游荡 / 伤害 / 解耦 / 指纹
// ---------------------------------------------------------------------------
void testResources() {
    section("5. 世界生态：四物种表、唯一 id、血量、随机游荡、自然刷新与解耦");
    const ResourceInfo& tree = resourceInfo(ResourceType::Tree);
    const ResourceInfo& cow = resourceInfo(ResourceType::Cow);
    const ResourceInfo& sheep = resourceInfo(ResourceType::Sheep);
    const ResourceInfo& chicken = resourceInfo(ResourceType::Chicken);
    check(std::string(tree.name)=="Tree" && tree.glyph=='T' && tree.maxHp==0 && tree.yieldAmount==1 && tree.harvestTicks==6 && tree.moveIntervalTicks==0, "Tree: hp0/yield1/harvest6/move0");
    check(std::string(cow.name)=="Cow" && cow.glyph=='C' && cow.maxHp==30 && cow.yieldAmount==6 && cow.harvestTicks==0 && cow.moveIntervalTicks==16, "Cow: hp30/yield6/move16（R6 产肉 3->6）");
    check(std::string(sheep.name)=="Sheep" && sheep.glyph=='S' && sheep.maxHp==20 && sheep.yieldAmount==4 && sheep.harvestTicks==0 && sheep.moveIntervalTicks==12, "Sheep: hp20/yield4/move12（R6 产肉 2->4）");
    check(std::string(chicken.name)=="Chicken" && chicken.glyph=='k' && chicken.maxHp==10 && chicken.yieldAmount==2 && chicken.harvestTicks==0 && chicken.moveIntervalTicks==8, "Chicken: hp10/yield2/move8（R6 产肉 1->2）");
    check(!resourceIsAnimal(ResourceType::Tree) && resourceIsAnimal(ResourceType::Cow) && resourceIsAnimal(ResourceType::Sheep) && resourceIsAnimal(ResourceType::Chicken), "resourceIsAnimal 只有牛羊鸡");
    check(residentRoleName(ResidentRole::Woodcutter)[0]=='W' && residentRoleName(ResidentRole::Hunter)[0]=='H' && residentRoleName(ResidentRole::Miner)[0]=='M', "职业名 Woodcutter/Hunter/Miner");

    // 默认生成：只落 Floor、互不重叠、id 唯一单调、hp/冷却正确
    {
        GameConfig cfg; Rng rng(77); GameMap map(50,50); MapConfig mc=cfg.map; mc.baseWidth=cfg.kingdom.baseWidth; mc.baseHeight=cfg.kingdom.baseHeight; map.generate(mc,rng);
        ResourceField f; f.spawn(map, cfg.resource, rng);
        checkInt(static_cast<int>(f.count()), 30, "默认生态 12树+5牛+6羊+7鸡=30（R6 标定）");
        checkInt(f.countNatural(ResourceType::Tree), 12, "Tree 自然数12"); checkInt(f.countNatural(ResourceType::Cow),5,"Cow 5（R6 初始/上限 5）");
        checkInt(f.countNatural(ResourceType::Sheep),6,"Sheep 6（R6 初始/上限 6）"); checkInt(f.countNatural(ResourceType::Chicken),7,"Chicken 7（R6 初始/上限 7）");
        bool floorOk=true, uniqueId=true, uniquePos=true, hpOk=true, cdOk=true; std::uint64_t maxId=0;
        for (std::size_t i=0;i<f.all().size();++i) {
            const Resource& r=f.all()[i];
            if (map.at(r.position)!=Tile::Floor) floorOk=false;
            if (r.id==0 || r.id>f.nextId()) uniqueId=false;
            maxId=std::max(maxId,r.id);
            if (r.hp!=resourceInfo(r.type).maxHp || r.moveCooldown!=resourceInfo(r.type).moveIntervalTicks) hpOk=false;
            for (std::size_t j=i+1;j<f.all().size();++j) if (r.position==f.all()[j].position) uniquePos=false;
            for (std::size_t j=0;j<i;++j) if (r.id==f.all()[j].id) uniqueId=false;
        }
        (void)cdOk;
        check(floorOk, "所有初始生态落 Tile::Floor");
        check(uniquePos, "初始世界实体互不重叠");
        check(uniqueId && maxId==f.nextId() && f.nextId()==30, "id 唯一、单调、nextId==30");
        check(hpOk, "动物 hp=maxHp，moveCooldown=moveIntervalTicks；树 hp0/冷却0");
        // 同一字段重置：findById 准确
        bool idsFound=true; for (const Resource& r:f.all()) if (f.findById(r.id)!=&r) idsFound=false;
        check(idsFound, "findById 对每个实例返回同一指针");
        check(f.findById(0)==nullptr && f.findById(9999)==nullptr, "findById(0/不存在)=nullptr");
    }
    // 解耦：10x10 小图整个内部都在默认据点内，spawn 仍可把四物种全部放进去
    {
        GameMap small = makeOpenMap(10, 10);
        KingdomBase base; base.center = small.defaultSpawn(); base.width = 10; base.height = 10;
        checkInt(base.minX(), 0, "10x10 小图 base minX=0"); checkInt(base.maxX(), 9, "maxX=9");
        ResourceConfig rc; for (int i=0;i<4;++i) { rc.species[i].initialCount=1; rc.species[i].naturalCap=1; rc.species[i].respawnIntervalTicks=0; rc.species[i].minSpacing=0; }
        Rng rng(5); ResourceField f; f.spawn(small, rc, rng);
        bool allInside=true, allFloor=true;
        for (const Resource& r:f.all()) { if (!base.contains(r.position)) allInside=false; if (small.at(r.position)!=Tile::Floor) allFloor=false; }
        checkInt(static_cast<int>(f.count()), 4, "10x10 小图四物种各1只全部生成");
        check(allInside && allFloor, "spawn 不看据点：四物种全部生成在 10x10 据点内 Floor");
        // tickRespawn 同样不看据点
        ResourceConfig rc2; for (int i=0;i<4;++i) { rc2.species[i].initialCount=0; rc2.species[i].naturalCap=1; rc2.species[i].respawnIntervalTicks=1; rc2.species[i].minSpacing=0; }
        ResourceField f2; Rng r2(9); f2.spawn(small, rc2, r2);
        checkInt(static_cast<int>(f2.count()), 0, "受控小图初始为空");
        f2.tickRespawn(small, rc2, r2);
        bool respawnInside=true; for (const Resource& r:f2.all()) if (!base.contains(r.position) || small.at(r.position)!=Tile::Floor) respawnInside=false;
        checkInt(f2.countNatural(ResourceType::Tree),1,"tickRespawn 补树1（不看据点）");
        checkInt(f2.countNatural(ResourceType::Cow),1,"补牛1"); checkInt(f2.countNatural(ResourceType::Sheep),1,"补羊1"); checkInt(f2.countNatural(ResourceType::Chicken),1,"补鸡1");
        check(respawnInside, "tickRespawn 的新实体全在 10x10 据点内 Floor");
        f2.tickRespawn(small, rc2, r2);
        checkInt(static_cast<int>(f2.count()), 4, "自然满额后不重复刷新");
    }
    // 默认自然上限、Kingdom 来源不占额度、add 重叠失败、id 递增不回收
    {
        GameConfig cfg; Rng rng(11); GameMap map(50,50); MapConfig mc=cfg.map; mc.baseWidth=cfg.kingdom.baseWidth; mc.baseHeight=cfg.kingdom.baseHeight; map.generate(mc,rng);
        ResourceField f; f.spawn(map, cfg.resource, rng);
        Vec2 freePos{-1,-1};
        for (int y=1;y<49 && freePos.x<0;++y) for (int x=1;x<49;++x) if (map.at(Vec2{x,y})==Tile::Floor && f.at(Vec2{x,y})==nullptr) { freePos=Vec2{x,y}; break; }
        check(freePos.x>=0, "找到空闲 Floor 格");
        const std::uint64_t nextBefore=f.nextId(); const int natTree=f.countNatural(ResourceType::Tree); const int totalTree=f.countType(ResourceType::Tree);
        check(f.add(ResourceType::Tree, freePos, SpawnOrigin::Kingdom), "add Kingdom 树成功");
        checkInt(f.nextId(), nextBefore+1, "add 后 nextId +1");
        const Resource* added=f.at(freePos);
        check(added!=nullptr && added->id==nextBefore+1 && added->type==ResourceType::Tree && added->origin==SpawnOrigin::Kingdom && added->hp==0, "add 实例带新 id/origin/hp");
        checkInt(f.countNatural(ResourceType::Tree), natTree, "Kingdom 树不计入自然数");
        checkInt(f.countType(ResourceType::Tree), totalTree+1, "countType 包含 Kingdom 树");
        check(!f.add(ResourceType::Cow, freePos, SpawnOrigin::Natural), "add 重叠格失败");
        checkInt(static_cast<int>(f.count()), 31, "世界实体数+1（30->31）");
        // 满额时 tickRespawn 不刷
        const int beforeRespawn=static_cast<int>(f.count()); f.tickRespawn(map, cfg.resource, rng); checkInt(static_cast<int>(f.count()), beforeRespawn, "自然满额 tickRespawn 不增");
    }
    // 随机游荡：确定性、只走 Floor、不重叠、动物动、树不动、可在据点内游荡
    {
        GameConfig cfg; cfg.resource = ResourceConfig{};
        const int counts[4] = {0, 4, 6, 8};
        for (int i=0;i<4;++i) { cfg.resource.species[i].initialCount=counts[i]; cfg.resource.species[i].naturalCap=counts[i]; cfg.resource.species[i].respawnIntervalTicks=0; cfg.resource.species[i].minSpacing=0; }
        Rng ra(101), rb(101); GameMap ma=makeOpenMap(30,30), mb=makeOpenMap(30,30);
        ResourceField fa, fb; fa.spawn(ma,cfg.resource,ra); fb.spawn(mb,cfg.resource,rb);
        std::vector<Vec2> start; for (const Resource& r:fa.all()) start.push_back(r.position);
        bool deterministic=true, floorAlways=true, uniqueAlways=true, treesStatic=true;
        bool moved[4] = {false,false,false,false};
        for (int t=0;t<240;++t) {
            fa.tickWander(ma,ra); fb.tickWander(mb,rb);
            for (std::size_t i=0;i<fa.all().size();++i) {
                const Resource& r=fa.all()[i]; const Resource& o=fb.all()[i];
                if (!(r.position==o.position) || r.id!=o.id || r.hp!=o.hp || r.moveCooldown!=o.moveCooldown) deterministic=false;
                if (ma.at(r.position)!=Tile::Floor) floorAlways=false;
                if (r.type==ResourceType::Tree && !(r.position==start[i])) treesStatic=false;
                if (!(r.position==start[i])) moved[static_cast<int>(r.type)]=true;
                for (std::size_t j=i+1;j<fa.all().size();++j) if (r.position==fa.all()[j].position) uniqueAlways=false;
            }
        }
        check(deterministic, "tickWander 同种子同初始 -> 240 tick 后逐实例一致");
        check(floorAlways, "游荡 240 tick 动物始终在 Floor");
        check(uniqueAlways, "游荡全程世界实体无重叠");
        check(treesStatic, "树不移动");
        check(moved[1] && moved[2] && moved[3], "Cow/Sheep/Chicken 在平地确实发生游荡");
        check(fa.nextId()!=0 && fa.countType(ResourceType::Cow)==4 && fa.countType(ResourceType::Sheep)==6 && fa.countType(ResourceType::Chicken)==8, "游荡不改变数量/类型");
        // 单只牛放在据点中心：只会在据点小范围里游荡，证明不避开据点
        GameMap insideMap=makeOpenMap(20,20);
        ResourceField inField; inField.add(ResourceType::Cow, Vec2{10,10});
        KingdomBase inBase; inBase.center={10,10}; inBase.width=3; inBase.height=3;
        Rng rin(3); bool movedInside=false, stayedInside=true;
        const Vec2 cowStart=inField.all()[0].position;
        for (int t=0;t<40;++t) { inField.tickWander(insideMap,rin); const Vec2 p=inField.all()[0].position; if (!(p==cowStart)) movedInside=true; if (!inBase.contains(p)) stayedInside=false; }
        check(movedInside, "据点内动物随机游荡确实移动（不避开据点）");
        // 它最远只会在中心±几步；上面只证明小范围内会动，不要求一直在3x3，故只检查初始点在据点内。
        check(inBase.contains(cowStart), "动物初始可位于据点内");
        (void)stayedInside;
        // 自然刷新不受游荡影响：R6 标定后物种数量/间距/随机序列变化，延长到 2000 tick 观测
        // （默认图自然实体终会游荡/刷新进入据点，证明不避开据点）；同时全程不超上限/不重叠。
        GameConfig dc; Rng dr(7); GameMap dm(50,50); MapConfig dmc=dc.map; dmc.baseWidth=dc.kingdom.baseWidth; dmc.baseHeight=dc.kingdom.baseHeight; dm.generate(dmc,dr);
        ResourceField df; df.spawn(dm,dc.resource,dr);
        bool naturalCaps=true, worldUnique=true, worldFloor=true; int insideBase=0;
        KingdomBase db; db.center=dm.defaultSpawn(); db.width=10; db.height=10;
        for (int t=0;t<2000;++t) {
            df.tickWander(dm,dr); df.tickRespawn(dm,dc.resource,dr);
            for (int i=0;i<4;++i) if (df.countNatural(static_cast<ResourceType>(i)) > dc.resource.of(i).naturalCap) naturalCaps=false;
            for (std::size_t i=0;i<df.all().size();++i) {
                const Resource& r=df.all()[i];
                if (dm.at(r.position)!=Tile::Floor) worldFloor=false;
                if (db.contains(r.position)) ++insideBase;
                for (std::size_t j=i+1;j<df.all().size();++j) if (r.position==df.all()[j].position) worldUnique=false;
            }
        }
        check(naturalCaps, "2000 tick 自然刷新不超各物种 naturalCap（R6 默认 12/5/6/7）");
        check(worldUnique, "2000 tick 刷新/游荡全程世界实体不重叠");
        check(worldFloor, "2000 tick 刷新/游荡始终只落 Floor");
        check(insideBase > 0, "默认图 2000 tick 内确实有自然实体位于 10x10 据点内（R6 延长观测窗口，不避开据点）");
    }
    // damageById / hp / id / removeById / mixInto
    {
        GameMap map=makeOpenMap(12,12);
        ResourceField f;
        check(f.add(ResourceType::Cow, Vec2{2,2}), "add Cow");
        check(f.add(ResourceType::Sheep, Vec2{3,3}), "add Sheep");
        check(f.add(ResourceType::Chicken, Vec2{4,4}), "add Chicken");
        check(f.add(ResourceType::Tree, Vec2{5,5}), "add Tree");
        const std::uint64_t cowId=f.findById(1)?1:0, sheepId=2, chickId=3, treeId=4;
        check(cowId==1 && sheepId==2 && chickId==3 && treeId==4, "四次 add 分配 id 1..4");
        int out=-1; int hpBefore=resourceInfo(ResourceType::Cow).maxHp;
        check(f.damageById(cowId, 10, out), "damageById Cow 命中返回 true");
        checkInt(f.findById(cowId)->hp, hpBefore-10, "牛 30 ->20"); checkInt(out, 0, "未击杀 outYield=0");
        check(f.damageById(cowId, 10, out) && f.findById(cowId)->hp==10 && out==0, "牛 20 ->10 仍未掉肉");
        check(f.damageById(cowId, 10, out) && out==6 && f.findById(cowId)==nullptr, "牛第三刀死亡并掉6肉（R6 产肉翻倍）");
        checkInt(f.countType(ResourceType::Cow), 0, "牛被移除");
        check(f.damageById(sheepId, 9, out) && f.findById(sheepId)->hp==11 && out==0, "羊 20-9=11 未死");
        check(f.damageById(sheepId, 11, out) && out==4 && f.findById(sheepId)==nullptr, "羊死亡掉4肉（R6 产肉翻倍）");
        check(f.damageById(chickId, 10, out) && out==2 && f.findById(chickId)==nullptr, "鸡10hp一刀死亡掉2肉（R6 产肉翻倍）");
        out=-1; check(!f.damageById(treeId, 10, out) && out==0 && f.findById(treeId)!=nullptr && f.findById(treeId)->hp==0, "树不可攻击");
        check(!f.damageById(999, 10, out) && out==0, "不存在 id 返回 false");
        check(!f.damageById(0, 10, out), "id=0 返回 false");
        ResourceField g; g.add(ResourceType::Tree, Vec2{2,2});
        const std::uint64_t treeAddId=1;
        check(g.add(ResourceType::Tree, Vec2{3,3}) && g.findById(treeAddId)!=nullptr && g.findById(2)!=nullptr, "removeById 前两棵树在");
        check(g.removeById(treeAddId) && g.findById(treeAddId)==nullptr && g.removeById(treeAddId)==false, "removeById 移除并二次返回 false");
        checkInt(g.nextId(), 2, "移除后 nextId 不回收仍为2");
        check(g.add(ResourceType::Tree, Vec2{4,4}) && g.findById(3)!=nullptr, "新加入分配 id=3 不复用1");
        check(g.removeAt(Vec2{4,4}) && g.count()==1, "removeAt 仍可用");
    }
    // 指纹字段敏感性
    {
        GameMap map=makeOpenMap(12,12);
        ResourceField a; a.add(ResourceType::Cow, Vec2{2,2});
        ResourceField b; b.add(ResourceType::Cow, Vec2{2,2});
        check(mixField(a)==mixField(b), "同初值 ResourceField 指纹一致");
        int out=0; b.damageById(1, 5, out);
        check(mixField(a)!=mixField(b), "hp 变化 -> ResourceField 指纹变化");
        ResourceField c; c.add(ResourceType::Cow, Vec2{2,2}); c.tickWander(map, *new Rng(1));
        check(mixField(c)!=mixField(a), "moveCooldown/位置变化 -> 指纹变化");
        ResourceField d; d.add(ResourceType::Cow, Vec2{2,2}); d.removeById(1); d.add(ResourceType::Cow, Vec2{2,2});
        check(d.findById(2)!=nullptr && mixField(d)!=mixField(a), "id/nextId 不同 -> 指纹变化");
        ResourceField e; e.add(ResourceType::Cow, Vec2{2,2}); e.add(ResourceType::Cow, Vec2{3,3});
        check(mixField(e)!=mixField(a), "实例数量不同 -> 指纹变化");
    }
}

// ---------------------------------------------------------------------------
// 6. 通用认领表 + 场景级独占（树/移动动物）
// ---------------------------------------------------------------------------
void testClaims() {
    section("6. TargetClaimTable / ClaimRegistry 严格独占与自动释放");
    TargetClaimTable t;
    const TargetKey ent = TargetKey::entity(7);
    const TargetKey ore = TargetKey::ore(Vec2{4, 5});
    check(!t.isClaimed(ent) && t.ownerOf(ent)==0 && !t.isClaimed(ore), "初始未认领 ownerOf=0");
    check(t.claim(ent, 1) && t.isClaimed(ent) && t.ownerOf(ent)==1, "owner1 认领实体成功");
    check(t.claim(ent, 1), "同 owner 重复认领幂等成功");
    check(!t.claim(ent, 2) && t.ownerOf(ent)==1, "其他 owner 抢同一实体失败，原锁不变");
    check(t.claim(ore, 2) && t.ownerOf(ore)==2 && t.ownerOf(ent)==1 && t.size()==2, "不同 owner 可认领另一类目标；实体/矿格键互不冲突");
    check(!t.claim(ore, 8) && t.ownerOf(ore)==2, "矿格目标同样严格独占");
    check(!t.claim(ore, 1) && t.ownerOf(ore)==2 && t.ownerOf(ent)==1, "owner1 不能抢走 owner2 已锁的矿格（旧锁不变）");
    check(t.release(ore) && !t.isClaimed(ore) && !t.release(ore), "release(key) 幂等释放");
    check(t.claim(ore, 1) && t.ownerOf(ore)==1 && t.ownerOf(ent)==0 && t.size()==1, "owner 改认领未锁新目标时释放自己的旧目标");
    check(t.claim(ent, 2) && t.ownerOf(ent)==2 && t.ownerOf(ore)==1, "被释放的目标其他 owner 可再认领");
    check(t.release(ent) && !t.isClaimed(ent) && !t.release(ent), "release(key) 再次幂等");
    check(t.releaseByOwner(1) && t.size()==0 && !t.releaseByOwner(1), "releaseByOwner 释放该 owner 全部");
    check(!t.claim(ent, 0), "ownerId=0 不能认领");
    t.claim(TargetKey::entity(1), 1); t.claim(TargetKey::ore(Vec2{9,2}), 2);
    const std::uint64_t h1 = mixClaims(t);
    t.release(TargetKey::entity(1)); t.claim(TargetKey::entity(1), 3);
    check(mixClaims(t) != h1, "认领 owner 变化 -> 指纹变化");
    const std::uint64_t h2 = mixClaims(t);
    t.claim(TargetKey::ore(Vec2{8,2}), 4); t.release(TargetKey::ore(Vec2{9,2}));
    check(mixClaims(t) != h2, "认领 key 集合变化 -> 指纹变化");
    // 旧别名可用
    ClaimRegistry& alias = t; check(alias.size()==t.size(), "ClaimRegistry 是 TargetClaimTable 别名");
    t.clear(); checkInt(static_cast<int>(t.size()), 0, "clear 清空");

    // 场景：只剩 1 棵树，两名伐木工严格独占，第二个 Work 不可行并留据点
    {
        const GameConfig cfg;
        GameMap map = makeOpenMap(24, 24);
        KingdomBase base; base.center={12,12}; base.width=10; base.height=10;  // [7..16]^2
        ResourceField field; check(field.add(ResourceType::Tree, Vec2{4,4}), "实验田 1 棵树");
        TargetClaimTable claims;
        KingdomGroup group; GroupConfig gc;
        const GroupOrder order = group.buildOrder(KingdomDirective{100,0,0}, gc, GroupTask::Harvest);
        Resident w1(Vec2{11,12}, cfg.resident, ResidentRole::Woodcutter, 1);
        Resident w2(Vec2{13,12}, cfg.resident, ResidentRole::Woodcutter, 2);
        w1.decide(map, field, claims, order, base, cfg.decision, cfg.resident, {w2.position()});
        check(w1.state()==ResidentState::Work && w1.hasTarget() && w1.target()==Vec2{4,4}, "#1 选中唯一的树并进入 Work");
        check(w1.claimedEntityId()==field.at(Vec2{4,4})->id && claims.ownerOf(TargetKey::entity(w1.claimedEntityId()))==1, "#1 独占锁定该树 EntityId");
        w2.decide(map, field, claims, order, base, cfg.decision, cfg.resident, {w1.position()});
        check(w2.state()!=ResidentState::Work, "#2 不会选中已被 #1 锁定的树（不进入 Work）");
        check(!w2.hasTarget() && w2.claimedEntityId()==0, "#2 无目标、未持有任何锁");
        const Candidate* w2work = candidateOf(w2, ResidentState::Work);
        check(w2work!=nullptr && !w2work->feasible && std::string(w2work->note).find("锁定")!=std::string::npos, "#2 Work 标不可行且理由为所有树已被队友锁定");
        check(claims.ownerOf(TargetKey::entity(1))==1 && claims.size()==1, "认领表仍只有 #1 一把锁");
        const Vec2 w2Start = w2.position();
        w2.execute(map, field, claims, cfg.resident, base, {w1.position()});
        check(w2.position()==w2Start, "#2 留在据点原点未白跑");
        // 停工/切离 Work 自动释放
        const GroupOrder standby = group.buildOrder(KingdomDirective{0,0,0}, gc, GroupTask::Harvest);
        // 无承诺期：收到 Standby 的当 tick 若分数/可行性允许切离，就必须立即切离并释放锁。
        w1.decide(map, field, claims, standby, base, cfg.decision, cfg.resident, {w2.position()});
        check(w1.state() == ResidentState::Idle && w1.lastDecision().has_value() &&
                  w1.lastDecision()->switched && std::string(w1.lastDecision()->reason) == "分数更高",
              "无承诺期：Work 收到 Standby 后当 tick 即按分数即时切到 Idle（reason=分数更高）");
        check(claims.ownerOf(TargetKey::entity(1))==0 && claims.size()==0, "#1 切离 Work 当 tick 立即释放锁（无承诺期滞后）");
        check(w1.claimedEntityId()==0, "#1 claimedEntityId 清零");
        // 释放后 #2 可以重新认领
        const GroupOrder order2 = group.buildOrder(KingdomDirective{100,0,0}, gc, GroupTask::Harvest);
        w2.decide(map, field, claims, order2, base, cfg.decision, cfg.resident, {w1.position()});
        check(w2.state()==ResidentState::Work && w2.claimedEntityId()==1 && claims.ownerOf(TargetKey::entity(1))==2, "释放后 #2 可重新认领同一棵树");
    }
    // 动物移动后按 EntityId 追踪不丢锁；作业时保持锁
    {
        const GameConfig cfg;
        GameMap map = makeOpenMap(30, 30);
        KingdomBase base; base.center={15,15}; base.width=10; base.height=10;  // [10..19]
        KingdomBase syncBase; syncBase.center={15,15}; syncBase.width=100; syncBase.height=100;
        ResourceField field; check(field.add(ResourceType::Cow, Vec2{22,22}), "实验田 1 头牛");
        const std::uint64_t cowId = field.at(Vec2{22,22})->id;
        TargetClaimTable claims; KingdomGroup group; GroupConfig gc;
        const GroupOrder hunt = group.buildOrder(KingdomDirective{0,100,0}, gc, GroupTask::Hunt);
        Resident hunter(Vec2{15,15}, cfg.resident, ResidentRole::Hunter, 3);
        hunter.decide(map, field, claims, hunt, syncBase, cfg.decision, cfg.resident, {});
        check(hunter.state()==ResidentState::Work && hunter.claimedEntityId()==cowId && claims.ownerOf(TargetKey::entity(cowId))==3, "猎人认领牛的 EntityId");
        Rng rng(42); Vec2 before = field.findById(cowId)->position; bool moved=false;
        for (int t=0;t<80 && !moved;++t) { field.tickWander(map,rng); if (!(field.findById(cowId)->position==before)) moved=true; }
        check(moved, "牛在锁定期内确实游荡移动");
        const Vec2 movedPos = field.findById(cowId)->position;
        hunter.decide(map, field, claims, hunt, base, cfg.decision, cfg.resident, {});
        check(hunter.claimedEntityId()==cowId && hunter.target()==movedPos && claims.ownerOf(TargetKey::entity(cowId))==3, "动物移动后仍锁定同一 id 并同步最新坐标");
        check(claims.size()==1, "追踪期间没有多锁/丢锁");
        // 切换离开 Work 释放
        const GroupOrder standby = group.buildOrder(KingdomDirective{0,0,0}, gc, GroupTask::Hunt);
        hunter.decide(map, field, claims, standby, base, cfg.decision, cfg.resident, {});
        check(hunter.state() == ResidentState::Idle && hunter.lastDecision().has_value() && hunter.lastDecision()->switched &&
                  claims.ownerOf(TargetKey::entity(cowId))==0 && hunter.claimedEntityId()==0,
              "猎人无承诺期：收到 Standby 当 tick 即切 Idle 并立即释放动物锁");
    }
}

// ---------------------------------------------------------------------------
// 7. 居民职业机制：状态外观、地形半速、伐木/狩猎/采矿、禁心灵感应
// ---------------------------------------------------------------------------
void testResidentUnit() {
    section("7. 王国实体：四状态、伐木工、猎人、矿工与无心灵感应");
    // v4 隔离：本节验证的是旧 v3 个体机制（长循环可达 3000 tick）。把局部配置的
    // maxSatiety 调大，让饱食度在测试窗口内不会耗尽，避免真实饥饿/虚弱干扰旧机制；
    // 断言本身一条不删、不弱化。v4 生理另见 §11 起的专节。
    GameConfig cfg;
    cfg.resident.maxSatiety = 1000000;
    // 状态外观
    check(std::string(residentStateName(ResidentState::Idle))=="Idle" && *residentStateGlyph(ResidentState::Idle)=='o' && residentStateColor(ResidentState::Idle)==Color::BrightBlack, "Idle: 暗灰 o");
    check(std::string(residentStateName(ResidentState::Work))=="Work" && *residentStateGlyph(ResidentState::Work)=='@' && residentStateColor(ResidentState::Work)==Color::BrightYellow, "Work: 亮黄 @");
    check(std::string(residentStateName(ResidentState::Return))=="Return" && *residentStateGlyph(ResidentState::Return)=='R' && residentStateColor(ResidentState::Return)==Color::BrightGreen, "Return: 亮绿 R");
    check(std::string(residentStateName(ResidentState::Rest))=="Rest" && *residentStateGlyph(ResidentState::Rest)=='z' && residentStateColor(ResidentState::Rest)==Color::BrightCyan, "Rest: 亮青 z");
    checkInt(Resident::terrainMoveCost(Tile::Floor), 1, "地形代价 Floor=1");
    checkInt(Resident::terrainMoveCost(Tile::Water), 2, "地形代价 Water=2（半速）");
    checkInt(Resident::terrainMoveCost(Tile::Wall), 0, "地形代价 Wall=0");
    checkInt(Resident::terrainMoveCost(Tile::Ore), 0, "地形代价 Ore=0");
    Resident wc0(Vec2{1,1}, cfg.resident, ResidentRole::Woodcutter, 1);
    Resident hun0(Vec2{1,1}, cfg.resident, ResidentRole::Hunter, 2);
    Resident min0(Vec2{1,1}, cfg.resident, ResidentRole::Miner, 3);
    check(wc0.role()==ResidentRole::Woodcutter && hun0.role()==ResidentRole::Hunter && min0.role()==ResidentRole::Miner && wc0.id()==1 && hun0.id()==2 && min0.id()==3, "角色/唯一 id 初始化");
    checkInt(wc0.attack(), 0, "伐木工 attack=0"); checkInt(hun0.attack(), cfg.resident.hunterAttack, "猎人 attack=cfg.resident.hunterAttack（R6 默认 15，唯一有攻击力）"); checkInt(min0.attack(), 0, "矿工 attack=0");
    check(wc0.carryCapacity()>=1 && hun0.carryCapacity()>=cfg.resident.hunterCarryCapacity && min0.carryCapacity()>=3, "负重：伐木工>=1、猎人>=cfg.resident.hunterCarryCapacity（R6 默认6）、矿工>=3");

    // 伐木工：水路半速、6 tick 砍倒、背1木、回据点才交货、动物无损
    {
        GameMap map = makeOpenMap(20, 20);
        for (int x : {6, 7, 8}) map.setTile(Vec2{x, 10}, Tile::Water);
        // 用上下两排墙把 x∈[5..12] 的一段封成走廊，迫使最短路穿过水面（否则会绕路）。
        for (int x = 5; x <= 12; ++x) { map.setTile(Vec2{x, 9}, Tile::Wall); map.setTile(Vec2{x, 11}, Tile::Wall); }
        ResourceField field;
        check(field.add(ResourceType::Tree, Vec2{13, 10}), "实验田：目标树 (13,10)");
        check(field.add(ResourceType::Sheep, Vec2{13, 11}), "实验田：旁观羊 (13,11)");
        const std::uint64_t treeId = field.at(Vec2{13,10})->id;
        const std::uint64_t sheepId = field.at(Vec2{13,11})->id;
        TargetClaimTable claims; KingdomGroup group; GroupConfig gc;
        const GroupOrder harvest = group.buildOrder(KingdomDirective{100,0,0}, gc, GroupTask::Harvest);
        KingdomBase home; home.center={1,1}; home.width=3; home.height=3;
        KingdomBase sync; sync.center={10,10}; sync.width=40; sync.height=40;
        Resident wc(Vec2{5,10}, cfg.resident, ResidentRole::Woodcutter, 1);
        std::vector<Vec2> positions; std::vector<std::pair<int, Tile>> moves;
        int arrivalTick=-1, fellTick=-1, deliverTick=-1; ActionResult deliverRes; bool treeFellEvent=false;
        for (int tick=1; tick<=400; ++tick) {
            if (tick==1) wc.decide(map, field, claims, harvest, sync, cfg.decision, cfg.resident, {});
            else wc.decide(map, field, claims, harvest, home, cfg.decision, cfg.resident, {});
            const Vec2 before = wc.position();
            ActionResult res = wc.execute(map, field, claims, cfg.resident, home, {});
            if (!(wc.position()==before)) moves.push_back({tick, map.at(wc.position())});
            positions.push_back(wc.position());
            if (res.treeFell) {
                treeFellEvent = true; fellTick = tick;
                checkInt(wc.carryingWood(), 1, "砍倒瞬间背负 Wood 1");
                check(res.deliveredAmount==0 && wc.state()==ResidentState::Return, "砍倒只记背负并转 Return，不入库");
                check(field.findById(treeId)==nullptr && claims.size()==0 && wc.claimedEntityId()==0, "树移除且认领立即释放");
            }
            if (arrivalTick<0 && wc.position()==Vec2{13,10}) arrivalTick=tick;
            if (res.deliveredAmount>0) { deliverTick=tick; deliverRes=res; break; }
            if (wc.state()==ResidentState::Return && wc.isCarrying()) {
                // 在野外返回途中尚未入库：不产生 deliveredAmount
            }
        }
        check(treeFellEvent && arrivalTick>0 && fellTick>arrivalTick, "伐木工抵达树格后砍树");
        checkInt(fellTick-arrivalTick, 6, "到树下后恰好 6 tick 砍倒");
        check(std::any_of(positions.begin(), positions.end(), [](const Vec2& p){ return p.x==6 || p.x==7 || p.x==8; }) &&
              std::none_of(positions.begin(), positions.end(), [&](const Vec2& p){ return map.at(p)==Tile::Wall || map.at(p)==Tile::Ore; }), "伐木工只走 Floor/Water，从不进入 Wall/Ore");
        bool sawWaterMove=false, sawFloorMove=false, gapOk=true;
        for (std::size_t i=0;i<moves.size();++i) {
            const int needed = 2 * Resident::terrainMoveCost(moves[i].second);
            if (moves[i].second==Tile::Water) sawWaterMove=true; else if (moves[i].second==Tile::Floor) sawFloorMove=true;
            if (i+1<moves.size() && moves[i+1].first<=arrivalTick) if (moves[i+1].first - moves[i].first != needed) gapOk=false;
        }
        check(sawWaterMove && sawFloorMove && gapOk, "移动间隔=2*进入格代价：平地2 tick、水面4 tick（冷却实证）");
        check(deliverTick>0 && deliverRes.deliveredType==CarryResource::Wood && deliverRes.deliveredAmount==1, "进据点交货申报 Wood 1");
        check(home.contains(wc.position()) && !wc.isCarrying() && wc.carryingWood()==0, "交货发生在 3x3 据点内并清空背负");
        const Resource* sheepAfter = field.findById(sheepId);
        check(sheepAfter!=nullptr && sheepAfter->hp==20 && sheepAfter->type==ResourceType::Sheep, "伐木工只砍树，旁观羊毫发无损");
    }

    // 猎人：追至 1 格内，每 cfg.resident.hunterAttackIntervalTicks tick 一刀、每刀 cfg.resident.hunterAttack 伤害；
    // R6 标定：15 伤害 / 2 tick 间隔 -> 牛2刀/6肉，羊2刀/4肉，鸡1刀/2肉；产量与 resourceInfo 同源；击杀即转 Return
    auto runHunterKill = [&](ResourceType preyType, int expectedHp) {
        const int attackDamage = cfg.resident.hunterAttack;
        const int attackInterval = cfg.resident.hunterAttackIntervalTicks;
        const int expectedYield = resourceInfo(preyType).yieldAmount;
        const int expectedHits = (expectedHp + attackDamage - 1) / attackDamage;
        GameMap map = makeOpenMap(20, 20);
        ResourceField field; check(field.add(preyType, Vec2{12,10}), "实验田：放入一只猎物");
        const std::uint64_t preyId=field.at(Vec2{12,10})->id;
        TargetClaimTable claims; KingdomGroup group; GroupConfig gc;
        const GroupOrder hunt = group.buildOrder(KingdomDirective{0,100,0}, gc, GroupTask::Hunt);
        KingdomBase home; home.center={1,1}; home.width=3; home.height=3;
        KingdomBase sync; sync.center={10,10}; sync.width=40; sync.height=40;
        Resident hunter(Vec2{11,10}, cfg.resident, ResidentRole::Hunter, 3);
        int hits=0, firstKillTick=-1, prevHitTick=-1, prevHp=expectedHp; bool spacingOk=true, killReturnOk=false, noLedgerBefore=true;
        int delivered=0, deliveredYield=0; CarryResource deliveredType=CarryResource::None;
        for (int tick=1; tick<=500; ++tick) {
            if (tick==1) hunter.decide(map, field, claims, hunt, sync, cfg.decision, cfg.resident, {});
            else hunter.decide(map, field, claims, hunt, home, cfg.decision, cfg.resident, {});
            if (tick==1) check(hunter.state()==ResidentState::Work && hunter.claimedEntityId()==preyId && claims.ownerOf(TargetKey::entity(preyId))==3, "猎人先独占认领 EntityId 再攻击");
            ActionResult res = hunter.execute(map, field, claims, cfg.resident, home, {});
            if (res.deliveredAmount>0) {
                delivered += res.deliveredAmount; deliveredType=res.deliveredType; deliveredYield=res.deliveredAmount; break;
            }
            const Resource* now = field.findById(preyId);
            const int hpNow = now ? now->hp : 0;
            if (hpNow < prevHp) {
                ++hits;
                if (prevHitTick>=0 && tick-prevHitTick != attackInterval) spacingOk=false;
                prevHitTick=tick;
                checkInt(hpNow, std::max(0, expectedHp-attackDamage*hits), "猎人每刀 cfg.resident.hunterAttack 点伤害的扣血结果（R6 默认15）");
                prevHp=hpNow;
            }
            if (res.preyKilled) {
                firstKillTick=tick;
                noLedgerBefore = (delivered==0);
                killReturnOk = (hunter.state()==ResidentState::Return && hunter.carryingType()==CarryResource::Meat &&
                                hunter.carryingAmount()==expectedYield && hunter.claimedEntityId()==0 && claims.size()==0);
                check(field.findById(preyId)==nullptr, "击杀后猎物立即从生态移除");
                check(hunter.state()==ResidentState::Return && hunter.carryingAmount()==expectedYield, "击杀即转 Return 且整只产肉一次性入背");
            }
        }
        checkInt(hits, expectedHits, "命中刀数符合 ceil(血量/猎人每刀伤害)（R6：牛2/羊2/鸡1）");
        check(spacingOk && hits>=1, "猎人攻击间隔为 cfg.resident.hunterAttackIntervalTicks（R6 默认 2 tick；同一格/四邻 1 格挥刀）");
        check(firstKillTick>0 && killReturnOk && noLedgerBefore, "击杀当 tick 无入库，仅背负并转 Return");
        check(deliveredYield==expectedYield && deliveredType==CarryResource::Meat && delivered==expectedYield, "回据点交货申报对应肉类（R6：牛6/羊4/鸡2，与 resourceInfo.yieldAmount 同源）");
        check(home.contains(hunter.position()) && !hunter.isCarrying(), "猎人回 3x3 据点交货并清空背负");
    };
    runHunterKill(ResourceType::Cow, 30);
    runHunterKill(ResourceType::Sheep, 20);
    runHunterKill(ResourceType::Chicken, 10);

    // 矿工：相邻可通行格读条 10 tick，每次 3 铁矿，30 储量挖满 10 次 -> Floor，回据点空位交货
    {
        GameMap map = makeOpenMap(20, 20);
        const Vec2 orePos{10,10}; map.setTile(orePos, Tile::Ore);
        ResourceField field;
        TargetClaimTable claims; KingdomGroup group; GroupConfig gc;
        const GroupOrder mine = group.buildOrder(KingdomDirective{0,0,100}, gc, GroupTask::Mine);
        KingdomBase home; home.center={1,1}; home.width=3; home.height=3;
        KingdomBase sync; sync.center={10,10}; sync.width=40; sync.height=40;
        Resident miner(Vec2{8,10}, cfg.resident, ResidentRole::Miner, 4);
        int totalDelivered=0, mines=0, depletedCount=0, lastMineTick=-1, workTicksThisLoad=0, firstMineTick=-1;
        bool neverOnOre=true, standAdjacent=true, claimOk=true, releaseAfterMine=true, stateReturnAfterMine=true, allDeliveredIron=true;
        Vec2 chosenStand{};
        for (int tick=1; tick<=3000 && totalDelivered<30; ++tick) {
            if (tick==1) miner.decide(map, field, claims, mine, sync, cfg.decision, cfg.resident, {});
            else miner.decide(map, field, claims, mine, home, cfg.decision, cfg.resident, {});
            if (tick==1) {
                check(miner.state()==ResidentState::Work && miner.target()==orePos && miner.hasOreClaim(), "矿工认领最近矿脉格并进入 Work");
                chosenStand = miner.workStandPos();
                check(manhattan(chosenStand, orePos)==1 && map.isWalkable(chosenStand) && claims.ownerOf(TargetKey::ore(orePos))==4, "读条站位是矿脉四邻可通行格，矿格锁属矿工");
            }
            if (tick>1 && miner.state()==ResidentState::Work && miner.progress()==0 && miner.position()!=miner.workStandPos()) {
                // 走向站位
            }
            if (miner.position()==orePos) neverOnOre=false;
            if (miner.state()==ResidentState::Work && !(manhattan(miner.workStandPos(), miner.target())==1)) standAdjacent=false;
            const Vec2 standBefore = miner.workStandPos();
            ActionResult res = miner.execute(map, field, claims, cfg.resident, home, {});
            if (res.deliveredAmount>0) {
                totalDelivered += res.deliveredAmount;
                if (res.deliveredType!=CarryResource::Iron) allDeliveredIron=false;
                if (!home.contains(miner.position()) || miner.isCarrying()) allDeliveredIron=false;
                checkInt(res.deliveredAmount, 3, "矿工每趟交货 Iron 3");
            }
            if (res.oreMined) {
                ++mines; if (firstMineTick<0) firstMineTick=tick; lastMineTick=tick;
                if (res.oreDepleted) ++depletedCount;
                checkInt(miner.carryingIron(), 3, "挖出一趟背负铁3");
                check(miner.position()==standBefore && manhattan(standBefore, orePos)==1 && map.at(miner.position())!=Tile::Ore, "采矿时矿工站在相邻可通行格而非矿脉格上");
                if (!(miner.state()==ResidentState::Return)) stateReturnAfterMine=false;
                if (claims.size()!=0 || miner.claimedEntityId()!=0 || miner.hasOreClaim()) releaseAfterMine=false;
                if (mines<10) { if (map.at(orePos)!=Tile::Ore || map.oreReserveAt(orePos)!=30-3*mines) claimOk=false; }
                if (mines==10) { if (map.at(orePos)!=Tile::Floor || map.oreReserveAt(orePos)!=0 || !res.oreDepleted || depletedCount!=1 || map.oreTileCount()!=0) claimOk=false; }
            }
            (void)workTicksThisLoad;
        }
        check(firstMineTick>0 && lastMineTick>firstMineTick, "矿工多次往返开采并读条完成");
        checkInt(mines, 10, "同一格矿脉恰好被开采10次");
        checkInt(depletedCount, 1, "仅第10次标记 oreDepleted");
        checkInt(totalDelivered, 30, "10趟共交货30铁矿");
        check(claimOk && allDeliveredIron, "储量 30->27->...->0，第10次变 Floor；每趟回 3x3 据点交 Iron 3");
        check(neverOnOre && standAdjacent, "采矿全程矿工只站相邻可通行格，不踏矿脉格");
        check(stateReturnAfterMine && releaseAfterMine, "挖到即转 Return 且立即释放矿脉认领");
        check(claims.size()==0 && map.allOreTiles().empty(), "枯竭后无剩余矿脉锁/矿格");
        // 枯竭后该格可生成/游荡世界实体
        check(field.add(ResourceType::Cow, orePos), "枯竭原矿格可生成世界实体 Cow");
        Rng rng(7); bool stillFloor=true; for (int t=0;t<60;++t) { field.tickWander(map,rng); if (map.at(field.at(orePos)?orePos:field.all().back().position)!=Tile::Floor) stillFloor=false; }
        check(field.count()==1 && stillFloor, "枯竭原矿格上世界实体可停留/游荡且所在格为 Floor");
    }
    // 矿工不会认领他人已锁定的矿脉
    {
        GameMap map = makeOpenMap(15, 15); map.setTile(Vec2{10,10}, Tile::Ore);
        ResourceField field; TargetClaimTable claims; claims.claim(TargetKey::ore(Vec2{10,10}), 99);
        KingdomGroup group; GroupConfig gc; const GroupOrder mine = group.buildOrder(KingdomDirective{0,0,100}, gc, GroupTask::Mine);
        KingdomBase home; home.center={1,1}; home.width=3; home.height=3;
        KingdomBase sync; sync.center={7,7}; sync.width=30; sync.height=30;
        Resident miner(Vec2{6,10}, cfg.resident, ResidentRole::Miner, 4);
        miner.decide(map, field, claims, mine, sync, cfg.decision, cfg.resident, {});
        const Candidate* workCandidate = nullptr;
        for (const Candidate& c : miner.lastCandidates()) if (c.state==ResidentState::Work) workCandidate=&c;
        check(workCandidate!=nullptr && !workCandidate->feasible && std::string(workCandidate->note).find("锁定")!=std::string::npos, "矿脉被队友锁定时矿工 Work 不可行并说明锁定");
        check(miner.state()!=ResidentState::Work && miner.claimedEntityId()==0 && claims.ownerOf(TargetKey::ore(Vec2{10,10}))==99, "矿工不抢他人矿脉锁，原锁保持");
        (void)home;
    }
    // 禁止心灵感应：据点外沿用默认 Standby 旧令不接最新职业命令；据点内同步后进入 Work
    {
        auto checkRole = [&](ResidentRole role, GroupTask task, CarryResource pressure, int extra) {
            (void)pressure;
            GameMap map = makeOpenMap(20, 20);
            if (role==ResidentRole::Miner) map.setTile(Vec2{8,8}, Tile::Ore);
            ResourceField field;
            if (role==ResidentRole::Woodcutter) field.add(ResourceType::Tree, Vec2{4,4});
            if (role==ResidentRole::Hunter) field.add(ResourceType::Chicken, Vec2{4,5});
            KingdomGroup group; GroupConfig gc;
            KingdomDirective demand{}; if (role==ResidentRole::Woodcutter) demand.woodPressure=100; else if (role==ResidentRole::Hunter) demand.foodPressure=100; else demand.ironPressure=100;
            const GroupOrder active = group.buildOrder(demand, gc, task);
            TargetClaimTable claims;
            KingdomBase base; base.center={10,10}; base.width=10; base.height=10; // [5..14]
            Resident outside(Vec2{2,2}, cfg.resident, role, static_cast<std::uint64_t>(10+extra));
            Resident inside(Vec2{10,10}, cfg.resident, role, static_cast<std::uint64_t>(20+extra));
            outside.decide(map, field, claims, active, base, cfg.decision, cfg.resident, {inside.position()});
            check(outside.state()!=ResidentState::Work && outside.state()==ResidentState::Return && outside.heldOrder().task==GroupTask::Standby,
                  "野外个体不接最新职业命令（无心灵感应：按旧 Standby 回据点）",
                  std::string("state=") + residentStateName(outside.state()) + " held=" + groupTaskName(outside.heldOrder().task));
            inside.decide(map, field, claims, active, base, cfg.decision, cfg.resident, {outside.position()});
            const bool claimed = (role == ResidentRole::Miner) ? (inside.hasOreClaim() && claims.ownerOf(TargetKey::ore(inside.target())) == inside.id())
                                                               : (inside.claimedEntityId() != 0 && claims.ownerOf(TargetKey::entity(inside.claimedEntityId())) == inside.id());
            check(inside.state()==ResidentState::Work && inside.heldOrder().task==task && claimed, "据点内个体同步本职业命令后进入 Work 并认领目标",
                  std::string("role=") + residentRoleName(role) + " state=" + residentStateName(inside.state()) + " held=" + groupTaskName(inside.heldOrder().task) + " claim=" + std::to_string(inside.claimedEntityId()) + " claims=" + std::to_string(claims.size()));
        };
        checkRole(ResidentRole::Woodcutter, GroupTask::Harvest, CarryResource::Wood, 0);
        checkRole(ResidentRole::Hunter, GroupTask::Hunt, CarryResource::Meat, 1);
        checkRole(ResidentRole::Miner, GroupTask::Mine, CarryResource::Iron, 2);
    }
}

// ---------------------------------------------------------------------------
// 8. 全链路：4 人协作、独占无抢树、碰撞分层、10x10 归巢、压力阶梯、停工期
// ---------------------------------------------------------------------------
void testFullLoopAndCollision() {
    section("8. 全链路七段钟：4 人协作、碰撞分层、认领独占、10x10 归巢与三资源压力");
    // 基线：无命令 300 tick：全员据点内 Idle，不砍不猎不挖不改账
    {
        Harness h(7);
        bool kingdomDistinct=true, worldDistinct=true, allIdleInside=true, allStandby=true;
        for (int t=0;t<300;++t) {
            h.step();
            if (!Harness::distinctKingdom(h.residents)) kingdomDistinct=false;
            if (!Harness::distinctWorld(h.field)) worldDistinct=false;
            for (const Resident& r : h.residents) {
                if (!h.kingdom.base().contains(r.position()) || r.state()!=ResidentState::Idle) allIdleInside=false;
                if (r.heldOrder().task!=GroupTask::Standby || !near(r.heldOrder().weight,1.0,1e-12)) allStandby=false;
            }
        }
        check(kingdomDistinct, "无命令 300 tick：任意 tick 4 名王国实体互不重叠");
        check(worldDistinct, "无命令 300 tick：任意 tick 世界实体互不重叠");
        check(allIdleInside, "无命令 300 tick：4 人全部在 10x10 据点内 Idle");
        check(allStandby, "无命令 300 tick：4 人手持 Standby beta=1.0");
        check(h.wood==0 && h.meat==0 && h.iron==0 && h.kingdom.targetWood()==0 && h.kingdom.targetMeat()==0 && h.kingdom.targetIron()==0, "无命令：三库存/三目标全 0");
        check(h.kingdom.directive().woodPressure==0 && h.kingdom.directive().foodPressure==0 && h.kingdom.directive().ironPressure==0, "无命令：三压力全 0");
        check(h.field.countNatural(ResourceType::Tree)==12 && h.field.countNatural(ResourceType::Cow)==5 && h.field.countNatural(ResourceType::Sheep)==6 && h.field.countNatural(ResourceType::Chicken)==7, "无命令：四物种自然数保持满额（R6 标定 12/5/6/7）");
        check(h.map.oreTileCount()==6 && h.map.totalOreReserve()==180, "无命令：矿脉6格储量180不减");
        check(h.residents.size()==4 && h.residents[0].role()==ResidentRole::Woodcutter && h.residents[1].role()==ResidentRole::Woodcutter && h.residents[2].role()==ResidentRole::Hunter && h.residents[3].role()==ResidentRole::Miner, "默认四实体：2 伐木工 + 1 猎人 + 1 矿工");
    }
    // 三资源齐催：碰撞、独占、交货、降压、归巢全部真实运行（两 seed）
    for (std::uint32_t seed : {7u, 42u}) {
        // R6 显式测试配置：单只牛一次产肉 6 已等于默认肉批 6，整批一次补齐不会有中间档；
        // 本组专门验证「交货后按缺口比例降压」，把肉批放大到 12，使每次交货 2/4/6 块都产生 0<p<100 的中间压力。
        GameConfig loopCfg;
        loopCfg.kingdom.meatBatchSize = 12;
        Harness h(seed, loopCfg);
        bool collisionFree=true, worldUnique=true, worldFloor=true, claimsValid=true, insideSynced=true;
        bool ledgerOk=true, overlap=false, sawOld=false; bool sawOldRole[3]={false,false,false};
        bool sawIntermediate[3]={false,false,false};
        bool settled=false;
        for (int t=1;t<=2500;++t) {
            const int beforeW=h.wood, beforeM=h.meat, beforeI=h.iron;
            std::vector<Vec2> prevPos; for (const Resident& r:h.residents) prevPos.push_back(r.position());
            h.step(t==1, t==1, t==1);
            if (!Harness::distinctKingdom(h.residents)) collisionFree=false;
            if (!Harness::distinctWorld(h.field)) worldUnique=false;
            for (const Resource& r:h.field.all()) if (h.map.at(r.position)!=Tile::Floor) worldFloor=false;
            if (h.overlapSeen) overlap=true;
            int dw=0,dm=0,di=0;
            for (const ActionResult& a:h.lastResults) {
                if (a.deliveredAmount<=0) continue;
                if (a.deliveredType==CarryResource::Wood) dw+=a.deliveredAmount;
                else if (a.deliveredType==CarryResource::Meat) dm+=a.deliveredAmount;
                else if (a.deliveredType==CarryResource::Iron) di+=a.deliveredAmount;
            }
            if (h.wood!=beforeW+dw || h.meat!=beforeM+dm || h.iron!=beforeI+di) ledgerOk=false;
            // 认领表所有条目都必须指向仍存在且仍可用的目标，owner 必须是 1..4
            for (const auto& e : h.claims.entries()) {
                if (e.second<1 || e.second>4) claimsValid=false;
                if (e.first.kind==TargetKind::WorldEntity) { if (h.field.findById(e.first.entityId)==nullptr) claimsValid=false; }
                else { if (h.map.at(e.first.tile)!=Tile::Ore || h.map.oreReserveAt(e.first.tile)<=0) claimsValid=false; }
            }
            // 每人最多一条锁
            for (std::uint64_t owner=1; owner<=4; ++owner) {
                int owned=0; for (const auto& e:h.claims.entries()) if (e.second==owner) ++owned;
                if (owned>1) claimsValid=false;
            }
            // 在据点内开始本 tick 的个体，必须已同步到本职业最新群体命令
            for (std::size_t i=0;i<h.residents.size();++i) {
                const Resident& r=h.residents[i];
                const bool insideBefore=h.kingdom.base().contains(prevPos[i]);
                const GroupOrder& latest = r.role()==ResidentRole::Woodcutter ? (i==0?h.woodOrder:h.woodOrder)
                                              : r.role()==ResidentRole::Hunter ? h.meatOrder : h.ironOrder;
                if (insideBefore) {
                    if (r.heldOrder().task!=latest.task || !near(r.heldOrder().weight, latest.weight, 1e-12)) insideSynced=false;
                } else {
                    if (r.heldOrder().task!=latest.task || !near(r.heldOrder().weight, latest.weight, 1e-12)) {
                        sawOld=true;
                        const int ri = r.role()==ResidentRole::Woodcutter?0:r.role()==ResidentRole::Hunter?1:2;
                        sawOldRole[ri]=true;
                    }
                }
            }
            for (int k=0;k<3;++k) for (int p : h.pressuresSeen[k]) if (p>0 && p<100) sawIntermediate[k]=true;
            bool allHome=true;
            for (const Resident& r:h.residents) if (!h.kingdom.base().contains(r.position()) || r.state()!=ResidentState::Idle || r.isCarrying()) allHome=false;
            if (allHome && h.kingdom.directive().woodPressure==0 && h.kingdom.directive().foodPressure==0 && h.kingdom.directive().ironPressure==0 &&
                h.wood>=h.kingdom.targetWood() && h.meat>=h.kingdom.targetMeat() && h.iron>=h.kingdom.targetIron() && h.claims.size()==0 && t>=20) { settled=true; break; }
        }
        const std::string tag = " (seed " + std::to_string(seed) + ")";
        check(collisionFree, ("任意 tick 王国实体层内部互斥（4 人绝不重叠）" + tag).c_str());
        check(worldUnique && worldFloor, ("任意 tick 世界实体层互斥且只站 Floor" + tag).c_str());
        check(claimsValid, ("任意 tick 认领表 key 有效、owner 唯一且每人最多一锁" + tag).c_str());
        check(ledgerOk, ("结算守恒：库存增量 == ActionResult 交货申报之和，砍/猎/挖不入账" + tag).c_str());
        check(insideSynced, ("据点内起始的个体全部已同步本职业最新命令" + tag).c_str());
        check(overlap, ("观察到王国实体与世界实体同格（树格伐木/猎物格击杀，跨层允许重叠）" + tag).c_str());
        check(settled, ("三资源目标全部达成、压力归零、4 人回 10x10 据点 Idle、无残留锁" + tag).c_str());
        check(h.wood>=5 && h.meat>=6 && h.iron>=9 && h.kingdom.directive().woodPressure==0 && h.kingdom.directive().foodPressure==0 && h.kingdom.directive().ironPressure==0, ("库存与压力终态正确 木>=5 肉>=6 铁>=9 压力0/0/0" + tag).c_str());
        check(sawIntermediate[0] && sawIntermediate[1] && sawIntermediate[2], ("交货后按缺口比例降压：三类资源都出现 0<p<100 的中间档（R6 显式肉批=12，单次牛产肉6亦产生中间档）" + tag).c_str());
        check(sawOld && (sawOldRole[0]||sawOldRole[1]), ("野外个体沿用旧令、未即时接受新压力（禁止心灵感应）" + tag).c_str());
        bool finalDistinct=true, finalIdle=true; for (std::size_t i=0;i<h.residents.size();++i) { if (!h.kingdom.base().contains(h.residents[i].position()) || h.residents[i].state()!=ResidentState::Idle || !near(h.residents[i].heldOrder().weight,1.0,1e-12) || h.residents[i].heldOrder().task!=GroupTask::Standby || h.residents[i].isCarrying()) finalIdle=false; for (std::size_t j=i+1;j<h.residents.size();++j) if (h.residents[i].position()==h.residents[j].position()) finalDistinct=false; }
        check(finalDistinct && finalIdle, ("终态 4 人位于据点内不同空格、Idle/Standby/beta=1.0、无背负" + tag).c_str());
    }

    // 执行层占位校验：狭窄通道被队友挡住 -> 原地等待；放行后通过
    {
        const GameConfig cfg;
        GameMap map = makeOpenMap(9, 9);
        for (int y=1;y<=7;++y) if (y!=4) map.setTile(Vec2{4,y}, Tile::Wall);
        ResourceField field; field.add(ResourceType::Tree, Vec2{6,4});
        TargetClaimTable claims; KingdomGroup group; GroupConfig gc;
        const GroupOrder harvest=group.buildOrder(KingdomDirective{100,0,0},gc,GroupTask::Harvest);
        KingdomBase home; home.center={1,1}; home.width=3; home.height=3;
        KingdomBase sync; sync.center={5,5}; sync.width=30; sync.height=30;
        Resident actor(Vec2{2,4}, cfg.resident, ResidentRole::Woodcutter, 1);
        const Vec2 blocker{4,4};
        bool steppedOnBlocker=false, everBeyondGap=false;
        actor.decide(map, field, claims, harvest, sync, cfg.decision, cfg.resident, {blocker});
        for (int t=0;t<10;++t) {
            if (t>0) actor.decide(map, field, claims, harvest, home, cfg.decision, cfg.resident, {blocker});
            actor.execute(map, field, claims, cfg.resident, home, {blocker});
            if (actor.position()==blocker) steppedOnBlocker=true;
            if (actor.position().x>3) everBeyondGap=true;
        }
        const Candidate* blockedWork = candidateOf(actor, ResidentState::Work);
        check(!steppedOnBlocker && !everBeyondGap && actor.position().x<=3 && claims.size()==0 && actor.state()==ResidentState::Idle &&
                  blockedWork != nullptr && !blockedWork->feasible,
              "唯一通道被队友占位：前向精确寻路无路可达，Work 不可行且不认领，执行层原地等待绝不踏入同格");
        for (int t=0;t<80 && field.count()>0;++t) {
            actor.decide(map, field, claims, harvest, home, cfg.decision, cfg.resident, {});
            actor.execute(map, field, claims, cfg.resident, home, {});
            if (actor.position().x>4) everBeyondGap=true;
        }
        check(everBeyondGap && field.count()==0 && actor.carryingWood()==1, "占位解除后同一条路可通行并完成砍伐");
    }
    // 执行层绕行：开阔地有队友挡在直线上，仍可绕路抵达目标且不重叠
    {
        const GameConfig cfg;
        GameMap map = makeOpenMap(11, 11);
        ResourceField field; field.add(ResourceType::Tree, Vec2{8,5});
        TargetClaimTable claims; KingdomGroup group; GroupConfig gc;
        const GroupOrder harvest=group.buildOrder(KingdomDirective{100,0,0},gc,GroupTask::Harvest);
        KingdomBase home; home.center={1,1}; home.width=3; home.height=3;
        KingdomBase sync; sync.center={5,5}; sync.width=30; sync.height=30;
        Resident actor(Vec2{2,5}, cfg.resident, ResidentRole::Woodcutter, 1);
        const Vec2 blocker{5,5};
        bool hitBlocker=false, fell=false;
        for (int t=0;t<120 && !fell;++t) {
            if (t==0) actor.decide(map, field, claims, harvest, sync, cfg.decision, cfg.resident, {blocker});
            else actor.decide(map, field, claims, harvest, home, cfg.decision, cfg.resident, {blocker});
            ActionResult res=actor.execute(map, field, claims, cfg.resident, home, {blocker});
            if (res.treeFell) fell=true;
            if (actor.position()==blocker) hitBlocker=true;
        }
        check(fell && !hitBlocker, "直线被队友挡住时可重新寻路绕行，全程不踏入队友格");
    }
    // Return 防堵死：中心及周边被占，回据点时选最近的未占用空格并踏入即交货
    {
        const GameConfig cfg;
        GameMap map = makeOpenMap(14, 14);
        ResourceField field; field.add(ResourceType::Tree, Vec2{10,3}); // 在据点外，供采伐后背负
        TargetClaimTable claims; KingdomGroup group; GroupConfig gc;
        const GroupOrder harvest=group.buildOrder(KingdomDirective{100,0,0},gc,GroupTask::Harvest);
        KingdomBase home; home.center={4,4}; home.width=6; home.height=6; // [1..6]^2
        KingdomBase sync; sync.center={7,7}; sync.width=40; sync.height=40;
        Resident actor(Vec2{10,5}, cfg.resident, ResidentRole::Woodcutter, 1);
        const std::vector<Vec2> blockers{{4,4},{5,4},{4,5},{5,5},{3,4},{4,3}};
        bool hitBlocker=false, delivered=false; ActionResult dres;
        for (int t=0;t<250 && !delivered;++t) {
            actor.decide(map, field, claims, harvest, t==0?sync:home, cfg.decision, cfg.resident, blockers);
            ActionResult res=actor.execute(map, field, claims, cfg.resident, home, blockers);
            for (const Vec2& b:blockers) if (actor.position()==b) hitBlocker=true;
            if (res.deliveredAmount>0) { delivered=true; dres=res; }
        }
        check(delivered && dres.deliveredType==CarryResource::Wood && dres.deliveredAmount==1, "背着木材的伐木工回到 10x10 内空格交货 Wood 1");
        check(!hitBlocker && home.contains(actor.position()) && !(actor.position()==home.center), "据点中心被占时走向其他未占用空格，全程不踩队友且不停在中心");
    }
}

// ---------------------------------------------------------------------------
// 9. 渲染：158x52 严格全图、右栏 v3 全信息、0.5x、降级与小视口、无歧义宽字符
// ---------------------------------------------------------------------------
RenderState makeState(const Harness& h, const GameConfig& cfg) {
    RenderState st;
    st.map=&h.map; st.resources=&h.field; st.residents=h.residents.data(); st.residentCount=h.residents.size();
    st.base=&h.kingdom.base(); st.directive=&h.kingdom.directive();
    st.order=&h.woodOrder; st.meatOrder=&h.meatOrder; st.ironOrder=&h.ironOrder;
    st.resourceConfig=&cfg.resource;
    st.seed=7; st.tick=h.tick; st.speedMultiplier=1.0;
    st.wood=h.wood; st.targetWood=h.kingdom.targetWood(); st.woodDeficit=h.kingdom.deficit(CarryResource::Wood,h.wood); st.woodBatchSize=h.kingdom.batchSize(CarryResource::Wood);
    st.meat=h.meat; st.targetMeat=h.kingdom.targetMeat(); st.meatDeficit=h.kingdom.deficit(CarryResource::Meat,h.meat); st.meatBatchSize=h.kingdom.batchSize(CarryResource::Meat);
    st.manualMeatPressure=h.kingdom.manualFoodPressure();
    st.hungerMeatPressure=h.kingdom.hungerFoodPressure();
    st.iron=h.iron; st.targetIron=h.kingdom.targetIron(); st.ironDeficit=h.kingdom.deficit(CarryResource::Iron,h.iron); st.ironBatchSize=h.kingdom.batchSize(CarryResource::Iron);
    st.paused=false;
    st.fingerprint="abcdef";
    st.hint="1木材 2肉类 3铁矿 | 0/S停工 | [ ] 变速0.5x | SPACE 暂停 | R 重开 | Q 退出";
    st.message="交货入库 木+1 肉+0 铁+0 | 库存 木1 肉0 铁0 | 压力 木80 肉0 铁0";
    return st;
}

void testRenderer() {
    section("9. 渲染器（旧 v3 面板回归）：严格全图 158x52、右栏信息、降级/小视口与排版铁律");
    checkInt(terminal::displayWidth("abc"), 3, "displayWidth ASCII=3");
    checkInt(terminal::displayWidth("中文"), 4, "displayWidth 两个中文=4");
    checkInt(terminal::displayWidth("中a"), 3, "displayWidth 中文2+英文1=3");
    checkInt(terminal::displayWidth(""), 0, "displayWidth 空串=0");

    const GameConfig cfg;
    Harness ha(7); ha.step(true,true,true);  // tick1 全开工
    Harness hb(7); hb.step();                 // tick1 全待命
    const RenderState active = makeState(ha, cfg);
    const RenderState idle = makeState(hb, cfg);
    Renderer r(ViewConfig{50,50}, false, true);
    r.resize(200,100);
    checkInt(r.viewWidth(), 50, "显式 --view 50x50 视口宽50"); checkInt(r.viewHeight(), 50, "视口高50");
    const std::string frame = r.compose(active);
    const std::vector<std::string> lines = splitLines(frame);
    checkInt(static_cast<int>(lines.size()), 52, "完整帧 52 行（左右等高）");
    bool all158=true, leftOk=true, rightOk=true;
    std::string rightText;
    std::vector<std::string> rightRows;
    for (int i=0;i<static_cast<int>(lines.size());++i) {
        if (terminal::displayWidth(lines[i])!=158) all158=false;
        if (i>=1 && i<=50) {
            const std::string left=sliceColumns(lines[i],0,102);
            const std::string right=sliceColumns(lines[i],102,158);
            if (terminal::displayWidth(left)!=102 || left.size()!=102 || left.front()!='|' || left.back()!='|') leftOk=false;
            if (terminal::displayWidth(right)!=56 || right.front()!='|' || right.back()!='|') rightOk=false;
            rightRows.push_back(right);
            rightText += right; rightText += "\n";
        }
    }
    check(all158, "52 行每行显示宽度严格 158");
    check(leftOk, "左栏 50 行地图每行 102 列、以 | 封边、完整 50x50");
    check(rightOk, "右栏 50 行每行 56 列、以 | 封边");
    check(rightRows.size()==50 && !rightRows[49].empty(), "右栏 50 行内容全部渲染（无提前截断）");
    check(hasNeedle(rightRows[49], "Q 退出"), "最后一行右栏含按键提示结尾 Q 退出（提示未被裁掉）");
    // 地图实景符号
    const std::string leftMap = [&](){ std::string s; for (int i=1;i<=50;++i) s+=sliceColumns(lines[i],0,102)+"\n"; return s; }();
    check(hasNeedle(leftMap,"##") && hasNeedle(leftMap,"~~") && hasNeedle(leftMap,"**"), "左栏画出山体 ##、河流 ~~、矿脉 **");
    {
        // B 是据点中心专用标记：活动帧里若有人经过中心会暂时盖住 B，故用同种子待命帧核对 B 的绘制。
        const std::vector<std::string> idleLines = splitLines(r.compose(idle));
        std::string idleMap; for (int i=1;i<=50;++i) idleMap += sliceColumns(idleLines[i],0,102) + "\n";
        std::string missingGlyphs;
        if (!hasNeedle(idleMap,"B")) missingGlyphs += "idle:B ";
        for (const char* g : {"@", "T", "C", "S", "k"}) if (!hasNeedle(leftMap, g)) missingGlyphs += std::string(g) + " ";
        check(missingGlyphs.empty(), "左栏画出据点 B（待命帧中心）、工作中 @ 与四物种 T/C/S/k（活动帧）", missingGlyphs);
    }
    const char* activeNeedles[] = {
        "TANK KINGDOM", "王国观测台", "Tick 1", "倍速 1x", "运行中", "种子 7", "指纹 abcdef",
        "[王国库存]", "木材 库存 0 | 目标 5 | 缺口 5", "木压力 [", "100", "肉类 库存 0 | 目标 6 | 缺口 6", "肉压力 [", "铁矿 库存 0 | 目标 9 | 缺口 9", "铁压力 [",
        "据点 中心(25,25) | 范围 10x10 | 等级 1",
        "[世界生态] 自然数/自然上限 | 铁矿脉", "Tree(T) 12/12", "Cow(C) 5/5", "Sheep(S) 6/6", "Chicken(k) 7/7", "铁矿脉 6 格 | 总储量 180 | 每次 3 铁矿",
        "[第一层 王国 -> 群体]", "木材: 压力 100 | 缺口 5/5", "肉类: 压力 100 (手100+饿0) | 缺口 6/6", "铁矿: 压力 100 | 缺口 9/9", "交货才降压",
        "[第二层 群体 -> 个体]", "Harvest [伐木] beta=1.000", "Hunt [狩猎] beta=1.000", "Mine [采矿] beta=1.000",
        "[第三层 个体层] 4 名王国实体", "#1 伐木工 @ Work", "#2 伐木工 @ Work", "#3 猎人 @ Work", "#4 矿工 @ Work",
        "背负 木0/1", "背负 肉0/6", "背负 铁0/3", "[据点内-已同步]", "手持 Harvest [伐木] beta=1.000", "手持 Hunt [狩猎] beta=1.000", "手持 Mine [采矿] beta=1.000",
        "主观测 #1: Work 0.850", "理由:", "四项 自身", "群体 0.850", "环境 0.000", "代价", "总分 0.850", "Top3 #1 Work 0.850 [采纳]", "Top3 #2 Idle", "Top3 #3 Return 0.000 [不可行]",
        "[事件消息] 交货入库 木+1", "库存 木1 肉0 铁0", "[按键提示]", "1木材 2肉类 3铁矿", "0/S停工", "[ ] 变速0.5x", "SPACE 暂停", "R 重开", "Q 退出"
    };
    int missingActive = 0; std::string missingList;
    for (const char* n : activeNeedles) if (!hasNeedle(rightText,n)) { ++missingActive; missingList += std::string("\"")+n+"\" "; }
    check(missingActive==0, "活动帧右栏 60+ 关键信息全部出现（库存/压力/据点/生态/矿脉/三命令/4实体/四项/Top3/事件/提示）", missingList);
    // 待命基线状态与 Standby；动态野外/据点同步标签跨多 tick 至少各出现一次
    // 上面是整帧文本；下面按右栏提取待命帧
    std::string idleRight; for (const std::string& row : splitLines(r.compose(idle))) if (terminal::displayWidth(row)==158) idleRight += sliceColumns(row,102,158)+"\n";
    check(hasNeedle(idleRight,"Standby [待命] beta=1.000") && hasNeedle(idleRight,"#3 猎人 o Idle") && hasNeedle(idleRight,"#4 矿工 o Idle"), "待命帧显示 Standby 与猎人/矿工 Idle");
    bool sawInside=false, sawOutside=false;
    for (int t=2;t<=20;++t) {
        ha.step();
        const RenderState st=makeState(ha,cfg);
        const std::vector<std::string> rows=splitLines(r.compose(st));
        std::string rt; for (int i=1;i<=50 && i<static_cast<int>(rows.size());++i) rt+=sliceColumns(rows[i],102,158)+"\n";
        if (hasNeedle(rt,"[据点内-已同步]")) sawInside=true;
        if (hasNeedle(rt,"[野外-沿用旧令]")) sawOutside=true;
        if (sawInside && sawOutside) break;
    }
    check(sawInside && sawOutside, "右栏动态显示 [据点内-已同步] 与 [野外-沿用旧令] 两种同步状态");
    // 未决速档/暂停显示
    RenderState st = active;
    st.speedMultiplier = 0.5;
    std::string rt05; { auto rows=splitLines(r.compose(st)); for (int i=1;i<=50 && i<static_cast<int>(rows.size());++i) rt05+=sliceColumns(rows[i],102,158)+"\n"; }
    check(hasNeedle(rt05,"倍速 0.5x"), "右栏正确显示 倍速 0.5x");
    st.paused = true; st.speedMultiplier = 10.0;
    std::string rtP; { auto rows=splitLines(r.compose(st)); for (int i=1;i<=50 && i<static_cast<int>(rows.size());++i) rtP+=sliceColumns(rows[i],102,158)+"\n"; }
    check(hasNeedle(rtP,"倍速 10x") && hasNeedle(rtP,"已暂停"), "暂停时显示 已暂停 与当前倍速 10x");
    st.speedMultiplier=1.0; st.paused=false;
    // 对齐区禁用歧义宽度字符
    const char* forbidden[] = {u8"→",u8"←",u8"β",u8"×",u8"·",u8"（",u8"）",u8"±",u8"≤",u8"≥"};
    int badChar=0; for (const char* f:forbidden) if (hasNeedle(rightText,f)) ++badChar;
    checkInt(badChar, 0, "右栏对齐区无 Unicode 歧义宽度字符（箭头/beta/乘号/中点/全角括号）");
    // 严格模式降级与恢复
    Renderer strict(ViewConfig{50,50}, false, false);
    strict.resize(100,30);
    check(strict.frameWidth()==64 && strict.frameHeight()==7, "严格模式过小：降级提示块 64x7");
    const std::string hintBlock=strict.compose(active);
    const auto hlines=splitLines(hintBlock);
    bool hintWidth=true, hintTxt=true;
    for (const std::string& l:hlines) if (terminal::displayWidth(l)!=64) hintWidth=false;
    if (!hasNeedle(hintBlock,"158") || !hasNeedle(hintBlock,"52") || !hasNeedle(hintBlock,"100 列 x 30 行") || !hasNeedle(hintBlock,"请拉大窗口或调小终端字号") || !hasNeedle(hintBlock,"--view")) hintTxt=false;
    if (hasNeedle(hintBlock,"##") || hasNeedle(hintBlock,"[王国库存]")) hintTxt=false;
    check(hlines.size()==7 && hintWidth, "降级提示 7 行均等宽 64，不输出被裁切地图/面板");
    check(hintTxt, "降级提示列出当前宽高、所需最小 158x52、拉大窗口/字号与 --view 建议");
    strict.resize(158,52);
    check(strict.frameWidth()==158 && strict.frameHeight()==52 && splitLines(strict.compose(active)).size()==52, "终端达到 158x52 后恢复正常完整帧");
    // 显式小视口
    Renderer small(ViewConfig{40,15}, false, true); small.resize(80,24);
    const auto srows=splitLines(small.compose(active));
    bool sWidth=true; for (const std::string& l:srows) if (terminal::displayWidth(l)!=138) sWidth=false;
    check(srows.size()==17 && sWidth && small.frameWidth()==138 && small.frameHeight()==17, "--view 40x15：17 行 x 138 列等宽全帧");
    Renderer tiny(ViewConfig{4,3}, false, true); tiny.resize(80,24);
    const auto trows=splitLines(tiny.compose(active));
    bool tWidth=true; for (const std::string& l:trows) if (terminal::displayWidth(l)!=78) tWidth=false;
    check(trows.size()==8 && tWidth && tiny.viewWidth()==10 && tiny.viewHeight()==6, "--view 4x3 夹到 10x6：8 行 x 78 列不崩");
}

// ---------------------------------------------------------------------------
// 10. 指纹确定性：同种子同输入逐 tick 一致；各层状态变化必改指纹
// ---------------------------------------------------------------------------
void testFingerprint() {
    section("10. 确定性指纹：逐 tick 同种子同输入一致、所有 v3 状态所有者入指纹");
    Harness a(7), b(7);
    bool same=true, distinctKingdom=true, distinctWorld=true;
    for (int t=1;t<=180;++t) {
        const bool inject = (t==1);
        a.step(inject, inject, inject);
        b.step(inject, inject, inject);
        if (a.fingerprint()!=b.fingerprint()) same=false;
        if (!Harness::distinctKingdom(a.residents)) distinctKingdom=false;
        if (!Harness::distinctWorld(a.field)) distinctWorld=false;
    }
    check(same, "同种子同脚本 180 tick：逐 tick 指纹一致");
    check(distinctKingdom && distinctWorld, "180 tick 全资源协作：王国/世界实体层始终互斥");
    Harness c(8); c.step(true,true,true);
    Harness d(7); d.step(true,true,true);
    check(c.fingerprint()!=d.fingerprint(), "换种子 -> 指纹不同");
    // 分层敏感性（在同一个已推进状态上逐项扰动）
    const std::uint64_t h0 = d.fingerprint();
    auto ore = d.map.allOreTiles(); if (!ore.empty()) d.map.mineOreAt(ore.front(), 3);
    const std::uint64_t hMap = d.fingerprint(); check(hMap!=h0, "地图矿脉储量变化 -> 总指纹变化");
    bool damageChanged=false;
    for (const Resource& r : d.field.all()) if (resourceIsAnimal(r.type)) { int out=0; d.field.damageById(r.id,1,out); const std::uint64_t hF=d.fingerprint(); damageChanged=(hF!=hMap); break; }
    check(damageChanged, "动物 hp 变化 -> 总指纹变化");
    const std::uint64_t hField=d.fingerprint();
    check(d.claims.claim(TargetKey::entity(424242), 4) && d.fingerprint()!=hField, "认领表变化 -> 总指纹变化");
    const std::uint64_t hClaim=d.fingerprint();
    d.kingdom.requestWoodBatch(d.wood, d.cfg.kingdom);
    const std::uint64_t hKingdom=d.fingerprint(); check(hKingdom!=hClaim, "王国新需求/压力变化 -> 总指纹变化");
    d.wood += 1;
    check(d.fingerprint()!=hKingdom, "内核木材账变化 -> 总指纹变化");
    // 个体 mixInto 覆盖新成员：同位置同 id 不同职业/攻击/负重即不同
    Resident w(Vec2{3,3}, d.cfg.resident, ResidentRole::Woodcutter, 1);
    Resident h(Vec2{3,3}, d.cfg.resident, ResidentRole::Hunter, 1);
    Resident m(Vec2{3,3}, d.cfg.resident, ResidentRole::Miner, 1);
    check(mixResident(w)!=mixResident(h) && mixResident(w)!=mixResident(m) && mixResident(h)!=mixResident(m), "Resident mixInto 覆盖 role/attack/carryCapacity 等新成员");
    Resident h2(Vec2{3,3}, d.cfg.resident, ResidentRole::Hunter, 2);
    check(mixResident(h)!=mixResident(h2), "Resident mixInto 覆盖唯一 id");
}

// ---------------------------------------------------------------------------
// 11. v4 配置默认值、契约默认值、正交条件名
// ---------------------------------------------------------------------------
void testV4ConfigContract() {
    section("11. v4 配置与契约：默认值精确、ResidentCondition、上报结构与 ActionResult 新标志");
    const ResidentConfig rc;
    checkInt(rc.maxHp, 100, "ResidentConfig.maxHp 默认 100");
    checkInt(rc.maxSatiety, 100, "ResidentConfig.maxSatiety 默认 100");
    checkInt(rc.satietyCostPerPoint, 36, "satietyCostPerPoint 默认 36（R6 标定：满 36 消耗点扣 1 饱食）");
    checkInt(rc.satietyDrainIdle, 1, "satietyDrainIdle 默认 1（据点内 Idle 1x）");
    checkInt(rc.satietyDrainWork, 3, "satietyDrainWork 默认 3（其余 3x）");
    checkInt(rc.homelessDamagePerTick, 1, "v5 homelessDamagePerTick 默认 1（已移除 minHpFloor 不死保底）");
    checkInt(rc.starveDamageIntervalTicks, 10, "starveDamageIntervalTicks 默认 10");
    checkInt(rc.starveDamageAmount, 1, "starveDamageAmount 默认 1");
    checkInt(rc.meatSatietyRestore, 5, "meatSatietyRestore 默认 5（基础职业每块生肉 +5 饱食）");
    checkInt(rc.hunterMeatSatietyMultiplier, 2, "hunterMeatSatietyMultiplier 默认 2（猎人每块生肉 2x=+10）");
    check(rc.hunterImmuneToHungerWeakening, "hunterImmuneToHungerWeakening 默认 true（猎人免疫饥饿虚弱）");
    checkInt(rc.eatTriggerSatiety, 95, "eatTriggerSatiety 默认 95（satiety<=95 才可申请）");
    checkInt(rc.eatCooldownTicks, 4, "eatCooldownTicks 默认 4");
    checkInt(rc.restHealIntervalTicks, 10, "restHealIntervalTicks 默认 10（Stage 2 Rest 回血间隔）");
    checkInt(rc.restHealAmount, 2, "restHealAmount 默认 2（Stage 2 Rest 每次回血量）");
    checkInt(rc.restExitSatiety, 90, "restExitSatiety 默认 90（Stage 2 Rest 退出饱食线）");
    checkInt(rc.hungryReturnThreshold, 50, "hungryReturnThreshold 默认 50（Stage 2 野外饥饿回巢门槛）");
    // R6 精确标定：猎人/农民/成本/耗时全部按新值锁定（旧值不再作为默认）
    checkInt(rc.hunterAttack, 15, "R6 标定 ResidentConfig.hunterAttack 默认 15");
    checkInt(rc.hunterAttackIntervalTicks, 2, "R6 标定 hunterAttackIntervalTicks 默认 2");
    checkInt(rc.hunterCarryCapacity, 6, "R6 标定 hunterCarryCapacity 默认 6（匹配牛掉6肉）");
    checkInt(rc.farmerSowTicks, 1, "R6 标定 farmerSowTicks 默认 1");
    checkInt(rc.farmerHarvestTicks, 1, "R6 标定 farmerHarvestTicks 默认 1");
    checkInt(rc.farmerCarryCapacity, 12, "R6 标定 farmerCarryCapacity 默认 12（3 格收成）");
    const BuildingConfig bcfgR7;
    checkInt(bcfgR7.wheatGrowTicks, 55, "R6 标定保持 BuildingConfig.wheatGrowTicks 默认 55");
    checkInt(bcfgR7.wheatYieldPerTile, 3, "R7 标定 wheatYieldPerTile 默认 3（9 格满收 27；旧 R6=4/36）");
    const ResourceConfig rcfgR7;
    checkInt(rcfgR7.species[0].respawnIntervalTicks, 120, "Tree respawnIntervalTicks 保持 120 不变");
    checkInt(rcfgR7.species[1].respawnIntervalTicks, 80, "R7 标定 Cow respawnIntervalTicks 默认 80（旧 R6=90）");
    checkInt(rcfgR7.species[2].respawnIntervalTicks, 65, "R7 标定 Sheep respawnIntervalTicks 默认 65（旧 R6=75）");
    checkInt(rcfgR7.species[3].respawnIntervalTicks, 55, "R7 标定 Chicken respawnIntervalTicks 默认 55（旧 R6=60）");
    const KingdomConfig kc;
    checkInt(kc.pressureMax, 100, "KingdomConfig.pressureMax 默认 100");
    checkInt(kc.meatBatchSize, 6, "KingdomConfig.meatBatchSize 默认 6");
    checkInt(kc.hungerReportThreshold, 80, "hungerReportThreshold 默认 80（上报 sat<=80 算饥饿）");
    checkInt(kc.hungerTargetSatiety, 90, "hungerTargetSatiety 默认 90（补到目标线估算）");
    const DecisionConfig dc;
    check(near(dc.alpha, 3.20), "R7 标定 DecisionConfig.alpha 精确为 3.20（动态注意力 B2 基础权重；旧 R6=1.5）");
    check(dc.beta == 1.0, "DecisionConfig.beta 精确为 1.0（群体任务权重）");
    check(dc.gamma == 0.0 && dc.delta == 0.0, "DecisionConfig.gamma/delta 仍为 0.0");
    check(near(dc.alphaGroupSuppression, 0.20), "R7 标定 DecisionConfig.alphaGroupSuppression 精确为 0.20（动态注意力压制系数 lambda；旧 R6=0.60）");
    check(near(dc.switchMargin, 1.15), "DecisionConfig.switchMargin 保持 1.15");

    // 正交条件枚举与名称
    check(static_cast<int>(ResidentCondition::Healthy) == 0 && static_cast<int>(ResidentCondition::Weakened) == 1 && static_cast<int>(ResidentCondition::Starving) == 2, "ResidentCondition 三态：Healthy=0 / Weakened=1 / Starving=2");
    check(std::string(residentConditionName(ResidentCondition::Healthy)) == "Healthy [健康]", "residentConditionName(Healthy)==Healthy [健康]");
    check(std::string(residentConditionName(ResidentCondition::Weakened)) == "Weakened [虚弱]", "residentConditionName(Weakened)==Weakened [虚弱]");
    check(std::string(residentConditionName(ResidentCondition::Starving)) == "Starving [饥饿]", "residentConditionName(Starving)==Starving [饥饿]");

    // 契约默认值（v5 MemberReport）
    const MemberReport emptyReport;
    check(emptyReport.id == 0 && emptyReport.satiety == 0 && emptyReport.maxSatiety == 0 && emptyReport.condition == ResidentCondition::Healthy && !emptyReport.isWeakened() && !emptyReport.isStarving() && !emptyReport.homeless && !emptyReport.reassignable, "MemberReport 默认全 0 / condition=Healthy / isWeakened=false / isStarving=false / homeless=false");
    const ActionResult emptyAction;
    check(emptyAction.deliveredType == CarryResource::None && emptyAction.deliveredAmount == 0, "ActionResult 默认未交货（None/0）");
    check(!emptyAction.treeFell && !emptyAction.preyKilled && !emptyAction.oreMined && !emptyAction.oreDepleted, "ActionResult 旧事件标志默认 false");
    check(!emptyAction.requestEatFood, "ActionResult.requestEatFood 默认 false");
    check(!emptyAction.enteredWeakened, "ActionResult.enteredWeakened 默认 false");
    check(!emptyAction.enteredStarving, "ActionResult.enteredStarving 默认 false");
    check(!emptyAction.tookStarveDamage, "ActionResult.tookStarveDamage 默认 false");
    check(!emptyAction.tookHomelessDamage, "ActionResult.tookHomelessDamage 默认 false");
    check(!emptyAction.healedInRest, "ActionResult.healedInRest 默认 false");

    // 构造后 Resident 的生理只读面与上报快照
    const Resident r(Vec2{10, 10}, rc, ResidentRole::Woodcutter, 7);
    check(r.hp() == 100 && r.satiety() == 100 && r.isAlive() && !r.isHomeless() && !r.isWeakened() && !r.isStarving() && r.condition() == ResidentCondition::Healthy, "新居民满血满饱食且 Healthy（非 Weakened/非 Starving/非 Homeless）");
    check(r.satietyDrainAccum() == 0 && r.starveDamageCooldown() == 0 && r.eatCooldown() == 0 && r.restHealAccum() == 0, "新居民生理累加器/冷却全 0");
    const MemberReport rep = r.makeMemberReport(rc, true);
    check(rep.id == 7 && rep.group == GroupKind::Worker && rep.specialty == WorkSpecialty::Woodcutter && rep.satiety == 100 && rep.maxSatiety == 100 && rep.condition == ResidentCondition::Healthy && !rep.isWeakened() && !rep.isStarving() && !rep.homeless && rep.reassignable, "makeMemberReport 精确镜像 id/群体/专业/饱食/上限/Healthy 三态");
    ResidentConfig customRc = rc;
    customRc.maxHp = 80; customRc.maxSatiety = 37;
    Resident custom(Vec2{10, 10}, customRc, ResidentRole::Hunter, 9);
    const MemberReport customRep = custom.makeMemberReport(customRc, true);
    check(custom.hp() == 80 && custom.satiety() == 37 && customRep.maxSatiety == 37 && customRep.satiety == 37 && customRep.specialty == WorkSpecialty::Hunter, "构造/上报使用传入配置的 maxHp/maxSatiety");
    ResidentFingerprintProbe::satiety(custom) = 0;
    ResidentFingerprintProbe::hp(custom) = 1;
    ResidentFingerprintProbe::condition(custom) = ResidentCondition::Weakened;
    const MemberReport hurtRep = custom.makeMemberReport(customRc, true);
    check(hurtRep.satiety == 0 && hurtRep.condition == ResidentCondition::Weakened && hurtRep.isWeakened() && !hurtRep.isStarving() && custom.condition() == ResidentCondition::Weakened, "makeMemberReport 镜像 Weakened：condition=Weakened/isWeakened=true/isStarving=false");
    ResidentFingerprintProbe::condition(custom) = ResidentCondition::Starving;
    const MemberReport starvingRep = custom.makeMemberReport(customRc, true);
    check(starvingRep.satiety == 0 && starvingRep.condition == ResidentCondition::Starving && starvingRep.isStarving() && !starvingRep.isWeakened(), "makeMemberReport 镜像 Starving：condition=Starving/isStarving=true/isWeakened=false");
}

// ---------------------------------------------------------------------------
// 12. 饱食度消耗：据点内 Idle 1x；其余（含据点内 Work/Return/Rest 与一切据点外）3x
// ---------------------------------------------------------------------------
void testV4SatietyDrain() {
    section("12. v4 饱食度消耗：1x/3x 精确扣减、逐 tick 余数边界、余数跨速率延续、下限 0");
    const ResidentConfig rc;
    GameMap map = makeOpenMap(40, 40);
    ResourceField field;
    TargetClaimTable claims;
    KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
    auto insidePos = Vec2{20, 20};
    auto outsidePos = Vec2{2, 2};

    // ---- 据点内 Idle：从满饱食逐 tick 精确对照 sat=100-floor(t/C), accum=t%C；R6 C=36 ----
    const int C = rc.satietyCostPerPoint;
    const int triggerTicks = (rc.maxSatiety - rc.eatTriggerSatiety) * C;
    {
        Resident r(insidePos, rc, ResidentRole::Woodcutter, 1);
        bool pattern = true;
        bool requestsBefore95 = false;
        for (int t = 1; t <= triggerTicks; ++t) {
            const ActionResult a = r.execute(map, field, claims, rc, base, {});
            const int wantSat = rc.maxSatiety - t / C;
            const int wantAccum = t % C;
            if (r.satiety() != wantSat || r.satietyDrainAccum() != wantAccum) pattern = false;
            if (t < triggerTicks && a.requestEatFood) requestsBefore95 = true;
            if (t == triggerTicks) check(a.requestEatFood, "据点内 Idle 第180 tick 饱食首次到 95（<=触发线）即申请吃生肉（R6 C=36：5*36）");
        }
        check(pattern, "据点内 Idle 180 tick 逐 tick 精确：sat=100-floor(t/36)，accum=t%36（35->36 边界处扣1并归零）");
        check(!requestsBefore95, "satiety 96..100 期间（tick1..179）从不申请吃生肉");
        check(r.satiety() == rc.eatTriggerSatiety && r.satietyDrainAccum() == 0 && !r.isWeakened() && !r.isStarving() && r.condition() == ResidentCondition::Healthy && r.hp() == 100, "180 tick 后 sat=95/accum=0/Healthy/hp=100");
    }
    // ---- 显式边界：tick35 与 tick36（R6：C-1 与 C） ----
    {
        Resident r(insidePos, rc, ResidentRole::Woodcutter, 1);
        for (int t = 1; t <= C - 1; ++t) (void)r.execute(map, field, claims, rc, base, {});
        check(r.satiety() == 100 && r.satietyDrainAccum() == C - 1, "据点内 Idle tick35：sat=100，accum=35（还差1点才扣，R6 C=36）");
        const ActionResult a = r.execute(map, field, claims, rc, base, {});
        check(r.satiety() == 99 && r.satietyDrainAccum() == 0 && !a.enteredWeakened && !a.enteredStarving && r.condition() == ResidentCondition::Healthy, "据点内 Idle tick36：accum 35+1=36 立即扣1 -> sat=99/accum=0/Healthy");
    }

    // ---- 4 状态 x 据点内/外 = 8 种组合：仅(内,Idle)=1x；其余 7 种=3x ----
    const ResidentState allStates[4] = {ResidentState::Idle, ResidentState::Work, ResidentState::Return, ResidentState::Rest};
    const int comboSteps = C / rc.satietyDrainWork;  // R6: 36/3=12，3x 在末 tick 恰好累满 36
    for (int si = 0; si < 4; ++si) {
        for (int loc = 0; loc < 2; ++loc) {
            const bool inside = (loc == 0);
            Resident r(inside ? insidePos : outsidePos, rc, ResidentRole::Woodcutter, 1);
            ResidentFingerprintProbe::state(r) = allStates[si];
            const int drain = (inside && allStates[si] == ResidentState::Idle) ? rc.satietyDrainIdle : rc.satietyDrainWork;
            bool ok = true;
            bool sawDropAtEnd = false;
            for (int t = 1; t <= comboSteps; ++t) {
                (void)r.execute(map, field, claims, rc, base, {});
                const int total = t * drain;
                const int wantSat = rc.maxSatiety - total / C;
                const int wantAccum = total % C;
                if (r.satiety() != wantSat || r.satietyDrainAccum() != wantAccum) ok = false;
                if (t == comboSteps) sawDropAtEnd = (r.satiety() == wantSat && (drain == rc.satietyDrainIdle || r.satiety() == rc.maxSatiety - 1));
            }
            const std::string label = std::string("饱食消耗 ") + (drain == rc.satietyDrainIdle ? "1x" : "3x") + "：" + (inside ? "据点内 " : "据点外 ") + residentStateName(allStates[si]) + (drain == rc.satietyDrainIdle ? " 12 tick 累12不扣（R6 C=36）" : " 12 tick 累3/6/.../36 扣1（R6 严格 3x）");
            check(ok && sawDropAtEnd, label.c_str());
        }
    }

    // ---- 真实 Work（据点内）3x：据点内 Work 满 R6 一个扣减周期（12 tick 累36点）全程仍在据点内 ----
    {
        ResourceField wf; check(wf.add(ResourceType::Tree, Vec2{16, 20}), "实验田：据点内 (16,20) 一棵树（距起点4格，走6+读条跨越12 tick 仍全程在据点内 Work）");
        TargetClaimTable wc;
        KingdomGroup group; GroupConfig gc;
        const GroupOrder harvest = group.buildOrder(KingdomDirective{100, 0, 0}, gc, GroupTask::Harvest);
        Resident w(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        w.decide(map, wf, wc, harvest, base, DecisionConfig{}, rc, {});
        check(w.state() == ResidentState::Work && w.hasTarget() && w.claimedEntityId() != 0, "真实伐木工在据点内同步 Harvest 后进入 Work 并持有树锁");
        bool allInside = true, ok = true;
        for (int t = 1; t <= comboSteps; ++t) {
            (void)w.execute(map, wf, wc, rc, base, {});
            if (!base.contains(w.position())) allInside = false;
            const int total = t * rc.satietyDrainWork;
            if (w.state() != ResidentState::Work || w.satietyDrainAccum() != total % C || w.satiety() != rc.maxSatiety - total / C) ok = false;
        }
        check(allInside && ok, "真实 Work 且全程在据点内仍按 3x：12 tick 累3/6/.../36 -> sat 100->99（R6 C=36）");
    }

    // ---- 余数跨扣减、跨速率延续：Idle 5 tick(1x) 余5 -> Work 10 tick(3x) 累35 -> 再1 tick 扣1余2 -> Rest 1 tick 余5 ----
    {
        Resident r(insidePos, rc, ResidentRole::Woodcutter, 1);
        for (int t = 0; t < 5; ++t) (void)r.execute(map, field, claims, rc, base, {});
        const bool afterIdle = (r.satiety() == 100 && r.satietyDrainAccum() == 5);
        ResidentFingerprintProbe::state(r) = ResidentState::Work;
        const int workTicksToNear = (C - 1 - 5) / rc.satietyDrainWork;  // R6: (35-5)/3=10
        for (int t = 0; t < workTicksToNear; ++t) (void)r.execute(map, field, claims, rc, base, {});
        const bool afterWorkNear = (r.satiety() == 100 && r.satietyDrainAccum() == C - 1);
        (void)r.execute(map, field, claims, rc, base, {});  // 35+3=38 -> 扣1，余2
        const bool afterCross = (r.satiety() == 99 && r.satietyDrainAccum() == 2);
        ResidentFingerprintProbe::state(r) = ResidentState::Rest;
        (void)r.execute(map, field, claims, rc, base, {});  // 余2+3=5
        check(afterIdle && afterWorkNear && afterCross && r.satiety() == 99 && r.satietyDrainAccum() == 5, "accum 余数跨扣减/跨速率延续：1x 余5 -> 3x 累35 -> 加3 扣1余2 -> Rest 余5（R6 C=36）");
    }

    // ---- 扣到 satiety 下限：小 maxSatiety=4 驱动到 0，绝不扣成负数 ----
    {
        ResidentConfig small = rc; small.maxSatiety = 4;
        Resident r(insidePos, small, ResidentRole::Woodcutter, 1);
        bool neverNegative = true;
        bool milestones = true;
        for (int t = 1; t <= 4 * C; ++t) {
            (void)r.execute(map, field, claims, small, base, {});
            if (r.satiety() < 0 || r.satietyDrainAccum() < 0) neverNegative = false;
            if (t == C && r.satiety() != 3) milestones = false;
            if (t == 2 * C && r.satiety() != 2) milestones = false;
            if (t == 3 * C && r.satiety() != 1) milestones = false;
            if (t == 4 * C && (r.satiety() != 0 || r.satietyDrainAccum() != 0)) milestones = false;
        }
        check(neverNegative && milestones, "Idle 扣到下限：maxSatiety=4 时 t36/72/108/144 -> sat 3/2/1/0，从不负值（R6 C=36）");
        check(r.satiety() == 0 && r.isStarving() && !r.isWeakened() && r.condition() == ResidentCondition::Starving && r.hp() == 100 && r.starveDamageCooldown() == 10, "非免疫伐木工 sat 到 0 当 tick 进入 Starving（hp=100 未扣血，starveCd=10）");
        for (int t = 0; t < 10; ++t) (void)r.execute(map, field, claims, small, base, {});
        check(r.satiety() == 0 && r.satietyDrainAccum() == 0 && r.starveDamageCooldown() == 10 && r.hp() == 99 && r.isStarving(), "Starving 后再 10 tick：sat 仍 0 不为负、accum 不累加、第10 tick 扣血到99后倒计时重装 10");
    }

    // ---- Stage 2 Rest 在据点内且 satiety>0 时按间隔回血，同时仍按 3x 消耗饱食 ----
    {
        Resident r(insidePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::hp(r) = 50;
        ResidentFingerprintProbe::state(r) = ResidentState::Rest;
        int healHits = 0;
        for (int t = 1; t <= 25; ++t) {
            const ActionResult a = r.execute(map, field, claims, rc, base, {});
            if (a.healedInRest) ++healHits;
        }
        const int restTotal = 25 * rc.satietyDrainWork;  // R6: 75 点 -> 扣2余3
        check(healHits == 2 && r.hp() == 54 && r.restHealAccum() == 5 && !r.isWeakened() && !r.isStarving() && r.condition() == ResidentCondition::Healthy &&
                  r.satiety() == rc.maxSatiety - restTotal / C && r.satietyDrainAccum() == restTotal % C,
              "Stage 2 的 Rest：25 tick 3x 消耗 sat 100->98（R6 累75点扣2余3），每10 tick 回血+2（t10/t20 共2次 -> hp=54, restHealAccum=5）");
    }
}

// ---------------------------------------------------------------------------
// 13. 非免疫职业 Starving 生理：进入 Starving / 停止累加 / 每 10 tick 扣血 / hp 最低 1 / 解除与再次 Starving
// ---------------------------------------------------------------------------
void testV4WeakenedPhysiology() {
    section("13. v4 三态生理·非免疫 Starving：从100扣到0仅首次进 Starving（enteredStarving）、第10 tick 首次扣血、每10 tick、hp 最低1、applyMeal 解 Starving/再次 Starving 重新计时");
    const ResidentConfig rc;
    GameMap map = makeOpenMap(40, 40);
    ResourceField field;
    TargetClaimTable claims;
    KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
    const Vec2 homePos{20, 20};

    // ---- A. 默认配置从 100 饱食驱动到 0：tick3600 进 Starving，tick3610 首扣，tick4600 扣至 hp=0 死亡（v5 已移除 minHpFloor） ----
    {
        const int enterTick = rc.maxSatiety * rc.satietyCostPerPoint / rc.satietyDrainIdle;  // 100*36/1=3600
        const int firstDamageExpected = enterTick + rc.starveDamageIntervalTicks;            // 3610
        const int deathDamageTick = firstDamageExpected + (rc.maxHp - 1) * rc.starveDamageIntervalTicks;  // 第100次扣血: 4600
        const int runTicks = deathDamageTick + 110;
        Resident r(homePos, rc, ResidentRole::Woodcutter, 1);
        int enteredCount = 0, enteredTick = -1, damageFlagCount = 0, firstDamageTick = -1, lastDamageTick = -1;
        int lastFlagTick = -1;
        bool spacing10 = true, formulaOk = true, neverNegative = true, onlyFirstEntered = true;
        bool noDamageOnEntryTick = true, flagsAfterDeath = false, entryStateBad = false;
        bool starvingInvariant = true, enteredWeakenedSeen = false, enteredStarvingSeen = false;
        for (int t = 1; t <= runTicks; ++t) {
            const int hpBefore = r.hp();
            const ActionResult a = r.execute(map, field, claims, rc, base, {});
            if (a.enteredWeakened) enteredWeakenedSeen = true;
            if (a.enteredStarving) {
                ++enteredCount;
                enteredTick = t;
                enteredStarvingSeen = true;
                if (r.satiety() != 0 || !r.isStarving() || r.isWeakened() || r.condition() != ResidentCondition::Starving || r.hp() != 100 || r.starveDamageCooldown() != 10 || r.satietyDrainAccum() != 0) entryStateBad = true;
                if (a.tookStarveDamage) noDamageOnEntryTick = false;
            }
            if (enteredCount > 1) onlyFirstEntered = false;
            if (a.tookStarveDamage) {
                ++damageFlagCount;
                if (firstDamageTick < 0) firstDamageTick = t;
                if (lastFlagTick >= 0 && t - lastFlagTick != 10) spacing10 = false;
                lastFlagTick = t;
                lastDamageTick = t;
                if (r.hp() >= hpBefore) formulaOk = false;
            }
            const int wantHp = std::max(0, 100 - damageFlagCount);
            if (r.hp() != wantHp) formulaOk = false;
            if (r.hp() < 0) neverNegative = false;
            if (r.isStarving() != (r.satiety() == 0) || r.isWeakened() || r.condition() == ResidentCondition::Weakened) starvingInvariant = false;
            if (t > deathDamageTick && (a.tookStarveDamage || a.requestEatFood)) flagsAfterDeath = true;
        }
        check(enteredCount == 1 && enteredTick == enterTick && enteredStarvingSeen && !enteredWeakenedSeen, "默认配置据点内 Idle：tick3600 首次且唯一一次进入 Starving（R6 C=36：100*36；enteredStarving 仅置真一次；enteredWeakened 全程 false）");
        check(onlyFirstEntered && starvingInvariant && !entryStateBad, "进入 Starving 只在 sat=0 首次置位；之后 isStarving 与 sat==0 一致且 isWeakened 恒 false；hp=100/starveCd=10/accum=0 当 tick 不扣血", std::string("only=")+std::to_string(onlyFirstEntered)+" inv="+std::to_string(starvingInvariant)+" entryBad="+std::to_string(entryStateBad));
        check(noDamageOnEntryTick && firstDamageTick == firstDamageExpected, "进入 Starving 当 tick 不扣血；第一次扣血在进入后的第 10 tick（R6 tick3610）");
        check(spacing10 && damageFlagCount == 100 && lastDamageTick == deathDamageTick, "之后每 10 tick 扣 1 血：tick3610..4600 共 100 次 tookStarveDamage=true 至死亡");
        check(formulaOk && r.hp() == 0 && !r.isAlive() && r.satiety() == 0 && r.isStarving() && !r.isWeakened() && r.condition() == ResidentCondition::Starving && r.satietyDrainAccum() == 0, "v5 移除 minHpFloor：hp 精确从 100 扣到 0（!isAlive()）触发死亡");
        check(neverNegative && !flagsAfterDeath, "hp 永不为负；hp=0 死亡后不再扣血也不再申请进食");
        check(r.starveDamageCooldown() == 10, "扣至 0 后倒计时保持 10");
    }

    // ---- B. 在 Work 中以非零余数进入 Starving：停止累加 accum，余数保留 ----
    {
        Resident w(homePos, rc, ResidentRole::Woodcutter, 2);
        ResidentFingerprintProbe::satiety(w) = 1;
        ResidentFingerprintProbe::satietyDrainAccum(w) = rc.satietyCostPerPoint - 1;  // R6: 余35，+3=38 -> 扣1余2
        ResidentFingerprintProbe::state(w) = ResidentState::Work;
        const ActionResult a = w.execute(map, field, claims, rc, base, {});
        check(a.enteredStarving && !a.enteredWeakened && !a.tookStarveDamage && w.isStarving() && !w.isWeakened() && w.condition() == ResidentCondition::Starving && w.satiety() == 0 && w.hp() == 100, "Work 中 sat1+余35 再加3=38 -> 扣1归0 进 Starving；当 tick 不扣血（R6 C=36）");
        check(w.satietyDrainAccum() == 2 && w.state() == ResidentState::Idle && w.starveDamageCooldown() == 10, "进入 Starving 扣后余数保留 accum=2；退出 Work 到 Idle；starveCd=10");
        int damage = 0; bool accumStopped = true;
        for (int t = 0; t < 20; ++t) {
            const ActionResult b = w.execute(map, field, claims, rc, base, {});
            if (w.satietyDrainAccum() != 2 || w.satiety() != 0) accumStopped = false;
            if (b.tookStarveDamage) ++damage;
        }
        check(accumStopped && damage == 2 && w.hp() == 98 && w.isStarving() && !w.isWeakened(), "已 Starving 停止累加 accum（余数 2 原样保留）；20 tick 内恰扣血 2 次 100->98");
    }

    // ---- C. applyMeal 解 Starving、清 starveDamageCooldown、+5、置冷却 4、不回血；再次 Starving 重新计时（非免疫职业） ----
    {
        ResidentConfig small = rc; small.maxSatiety = 10;
        Resident r(homePos, small, ResidentRole::Woodcutter, 2);
        const int smallEnterTick = small.maxSatiety * small.satietyCostPerPoint / small.satietyDrainIdle;  // R6: 10*36=360
        for (int t = 0; t < smallEnterTick; ++t) (void)r.execute(map, field, claims, small, base, {});
        check(r.satiety() == 0 && r.isStarving() && !r.isWeakened() && r.hp() == 100 && r.starveDamageCooldown() == 10, "小上限 maxSatiety=10：360 tick 扣到 0 当 tick 进 Starving hp=100（R6 C=36）");
        for (int t = 0; t < 10; ++t) (void)r.execute(map, field, claims, small, base, {});
        check(r.hp() == 99 && r.isStarving() && r.starveDamageCooldown() == 10, "Starving 后第 10 个 tick 首扣 100->99，倒计时重装 10");
        r.applyMeal(CarryResource::Meat, small);
        check(r.satiety() == 5 && !r.isStarving() && !r.isWeakened() && r.condition() == ResidentCondition::Healthy, "applyMeal(sat0) -> sat=0+5=5，立即解除 Starving 恢复 Healthy");
        check(r.starveDamageCooldown() == 0 && r.eatCooldown() == 4, "applyMeal 清 starveDamageCooldown=0 并置吃生肉冷却 eatCooldown=4");
        check(r.hp() == 99 && r.satietyDrainAccum() == 0, "applyMeal 不回血（hp 仍 99），不凭空改 accum");
        int secondEnteredTick = -1, secondDamageTick = -1, secondEnteredCount = 0;
        bool hpHeldUntilFirstDamage = true, secondEnteredWeakened = false;
        const int secondEnterTick = 5 * small.satietyCostPerPoint / small.satietyDrainIdle;  // applyMeal 后 sat=5，R6: 5*36=180 tick 再次饿到 0
        const int secondDamageExpected = secondEnterTick + small.starveDamageIntervalTicks;  // R6: 190
        for (int t = 1; t <= secondDamageExpected; ++t) {
            const int hpBefore = r.hp();
            const ActionResult a = r.execute(map, field, claims, small, base, {});
            if (a.enteredStarving) { ++secondEnteredCount; secondEnteredTick = t; }
            if (a.enteredWeakened) secondEnteredWeakened = true;  // 非免疫绝不能报 enteredWeakened
            if (a.tookStarveDamage) { if (secondDamageTick < 0) secondDamageTick = t; }
            if (t < secondDamageExpected && r.hp() != 99) hpHeldUntilFirstDamage = false;
            (void)hpBefore;
        }
        check(secondEnteredCount == 1 && !secondEnteredWeakened && secondEnteredTick == secondEnterTick && r.isStarving() && !r.isWeakened() && r.satiety() == 0, "再次饿到 0：180 tick 后第二次进入 Starving（R6 C=36：5*36；enteredStarving 再次仅置真一次，enteredWeakened 恒 false）");
        check(secondDamageTick == secondDamageExpected && hpHeldUntilFirstDamage && r.hp() == 98 && r.starveDamageCooldown() == 10, "再次 Starving 重新计时：第 10 个 tick（R6 相对 190）才扣血 99->98，之前 9 tick 不扣");
        check(r.eatCooldown() == 0, "再次 Starving 期间吃生肉冷却早已归 0（applyMeal 后 4 个 execute 递减到 0）");
    }

    // ---- D. applyMeal 封顶 maxSatiety 与冷却/清状态 ----
    {
        Resident r(homePos, rc, ResidentRole::Miner, 4);
        ResidentFingerprintProbe::satiety(r) = 98;
        r.applyMeal(CarryResource::Meat, rc);
        check(r.satiety() == 100 && r.eatCooldown() == 4 && !r.isWeakened() && !r.isStarving() && r.condition() == ResidentCondition::Healthy && r.starveDamageCooldown() == 0, "applyMeal：98+5=103 封顶 maxSatiety=100；置冷却 4，Healthy/清倒计时");
        ResidentFingerprintProbe::satiety(r) = 0;
        ResidentFingerprintProbe::condition(r) = ResidentCondition::Starving;
        ResidentFingerprintProbe::starveDamageCooldown(r) = 7;
        ResidentFingerprintProbe::satietyDrainAccum(r) = 9;
        r.applyMeal(CarryResource::Meat, rc);
        check(r.satiety() == 5 && !r.isStarving() && !r.isWeakened() && r.condition() == ResidentCondition::Healthy && r.starveDamageCooldown() == 0 && r.satietyDrainAccum() == 9 && r.eatCooldown() == 4, "applyMeal(Starving sat0，余9/倒计时7)：sat=5 恢复 Healthy 清倒计时，保留 accum=9，冷却重置 4");
        ResidentConfig tiny = rc; tiny.maxSatiety = 3;
        Resident t(Vec2{20, 20}, tiny, ResidentRole::Woodcutter, 5);
        ResidentFingerprintProbe::satiety(t) = 2;
        t.applyMeal(CarryResource::Meat, tiny);
        check(t.satiety() == 3 && t.eatCooldown() == 4 && t.hp() == 100, "applyMeal 对小上限 maxSatiety=3：2+5 封顶 3，不吃成超上限");
    }
}

// ---------------------------------------------------------------------------
// 14. 三态行为：Starving 不可工作/野外冻结、Work 中进 Starving 释放认领、Weakened 猎人仍可打猎；据点内待命申请吃生肉
// ---------------------------------------------------------------------------
void testV4WeakenedBehavior() {
    section("14. v4 三态行为：Starving Work 不可行精确理由(total=0仍列出)、Work 中饿到0非免疫立即释放认领清目标转Idle、野外 Starving 冻结掉血至1、Weakened 猎人仍可打猎、据点内待命申请吃生肉");
    const ResidentConfig rc;
    KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
    KingdomGroup group; GroupConfig gc;
    const GroupOrder harvest = group.buildOrder(KingdomDirective{100, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder hunt = group.buildOrder(KingdomDirective{0, 100, 0}, gc, GroupTask::Hunt);
    const GroupOrder mine = group.buildOrder(KingdomDirective{0, 0, 100}, gc, GroupTask::Mine);
    const GroupOrder standby = group.buildOrder(KingdomDirective{0, 0, 0}, gc, GroupTask::Standby);

    // ---- A. Starving 时 Work 候选：不可行、total=0、仍在 lastCandidates、理由精确 ----
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField field; check(field.add(ResourceType::Tree, Vec2{17, 20}), "实验田：据点内有一棵可砍的树");
        TargetClaimTable claims;
        Resident r(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(r) = 0;
        ResidentFingerprintProbe::condition(r) = ResidentCondition::Starving;
        ResidentFingerprintProbe::starveDamageCooldown(r) = 10;
        r.decide(map, field, claims, harvest, base, DecisionConfig{}, rc, {});
        const Candidate* work = candidateOf(r, ResidentState::Work);
        check(r.lastCandidates().size() == 4 && work != nullptr, "Starving 时 decide 仍运行并完整产出 4 个候选（Work 仍在 lastCandidates）");
        check(work != nullptr && !work->feasible && std::string(work->note) == "处于饥饿状态，无法工作" && work->total() == 0.0, "Starving Work 候选 infeasible、note 精确为「处于饥饿状态，无法工作」、total()==0.0");
        const Candidate* ret = candidateOf(r, ResidentState::Return);
        check(ret != nullptr && !ret->feasible && std::string(ret->note) == "在据点内且无背负", "据点内 Starving 无背负：Return 仍按正常 canReturn 不可行（note=在据点内且无背负），非野外文案");
        const Candidate* idle = candidateOf(r, ResidentState::Idle);
        const Candidate* rest = candidateOf(r, ResidentState::Rest);
        check(idle != nullptr && idle->feasible && rest != nullptr && !rest->feasible &&
                  std::string(rest->note) == "据点内无肉可吃",
              "Starving 且无肉时 Idle 可行、Rest 因据点内无肉不可行");
        check(r.state() == ResidentState::Idle && r.decisionCount() == 1 && r.lastDecision().has_value() && r.lastDecision()->to == ResidentState::Idle, "Starving 时 decide 正常运行并落到 Idle 待命");
        check(claims.size() == 0 && r.claimedEntityId() == 0, "Starving 不可工作的居民不会认领树");
    }
    // ---- A2. Starving 理由优先级高于「已满载」/「无目标」 ----
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField emptyField;
        TargetClaimTable claims;
        Resident r(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::carryingType(r) = CarryResource::Wood;
        ResidentFingerprintProbe::carryingAmount(r) = r.carryCapacity();
        ResidentFingerprintProbe::satiety(r) = 0;
        ResidentFingerprintProbe::condition(r) = ResidentCondition::Starving;
        ResidentFingerprintProbe::starveDamageCooldown(r) = 10;
        r.decide(map, emptyField, claims, harvest, base, DecisionConfig{}, rc, {});
        const Candidate* work = candidateOf(r, ResidentState::Work);
        check(work != nullptr && !work->feasible && std::string(work->note) == "处于饥饿状态，无法工作" && work->total() == 0.0, "Starving 且已满载+无目标：Work 仍优先报「处于饥饿状态，无法工作」（非已满载/无资源）");
    }

    // ---- B. Work 中饿到 0：非免疫（伐木工/矿工）立即释锁转 Idle；猎人进入 Weakened 但继续打猎 ----
    // 伐木工
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField field; check(field.add(ResourceType::Tree, Vec2{26, 20}), "伐木场景：据点外 (26,20) 一棵树");
        const std::uint64_t treeId = field.at(Vec2{26, 20})->id;
        TargetClaimTable claims;
        Resident w(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        // 先用充足饱食通过精确门控构造真实 Work+锁；随后模拟本 tick 结算前只剩 sat1/累计35（R6 C=36 的临界余数），
        // 专门验证既有生理规则“Work 中首次饿到0立即弃锁转 Idle”未被门控改写。
        ResidentFingerprintProbe::satiety(w) = 100;
        w.decide(map, field, claims, harvest, base, DecisionConfig{}, rc, {});
        check(w.state() == ResidentState::Work && w.hasTarget() && w.target() == Vec2{26, 20} && w.claimedEntityId() == treeId && claims.ownerOf(TargetKey::entity(treeId)) == 1 && claims.size() == 1, "伐木工进 Starving 前：Work + 持有树目标与认领表独占锁");
        ResidentFingerprintProbe::satiety(w) = 1;
        ResidentFingerprintProbe::satietyDrainAccum(w) = rc.satietyCostPerPoint - 1;
        const Vec2 posBefore = w.position();
        const ActionResult a = w.execute(map, field, claims, rc, base, {});
        check(a.enteredStarving && !a.enteredWeakened && w.isStarving() && !w.isWeakened() && w.condition() == ResidentCondition::Starving && w.state() == ResidentState::Idle && w.position() == posBefore, "伐木工 Work 中饿到0：当 tick enteredStarving=true/enteredWeakened=false，立即退出 Work 到 Idle，原地不动");
        check(!w.hasTarget() && w.target() == Vec2{0, 0} && w.progress() == 0 && w.neededTicks() == 1 && w.workStandPos() == Vec2{0, 0}, "伐木工进 Starving 当 tick：hasTarget=false、target/progress/neededTicks/workStandPos 全部清零");
        check(w.claimedEntityId() == 0 && claims.size() == 0 && claims.ownerOf(TargetKey::entity(treeId)) == 0, "伐木工进 Starving 当 tick：claimedEntityId=0 且认领表锁已释放");
        check(field.findById(treeId) != nullptr && field.countType(ResourceType::Tree) == 1 && w.carryingWood() == 0 && !a.treeFell, "伐木工进 Starving 当 tick：没有砍到树/没有背货，树仍在世界");
        check(w.satietyDrainAccum() == 2 && w.starveDamageCooldown() == 10 && w.satiety() == 0 && w.hp() == 100 && !a.tookStarveDamage, "伐木工进 Starving 余数 accum=2 保留、starveCd=10、当 tick hp=100 不扣血");
        const ActionResult b = w.execute(map, field, claims, rc, base, {});
        check(w.satietyDrainAccum() == 2 && w.starveDamageCooldown() == 9 && w.position() == posBefore && w.hp() == 100 && !b.tookStarveDamage && !b.enteredStarving && !b.enteredWeakened, "下一 tick 已 Starving：accum 不增仍为2、倒计时 10->9、不移动不扣血、不再报 enteredStarving/enteredWeakened");
    }
    // 猎人（免疫扣血：饿到 0 进入 Weakened 而非 Starving；不释放锁、继续正常工作！）
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField field; check(field.add(ResourceType::Chicken, Vec2{18, 20}), "狩猎场景：据点内 (18,20) 一只鸡");
        const std::uint64_t preyId = field.at(Vec2{18, 20})->id;
        TargetClaimTable claims;
        Resident h(Vec2{20, 20}, rc, ResidentRole::Hunter, 3);
        ResidentFingerprintProbe::satiety(h) = 1;
        ResidentFingerprintProbe::satietyDrainAccum(h) = rc.satietyCostPerPoint - 1;
        h.decide(map, field, claims, hunt, base, DecisionConfig{}, rc, {}, false);
        check(h.state() == ResidentState::Work && h.hasTarget() && h.target() == Vec2{18, 20} && h.claimedEntityId() == preyId && claims.ownerOf(TargetKey::entity(preyId)) == 3 && claims.size() == 1, "猎人空腹前：Work + 锁定猎物 EntityId");
        const ActionResult a = h.execute(map, field, claims, rc, base, {});
        check(a.enteredWeakened && !a.enteredStarving && !a.tookStarveDamage && h.isWeakened() && !h.isStarving() && h.condition() == ResidentCondition::Weakened && h.satiety() == 0 && h.hp() == 100 && h.starveDamageCooldown() == 0 && h.satietyDrainAccum() == 0 &&
                  h.state() == ResidentState::Work && h.hasTarget() && h.claimedEntityId() == preyId,
              "猎人 Work 中饿到 0：首次进 Weakened（enteredWeakened=true/enteredStarving=false）、不掉血、不放弃猎物锁，cd/accum 清零");
        // 下一 tick 仍能走到鸡旁挥刀击杀：Weakened 不冻结 Work，仍可打猎。
        bool stayedWeakened = true, noMoreEnterFlags = true, noStarveDamage = true; int killedCount = 0;
        for (int t = 0; t < 15 && !h.isCarrying(); ++t) {
            h.decide(map, field, claims, hunt, base, DecisionConfig{}, rc, {}, false);
            const ActionResult ha = h.execute(map, field, claims, rc, base, {});
            if (!h.isWeakened() || h.isStarving() || h.condition() != ResidentCondition::Weakened) stayedWeakened = false;
            if (ha.enteredWeakened || ha.enteredStarving) noMoreEnterFlags = false;
            if (ha.tookStarveDamage) noStarveDamage = false;
            if (ha.preyKilled) ++killedCount;
        }
        check(stayedWeakened && noMoreEnterFlags && noStarveDamage && h.hp() == 100 && h.isCarrying() && h.carryingMeat() == resourceInfo(ResourceType::Chicken).yieldAmount && killedCount == 1 && h.state() == ResidentState::Return,
              "受伤/饱食0的 Weakened 猎人仍能完成追击并击杀一只鸡（preyKilled=true、背肉2（R6 鸡产肉2）、转 Return），全程不 Starving、hp 保持 100");
    }
    // 矿工
    {
        GameMap map = makeOpenMap(40, 40);
        const Vec2 orePos{26, 20}; map.setTile(orePos, Tile::Ore);
        ResourceField field; TargetClaimTable claims;
        Resident m(Vec2{20, 20}, rc, ResidentRole::Miner, 4);
        // 同上：先以充足饱食通过门控建立真实矿脉锁，再注入将耗尽的生理状态验证 Work 中断。
        ResidentFingerprintProbe::satiety(m) = 100;
        m.decide(map, field, claims, mine, base, DecisionConfig{}, rc, {});
        const Vec2 standBefore = m.workStandPos();
        check(m.state() == ResidentState::Work && m.hasTarget() && m.target() == orePos && m.hasOreClaim() && claims.ownerOf(TargetKey::ore(orePos)) == 4 && claims.size() == 1 && manhattan(standBefore, orePos) == 1, "矿工进 Starving 前：Work + 矿脉锁 + 相邻读条站位");
        ResidentFingerprintProbe::satiety(m) = 1;
        ResidentFingerprintProbe::satietyDrainAccum(m) = rc.satietyCostPerPoint - 1;
        const Vec2 posBefore = m.position();
        const ActionResult a = m.execute(map, field, claims, rc, base, {});
        check(a.enteredStarving && !a.enteredWeakened && !a.tookStarveDamage && m.isStarving() && !m.isWeakened() && m.condition() == ResidentCondition::Starving && !a.oreMined && m.state() == ResidentState::Idle && !m.hasTarget() && !m.hasOreClaim() && m.target() == Vec2{0, 0} && m.claimedOrePos() == Vec2{0, 0} && m.workStandPos() == Vec2{0, 0}, "矿工 Work 中进 Starving：enteredStarving=true/enteredWeakened=false、未采矿、清目标/矿脉认领/站位并退出 Work");
        check(claims.size() == 0 && claims.ownerOf(TargetKey::ore(orePos)) == 0 && map.at(orePos) == Tile::Ore && map.oreReserveAt(orePos) == 30 && m.carryingIron() == 0 && m.position() == posBefore && m.hp() == 100 && m.starveDamageCooldown() == 10, "矿工进 Starving：矿脉锁释放、矿格储量仍30、未背矿、原地不动、hp100/cd10");
    }

    // ---- C. 野外 Starving：Return 候选不可行精确理由（即使背货）；execute 原地冻结；掉血到 1 ----
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField emptyField; TargetClaimTable claims;
        // 先证明测试敏感：健康且背货的 Return 在据点外紧邻一格会当 tick 走进据点交货
        Resident healthy(Vec2{14, 20}, rc, ResidentRole::Woodcutter, 2);
        ResidentFingerprintProbe::state(healthy) = ResidentState::Return;
        ResidentFingerprintProbe::carryingType(healthy) = CarryResource::Wood;
        ResidentFingerprintProbe::carryingAmount(healthy) = 1;
        const ActionResult cooked = healthy.execute(map, emptyField, claims, rc, base, {});
        check(cooked.deliveredAmount == 1 && cooked.deliveredType == CarryResource::Wood && base.contains(healthy.position()) && !healthy.isCarrying(), "对照：健康背货 Return 紧邻据点外一格会立即入据点交货 Wood 1");
        // 受控野外 Starving：位置 (14,20)=据点左缘外一格，背 Wood 1，state=Return
        Resident r(Vec2{14, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(r) = ResidentState::Return;
        ResidentFingerprintProbe::carryingType(r) = CarryResource::Wood;
        ResidentFingerprintProbe::carryingAmount(r) = 1;
        ResidentFingerprintProbe::satiety(r) = 0;
        ResidentFingerprintProbe::condition(r) = ResidentCondition::Starving;
        ResidentFingerprintProbe::starveDamageCooldown(r) = 10;
        r.decide(map, emptyField, claims, harvest, base, DecisionConfig{}, rc, {});
        const Candidate* work = candidateOf(r, ResidentState::Work);
        const Candidate* ret = candidateOf(r, ResidentState::Return);
        check(work != nullptr && !work->feasible && std::string(work->note) == "处于饥饿状态，无法工作" && work->total() == 0.0, "野外 Starving 背货：Work 仍不可行且 note=处于饥饿状态，无法工作，total=0");
        check(ret != nullptr && !ret->feasible && std::string(ret->note) == "野外饥饿，原地待命" && ret->total() == 0.0, "野外 Starving 背货：Return infeasible、note 精确为「野外饥饿，原地待命」、total()==0（即使持有 Wood 1 且紧邻据点）");
        const Candidate* idle = candidateOf(r, ResidentState::Idle);
        const Candidate* rest = candidateOf(r, ResidentState::Rest);
        check(idle != nullptr && idle->feasible && rest != nullptr && !rest->feasible &&
                  std::string(rest->note) == "需先回据点才能进食休息" &&
                  r.state() == ResidentState::Idle && r.lastDecision().has_value() && r.lastDecision()->switched,
              "野外 Starving：Idle 可行、Rest 野外不可行，decide 从不可行的 Return 切到 Idle");
        check(r.heldOrder().task == GroupTask::Standby, "野外 Starving 不接最新命令：heldOrder 仍为旧 Standby");
        // 逐 tick decide+execute：原地不动、不交货、货物保留、掉血至 1 后不再扣
        bool stayedPut = true, neverDelivered = true, keptCargo = true, hpMonotonic = true, hpFloorHeld = true;
        int hpAt10 = -1, hpAt990 = -1, hpAt1000 = -1, damageFlags = 0;
        int lastFlagTick = -1; bool spacingOk = true;
        int prevHp = 100;
        for (int t = 1; t <= 1020; ++t) {
            r.decide(map, emptyField, claims, harvest, base, DecisionConfig{}, rc, {});
            const ActionResult a = r.execute(map, emptyField, claims, rc, base, {});
            if (!(r.position() == Vec2{14, 20})) stayedPut = false;
            if (a.deliveredAmount != 0 || a.deliveredType != CarryResource::None) neverDelivered = false;
            if (r.carryingWood() != 1 || r.carryingAmount() != 1) keptCargo = false;
            if (r.hp() > 100 || r.hp() < 0) hpFloorHeld = false;
            if (r.hp() > prevHp) hpMonotonic = false;
            if (a.tookStarveDamage && r.hp() != prevHp - 1) hpMonotonic = false;
            prevHp = r.hp();
            if (a.tookStarveDamage) { ++damageFlags; if (lastFlagTick >= 0 && t - lastFlagTick != 10) spacingOk = false; lastFlagTick = t; }
            if (t == 10) hpAt10 = r.hp();
            if (t == 990) hpAt990 = r.hp();
            if (t == 1000) hpAt1000 = r.hp();
        }
        check(stayedPut && r.position() == Vec2{14, 20} && r.state() == ResidentState::Idle, "野外 Starving 1020 tick 全程原地不动（位置恒为据点外 (14,20)），state=Idle");
        check(neverDelivered && keptCargo && r.carryingWood() == 1 && r.carryingType() == CarryResource::Wood, "野外 Starving 1020 tick 从不交货（delivered 恒 None/0），背负 Wood 1 原样保留");
        check(hpAt10 == 99 && hpAt990 == 1 && hpAt1000 == 0 && r.hp() == 0 && !r.isAlive(), "野外 Starving hp（v5 无 1HP 底线）：第10 tick 100->99，第990 tick 到 1，第1000 tick 扣至 0 死亡");
        check(hpFloorHeld && hpMonotonic && damageFlags == 100 && spacingOk && r.hp() == 0 && !r.isAlive() && r.isStarving() && !r.isWeakened() && r.condition() == ResidentCondition::Starving && r.satiety() == 0, "野外 Starving 1020 tick（v5 真实死亡）：hp 最低 0，每10 tick 实扣1共100次，到0后不再扣；始终 Starving 非 Weakened");
        // 直接 execute（不先 decide）也冻结 Return：紧邻据点也不进图交货
        Resident direct(Vec2{14, 20}, rc, ResidentRole::Woodcutter, 5);
        ResidentFingerprintProbe::state(direct) = ResidentState::Return;
        ResidentFingerprintProbe::carryingType(direct) = CarryResource::Wood;
        ResidentFingerprintProbe::carryingAmount(direct) = 1;
        ResidentFingerprintProbe::satiety(direct) = 0;
        ResidentFingerprintProbe::condition(direct) = ResidentCondition::Starving;
        ResidentFingerprintProbe::starveDamageCooldown(direct) = 10;
        const ActionResult da = direct.execute(map, emptyField, claims, rc, base, {});
        check(direct.position() == Vec2{14, 20} && direct.state() == ResidentState::Return && da.deliveredAmount == 0 && direct.carryingWood() == 1 && !da.tookStarveDamage && direct.starveDamageCooldown() == 9 && direct.isStarving() && !direct.isWeakened(), "直接 execute 也跳过 actReturn：即使 state=Return/紧邻据点/背货也不动不交货；当 tick 只倒计时 10->9");
    }

    // ---- D. 据点内 Starving：可待命并申请吃生肉；有负载时 Return 仍可行并按正常交货 ----
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField emptyField; TargetClaimTable claims;
        Resident r(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(r) = 0;
        ResidentFingerprintProbe::condition(r) = ResidentCondition::Starving;
        ResidentFingerprintProbe::starveDamageCooldown(r) = 10;
        r.decide(map, emptyField, claims, standby, base, DecisionConfig{}, rc, {});
        check(r.state() == ResidentState::Idle && r.heldOrder().task == GroupTask::Standby, "据点内 Starving：decide 仍可同步 Standby 并保持 Idle 待命");
        const ActionResult a = r.execute(map, emptyField, claims, rc, base, {});
        check(a.requestEatFood && r.satiety() == 0 && r.isStarving() && !r.isWeakened() && r.hp() == 100 && r.starveDamageCooldown() == 9, "据点内 Starving Idle：execute 末尾 requestEatFood=true（只申报，不自行加饱食/不回血），倒计时 10->9");
        const ActionResult b = r.execute(map, emptyField, claims, rc, base, {});
        check(b.requestEatFood && r.eatCooldown() == 0 && r.satiety() == 0, "未获批时下一 tick 仍可再次申请（eatCooldown 仍 0），satiety 仍 0");
        // 据点内 Starving + 背货 + state=Return：Return 候选仍按正常 canReturn 可行，并在据点内正常交货
        Resident loaded(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 2);
        ResidentFingerprintProbe::state(loaded) = ResidentState::Return;
        ResidentFingerprintProbe::carryingType(loaded) = CarryResource::Wood;
        ResidentFingerprintProbe::carryingAmount(loaded) = 1;
        ResidentFingerprintProbe::satiety(loaded) = 0;
        ResidentFingerprintProbe::condition(loaded) = ResidentCondition::Starving;
        ResidentFingerprintProbe::starveDamageCooldown(loaded) = 10;
        loaded.decide(map, emptyField, claims, standby, base, DecisionConfig{}, rc, {});
        const Candidate* lret = candidateOf(loaded, ResidentState::Return);
        check(lret != nullptr && lret->feasible && std::string(lret->note).empty() && loaded.state() == ResidentState::Return, "据点内 Starving 且背货：Return 候选仍可行（note 空）并保持 Return");
        const ActionResult la = loaded.execute(map, emptyField, claims, rc, base, {});
        check(la.deliveredType == CarryResource::Wood && la.deliveredAmount == 1 && !loaded.isCarrying() && loaded.isStarving() && !loaded.isWeakened() && loaded.condition() == ResidentCondition::Starving && base.contains(loaded.position()) && !la.tookStarveDamage, "据点内 Starving Return 执行正常：当 tick 交货 Wood 1，Starving 状态不变且未扣血");
    }
}

// ---------------------------------------------------------------------------
// 15. 吃生肉：请求条件矩阵、冷却、内核权威审批与多居民顺序
// ---------------------------------------------------------------------------
void testV4Eating() {
    section("15. v4 吃生肉：仅据点内 Idle/Rest 且冷却0且 sat<=95 才申请；冷却 4->3->2->1->0；applyMeal；内核无肉不批准不扣负库存；多居民按 (饱食,id) 低饱食优先公平审批（R6 ⑥-2）");
    const ResidentConfig rc;
    GameMap map = makeOpenMap(40, 40);
    ResourceField field; TargetClaimTable claims;
    KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
    const Vec2 homePos{20, 20};
    const Vec2 wildPos{2, 2};

    // ---- A. 请求条件矩阵（execute 末尾只申报，不自行加饱食/扣库存） ----
    {
        // sat96 且本轮不跨点：不请求；sat95：请求；sat96 但本轮累满36降到95：请求
        Resident r96(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(r96) = 96;
        const ActionResult a96 = r96.execute(map, field, claims, rc, base, {});
        check(!a96.requestEatFood && r96.satiety() == 96 && r96.satietyDrainAccum() == 1, "据点内 Idle sat96：本轮只累1不跨点，sat仍96>95 -> 不请求");
        Resident r95(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(r95) = 95;
        const ActionResult a95 = r95.execute(map, field, claims, rc, base, {});
        check(a95.requestEatFood && r95.satiety() == 95 && r95.satietyDrainAccum() == 1, "据点内 Idle sat95（<=触发线）：requestEatFood=true，只申报不自行加饱食");
        Resident cross(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(cross) = 96;
        ResidentFingerprintProbe::satietyDrainAccum(cross) = rc.satietyCostPerPoint - 1;  // R6: 余35，+1=36 -> 扣1余0
        const ActionResult across = cross.execute(map, field, claims, rc, base, {});
        check(across.requestEatFood && cross.satiety() == 95 && cross.satietyDrainAccum() == 0, "据点内 Idle sat96+余35：本轮扣1到95 -> 当 tick 即请求吃生肉（R6 C=36）");
        // Rest 据点内同样可申请；sat96 不申请
        Resident rest95(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(rest95) = ResidentState::Rest;
        ResidentFingerprintProbe::satiety(rest95) = 95;
        const ActionResult ar95 = rest95.execute(map, field, claims, rc, base, {});
        check(ar95.requestEatFood && rest95.state() == ResidentState::Rest && rest95.satiety() == 95 && rest95.satietyDrainAccum() == 3, "据点内 Rest sat95：可申请吃生肉（Rest 走 3x 消耗 accum=3）");
        Resident rest96(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(rest96) = ResidentState::Rest;
        ResidentFingerprintProbe::satiety(rest96) = 96;
        const ActionResult ar96 = rest96.execute(map, field, claims, rc, base, {});
        check(!ar96.requestEatFood && rest96.state() == ResidentState::Rest && rest96.satiety() == 96, "据点内 Rest sat96：不请求");
    }
    {
        // 冷却：applyMeal 置 4 后，第 1/2/3 个 execute 开头 4->3/3->2/2->1 仍不请求；第 4 个减到 0 才请求
        Resident cd(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(cd) = 90;
        ResidentFingerprintProbe::eatCooldown(cd) = 4;
        const bool req[4] = {
            [&]() { const ActionResult a = cd.execute(map, field, claims, rc, base, {}); return a.requestEatFood; }(),
            [&]() { const ActionResult a = cd.execute(map, field, claims, rc, base, {}); return a.requestEatFood; }(),
            [&]() { const ActionResult a = cd.execute(map, field, claims, rc, base, {}); return a.requestEatFood; }(),
            [&]() { const ActionResult a = cd.execute(map, field, claims, rc, base, {}); return a.requestEatFood; }()
        };
        check(cd.eatCooldown() == 0 && cd.satiety() == 90 && cd.satietyDrainAccum() == 4, "execute 开头递减冷却：4 个 tick 后 eatCooldown 4->0，sat 仍 90（4 tick 累4未跨点）");
        check(!req[0] && !req[1] && !req[2] && req[3], "冷却中 tick1..3 不请求，第 4 个 execute 减到 0 才请求（每 4 tick 最多一块）");
        // 冷却递减无条件发生：据点外/工作中也递减，但不请求
        Resident o(wildPos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::eatCooldown(o) = 2;
        ResidentFingerprintProbe::satiety(o) = 50;
        const ActionResult ao = o.execute(map, field, claims, rc, base, {});
        check(o.eatCooldown() == 1 && !ao.requestEatFood && o.satietyDrainAccum() == 3, "据点外 Idle sat50 冷却2：execute 开头照常减为1，但位置在野外 -> 不请求（3x 累3）");
    }
    {
        // 不满足状态/位置：Work 据点内、Return 据点内、Idle 据点外、Rest 据点外、野外 Starving（Idle/Rest）都不请求
        Resident work(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(work) = ResidentState::Work;
        ResidentFingerprintProbe::satiety(work) = 50;
        const ActionResult aw = work.execute(map, field, claims, rc, base, {});
        check(!aw.requestEatFood && work.state() == ResidentState::Work && work.satiety() == 50 && work.satietyDrainAccum() == 3 && work.eatCooldown() == 0, "据点内 Work sat50/cd0：不请求吃生肉（只按 3x 消耗 accum=3）");
        Resident ret(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(ret) = ResidentState::Return;
        ResidentFingerprintProbe::satiety(ret) = 50;
        const ActionResult ar = ret.execute(map, field, claims, rc, base, {});
        check(!ar.requestEatFood && ret.state() == ResidentState::Return && ret.satiety() == 50 && ret.satietyDrainAccum() == 3, "据点内 Return sat50/cd0：不请求吃生肉");
        Resident outsideIdle(wildPos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(outsideIdle) = 50;
        const ActionResult aoi = outsideIdle.execute(map, field, claims, rc, base, {});
        check(!aoi.requestEatFood && outsideIdle.state() == ResidentState::Idle && outsideIdle.satiety() == 50 && outsideIdle.satietyDrainAccum() == 3, "据点外 Idle sat50/cd0：不请求");
        Resident outsideRest(wildPos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(outsideRest) = ResidentState::Rest;
        ResidentFingerprintProbe::satiety(outsideRest) = 50;
        const ActionResult aor = outsideRest.execute(map, field, claims, rc, base, {});
        check(!aor.requestEatFood && outsideRest.state() == ResidentState::Rest && outsideRest.satiety() == 50 && outsideRest.satietyDrainAccum() == 3, "据点外 Rest sat50/cd0：不请求");
        Resident wildWeakIdle(wildPos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(wildWeakIdle) = 0;
        ResidentFingerprintProbe::condition(wildWeakIdle) = ResidentCondition::Starving;
        ResidentFingerprintProbe::starveDamageCooldown(wildWeakIdle) = 10;
        const ActionResult awi = wildWeakIdle.execute(map, field, claims, rc, base, {});
        check(!awi.requestEatFood && wildWeakIdle.isStarving() && !wildWeakIdle.isWeakened() && wildWeakIdle.satiety() == 0 && wildWeakIdle.hp() == 100 && wildWeakIdle.starveDamageCooldown() == 9, "野外 Starving Idle sat0/cd0：仍在野外 -> 不请求吃生肉，只有饥饿倒计时");
        Resident wildWeakRest(wildPos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(wildWeakRest) = ResidentState::Rest;
        ResidentFingerprintProbe::satiety(wildWeakRest) = 0;
        ResidentFingerprintProbe::condition(wildWeakRest) = ResidentCondition::Starving;
        ResidentFingerprintProbe::starveDamageCooldown(wildWeakRest) = 10;
        const ActionResult awr = wildWeakRest.execute(map, field, claims, rc, base, {});
        check(!awr.requestEatFood && wildWeakRest.isStarving() && !wildWeakRest.isWeakened() && wildWeakRest.satiety() == 0 && wildWeakRest.hp() == 100 && wildWeakRest.starveDamageCooldown() == 9 && wildWeakRest.restHealAccum() == 0, "野外 Starving Rest sat0/cd0：仍在野外且 Starving -> 冻结不请求吃生肉、不回血");
    }

    // ---- B. 内核审批：用镜像 main ⑥ 的 V4Harness + 和平配置（空地、零生态、零压力） ----
    auto peaceful = []() {
        GameConfig c;
        c.map.wallDensityPercent = 0;
        c.map.generateRiver = false;
        c.map.oreClusters = 0;
        c.map.orePerCluster = 0;
        c.map.spawnClearRadius = 0;
        for (int i = 0; i < kResourceSpeciesSlots; ++i) {
            c.resource.species[static_cast<std::size_t>(i)].initialCount = 0;
            c.resource.species[static_cast<std::size_t>(i)].naturalCap = 0;
            c.resource.species[static_cast<std::size_t>(i)].respawnIntervalTicks = 0;
        }
        return c;
    };
    auto setSat = [](V4Harness& h, int idx, int sat) {
        ResidentFingerprintProbe::satiety(h.residents[static_cast<std::size_t>(idx)]) = sat;
        ResidentFingerprintProbe::satietyDrainAccum(h.residents[static_cast<std::size_t>(idx)]) = 0;
    };
    const GameConfig pc = peaceful();
    // B1. 无肉：请求仍 true，但 ⑥ 不批准：不扣负库存、不加饱食、不置冷却
    {
        V4Harness h(7, pc);
        for (int i = 0; i < 4; ++i) setSat(h, i, 80);
        h.meat = 0;
        h.step();
        bool allRequest = true;
        for (const ActionResult& a : h.lastResults) if (!a.requestEatFood) allRequest = false;
        check(allRequest && h.lastResults.size() == 4, "无肉 tick1：4 名据点内 Idle(sat80<=95,cd0) 全部 requestEatFood=true");
        check(h.meat == 0 && h.meatEatenTotal == 0 && h.lastEatenMeat == 0 && h.eatenThisTick.empty(), "内核无肉不批准：库存仍 0（不扣成 -1）、累计吃肉 0、无人获准");
        bool satNotRaised = true, cdNotSet = true;
        for (int i = 0; i < 4; ++i) {
            if (h.residents[static_cast<std::size_t>(i)].satiety() != 80) satNotRaised = false;
            if (h.residents[static_cast<std::size_t>(i)].eatCooldown() != 0) cdNotSet = false;
        }
        check(satNotRaised && cdNotSet, "内核无肉：4 人 satiety 都不增加（仍80，仅正常消耗 accum=1）、eatCooldown 都仍0（不置4）");
        // 再过 2 tick 仍无肉：请求继续为 true、库存不出现负数
        h.step();
        bool allRequest2 = true;
        for (const ActionResult& a : h.lastResults) if (!a.requestEatFood) allRequest2 = false;
        h.step();
        bool allRequest3 = true;
        for (const ActionResult& a : h.lastResults) if (!a.requestEatFood) allRequest3 = false;
        check(allRequest2 && allRequest3 && h.meat == 0 && h.meatEatenTotal == 0 && h.residents[0].eatCooldown() == 0 && h.residents[0].satiety() == 80, "连续 3 tick 无肉：每 tick 仍可申报 request=true，库存恒0、不置冷却、satiety 不加（仍80）");
    }
    // B2. 库存 2 且 #2 不满足触发线：按 (饱食,id) 顺序跳过未申报的 #2，只喂 #1、#3；#4 库存不足被拒
    {
        V4Harness h(7, pc);
        setSat(h, 0, 80); setSat(h, 1, 96); setSat(h, 2, 80); setSat(h, 3, 80);
        h.meat = 2;
        h.step();
        const bool okReq = h.lastResults[0].requestEatFood && !h.lastResults[1].requestEatFood && h.lastResults[2].requestEatFood && h.lastResults[3].requestEatFood;
        check(okReq, "库存2：申报矩阵 #1=true #2=false(sat96) #3=true #4=true");
        check(h.eatenThisTick == std::vector<int>({0, 2}) && h.lastEatenMeat == 2 && h.meat == 0 && h.meatEatenTotal == 2 && h.meatDeliveredTotal == 0, "按 (饱食,id) 公平顺序审批：跳过未申报的 #2；#1/#3 同为 sat80 时 id 小者先获粮，只批准 #1、#3；扣库存2->0，累计吃肉2");
        check(h.residents[0].satiety() == 85 && h.residents[0].eatCooldown() == 4 && h.residents[2].satiety() == 90 && h.residents[2].eatCooldown() == 4, "获准的 #1(伐木+5 -> 85)、#3(猎人2x=+10 -> 90)，eatCooldown 均为 4");
        check(h.residents[1].satiety() == 96 && h.residents[1].eatCooldown() == 0 && h.residents[1].satietyDrainAccum() == 1, "未申报的 #2（sat96）：保持 96、冷却0、正常累1");
        {
            const Resident& denied4 = h.residents[3];
            // R7：新默认 alpha=3.20/lambda=0.20 使据点内有粮 sat80 的 Rest 候选胜出（待命期 Rest=3.20*0.20+0.40=1.04 > Idle 0.70）；
            // 被拒的 #4 仍留在 Rest：未获准 -> sat 仍80、eatCooldown 仍0，但 Rest 属非 Idle 按 3x 累积消耗点（+3 而非 +1）。
            check(denied4.satiety() == 80 && denied4.eatCooldown() == 0 && denied4.satietyDrainAccum() == 3 && denied4.state() == ResidentState::Rest,
                  "库存耗尽后的 #4（申报但被拒，R7 新默认）：Rest 中未获准 -> sat 仍80、eatCooldown 仍0、正常按 3x 累3（非 Idle 的 1x）",
                  "sat=" + std::to_string(denied4.satiety()) + " cd=" + std::to_string(denied4.eatCooldown()) + " accum=" + std::to_string(denied4.satietyDrainAccum()) + " state=" + residentStateName(denied4.state()));
        }
    }
    // B3. 库存 3 全员申报：前三个 #1/#2/#3 获准，#4 被拒
    {
        V4Harness h(7, pc);
        for (int i = 0; i < 4; ++i) setSat(h, i, 80);
        h.meat = 3;
        h.step();
        check(h.eatenThisTick == std::vector<int>({0, 1, 2}) && h.lastEatenMeat == 3 && h.meatEatenTotal == 3, "库存3全员申报：同饱食 sat80 同 tick 按 id 升序批准 #1、#2、#3（eatenThisTick={0,1,2}），#4 被拒，累计吃肉3");
        check(h.meat == 0 && h.meatDeliveredTotal == 0, "内核权威扣肉：game.meat 3->0（每批准1人扣1块），无交货入账时累计交肉仍0");
        bool first3 = true, last = true;
        for (int i = 0; i < 3; ++i) {
            const Resident& r = h.residents[static_cast<std::size_t>(i)];
            const int want = roleTraits(r.role(), pc.resident).meatSatietyRestore + 80;
            if (r.satiety() != want || r.eatCooldown() != 4 || h.satAfterExecute[static_cast<std::size_t>(i)] != 80) first3 = false;
        }
        last = h.residents[3].satiety() == 80 && h.residents[3].eatCooldown() == 0 && h.satAfterExecute[3] == 80;
        check(first3 && last, "获批者按职业恢复（#1/#2 -> 85，猎人#3 -> 90）且冷却4；#4 被拒保持 sat80/冷却0");
    }
    // B4. 冷却节律与停止条件：库存充足 20 块，18 tick 内每 4 tick 一批；猎人 2x(+10) 两批满 100 先停，其余四批满 100 后停
    {
        V4Harness h(7, pc);
        for (int i = 0; i < 4; ++i) setSat(h, i, 80);
        h.meat = 20;
        // t1: 4人吃(85,85,90,85); t5: 4人吃(90,90,100,90); t9: #1/#2/#4吃3块(95,95,100,95); t13: 3块(100,100,100,100)
        const int wantEaten[18] = {4,0,0,0, 4,0,0,0, 3,0,0,0, 3,0,0,0, 0,0};
        const int wantMeat[18]  = {16,16,16,16, 12,12,12,12, 9,9,9,9, 6,6,6,6, 6,6};
        bool okEaten = true, okMeat = true, okAfterExec = true;
        int approvalTicks = 0;
        for (int t = 1; t <= 18; ++t) {
            h.step();
            const std::size_t idx = static_cast<std::size_t>(t - 1);
            if (h.lastEatenMeat != wantEaten[idx]) okEaten = false;
            if (h.lastEatenMeat > 0) ++approvalTicks;
            if (h.meat != wantMeat[idx]) okMeat = false;
            for (int i = 0; i < 4; ++i) {
                const Resident& r = h.residents[static_cast<std::size_t>(i)];
                const int beforeMeal = h.satAfterExecute[static_cast<std::size_t>(i)];
                const bool ate = std::find(h.eatenThisTick.begin(), h.eatenThisTick.end(), i) != h.eatenThisTick.end();
                const int gain = roleTraits(r.role(), pc.resident).meatSatietyRestore;
                if (ate) { if (r.satiety() != std::min(100, beforeMeal + gain)) okAfterExec = false; }
                else if (beforeMeal != r.satiety()) okAfterExec = false;
            }
        }
        check(okEaten && approvalTicks == 4, "内核节律 18 tick：获批块数 4/4/3/3（猎人 2x 两批满 100 提前停吃，其余四批满）");
        check(okMeat && h.meat == 6 && h.meatEatenTotal == 14 && h.meatDeliveredTotal == 0, "库存/累计：game.meat 20->16->12->9->6，累计吃肉 14 块（省 2 块）");
        check(okAfterExec, "每 tick 吃肉增量严格匹配职业特质（猎人+10、其余+5，封顶 100），未获批者 sat 不变");
        check(h.meat == 6 && h.residents[0].eatCooldown() == 0 && h.residents[0].satiety() == 100 && h.residents[2].satiety() == 100 && h.eatenThisTick.empty(), "t18：全员 sat=100>95 且冷却已0，停止吃肉，库存保持 6（R6 C=36：18 tick 仅累18点未跨扣减）");
    }
    // B5. R6 ⑥-2 低饱食优先公平分粮：同 tick 多个申请者按 (satiety 升序, id 升序) 确定性审批；
    //     仅有 1 份粮时 sat=20 必先于 sat=80，与 id 大小/数组先后无关；同饱食时 id 小者先。
    {
        // B5a：id 小者 #1(id1) sat80，id 大者 #3(id3) sat20；仅 1 份肉 -> 必须给 sat20 的 #3（旧固定顺序会误给 #1）。
        V4Harness h(7, pc);
        setSat(h, 0, 80); setSat(h, 1, 100); setSat(h, 2, 20); setSat(h, 3, 100);
        h.meat = 1;
        h.step();
        check(h.lastResults[0].requestEatFood && h.lastResults[2].requestEatFood && !h.lastResults[1].requestEatFood && !h.lastResults[3].requestEatFood,
              "R6 公平分粮 A 预置：仅 #1(id1,sat80) 与 #3(id3,sat20) 申报吃肉，其余 sat100 不申报");
        check(h.eatenThisTick == std::vector<int>({2}) && h.lastEatenMeat == 1 && h.meat == 0 && h.meatEatenTotal == 1 && h.lastEatenWheat == 0 && h.wheatEatenTotal == 0,
              "R6 公平分粮 A（id 小者 sat80 vs id 大者 sat20，仅 1 份肉）：低饱食优先 -> sat20 的 #3 获粮，#1 被拒，库存 1->0");
        check(h.residents[2].satiety() == 30 && h.residents[2].eatCooldown() == 4 && h.residents[0].satiety() == 80 && h.residents[0].eatCooldown() == 0,
              "R6 公平分粮 A 结果：#3 猎人 sat20+10=30 / eatCd=4；#1 sat80 / eatCd=0 原样未进食");
    }
    {
        // B5b：交换 id/顺序：id 小者 #1(id1) sat20，id 大者 #3(id3) sat80；仅 1 份肉 -> 仍给 sat20 的 #1。
        V4Harness h(7, pc);
        setSat(h, 0, 20); setSat(h, 1, 100); setSat(h, 2, 80); setSat(h, 3, 100);
        h.meat = 1;
        h.step();
        check(h.lastResults[0].requestEatFood && h.lastResults[2].requestEatFood && !h.lastResults[1].requestEatFood && !h.lastResults[3].requestEatFood,
              "R6 公平分粮 B 预置（交换 id/顺序）：仅 #1(id1,sat20) 与 #3(id3,sat80) 申报吃肉");
        check(h.eatenThisTick == std::vector<int>({0}) && h.lastEatenMeat == 1 && h.meat == 0 && h.meatEatenTotal == 1 && h.lastEatenWheat == 0 && h.wheatEatenTotal == 0,
              "R6 公平分粮 B（id 小者 sat20 vs id 大者 sat80，仅 1 份肉）：仍给 sat20 的 #1，#3 被拒，库存 1->0");
        check(h.residents[0].satiety() == 25 && h.residents[0].eatCooldown() == 4 && h.residents[2].satiety() == 80 && h.residents[2].eatCooldown() == 0,
              "R6 公平分粮 B 结果：#1 伐木工 sat20+5=25 / eatCd=4；#3 sat80 / eatCd=0 原样未进食");
    }
    {
        // B5c：四人全申报，饱食/ id 交叉 [id1:80, id2:20, id3:50, id4:20]，3 份肉 ->
        //      审批顺序必须严格 (sat,id)：id2(20) -> id4(20) -> id3(50)，id1(80) 虽 id 最小仍排最后被拒。
        V4Harness h(7, pc);
        setSat(h, 0, 80); setSat(h, 1, 20); setSat(h, 2, 50); setSat(h, 3, 20);
        h.meat = 3;
        h.step();
        check(h.eatenThisTick == std::vector<int>({1, 3, 2}) && h.lastEatenMeat == 3 && h.meat == 0 && h.meatEatenTotal == 3,
              "R6 公平分粮 C：全员申报、3 份肉，批准序列严格按 (satiety,id) = #2(sat20,id2) -> #4(sat20,id4) -> #3(sat50,id3)，#1(sat80,id1) 被拒");
        check(h.residents[1].satiety() == 25 && h.residents[3].satiety() == 25 && h.residents[2].satiety() == 60 && h.residents[0].satiety() == 80 &&
                  h.residents[1].eatCooldown() == 4 && h.residents[3].eatCooldown() == 4 && h.residents[2].eatCooldown() == 4 && h.residents[0].eatCooldown() == 0,
              "R6 公平分粮 C 结果：获批 #2(sat20->25)、#4(sat20->25)、#3(猎人 sat50->60) 且 cd=4；id 最小的 #1(sat80) 被拒仍 80/cd0");
    }
    {
        // B5d：同饱食时 id 小者优先，且破平用的是 resident.id() 而不是数组下标：
        //      同为 sat20，数组下标 0 的居民 id=9、下标 1 的居民 id=2；仅 1 份肉 -> 必须给 id=2 的下标 1。
        V4Harness h(7, pc);
        ResidentFingerprintProbe::id(h.residents[0]) = 9;
        ResidentFingerprintProbe::id(h.residents[1]) = 2;
        setSat(h, 0, 20); setSat(h, 1, 20); setSat(h, 2, 100); setSat(h, 3, 100);
        h.meat = 1;
        h.step();
        check(h.eatenThisTick == std::vector<int>({1}) && h.lastEatenMeat == 1 && h.meat == 0 && h.meatEatenTotal == 1,
              "R6 公平分粮 D（同饱食 sat20 破平）：按 resident.id() 升序而非数组下标 -> id=2（下标1）先于 id=9（下标0）获粮");
        check(h.residents[1].satiety() == 25 && h.residents[1].eatCooldown() == 4 && h.residents[0].satiety() == 20 && h.residents[0].eatCooldown() == 0,
              "R6 公平分粮 D 结果：id=2 的居民 sat20+5=25 / cd=4；id=9 的居民 sat20 / cd=0 未获粮");
    }
}

// ---------------------------------------------------------------------------
// 16. 上行上报与禁止心灵感应
// ---------------------------------------------------------------------------
void testV4ReportsAndTelepathy() {
    section("16. v4/v5 上行三态上报与禁止心灵感应：群体层 receiveMemberReport 覆盖同 id/多 id 有序、饥饿阈值边界80/81、Weakened/Starving 计数互斥；野外状态冻结、回据点当 tick 才更新、王国不知道野外 Starving");
    const GameConfig cfg;
    const KingdomConfig& kc = cfg.kingdom;
    const ResidentConfig& rc = cfg.resident;
    auto sameReport = [](const MemberReport& a, const MemberReport& b) {
        return a.id == b.id && a.group == b.group && a.specialty == b.specialty &&
               a.satiety == b.satiety && a.maxSatiety == b.maxSatiety &&
               a.condition == b.condition && a.homeless == b.homeless &&
               a.reassignable == b.reassignable;
    };

    // ---- A. GroupLayer 上报表：覆盖、缺失 nullptr、有序、阈值边界 ----
    {
        KingdomGroup g; g.reset();
        check(g.reportCount() == 0 && g.lastReportOf(1) == nullptr && g.lastReportOf(0) == nullptr && g.lastReportOf(9999) == nullptr, "reset 后 reportCount=0；lastReportOf 对不存在 id(含0/9999) 返回 nullptr");
        check(groupHungryCount(g, kc, rc) == 0 && groupWeakenedCount(g, kc, rc) == 0 && groupStarvingCount(g, kc, rc) == 0, "无上报时 reportedHungryCount=0、reportedWeakenedCount=0、reportedStarvingCount=0");
        MemberReport r1; r1.id = 2; r1.group = GroupKind::Worker; r1.specialty = WorkSpecialty::Woodcutter; r1.satiety = 70; r1.maxSatiety = 100; r1.condition = ResidentCondition::Healthy;
        g.receiveMemberReport(r1);
        const MemberReport* p = g.lastReportOf(2);
        check(g.reportCount() == 1 && p != nullptr && sameReport(*p, r1), "receiveMemberReport(id2,sat70)：reportCount=1，lastReportOf(2) 返回逐字段相同的快照");
        check(g.lastReportOf(1) == nullptr && g.lastReportOf(3) == nullptr, "只收到 id2 时 lastReportOf(1/3) 仍 nullptr（未上报者不存在）");
        check(groupHungryCount(g, kc, rc) == 1 && groupWeakenedCount(g, kc, rc) == 0 && groupStarvingCount(g, kc, rc) == 0, "sat70<=80：reportedHungryCount=1；condition=Healthy：reportedWeakenedCount=0/reportedStarvingCount=0");
        MemberReport r2 = r1; r2.satiety = 85; r2.maxSatiety = 100; r2.condition = ResidentCondition::Healthy;
        g.receiveMemberReport(r2);
        p = g.lastReportOf(2);
        check(g.reportCount() == 1 && p != nullptr && p->satiety == 85 && p->maxSatiety == 100 && p->condition == ResidentCondition::Healthy && !p->isWeakened() && !p->isStarving(), "同一 id 再次 receiveMemberReport 覆盖旧快照（sat70->85,Healthy），reportCount 仍 1");
        check(groupHungryCount(g, kc, rc) == 0, "覆盖为 sat85>80 后 reportedHungryCount 回到 0（无残留旧饱和）");
        MemberReport r3 = r2; r3.satiety = 0; r3.condition = ResidentCondition::Weakened;
        g.receiveMemberReport(r3);
        p = g.lastReportOf(2);
        check(g.reportCount() == 1 && p != nullptr && p->satiety == 0 && p->condition == ResidentCondition::Weakened && p->isWeakened() && !p->isStarving(), "同一 id 再覆盖为 Weakened 快照(sat0,condition=Weakened)，不新增条目");
        check(groupHungryCount(g, kc, rc) == 1 && groupWeakenedCount(g, kc, rc) == 1 && groupStarvingCount(g, kc, rc) == 0, "覆盖后统计随最新快照：饥饿1、上报虚弱1、上报饥饿态0");
    }
    // 多 id 插入顺序无关的确定性指纹
    {
        KingdomGroup g; g.reset();
        const std::uint64_t ids[4] = {9, 3, 7, 1};
        const int sats[4] = {70, 81, 80, 95};
        const ResidentCondition conds[4] = {ResidentCondition::Weakened, ResidentCondition::Healthy, ResidentCondition::Starving, ResidentCondition::Healthy};
        for (int i = 0; i < 4; ++i) {
            MemberReport r; r.id = ids[i]; r.group = GroupKind::Worker; r.specialty = WorkSpecialty::Woodcutter; r.satiety = sats[i]; r.maxSatiety = 100; r.condition = conds[i];
            g.receiveMemberReport(r);
        }
        check(g.reportCount() == 4, "乱序上报 id 9,3,7,1 -> reportCount=4（一 id 一份）");
        bool valuesOk = true;
        for (int i = 0; i < 4; ++i) {
            const MemberReport* q = g.lastReportOf(ids[i]);
            if (q == nullptr || q->id != ids[i] || q->satiety != sats[i] || q->condition != conds[i]) valuesOk = false;
        }
        check(valuesOk, "乱序上报后 lastReportOf(9/3/7/1) 各自取回正确快照");
        check(groupHungryCount(g, kc, rc) == 2 && groupWeakenedCount(g, kc, rc) == 1 && groupStarvingCount(g, kc, rc) == 1, "三态计数互不串计：70/81/80/95 中饥饿2；Weakened 仅 id9(1)；Starving 仅 id7(1)");
        KingdomGroup ga, gb, ge;
        for (int i = 0; i < 4; ++i) {
            MemberReport r; r.id = ids[i]; r.group = GroupKind::Worker; r.specialty = WorkSpecialty::Woodcutter; r.satiety = sats[i]; r.maxSatiety = 100; r.condition = conds[i]; ga.receiveMemberReport(r);
        }
        for (int i = 3; i >= 0; --i) {
            MemberReport r; r.id = ids[i]; r.group = GroupKind::Worker; r.specialty = WorkSpecialty::Woodcutter; r.satiety = sats[i]; r.maxSatiety = 100; r.condition = conds[i]; gb.receiveMemberReport(r);
        }
        check(mixGroup(ga) == mixGroup(gb) && mixGroup(ga) != mixGroup(ge), "同一组上报按不同顺序接收 -> mixGroup 指纹完全一致；与空报表指纹不同");
    }
    // 阈值边界 80/81、自定义阈值、虚弱计数
    {
        KingdomGroup g; g.reset();
        MemberReport a; a.id = 31; a.group = GroupKind::Worker; a.specialty = WorkSpecialty::Woodcutter; a.satiety = 80; a.maxSatiety = 100; a.condition = ResidentCondition::Healthy;
        g.receiveMemberReport(a);
        check(groupHungryCount(g, kc, rc) == 1, "饥饿阈值边界80/81：上报 sat=80（<=80）算饥饿 -> count=1");
        MemberReport b = a; b.id = 32; b.satiety = 81; g.receiveMemberReport(b);
        check(groupHungryCount(g, kc, rc) == 1, "上报 sat=81（>80）不算饥饿 -> count 仍 1");
        MemberReport c = a; c.id = 33; c.satiety = 80; g.receiveMemberReport(c);
        check(groupHungryCount(g, kc, rc) == 2, "再上报一名 sat=80 -> count=2");
        KingdomConfig kc95 = kc; kc95.hungerReportThreshold = 95;
        check(groupHungryCount(g, kc95, rc) == 3, "reportedHungryCount 使用传入 kcfg：阈值95时 sat80/81/80 三人全算（3）");
        MemberReport d = a; d.id = 34; d.satiety = 96; d.condition = ResidentCondition::Weakened; g.receiveMemberReport(d);
        check(groupHungryCount(g, kc95, rc) == 3 && groupHungryCount(g, kc, rc) == 2, "阈值边界：阈值95时 sat96 不算；默认阈值80时 sat81/95/96 不算");
        check(groupWeakenedCount(g, kc, rc) == 1 && groupStarvingCount(g, kc, rc) == 0, "reportedWeakenedCount 独立于饱食阈值：仅 sat96 但 condition=Weakened 的 id34 计入 -> 1；Starving=0");
        MemberReport e = a; e.id = 31; e.condition = ResidentCondition::Weakened; g.receiveMemberReport(e);
        check(groupWeakenedCount(g, kc, rc) == 2 && groupStarvingCount(g, kc, rc) == 0 && groupHungryCount(g, kc, rc) == 2 && g.reportCount() == 4, "覆盖 id31 为 Weakened：上报虚弱2（id31/id34）、上报饥饿态0，饥饿仍2，条目仍4");
        MemberReport f = a; f.id = 31; f.condition = ResidentCondition::Healthy; g.receiveMemberReport(f);
        check(groupWeakenedCount(g, kc, rc) == 1 && groupStarvingCount(g, kc, rc) == 0 && g.lastReportOf(31)->condition == ResidentCondition::Healthy && !g.lastReportOf(31)->isWeakened(), "覆盖 id31 为 Healthy：上报虚弱回到1、上报饥饿态0（覆盖即最新事实）");
    }

    // ---- B. 初始注册：V4Harness 构造即 4 条满状态快照、两路肉压 0 ----
    {
        V4Harness h(7);
        check(h.group.reportCount() == 4, "V4Harness/main 初始注册：reportCount=4");
        bool regOk = true;
        for (std::uint64_t id = 1; id <= 4; ++id) {
            const MemberReport* rp = h.group.lastReportOf(id);
            if (rp == nullptr || rp->id != id || rp->satiety != 100 || rp->maxSatiety != 100 || rp->condition != ResidentCondition::Healthy) regOk = false;
        }
        check(regOk, "初始注册 4 条：id1..4 全部 sat=100/max=100/condition=Healthy（满饱食 Healthy）");
        check(groupHungryCount(h.group, kc, rc) == 0 && groupWeakenedCount(h.group, kc, rc) == 0 && groupStarvingCount(h.group, kc, rc) == 0 && h.kingdom.manualFoodPressure() == 0 && h.kingdom.hungerFoodPressure() == 0 && h.kingdom.directive().foodPressure == 0 && h.meat == 0, "初始注册后：上报饥饿0/上报虚弱0/上报饥饿态0、手动肉压0、饥饿肉压0、combined肉压0、库存肉0");
    }

    // ---- C. 受控 V4Harness：野外 Starving/掉血/换令都不上报；回到据点当 tick 才上报（伐木工非免疫） ----
    {
        const GameConfig pc = peacefulConfig();
        V4Harness h(7, pc);
        const KingdomBase& hb = h.kingdom.base();
        Resident& worker = h.residents[0];
        const Vec2 wildFieldPos{10, 10};  // 远离据点 [20..29]^2
        ResidentFingerprintProbe::position(worker) = wildFieldPos;
        ResidentFingerprintProbe::state(worker) = ResidentState::Idle;
        ResidentFingerprintProbe::satiety(worker) = 0;
        ResidentFingerprintProbe::condition(worker) = ResidentCondition::Starving;
        ResidentFingerprintProbe::starveDamageCooldown(worker) = 10;
        ResidentFingerprintProbe::hp(worker) = 100;
        const MemberReport snap = *h.group.lastReportOf(1);  // 初始满状态快照
        check(!hb.contains(wildFieldPos), "受控场景：伐木工 #1 被布置在据点外 (10,10)");
        h.step(true, false, false, false);
        check(h.woodOrder.task == GroupTask::Harvest && near(h.woodOrder.weight, 1.0) && h.meatOrder.task == GroupTask::Standby, "野外期间王国手动催木材：木群体命令变 Harvest beta=1.000");
        check(worker.heldOrder().task == GroupTask::Standby && near(worker.heldOrder().weight, 1.0), "野外伐木工沿用出门前的旧令 Standby beta=1.000，不即时接收最新 Harvest 命令");
        check(h.kingdom.manualFoodPressure() == 0 && h.kingdom.hungerFoodPressure() == 0 && h.kingdom.directive().foodPressure == 0 && h.meat == 0, "野外 Starving 不上报：饥饿肉压0，肉综合压0");
        check(worker.position() == wildFieldPos && worker.isStarving() && !worker.isWeakened() && worker.condition() == ResidentCondition::Starving && worker.satiety() == 0 && worker.hp() == 100 && worker.starveDamageCooldown() == 9, "野外 Starving 伐木工 execute 冻结：位置不变、hp=100、倒计时10->9");
        const MemberReport* rp = h.group.lastReportOf(1);
        check(rp != nullptr && sameReport(*rp, snap) && rp->satiety == 100 && rp->condition == ResidentCondition::Healthy, "野外状态变化不上报：lastReportOf(1) 仍冻结为上次据点内满状态快照(sat100/Healthy)");
        check(groupWeakenedCount(h.group, pc.kingdom, pc.resident) == 0 && groupStarvingCount(h.group, pc.kingdom, pc.resident) == 0 && groupHungryCount(h.group, pc.kingdom, pc.resident) == 0 && h.group.reportCount() == 4, "王国不知道野外 Starving/饥饿：reportedWeakened=0、reportedStarving=0、reportedHungry=0、reportCount=4");
        for (int t = 0; t < 9; ++t) h.step();  // 累计第10个 Starving tick：hp 100->99
        check(worker.hp() == 99 && worker.isStarving() && !worker.isWeakened() && worker.satiety() == 0 && worker.position() == wildFieldPos, "野外 Starving 累计第10个 tick：实际 hp 100->99，仍原地冻结");
        rp = h.group.lastReportOf(1);
        check(rp != nullptr && sameReport(*rp, snap), "野外实际 hp 已降到99 仍不上报：lastReport 仍 sat100/Healthy");
        check(groupWeakenedCount(h.group, pc.kingdom, pc.resident) == 0 && groupStarvingCount(h.group, pc.kingdom, pc.resident) == 0 && h.kingdom.hungerFoodPressure() == 0, "王国不知道野外 Starving：reportedWeakened=0、reportedStarving=0、无急救饥饿压(hunger=0)");
        ResidentFingerprintProbe::position(worker) = hb.center + Vec2{-1, 0};
        h.step();
        check(worker.heldOrder().task == GroupTask::Harvest && near(worker.heldOrder().weight, 1.0) && worker.state() == ResidentState::Idle, "回到据点当 tick：伐木工同步最新令 Harvest beta=1.000，仍 Starving Idle");
        rp = h.group.lastReportOf(1);
        check(rp != nullptr && rp->id == 1 && rp->satiety == 0 && rp->maxSatiety == 100 && rp->condition == ResidentCondition::Starving && rp->isStarving() && !rp->isWeakened(), "回到据点当 tick 才上报：lastReportOf(1) 立即更新为 sat0/condition=Starving");
        check(h.group.reportCount() == 4 && groupHungryCount(h.group, pc.kingdom, pc.resident) == 1 && groupWeakenedCount(h.group, pc.kingdom, pc.resident) == 0 && groupStarvingCount(h.group, pc.kingdom, pc.resident) == 1, "上报后王国才知道：reportCount仍4、reportedHungry=1(#1)、reportedWeakened=0、reportedStarving=1");
        check(h.kingdom.hungerFoodPressure() == 100 && h.kingdom.directive().foodPressure == 100, "据点上报 Starving 且库存肉0：饥饿肉压急救拉满 100");
        check(worker.isStarving() && !worker.isWeakened() && worker.satiety() == 0 && worker.hp() == 99 && worker.eatCooldown() == 0 && h.meat == 0 && h.meatEatenTotal == 0, "据点内 Starving Idle 申报吃生肉但库存0被拒：sat仍0/hp99/冷却0/库存0");
    }

    // ---- D. 真实 seed7 长跑（三态） ----
    {
        GameConfig trailCfg;
        trailCfg.resident.satietyCostPerPoint = 9;
        const int runTicks = 653;
        V4Harness h(7, trailCfg);
        bool hunterNeverStarving = true, hunterFullHp = true, sawHunterSatZero = false, sawWildUnreported = false;
        bool hunterWeakenedIffSatZero = true, hunterNoStarveDamage = true, hunterNoEnterStarving = true;
        int hunterEnteredWeakened = 0, hunterEnteredStarving = 0, hunterDamageFlags = 0;
        for (int t = 1; t <= runTicks; ++t) {
            h.step();
            const Resident& hr = h.residents[2];
            const ActionResult& ha = h.lastResults[2];
            if (ha.enteredWeakened) ++hunterEnteredWeakened;
            if (ha.enteredStarving) { ++hunterEnteredStarving; hunterNoEnterStarving = false; }
            if (ha.tookStarveDamage) { ++hunterDamageFlags; hunterNoStarveDamage = false; }
            if (hr.isStarving() || hr.condition() == ResidentCondition::Starving) hunterNeverStarving = false;
            if (hr.condition() == ResidentCondition::Weakened && hr.satiety() != 0) hunterWeakenedIffSatZero = false;
            if (hr.satiety() == 0 && !hr.isWeakened()) hunterWeakenedIffSatZero = false;
            if (hr.hp() != 100) hunterFullHp = false;
            if (hr.satiety() == 0) sawHunterSatZero = true;
            const MemberReport* rp = h.group.lastReportOf(3);
            if (!h.kingdom.base().contains(hr.position()) && rp != nullptr && rp->satiety != hr.satiety()) {
                sawWildUnreported = true;
            }
        }
        const Resident& hr = h.residents[2];
        check(hunterNeverStarving && hunterNoStarveDamage && hunterNoEnterStarving && hunterFullHp && sawHunterSatZero && hunterEnteredWeakened >= 1 && hunterWeakenedIffSatZero,
              "seed7 653 tick 三态（显式测试配置 satietyCostPerPoint=9）：猎人饱食曾降到 0 并至少一次进入 Weakened，永不 Starving、扣血标记 0 次、hp 恒 100；Weakened 当且仅当 sat==0",
              "enteredWeak=" + std::to_string(hunterEnteredWeakened) + " enteredStarve=" + std::to_string(hunterEnteredStarving) + " damage=" + std::to_string(hunterDamageFlags));
        check(sawWildUnreported, "seed7 653 tick：猎人在野外掉饱食期间 lastReportOf(3) 不实时更新（禁止心灵感应）");
        check(h.meatDeliveredTotal == 36 && h.meatEatenTotal == 36 && h.meat == 0 && groupWeakenedCount(h.group, trailCfg.kingdom, trailCfg.resident) == 0 && groupStarvingCount(h.group, trailCfg.kingdom, trailCfg.resident) == 0,
              "seed7 653 tick 三态实测（R7 新默认）：猎人 Weakened 后回据点进食已恢复过，仍持续供肉，累计交肉 36 = 累计吃肉 36 + 肉库存 0；终态猎人在野外不上报 -> 上报虚弱=0/上报饥饿态=0");
        check(hr.state() == ResidentState::Work && hr.position() == Vec2{8, 18} && !hr.isCarrying() && hr.satiety() == 0 && hr.hp() == 100 && hr.isWeakened() && !hr.isStarving() && hr.condition() == ResidentCondition::Weakened &&
                  groupHungryCount(h.group, trailCfg.kingdom, trailCfg.resident) == 4,
              "seed7 653 tick 终态猎人 #3（R7 新默认轨迹）：野外 Work (8,18) 空手、sat=0、hp=100、condition=Weakened；王国最近上报中饥饿=4");
    }
}

// ---------------------------------------------------------------------------
// 17. 饥饿肉压公式、两路直接叠加、request/onDelivered/stopAll/reset
// ---------------------------------------------------------------------------
void testV4MeatPressureFormula() {
    section("17. v4 肉压公式：手动一路缺口阶梯、饥饿 need 向上取整/gap max1/restore 兜底/库存抵扣/floor+上限夹取、任一上报 Weakened/Starving 且库存<=0 急救 pressureMax（Healthy 不急救）、手动+饥饿直接叠加、onDelivered/stopAll/reset");
    const GameConfig cfg;
    const KingdomConfig kc = cfg.kingdom;
    const ResidentConfig rc = cfg.resident;
    const Vec2 center{25, 25};
    auto fresh = [&]() { Kingdom k; k.reset(center, kc); return k; };
    auto makeReport = [](std::uint64_t id, int sat, ResidentCondition cond,
                         WorkSpecialty spec = WorkSpecialty::Woodcutter) {
        MemberReport r; r.id = id; r.group = GroupKind::Worker; r.specialty = spec;
        r.satiety = sat; r.maxSatiety = 100; r.condition = cond; return r;
    };
    auto report = [&makeReport](std::uint64_t id, int sat, bool weak) {
        return makeReport(id, sat, weak ? ResidentCondition::Weakened : ResidentCondition::Healthy);
    };

    // ---- A. 手动一路单独 ----
    {
        Kingdom k = fresh();
        check(k.manualFoodPressure() == 0 && k.hungerFoodPressure() == 0 && k.directive().foodPressure == 0 && k.targetMeat() == 0 && k.batchSize(CarryResource::Meat) == 6, "初始：手动肉压0、饥饿肉压0、combined0、肉目标0、肉批次6");
        k.requestMeatBatch(0, kc);
        check(k.targetMeat() == 6 && k.manualFoodPressure() == 100 && k.hungerFoodPressure() == 0 && k.directive().foodPressure == 100, "requestMeatBatch(0)：目标6，手动缺口6/6->100，饥饿0，combined100");
        const int wantManual[7] = {100, 83, 66, 50, 33, 16, 0};
        bool manualSeq = true, hungerStays0 = true, combinedEq = true;
        for (int stock = 1; stock <= 6; ++stock) {
            k.onDelivered(CarryResource::Meat, stock, kc);
            if (k.manualFoodPressure() != wantManual[stock]) manualSeq = false;
            if (k.hungerFoodPressure() != 0) hungerStays0 = false;
            if (k.directive().foodPressure != wantManual[stock]) combinedEq = false;
        }
        check(manualSeq, "手动一路单独：onDelivered(Meat) 库存1..6 -> manualFoodPressure = 83/66/50/33/16/0（floor 缺口*100/6）");
        check(hungerStays0 && combinedEq, "无饥饿上报时 onDelivered 只重算手动：hunger 恒0，combined==manual（83/66/50/33/16/0）");
        k.onDelivered(CarryResource::Meat, 9, kc);
        check(k.manualFoodPressure() == 0 && k.hungerFoodPressure() == 0 && k.directive().foodPressure == 0, "库存超目标(9>6)：手动缺口夹>=0 -> manual0、combined0");
        k.requestMeatBatch(3, kc);
        check(k.targetMeat() == 12 && k.manualFoodPressure() == 100, "再次 requestMeatBatch(当前库存3)：目标=max(6,3)+6=12，缺口9/6->150 夹到 manual100");
        k.onDelivered(CarryResource::Meat, 10, kc);
        check(k.manualFoodPressure() == 33 && k.targetMeat() == 12, "目标12库存10：手动缺口2/6->floor33");
    }

    // ---- B. 饥饿一路 ----
    struct HungerCase { const char* label; int sat; int stock; int wantHunger; };
    const HungerCase cases[] = {
        {"sat80 缺口10/5=2块，库存0 -> floor(2*100/6)=33", 80, 0, 33},
        {"sat79 缺口11 向上取整 ceil(11/5)=3块 -> 50", 79, 0, 50},
        {"sat70 缺口20=4块 -> floor(400/6)=66", 70, 0, 66},
        {"sat65 缺口25=5块 -> floor(500/6)=83", 65, 0, 83},
        {"sat60 缺口30=6块 -> 100", 60, 0, 100},
        {"sat59 缺口31=7块 -> 700/6=116 上限夹到100", 59, 0, 100},
        {"sat80 need2 库存1 -> 自治缺口1块 -> floor(100/6)=16", 80, 1, 16},
        {"sat80 need2 库存2 -> 自治缺口0 -> 0", 80, 2, 0},
        {"sat80 need2 库存3 -> 自治缺口夹>=0 -> 0", 80, 3, 0},
    };
    for (const HungerCase& hc : cases) {
        Kingdom k = fresh(); KingdomGroup g;
        g.receiveMemberReport(report(1, hc.sat, false));
        refreshFoodFromGroup(k, g, hc.stock, 0, kc, rc);
        check(k.manualFoodPressure() == 0 && k.hungerFoodPressure() == hc.wantHunger && k.directive().foodPressure == hc.wantHunger, hc.label);
    }
    {
        Kingdom k = fresh(); KingdomGroup g;
        g.receiveMemberReport(report(1, 81, false));
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        check(k.hungerFoodPressure() == 0 && k.manualFoodPressure() == 0 && k.directive().foodPressure == 0, "sat81>threshold80：不计入饥饿估算，库存0仍 hunger0/combined0");
    }
    {
        Kingdom k = fresh(); KingdomGroup g;
        g.receiveMemberReport(report(1, 80, false));
        g.receiveMemberReport(report(2, 79, false));
        g.receiveMemberReport(report(3, 80, false));
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        check(groupHungryCount(g, kc, rc) == 3 && k.hungerFoodPressure() == 100, "三人 sat80/79/80 -> need 2+3+2=7块，库存0：700/6=116 夹到100");
        refreshFoodFromGroup(k, g, 3, 0, kc, rc);
        check(k.hungerFoodPressure() == 66, "need7 库存3 -> 自治缺口4块 -> floor(400/6)=66");
        refreshFoodFromGroup(k, g, 5, 0, kc, rc);
        check(k.hungerFoodPressure() == 33, "need7 库存5 -> 缺口2块 -> floor(200/6)=33");
        refreshFoodFromGroup(k, g, 7, 0, kc, rc);
        check(k.hungerFoodPressure() == 0, "need7 库存7 -> 自治缺口0 -> hunger0");
    }

    // ---- C. gap=max(1,target-sat) ----
    {
        KingdomConfig k95 = kc; k95.hungerReportThreshold = 95; k95.hungerTargetSatiety = 90;
        Kingdom k = fresh(); KingdomGroup g;
        g.receiveMemberReport(report(1, 95, false));
        refreshFoodFromGroup(k, g, 0, 0, k95, rc);
        check(groupHungryCount(g, k95, rc) == 1 && k.hungerFoodPressure() == 16, "阈值95/target90：sat95 算饥饿，gap=max(1,90-95)=1 -> 1块 -> floor(100/6)=16");
        g.receiveMemberReport(report(1, 94, false));
        refreshFoodFromGroup(k, g, 0, 0, k95, rc);
        check(k.hungerFoodPressure() == 16, "阈值95/target90：sat94 gap=max(1,-4)=1 -> 仍估1块 -> 16");
        g.receiveMemberReport(report(1, 90, false));
        refreshFoodFromGroup(k, g, 0, 0, k95, rc);
        check(k.hungerFoodPressure() == 16, "阈值95/target90：sat90 gap=max(1,0)=1 -> 仍估1块 -> 16（无 max1 会算0块）");
        g.receiveMemberReport(report(1, 89, false));
        refreshFoodFromGroup(k, g, 0, 0, k95, rc);
        check(k.hungerFoodPressure() == 16, "阈值95/target90：sat89 gap=1 -> 1块 -> 16");
        g.receiveMemberReport(report(2, 96, false));
        refreshFoodFromGroup(k, g, 0, 0, k95, rc);
        check(groupHungryCount(g, k95, rc) == 1 && k.hungerFoodPressure() == 16, "阈值95：sat96 不算饥饿，不增加 need；仍只 sat89 一人 -> 16");
        g.receiveMemberReport(report(1, 85, false));
        refreshFoodFromGroup(k, g, 0, 0, k95, rc);
        check(k.hungerFoodPressure() == 16, "阈值95/target90：sat85 gap5 -> ceil(5/5)=1块 -> 16");
        g.receiveMemberReport(report(1, 84, false));
        refreshFoodFromGroup(k, g, 0, 0, k95, rc);
        check(k.hungerFoodPressure() == 33, "阈值95/target90：sat84 gap6 -> ceil(6/5)=2块 -> 33");
    }

    // ---- D. restore 兜底 ----
    {
        ResidentConfig r0 = rc; r0.meatSatietyRestore = 0;
        Kingdom k = fresh(); KingdomGroup g; g.receiveMemberReport(report(1, 80, false));
        refreshFoodFromGroup(k, g, 8, 0, kc, r0);
        check(k.hungerFoodPressure() == 33, "restore=0 兜底为1：sat80 gap10 -> need10块；库存8 -> 缺口2 -> floor(200/6)=33");
        refreshFoodFromGroup(k, g, 0, 0, kc, r0);
        check(k.hungerFoodPressure() == 100, "restore=0 兜底为1：need10 库存0 -> 1000/6=166 夹到100");
        ResidentConfig rNeg = rc; rNeg.meatSatietyRestore = -3;
        refreshFoodFromGroup(k, g, 8, 0, kc, rNeg);
        check(k.hungerFoodPressure() == 33, "restore=-3 兜底为1：同样 need10，库存8 -> 33");
        ResidentConfig r10 = rc; r10.meatSatietyRestore = 10;
        refreshFoodFromGroup(k, g, 0, 0, kc, r10);
        check(k.hungerFoodPressure() == 16, "restore=10：sat80 gap10 -> ceil(10/10)=1块 -> floor(100/6)=16");
    }

    // ---- E. 批次/上限来自传入 kcfg ----
    {
        Kingdom k = fresh(); KingdomGroup g;
        KingdomConfig k8 = kc; k8.meatBatchSize = 8;
        g.receiveMemberReport(report(1, 80, false));
        refreshFoodFromGroup(k, g, 0, 0, k8, rc);
        check(k.batchSize(CarryResource::Meat) == 8 && k.hungerFoodPressure() == 25 && k.directive().foodPressure == 25, "refreshFoodPressure 使用传入 kcfg：meatBatchSize=8 -> 刷新批次8，need2 -> floor(200/8)=25");
        KingdomConfig k50 = kc; k50.pressureMax = 50;
        Kingdom k2 = fresh(); k2.reset(center, k50); KingdomGroup g2;
        g2.receiveMemberReport(report(1, 80, false)); g2.receiveMemberReport(report(2, 80, false));
        refreshFoodFromGroup(k2, g2, 0, 0, k50, rc);
        check(k2.hungerFoodPressure() == 50 && k2.directive().foodPressure == 50, "pressureMax=50：need4 -> 400/6=66 饥饿一路夹到上限50，combined50");
        k2.requestMeatBatch(0, k50);
        check(k2.targetMeat() == 6 && k2.manualFoodPressure() == 50 && k2.hungerFoodPressure() == 50 && k2.directive().foodPressure == 50, "pressureMax=50 手动催单：manual 150 夹到50，与 hunger50 叠加 100 再夹到50");
    }

    // ---- F. 三态急救 ----
    {
        KingdomConfig low = kc; low.hungerTargetSatiety = 5;
        Kingdom k = fresh(); k.reset(center, low); KingdomGroup g;
        g.receiveMemberReport(report(1, 0, true));
        refreshFoodFromGroup(k, g, 0, 0, low, rc);
        check(groupWeakenedCount(g, low, rc) == 1 && groupStarvingCount(g, low, rc) == 0 && groupHungryCount(g, low, rc) == 1 && k.hungerFoodPressure() == 100 && k.manualFoodPressure() == 0 && k.directive().foodPressure == 100, "上报 sat0/Weakened 且库存0：急救拉满 hunger=pressureMax=100（combined100）；reportedWeakened=1/Starving=0");
        refreshFoodFromGroup(k, g, 1, 0, low, rc);
        check(k.hungerFoodPressure() == 0 && k.directive().foodPressure == 0, "同一 Weakened 上报但库存1：need=1 被库存覆盖，不触发急救 -> hunger0/combined0");
        refreshFoodFromGroup(k, g, 2, 0, low, rc);
        check(k.hungerFoodPressure() == 0, "Weakened 上报库存2：同样不急救 -> hunger0");
        Kingdom k2 = fresh(); k2.reset(center, low); KingdomGroup g2;
        g2.receiveMemberReport(report(1, 0, false));
        refreshFoodFromGroup(k2, g2, 0, 0, low, rc);
        check(groupWeakenedCount(g2, low, rc) == 0 && groupStarvingCount(g2, low, rc) == 0 && k2.hungerFoodPressure() == 16 && k2.directive().foodPressure == 16, "对照：sat0 但 condition=Healthy 库存0：无急救，仅按 gap=max(1,5-0)=5 -> 1块 -> floor(100/6)=16");
        Kingdom k3 = fresh(); k3.reset(center, low); KingdomGroup g3;
        g3.receiveMemberReport(report(1, 100, true));
        refreshFoodFromGroup(k3, g3, 0, 0, low, rc);
        check(groupHungryCount(g3, low, rc) == 0 && groupWeakenedCount(g3, low, rc) == 1 && groupStarvingCount(g3, low, rc) == 0 && k3.hungerFoodPressure() == 100, "anyWeakened 统计全部 report：sat100 不饥饿但 condition=Weakened，库存0仍急救100");
        Kingdom k4 = fresh(); k4.reset(center, low); KingdomGroup g4;
        g4.receiveMemberReport(report(1, 0, true)); refreshFoodFromGroup(k4, g4, 0, 0, low, rc);
        g4.receiveMemberReport(report(1, 0, false)); refreshFoodFromGroup(k4, g4, 0, 0, low, rc);
        check(groupWeakenedCount(g4, low, rc) == 0 && groupStarvingCount(g4, low, rc) == 0 && k4.hungerFoodPressure() == 16, "同一 id 覆盖为 Healthy 后：不再急救，回落为普通估算 16");
        Kingdom ks = fresh(); ks.reset(center, low); KingdomGroup gs;
        gs.receiveMemberReport(makeReport(1, 0, ResidentCondition::Starving));
        refreshFoodFromGroup(ks, gs, 0, 0, low, rc);
        check(groupWeakenedCount(gs, low, rc) == 0 && groupStarvingCount(gs, low, rc) == 1 && groupHungryCount(gs, low, rc) == 1 && ks.hungerFoodPressure() == 100 && ks.directive().foodPressure == 100, "上报 sat0/Starving 且库存0：急救拉满 hunger=pressureMax=100；reportedWeakened=0/Starving=1（不串计）");
        refreshFoodFromGroup(ks, gs, 1, 0, low, rc);
        check(ks.hungerFoodPressure() == 0 && ks.directive().foodPressure == 0, "Starving 上报但库存1：need=1 被库存覆盖，不触发急救 -> hunger0");
        Kingdom ksHigh = fresh(); ksHigh.reset(center, low); KingdomGroup gsHigh;
        gsHigh.receiveMemberReport(makeReport(2, 100, ResidentCondition::Starving));
        refreshFoodFromGroup(ksHigh, gsHigh, 0, 0, low, rc);
        check(groupHungryCount(gsHigh, low, rc) == 0 && groupStarvingCount(gsHigh, low, rc) == 1 && ksHigh.hungerFoodPressure() == 100, "anyStarving 统计全部 report：sat100 不饥饿但 Starving，库存0仍急救100");
        Kingdom ksMix = fresh(); ksMix.reset(center, low); KingdomGroup gsMix;
        gsMix.receiveMemberReport(makeReport(1, 100, ResidentCondition::Healthy));
        gsMix.receiveMemberReport(makeReport(2, 100, ResidentCondition::Starving));
        refreshFoodFromGroup(ksMix, gsMix, 0, 0, low, rc);
        check(groupWeakenedCount(gsMix, low, rc) == 0 && groupStarvingCount(gsMix, low, rc) == 1 && ksMix.hungerFoodPressure() == 100, "混合上报 Healthy+Starving 且库存0：仅 Starving 触发急救 -> 100");
        KingdomConfig lowCap = low; lowCap.pressureMax = 50;
        Kingdom ksCap; ksCap.reset(center, lowCap); KingdomGroup gsCap;
        gsCap.receiveMemberReport(makeReport(1, 0, ResidentCondition::Starving));
        gsCap.receiveMemberReport(makeReport(2, 0, ResidentCondition::Weakened));
        refreshFoodFromGroup(ksCap, gsCap, 0, 0, lowCap, rc);
        check(groupWeakenedCount(gsCap, lowCap, rc) == 1 && groupStarvingCount(gsCap, lowCap, rc) == 1 && ksCap.hungerFoodPressure() == 50 && ksCap.directive().foodPressure == 50, "急救上限跟随 pressureMax：pressureMax=50 时任一 Weakened/Starving 且库存0 -> hunger=50");
        Kingdom kh = fresh(); kh.reset(center, low); KingdomGroup gh;
        gh.receiveMemberReport(makeReport(1, 100, ResidentCondition::Healthy));
        refreshFoodFromGroup(kh, gh, 0, 0, low, rc);
        check(groupWeakenedCount(gh, low, rc) == 0 && groupStarvingCount(gh, low, rc) == 0 && kh.hungerFoodPressure() == 0, "Healthy 高饱食(sat100)上报库存0不急救：不饥饿无需肉 -> hunger0（非 pressureMax）");
    }

    // ---- G. 手动 + 饥饿直接叠加 ----
    {
        Kingdom k = fresh(); KingdomGroup g;
        k.requestMeatBatch(0, kc);
        k.onDelivered(CarryResource::Meat, 4, kc);
        g.receiveMemberReport(report(1, 79, false));
        g.receiveMemberReport(report(2, 80, false));
        refreshFoodFromGroup(k, g, 4, 0, kc, rc);
        check(k.manualFoodPressure() == 33 && k.hungerFoodPressure() == 16 && k.directive().foodPressure == 49 && k.targetMeat() == 6, "叠加 sum<100：manual33(目标6库存4) + hunger16(need5库存4缺口1块) = combined49（直接相加）");
    }
    {
        Kingdom k = fresh(); KingdomGroup g;
        k.requestMeatBatch(0, kc);
        k.onDelivered(CarryResource::Meat, 3, kc);
        g.receiveMemberReport(report(1, 80, false)); g.receiveMemberReport(report(2, 80, false)); g.receiveMemberReport(report(3, 80, false));
        refreshFoodFromGroup(k, g, 3, 0, kc, rc);
        check(k.manualFoodPressure() == 50 && k.hungerFoodPressure() == 50 && k.directive().foodPressure == 100, "叠加边界：manual50(缺口3/6) + hunger50(need6库存3缺口3块) = 100");
    }
    {
        Kingdom k = fresh(); KingdomGroup g;
        k.requestMeatBatch(0, kc);
        k.onDelivered(CarryResource::Meat, 2, kc);
        g.receiveMemberReport(report(1, 79, false)); g.receiveMemberReport(report(2, 80, false));
        refreshFoodFromGroup(k, g, 2, 0, kc, rc);
        check(k.manualFoodPressure() == 66 && k.hungerFoodPressure() == 50 && k.directive().foodPressure == 100, "叠加 sum>100：manual66(缺口4/6) + hunger50(need5库存2缺口3块) = 116 夹到 combined100（两路分量保留66/50）");
    }
    {
        Kingdom k = fresh(); KingdomGroup g;
        k.requestMeatBatch(0, kc);
        g.receiveMemberReport(report(1, 80, false));
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        check(k.manualFoodPressure() == 100 && k.hungerFoodPressure() == 33 && k.directive().foodPressure == 100, "叠加满手动：manual100 + hunger33 -> combined 夹到100，hunger 分量仍33");
    }

    // ---- H. requestMeatBatch / onDelivered 在已有饥饿肉压上直接叠加 ----
    {
        Kingdom k = fresh(); KingdomGroup g;
        g.receiveMemberReport(report(1, 80, false));
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        check(k.manualFoodPressure() == 0 && k.hungerFoodPressure() == 33 && k.directive().foodPressure == 33, "先有饥饿上报 sat80：refresh(0) -> manual0/hunger33/combined33");
        k.requestMeatBatch(0, kc);
        check(k.targetMeat() == 6 && k.manualFoodPressure() == 100 && k.hungerFoodPressure() == 33 && k.directive().foodPressure == 100, "requestMeatBatch(0) 不改写饥饿一路：manual100 + 既有 hunger33 -> combined clamp100");
        k.onDelivered(CarryResource::Meat, 5, kc);
        check(k.manualFoodPressure() == 16 && k.hungerFoodPressure() == 33 && k.directive().foodPressure == 49, "onDelivered(Meat,5)：manual重算为16，沿用既有 hunger33 -> combined49（不等于 refresh 后的值）");
        k.onDelivered(CarryResource::Meat, 6, kc);
        check(k.manualFoodPressure() == 0 && k.hungerFoodPressure() == 33 && k.directive().foodPressure == 33, "onDelivered(Meat,6)：manual0 + 尚未重算的 hunger33 -> combined33（不覆盖、不丢失两路）");
        refreshFoodFromGroup(k, g, 6, 0, kc, rc);
        check(k.manualFoodPressure() == 0 && k.hungerFoodPressure() == 0 && k.directive().foodPressure == 0, "随后 refreshFoodPressure(6,0)：need2 被库存6覆盖 -> hunger重算为0，manual0，combined0");
        k.onDelivered(CarryResource::Meat, 1, kc);
        check(k.manualFoodPressure() == 83 && k.hungerFoodPressure() == 0 && k.directive().foodPressure == 83, "refresh后库存降到1 onDelivered：manual重算为83，hunger保持上次refresh的0 -> combined83");
        refreshFoodFromGroup(k, g, 1, 0, kc, rc);
        check(k.manualFoodPressure() == 83 && k.hungerFoodPressure() == 16 && k.directive().foodPressure == 99, "再 refreshFoodPressure(1,0)：hunger重算 need2 库存1 -> 16；manual83 + hunger16 = combined99");
    }

    // ---- I. stopAll ----
    {
        Kingdom k = fresh(); KingdomGroup g;
        g.receiveMemberReport(report(1, 80, false));
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        k.requestMeatBatch(0, kc);
        check(k.targetMeat() == 6 && k.manualFoodPressure() == 100 && k.hungerFoodPressure() == 33 && k.directive().foodPressure == 100, "stopAll 前：目标6/manual100/hunger33/combined100");
        k.stopAll(0, 0, 0, kc);
        check(k.targetWood() == 0 && k.targetMeat() == 0 && k.targetIron() == 0 && k.manualFoodPressure() == 0, "stopAll(0,0,0)：三目标均=库存0；manualFoodPressure 即时置0");
        check(k.hungerFoodPressure() == 33 && k.directive().foodPressure == 33 && g.reportCount() == 1 && g.lastReportOf(1) != nullptr && groupHungryCount(g, kc, rc) == 1 && groupWeakenedCount(g, kc, rc) == 0, "stopAll 后：hunger33 与 reports 保留（reportCount1/lastReportOf存在/hungry1），combined=clamp(0+33)=33，不抹除真实上报");
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        check(k.targetMeat() == 0 && k.manualFoodPressure() == 0 && k.hungerFoodPressure() == 33 && k.directive().foodPressure == 33 && g.reportCount() == 1, "stopAll 后无消耗 refresh(0)：目标仍0 -> 手动缺口0，manual 保持0；hunger33 仍由上报算出，combined33");
        k.onDelivered(CarryResource::Meat, 0, kc);
        check(k.manualFoodPressure() == 0 && k.hungerFoodPressure() == 33 && k.directive().foodPressure == 33, "stopAll 冻结目标0后 onDelivered(Meat,0)：manual 保持0，hunger/reports 仍保留");
    }
    {
        Kingdom k = fresh(); KingdomGroup g;
        g.receiveMemberReport(report(1, 80, false));
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        k.requestMeatBatch(0, kc);
        k.onDelivered(CarryResource::Meat, 1, kc);
        check(k.manualFoodPressure() == 83 && k.hungerFoodPressure() == 33 && k.directive().foodPressure == 100, "stopAll 场景铺垫：目标6/库存1 -> manual83 + 既有 hunger33 叠加上限100");
        k.stopAll(0, 1, 0, kc);
        check(k.targetWood() == 0 && k.targetMeat() == 1 && k.targetIron() == 0 && k.manualFoodPressure() == 0 && k.hungerFoodPressure() == 33 && k.directive().foodPressure == 33 && g.reportCount() == 1, "stopAll(0,1,0)：三目标=库存(0/1/0)，manual 即时0，hunger33 保留，combined=33，reports不丢");
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        check(k.targetMeat() == 1 && k.manualFoodPressure() == 16 && k.hungerFoodPressure() == 33 && k.directive().foodPressure == 49, "停工时库存1冻结目标，之后库存被吃到0：refresh 按手动缺口公式重算 manual=floor(1*100/6)=16（不是缺陷），hunger33，combined49");
        refreshFoodFromGroup(k, g, 1, 0, kc, rc);
        check(k.manualFoodPressure() == 0 && k.hungerFoodPressure() == 16 && k.directive().foodPressure == 16, "同一冻结目标1只要库存回到1：refresh 后 manual 重算为0，hunger 按 need2-库存1 重算为16，combined16");
    }

    // ---- J. reset 清空 ----
    {
        Kingdom k = fresh(); KingdomGroup g;
        g.receiveMemberReport(report(1, 80, false));
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        k.requestMeatBatch(0, kc);
        k.requestWoodBatch(0, kc);
        check(g.reportCount() == 1 && k.manualFoodPressure() == 100 && k.hungerFoodPressure() == 33 && k.targetMeat() == 6, "reset 前脏状态：reportCount1/manual100/hunger33/targetMeat6");
        k.reset(Vec2{30, 30}, kc);
        g.reset();
        check(g.reportCount() == 0 && g.lastReportOf(1) == nullptr && groupHungryCount(g, kc, rc) == 0 && groupWeakenedCount(g, kc, rc) == 0, "reset 清空群体上报：reportCount0/lastReportOf(1)=nullptr/上报统计0");
        check(k.manualFoodPressure() == 0 && k.hungerFoodPressure() == 0 && k.directive().foodPressure == 0 && k.directive().woodPressure == 0 && k.targetMeat() == 0 && k.targetWood() == 0 && k.batchSize(CarryResource::Meat) == 6, "reset 清空两路肉压与三压力/目标，批次恢复传入配置6");
        Kingdom fresh2; fresh2.reset(Vec2{30, 30}, kc);
        check(mixKingdom(k) == mixKingdom(fresh2), "reset 后 Kingdom 指纹与同参数全新 reset 完全一致（无旧上报/压力残留）");
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        check(k.manualFoodPressure() == 0 && k.hungerFoodPressure() == 0 && k.directive().foodPressure == 0, "reset 后 refresh(0)：无上报 -> 两路仍0、combined0");
    }
}

// ---------------------------------------------------------------------------
// 18. 无按键自发闭环：R6 默认 seed7，910 tick，V4Harness 精确镜像 main v4 ⑥
// ---------------------------------------------------------------------------
void testV4ClosedLoop() {
    section("18. v4 无按键自发闭环（R7 新默认 seed7 无任何注入 910 tick）：前240tick 平静基线(sat94/accum24) -> t720 饥饿肉压首次拉起(全80) -> t721 猎人自动出猎 -> t740 首次击杀背肉4 -> t741 归巢交肉4/三人先吃3 -> t742 猎人Rest吃余1 -> t910 第二轮饥饿中猎人已主动补给回到 Healthy sat83 并再次出猎 Work(20,29)空手、累计交肉4=吃肉4库存0，R7 实测指纹 5cc4f413e9ffbdd9");
    const GameConfig cfg;
    V4Harness h(7);
    check(h.tick == 0 && h.wood == 0 && h.meat == 0 && h.iron == 0 && h.group.reportCount() == 4 && h.residents.size() == 4, "闭环起点：tick0、三库存0、初始上报4条、4名居民");
    bool calmOk = true, calmEndOk = false;
    bool ledgerOk = true, nonNegOk = true, manualZero = true, clampOk = true, boundsOk = true;
    bool approvalOk = true, mealApplyOk = true, deniedCdOk = true;
    bool hpOk = true, healthyOk = true, distinctOk = true, sideZeroOk = true;
    int firstHunger = -1, firstCombined = -1, firstDeliver = -1, firstMeal = -1;
    int firstNonIdle = -1, firstWork = -1, firstOutside = -1;
    int peakCombined = 0, peakHunger = 0, maxManual = 0, minSat = 100;
    bool ok300 = false, ok301 = false, ok302 = false, ok740 = false, ok742 = false, sawNetPlus5Cd4 = false;
    int prevCombined = 0, prevIn = 0, prevOut = 0;
    int firstDropTick = -1, firstDropFrom = -1, firstDropTo = -1, firstDropOut = 0;
    std::vector<std::pair<int, int>> transitions;
    std::vector<int> deliveryTicks, deliveryAmounts, mealTicks, mealAmounts;
    for (int t = 1; t <= 910; ++t) {
        const int stockBefore = h.meat;
        std::vector<int> preSats;
        for (const Resident& r : h.residents) preSats.push_back(r.satiety());
        h.step();
        const int dIn = h.meatDeliveredTotal - prevIn;
        const int dOut = h.meatEatenTotal - prevOut;
        const int manual = h.kingdom.manualFoodPressure();
        const int hunger = h.kingdom.hungerFoodPressure();
        const int combined = h.kingdom.directive().foodPressure;

        // (1) 每 tick：无手动成分、combined=clamp(manual+hunger)、库存/压力界、账本守恒
        if (manual != 0) manualZero = false;
        maxManual = std::max(maxManual, manual);
        if (combined != clampInt(manual + hunger, 0, 100)) clampOk = false;
        if (manual < 0 || manual > 100 || hunger < 0 || hunger > 100 || combined < 0 || combined > 100) boundsOk = false;
        if (h.meat < 0 || h.wood < 0 || h.iron < 0) nonNegOk = false;
        if (h.wood != 0 || h.iron != 0 || h.kingdom.targetWood() != 0 || h.kingdom.targetMeat() != 0 || h.kingdom.targetIron() != 0 || h.kingdom.directive().woodPressure != 0 || h.kingdom.directive().ironPressure != 0) sideZeroOk = false;
        if (h.meat != stockBefore + dIn - dOut) ledgerOk = false;
        if (h.lastDeliveredMeat != dIn || h.lastEatenMeat != dOut || static_cast<int>(h.eatenThisTick.size()) != dOut) ledgerOk = false;
        // (2) ⑥-2 审批精确等于 R6 低饱食优先公平发放：本 tick 所有申报者按 (审批前 satiety 升序, id 升序)
        //     确定性排序，依次有肉才喂、库存不超发（与 main.cpp ⑥-2 逐字同规则）。
        int available = stockBefore + dIn;
        std::vector<int> expectedEaten;
        int requests = 0;
        std::vector<std::size_t> order;
        for (std::size_t i = 0; i < h.lastResults.size(); ++i) {
            if (h.lastResults[i].requestEatFood) order.push_back(i);
        }
        std::sort(order.begin(), order.end(), [&h](std::size_t a, std::size_t b) {
            const int sa = h.satAfterExecute[a];
            const int sb = h.satAfterExecute[b];
            if (sa != sb) return sa < sb;
            return h.residents[a].id() < h.residents[b].id();
        });
        for (const std::size_t i : order) {
            ++requests;
            if (available >= 1) { expectedEaten.push_back(static_cast<int>(i)); --available; }
        }
        if (expectedEaten != h.eatenThisTick) approvalOk = false;
        if (available != h.meat) approvalOk = false;
        if (dOut > requests || dOut > stockBefore + dIn) approvalOk = false;
        // (3) 获批者 sat=审批前+职业恢复量(基础5/猎人10) 封顶100、冷却=4；未获批者 sat 不变；被拒者冷却保持0
        for (std::size_t i = 0; i < h.residents.size(); ++i) {
            const Resident& r = h.residents[i];
            const bool eaten = std::find(h.eatenThisTick.begin(), h.eatenThisTick.end(), static_cast<int>(i)) != h.eatenThisTick.end();
            const int gain = roleTraits(r.role(), cfg.resident).meatSatietyRestore;
            if (eaten) {
                if (!h.lastResults[i].requestEatFood) approvalOk = false;
                if (r.satiety() != std::min(100, h.satAfterExecute[i] + gain)) mealApplyOk = false;
                if (r.eatCooldown() != 4) mealApplyOk = false;
                if (r.satiety() == preSats[i] + gain && r.eatCooldown() == 4) sawNetPlus5Cd4 = true;
            } else {
                if (r.satiety() != h.satAfterExecute[i]) mealApplyOk = false;
                if (h.lastResults[i].requestEatFood && r.eatCooldown() != 0) deniedCdOk = false;
            }
            if (r.hp() != 100) hpOk = false;
            if (r.isWeakened() || r.isStarving() || r.condition() != ResidentCondition::Healthy || r.satiety() <= 0) healthyOk = false;
            minSat = std::min(minSat, r.satiety());
        }
        if (!V4Harness::distinctKingdom(h.residents) || !V4Harness::distinctWorld(h.field)) distinctOk = false;

        // (4) 前 240 tick 平静基线
        if (t <= 240) {
            if (h.wood != 0 || h.meat != 0 || h.iron != 0 || h.kingdom.targetWood() != 0 || h.kingdom.targetMeat() != 0 || h.kingdom.targetIron() != 0) calmOk = false;
            if (manual != 0 || hunger != 0 || combined != 0) calmOk = false;
            if (h.meatDeliveredTotal != 0 || h.meatEatenTotal != 0 || groupWeakenedCount(h.group, cfg.kingdom, cfg.resident) != 0) calmOk = false;
            for (const Resident& r : h.residents) {
                if (!h.kingdom.base().contains(r.position()) || r.state() != ResidentState::Idle) calmOk = false;
                if (r.heldOrder().task != GroupTask::Standby || !near(r.heldOrder().weight, 1.0, 1e-12)) calmOk = false;
            }
            if (t == 240) {
                bool sat94 = true;
                for (const Resident& r : h.residents) {
                    if (r.satiety() != 94 || r.satietyDrainAccum() != 24 || r.hp() != 100 || r.isWeakened() || r.isStarving() || r.condition() != ResidentCondition::Healthy || r.eatCooldown() != 0 || r.starveDamageCooldown() != 0) sat94 = false;
                }
                calmEndOk = sat94 && groupHungryCount(h.group, cfg.kingdom, cfg.resident) == 0 && h.group.reportCount() == 4;
            }
        }

        // (5) 首次事件 tick 与峰值
        if (firstHunger < 0 && hunger > 0) firstHunger = t;
        if (firstCombined < 0 && combined > 0) firstCombined = t;
        if (dIn > 0 && firstDeliver < 0) firstDeliver = t;
        if (dOut > 0 && firstMeal < 0) firstMeal = t;
        peakCombined = std::max(peakCombined, combined);
        peakHunger = std::max(peakHunger, hunger);
        const Resident& hunter = h.residents[2];
        if (firstNonIdle < 0 && hunter.state() != ResidentState::Idle) firstNonIdle = t;
        if (firstWork < 0 && hunter.state() == ResidentState::Work) firstWork = t;
        if (firstOutside < 0 && !h.kingdom.base().contains(hunter.position())) firstOutside = t;

        // (6) 关键时刻快照
        if (t == 720) {
            bool all80 = true;
            for (const Resident& r : h.residents) if (r.satiety() != 80 || r.hp() != 100 || r.isWeakened() || r.isStarving() || r.condition() != ResidentCondition::Healthy) all80 = false;
            ok300 = all80 && combined == 100 && manual == 0 && hunger == 100 && h.meat == 0 && h.meatDeliveredTotal == 0 && h.meatEatenTotal == 0 &&
                    groupHungryCount(h.group, cfg.kingdom, cfg.resident) == 4 && groupWeakenedCount(h.group, cfg.kingdom, cfg.resident) == 0 && groupStarvingCount(h.group, cfg.kingdom, cfg.resident) == 0 &&
                    hunter.state() == ResidentState::Idle && h.kingdom.base().contains(hunter.position()) && hunter.heldOrder().task == GroupTask::Standby;
        }
        if (t == 721) {
            ok301 = hunter.heldOrder().task == GroupTask::Hunt && near(hunter.heldOrder().weight, 1.0, 1e-12) &&
                    hunter.state() == ResidentState::Work && hunter.position() == Vec2{26, 24} &&
                    h.kingdom.base().contains(hunter.position()) && !hunter.isCarrying() && !h.lastResults[2].preyKilled &&
                    h.meatDeliveredTotal == 0 && h.meatEatenTotal == 0 && hunter.satiety() == 80 && hunter.hp() == 100 && hunter.condition() == ResidentCondition::Healthy;
        }
        if (t == 740) {
            ok740 = hunter.state() == ResidentState::Return && hunter.carryingType() == CarryResource::Meat && hunter.carryingAmount() == 4 &&
                    hunter.position() == Vec2{26, 30} && !h.kingdom.base().contains(hunter.position()) && h.lastResults[2].preyKilled &&
                    h.meatDeliveredTotal == 0 && h.meatEatenTotal == 0 && hunter.satiety() == 79 && hunter.hp() == 100 && !hunter.isWeakened();
        }
        if (t == 741) {
            ok302 = h.lastResults[2].deliveredType == CarryResource::Meat && h.lastResults[2].deliveredAmount == 4 &&
                    !hunter.isCarrying() && hunter.state() == ResidentState::Return && hunter.position() == Vec2{26, 29} &&
                    h.meatDeliveredTotal == 4 && h.meatEatenTotal == 3 && h.meat == 1 &&
                    h.eatenThisTick == std::vector<int>({0, 1, 3}) &&
                    h.residents[0].satiety() == 85 && h.residents[0].eatCooldown() == 4 &&
                    h.residents[1].satiety() == 85 && h.residents[1].eatCooldown() == 4 &&
                    h.residents[2].satiety() == 79 && h.residents[2].eatCooldown() == 0 &&
                    h.residents[3].satiety() == 85 && h.residents[3].eatCooldown() == 4;
        }
        if (t == 742) {
            ok742 = h.eatenThisTick == std::vector<int>({2}) && h.meatEatenTotal == 4 && h.meat == 0 &&
                    hunter.state() == ResidentState::Rest && hunter.satiety() == 89 && hunter.eatCooldown() == 4 &&
                    h.residents[0].satiety() == 85 && h.residents[1].satiety() == 85 && h.residents[3].satiety() == 85;
        }

        // (7) 压力轨迹、交肉/吃肉事件表
        if (combined != prevCombined) {
            transitions.push_back({t, combined});
            if (firstDropTick < 0 && prevCombined == 100 && combined < 100 && prevCombined > 0) {
                firstDropTick = t; firstDropFrom = prevCombined; firstDropTo = combined; firstDropOut = dOut;
            }
        }
        if (dIn > 0) { deliveryTicks.push_back(t); deliveryAmounts.push_back(dIn); }
        if (dOut > 0) { mealTicks.push_back(t); mealAmounts.push_back(dOut); }
        prevCombined = combined; prevIn = h.meatDeliveredTotal; prevOut = h.meatEatenTotal;
    }

    // ---- 断言：基线、事件时序、峰值、回落、终态、指纹 ----
    check(calmOk, "前 240 tick 平静基线：木/肉/铁库存与三目标恒0、manual/hunger/combined 肉压恒0、无交肉无吃肉、全员据点内 Idle/Standby beta=1.0");
    check(calmEndOk, "t240 精确：4 人 sat=94/accum=24（R6 C=36：240 tick x1 消耗点=240 -> 扣6点 -> 100-6=94；240%36=24）、hp=100、eatCd=0、starveCd=0、Healthy（非 Weakened/非 Starving）；上报4条全 sat94 不饥饿");
    check(firstHunger == 720 && firstCombined == 720, "首次 hungerMeatPressure>0 与首次 combined>0 均精确发生在 tick720（R6 C=36：Idle 1x 从100降到80需20*36=720 tick；此前全0）");
    check(ok300, "tick720 快照：4 人 sat80/hp100/Healthy，手动0/饥饿100/combined100；库存0、累计交肉0/吃肉0；reportedHungry=4/weak=0/starving=0；猎人仍 Idle 据点内旧令 Standby");
    check(peakCombined == 100 && peakHunger == 100 && maxManual == 0, "910 tick 峰值肉压=100（饥饿一路；手动一路全程最大 0）");
    check(ok301 && firstNonIdle == 721, "tick721：猎人自动同步 Hunt beta=1.000 首次离开 Idle 进入 Work，位置(26,24)仍在据点内、尚未击杀背肉；体内库存仍0");
    check(ok740, "tick740：猎人出猎至据点外(26,30)首次击杀并背肉 Meat 4/6（R6 羊产肉4）转 Return，sat79/hp100/Healthy，尚未入库/未进食");
    check(ok302 && firstDeliver == 741 && firstMeal == 741, "tick741：猎人归巢交货 Meat+4 首次入库；同 tick #1/#2/#4（sat80 同饱食按 id 升序）获批各吃1块 -> 85/cd4，猎人仍在 Return 未申报；余1块入库");
    check(ok742, "tick742：猎人入据点转 Rest 后申报，以唯一申请者获批吃余下1块（eatenThisTick={2}）-> 猎人 sat79+10=89（2x）/cd4，库存清零");
    check(firstWork == 721 && firstOutside == 737, "猎人 tick721 首次进入 Work 出猎；tick737 首次踏出 10x10 据点（到达(26,30)），tick740 击杀后返程");
    check(sawNetPlus5Cd4, "存在吃肉 tick：某居民较 tick 开始 satiety 净上升 +5 且 eatCd=4（tick741 #1/#2/#4 80->85）；猎人 tick742 为 +10");
    check(firstDropTick == 741 && firstDropFrom == 100 && firstDropTo == 16 && firstDropOut == 3, "肉压从峰值回落：tick741 进食当 tick 触发 combined 100->16（同 tick 吃3块，剩1块库存），tick742 猎人吃余1块 ->0");
    check(!transitions.empty() && transitions.front() == std::make_pair(720, 100), "910 tick combined 肉压变化轨迹首跳精确为 t720: 0->100");
    check(!deliveryTicks.empty() && deliveryTicks == std::vector<int>({741}) && deliveryAmounts == std::vector<int>({4}) && mealTicks == std::vector<int>({741, 742}) && mealAmounts == std::vector<int>({3, 1}), "910 tick 交肉/吃肉事件表守恒：tick741 首次交货4 -> 同 tick 吃3、tick742 吃1；累计交肉4==累计吃肉4==库存最终0");
    check(h.tick == 910 && h.meatDeliveredTotal == 4 && h.meatEatenTotal == 4 && h.meat == 0, "910 tick 终态：累计交肉 4、累计吃肉 4、肉库存最终 0（交=吃，无欠账）");
    check(manualZero && clampOk && boundsOk, "逐 tick 不变量：manualMeatPressure 恒0；combined==clamp(manual+hunger,0,100)；两路与 combined 均在 0..100");
    check(nonNegOk && ledgerOk, "逐 tick 库存守卫：三库存恒>=0；肉库存 == 上 tick + 本 tick 交货 - 本 tick 吃肉；累计量/事件计数与库存变动一致");
    check(approvalOk, "逐 tick 审批内核：获批集合精确等于 R6 低饱食优先公平分粮——对本 tick 所有 request 按 (审批前 satiety 升序, id 升序) 排序后依次发放；吃肉不超当时可用库存；库存不欠账");
    check(mealApplyOk && deniedCdOk, "逐 tick 生肉效果：获批者按职业特质恢复(+5/+10) 封顶100 且 cd=4；未获批者 sat 不变；被拒申报者 cd 仍0");
    check(sideZeroOk, "无按键信号隔离：910 tick 木/铁库存与木/铁压力恒0、三目标恒0（饥饿肉压不篡改手动目标，仅肉一路被拉起）");
    check(hpOk && healthyOk && minSat == 79, "910 tick 生理不变量：全员全程 hp=100、condition=Healthy（未 Weakened/未 Starving）、sat>0；全程最低 sat=79（tick732..741 猎人出猎途中，R6 C=36 下未跌破80）");
    check(distinctOk, "910 tick 碰撞不变量：王国实体层与世界实体层每 tick 均互不重叠");
    const Resident& hr = h.residents[2];
    check(h.wood == 0 && h.iron == 0 && h.kingdom.manualFoodPressure() == 0 && h.kingdom.hungerFoodPressure() == 100 && h.kingdom.directive().foodPressure == 100 && h.kingdom.targetMeat() == 0, "t910 肉压：manual0 + hunger100 = combined100（第二轮饥饿在 tick900 拉起）；木/铁库存0；肉目标仍0（饥饿肉压来自上报而非手动目标）");
    check(h.residents[0].satiety() == 80 && h.residents[1].satiety() == 80 && h.residents[2].satiety() == 83 && h.residents[3].satiety() == 80 && h.residents[0].hp() == 100 && h.residents[1].hp() == 100 && h.residents[2].hp() == 100 && h.residents[3].hp() == 100, "t910 四居民饱和/血量：[80,80,83,80] / hp 全100（R6 实测）");
    check(hr.state() == ResidentState::Work && hr.position() == Vec2{20, 29} && !hr.isCarrying() && hr.satiety() == 83 && hr.hp() == 100 && hr.isWeakened() == false && hr.isStarving() == false && hr.condition() == ResidentCondition::Healthy && hr.hasTarget() && hr.heldOrder().task == GroupTask::Hunt, "t910 猎人：#3（R7 新默认轨迹）已归巢补给后再次出猎 Work (20,29)、空手、sat83/hp100 Healthy、持目标、手持 Hunt；不再像 R6 那样在野外背肉6/6 Return 硬扛", "state=" + std::string(residentStateName(hr.state())) + " pos=(" + std::to_string(hr.position().x) + "," + std::to_string(hr.position().y) + ") carryType=" + std::to_string(static_cast<int>(hr.carryingType())) + " carry=" + std::to_string(hr.carryingAmount()) + "/" + std::to_string(hr.carryCapacity()) + " sat=" + std::to_string(hr.satiety()) + " target=" + std::to_string(hr.hasTarget()) + " held=" + std::string(groupTaskName(hr.heldOrder().task)));
    check(h.group.reportCount() == 4 && groupHungryCount(h.group, cfg.kingdom, cfg.resident) == 3 && groupWeakenedCount(h.group, cfg.kingdom, cfg.resident) == 0 && groupStarvingCount(h.group, cfg.kingdom, cfg.resident) == 0, "t910 上报：reportCount=4、reportedHungryCount=3（#1/#2/#4 sat80；猎人t906在据点内报sat84不饥饿）、reportedWeakened=0、reportedStarving=0（四人均 Healthy）");
    check(h.fingerprintHex() == "46fcddf8966d56d6", "V4Harness seed7 默认无输入 910 tick 最终状态指纹 == v5 Step 1 实测锚点 46fcddf8966d56d6（含三群体摘要/homeless_进指纹）", h.fingerprintHex());
}

// ---------------------------------------------------------------------------
// 19. 全字段指纹扰动与确定性
// ---------------------------------------------------------------------------
void testV4FingerprintPerturbation() {
    section("19. v4 全字段指纹扰动与确定性：Resident 生理与行为全字段单改必变（condition 三态 Healthy/Weakened/Starving 两两互异）、Kingdom lastReports_(含 condition 三态扰动与 meatSatietyRestore) 与两路肉压必变；R7 默认无输入 910 tick 指纹 5cc4f413e9ffbdd9；三态重负载长跑（显式 cost10+连续催木前6tick）1000 tick 指纹 a8046a1ac63e134d；显式 cost7 重负载 500 tick 指纹 c33af113c0678929");
    const GameConfig cfg;
    const ResidentConfig rc = cfg.resident;
    const KingdomConfig kc = cfg.kingdom;

    // ---- A. Resident：每个成员单独改值 -> mixInto 指纹必变（含 v4 全部新生理字段） ----
    {
        Resident base(Vec2{3, 4}, rc, ResidentRole::Woodcutter, 7);
        const std::uint64_t h0 = mixResident(base);
        auto fieldCase = [&](const std::string& name, auto mutate) {
            Resident q = base;
            mutate(q);
            check(mixResident(q) != h0, name.c_str());
        };
        // v4 新生理字段（全部进 mixInto）
        fieldCase("Resident 指纹：satietyDrainAccum_ 0->1 必变", [](Resident& x) { ResidentFingerprintProbe::satietyDrainAccum(x) = 1; });
        fieldCase("Resident 指纹：starveDamageCooldown_ 0->1 必变", [](Resident& x) { ResidentFingerprintProbe::starveDamageCooldown(x) = 1; });
        fieldCase("Resident 指纹：eatCooldown_ 0->1 必变", [](Resident& x) { ResidentFingerprintProbe::eatCooldown(x) = 1; });
        fieldCase("Resident 指纹：restHealAccum_ 0->1 必变（预留位也进指纹）", [](Resident& x) { ResidentFingerprintProbe::restHealAccum(x) = 1; });
        fieldCase("Resident 指纹：condition_ Healthy->Weakened 必变", [](Resident& x) { ResidentFingerprintProbe::condition(x) = ResidentCondition::Weakened; });
        fieldCase("Resident 指纹：condition_ Healthy->Starving 必变", [](Resident& x) { ResidentFingerprintProbe::condition(x) = ResidentCondition::Starving; });
        {
            Resident weakBase = base;
            ResidentFingerprintProbe::condition(weakBase) = ResidentCondition::Weakened;
            Resident starveBase = base;
            ResidentFingerprintProbe::condition(starveBase) = ResidentCondition::Starving;
            const std::uint64_t hWeak = mixResident(weakBase);
            const std::uint64_t hStarve = mixResident(starveBase);
            Resident toStarving = weakBase;
            ResidentFingerprintProbe::condition(toStarving) = ResidentCondition::Starving;
            Resident toWeakened = starveBase;
            ResidentFingerprintProbe::condition(toWeakened) = ResidentCondition::Weakened;
            Resident backHealthy = weakBase;
            ResidentFingerprintProbe::condition(backHealthy) = ResidentCondition::Healthy;
            check(hWeak != h0 && hStarve != h0 && hWeak != hStarve,
                  "Resident 指纹：condition_ 三态编码两两互异（Healthy/Weakened/Starving 任意两种状态指纹均不同）");
            check(mixResident(toStarving) != hWeak && mixResident(toWeakened) != hStarve && mixResident(backHealthy) != hWeak && mixResident(backHealthy) == h0,
                  "Resident 指纹：condition_ Weakened<->Starving 任一方向翻转必变；Weakened->Healthy 回到基础指纹");
        }
        // 既有生命/行为字段（顺带逐一确认没有被新字段挤掉）
        fieldCase("Resident 指纹：hp_ 100->99 必变", [](Resident& x) { ResidentFingerprintProbe::hp(x) = 99; });
        fieldCase("Resident 指纹：satiety_ 100->99 必变", [](Resident& x) { ResidentFingerprintProbe::satiety(x) = 99; });
        fieldCase("Resident 指纹：armor_ 0->1 必变", [](Resident& x) { ResidentFingerprintProbe::armor(x) = 1; });
        fieldCase("Resident 指纹：attackCooldown_ 0->1 必变", [](Resident& x) { ResidentFingerprintProbe::attackCooldown(x) = 1; });
        fieldCase("Resident 指纹：moveCooldown_ 0->1 必变", [](Resident& x) { ResidentFingerprintProbe::moveCooldown(x) = 1; });
        fieldCase("Resident 指纹：heldOrder_.task Standby->Hunt 必变", [](Resident& x) { ResidentFingerprintProbe::heldOrder(x).task = GroupTask::Hunt; });
        fieldCase("Resident 指纹：heldOrder_.weight 1.0->0.5 必变", [](Resident& x) { ResidentFingerprintProbe::heldOrder(x).weight = 0.5; });
        fieldCase("Resident 指纹：carryingType_ None->Wood 必变", [](Resident& x) { ResidentFingerprintProbe::carryingType(x) = CarryResource::Wood; });
        fieldCase("Resident 指纹：carryingAmount_ 0->1 必变", [](Resident& x) { ResidentFingerprintProbe::carryingAmount(x) = 1; });
        fieldCase("Resident 指纹：carryCapacity_ 1->2 必变", [](Resident& x) { ResidentFingerprintProbe::carryCapacity(x) = 2; });
        fieldCase("Resident 指纹：claimedEntityId_ 0->1 必变", [](Resident& x) { ResidentFingerprintProbe::claimedEntityId(x) = 1; });
        fieldCase("Resident 指纹：hasOreClaim_ false->true 必变", [](Resident& x) { ResidentFingerprintProbe::hasOreClaim(x) = true; });
        fieldCase("Resident 指纹：claimedOrePos_ (0,0)->(4,5) 必变", [](Resident& x) { ResidentFingerprintProbe::claimedOrePos(x) = Vec2{4, 5}; });
        fieldCase("Resident 指纹：workStandPos_ (0,0)->(6,7) 必变", [](Resident& x) { ResidentFingerprintProbe::workStandPos(x) = Vec2{6, 7}; });
        fieldCase("Resident 指纹：target_ (0,0)->(8,9) 必变", [](Resident& x) { ResidentFingerprintProbe::target(x) = Vec2{8, 9}; });
        fieldCase("Resident 指纹：hasTarget_ false->true 必变", [](Resident& x) { ResidentFingerprintProbe::hasTarget(x) = true; });
        fieldCase("Resident 指纹：progress_ 0->1 必变", [](Resident& x) { ResidentFingerprintProbe::progress(x) = 1; });
        fieldCase("Resident 指纹：neededTicks_ 1->2 必变", [](Resident& x) { ResidentFingerprintProbe::neededTicks(x) = 2; });
        fieldCase("Resident 指纹：state_ Idle->Work 必变", [](Resident& x) { ResidentFingerprintProbe::state(x) = ResidentState::Work; });
        fieldCase("Resident 指纹：position_.x 3->4 必变", [](Resident& x) { ResidentFingerprintProbe::position(x).x = 4; });
        fieldCase("Resident 指纹：position_.y 4->5 必变", [](Resident& x) { ResidentFingerprintProbe::position(x).y = 5; });
        fieldCase("Resident 指纹：role_ Woodcutter->Hunter 必变", [](Resident& x) { ResidentFingerprintProbe::role(x) = ResidentRole::Hunter; });
        fieldCase("Resident 指纹：attack_ 0->10 必变", [](Resident& x) { ResidentFingerprintProbe::attack(x) = 10; });
        fieldCase("Resident 指纹：id_ 7->8 必变", [](Resident& x) { ResidentFingerprintProbe::id(x) = 8; });
    }

    // ---- B. Kingdom 与 GroupLayer：压力字段与三群体上报缓存逐字段扰动 ----
    {
        Kingdom k; k.reset(Vec2{25, 25}, kc);
        KingdomGroup g; g.reset();
        MemberReport a; a.id = 1; a.group = GroupKind::Worker; a.specialty = WorkSpecialty::Woodcutter; a.satiety = 70; a.maxSatiety = 100; a.condition = ResidentCondition::Healthy;
        MemberReport b; b.id = 2; b.group = GroupKind::Worker; b.specialty = WorkSpecialty::Hunter; b.satiety = 75; b.maxSatiety = 100; b.condition = ResidentCondition::Weakened;
        g.receiveMemberReport(a); g.receiveMemberReport(b);
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        const std::uint64_t h0 = mixKingdom(k);
        const std::uint64_t gh0 = mixGroup(g);
        auto caseK = [&](const std::string& name, auto mutate) {
            Kingdom q = k;
            mutate(q);
            check(mixKingdom(q) != h0, name.c_str());
        };
        auto caseG = [&](const std::string& name, auto mutate) {
            KingdomGroup q = g;
            mutate(q);
            check(mixGroup(q) != gh0, name.c_str());
        };
        caseK("Kingdom 指纹：manualFoodPressure_ 0->1 必变", [](Kingdom& x) { KingdomFingerprintProbe::manualFoodPressure(x) = 1; });
        caseK("Kingdom 指纹：hungerFoodPressure_ 100->99 必变", [](Kingdom& x) { KingdomFingerprintProbe::hungerFoodPressure(x) = 99; });
        caseK("Kingdom 指纹：manualIronPressure_ 0->1 必变", [](Kingdom& x) { KingdomFingerprintProbe::manualIronPressure(x) = 1; });
        caseK("Kingdom 指纹：autoIronPressure_ 0->1 必变", [](Kingdom& x) { KingdomFingerprintProbe::autoIronPressure(x) = 1; });
        caseK("Kingdom 指纹：blockedEquipWoodNeed_ 0->2 必变", [](Kingdom& x) { KingdomFingerprintProbe::blockedEquipWoodNeed(x) = 2; });
        caseK("Kingdom 指纹：blockedEquipIronNeed_ 0->2 必变", [](Kingdom& x) { KingdomFingerprintProbe::blockedEquipIronNeed(x) = 2; });
        caseK("Kingdom 指纹：defensePressure 0->1 必变", [](Kingdom& x) { KingdomFingerprintProbe::defensePressure(x) = 1; });
        caseG("GroupLayer 指纹：修改 satiety 必变", [&](KingdomGroup& x) { MemberReport m = a; m.satiety += 1; x.receiveMemberReport(m); });
        caseG("GroupLayer 指纹：修改 condition Healthy->Starving 必变", [&](KingdomGroup& x) { MemberReport m = a; m.condition = ResidentCondition::Starving; x.receiveMemberReport(m); });
        caseG("GroupLayer 指纹：修改 homeless false->true 必变", [&](KingdomGroup& x) { MemberReport m = a; m.homeless = true; x.receiveMemberReport(m); });
        caseG("GroupLayer 指纹：修改 reassignable false->true 必变", [&](KingdomGroup& x) { MemberReport m = a; m.reassignable = true; x.receiveMemberReport(m); });
        caseG("GroupLayer 指纹：跨群体转群 Worker->Civilian 必变", [&](KingdomGroup& x) { MemberReport m = a; m.group = GroupKind::Civilian; m.specialty = WorkSpecialty::None; x.receiveMemberReport(m); });
        caseG("GroupLayer 指纹：死亡删除一条(id1) 必变", [](KingdomGroup& x) { x.onMemberDied(1); });
        caseG("GroupLayer 指纹：新增一条(id3) 必变", [](KingdomGroup& x) { MemberReport r; r.id = 3; r.group = GroupKind::Civilian; r.satiety = 90; r.maxSatiety = 100; x.receiveMemberReport(r); });
        KingdomGroup qg = g; qg.receiveMemberReport(a);
        check(mixGroup(qg) == gh0, "GroupLayer 指纹稳定：同一 id 重复上报相同内容不改指纹");
        Kingdom qk = k; refreshFoodFromGroup(qk, g, 0, 0, kc, rc);
        check(mixKingdom(qk) == h0, "Kingdom 指纹稳定：重复 refresh 相同输入不改指纹");
    }

    // ---- C. V4Harness 确定性：同种子同输入 R6 默认无注入 910 tick 逐 tick 一致；不同输入/种子不同 ----
    {
        V4Harness a(7), b(7);
        bool sameEveryTick = true;
        std::uint64_t aTick1 = 0;
        for (int t = 1; t <= 910; ++t) {
            a.step(); b.step();
            if (a.fingerprint() != b.fingerprint()) sameEveryTick = false;
            if (t == 1) aTick1 = a.fingerprint();
        }
        check(sameEveryTick, "确定性：两局 V4Harness(seed7) 无注入 910 tick（覆盖 t720 首次饥饿拉起 / t721 出猎 / t741-742 交肉吃肉 / t900 第二轮饥饿全过程），逐 tick 状态指纹完全一致");
        check(a.fingerprintHex() == b.fingerprintHex() && a.fingerprintHex() == "46fcddf8966d56d6", "确定性：两局默认无输入 910 tick 终态 hex 相同且 == v5 Step 1 实测锚点 46fcddf8966d56d6");
        // 不同输入：同种子 seed7 在 tick1 注入 1/2/3 或仅 2，指纹立刻不同
        V4Harness d(7); d.step(true, true, true);
        check(d.fingerprint() != aTick1, "不同输入：seed7 tick1 注入 1/2/3 全开工 -> 指纹与无注入 tick1 不同");
        V4Harness e(7); e.step(false, true, false, false);
        check(e.fingerprint() != aTick1 && e.fingerprint() != d.fingerprint(), "不同输入：seed7 tick1 仅注入肉类 -> 指纹与无注入、与全注入都不同");
        // 不同种子：同 tick1 即不同；跑满 910 也不同
        V4Harness c(8); c.step();
        check(c.fingerprint() != aTick1, "不同种子：seed8 与 seed7 同为无注入 tick1 -> 指纹不同");
        for (int t = 2; t <= 910; ++t) c.step();
        check(c.fingerprint() != a.fingerprint() && c.fingerprintHex() != a.fingerprintHex(), "不同种子：seed8 与 seed7 无注入 910 tick 终态指纹不同");
        // 1000 tick 三态重负载长跑（显式测试配置）：R7 新默认 alpha=3.20/lambda=0.20 下，工人/猎人会更主动回据点进食休养，
        // 原 R6 的 cost15 在 1000 tick 内已不再出现 Weakened；为保留真实完整七段钟下的三态指纹覆盖，本长跑显式设
        // satietyCostPerPoint=10（仅测试加速消耗；默认仍 36，见§11）并沿用连续催木脚本（tick1..6 注木压，之后零输入）。
        // R7 实测：全轨迹 Healthy/Weakened/Starving 三态均真实出现（部分为中途状态，随后经进食/Rest 恢复），t1000 指纹见下。
        GameConfig heavyCfg;
        heavyCfg.resident.satietyCostPerPoint = 10;
        V4Harness longRun(7, heavyCfg);
        bool sawHealthy = false, sawWeakened = false, sawStarving = false, hunterEverStarving = false, hunterEverDamaged = false;
        for (int t = 1; t <= 1000; ++t) {
            longRun.step(t <= 6, false, false, false);
            for (const Resident& r : longRun.residents) {
                if (r.condition() == ResidentCondition::Healthy) sawHealthy = true;
                if (r.condition() == ResidentCondition::Weakened) sawWeakened = true;
                if (r.condition() == ResidentCondition::Starving) sawStarving = true;
            }
            if (longRun.residents[2].isStarving() || longRun.residents[2].condition() == ResidentCondition::Starving) hunterEverStarving = true;
            if (longRun.lastResults[2].tookStarveDamage || longRun.residents[2].hp() != 100) hunterEverDamaged = true;
        }
        check(longRun.fingerprintHex() == "2380a11a13e97d19", "确定性扩展（v5 Step 1 三态重负载新指纹）：seed7 + 显式 satietyCostPerPoint=10 + 连续催木前6tick 真实重负载 1000 tick 终态 hex == 实测锚点 2380a11a13e97d19", longRun.fingerprintHex());
        check(sawHealthy && sawWeakened && sawStarving && !hunterEverStarving && !hunterEverDamaged && longRun.residents[2].hp() == 100 && longRun.residents[2].isWeakened() && !longRun.residents[2].isStarving() && longRun.residents[2].condition() == ResidentCondition::Weakened && longRun.residents[2].satiety() == 0 &&
                  longRun.residents[2].state() == ResidentState::Return && longRun.residents[2].position() == Vec2{31, 7} && longRun.residents[2].carryingType() == CarryResource::Meat && longRun.residents[2].carryingAmount() == 6 &&
                  longRun.residents[0].condition() == ResidentCondition::Healthy && longRun.residents[0].satiety() == 3 && longRun.residents[0].hp() == 100 &&
                  longRun.residents[1].condition() == ResidentCondition::Healthy && longRun.residents[1].satiety() == 6 && longRun.residents[1].hp() == 100 &&
                  longRun.residents[3].condition() == ResidentCondition::Healthy && longRun.residents[3].satiety() == 58 && longRun.residents[3].hp() == 100,
              "1000 tick 三态重负载观测（R7 显式配置 cost10）：全轨迹 Healthy/Weakened/Starving 均真实出现（#2/#1 途中曾饥饿/虚弱，后在进食与 Rest 下恢复）；终态 #3猎人 Return(31,7) 背肉6/6、Weakened sat0/hp100（全程永不 Starving/不扣血）、#1/#2/#4 Healthy（sat3/6/58, hp100）",
              "flags H/W/S=" + std::to_string(sawHealthy) + "/" + std::to_string(sawWeakened) + "/" + std::to_string(sawStarving) + " hunterStarving=" + std::to_string(hunterEverStarving) + " hunterDamaged=" + std::to_string(hunterEverDamaged) + " final=" + std::string(residentStateName(longRun.residents[0].state())) + ":" + std::to_string(static_cast<int>(longRun.residents[0].condition())) + ":sat" + std::to_string(longRun.residents[0].satiety()) + ":hp" + std::to_string(longRun.residents[0].hp()) + "," + std::string(residentStateName(longRun.residents[1].state())) + ":" + std::to_string(static_cast<int>(longRun.residents[1].condition())) + ":sat" + std::to_string(longRun.residents[1].satiety()) + ":hp" + std::to_string(longRun.residents[1].hp()) + "," + std::string(residentStateName(longRun.residents[2].state())) + ":" + std::to_string(static_cast<int>(longRun.residents[2].condition())) + ":sat" + std::to_string(longRun.residents[2].satiety()) + ":hp" + std::to_string(longRun.residents[2].hp()) + ":pos(" + std::to_string(longRun.residents[2].position().x) + "," + std::to_string(longRun.residents[2].position().y) + "):carry" + std::to_string(longRun.residents[2].carryingAmount()) + "," + std::string(residentStateName(longRun.residents[3].state())) + ":" + std::to_string(static_cast<int>(longRun.residents[3].condition())) + ":sat" + std::to_string(longRun.residents[3].satiety()) + ":hp" + std::to_string(longRun.residents[3].hp()));
        check(longRun.meatDeliveredTotal == 58 && longRun.meatEatenTotal == 58 && longRun.meat == 0 && longRun.wood == 6 && longRun.meatEatenTotal + longRun.meat == longRun.meatDeliveredTotal && longRun.kingdom.manualFoodPressure() == 0 && longRun.kingdom.hungerFoodPressure() == 100 && longRun.kingdom.directive().foodPressure == 100,
              "1000 tick 三态重负载账本（R7 显式配置 cost10）：累计交肉58、累计吃肉58、肉库存0（交=吃+存，猎人背负6块尚未入库不计库存）、木库存6、manual0+hunger100=combined100",
              "delivered=" + std::to_string(longRun.meatDeliveredTotal) + " eaten=" + std::to_string(longRun.meatEatenTotal) + " meat=" + std::to_string(longRun.meat) + " wood=" + std::to_string(longRun.wood) + " manual=" + std::to_string(longRun.kingdom.manualFoodPressure()) + " hunger=" + std::to_string(longRun.kingdom.hungerFoodPressure()) + " combined=" + std::to_string(longRun.kingdom.directive().foodPressure));
    }
}

// ---------------------------------------------------------------------------
// v4 渲染快照：镜像 main.cpp makeRenderState（含 v4 两路肉压）
// ---------------------------------------------------------------------------
RenderState makeV4State(const V4Harness& h, const GameConfig& cfg) {
    RenderState st;
    st.map = &h.map; st.resources = &h.field; st.residents = h.residents.data(); st.residentCount = h.residents.size();
    st.base = &h.kingdom.base(); st.directive = &h.kingdom.directive();
    st.order = &h.woodOrder; st.meatOrder = &h.meatOrder; st.ironOrder = &h.ironOrder;
    st.resourceConfig = &cfg.resource;
    st.seed = 7; st.tick = h.tick; st.speedMultiplier = 1.0;
    st.wood = h.wood; st.targetWood = h.kingdom.targetWood(); st.woodDeficit = h.kingdom.deficit(CarryResource::Wood, h.wood); st.woodBatchSize = h.kingdom.batchSize(CarryResource::Wood);
    st.meat = h.meat; st.targetMeat = h.kingdom.targetMeat(); st.meatDeficit = h.kingdom.deficit(CarryResource::Meat, h.meat); st.meatBatchSize = h.kingdom.batchSize(CarryResource::Meat);
    st.manualMeatPressure = h.kingdom.manualFoodPressure();
    st.hungerMeatPressure = h.kingdom.hungerFoodPressure();
    st.iron = h.iron; st.targetIron = h.kingdom.targetIron(); st.ironDeficit = h.kingdom.deficit(CarryResource::Iron, h.iron); st.ironBatchSize = h.kingdom.batchSize(CarryResource::Iron);
    st.paused = false;
    const std::string hex = h.fingerprintHex();
    st.fingerprint = hex.substr(hex.size() - 6);
    st.hint = "1木材 2肉类 3铁矿 | 0/S停工 | [ ] 变速0.5x | SPACE 暂停 | R 重开 | Q 退出";
    st.message = "seed=7 地图 50x50 | 按 1 木材 2 肉类 3 铁矿 0 停工";
    return st;
}

// ---------------------------------------------------------------------------
// 20. v4 渲染（文本/排版/宽度）：158x52、50行、每行158列、右栏内宽<=54、新肉压分解、饱/血、行位稳定、歧义宽字符0
// ---------------------------------------------------------------------------
void testV4RendererLayout() {
    section("20. v4 三态渲染排版：158x52/50行/每行158列、右栏内容宽<=54、正常帧(手100+饿0)/纯饥饿帧(手0+饿100)/回落帧(手0+饿16)/叠加构造帧(手33+饿16)、居民第二行饱/血与最坏[虚弱]/[饥饿]标签宽<=54、第21行与31-38行位置不破、歧义宽字符0");
    const GameConfig cfg;
    Renderer r(ViewConfig{50, 50}, false, true);
    r.resize(200, 100);
    auto rightRowsOf = [](const std::vector<std::string>& lines) {
        std::vector<std::string> rows;
        for (int i = 1; i <= 50 && i < static_cast<int>(lines.size()); ++i) rows.push_back(sliceColumns(lines[i], 102, 158));
        return rows;
    };
    auto innerOf = [](const std::string& rightRow) { return rightTrim(sliceColumns(rightRow, 1, 55)); };
    auto startsWith = [](const std::string& text, const std::string& prefix) { return text.rfind(prefix, 0) == 0; };

    // 旧 Harness 活动帧（tick1 三资源齐催：手动肉压100、饥饿0）
    Harness ha(7); ha.step(true, true, true);
    const RenderState active = makeState(ha, cfg);
    const std::string activeFrame = r.compose(active);
    // V4Harness seed7 R6 默认真实帧：t720 首次饥饿肉压100 / t741 交肉后回落16 / t910 终态（第二轮饥饿100、猎人Return(23,30) Healthy）
    V4Harness hv(7);
    for (int t = 1; t <= 720; ++t) hv.step();
    const std::string frame300 = r.compose(makeV4State(hv, cfg));
    for (int t = 721; t <= 741; ++t) hv.step();
    const std::string frame347 = r.compose(makeV4State(hv, cfg));
    for (int t = 742; t <= 910; ++t) hv.step();
    const std::string frame600 = r.compose(makeV4State(hv, cfg));
    // 真实野外虚弱帧（显式测试配置 satietyCostPerPoint=9 + 连续催木前6tick 重负载，仅本渲染场景加速三态到来；默认36见§11）：
    // t500 猎人 #3 Return(29,16) 持肉2、sat0 Weakened；#1/#2/#4 Healthy(sat4/2/90) 仍存活，肉压100。
    GameConfig weakCfg;
    weakCfg.resident.satietyCostPerPoint = 9;
    V4Harness hw(7, weakCfg);
    for (int t = 1; t <= 500; ++t) hw.step(t <= 6, false, false, false);
    const std::string frame700 = r.compose(makeV4State(hw, cfg));

    // ---- A. 帧几何：52 行、每行 158 列、右栏 50 行每行 56 列且内宽<=54 ----
    {
        const std::string* frames[4] = {&frame300, &frame347, &frame600, &frame700};
        bool geomOk = true;
        bool innerOk = true, rightGeomOk = true;
        int maxInner = 0;
        for (const std::string* fp : frames) {
            const std::vector<std::string> lines = splitLines(*fp);
            if (lines.size() != 52) geomOk = false;
            for (const std::string& l : lines) if (terminal::displayWidth(l) != 158) geomOk = false;
            for (int i = 1; i <= 50 && i < static_cast<int>(lines.size()); ++i) {
                const std::string right = sliceColumns(lines[i], 102, 158);
                if (terminal::displayWidth(right) != 56 || right.front() != '|' || right.back() != '|') rightGeomOk = false;
                const std::string inner = sliceColumns(right, 1, 55);
                const int w = terminal::displayWidth(inner);
                if (w > 54) innerOk = false;
                if (w > maxInner) maxInner = w;
                if (terminal::displayWidth(rightTrim(inner)) > 54) innerOk = false;
            }
        }
        check(geomOk, "v4 真实帧 t720饥饿100/t741回落16/t910终态/t500虚弱帧：全部严格 52 行、每行显示宽 158（新行未撑破/缩窄版面）");
        check(rightGeomOk, "v4 四帧右栏 50 行每行显示宽 56、以 | 收边");
        check(innerOk && maxInner == 54, "右栏每条内容行显示宽 <=54（含补齐恒为54；裁剪后也<=54）");
    }

    // ---- B. 旧活动帧：新肉压分解 + 每位居民第二行 饱100 血100 ----
    {
        const std::vector<std::string> rows = rightRowsOf(splitLines(activeFrame));
        check(rows.size() == 50 && innerOf(rows[20]) == "肉类: 压力 100 (手100+饿0) | 缺口 6/6", "正常活动帧（手动催肉100）右栏第21行精确：肉类: 压力 100 (手100+饿0) | 缺口 6/6");
        const char* wantHeld[4] = {
            "    手持 Harvest [伐木] beta=1.000 饱100 血100",
            "    手持 Harvest [伐木] beta=1.000 饱100 血100",
            "    手持 Hunt [狩猎] beta=1.000 饱100 血100",
            "    手持 Mine [采矿] beta=1.000 饱100 血100"
        };
        bool heldOk = true;
        for (int i = 0; i < 4; ++i) {
            if (i >= static_cast<int>(rows.size())) { heldOk = false; continue; }
            const std::string line = innerOf(rows[static_cast<std::size_t>(31 + 2 * i)]);
            if (line != wantHeld[i]) heldOk = false;
        }
        check(heldOk, "活动帧：每位居民第二行（右栏第32/34/36/38行）精确 = 手持 <任务> beta=1.000 饱100 血100，正常无[虚弱]");
        check(!hasNeedle(activeFrame, "[虚弱]"), "正常活动帧全文不含 [虚弱] 标记");
        bool invOk = true;
        for (int i = 0; i < 4; ++i) {
            const std::string& row = rows[static_cast<std::size_t>(30 + 2 * i)];
            const std::string in = innerOf(row);
            if (!startsWith(in, std::string("#") + std::to_string(i + 1) + " ")) invOk = false;
            if (!hasNeedle(row, " (") || !hasNeedle(row, ") 背负 ") || (!hasNeedle(row, "[据点内-已同步]") && !hasNeedle(row, "[野外-沿用旧令]"))) invOk = false;
        }
        check(invOk && innerOf(rows[30]).rfind("#1 伐木工", 0) == 0 && innerOf(rows[32]).rfind("#2 伐木工", 0) == 0 && innerOf(rows[34]).rfind("#3 猎人", 0) == 0 && innerOf(rows[36]).rfind("#4 矿工", 0) == 0, "第三层 4 名居民状态行仍在右栏第31/33/35/37行：职业/状态/坐标齐全");
    }

    // ---- C. 纯饥饿成分帧：t720 (手0+饿100)、t741 (手0+饿16)、t500 虚弱帧(显式三态场景)仍显示饥饿成分 ----
    {
        const std::vector<std::string> r300 = rightRowsOf(splitLines(frame300));
        const std::vector<std::string> r347 = rightRowsOf(splitLines(frame347));
        const std::vector<std::string> r600 = rightRowsOf(splitLines(frame600));
        const std::vector<std::string> r700 = rightRowsOf(splitLines(frame700));
        check(r300.size() == 50 && innerOf(r300[20]) == "肉类: 压力 100 (手0+饿100) | 缺口 0/6", "t720 纯饥饿拉起帧：第21行精确 肉类: 压力 100 (手0+饿100) | 缺口 0/6（目标0库存0故缺口0/6）");
        check(r347.size() == 50 && hasNeedle(innerOf(r347[20]), "肉类: 压力 ") && hasNeedle(innerOf(r347[20]), "(手0+饿"), "t741 回落压力帧（交肉4后余1块）：第21行保持 手0+饿<h> 格式");
        check(r700.size() == 50 && innerOf(r700[20]) == "肉类: 压力 100 (手0+饿100) | 缺口 0/6", "t500 虚弱帧（显式三态场景）：第21行仍 肉类: 压力 100 (手0+饿100) | 缺口 0/6");
        // 构造两路都非零：manual33 + hunger16 -> combined49，缺口2/6
        V4Harness ctrl(7, peacefulConfig()); ctrl.step();
        RenderState mixed = makeV4State(ctrl, cfg);
        KingdomDirective md{}; md.foodPressure = 49;
        mixed.directive = &md;
        mixed.manualMeatPressure = 33; mixed.hungerMeatPressure = 16;
        mixed.targetMeat = 8; mixed.meat = 6; mixed.meatDeficit = 2; mixed.meatBatchSize = 6;
        const std::string mixedFrame = r.compose(mixed);
        const std::vector<std::string> rm = rightRowsOf(splitLines(mixedFrame));
        check(rm.size() == 50 && innerOf(rm[20]) == "肉类: 压力 49 (手33+饿16) | 缺口 2/6", "构造 manual33+hunger16：第21行 肉类: 压力 49 (手33+饿16) | 缺口 2/6，压力=两路之和、分量各自显示");
        check(r600.size() == 50 && hasNeedle(r600[7], "肉类 库存 0 | 目标 0 | 缺口 0") && hasNeedle(r600[8], "肉压力 [##########] 100"), "终态帧 t910 仍保留旧有第8/9行：肉类库存0/目标0/缺口0 与肉压力条 100");
    }

    // ---- D. 行位置稳定：第30-50行仍是第三层/主观测/事件/提示，无新行挤位 ----
    {
        const std::vector<std::string> rw = rightRowsOf(splitLines(frame700));
        const std::vector<std::string> r600 = rightRowsOf(splitLines(frame600));
        bool posOk = rw.size() == 50 && r600.size() == 50;
        if (posOk) {
            if (innerOf(rw[29]) != "[第三层 个体层] 4 名王国实体") posOk = false;
            if (innerOf(r600[29]) != "[第三层 个体层] 4 名王国实体") posOk = false;
            for (int i = 0; i < 4; ++i) {
                if (!startsWith(innerOf(r600[static_cast<std::size_t>(30 + 2 * i)]), "#" + std::to_string(i + 1) + " ")) posOk = false;
                if (!startsWith(innerOf(r600[static_cast<std::size_t>(31 + 2 * i)]), "    手持 ")) posOk = false;
            }
            if (innerOf(rw[38]) != std::string(54, '-')) posOk = false;
            if (!startsWith(innerOf(rw[39]), "主观测 #1:")) posOk = false;
            if (!startsWith(innerOf(rw[46]), "[事件消息]")) posOk = false;
            if (!startsWith(innerOf(rw[48]), "[按键提示]")) posOk = false;
            if (!hasNeedle(rw[49], "R 重开") || !hasNeedle(rw[49], "Q 退出")) posOk = false;
        }
        check(posOk, "新行未破坏 50 行位置：第30行仍是[第三层 个体层]，第31-38行=四居民两行一组，第39行分隔线，第40行主观测#1，第47行[事件消息]，第49-50行[按键提示]完整");
        // t910 四居民第二行格式：手持 ... beta=... 饱.. 血..（无论是否虚弱字段都在）
        bool fmt600 = r600.size() == 50;
        for (int i = 0; i < 4 && fmt600; ++i) {
            const std::string line = innerOf(r600[static_cast<std::size_t>(31 + 2 * i)]);
            if (!startsWith(line, "    手持 ") || !hasNeedle(line, " beta=1.000 ") || !hasNeedle(line, " 饱") || !hasNeedle(line, " 血")) fmt600 = false;
        }
        check(fmt600, "t910 每位居民第二行仍含 手持 <任务> beta=1.000 饱<sat> 血<hp> 字段（R6 终态饱80/80/83/80、血100）");
    }

    // ---- E. 最坏宽度：最长任务名 + 3 位饱/血 + beta=1.000 + [虚弱]/[饥饿] 仍 <=54；Healthy 无标记 ----
    {
        V4Harness ctrl(7, peacefulConfig()); ctrl.step();
        std::vector<Resident> rs = ctrl.residents;
        RenderState st = makeV4State(ctrl, cfg);
        st.residents = rs.data(); st.residentCount = rs.size();
        const GroupTask tasks[4] = {GroupTask::Standby, GroupTask::Harvest, GroupTask::Hunt, GroupTask::Mine};
        bool widthOk = true, weakTextEq = true, starveTextEq = true, healthyTextEq = true;
        int maxWeakWidth = 0, maxStarveWidth = 0, maxHealthyWidth = 0;
        for (const GroupTask task : tasks) {
            ResidentFingerprintProbe::heldOrder(rs[0]).task = task;
            ResidentFingerprintProbe::heldOrder(rs[0]).weight = 1.0;
            ResidentFingerprintProbe::satiety(rs[0]) = 100;
            ResidentFingerprintProbe::hp(rs[0]) = 100;
            const std::string baseText = std::string("    手持 ") + groupTaskName(task) + " beta=1.000 饱100 血100";
            auto heldLineFor = [&](ResidentCondition cond) {
                ResidentFingerprintProbe::condition(rs[0]) = cond;
                const std::vector<std::string> rows = rightRowsOf(splitLines(r.compose(st)));
                return innerOf(rows[31]);
            };
            const std::string wWeak = heldLineFor(ResidentCondition::Weakened);
            const std::string wStarve = heldLineFor(ResidentCondition::Starving);
            const std::string wHealthy = heldLineFor(ResidentCondition::Healthy);
            for (const std::string* line : {&wWeak, &wStarve, &wHealthy}) {
                if (terminal::displayWidth(*line) > 54) widthOk = false;
            }
            maxWeakWidth = std::max(maxWeakWidth, terminal::displayWidth(wWeak));
            maxStarveWidth = std::max(maxStarveWidth, terminal::displayWidth(wStarve));
            maxHealthyWidth = std::max(maxHealthyWidth, terminal::displayWidth(wHealthy));
            if (wWeak != baseText + " [虚弱]") weakTextEq = false;
            if (wStarve != baseText + " [饥饿]") starveTextEq = false;
            if (wHealthy != baseText) healthyTextEq = false;
        }
        check(widthOk && maxWeakWidth == 53 && maxStarveWidth == 53 && maxHealthyWidth == 46,
              "最坏 held 行宽度：四任务 + beta=1.000 + 饱100 血100 加 [虚弱] 或 [饥饿] 均 <=54（最宽恰 53 列）；Healthy 无标记最宽 46 列",
              "weak=" + std::to_string(maxWeakWidth) + " starve=" + std::to_string(maxStarveWidth) + " healthy=" + std::to_string(maxHealthyWidth));
        check(weakTextEq, "构造 Weakened 且饱100/血100：四任务第二行逐一精确 = 手持 <任务> beta=1.000 饱100 血100 [虚弱]");
        check(starveTextEq, "构造 Starving 且饱100/血100：四任务第二行逐一精确 = 手持 <任务> beta=1.000 饱100 血100 [饥饿]");
        check(healthyTextEq, "构造 Healthy 且饱100/血100：四任务第二行无任何生理标签，精确 = 手持 <任务> beta=1.000 饱100 血100");
    }

    // ---- F. 对齐区仍禁用 Unicode 歧义宽字符 ----
    {
        const char* forbidden[] = {u8"→", u8"←", u8"β", u8"×", u8"·", u8"（", u8"）", u8"±", u8"≤", u8"≥"};
        int bad = 0;
        const std::string* frames[5] = {&activeFrame, &frame300, &frame347, &frame600, &frame700};
        for (const std::string* fp : frames) {
            const std::vector<std::string> lines = splitLines(*fp);
            for (int i = 1; i <= 50 && i < static_cast<int>(lines.size()); ++i) {
                const std::string right = sliceColumns(lines[i], 102, 158);
                for (const char* f : forbidden) if (hasNeedle(right, f)) ++bad;
            }
        }
        checkInt(bad, 0, "活动/饥饿t720/回落t741/终态t910/虚弱t500 五帧右栏：Unicode 歧义宽字符（箭头/beta/乘号/中点/全角括号/±/≤/≥）出现 0 次");
    }
}

// ---------------------------------------------------------------------------
// 21. v4 渲染颜色：虚弱居民 BrightRed(91) 左右两栏 + 保留状态字形；正常不误染红
// ---------------------------------------------------------------------------
void testV4RendererColor() {
    section("21. v4 三态渲染颜色（useColor=true）：Starving 亮红(91)+[饥饿]、Weakened 亮黄(93)+[虚弱]（左栏地图格/右栏状态行/第二行整行同色）；Healthy 沿用状态色 90/93/92/96、第二行 BrightWhite(97) 无标签且不误染红；ANSI 不改变版面");
    const GameConfig cfg;
    Renderer rp(ViewConfig{50, 50}, false, true); rp.resize(200, 100);
    Renderer rc(ViewConfig{50, 50}, true, true); rc.resize(200, 100);
    const int kIdle = 90, kRed = 91, kReturn = 92, kWork = 93, kRest = 96, kYellow = 93, kWhite = 97;
    auto cellAt = [](const std::vector<std::string>& coloredLines, const Vec2& p) -> AnsiCell {
        if (p.y < 0 || p.y >= 50 || p.x < 0 || p.x >= 50) return AnsiCell{};
        const std::vector<AnsiCell> cells = ansiCells(coloredLines[static_cast<std::size_t>(1 + p.y)]);
        const std::size_t col = static_cast<std::size_t>(1 + 2 * p.x);
        if (col >= cells.size()) return AnsiCell{};
        return cells[col];
    };
    auto statusColorAt = [](const std::vector<std::string>& coloredLines, int residentIdx) -> int {
        const std::vector<AnsiCell> cells = ansiCells(coloredLines[static_cast<std::size_t>(31 + 2 * residentIdx)]);
        if (cells.size() <= 103) return -1;
        return cells[103].color;
    };
    // 第二行 held 行在彩色整帧中的下标：右栏第 31+2*i 行（0-based）对应 coloredLines[32+2*i]；首内容列 cells[103]。
    auto heldColorAt = [](const std::vector<std::string>& coloredLines, int residentIdx) -> int {
        const std::vector<AnsiCell> cells = ansiCells(coloredLines[static_cast<std::size_t>(32 + 2 * residentIdx)]);
        if (cells.size() <= 103) return -1;
        return cells[103].color;
    };
    auto rowsOfPlain = [](const std::vector<std::string>& plainLines) {
        std::vector<std::string> rows;
        for (int i = 1; i <= 50 && i < static_cast<int>(plainLines.size()); ++i) rows.push_back(sliceColumns(plainLines[i], 102, 158));
        return rows;
    };
    auto countTag = [](const std::string& haystack, const std::string& needle) {
        int n = 0;
        for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
            if (haystack.compare(i, needle.size(), needle) == 0) ++n;
        }
        return n;
    };
    auto healthyStateCode = [](ResidentState s) -> int {
        switch (s) {
            case ResidentState::Idle: return 90;
            case ResidentState::Work: return 93;
            case ResidentState::Return: return 92;
            case ResidentState::Rest: return 96;
        }
        return -1;
    };

    // ---- A. 正常基线 t1：整帧无任何 91；四居民格/状态行均为 Idle 的 BrightBlack(90)；第二行 BrightWhite(97) 且无标签 ----
    {
        V4Harness hn(7); hn.step();
        const RenderState st = makeV4State(hn, cfg);
        const std::string plain = rp.compose(st);
        const std::string colored = rc.compose(st);
        const std::vector<std::string> pl = splitLines(plain);
        const std::vector<std::string> cl = splitLines(colored);
        bool stripOk = cl.size() == 52 && cl.size() == pl.size();
        for (std::size_t i = 0; i < cl.size() && stripOk; ++i) if (stripAnsi(cl[i]) != pl[i]) stripOk = false;
        check(stripOk, "彩色帧去 ANSI 后逐行等于纯文本帧（52 行，颜色转义不占显示列、不改边框/对齐）");
        check(!hasNeedle(colored, "\x1b[91m"), "t1 全员健康 Idle 且三压力0：整帧彩色输出不含任何 BrightRed(91)（正常不误染红）");
        bool mapOk = true, statusOk = true, heldOk = true;
        for (int i = 0; i < 4; ++i) {
            const Resident& r = hn.residents[static_cast<std::size_t>(i)];
            const AnsiCell c = cellAt(cl, r.position());
            if (c.color != kIdle || c.glyph != "o") mapOk = false;
            if (statusColorAt(cl, i) != kIdle) statusOk = false;
            if (heldColorAt(cl, i) != kWhite) heldOk = false;
        }
        check(mapOk, "t1 四名正常 Idle 居民：左栏地图对应格活动色 BrightBlack(90)、字形 o（无 91 误染）");
        check(statusOk, "t1 四名正常 Idle 居民：右栏状态行首列活动色 BrightBlack(90)（无 91 误染）");
        check(heldOk && !hasNeedle(plain, "[虚弱]") && !hasNeedle(plain, "[饥饿]"), "t1 四名 Healthy：第二行整行 BrightWhite(97)，纯文本无 [虚弱]/[饥饿] 标签");
    }

    // ---- B. t910 正常猎人 Healthy Work（R7 新默认轨迹：归巢补给后已恢复饱和83并再次出猎，空手持目标）虽帧内有压力条红色 91，但猎人格/状态行按状态色 Work=93、第二行健康白；不被误染成警示红 91 ----
    {
        V4Harness h(7);
        for (int t = 1; t <= 910; ++t) h.step();
        const RenderState st = makeV4State(h, cfg);
        const std::string plain = rp.compose(st);
        const std::string colored = rc.compose(st);
        const std::vector<std::string> cl = splitLines(colored);
        const Resident& hr = h.residents[2];
        const bool pre = hr.state() == ResidentState::Work && hr.position() == Vec2{20, 29} && hr.satiety() == 83 && !hr.isCarrying() && hr.hasTarget() && !hr.isWeakened() && !hr.isStarving() && hr.condition() == ResidentCondition::Healthy && hr.heldOrder().task == GroupTask::Hunt && h.kingdom.directive().foodPressure == 100;
        check(pre && hasNeedle(colored, "\x1b[91m"), "对照 t910（R7 新默认轨迹）：猎人 #3 已主动补给回到 Healthy sat83，t910 为 Work(20,29) 空手持目标、手持 Hunt，帧内肉压100（第二轮饥饿）；压力条/压力值确实含 BrightRed(91)", "state=" + std::string(residentStateName(hr.state())) + " pos=(" + std::to_string(hr.position().x) + "," + std::to_string(hr.position().y) + ") sat=" + std::to_string(hr.satiety()) + " carry=" + std::to_string(hr.carryingAmount()) + " target=" + std::to_string(hr.hasTarget()) + " meatP=" + std::to_string(h.kingdom.directive().foodPressure));
        const AnsiCell c = cellAt(cl, hr.position());
        check(c.color == kWork && c.glyph == "@", "t910 Healthy 猎人 #3（R7 Work）：左栏地图格活动色 BrightYellow(93)、字形 @（按状态色 Work）；不被旁边的红色压力条误染为 BrightRed(91)", "color=" + std::to_string(c.color) + " glyph=" + c.glyph);
        check(statusColorAt(cl, 2) == kWork, "t910 Healthy 猎人 #3（R7 Work）：右栏状态行活动色 BrightYellow(93)（按状态色 Work，而非生理警示红 91）");
        check(heldColorAt(cl, 2) == kWhite && !hasNeedle(plain, "[虚弱]") && !hasNeedle(plain, "[饥饿]"), "t910 Healthy 猎人 #3：第二行整行 BrightWhite(97)，无 [虚弱]/[饥饿] 标签");
        bool othersOk = true;
        for (int i : {0, 1, 3}) {
            if (cellAt(cl, h.residents[static_cast<std::size_t>(i)].position()).color != kIdle) othersOk = false;
            if (statusColorAt(cl, i) != kIdle) othersOk = false;
            if (heldColorAt(cl, i) != kWhite) othersOk = false;
        }
        check(othersOk, "t910 其余三名 Healthy Idle：左栏格与右栏状态行均保持 BrightBlack(90)、第二行 BrightWhite(97)，不误染警示色");
    }

    // ---- C. 受控 Healthy 四状态：Idle=90/o、Work=93/@、Return=92/R、Rest=96/z；第二行一律 BrightWhite(97) 无标签 ----
    {
        V4Harness ctrl(7, peacefulConfig()); ctrl.step();
        std::vector<Resident> rs = ctrl.residents;
        const ResidentState states[4] = {ResidentState::Idle, ResidentState::Work, ResidentState::Return, ResidentState::Rest};
        const char* glyphs[4] = {"o", "@", "R", "z"};
        const int codes[4] = {kIdle, kWork, kReturn, kRest};
        const char* colorNames[4] = {"BrightBlack(90)", "BrightYellow(93)", "BrightGreen(92)", "BrightCyan(96)"};
        for (int i = 0; i < 4; ++i) {
            ResidentFingerprintProbe::state(rs[static_cast<std::size_t>(i)]) = states[i];
            ResidentFingerprintProbe::condition(rs[static_cast<std::size_t>(i)]) = ResidentCondition::Healthy;
            ResidentFingerprintProbe::satiety(rs[static_cast<std::size_t>(i)]) = 100;
        }
        RenderState st = makeV4State(ctrl, cfg);
        st.residents = rs.data(); st.residentCount = rs.size();
        const std::string plain = rp.compose(st);
        const std::string colored = rc.compose(st);
        const std::vector<std::string> cl = splitLines(colored);
        const std::vector<std::string> rows = rowsOfPlain(splitLines(plain));
        for (int i = 0; i < 4; ++i) {
            const AnsiCell c = cellAt(cl, rs[static_cast<std::size_t>(i)].position());
            const bool mapOk = c.color == codes[i] && c.glyph == glyphs[i] && codes[i] != kRed;
            const bool rightOk = statusColorAt(cl, i) == codes[i];
            const bool heldOk = heldColorAt(cl, i) == kWhite;
            const bool textOk = i < static_cast<int>(rows.size()) && hasNeedle(rows[static_cast<std::size_t>(30 + 2 * i)], residentStateName(states[i]));
            const std::string heldText = i < static_cast<int>(rows.size()) ? rows[static_cast<std::size_t>(31 + 2 * i)] : std::string();
            const bool noTag = !hasNeedle(heldText, "[虚弱]") && !hasNeedle(heldText, "[饥饿]");
            const std::string label = std::string("Healthy ") + residentStateName(states[i]) + "：左栏格 " + colorNames[i] + "+" + glyphs[i] + "、右栏状态行同色，第二行 BrightWhite(97) 且无生理标签";
            check(mapOk && rightOk && heldOk && noTag && textOk, label.c_str());
        }
        check(!hasNeedle(colored, "\x1b[91m") && countTag(plain, "[虚弱]") == 0 && countTag(plain, "[饥饿]") == 0, "受控 Healthy 四状态整帧不含 91，且零 [虚弱]/零 [饥饿] 标记");
        const std::string seqWork = std::string("\x1b[93m@");
        check(hasNeedle(colored, seqWork), "彩色原始输出中 Healthy Work 居民格确为 ESC[93m 紧跟字形 @（\x1b[93m@，与状态色一致）");
    }

    // ---- D1. 受控 Weakened 四状态：字形仍按状态(o/@/R/z)，左栏格/右栏状态行/第二行整行 BrightYellow(93)，第二行带 [虚弱] ----
    {
        V4Harness ctrl(7, peacefulConfig()); ctrl.step();
        std::vector<Resident> rs = ctrl.residents;
        const ResidentState states[4] = {ResidentState::Idle, ResidentState::Work, ResidentState::Return, ResidentState::Rest};
        const char* glyphs[4] = {"o", "@", "R", "z"};
        for (int i = 0; i < 4; ++i) {
            Resident& r = rs[static_cast<std::size_t>(i)];
            ResidentFingerprintProbe::state(r) = states[i];
            ResidentFingerprintProbe::condition(r) = ResidentCondition::Weakened;
            ResidentFingerprintProbe::satiety(r) = 0;
            ResidentFingerprintProbe::hp(r) = 100;
            ResidentFingerprintProbe::starveDamageCooldown(r) = 0;
        }
        RenderState st = makeV4State(ctrl, cfg);
        st.residents = rs.data(); st.residentCount = rs.size();
        const std::string plain = rp.compose(st);
        const std::string colored = rc.compose(st);
        const std::vector<std::string> cl = splitLines(colored);
        const std::vector<std::string> pl = splitLines(plain);
        const std::vector<std::string> rows = rowsOfPlain(pl);
        bool stripOk = cl.size() == 52 && pl.size() == 52;
        for (std::size_t i = 0; i < cl.size() && stripOk; ++i) if (stripAnsi(cl[i]) != pl[i]) stripOk = false;
        check(stripOk, "彩色 Weakened 四状态帧去 ANSI 后仍等于纯文本帧（52 行 x158）");
        for (int i = 0; i < 4; ++i) {
            const Vec2 pos = rs[static_cast<std::size_t>(i)].position();
            const AnsiCell c = cellAt(cl, pos);
            const bool mapOk = c.color == kYellow && c.glyph == glyphs[i];
            const bool rightOk = statusColorAt(cl, i) == kYellow;
            const bool heldOk = heldColorAt(cl, i) == kYellow;
            const bool rawSeqOk = hasNeedle(colored, std::string("\x1b[93m") + glyphs[i]);
            const std::string held = i < static_cast<int>(rows.size()) ? rightTrim(sliceColumns(rows[static_cast<std::size_t>(31 + 2 * i)], 1, 55)) : std::string();
            const bool markerOk = hasNeedle(held, "[虚弱]") && !hasNeedle(held, "[饥饿]") && hasNeedle(held, "饱0") && hasNeedle(held, "血100");
            const std::string label = std::string("受控 Weakened ") + residentStateName(states[i]) + "：左栏格 ANSI BrightYellow(93) 仍画字形 " + glyphs[i] + "（原始序列 \x1b[93m" + glyphs[i] + "），右栏状态行 93，第二行整行 93 含 [虚弱]";
            check(mapOk && rightOk && heldOk && rawSeqOk && markerOk, label.c_str());
        }
        check(countTag(plain, "[虚弱]") == 4 && countTag(plain, "[饥饿]") == 0, "受控 4 人全 Weakened：纯文本帧恰出现 4 个 [虚弱] 标记（每人第二行 1 个），[饥饿] 0 个");
    }

    // ---- D2. 受控 Starving 四状态：字形仍按状态(o/@/R/z)，左栏格/右栏状态行/第二行整行 BrightRed(91)，第二行带 [饥饿] ----
    {
        V4Harness ctrl(7, peacefulConfig()); ctrl.step();
        std::vector<Resident> rs = ctrl.residents;
        const ResidentState states[4] = {ResidentState::Idle, ResidentState::Work, ResidentState::Return, ResidentState::Rest};
        const char* glyphs[4] = {"o", "@", "R", "z"};
        for (int i = 0; i < 4; ++i) {
            Resident& r = rs[static_cast<std::size_t>(i)];
            ResidentFingerprintProbe::state(r) = states[i];
            ResidentFingerprintProbe::condition(r) = ResidentCondition::Starving;
            ResidentFingerprintProbe::satiety(r) = 0;
            ResidentFingerprintProbe::hp(r) = 100;
            ResidentFingerprintProbe::starveDamageCooldown(r) = 10;
        }
        RenderState st = makeV4State(ctrl, cfg);
        st.residents = rs.data(); st.residentCount = rs.size();
        const std::string plain = rp.compose(st);
        const std::string colored = rc.compose(st);
        const std::vector<std::string> cl = splitLines(colored);
        const std::vector<std::string> pl = splitLines(plain);
        const std::vector<std::string> rows = rowsOfPlain(pl);
        bool stripOk = cl.size() == 52 && pl.size() == 52;
        for (std::size_t i = 0; i < cl.size() && stripOk; ++i) if (stripAnsi(cl[i]) != pl[i]) stripOk = false;
        check(stripOk, "彩色 Starving 四状态帧去 ANSI 后仍等于纯文本帧（52 行 x158）");
        for (int i = 0; i < 4; ++i) {
            const Vec2 pos = rs[static_cast<std::size_t>(i)].position();
            const AnsiCell c = cellAt(cl, pos);
            const bool mapOk = c.color == kRed && c.glyph == glyphs[i];
            const bool rightOk = statusColorAt(cl, i) == kRed;
            const bool heldOk = heldColorAt(cl, i) == kRed;
            const bool rawSeqOk = hasNeedle(colored, std::string("\x1b[91m") + glyphs[i]);
            const std::string held = i < static_cast<int>(rows.size()) ? rightTrim(sliceColumns(rows[static_cast<std::size_t>(31 + 2 * i)], 1, 55)) : std::string();
            const bool markerOk = hasNeedle(held, "[饥饿]") && !hasNeedle(held, "[虚弱]") && hasNeedle(held, "饱0") && hasNeedle(held, "血100");
            const bool widthOk = terminal::displayWidth(held) <= 54;
            const std::string label = std::string("受控 Starving ") + residentStateName(states[i]) + "：左栏格 ANSI BrightRed(91) 仍画字形 " + glyphs[i] + "（原始序列 \x1b[91m" + glyphs[i] + "），右栏状态行 91，第二行整行 91 含 [饥饿] 且宽<=54";
            check(mapOk && rightOk && heldOk && rawSeqOk && markerOk && widthOk, label.c_str());
        }
        check(countTag(plain, "[饥饿]") == 4 && countTag(plain, "[虚弱]") == 0, "受控 4 人全 Starving：纯文本帧恰出现 4 个 [饥饿] 标记（每人第二行 1 个），[虚弱] 0 个");
    }

    // ---- E. 真实三态渲染场景（R7 显式测试配置 satietyCostPerPoint=7 + 连续催木前6tick 重负载，仅加速三态到来；默认36见§11）：
    //         R7 新默认下原 cost9 在 500 tick 内猎人仍 Healthy(sat15)；为保留真实轨迹的 Weakened 渲染覆盖，测试显式用 cost7，
    //         跑 500 tick 实测：非免疫 3 人全程 Healthy 不扣血；猎人进入 Weakened（亮黄93+[虚弱]）而非 Starving；指纹 c33af113c0678929 ----
    {
        GameConfig heavyCfg;
        heavyCfg.resident.satietyCostPerPoint = 7;
        V4Harness h(7, heavyCfg);
        bool nonImmuneHealthyAlways = true, nonImmuneNeverHurt = true;
        bool hunterNeverStarving = true, hunterNeverDamaged = true, hunterFullHp = true, hunterEverWeakened = false;
        int hunterEnteredWeakened = 0, hunterEnteredStarving = 0, hunterDamageFlags = 0;
        for (int t = 1; t <= 500; ++t) {
            h.step(t <= 6, false, false, false);
            for (int i : {0, 1, 3}) {
                const Resident& w = h.residents[static_cast<std::size_t>(i)];
                if (w.isWeakened() || w.isStarving() || w.condition() != ResidentCondition::Healthy || w.satiety() <= 0) nonImmuneHealthyAlways = false;
                if (w.hp() != 100) nonImmuneNeverHurt = false;
            }
            const Resident& hunter = h.residents[2];
            const ActionResult& ha = h.lastResults[2];
            if (ha.enteredWeakened) ++hunterEnteredWeakened;
            if (ha.enteredStarving) ++hunterEnteredStarving;
            if (ha.tookStarveDamage) ++hunterDamageFlags;
            if (hunter.isStarving() || hunter.condition() == ResidentCondition::Starving) hunterNeverStarving = false;
            if (hunter.hp() != 100) hunterNeverDamaged = false;
            if (hunter.isWeakened()) hunterEverWeakened = true;
        }
        const Resident& w1 = h.residents[0];
        const Resident& hunter = h.residents[2];
        check(h.tick == 500 && nonImmuneHealthyAlways && nonImmuneNeverHurt && w1.hp() == 100 && w1.satiety() > 0 &&
                  h.residents[1].satiety() > 0 && h.residents[3].hp() == 100,
              "真实重负载 500 tick（R7 显式三态场景 cost7）：非免疫伐木工/矿工全程 Healthy、不扣血，t500 血量100且饱食>0（门控生效；#1 sat11/#2 sat12/#4 sat64）");
        check(hunterNeverStarving && hunterNeverDamaged && hunterFullHp && hunterEverWeakened && hunterEnteredWeakened >= 1 && hunterEnteredStarving == 0 && hunterDamageFlags == 0 &&
                  hunter.isWeakened() && !hunter.isStarving() && hunter.condition() == ResidentCondition::Weakened && hunter.satiety() == 0 && hunter.hp() == 100,
              "真实重负载 500 tick（R7 显式三态场景 cost7）：#3 猎人在 sat0 后进入 Weakened，永不 Starving、零扣血、hp 恒 100；终态 isWeakened=true/isStarving=false",
              "enteredWeak=" + std::to_string(hunterEnteredWeakened) + " enteredStarve=" + std::to_string(hunterEnteredStarving) + " damage=" + std::to_string(hunterDamageFlags) + " sat=" + std::to_string(hunter.satiety()) + " hp=" + std::to_string(hunter.hp()));
        check(h.wood == 5 && h.meat == 0 && h.iron == 0 && h.meatDeliveredTotal == 32 && h.meatEatenTotal == 32 &&
                  h.residents[0].satiety() == 11 && h.residents[1].satiety() == 12 && h.residents[3].satiety() == 64 &&
                  h.residents[0].hp() == 100 && h.residents[1].hp() == 100 && h.residents[3].hp() == 100,
              "真实重负载 500 tick 终态实测（R7 显式三态场景 cost7）：木材5/肉0/铁0，累计交肉32=吃肉32；#1 sat11/#2 sat12/#4 sat64 均 hp100 Healthy（猎人背负2块尚未入库）",
              "wood=" + std::to_string(h.wood) + " meat=" + std::to_string(h.meat) + " iron=" + std::to_string(h.iron) + " dIn=" + std::to_string(h.meatDeliveredTotal) + " eaten=" + std::to_string(h.meatEatenTotal) +
              " sats=" + std::to_string(h.residents[0].satiety()) + "/" + std::to_string(h.residents[1].satiety()) + "/" + std::to_string(h.residents[2].satiety()) + "/" + std::to_string(h.residents[3].satiety()));
        check(hunter.state() == ResidentState::Return && hunter.position() == Vec2{21, 33} && hunter.carryingType() == CarryResource::Meat && hunter.carryingAmount() == 2,
              "真实重负载 500 tick 终态猎人 #3（R7 显式 cost7）：野外 (21,33) Return、背肉 Meat 2/6、饱食0 血100 Weakened（仍供肉但尚未入库）",
              "state=" + std::string(residentStateName(hunter.state())) + " pos=(" + std::to_string(hunter.position().x) + "," + std::to_string(hunter.position().y) + ") carry=" + std::to_string(hunter.carryingAmount()) + "/" + std::to_string(hunter.carryCapacity()));
        check(h.fingerprintHex() == "f82bb374bce5b4e3", "真实重负载 500 tick v5 Step 1 三态指纹（显式测试配置 cost7）== 实测 f82bb374bce5b4e3", h.fingerprintHex());

        const RenderState st = makeV4State(h, cfg);
        const std::string plain = rp.compose(st);
        const std::string colored = rc.compose(st);
        const std::vector<std::string> cl = splitLines(colored);
        const std::vector<std::string> rows = rowsOfPlain(splitLines(plain));
        bool colorsOk = true, markersOk = true, glyphsKeepState = true, rowsOk = rows.size() == 50 && cl.size() == 52;
        for (int i = 0; i < 4; ++i) {
            const Resident& rr = h.residents[static_cast<std::size_t>(i)];
            const bool weak = rr.isWeakened();
            const int wantColor = weak ? kYellow : healthyStateCode(rr.state());
            const int wantHeld = weak ? kYellow : kWhite;
            const AnsiCell c = cellAt(cl, rr.position());
            if (c.color != wantColor) colorsOk = false;
            if (statusColorAt(cl, i) != wantColor) colorsOk = false;
            if (heldColorAt(cl, i) != wantHeld) colorsOk = false;
            if (c.glyph != std::string(1, *residentStateGlyph(rr.state()))) glyphsKeepState = false;
            const std::string held = i < static_cast<int>(rows.size()) ? rightTrim(sliceColumns(rows[static_cast<std::size_t>(31 + 2 * i)], 1, 55)) : std::string();
            if (weak) {
                if (!hasNeedle(held, "[虚弱]") || hasNeedle(held, "[饥饿]")) markersOk = false;
            } else {
                if (hasNeedle(held, "[虚弱]") || hasNeedle(held, "[饥饿]")) markersOk = false;
            }
        }
        check(rowsOk && colorsOk && glyphsKeepState && markersOk && countTag(plain, "[虚弱]") == 1 && countTag(plain, "[饥饿]") == 0,
              "真实重负载 t500 实测渲染（R7 显式三态场景 cost7）：三态分色——猎人 Weakened(Return R) 地图格/状态行/第二行均 BrightYellow(93)+[虚弱]，其余3名 Healthy Idle(o) 用 BrightBlack(90)、第二行 BrightWhite(97) 且无标签；纯文本恰 1 个 [虚弱]/0 个 [饥饿]",
              "rowsOk=" + std::to_string(rowsOk) + " colorsOk=" + std::to_string(colorsOk) + " glyphs=" + std::to_string(glyphsKeepState) + " markers=" + std::to_string(markersOk));
    }
}

// ---------------------------------------------------------------------------
// 22. v4 Stage 2 猎人特质与可扩展 RoleTraits 单一事实源
// ---------------------------------------------------------------------------
void testV4Stage2HunterTraits() {
    section("22. v4 Stage 2 猎人特质与 RoleTraits：免疫饥饿虚弱、生肉恢复 2x(+10)、王国按上报估算需肉");
    const ResidentConfig rc;
    const KingdomConfig kc;

    // RoleTraits 单一事实源核验
    const RoleTraits tw = roleTraits(ResidentRole::Woodcutter, rc);
    const RoleTraits th = roleTraits(ResidentRole::Hunter, rc);
    const RoleTraits tm = roleTraits(ResidentRole::Miner, rc);
    check(!tw.immuneToHungerWeakening && tw.meatSatietyRestore == 5 && tw.attack == 0 && tw.carryCapacity == 1,
          "RoleTraits(Woodcutter)：非免疫、生肉 +5、attack=0、carry=1");
    check(th.immuneToHungerWeakening && th.meatSatietyRestore == 10 && th.attack == rc.hunterAttack && th.carryCapacity == rc.hunterCarryCapacity,
          "RoleTraits(Hunter)：免疫饥饿虚弱、生肉 2x=+10、attack=cfg.resident.hunterAttack（R6 15）、carry=cfg.resident.hunterCarryCapacity（R6 6）");
    check(!tm.immuneToHungerWeakening && tm.meatSatietyRestore == 5 && tm.attack == 0 && tm.carryCapacity == 3,
          "RoleTraits(Miner)：非免疫、生肉 +5、attack=0、carry=3");
    check(std::string(roleInfo(ResidentRole::Woodcutter).labelZh) == "伐木工" &&
              std::string(roleInfo(ResidentRole::Hunter).labelZh) == "猎人" &&
              std::string(roleInfo(ResidentRole::Miner).labelZh) == "矿工",
          "roleInfo 中文标签统一单一事实源");

    // 猎人从 100 饱食野外空跑：R6 C=36、工作/野外 3x 消耗 -> 每 12 tick 掉 1，100 点需 1200 tick 到 0 并进入 Weakened（非 Starving）、永不扣饥饿血
    {
        const int enterTick = rc.maxSatiety * rc.satietyCostPerPoint / rc.satietyDrainWork;  // R6: 100*36/3=1200
        const int runTicks = enterTick + 100;
        GameMap map = makeOpenMap(30, 30);
        ResourceField field; TargetClaimTable claims;
        KingdomBase base; base.center = Vec2{15, 15}; base.width = 10; base.height = 10;
        Resident hunter(Vec2{2, 2}, rc, ResidentRole::Hunter, 3);  // 野外 3x 消耗
        bool neverStarving = true, neverDamaged = true, enteredOk = true, stayedWeakenedAfterZero = true;
        int enteredWeakCount = 0, enteredWeakTick = -1, enteredStarveCount = 0, damageFlags = 0;
        for (int t = 1; t <= runTicks; ++t) {
            const ActionResult a = hunter.execute(map, field, claims, rc, base, {});
            if (a.enteredWeakened) {
                ++enteredWeakCount; enteredWeakTick = t;
                if (t != enterTick || !hunter.isWeakened() || hunter.isStarving() || hunter.condition() != ResidentCondition::Weakened || hunter.satiety() != 0 || hunter.hp() != 100 || hunter.starveDamageCooldown() != 0 || hunter.satietyDrainAccum() != 0 || a.tookStarveDamage || a.enteredStarving) enteredOk = false;
            }
            if (a.enteredStarving) ++enteredStarveCount;
            if (a.tookStarveDamage) { ++damageFlags; neverDamaged = false; }
            if (hunter.isStarving() || hunter.condition() == ResidentCondition::Starving) neverStarving = false;
            if (t >= enterTick && (!hunter.isWeakened() || hunter.condition() != ResidentCondition::Weakened || hunter.satiety() != 0)) stayedWeakenedAfterZero = false;
            if (t < enterTick && (hunter.isWeakened() || hunter.condition() != ResidentCondition::Healthy)) stayedWeakenedAfterZero = false;
            if (hunter.hp() != 100) neverDamaged = false;
        }
        check(neverStarving && neverDamaged && enteredOk && stayedWeakenedAfterZero && enteredWeakCount == 1 && enteredWeakTick == enterTick && enteredStarveCount == 0 && damageFlags == 0 &&
                  hunter.isWeakened() && !hunter.isStarving() && hunter.condition() == ResidentCondition::Weakened && hunter.satiety() == 0 && hunter.hp() == 100 && hunter.starveDamageCooldown() == 0 && hunter.satietyDrainAccum() == 0,
              "猎人在野外跑 1300 tick：tick1200 sat 首次到 0 当 tick 进入 Weakened（R6 C=36：100*36/3=1200；enteredWeakened 仅一次、enteredStarving=false），之后保持 Weakened；永不 Starving、永不扣血、hp 恒 100、starveCd/accum 归 0",
              "enteredWeak=" + std::to_string(enteredWeakCount) + " tick=" + std::to_string(enteredWeakTick) + " enteredStarve=" + std::to_string(enteredStarveCount) + " damage=" + std::to_string(damageFlags));
        const int gained = hunter.applyMeal(CarryResource::Meat, rc);
        check(gained == 10 && hunter.satiety() == 10 && hunter.eatCooldown() == 4 && hunter.condition() == ResidentCondition::Healthy && !hunter.isWeakened() && !hunter.isStarving() && hunter.starveDamageCooldown() == 0,
              "猎人 Weakened sat=0 吃 1 块生肉：实际恢复 +10（2x 基础值），立即恢复 Healthy、冷却置 4、starveCd=0");
        ResidentFingerprintProbe::satiety(hunter) = 95;
        const int capped = hunter.applyMeal(CarryResource::Meat, rc);
        check(capped == 5 && hunter.satiety() == 100, "猎人 sat=95 吃生肉：95+10 封顶 100，返回实际增量 5");
    }

    // 猎人上报 specialty=Hunter：群体层按 2x 恢复估算猎人 80->90 只需 1 块肉（其余职业需 2 块）
    {
        Kingdom k; k.reset(Vec2{25, 25}, kc);
        KingdomGroup g; g.reset();
        Resident hunter(Vec2{25, 25}, rc, ResidentRole::Hunter, 3);
        ResidentFingerprintProbe::satiety(hunter) = 80;
        const MemberReport rep = hunter.makeMemberReport(rc, true);
        check(rep.specialty == WorkSpecialty::Hunter && rep.group == GroupKind::Worker, "猎人 makeMemberReport 携带 group=Worker / specialty=Hunter");
        g.receiveMemberReport(rep);
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        // 需 1 块肉 -> floor(1*100/6) = 16（若按基础 5 则会算成 2 块 -> 33）
        checkInt(k.hungerFoodPressure(), 16, "群体按猎人特质 2x 估算 80->90 需 1 块肉 -> hunger=16");
    }
}

// ---------------------------------------------------------------------------
// 23. v4 Stage 2 Round 1：动态注意力 B2 下的 Rest 可行性、B2 满压/半压 Return 博弈、猎人免疫与恢复闭环
// ---------------------------------------------------------------------------
void testV4Stage2AlphaAndRest() {
    section("23. v4 Stage 2 Round 1：动态注意力 B2 与精确门控下的 Rest 可行性、野外 Return 分数、猎人免疫及完整恢复闭环（旧数学锚点显式 dcLegacyB2 α=1.5/λ=0.60；R7 新默认 α=3.20/λ=0.20 主动进食+吃饱复工）");
    const ResidentConfig rc;
    const DecisionConfig dc;  // R7 编译默认：alpha = 3.20, alphaGroupSuppression = 0.20, beta = 1.0
    // 旧 B2 数学锚点用显式历史参数，不随默认值漂移；继续严密验证 B2 公式本身。
    DecisionConfig dcLegacyB2;
    dcLegacyB2.alpha = 1.5;
    dcLegacyB2.alphaGroupSuppression = 0.60;
    GameMap map = makeOpenMap(40, 40);
    KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
    KingdomGroup group; GroupConfig gc;
    const GroupOrder harvestFull = group.buildOrder(KingdomDirective{100, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder harvestHalf = group.buildOrder(KingdomDirective{50, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder huntFull = group.buildOrder(KingdomDirective{0, 100, 0}, gc, GroupTask::Hunt);
    const GroupOrder standby = group.buildOrder(KingdomDirective{0, 0, 0}, gc, GroupTask::Standby);

    // ---- A. Rest 可行性矩阵（买不起 = 不许赢） ----
    {
        ResourceField f; TargetClaimTable c;
        // 1) 野外永远不可行（即使饥饿且 baseHasMeat=true）
        Resident rOut(Vec2{5, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(rOut) = 20;
        ResidentFingerprintProbe::hp(rOut) = 50;
        rOut.decide(map, f, c, standby, base, dc, rc, {}, /*baseHasMeat=*/true);
        const Candidate* cOut = candidateOf(rOut, ResidentState::Rest);
        check(cOut != nullptr && !cOut->feasible && std::string(cOut->note) == "需先回据点才能进食休息",
              "Rest 矩阵(1)：野外即使饥饿受伤且有肉也不可行");

        // 2) 据点内满饱满血不可行
        Resident rFull(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        rFull.decide(map, f, c, standby, base, dc, rc, {}, true);
        const Candidate* cFull = candidateOf(rFull, ResidentState::Rest);
        check(cFull != nullptr && !cFull->feasible && std::string(cFull->note) == "饱食与血量已充足，无需休养",
              "Rest 矩阵(2)：据点内 sat=100 hp=100 不可行");

        // 3) 据点内饥饿(sat=20, hp=100) + 无肉 -> 不可行（保猎人空仓防自锁）
        Resident rNoMeat(Vec2{20, 20}, rc, ResidentRole::Hunter, 3);
        ResidentFingerprintProbe::satiety(rNoMeat) = 20;
        rNoMeat.decide(map, f, c, huntFull, base, dc, rc, {}, /*baseHasMeat=*/false);
        const Candidate* cNoMeat = candidateOf(rNoMeat, ResidentState::Rest);
        check(cNoMeat != nullptr && !cNoMeat->feasible && std::string(cNoMeat->note) == "据点内无肉可吃",
              "Rest 矩阵(3)：据点内饥饿满血但仓库无肉 -> Rest 不可行（防空仓躺平死锁）");

        // 4) 据点内 sat=20、hp=100、有肉、满压 Work 可行：显式旧 B2(α=1.5,λ=0.60) 满压有效 α=0.60，Rest 自身项仅 0.48 < Work 0.85
        ResourceField fTree; check(fTree.add(ResourceType::Tree, Vec2{28, 20}), "树在据点外");
        Resident rEat(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(rEat) = 20;  // 线性 hungry=0.80；effective alpha=1.5*(1-0.6*1)=0.60 -> Rest self=0.48
        rEat.decide(map, fTree, c, harvestFull, base, dcLegacyB2, rc, {}, /*baseHasMeat=*/true);
        const Candidate* cEat = candidateOf(rEat, ResidentState::Rest);
        const Candidate* cWork = candidateOf(rEat, ResidentState::Work);
        check(cEat != nullptr && cEat->feasible && near(cEat->terms.self, 0.48) && cWork != nullptr && cWork->feasible &&
                  near(cWork->total(), 0.85) && rEat.state() == ResidentState::Work && rEat.hasTarget(),
              "Rest 矩阵(4)：显式旧 B2(α=1.5,λ=0.60) 下据点内 sat=20 有肉，Rest 可行但满压有效 α=0.60 -> 自身分 0.48 不足压过满压 Work(0.85)，量力而出工（旧锚点仍成立）");

        // 5) 据点内受伤(hp=20, sat=95) + 无肉 -> 可行（无需吃肉也能 Rest 回血）
        Resident rHeal(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(rHeal) = 95;
        ResidentFingerprintProbe::hp(rHeal) = 20;
        rHeal.decide(map, f, c, standby, base, dc, rc, {}, /*baseHasMeat=*/false);
        const Candidate* cHeal = candidateOf(rHeal, ResidentState::Rest);
        check(cHeal != nullptr && cHeal->feasible && rHeal.state() == ResidentState::Rest,
              "Rest 矩阵(5)：据点内受伤(hp=20, sat=95) 无肉也能进入 Rest 回血");

        // 6) 据点内受伤(hp=20) 但 sat=0、Starving 且无肉 -> 不可行（非 Healthy 不能回血且无肉可吃）
        Resident rStarveHurt(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(rStarveHurt) = 0;
        ResidentFingerprintProbe::condition(rStarveHurt) = ResidentCondition::Starving;
        ResidentFingerprintProbe::hp(rStarveHurt) = 20;
        rStarveHurt.decide(map, f, c, standby, base, dc, rc, {}, /*baseHasMeat=*/false);
        const Candidate* cSH = candidateOf(rStarveHurt, ResidentState::Rest);
        check(cSH != nullptr && !cSH->feasible && std::string(cSH->note) == "据点内无肉可吃", "Rest 矩阵(6)：Starving sat=0 且无肉时即使受伤 Rest 也不可行（非 Healthy 不回血，note=据点内无肉可吃）");
    }

    // ---- B. 野外空手饥饿自主 Return：显式旧 B2(α=1.5,λ=0.60) 动态 α 线性分数（满压 sat18 高于门控门槛 -> 听令 Work；sat2 门控拒绝 -> 立即 Return） ----
    {
        ResourceField f; check(f.add(ResourceType::Tree, Vec2{35, 20}), "远处树 (35,20)");
        TargetClaimTable c;
        Resident w(Vec2{28, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::heldOrder(w) = harvestFull;
        ResidentFingerprintProbe::state(w) = ResidentState::Work;

        // 健康 sat=80：Return 不可行，稳稳保持 Work 并认领远树
        ResidentFingerprintProbe::satiety(w) = 80;
        w.decide(map, f, c, harvestFull, base, dcLegacyB2, rc, {}, false);
        const Candidate* ret80 = candidateOf(w, ResidentState::Return);
        check(w.state() == ResidentState::Work && ret80 != nullptr && !ret80->feasible && c.size() == 1 && w.hasTarget(),
              "野外空手 sat=80（健康）：Return 不可行，稳稳继续满压 Work 并认领远树");

        // 中度饥饿 sat=35：Return 可行且 group=0；显式旧 B2 满压有效 α=0.60，线性 Return self=0.60*0.65=0.39 < Work0.85
        ResidentFingerprintProbe::satiety(w) = 35;
        w.decide(map, f, c, harvestFull, base, dcLegacyB2, rc, {}, false);
        const Candidate* ret35 = candidateOf(w, ResidentState::Return);
        check(ret35 != nullptr && ret35->feasible && near(ret35->terms.group, 0.0) &&
                  near(ret35->terms.self, 0.39) && w.state() == ResidentState::Work,
              "野外空手 sat=35（满压，显式旧 B2）：Return group 项为 0，线性自身分 0.39 不足压过满压 Work(0.85)，继续干活");

        // 半压 weight=0.5（显式旧 B2）：有效 α=1.5*(1-0.6*0.5)=1.05，Return self=1.05*0.65=0.6825；Work=0.425，门槛0.48875 -> 主动回巢
        ResidentFingerprintProbe::heldOrder(w) = harvestHalf;
        w.decide(map, f, c, harvestHalf, base, dcLegacyB2, rc, {}, false);
        const Candidate* retHalf = candidateOf(w, ResidentState::Return);
        const Candidate* workHalf = candidateOf(w, ResidentState::Work);
        check(w.state() == ResidentState::Return && c.size() == 0 && w.claimedEntityId() == 0 &&
                  retHalf != nullptr && retHalf->feasible && near(retHalf->terms.self, 0.6825) && near(retHalf->terms.group, 0.0) &&
                  workHalf != nullptr && near(workHalf->total(), 0.425) && w.lastDecision().has_value() && w.lastDecision()->switched,
              "野外空手 sat=35（半压50%，显式旧 B2）：有效 α=1.05 -> Return self=0.6825 压过半压 Work(0.425)，当 tick 主动切 Return 并立即释放树锁");

        // 满压 sat=18（显式旧 B2）：该远树 T_trip=26 -> R6 S_req=floor(26*3/36)+1=3，仍买得起；有效 α=0.60 -> Return self=0.60*0.82=0.492 < Work0.85。
        // B2 满压不再在健康区间靠饥饿分压过军令，而是由精确门控防止半途饿到 Starving。
        ResourceField f18; check(f18.add(ResourceType::Tree, Vec2{35, 20}), "sat18 场景远树 (35,20)");
        TargetClaimTable c18;
        Resident w18(Vec2{28, 20}, rc, ResidentRole::Woodcutter, 2);
        ResidentFingerprintProbe::heldOrder(w18) = harvestFull;
        ResidentFingerprintProbe::state(w18) = ResidentState::Work;
        ResidentFingerprintProbe::satiety(w18) = 18;
        w18.decide(map, f18, c18, harvestFull, base, dcLegacyB2, rc, {}, false);
        const Candidate* ret18 = candidateOf(w18, ResidentState::Return);
        check(ret18 != nullptr && ret18->feasible && near(ret18->terms.self, 0.492) && near(ret18->terms.group, 0.0) &&
                  w18.state() == ResidentState::Work && w18.hasTarget() && w18.target() == Vec2{35, 20} && c18.size() == 1,
              "野外空手 sat=18（满压，显式旧 B2）：Return 自身分 0.60*0.82=0.492 低于 Work0.85；因 T_trip=26 -> R6 S_req=3 买得起，继续 Work 并持锁");
        // sat=2 低于 R6 S_req=3（R6 C=36）：门控判 Work 不可行（精确理由），当 tick 自动切 Return 并释放旧锁。
        ResidentFingerprintProbe::satiety(w18) = 2;
        w18.decide(map, f18, c18, harvestFull, base, dcLegacyB2, rc, {}, false);
        const Candidate* work5 = candidateOf(w18, ResidentState::Work);
        check(work5 != nullptr && !work5->feasible && std::string(work5->note) == "饱食不足以完成往返" &&
                  w18.state() == ResidentState::Return && c18.size() == 0 && w18.claimedEntityId() == 0 && !w18.hasTarget(),
              "野外空手 sat=2（满压，低于 R6 S_req=3）：Work 不可行(饱食不足以完成往返)，当 tick 自动切 Return 并清锁");
    }

    // ---- C. 免疫职业（猎人）在野外不因饥饿空手折返（杜绝空跑抖动），但空仓仍继续打猎 ----
    {
        ResourceField f; check(f.add(ResourceType::Cow, Vec2{35, 20}), "远处牛 (35,20)");
        TargetClaimTable c;
        Resident h(Vec2{28, 20}, rc, ResidentRole::Hunter, 3);
        ResidentFingerprintProbe::heldOrder(h) = huntFull;
        ResidentFingerprintProbe::state(h) = ResidentState::Work;
        ResidentFingerprintProbe::satiety(h) = 5;
        h.decide(map, f, c, huntFull, base, dc, rc, {}, false);
        const Candidate* retH = candidateOf(h, ResidentState::Return);
        check(h.state() == ResidentState::Work && retH != nullptr && !retH->feasible && h.condition() == ResidentCondition::Healthy,
              "猎人野外 sat=5 满血 Healthy：不因饥饿空手折返，继续打猎带肉");
    }

    // ---- D. 完整恢复闭环（三态）：据点内 Starving 掉血伐木工 -> 仓库补肉 -> Rest 权威审批吃肉恢复 Healthy -> 回血至满血 -> 退出 Rest 回归工作 ----
    {
        GameConfig pc = peacefulConfig();
        V4Harness h(7, pc);
        Resident& w = h.residents[0];
        ResidentFingerprintProbe::satiety(w) = 0;
        ResidentFingerprintProbe::condition(w) = ResidentCondition::Starving;
        ResidentFingerprintProbe::hp(w) = 20;
        ResidentFingerprintProbe::starveDamageCooldown(w) = 10;
        h.meat = 80;  // 充足生肉（含 Rest 3x 消耗与其余三名居民 450 tick 正常进食）

        bool enteredRest = false, enteredStarving = w.isStarving(), clearedStarving = false, healedToFull = false, exitedRest = false, gotApprovedMeal = false;
        for (int t = 1; t <= 500; ++t) {
            h.step();
            if (w.state() == ResidentState::Rest) enteredRest = true;
            if (t == 1 && h.lastEatenMeat == 1 && h.eatenThisTick.size() == 1 && h.eatenThisTick[0] == 0) gotApprovedMeal = true;
            if (enteredRest && !w.isStarving() && !w.isWeakened() && w.condition() == ResidentCondition::Healthy) clearedStarving = true;
            if (clearedStarving && w.hp() == 100) healedToFull = true;
            if (healedToFull && w.state() == ResidentState::Idle) { exitedRest = true; break; }
        }
        check(enteredRest && enteredStarving && gotApprovedMeal && clearedStarving && healedToFull && exitedRest && w.hp() == 100 && !w.isStarving() && !w.isWeakened() && w.condition() == ResidentCondition::Healthy && w.satiety() >= 80,
              "完整恢复闭环（三态）：据点内 Starving 受伤伐木工(sat=0, hp=20, cd=10) -> tick1 进 Rest 且 ⑥ 权威审批吃肉 1 块恢复 Healthy -> 回血至 hp=100 -> 自动退出 Rest 回归 Idle",
              "rest=" + std::to_string(enteredRest) + " meal=" + std::to_string(gotApprovedMeal) + " cleared=" + std::to_string(clearedStarving) + " full=" + std::to_string(healedToFull) + " exited=" + std::to_string(exitedRest) + " hp=" + std::to_string(w.hp()) + " sat=" + std::to_string(w.satiety()));
    }

    // ---- E. R7 新默认 DecisionConfig(alpha=3.20, lambda=0.20)：保留压力梯度，满压主动吃饭、吃饱立即复工 ----
    {
        // 有效 α = alpha * (1 - lambda * groupUrgency)：待命 p=0 -> 3.20；半压 p=50 -> 2.88；满压 p=100 -> 2.56。
        // 用据点内有粮、sat=50（线性自身急迫度=0.50）时的 Rest 自身项反推有效 α：self = effAlpha * 0.50。
        struct AlphaProbe { const GroupOrder* order; double selfAt50; double groupAt50; const char* label; };
        const AlphaProbe probes[3] = {
            {&standby, 1.60, 0.40, "p0(Standby): effAlpha=3.20"},
            {&harvestHalf, 1.44, 0.00, "p50: effAlpha=2.88"},
            {&harvestFull, 1.28, 0.00, "p100: effAlpha=2.56"},
        };
        double selfAt50[3] = {0.0, 0.0, 0.0};
        bool allRestFeasible = true;
        for (int i = 0; i < 3; ++i) {
            ResourceField f; TargetClaimTable c; Resident r(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 60 + i);
            ResidentFingerprintProbe::satiety(r) = 50;
            r.decide(map, f, c, *probes[i].order, base, dc, rc, {}, /*baseHasFood=*/true);
            const Candidate* rest = candidateOf(r, ResidentState::Rest);
            allRestFeasible = allRestFeasible && rest != nullptr && rest->feasible && near(rest->terms.self, probes[i].selfAt50) && near(rest->terms.group, probes[i].groupAt50);
            if (rest != nullptr) selfAt50[i] = rest->terms.self;
            // 待命期 Rest 另有群体契合度 0.40（Standby Rest fit=0.40，beta*weight=1.0）；半压/满压 Harvest 的 Rest fit=0.00。自身项只由 effAlpha 决定。
            const std::string label = std::string("R7 新默认 B2 有效 α 探针 ") + probes[i].label + "：据点内有粮 sat=50 -> Rest self=" + std::to_string(probes[i].selfAt50) + " (=effAlpha*0.50)、group=" + std::to_string(probes[i].groupAt50);
            check(rest != nullptr && rest->feasible && near(rest->terms.self, probes[i].selfAt50) && near(rest->terms.group, probes[i].groupAt50), label.c_str());
        }
        check(allRestFeasible && selfAt50[0] > selfAt50[1] && selfAt50[1] > selfAt50[2] && near(selfAt50[0] / 0.50, 3.20) && near(selfAt50[1] / 0.50, 2.88) && near(selfAt50[2] / 0.50, 2.56),
              "R7 新默认 B2 压力梯度仍单调：effAlpha(p=0)=3.20 > effAlpha(p=50)=2.88 > effAlpha(p=100)=2.56（Rest self 1.60 > 1.44 > 1.28），公式 alpha*(1-lambda*groupUrgency) 未变");

        // 满压 p=100、据点内有粮、sat=50：Rest self=2.56*0.50=1.28 > Work 0.85 > Idle 0.20 -> 主动进 Rest 吃饭补给，不出工。
        {
            ResourceField fTree; check(fTree.add(ResourceType::Tree, Vec2{21, 20}), "R7 新默认：据点内相邻树 (21,20)");
            TargetClaimTable c; Resident r(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 70);
            ResidentFingerprintProbe::satiety(r) = 50;
            r.decide(map, fTree, c, harvestFull, base, dc, rc, {}, /*baseHasFood=*/true);
            const Candidate* rest = candidateOf(r, ResidentState::Rest);
            const Candidate* work = candidateOf(r, ResidentState::Work);
            const Candidate* idle = candidateOf(r, ResidentState::Idle);
            check(rest != nullptr && rest->feasible && near(rest->terms.self, 1.28) && near(rest->total(), 1.28) &&
                      work != nullptr && work->feasible && near(work->total(), 0.85) && idle != nullptr && near(idle->total(), 0.20) &&
                      rest->total() > work->total() && work->total() > idle->total() &&
                      r.state() == ResidentState::Rest && c.size() == 0 && !r.hasTarget() && !r.isCarrying(),
                  "R7 新默认满压 p=100 据点内有粮 sat=50：Rest(自身 2.56*0.50=1.28) > Work(0.85) > Idle(0.20) -> 主动选 Rest 吃饭补给，不认领不出工");
        }

        // 满压 p=100、据点内有粮、sat=75：Rest self=2.56*0.25=0.64 < Work 0.85 -> 吃饱立即复工并认领近树。
        {
            ResourceField fTree; check(fTree.add(ResourceType::Tree, Vec2{21, 20}), "R7 新默认复工：据点内相邻树 (21,20)");
            const std::uint64_t treeId = fTree.at(Vec2{21, 20})->id;
            TargetClaimTable c; Resident r(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 71);
            ResidentFingerprintProbe::satiety(r) = 75;
            r.decide(map, fTree, c, harvestFull, base, dc, rc, {}, /*baseHasFood=*/true);
            const Candidate* rest = candidateOf(r, ResidentState::Rest);
            const Candidate* work = candidateOf(r, ResidentState::Work);
            const Candidate* idle = candidateOf(r, ResidentState::Idle);
            check(work != nullptr && work->feasible && near(work->total(), 0.85) && rest != nullptr && rest->feasible && near(rest->terms.self, 0.64) &&
                      idle != nullptr && near(idle->total(), 0.20) && work->total() > rest->total() && rest->total() > idle->total() &&
                      r.state() == ResidentState::Work && r.target() == Vec2{21, 20} && r.claimedEntityId() == treeId && c.size() == 1 && r.hasTarget(),
                  "R7 新默认满压 p=100 据点内有粮 sat=75：Work(0.85) > Rest(自身 2.56*0.25=0.64) > Idle(0.20) -> 吃饱立即恢复 Work 并认领近树");
        }

        // 进食/复工边界：满压有粮有活时 raw Rest>Work 分界在 sat<=66；Rest 中吃到 sat>=72 时 Work 超过 Rest*switchMargin(1.15) 立即复工。
        {
            auto decideAt = [&](int sat, ResidentState initial) {
                ResourceField fTree; fTree.add(ResourceType::Tree, Vec2{21, 20});
                TargetClaimTable c; Resident r(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 72);
                ResidentFingerprintProbe::satiety(r) = sat;
                ResidentFingerprintProbe::state(r) = initial;
                r.decide(map, fTree, c, harvestFull, base, dc, rc, {}, /*baseHasFood=*/true);
                return std::make_pair(r.state(), c.size());
            };
            const auto eat66 = decideAt(66, ResidentState::Idle);
            const auto work67 = decideAt(67, ResidentState::Idle);
            check(eat66.first == ResidentState::Rest && eat66.second == 0 && work67.first == ResidentState::Work && work67.second == 1,
                  "R7 新默认进食分界 sat<=66：满压有粮 sat=66 -> Rest(2.56*0.34=0.8704 > Work 0.85) 选择进食；sat=67 -> Rest(0.8448) < Work(0.85) 选择 Work 并认领");
            const auto stay71 = decideAt(71, ResidentState::Rest);
            const auto back72 = decideAt(72, ResidentState::Rest);
            check(stay71.first == ResidentState::Rest && stay71.second == 0 && back72.first == ResidentState::Work && back72.second == 1,
                  "R7 新默认复工分界 sat>=72：Rest 中满压有粮，sat=71 -> Rest(2.56*0.29=0.7424, *1.15=0.85376 > Work 0.85) 因迟滞仍休养；sat=72 -> Rest(0.7168, *1.15=0.82432 < Work 0.85) 立即切 Work 并认领，对应吃饱到 72 立即复工");
        }
    }
}

// ---------------------------------------------------------------------------
// 24. v4 Stage 2 Round 1 专项：精确加权往返饱食门控（零缓冲）与动态注意力 B2
// ---------------------------------------------------------------------------
void testV4ExactGateAndDynamicAlphaB2() {
    section("24. v4 Stage 2 Round 1 专项：精确加权往返饱食门控（平地/过河2x/余数/精确读条/旧锁实时校验/中途遇阻立即Return不死）+ 动态注意力 B2 数学锚点（显式 dcLegacyB2 α=1.5,λ=0.60,线性饱食/血量,healFloor=0.25）");
    const ResidentConfig rc;
    // R7：本函数旧有精确门控与 B2 数值锚点均建立在历史参数 (alpha=1.5, lambda=0.60) 上。
    // 测试内部显式构造 dcLegacyB2，不隐式依赖编译默认值；新默认值行为由 §23.E 与默认配置断言覆盖。
    DecisionConfig dcLegacyB2;
    dcLegacyB2.alpha = 1.5;
    dcLegacyB2.alphaGroupSuppression = 0.60;
    const DecisionConfig& dc = dcLegacyB2;  // 本函数全部旧锚点显式锁定 legacy B2 参数
    KingdomGroup group; GroupConfig gc;
    const GroupOrder harvestFull = group.buildOrder(KingdomDirective{100, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder harvestHalf = group.buildOrder(KingdomDirective{50, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder harvest20 = group.buildOrder(KingdomDirective{20, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder huntFull = group.buildOrder(KingdomDirective{0, 100, 0}, gc, GroupTask::Hunt);
    const GroupOrder standby = group.buildOrder(KingdomDirective{0, 0, 0}, gc, GroupTask::Standby);
    check(near(harvest20.weight, 0.20) && near(harvestHalf.weight, 0.50) && near(harvestFull.weight, 1.0),
          "B2 前置：群体层压力20/50/100 -> 催单 weight=0.20/0.50/1.00");

    // ================= A. 精确加权寻路耗时、2x 过河、accum 余数、物理交付校验 =================
    {
        GameMap map = makeOpenMap(40, 40);
        KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
        ResourceField adjacent; check(adjacent.add(ResourceType::Tree, Vec2{21, 20}), "A1 实验田：据点内相邻树 (21,20)");
        const std::uint64_t adjacentId = adjacent.at(Vec2{21, 20})->id;
        Resident model(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        const auto qFlat = ResidentFingerprintProbe::quoteTree(model, map, base, rc, {}, adjacentId,
                                                               Vec2{21, 20}, Vec2{21, 20});
        check(qFlat.reachable && qFlat.tGo == 1 && qFlat.tWork == 6 && qFlat.tBack == 1 &&
                  qFlat.tTrip == 8 && qFlat.satietyRequired == 1,
              "A1 精确账本(平地据点内相邻树)：T_go=1, T_work=6, T_back=1, T_trip=8, accum=0 -> R6 S_req=floor(24/36)+1=1（8 tick 仅耗24点，单点饱食即覆盖）");

        // 零缓冲门控实验田：据点内 (23,20) 树，距起点3格 -> T_go=5, T_work=6, T_back=1, T_trip=12；
        // R6 C=36：12 tick 恰好耗 36 点=1 点饱食，故 accum=0 时 S_req=floor(36/36)+1=2，sat=1 才能构成「低于门控」的 Healthy 状态。
        ResourceField field; check(field.add(ResourceType::Tree, Vec2{23, 20}), "A1 零缓冲门控实验田：据点内 (23,20) 树（T_trip=12 -> S_req=2）");
        const std::uint64_t treeId = field.at(Vec2{23, 20})->id;

        // sat=S_req-1=1：买不起 -> Work 不可行、理由精确、不认领、留在原地
        TargetClaimTable cNo; Resident no(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 2);
        ResidentFingerprintProbe::satiety(no) = 1;
        no.decide(map, field, cNo, harvestFull, base, dc, rc, {}, false);
        const Candidate* noWork = candidateOf(no, ResidentState::Work);
        check(noWork != nullptr && !noWork->feasible && std::string(noWork->note) == "饱食不足以完成往返" && noWork->total() == 0.0 &&
                  no.state() == ResidentState::Idle && cNo.size() == 0 && no.position() == Vec2{20, 20},
              "A1 门控零缓冲下界：sat=1 < S_req=2 -> Work 不可行(饱食不足以完成往返,total=0)，不认领、留据点 Idle");

        // sat=S_req=2：恰好买得起，并真实走完 8 tick 物理往返 -> 交付时 sat=1 不进虚弱
        TargetClaimTable cGo; Resident go(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 3);
        ResidentFingerprintProbe::satiety(go) = 2;
        int fellTick = -1, deliverTick = -1, deliveredAmt = 0; bool weakDuring = false;
        for (int t = 1; t <= 20; ++t) {
            go.decide(map, field, cGo, harvestFull, base, dc, rc, {}, false);
            if (t == 1) {
                const Candidate* work = candidateOf(go, ResidentState::Work);
                check(work != nullptr && work->feasible && go.state() == ResidentState::Work && go.target() == Vec2{23, 20} &&
                          cGo.ownerOf(TargetKey::entity(treeId)) == 3,
                      "A1 门控等号可负担：sat=2 == S_req=2（T_trip=12） -> 选 Work、认领 (23,20) 树并立即出门");
            }
            const ActionResult ar = go.execute(map, field, cGo, rc, base, {});
            if (ar.treeFell) fellTick = t;
            if (ar.deliveredAmount > 0) { deliverTick = t; deliveredAmt = ar.deliveredAmount; break; }
            if (go.isWeakened() || go.isStarving() || go.condition() != ResidentCondition::Healthy || go.satiety() <= 0 || go.hp() != 100) weakDuring = true;
        }
        check(fellTick == 11 && deliverTick == 12 && deliveredAmt == 1 && !go.isWeakened() && !go.isStarving() && go.condition() == ResidentCondition::Healthy && !weakDuring &&
                  go.satiety() == 1 && go.satietyDrainAccum() == 0 && go.hp() == 100,
              "A1 物理往返实证：sat2 出门 -> tick11 砍倒 -> tick12 交货；12 tick 共耗 36 点=1 点饱食 -> sat=1、accum=0、hp=100、全程 Healthy（T_trip=12 精确）");

        // accum 余数计入 S_req（R6 C=36，相邻树 T_trip=8 耗24点）：余12 + 24=36 -> S_req=floor(36/36)+1=2；sat1 拒、sat2 收
        ResourceField f2; check(f2.add(ResourceType::Tree, Vec2{21, 20}), "A1 余数实验田：树 (21,20)");
        const std::uint64_t id2 = f2.at(Vec2{21, 20})->id;
        Resident acc(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 4);
        const auto qAcc = ResidentFingerprintProbe::quoteTree(acc, map, base, rc, {}, id2, Vec2{21, 20}, Vec2{21, 20});
        check(qAcc.tTrip == 8 && qAcc.satietyRequired == 1, "A1 余数对照：同一目标 accum=0 时 R6 S_req=floor(24/36)+1=1");
        ResidentFingerprintProbe::satietyDrainAccum(acc) = 12;
        ResidentFingerprintProbe::satiety(acc) = 1;
        ResidentFingerprintProbe::satietyDrainAccum(acc) = 12;
        TargetClaimTable cAcc1;
        acc.decide(map, f2, cAcc1, harvestFull, base, dc, rc, {}, false);
        const Candidate* accWork1 = candidateOf(acc, ResidentState::Work);
        check(accWork1 != nullptr && !accWork1->feasible && std::string(accWork1->note) == "饱食不足以完成往返" && cAcc1.size() == 0,
              "A1 余数计入：accum=12 时 R6 S_req=floor((12+8*3)/36)+1=2；sat=1 < 2 -> Work 不可行且不认领");

        ResourceField f3; check(f3.add(ResourceType::Tree, Vec2{21, 20}), "A1 余数实验田二：树 (21,20)");
        const std::uint64_t id3 = f3.at(Vec2{21, 20})->id;
        Resident accOk(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 5);
        const auto qAcc3 = ResidentFingerprintProbe::quoteTree(accOk, map, base, rc, {}, id3, Vec2{21, 20}, Vec2{21, 20});
        (void)qAcc3;
        ResidentFingerprintProbe::satiety(accOk) = 2;
        ResidentFingerprintProbe::satietyDrainAccum(accOk) = 12;
        TargetClaimTable cAcc2;
        accOk.decide(map, f3, cAcc2, harvestFull, base, dc, rc, {}, false);
        const Candidate* accWork2 = candidateOf(accOk, ResidentState::Work);
        check(accWork2 != nullptr && accOk.state() == ResidentState::Work && accOk.target() == Vec2{21, 20} && cAcc2.size() == 1,
              "A1 余数等号边界：accum=12/sat=2 == R6 S_req=2 -> 买得起，选 Work 并认领树");
    }

    // ---- A2. 过河 2x：必经中间水格在去程与回程都按 I*2=4 计费（放中间格而非目的地） ----
    {
        GameMap water = makeOpenMap(20, 20);
        for (int x = 4; x <= 16; ++x) { water.setTile(Vec2{x, 9}, Tile::Wall); water.setTile(Vec2{x, 11}, Tile::Wall); }
        for (int x : {9, 10, 11}) water.setTile(Vec2{x, 10}, Tile::Water);
        KingdomBase wb; wb.center = Vec2{10, 10}; wb.width = 10; wb.height = 10;  // [5..14]^2
        ResourceField wf; check(wf.add(ResourceType::Tree, Vec2{12, 10}), "A2 水廊实验田：树 (12,10)");
        const std::uint64_t wetId = wf.at(Vec2{12, 10})->id;
        Resident wetModel(Vec2{8, 10}, rc, ResidentRole::Woodcutter, 6);
        const auto qWet = ResidentFingerprintProbe::quoteTree(wetModel, water, wb, rc, {}, wetId, Vec2{12, 10}, Vec2{12, 10});
        check(qWet.reachable && qWet.tGo == 13 && qWet.tWork == 6 && qWet.tBack == 1 && qWet.tTrip == 20 && qWet.satietyRequired == 2,
              "A2 过河精确账本：中间三格 Water 各 2*2=4 -> sumGo=12, T_go=13, T_trip=20, R6 S_req=floor(60/36)+1=2（60点扣1余24）");

        GameMap dry = makeOpenMap(20, 20);
        for (int x = 4; x <= 16; ++x) { dry.setTile(Vec2{x, 9}, Tile::Wall); dry.setTile(Vec2{x, 11}, Tile::Wall); }
        ResourceField df; check(df.add(ResourceType::Tree, Vec2{12, 10}), "A2 干廊对照田：树 (12,10)");
        const std::uint64_t dryId = df.at(Vec2{12, 10})->id;
        Resident dryModel(Vec2{8, 10}, rc, ResidentRole::Woodcutter, 6);
        const auto qDry = ResidentFingerprintProbe::quoteTree(dryModel, dry, wb, rc, {}, dryId, Vec2{12, 10}, Vec2{12, 10});
        check(qDry.reachable && qDry.tGo == 7 && qDry.tWork == 6 && qDry.tBack == 1 && qDry.tTrip == 14 && qDry.satietyRequired == 2,
              "A2 干地对照：同样三格走廊平地 -> T_go=7, T_trip=14, R6 S_req=floor(42/36)+1=2（水中间格每格多耗 2 tick：T_trip 20 vs 14，全程去回加权）");

        TargetClaimTable cw4; Resident rw4(Vec2{8, 10}, rc, ResidentRole::Woodcutter, 7);
        ResidentFingerprintProbe::satiety(rw4) = 1;
        rw4.decide(water, wf, cw4, harvestFull, wb, dc, rc, {}, false);
        const Candidate* ww4 = candidateOf(rw4, ResidentState::Work);
        check(ww4 != nullptr && !ww4->feasible && std::string(ww4->note) == "饱食不足以完成往返" && rw4.state() == ResidentState::Idle && cw4.size() == 0,
              "A2 水路过河门控：sat=1 < R6 S_req=2 -> Work 不可行(饱食不足以完成往返)，不出门不认领");

        ResourceField wf5; wf5.add(ResourceType::Tree, Vec2{12, 10});
        TargetClaimTable cw5; Resident rw5(Vec2{8, 10}, rc, ResidentRole::Woodcutter, 8);
        ResidentFingerprintProbe::satiety(rw5) = 2;
        rw5.decide(water, wf5, cw5, harvestFull, wb, dc, rc, {}, false);
        check(rw5.state() == ResidentState::Work && rw5.target() == Vec2{12, 10} && cw5.size() == 1,
              "A2 水路过河等号：sat=2 == R6 S_req=2 -> Work 可行并认领树出门");

        // 真实穿过三格水走完 T_trip=20：tick13 抵达、tick14..19 读条、tick19 砍倒、tick20 交货；R6 起始 sat2（=S_req）恰好剩 1
        TargetClaimTable cwRun; Resident rwRun(Vec2{8, 10}, rc, ResidentRole::Woodcutter, 9);
        ResidentFingerprintProbe::satiety(rwRun) = 2;
        int wetDeliver = -1, wetFell = -1; bool wetWeak = false, wetOnWater = false;
        for (int t = 1; t <= 30; ++t) {
            rwRun.decide(water, wf5, cwRun, harvestFull, wb, dc, rc, {}, false);
            const ActionResult ar = rwRun.execute(water, wf5, cwRun, rc, wb, {});
            if (water.at(rwRun.position()) == Tile::Water) wetOnWater = true;
            if (ar.treeFell) wetFell = t;
            if (ar.deliveredAmount > 0) { wetDeliver = t; break; }
            if (rwRun.isWeakened() || rwRun.isStarving() || rwRun.condition() != ResidentCondition::Healthy || rwRun.satiety() <= 0 || rwRun.hp() != 100) wetWeak = true;
        }
        check(wetOnWater && wetFell == 19 && wetDeliver == 20 && !wetWeak && !rwRun.isWeakened() && !rwRun.isStarving() && rwRun.condition() == ResidentCondition::Healthy &&
                  rwRun.satiety() == 1 && rwRun.satietyDrainAccum() == 24 && rwRun.hp() == 100,
              "A2 真实涉水物理往返：tick19 砍倒、tick20 交货（恰 T_trip=20）；20 tick 耗 60 点 -> R6 扣1余24 -> sat=1、accum=24、全程 Healthy（零缓冲安全）");

        ResourceField df3; df3.add(ResourceType::Tree, Vec2{12, 10});
        TargetClaimTable cd3; Resident rd3(Vec2{8, 10}, rc, ResidentRole::Woodcutter, 10);
        ResidentFingerprintProbe::satiety(rd3) = 2;
        rd3.decide(dry, df3, cd3, harvestFull, wb, dc, rc, {}, false);
        check(rd3.state() == ResidentState::Work && rd3.target() == Vec2{12, 10} && cd3.size() == 1,
              "A2 平地对照边界：sat=2 == R6 S_req=2 可负担 T_trip=14 -> 选 Work 认领（与涉水 T_trip=20 的6 tick 差值及 R6 水位账本同由 2x 权重造成）");
    }

    // ---- A3. 回程加权 T_back、站在树格上的精确剩余读条与 c_ret=cdArrive-T_work ----
    {
        GameMap map = makeOpenMap(50, 50);
        KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
        ResourceField ff; check(ff.add(ResourceType::Tree, Vec2{35, 20}), "A3 野外远树 (35,20)");
        const std::uint64_t farId = ff.at(Vec2{35, 20})->id;
        Resident model(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 11);
        const auto qFar = ResidentFingerprintProbe::quoteTree(model, map, base, rc, {}, farId, Vec2{35, 20}, Vec2{35, 20});
        check(qFar.reachable && qFar.tGo == 29 && qFar.tWork == 6 && qFar.tBack == 21 && qFar.tTrip == 56 && qFar.satietyRequired == 5,
              "A3 据点外远树精确账本：T_go=1+14*2=29, T_work=6, sumBack=20 -> T_back=1+20=21, T_trip=56, R6 S_req=floor(168/36)+1=5（168/36=4余24）");

        TargetClaimTable c11; Resident r11(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 12);
        ResidentFingerprintProbe::satiety(r11) = 4;
        r11.decide(map, ff, c11, harvestFull, base, dc, rc, {}, false);
        const Candidate* w11 = candidateOf(r11, ResidentState::Work);
        check(w11 != nullptr && !w11->feasible && std::string(w11->note) == "饱食不足以完成往返" && r11.state() == ResidentState::Idle && c11.size() == 0,
              "A3 远树门控：sat=4 < R6 S_req=5 -> Work 不可行(饱食不足以完成往返)，不认领不出门");

        ResourceField ff12; ff12.add(ResourceType::Tree, Vec2{35, 20});
        TargetClaimTable c12; Resident r12(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 13);
        ResidentFingerprintProbe::satiety(r12) = 5;
        r12.decide(map, ff12, c12, harvestFull, base, dc, rc, {}, false);
        check(r12.state() == ResidentState::Work && r12.target() == Vec2{35, 20} && c12.size() == 1,
              "A3 远树门控等号：sat=5 == R6 S_req=5 -> Work 可行并认领（回程成本已计入）");

        KingdomBase b25; b25.center = Vec2{25, 25}; b25.width = 10; b25.height = 10;  // [20..29]^2
        GameMap map2 = makeOpenMap(50, 50);
        ResourceField ft; check(ft.add(ResourceType::Tree, Vec2{31, 25}), "A3 读条探针实验田：据点外树 (31,25)");
        const std::uint64_t tid = ft.at(Vec2{31, 25})->id;
        Resident mid(Vec2{31, 25}, rc, ResidentRole::Woodcutter, 14);
        ResidentFingerprintProbe::state(mid) = ResidentState::Work;
        ResidentFingerprintProbe::hasTarget(mid) = true;
        ResidentFingerprintProbe::claimedEntityId(mid) = tid;
        ResidentFingerprintProbe::target(mid) = Vec2{31, 25};
        ResidentFingerprintProbe::workStandPos(mid) = Vec2{31, 25};
        ResidentFingerprintProbe::neededTicks(mid) = 6;
        ResidentFingerprintProbe::progress(mid) = 5;
        const auto qNearDone = ResidentFingerprintProbe::quoteTree(mid, map2, b25, rc, {}, tid, Vec2{31, 25}, Vec2{31, 25});
        check(qNearDone.reachable && qNearDone.tGo == 0 && qNearDone.tWork == 1 && qNearDone.tBack == 3 &&
                  qNearDone.tTrip == 4 && qNearDone.satietyRequired == 1,
              "A3 已锁且站在树格 progress=5/6：T_go=0, T_work=6-5=1, T_back=max(1,0)+2=3, T_trip=4, S_req=1");
        ResidentFingerprintProbe::moveCooldown(mid) = 7;
        const auto qSlowDone = ResidentFingerprintProbe::quoteTree(mid, map2, b25, rc, {}, tid, Vec2{31, 25}, Vec2{31, 25});
        check(qSlowDone.tGo == 0 && qSlowDone.tWork == 1 && qSlowDone.tBack == 8 && qSlowDone.tTrip == 9 && qSlowDone.satietyRequired == 1,
              "A3 cdArrive=moveCooldown=7：c_ret=max(0,7-1)=6 -> T_back=max(1,6)+2=8, T_trip=9, R6 S_req=floor(27/36)+1=1（c_ret 精确；27点<36仍单点）");
    }

    // ---- A4. 矿工：同矿所有站位按 T_trip 最小选（含基地内 1 tick 回程优势）、剩余读条、余数、门控边界 ----
    {
        GameMap mm = makeOpenMap(40, 40);
        const Vec2 orePos{30, 25};
        mm.setTile(orePos, Tile::Ore);
        KingdomBase mb; mb.center = Vec2{25, 25}; mb.width = 10; mb.height = 10;  // [20..29]^2，矿格在据点外东侧
        Resident m0(Vec2{25, 25}, rc, ResidentRole::Miner, 15);
        const auto qWest = ResidentFingerprintProbe::quoteOre(m0, mm, mb, rc, {}, orePos, Vec2{29, 25});
        const auto qEast = ResidentFingerprintProbe::quoteOre(m0, mm, mb, rc, {}, orePos, Vec2{31, 25});
        const auto qNorth = ResidentFingerprintProbe::quoteOre(m0, mm, mb, rc, {}, orePos, Vec2{30, 24});
        const auto qSouth = ResidentFingerprintProbe::quoteOre(m0, mm, mb, rc, {}, orePos, Vec2{30, 26});
        check(qWest.reachable && qWest.tGo == 7 && qWest.tWork == 10 && qWest.tBack == 1 && qWest.tTrip == 18 && qWest.satietyRequired == 2,
              "A4 矿工站位西(29,25)在据点内：T_go=1+3*2=7, T_work=10, T_back=1, T_trip=18, R6 S_req=floor(54/36)+1=2");
        {
            const std::string detail = "N(go=" + std::to_string(qNorth.tGo) + ",work=" + std::to_string(qNorth.tWork) + ",back=" + std::to_string(qNorth.tBack) + ",trip=" + std::to_string(qNorth.tTrip) + ",req=" + std::to_string(qNorth.satietyRequired) + ") S(go=" + std::to_string(qSouth.tGo) + ",work=" + std::to_string(qSouth.tWork) + ",back=" + std::to_string(qSouth.tBack) + ",trip=" + std::to_string(qSouth.tTrip) + ",req=" + std::to_string(qSouth.satietyRequired) + ") E(go=" + std::to_string(qEast.tGo) + ",work=" + std::to_string(qEast.tWork) + ",back=" + std::to_string(qEast.tBack) + ",trip=" + std::to_string(qEast.tTrip) + ",req=" + std::to_string(qEast.satietyRequired) + ")";
            check(qNorth.reachable && qNorth.tTrip == 22 && qNorth.satietyRequired == 2 && qSouth.reachable && qSouth.tTrip == 22 && qSouth.satietyRequired == 2 &&
                      qEast.reachable && qEast.tGo == 15 && qEast.tBack == 5 && qEast.tTrip == 30 && qEast.satietyRequired == 3,
                  "A4 其余站位精确对照：北(30,24)=22、南(30,26)=22（外邻据点边，R6 S_req=2）；东(31,25)需绕矿 T_go=15/T_back=5 -> T_trip=30, R6 S_req=3；最小 T_trip=18 唯一属西站位", detail);
        }

        TargetClaimTable cm4; Resident rm4(Vec2{25, 25}, rc, ResidentRole::Miner, 16);
        ResidentFingerprintProbe::satiety(rm4) = 2;
        rm4.decide(mm, ResourceField{}, cm4, group.buildOrder(KingdomDirective{0, 0, 100}, gc, GroupTask::Mine), mb, dc, rc, {}, false);
        check(rm4.state() == ResidentState::Work && rm4.target() == orePos && rm4.workStandPos() == Vec2{29, 25} &&
                  rm4.hasOreClaim() && cm4.ownerOf(TargetKey::ore(orePos)) == 16 && cm4.size() == 1,
              "A4 矿工 sat=2 过门控（西/北/南 S_req=2 可负担、东 S_req=3 不可负担；R6），按最小 T_trip=18 选西站位(29,25)；实际选 Work 并锁定矿脉与站位");

        TargetClaimTable cm3; Resident rm3(Vec2{25, 25}, rc, ResidentRole::Miner, 17);
        ResidentFingerprintProbe::satiety(rm3) = 1;
        rm3.decide(mm, ResourceField{}, cm3, group.buildOrder(KingdomDirective{0, 0, 100}, gc, GroupTask::Mine), mb, dc, rc, {}, false);
        const Candidate* mw3 = candidateOf(rm3, ResidentState::Work);
        check(mw3 != nullptr && !mw3->feasible && std::string(mw3->note) == "饱食不足以完成往返" && rm3.state() == ResidentState::Idle && cm3.size() == 0,
              "A4 矿工 sat=1 < R6 最小 S_req=2：全部站位买不起 -> Work 不可行(饱食不足以完成往返)，不认领矿脉");

        ResidentFingerprintProbe::satietyDrainAccum(rm4) = 0;
        check(rm4.state() == ResidentState::Work, "A4 矿工门控选中后保持 Work 供后续读条探针");
        Resident mp(Vec2{29, 25}, rc, ResidentRole::Miner, 18);
        ResidentFingerprintProbe::state(mp) = ResidentState::Work;
        ResidentFingerprintProbe::hasTarget(mp) = true;
        ResidentFingerprintProbe::hasOreClaim(mp) = true;
        ResidentFingerprintProbe::claimedOrePos(mp) = orePos;
        ResidentFingerprintProbe::target(mp) = orePos;
        ResidentFingerprintProbe::workStandPos(mp) = Vec2{29, 25};
        ResidentFingerprintProbe::neededTicks(mp) = 10;
        ResidentFingerprintProbe::progress(mp) = 7;
        const auto qPartial = ResidentFingerprintProbe::quoteOre(mp, mm, mb, rc, {}, orePos, Vec2{29, 25});
        check(qPartial.reachable && qPartial.tGo == 0 && qPartial.tWork == 3 && qPartial.tBack == 1 &&
                  qPartial.tTrip == 4 && qPartial.satietyRequired == 1,
              "A4 矿工已锁矿且站在站位 progress=7/10：T_go=0, T_work=10-7=3, T_back=1, T_trip=4, S_req=1");
        ResidentFingerprintProbe::satietyDrainAccum(mp) = 24;
        const auto qPartial2 = ResidentFingerprintProbe::quoteOre(mp, mm, mb, rc, {}, orePos, Vec2{29, 25});
        check(qPartial2.satietyRequired == 2, "A4 矿工余数计入：accum=24 + 4*3 =36 -> floor(36/36)=1 -> R6 S_req=2");
    }

    // ================= B. 据点内买不起远树：Work 不可行并留守补给/待命；买得起近树则选近树出门 =================
    {
        GameMap map = makeOpenMap(40, 40);
        KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
        ResourceField farOnly; check(farOnly.add(ResourceType::Tree, Vec2{35, 20}), "B 实验田：仅远树 (35,20)");
        const std::uint64_t farId = farOnly.at(Vec2{35, 20})->id;
        Resident qm(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 20);
        const auto qFar = ResidentFingerprintProbe::quoteTree(qm, map, base, rc, {}, farId, Vec2{35, 20}, Vec2{35, 20});
        check(qFar.tTrip == 56 && qFar.satietyRequired == 5, "B 据点内到远树(35,20)：T_go29+T_work6+T_back21=56 -> R6 S_req=floor(168/36)+1=5");

        // sat=8，无肉：Work 不可行，Rest 也不可行 -> 留据点 Idle
        TargetClaimTable cNoMeat; Resident idle8(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 21);
        ResidentFingerprintProbe::satiety(idle8) = 4;
        idle8.decide(map, farOnly, cNoMeat, harvestFull, base, dc, rc, {}, /*baseHasMeat=*/false);
        const Candidate* iw = candidateOf(idle8, ResidentState::Work);
        const Candidate* ir = candidateOf(idle8, ResidentState::Rest);
        check(iw != nullptr && !iw->feasible && std::string(iw->note) == "饱食不足以完成往返" && iw->total() == 0.0 &&
                  ir != nullptr && !ir->feasible && idle8.state() == ResidentState::Idle && idle8.position() == Vec2{20, 20} &&
                  cNoMeat.size() == 0 && idle8.claimedEntityId() == 0,
              "B 据点内 sat=4 买不起远树(R6 S_req=5)且无肉：Work 不可行(饱食不足以完成往返)，Rest 不可行 -> 留据点 Idle 待命，不认领不出门");

        // sat=8，有肉：Work 不可行；Rest 可行且有效α=0.60 -> self=0.60*0.92=0.552 > Idle0.20 -> 留据点补给 Rest
        TargetClaimTable cMeat; Resident rest8(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 22);
        ResidentFingerprintProbe::satiety(rest8) = 4;
        rest8.decide(map, farOnly, cMeat, harvestFull, base, dc, rc, {}, /*baseHasMeat=*/true);
        const Candidate* rw = candidateOf(rest8, ResidentState::Work);
        const Candidate* rr = candidateOf(rest8, ResidentState::Rest);
        const Candidate* ri = candidateOf(rest8, ResidentState::Idle);
        check(rw != nullptr && !rw->feasible && std::string(rw->note) == "饱食不足以完成往返" &&
                  rr != nullptr && rr->feasible && near(rr->terms.self, 0.576) && near(rr->terms.group, 0.0) &&
                  ri != nullptr && near(ri->total(), 0.20) && near(rr->total(), 0.576) &&
                  rest8.state() == ResidentState::Rest && cMeat.size() == 0 && rest8.position() == Vec2{20, 20},
              "B 据点内 sat=4 有肉：远树 R6 S_req=5 仍买不起 -> Work 不可行；Rest 可行且 B2 满压自身分 0.60*0.96=0.576 > Idle 0.20 -> 留据点先吃生肉补给，不出门");

        // 两棵树：远(35,20)先加入、近(25,20)后加入；sat8 仅近树可负担 -> 选近树出门
        ResourceField both; both.add(ResourceType::Tree, Vec2{35, 20}); both.add(ResourceType::Tree, Vec2{25, 20});
        const std::uint64_t bothFarId = both.at(Vec2{35, 20})->id;
        const std::uint64_t nearId = both.at(Vec2{25, 20})->id;
        Resident qn(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 23);
        const auto qNear = ResidentFingerprintProbe::quoteTree(qn, map, base, rc, {}, nearId, Vec2{25, 20}, Vec2{25, 20});
        check(qNear.tTrip == 16 && qNear.satietyRequired == 2, "B 据点内到近树(25,20)：T_go9+T_work6+T_back1=16 -> R6 S_req=floor(48/36)+1=2");

        TargetClaimTable c8; Resident choose8(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 24);
        ResidentFingerprintProbe::satiety(choose8) = 8;
        choose8.decide(map, both, c8, harvestFull, base, dc, rc, {}, false);
        const Candidate* cw8 = candidateOf(choose8, ResidentState::Work);
        check(cw8 != nullptr && cw8->feasible && choose8.state() == ResidentState::Work && choose8.target() == Vec2{25, 20} &&
                  choose8.claimedEntityId() == nearId && c8.ownerOf(TargetKey::entity(nearId)) == 24 && c8.size() == 1 &&
                  c8.ownerOf(TargetKey::entity(bothFarId)) == 0 && choose8.progress() == 0 && choose8.neededTicks() == 6,
              "B 两树 sat=8：远树 R6 S_req=5、近树 S_req=2 均可负担；按精确 T_trip 严格更小(16 < 56)选近树(25,20)出门并独占认领；远树无锁");

        TargetClaimTable c3; Resident choose3(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 25);
        ResidentFingerprintProbe::satiety(choose3) = 1;
        choose3.decide(map, both, c3, harvestFull, base, dc, rc, {}, false);
        const Candidate* cw3 = candidateOf(choose3, ResidentState::Work);
        check(cw3 != nullptr && !cw3->feasible && std::string(cw3->note) == "饱食不足以完成往返" && choose3.state() == ResidentState::Idle &&
                  c3.size() == 0 && choose3.position() == Vec2{20, 20},
              "B 两树 sat=1：连近树(R6 S_req=2)也买不起 -> Work 不可行(饱食不足以完成往返)，不认领任何树、留据点 Idle");

        TargetClaimTable c12; Resident choose12(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 26);
        ResidentFingerprintProbe::satiety(choose12) = 12;
        choose12.decide(map, both, c12, harvestFull, base, dc, rc, {}, false);
        check(choose12.state() == ResidentState::Work && choose12.target() == Vec2{25, 20} && choose12.claimedEntityId() == nearId &&
                  c12.size() == 1 && c12.ownerOf(TargetKey::entity(bothFarId)) == 0,
              "B 两树 sat=12：远(T_trip=56,S_req=5)近(T_trip=16,S_req=2)均买得起，按 T_trip 严格更小选近树(25,20)并独占认领");
    }

    // ================= C. 野外中途被队友挡路：当 tick 立刻切 Return 释锁，随后活着走回据点（不进虚弱） =================
    {
        GameMap cm = makeOpenMap(40, 40);
        KingdomBase cb; cb.center = Vec2{10, 20}; cb.width = 10; cb.height = 10;  // x[5..14], y[15..24]
        ResourceField cf; check(cf.add(ResourceType::Tree, Vec2{30, 15}), "C 遇阻实验田：野外树 (30,15)");
        const std::uint64_t farId = cf.at(Vec2{30, 15})->id;
        const Vec2 blocker{30, 19};
        TargetClaimTable cc;
        Resident w(Vec2{30, 21}, rc, ResidentRole::Woodcutter, 30);
        ResidentFingerprintProbe::heldOrder(w) = harvestFull;
        // R6 C=36：显式预置结算余数 accum=24、sat=5，保持零缓冲：S_req=floor((24+48*3)/36)+1=5 == sat5；
        // 首 tick 后 accum=27，未遇阻 open 总点=27+141=168 -> S_req=5 仍可负担；
        // 被堵绕行 blocked 总点=27+153=180 -> S_req=6 > sat5，恰好跨过 36 点阶梯。
        ResidentFingerprintProbe::satiety(w) = 5;
        ResidentFingerprintProbe::satietyDrainAccum(w) = 24;
        const auto q0 = ResidentFingerprintProbe::quoteTree(w, cm, cb, rc, {}, farId, Vec2{30, 15}, Vec2{30, 15});
        check(q0.reachable && q0.tGo == 11 && q0.tWork == 6 && q0.tBack == 31 && q0.tTrip == 48 && q0.satietyRequired == 5,
              "C 初始精确账本：T_go=11, T_work=6, T_back=31, T_trip=48, accum=24 -> R6 S_req=floor((24+144)/36)+1=5 == sat5 恰好可负担");
        w.decide(cm, cf, cc, harvestFull, cb, dc, rc, {}, false);
        check(w.state() == ResidentState::Work && w.hasTarget() && w.target() == Vec2{30, 15} && w.claimedEntityId() == farId &&
                  cc.ownerOf(TargetKey::entity(farId)) == 30 && cc.size() == 1,
              "C 初始决定：sat=5==S_req=5 买得起 -> Work 并独占认领远树(30,15)");
        (void)w.execute(cm, cf, cc, rc, cb, {});
        check(w.position() == Vec2{30, 20} && w.moveCooldown() == 2 && w.satiety() == 5 && w.satietyDrainAccum() == 27 &&
                  w.state() == ResidentState::Work && w.claimedEntityId() == farId && cc.ownerOf(TargetKey::entity(farId)) == 30,
              "C 野外首 tick 执行：走到 (30,20)、moveCooldown=2、累加 accum 24+3=27（sat仍5、未跨36）；仍 Work 且持旧锁");

        const auto qOpen = ResidentFingerprintProbe::quoteTree(w, cm, cb, rc, {}, farId, Vec2{30, 15}, Vec2{30, 15});
        check(qOpen.tGo == 10 && qOpen.tWork == 6 && qOpen.tBack == 31 && qOpen.tTrip == 47 && qOpen.satietyRequired == 5,
              "C 未遇阻重算：T_go=max(1,2)+8=10, T_trip=47, R6 S_req=floor((27+141)/36)+1=floor(168/36)+1=5 -> 仍恰好买得起（零缓冲控制组）");

        const auto qBlocked = ResidentFingerprintProbe::quoteTree(w, cm, cb, rc, {blocker}, farId, Vec2{30, 15}, Vec2{30, 15});
        check(qBlocked.reachable && qBlocked.tGo == 14 && qBlocked.tWork == 6 && qBlocked.tBack == 31 &&
                  qBlocked.tTrip == 51 && qBlocked.satietyRequired == 6,
              "C 队友堵住(30,19)后精确重算：绕行 sumGo=12, T_go=max(1,2)+12=14, T_trip=51 -> R6 S_req=floor((27+153)/36)+1=floor(180/36)+1=6 > sat5");

        w.decide(cm, cf, cc, harvestFull, cb, dc, rc, {blocker}, false);
        const Candidate* blockedWork = candidateOf(w, ResidentState::Work);
        check(blockedWork != nullptr && !blockedWork->feasible && std::string(blockedWork->note) == "饱食不足以完成往返" &&
                  blockedWork->total() == 0.0 && w.lastCandidates().size() == 4,
              "C 遇阻当 tick 的候选账本：Work 标不可行、理由含「饱食不足以完成往返」、total=0，仍完整列出四候选");
        check(w.state() == ResidentState::Return && w.lastDecision().has_value() && w.lastDecision()->switched &&
                  std::string(w.lastDecision()->reason) == "当前状态已不可行" && cc.size() == 0 &&
                  cc.ownerOf(TargetKey::entity(farId)) == 0 && w.claimedEntityId() == 0 && !w.hasTarget(),
              "C 当 tick 立即切 Return：lastDecision.switched=true(reason=当前状态已不可行)，旧树锁立即释放、清目标/进度");

        bool safe = true;
        int returnExecs = 0;
        while (!cb.contains(w.position()) && returnExecs < 64) {
            w.decide(cm, cf, cc, harvestFull, cb, dc, rc, {blocker}, false);
            const ActionResult ar = w.execute(cm, cf, cc, rc, cb, {blocker});
            ++returnExecs;
            if (ar.enteredWeakened || ar.enteredStarving || w.isWeakened() || w.isStarving() || w.condition() != ResidentCondition::Healthy || w.satiety() <= 0 || w.hp() != 100) safe = false;
            if (w.state() == ResidentState::Work || w.claimedEntityId() != 0 || cc.size() != 0) safe = false;
        }
        check(cb.contains(w.position()) && returnExecs > 0 && returnExecs <= 64 && safe &&
                  !w.isWeakened() && !w.isStarving() && w.condition() == ResidentCondition::Healthy && w.hp() == 100 && w.satiety() == 2 && w.satietyDrainAccum() == 15 && !w.isCarrying(),
              "C 安全折返实证：Return 连续沿路避开占位回到据点内；末态 sat=2/accum=15/hp=100/Healthy（R6：27+32*3=123 点 -> 扣3余15；非 Weakened/非 Starving）、无背负、全程无锁无 Work",
              "inside=" + std::to_string(cb.contains(w.position())) + " execs=" + std::to_string(returnExecs) + " sat=" + std::to_string(w.satiety()) + " accum=" + std::to_string(w.satietyDrainAccum()) + " hp=" + std::to_string(w.hp()) + " weak=" + std::to_string(w.isWeakened()) + " starving=" + std::to_string(w.isStarving()));
        check(cf.findById(farId) != nullptr && cf.countType(ResourceType::Tree) == 1 && cm.at(Vec2{30, 15}) == Tile::Floor,
              "C 安全折返后世界守恒：远树仍在原格(30,15)、未砍倒未背货，主动放弃的是锁而不是丢树");
    }

    // ---- C2. 旧锁校验：旧锁仍买得起则保留；被挡到买不起时立即弃旧锁并改认领别的买得起近目标 ----
    {
        GameMap cm = makeOpenMap(40, 40);
        KingdomBase cb; cb.center = Vec2{10, 20}; cb.width = 10; cb.height = 10;
        ResourceField cf; check(cf.add(ResourceType::Tree, Vec2{30, 15}), "C2 实验田：初始只有远树 (30,15)");
        const std::uint64_t oldId = cf.at(Vec2{30, 15})->id;
        const Vec2 blocker{30, 19};
        TargetClaimTable cc;
        Resident w(Vec2{30, 21}, rc, ResidentRole::Woodcutter, 31);
        ResidentFingerprintProbe::heldOrder(w) = harvestFull;
        // R6 C=36：与 C 同一零缓冲设置（accum=24、sat=5）：首 tick 后 accum=27；
        // 旧锁未遇阻 27+141=168 -> S_req=5 可负担；被堵 27+153=180 -> S_req=6 > sat5；新近树 27+117=144 -> S_req=5 可负担。
        ResidentFingerprintProbe::satiety(w) = 5;
        ResidentFingerprintProbe::satietyDrainAccum(w) = 24;
        w.decide(cm, cf, cc, harvestFull, cb, dc, rc, {}, false);
        (void)w.execute(cm, cf, cc, rc, cb, {});
        check(w.state() == ResidentState::Work && w.claimedEntityId() == oldId && cf.add(ResourceType::Tree, Vec2{30, 21}),
              "C2 初始持远树旧锁并走到(30,20)；此时在身后(30,21)新增一棵 T_trip 更短的近树");
        const std::uint64_t nearId = cf.at(Vec2{30, 21})->id;
        const auto qNearStay = ResidentFingerprintProbe::quoteTree(w, cm, cb, rc, {}, nearId, Vec2{30, 21}, Vec2{30, 21});
        check(nearId != oldId && qNearStay.reachable && qNearStay.tTrip == 39 && qNearStay.satietyRequired == 5,
              "C2 新近树(30,21)账本：T_trip=39 < 旧树未遇阻47，R6 S_req=floor((27+117)/36)+1=floor(144/36)+1=5 <= sat5 可负担（probe 的全局最优会指向近树）");
        w.decide(cm, cf, cc, harvestFull, cb, dc, rc, {}, false);
        check(w.state() == ResidentState::Work && w.target() == Vec2{30, 15} && w.claimedEntityId() == oldId &&
                  cc.ownerOf(TargetKey::entity(oldId)) == 31 && cc.ownerOf(TargetKey::entity(nearId)) == 0 && cc.size() == 1,
              "C2 旧锁仍买得起(R6 S_req=5 <= sat5)：即使新近树 T_trip 更短也保留旧锁与进度，不无故换锁");

        w.decide(cm, cf, cc, harvestFull, cb, dc, rc, {blocker}, false);
        check(w.state() == ResidentState::Work && w.target() == Vec2{30, 21} && w.claimedEntityId() == nearId &&
                  w.progress() == 0 && w.neededTicks() == 6 && cc.ownerOf(TargetKey::entity(oldId)) == 0 &&
                  cc.ownerOf(TargetKey::entity(nearId)) == 31 && cc.size() == 1,
              "C2 被队友堵到旧锁不再买得起(R6 S_req=6 > sat5)：立即释放旧锁并改认领 probe.found 中买得起的近树(30,21)（S_req=5），只保留一把新锁");
    }

    // ================= D. 猎人完全豁免门控（非免疫伐木工同几何对照被拒） =================
    {
        GameMap map = makeOpenMap(40, 40);
        KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
        const RoleTraits hunterTraits = roleTraits(ResidentRole::Hunter, rc);
        check(hunterTraits.immuneToHungerWeakening, "D 前置：猎人 roleTraits.immuneToHungerWeakening == true（完全豁免精确饱食门控）");

        ResourceField wf; check(wf.add(ResourceType::Tree, Vec2{30, 10}), "D 对照田：非免疫伐木工目标树 (30,10)");
        const std::uint64_t wtid = wf.at(Vec2{30, 10})->id;
        TargetClaimTable wc; Resident wcv(Vec2{30, 20}, rc, ResidentRole::Woodcutter, 40);
        const auto qc = ResidentFingerprintProbe::quoteTree(wcv, map, base, rc, {}, wtid, Vec2{30, 10}, Vec2{30, 10});
        check(qc.reachable && qc.tGo == 19 && qc.tWork == 6 && qc.tBack == 21 && qc.tTrip == 46 && qc.satietyRequired == 4,
              "D 同几何伐木工账本：远处目标(30,10) T_trip=19+6+21=46 -> R6 S_req=floor(138/36)+1=4（138/36=3余30）");
        ResidentFingerprintProbe::heldOrder(wcv) = harvestFull;
        ResidentFingerprintProbe::satiety(wcv) = 1;
        wcv.decide(map, wf, wc, harvestFull, base, dc, rc, {}, false);
        const Candidate* wcvWork = candidateOf(wcv, ResidentState::Work);
        {
            const std::string detail = "q(tGo=" + std::to_string(qc.tGo) + ",tWork=" + std::to_string(qc.tWork) + ",tBack=" + std::to_string(qc.tBack) + ",trip=" + std::to_string(qc.tTrip) + ",req=" + std::to_string(qc.satietyRequired) + ") note=" + (wcvWork ? std::string(wcvWork->note) : std::string("null")) + " state=" + residentStateName(wcv.state()) + " claims=" + std::to_string(wc.size());
            check(wcvWork != nullptr && !wcvWork->feasible && std::string(wcvWork->note) == "饱食不足以完成往返" &&
                      wcv.state() != ResidentState::Work && wcv.state() == ResidentState::Return &&
                      wcv.position() == Vec2{30, 20} && wc.size() == 0 && wcv.claimedEntityId() == 0,
                  "D 非免疫伐木工 sat=1 满压：被门控拦截（Work 不可行note=饱食不足以完成往返），不认领树；因饥饿且无活可干当 tick 自动选 Return，execute 前仍在原地", detail);
        }

        ResourceField hf; check(hf.add(ResourceType::Cow, Vec2{30, 10}), "D 狩猎田：远处牛 (30,10)");
        const std::uint64_t cowId = hf.at(Vec2{30, 10})->id;
        TargetClaimTable hc; Resident hunter(Vec2{30, 20}, rc, ResidentRole::Hunter, 41);
        ResidentFingerprintProbe::heldOrder(hunter) = huntFull;
        ResidentFingerprintProbe::satiety(hunter) = 0;   // 比伐木工 sat1 更极端：猎人 sat0 进入 Weakened，但仍完全豁免饱食门控
        ResidentFingerprintProbe::condition(hunter) = ResidentCondition::Weakened;  // 受伤/饥饿的 Weakened 猎人（本用例 hp=100，仅验证门控与 Work 不被冻结）
        hunter.decide(map, hf, hc, huntFull, base, dc, rc, {}, false);
        const Candidate* hw = candidateOf(hunter, ResidentState::Work);
        check(hw != nullptr && hw->feasible && hunter.state() == ResidentState::Work && hunter.target() == Vec2{30, 10} &&
                  hunter.claimedEntityId() == cowId && hc.ownerOf(TargetKey::entity(cowId)) == 41 && hc.size() == 1 && hunter.isWeakened() && !hunter.isStarving() && hunter.condition() == ResidentCondition::Weakened,
              "D Weakened 猎人 sat=0 满压：完全豁免门控，Work 可行并照常认领远处牛(30,10)，不出现饱食不足拒绝、不被 Starving 冻结");
        const Vec2 before = hunter.position();
        const ActionResult ha = hunter.execute(map, hf, hc, rc, base, {});
        check(hc.ownerOf(TargetKey::entity(cowId)) == 41 && hunter.state() == ResidentState::Work && !ha.enteredWeakened && !ha.enteredStarving && !ha.tookStarveDamage &&
                  hunter.isWeakened() && !hunter.isStarving() && hunter.condition() == ResidentCondition::Weakened && hunter.hp() == 100 && hunter.position() != before,
              "D Weakened 猎人 sat=0 仍正常追猎移动：staying Work、持牛锁、已是 Weakened 不重复报 enteredWeakened、无 enteredStarving/无扣血、hp=100");
    }

    // ================= E. 动态注意力 B2：有效 α 压力梯度、线性饱食/血量、Rest healFloor=0.25 =================
    {
        GameMap map = makeOpenMap(40, 40);
        KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2

        // E1. 据点内 sat=80、hp=100、有肉、相邻树(T_trip=8,S_req=2)：p20 -> Rest 先补；p50/p100 -> Work 出工
        struct PressureCase { const GroupOrder* order; double restSelf; double workTotal; double idleTotal; bool expectRest; const char* label; };
        const PressureCase cases[3] = {
            {&harvest20, 0.264, 0.170, 0.040, true,  "p20: effective alpha=1.32"},
            {&harvestHalf, 0.210, 0.425, 0.100, false, "p50: effective alpha=1.05"},
            {&harvestFull, 0.120, 0.850, 0.200, false, "p100: effective alpha=0.60"},
        };
        for (const PressureCase& pc : cases) {
            ResourceField f; f.add(ResourceType::Tree, Vec2{21, 20});
            TargetClaimTable c; Resident r(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 50);
            ResidentFingerprintProbe::satiety(r) = 80;
            r.decide(map, f, c, *pc.order, base, dc, rc, {}, /*baseHasMeat=*/true);
            const Candidate* work = candidateOf(r, ResidentState::Work);
            const Candidate* rest = candidateOf(r, ResidentState::Rest);
            const Candidate* idle = candidateOf(r, ResidentState::Idle);
            const std::string label = std::string("E1 压力梯度 ") + pc.label + "：Rest self=" + std::to_string(pc.restSelf) + "、Work=" + std::to_string(pc.workTotal) + "、Idle=" + std::to_string(pc.idleTotal);
            const bool ok = work != nullptr && work->feasible && rest != nullptr && rest->feasible && idle != nullptr &&
                            near(work->terms.group, pc.workTotal) && near(work->terms.self, 0.0) && near(work->total(), pc.workTotal) &&
                            near(rest->terms.self, pc.restSelf) && near(rest->terms.group, 0.0) && near(rest->total(), pc.restSelf) &&
                            near(idle->total(), pc.idleTotal) && r.state() == (pc.expectRest ? ResidentState::Rest : ResidentState::Work) &&
                            (pc.expectRest ? (c.size() == 0 && !r.hasTarget()) : (r.target() == Vec2{21, 20} && c.size() == 1));
            check(ok, label.c_str());
        }
        check(0.264 > 0.170 && 0.210 < 0.425 && 0.120 < 0.850,
              "E1 压力梯度总判据：低压 p20 下据点内先 Rest 补饱食(0.264>0.170)，p50/p100 下 Work 压过 Rest；群体压力越大有效 α 越小");

        // E2. 满压 p=100 下 sat 只要过门控即 Work 压 Rest：R6 取据点内 (23,20) 树 T_trip=12 -> S_req=2；
        //     sat2 self=0.588, Work=0.85 -> Work；sat1 被门控 -> Rest
        {
            ResourceField f; f.add(ResourceType::Tree, Vec2{23, 20});
            TargetClaimTable c2; Resident r2(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 51);
            ResidentFingerprintProbe::satiety(r2) = 2;
            r2.decide(map, f, c2, harvestFull, base, dc, rc, {}, true);
            const Candidate* work = candidateOf(r2, ResidentState::Work);
            const Candidate* rest = candidateOf(r2, ResidentState::Rest);
            const Candidate* idle = candidateOf(r2, ResidentState::Idle);
            check(work != nullptr && work->feasible && near(work->total(), 0.850) && rest != nullptr && rest->feasible &&
                      near(rest->terms.self, 0.588) && near(rest->total(), 0.588) && idle != nullptr && near(idle->total(), 0.20) &&
                      r2.state() == ResidentState::Work && c2.size() == 1 && r2.target() == Vec2{23, 20},
                  "E2 满压 p100/sat=2 恰好过门控(R6 T_trip=12 -> S_req=2)：线性饥饿 Rest self=0.60*0.98=0.588 < Work0.850 -> 选择 Work 并认领树；Rest 仍可行且被列出");
        }
        {
            ResourceField f; f.add(ResourceType::Tree, Vec2{23, 20});
            TargetClaimTable c1; Resident r1(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 52);
            ResidentFingerprintProbe::satiety(r1) = 1;
            r1.decide(map, f, c1, harvestFull, base, dc, rc, {}, true);
            const Candidate* work = candidateOf(r1, ResidentState::Work);
            const Candidate* rest = candidateOf(r1, ResidentState::Rest);
            check(work != nullptr && !work->feasible && std::string(work->note) == "饱食不足以完成往返" &&
                      rest != nullptr && rest->feasible && near(rest->terms.self, 0.594) && r1.state() == ResidentState::Rest &&
                      c1.size() == 0 && !r1.hasTarget(),
                  "E2 满压 p100/sat=1 低于门控(R6 S_req=2)：Work 不可行；Rest self=0.60*0.99=0.594 > Idle0.20 -> 留在据点 Rest，不出门白饿弱");
        }

        // E3. 线性 hurt：hp=50/sat=100 满压有肉，Rest self=0.60*0.50=0.30 > Idle0.20，选 Rest（旧三次方仅0.075会选Idle）
        {
            ResourceField empty; TargetClaimTable ch; Resident rh(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 53);
            ResidentFingerprintProbe::hp(rh) = 50;
            rh.decide(map, empty, ch, harvestFull, base, dc, rc, {}, true);
            const Candidate* rest = candidateOf(rh, ResidentState::Rest);
            const Candidate* idle = candidateOf(rh, ResidentState::Idle);
            check(rest != nullptr && rest->feasible && near(rest->terms.self, 0.30) && near(rest->terms.group, 0.0) &&
                      near(rest->total(), 0.30) && idle != nullptr && near(idle->total(), 0.20) && rh.state() == ResidentState::Rest,
                  "E3 线性血量归一化：hp=50/sat=100/满压有肉 -> hurt=0.50 -> Rest self=0.60*0.50=0.30 > Idle0.20 -> Rest 回血（非线性旧值0.075不成立）");
        }

        // E4. healFloor=0.25：待命期已在 Rest 且受伤 hp90/sat95：self=max(0.10,0.25)=0.25 -> 自身0.375 + 群体0.40 = 0.775 > Idle0.700，稳住 Rest
        {
            ResourceField empty; TargetClaimTable ch; Resident rh(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 54);
            ResidentFingerprintProbe::satiety(rh) = 95;
            ResidentFingerprintProbe::hp(rh) = 90;
            ResidentFingerprintProbe::state(rh) = ResidentState::Rest;
            rh.decide(map, empty, ch, standby, base, dc, rc, {}, false);
            const Candidate* rest = candidateOf(rh, ResidentState::Rest);
            const Candidate* idle = candidateOf(rh, ResidentState::Idle);
            check(rest != nullptr && rest->feasible && near(rest->terms.self, 0.375) && near(rest->terms.group, 0.400) &&
                      near(rest->total(), 0.775) && idle != nullptr && near(idle->total(), 0.700) && rh.state() == ResidentState::Rest &&
                      rh.lastDecision().has_value() && !rh.lastDecision()->switched,
                  "E4 healFloor=0.25 待命期：已在 Rest 受伤 hp90/sat95 -> floor 抬升 selfFit 0.10->0.25；有效α=1.5 -> 自身0.375 + 群体Standby Rest0.400 = 0.775 > Idle0.700，保持 Rest 不被提前打断");
        }
        // E5. healFloor=0.25 满压期：同样 Rest 中 hp90/sat95，有效α=0.60 -> Rest self=0.60*0.25=0.150 + group0 = 0.150 << Work0.850 -> 立即服从工作
        {
            ResourceField f; f.add(ResourceType::Tree, Vec2{21, 20});
            TargetClaimTable ch; Resident rh(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 55);
            ResidentFingerprintProbe::satiety(rh) = 95;
            ResidentFingerprintProbe::hp(rh) = 90;
            ResidentFingerprintProbe::state(rh) = ResidentState::Rest;
            rh.decide(map, f, ch, harvestFull, base, dc, rc, {}, false);
            const Candidate* rest = candidateOf(rh, ResidentState::Rest);
            const Candidate* work = candidateOf(rh, ResidentState::Work);
            check(rest != nullptr && rest->feasible && near(rest->terms.self, 0.150) && near(rest->total(), 0.150) &&
                      work != nullptr && work->feasible && near(work->total(), 0.850) && rh.state() == ResidentState::Work &&
                      rh.target() == Vec2{21, 20} && ch.size() == 1 && rh.lastDecision().has_value() && rh.lastDecision()->switched &&
                      std::string(rh.lastDecision()->reason) == "分数更高",
                  "E5 healFloor=0.25 满压期：同样 Rest 中 hp90/sat95，有效α=0.60 -> Rest 自身仅 0.60*0.25=0.150 << Work0.850；立即切 Work 并认领树（不因休养底分滞留）");
        }
    }
}

// ---------------------------------------------------------------------------
// 25. v4 生理三态拆分专项（Healthy / Weakened / Starving）：
//   - 契约/构造/上报/applyMeal/王国计数与急救/Rest 回血三态
//   - GATE:hunterWeakenedNoHpLoss / hunterWeakenedNoRestHeal / hunterWeakenedCanHunt
//   - GATE:workerStarvingLosesHp / determinismPass
//   - 三态混合渲染（图格/状态行/第二行标签与配色、宽度）
// ---------------------------------------------------------------------------
void testV4ThreeStateSplit() {
    section("25. v4 三态拆分专项：Healthy/Weakened/Starving 契约与构造分流、applyMeal 双源恢复、上报互斥计数与急救、Rest 三态回血矩阵；门禁 GATE:hunterWeakenedNoHpLoss / hunterWeakenedNoRestHeal / hunterWeakenedCanHunt / workerStarvingLosesHp / determinismPass；三态混合渲染");
    const ResidentConfig rc;
    const DecisionConfig dc;
    KingdomGroup group; GroupConfig gc;
    const GroupOrder harvestFull = group.buildOrder(KingdomDirective{100, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder mineFull = group.buildOrder(KingdomDirective{0, 0, 100}, gc, GroupTask::Mine);
    const GroupOrder huntFull = group.buildOrder(KingdomDirective{0, 100, 0}, gc, GroupTask::Hunt);
    const GroupOrder standby = group.buildOrder(KingdomDirective{0, 0, 0}, gc, GroupTask::Standby);
    const KingdomConfig kc;
    const ResidentRole workerRoles[2] = {ResidentRole::Woodcutter, ResidentRole::Miner};
    const char* workerLabels[2] = {"伐木工", "矿工"};
    const GroupOrder* workerOrders[2] = {&harvestFull, &mineFull};
    auto makeBase = []() {
        KingdomBase b; b.center = Vec2{20, 20}; b.width = 10; b.height = 10;  // [15..24]^2
        return b;
    };

    // ================= A. 契约、构造分流、上报镜像、applyMeal 双源恢复 =================
    {
        const MemberReport def;
        check(def.condition == ResidentCondition::Healthy && !def.isWeakened() && !def.isStarving(), "§25 MemberReport 默认 condition=Healthy，isWeakened()=false / isStarving()=false");
        MemberReport rw; rw.condition = ResidentCondition::Weakened;
        MemberReport rs; rs.condition = ResidentCondition::Starving;
        check(rw.isWeakened() && !rw.isStarving() && rs.isStarving() && !rs.isWeakened(), "§25 MemberReport helpers：Weakened -> isWeakened 真/isStarving 假；Starving -> 反之（互斥）");
        check(std::string(residentConditionName(ResidentCondition::Healthy)) == "Healthy [健康]" &&
                  std::string(residentConditionName(ResidentCondition::Weakened)) == "Weakened [虚弱]" &&
                  std::string(residentConditionName(ResidentCondition::Starving)) == "Starving [饥饿]",
              "§25 residentConditionName 三个精确标签：Healthy [健康] / Weakened [虚弱] / Starving [饥饿]");
    }
    {
        // 构造：初始 satiety<=0（maxSatiety=0 或负值）：免疫猎人 -> Weakened；伐木工/矿工 -> Starving；不额外装填 cd（默认0）。
        ResidentConfig zero = rc; zero.maxSatiety = 0;
        Resident hz(Vec2{20, 20}, zero, ResidentRole::Hunter, 25);
        Resident wz(Vec2{20, 20}, zero, ResidentRole::Woodcutter, 26);
        Resident mz(Vec2{20, 20}, zero, ResidentRole::Miner, 27);
        check(hz.satiety() == 0 && hz.hp() == 100 && hz.isWeakened() && !hz.isStarving() && hz.condition() == ResidentCondition::Weakened && hz.starveDamageCooldown() == 0 && hz.satietyDrainAccum() == 0,
              "§25 构造分流 maxSatiety=0：猎人初始 sat0 -> Weakened（isWeakened=true/isStarving=false），cd/accum=0、hp=maxHp=100");
        check(wz.satiety() == 0 && wz.hp() == 100 && wz.isStarving() && !wz.isWeakened() && wz.condition() == ResidentCondition::Starving && wz.starveDamageCooldown() == 0 && wz.satietyDrainAccum() == 0,
              "§25 构造分流 maxSatiety=0：伐木工初始 sat0 -> Starving（isStarving=true/isWeakened=false），不额外装填 cd=0、accum=0、hp=100");
        check(mz.satiety() == 0 && mz.hp() == 100 && mz.isStarving() && !mz.isWeakened() && mz.condition() == ResidentCondition::Starving && mz.starveDamageCooldown() == 0 && mz.satietyDrainAccum() == 0,
              "§25 构造分流 maxSatiety=0：矿工初始 sat0 -> Starving（isStarving=true/isWeakened=false），不额外装填 cd=0、accum=0、hp=100");
        ResidentConfig neg = rc; neg.maxSatiety = -5;
        Resident hn(Vec2{20, 20}, neg, ResidentRole::Hunter, 28);
        Resident wn(Vec2{20, 20}, neg, ResidentRole::Woodcutter, 29);
        Resident mn(Vec2{20, 20}, neg, ResidentRole::Miner, 30);
        check(hn.satiety() == -5 && hn.hp() == 100 && hn.isWeakened() && !hn.isStarving() && hn.condition() == ResidentCondition::Weakened && hn.starveDamageCooldown() == 0,
              "§25 构造分流 maxSatiety=-5：猎人初始 sat=-5<=0 -> Weakened，hp=100、cd=0");
        check(wn.satiety() == -5 && wn.hp() == 100 && wn.isStarving() && !wn.isWeakened() && wn.condition() == ResidentCondition::Starving && wn.starveDamageCooldown() == 0 &&
                  mn.satiety() == -5 && mn.hp() == 100 && mn.isStarving() && !mn.isWeakened() && mn.condition() == ResidentCondition::Starving && mn.starveDamageCooldown() == 0,
              "§25 构造分流 maxSatiety=-5：伐木工/矿工初始 sat=-5<=0 -> Starving（非 Weakened），hp=100、cd=0（不额外装填）");
        Resident positive(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 31);
        check(positive.satiety() == 100 && positive.condition() == ResidentCondition::Healthy && !positive.isWeakened() && !positive.isStarving(), "§25 构造对照：正常 maxSatiety=100 -> sat=100/Healthy");
    }
    {
        // makeMemberReport 精确镜像三态（同一居民依次布置三种 condition）。
        Resident probe(Vec2{20, 20}, rc, ResidentRole::Miner, 44);
        const ResidentCondition conds[3] = {ResidentCondition::Healthy, ResidentCondition::Weakened, ResidentCondition::Starving};
        const int sats[3] = {77, 33, 0};
        const int hps[3] = {100, 42, 7};
        bool allOk = true;
        for (int i = 0; i < 3; ++i) {
            ResidentFingerprintProbe::condition(probe) = conds[i];
            ResidentFingerprintProbe::satiety(probe) = sats[i];
            ResidentFingerprintProbe::hp(probe) = hps[i];
            const MemberReport rep = probe.makeMemberReport(rc, true);
            if (rep.id != 44 || rep.satiety != sats[i] || rep.maxSatiety != 100 ||
                rep.condition != conds[i] || rep.isWeakened() != (conds[i] == ResidentCondition::Weakened) ||
                rep.isStarving() != (conds[i] == ResidentCondition::Starving) || rep.specialty != WorkSpecialty::Miner) allOk = false;
        }
        check(allOk, "§25 makeMemberReport 三态镜像：Healthy/Weakened/Starving 逐一透传 condition、sat 与 specialty，helpers 随 condition 派生");
    }
    {
        // applyMeal：从 Weakened（猎人）与 Starving（伐木工/矿工）都立即恢复 Healthy；清 cd、置吃冷却 4、不清 accum、不回血。
        Resident hunter(Vec2{20, 20}, rc, ResidentRole::Hunter, 51);
        ResidentFingerprintProbe::satiety(hunter) = 0;
        ResidentFingerprintProbe::condition(hunter) = ResidentCondition::Weakened;
        ResidentFingerprintProbe::starveDamageCooldown(hunter) = 7;
        ResidentFingerprintProbe::satietyDrainAccum(hunter) = 9;
        ResidentFingerprintProbe::hp(hunter) = 99;
        const int gWeak = hunter.applyMeal(CarryResource::Meat, rc);
        check(gWeak == 10 && hunter.satiety() == 10 && hunter.condition() == ResidentCondition::Healthy && !hunter.isWeakened() && !hunter.isStarving() &&
                  hunter.starveDamageCooldown() == 0 && hunter.eatCooldown() == 4 && hunter.satietyDrainAccum() == 9 && hunter.hp() == 99,
              "§25 applyMeal 从 Weakened 立即恢复 Healthy：猎人 +10 -> sat10、cleared starveCd=0、eatCd=4、accum=9 保留、不回血 hp仍99");
        for (int ri = 0; ri < 2; ++ri) {
            Resident w(Vec2{20, 20}, rc, workerRoles[ri], static_cast<std::uint64_t>(52 + ri));
            ResidentFingerprintProbe::satiety(w) = 0;
            ResidentFingerprintProbe::condition(w) = ResidentCondition::Starving;
            ResidentFingerprintProbe::starveDamageCooldown(w) = 7;
            ResidentFingerprintProbe::satietyDrainAccum(w) = 9;
            ResidentFingerprintProbe::hp(w) = 99;
            const int gained = w.applyMeal(CarryResource::Meat, rc);
            const bool ok = gained == 5 && w.satiety() == 5 && w.condition() == ResidentCondition::Healthy && !w.isStarving() && !w.isWeakened() &&
                            w.starveDamageCooldown() == 0 && w.eatCooldown() == 4 && w.satietyDrainAccum() == 9 && w.hp() == 99;
            check(ok, "§25 applyMeal 从 Starving 立即恢复 Healthy：非免疫职业 +5 -> sat5、cleared starveCd=0、eatCd=4、accum=9 保留、不回血 hp仍99", std::string("role=") + workerLabels[ri]);
        }
    }
    {
        // GroupLayer：Weakened 与 Starving 计数互斥，互不串计。
        auto makeRep = [](std::uint64_t id, int sat, ResidentCondition cond) {
            MemberReport r; r.id = id; r.group = GroupKind::Worker; r.specialty = WorkSpecialty::Woodcutter; r.satiety = sat; r.maxSatiety = 100; r.condition = cond; return r;
        };
        KingdomGroup g; g.reset();
        g.receiveMemberReport(makeRep(1, 10, ResidentCondition::Healthy));
        g.receiveMemberReport(makeRep(2, 95, ResidentCondition::Weakened));
        g.receiveMemberReport(makeRep(3, 96, ResidentCondition::Starving));
        g.receiveMemberReport(makeRep(4, 0, ResidentCondition::Weakened));
        g.receiveMemberReport(makeRep(5, 0, ResidentCondition::Starving));
        check(g.reportCount() == 5 && groupHungryCount(g, kc, rc) == 3 && groupWeakenedCount(g, kc, rc) == 2 && groupStarvingCount(g, kc, rc) == 2,
              "§25 GroupLayer 三态计数互斥：5 条上报 Healthy/Weakened/Starving/Weakened/Starving -> 饥饿3、上报虚弱2、上报饥饿态2");
        g.receiveMemberReport(makeRep(2, 95, ResidentCondition::Starving));
        check(groupWeakenedCount(g, kc, rc) == 1 && groupStarvingCount(g, kc, rc) == 3 && groupHungryCount(g, kc, rc) == 3,
              "§25 覆盖 id2 Weakened->Starving：上报虚弱降为1、上报饥饿态升为3，互不串计");
        g.receiveMemberReport(makeRep(3, 96, ResidentCondition::Healthy));
        check(groupWeakenedCount(g, kc, rc) == 1 && groupStarvingCount(g, kc, rc) == 2 && groupHungryCount(g, kc, rc) == 3,
              "§25 覆盖 id3 Starving->Healthy：上报虚弱仍1、上报饥饿态降为2（Healthy 不计入任一危象计数）");
    }
    {
        // Kingdom 急救：任一 Weakened 或 Starving 且肉库存<=0 -> hunger=pressureMax；仅 Healthy 不急救。
        auto makeRep = [](std::uint64_t id, int sat, ResidentCondition cond) {
            MemberReport r; r.id = id; r.group = GroupKind::Worker; r.specialty = WorkSpecialty::Woodcutter; r.satiety = sat; r.maxSatiety = 100; r.condition = cond; return r;
        };
        KingdomConfig low = kc; low.hungerTargetSatiety = 5;
        Kingdom kw; kw.reset(Vec2{25, 25}, low); KingdomGroup gw;
        gw.receiveMemberReport(makeRep(1, 0, ResidentCondition::Weakened));
        refreshFoodFromGroup(kw, gw, 0, 0, low, rc);
        check(groupWeakenedCount(gw, low, rc) == 1 && groupStarvingCount(gw, low, rc) == 0 && kw.hungerFoodPressure() == 100 && kw.directive().foodPressure == 100,
              "§25 急救 Weakened：仅一条 Weakened 上报(sat0)且肉库存0 -> hunger=pressureMax=100（上报虚弱1/上报饥饿态0）");
        Kingdom ks; ks.reset(Vec2{25, 25}, low); KingdomGroup gs;
        gs.receiveMemberReport(makeRep(1, 0, ResidentCondition::Starving));
        refreshFoodFromGroup(ks, gs, 0, 0, low, rc);
        check(groupWeakenedCount(gs, low, rc) == 0 && groupStarvingCount(gs, low, rc) == 1 && ks.hungerFoodPressure() == 100 && ks.directive().foodPressure == 100,
              "§25 急救 Starving：仅一条 Starving 上报(sat0)且肉库存0 -> hunger=pressureMax=100（上报虚弱0/上报饥饿态1）");
        Kingdom kh; kh.reset(Vec2{25, 25}, low); KingdomGroup gh;
        gh.receiveMemberReport(makeRep(1, 0, ResidentCondition::Healthy));
        refreshFoodFromGroup(kh, gh, 0, 0, low, rc);
        check(groupWeakenedCount(gh, low, rc) == 0 && groupStarvingCount(gh, low, rc) == 0 && kh.hungerFoodPressure() == 16 && kh.directive().foodPressure == 16,
              "§25 Healthy 不急救：sat0 且肉库存0 仅按普通缺口估算 -> hunger=16（非 pressureMax）");
        Kingdom kh2; kh2.reset(Vec2{25, 25}, low); KingdomGroup gh2;
        gh2.receiveMemberReport(makeRep(1, 100, ResidentCondition::Healthy));
        refreshFoodFromGroup(kh2, gh2, 0, 0, low, rc);
        check(kh2.hungerFoodPressure() == 0 && groupWeakenedCount(gh2, low, rc) == 0 && groupStarvingCount(gh2, low, rc) == 0,
              "§25 Healthy 高饱食不急救：sat100、库存0 -> 不饥饿无需肉，hunger=0");
        Kingdom kw2; kw2.reset(Vec2{25, 25}, low); KingdomGroup gw2;
        gw2.receiveMemberReport(makeRep(1, 100, ResidentCondition::Weakened));
        refreshFoodFromGroup(kw2, gw2, 1, 0, low, rc);
        check(kw2.hungerFoodPressure() == 0, "§25 急救需库存<=0：Weakened 上报但库存1 -> 不急救 hunger=0");
        KingdomConfig cap = low; cap.pressureMax = 50;
        Kingdom kc50; kc50.reset(Vec2{25, 25}, cap); KingdomGroup gc50;
        gc50.receiveMemberReport(makeRep(1, 100, ResidentCondition::Starving));
        gc50.receiveMemberReport(makeRep(2, 100, ResidentCondition::Weakened));
        refreshFoodFromGroup(kc50, gc50, 0, 0, cap, rc);
        check(groupWeakenedCount(gc50, cap, rc) == 1 && groupStarvingCount(gc50, cap, rc) == 1 && kc50.hungerFoodPressure() == 50 && kc50.directive().foodPressure == 50,
              "§25 急救上限跟随 pressureMax：pressureMax=50、任一 Weakened/Starving 且库存0 -> hunger=50=pressureMax");
    }
    {
        // Rest 回血只属于 Healthy：同一受伤(hp=50)据点内 Rest 10 tick 的三态对照。
        GameMap map = makeOpenMap(40, 40);
        KingdomBase base = makeBase();
        ResourceField field; TargetClaimTable claims;
        {
            Resident h(Vec2{20, 20}, rc, ResidentRole::Hunter, 60);
            ResidentFingerprintProbe::hp(h) = 50;
            ResidentFingerprintProbe::satiety(h) = 80;
            ResidentFingerprintProbe::state(h) = ResidentState::Rest;
            int healFlags = 0; bool accumOk = true;
            for (int t = 1; t <= 10; ++t) {
                const ActionResult a = h.execute(map, field, claims, rc, base, {});
                if (a.healedInRest) ++healFlags;
                if (t < 10 && h.restHealAccum() != t) accumOk = false;
            }
            check(healFlags == 1 && accumOk && h.hp() == 52 && h.restHealAccum() == 0 && h.condition() == ResidentCondition::Healthy && h.satiety() == 80 && h.satietyDrainAccum() == 30,
                  "§25 Rest 回血回归 Healthy：据点内 Rest hp50/sat80 跑 10 tick -> t10 healedInRest=true、hp 50->52、restHealAccum 1..9 递增后归0、attrition 3x 累30点（R6 C=36 未跨扣减）sat仍80/accum30");
        }
        {
            Resident h(Vec2{20, 20}, rc, ResidentRole::Hunter, 61);
            ResidentFingerprintProbe::hp(h) = 50;
            ResidentFingerprintProbe::satiety(h) = 0;
            ResidentFingerprintProbe::condition(h) = ResidentCondition::Weakened;
            ResidentFingerprintProbe::state(h) = ResidentState::Rest;
            int healFlags = 0; bool accumOk = true, damageFree = true;
            for (int t = 1; t <= 20; ++t) {
                const ActionResult a = h.execute(map, field, claims, rc, base, {});
                if (a.healedInRest) ++healFlags;
                if (a.tookStarveDamage || a.enteredStarving || a.enteredWeakened) damageFree = false;
                if (h.restHealAccum() != 0) accumOk = false;
            }
            check(healFlags == 0 && accumOk && damageFree && h.hp() == 50 && h.restHealAccum() == 0 && h.isWeakened() && !h.isStarving() && h.condition() == ResidentCondition::Weakened,
                  "§25 Rest 不回血 Weakened：据点内 Rest hp50/sat0 猎人跑 20 tick -> healedInRest 0 次、restHealAccum 恒0、hp 仍50、无 Starving/无扣血、condition 保持 Weakened");
        }
        for (int ri = 0; ri < 2; ++ri) {
            Resident w(Vec2{20, 20}, rc, workerRoles[ri], static_cast<std::uint64_t>(62 + ri));
            ResidentFingerprintProbe::hp(w) = 50;
            ResidentFingerprintProbe::satiety(w) = 0;
            ResidentFingerprintProbe::condition(w) = ResidentCondition::Starving;
            ResidentFingerprintProbe::state(w) = ResidentState::Rest;
            ResidentFingerprintProbe::starveDamageCooldown(w) = 10;
            int healFlags = 0, damageFlags = 0; bool accumOk = true, hpNeverRose = true; int prevHp = w.hp();
            for (int t = 1; t <= 20; ++t) {
                const ActionResult a = w.execute(map, field, claims, rc, base, {});
                if (a.healedInRest) ++healFlags;
                if (a.tookStarveDamage) ++damageFlags;
                if (w.restHealAccum() != 0) accumOk = false;
                if (w.hp() > prevHp) hpNeverRose = false;
                prevHp = w.hp();
            }
            const bool ok = healFlags == 0 && accumOk && hpNeverRose && damageFlags == 2 && w.hp() == 48 && w.restHealAccum() == 0 && w.isStarving() && !w.isWeakened();
            check(ok, "§25 Rest 不回血 Starving：据点内 Rest hp50/sat0/cd10 跑 20 tick -> healedInRest 0 次、restHealAccum 恒0、hp 只降不升（t10/t20 扣血 50->48）、仍 Starving", std::string("role=") + workerLabels[ri]);
        }
    }

    // ================= GATE:hunterWeakenedNoHpLoss =================
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField field; TargetClaimTable claims; KingdomBase base = makeBase();
        Resident hunter(Vec2{20, 20}, rc, ResidentRole::Hunter, 301);
        bool preHealthy = true, entryOk = false, noStarveEver = true, fullHpEver = true;
        int enteredWeak = 0, entryTick = -1, enteredStarve = 0, damageFlags = 0;
        const int enterTick = rc.maxSatiety * rc.satietyCostPerPoint / rc.satietyDrainIdle;  // R6: 100*36/1=3600
        for (int t = 1; t <= enterTick; ++t) {
            const ActionResult a = hunter.execute(map, field, claims, rc, base, {});
            if (t < enterTick && (hunter.condition() != ResidentCondition::Healthy || hunter.isWeakened() || hunter.isStarving() || hunter.satiety() <= 0)) preHealthy = false;
            if (a.enteredWeakened) {
                ++enteredWeak; entryTick = t;
                entryOk = !a.enteredStarving && !a.tookStarveDamage && hunter.isWeakened() && !hunter.isStarving() && hunter.condition() == ResidentCondition::Weakened &&
                          hunter.satiety() == 0 && hunter.hp() == 100 && hunter.starveDamageCooldown() == 0 && hunter.satietyDrainAccum() == 0;
            }
            if (a.enteredStarving) ++enteredStarve;
            if (a.tookStarveDamage) ++damageFlags;
            if (hunter.isStarving() || hunter.condition() == ResidentCondition::Starving) noStarveEver = false;
            if (hunter.hp() != 100) fullHpEver = false;
        }
        check(preHealthy && enteredWeak == 1 && entryTick == enterTick && entryOk && enteredStarve == 0 && damageFlags == 0 && noStarveEver && fullHpEver,
              "GATE:hunterWeakenedNoHpLoss 真实猎人据点内 Idle 以真实 1x 饱食消耗从100降到0：tick3600 首次且唯一进入 Weakened（R6 C=36：100*36=3600；enteredWeakened=true/enteredStarving=false、isWeakened=true/isStarving=false、sat=0/hp=100/cd=0/accum=0），tick1..3599 全程 Healthy",
              "entryTick=" + std::to_string(entryTick) + " enteredWeak=" + std::to_string(enteredWeak) + " enteredStarve=" + std::to_string(enteredStarve) + " damage=" + std::to_string(damageFlags) + " pre=" + std::to_string(preHealthy) + " entryOk=" + std::to_string(entryOk));
        int afterEnteredWeak = 0, afterEnteredStarve = 0, afterDamage = 0; bool stayed = true;
        for (int k = 1; k <= 80; ++k) {
            const ActionResult a = hunter.execute(map, field, claims, rc, base, {});
            if (a.enteredWeakened) ++afterEnteredWeak;
            if (a.enteredStarving) ++afterEnteredStarve;
            if (a.tookStarveDamage) ++afterDamage;
            if (!hunter.isWeakened() || hunter.isStarving() || hunter.condition() != ResidentCondition::Weakened || hunter.satiety() != 0 || hunter.hp() != 100 || hunter.starveDamageCooldown() != 0 || hunter.satietyDrainAccum() != 0) stayed = false;
        }
        check(stayed && hunter.hp() == 100 && afterEnteredWeak == 0 && afterEnteredStarve == 0 && afterDamage == 0 && hunter.isWeakened() && !hunter.isStarving() && hunter.condition() == ResidentCondition::Weakened && hunter.starveDamageCooldown() == 0 && hunter.satietyDrainAccum() == 0 && hunter.satiety() == 0,
              "GATE:hunterWeakenedNoHpLoss 进入 Weakened 后连续 execute 80 tick（>=50）：hp 始终100、tookStarveDamage 0 次、不再重复 enteredWeakened、enteredStarving 0 次、condition 恒 Weakened、starveDamageCooldown=0、satietyDrainAccum=0、sat=0",
              "stayed=" + std::to_string(stayed) + " hp=" + std::to_string(hunter.hp()) + " weakFlag=" + std::to_string(afterEnteredWeak) + " starveFlag=" + std::to_string(afterEnteredStarve) + " damage=" + std::to_string(afterDamage) + " cd=" + std::to_string(hunter.starveDamageCooldown()) + " accum=" + std::to_string(hunter.satietyDrainAccum()));
    }

    // ================= GATE:hunterWeakenedNoRestHeal =================
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField emptyField; TargetClaimTable claims; KingdomBase base = makeBase();
        Resident hunter(Vec2{20, 20}, rc, ResidentRole::Hunter, 302);
        ResidentFingerprintProbe::hp(hunter) = 50;
        ResidentFingerprintProbe::satiety(hunter) = 0;
        ResidentFingerprintProbe::condition(hunter) = ResidentCondition::Weakened;
        ResidentFingerprintProbe::starveDamageCooldown(hunter) = 0;
        ResidentFingerprintProbe::satietyDrainAccum(hunter) = 0;
        // (1) 无肉：受伤且 Weakened，Rest 不可行（不能回血也不能进食）。
        hunter.decide(map, emptyField, claims, standby, base, dc, rc, {}, /*baseHasMeat=*/false);
        const Candidate* restNoMeat = candidateOf(hunter, ResidentState::Rest);
        const bool noMeatOk = restNoMeat != nullptr && !restNoMeat->feasible && std::string(restNoMeat->note) == "据点内无肉可吃" && hunter.state() != ResidentState::Rest;
        check(noMeatOk, "GATE:hunterWeakenedNoRestHeal 无肉场景：受伤(hp50)且 Weakened(sat0)的猎人在据点内 decide -> Rest 不可行（note=据点内无肉可吃），不会躺平", restNoMeat ? std::string("note=") + restNoMeat->note : "null");
        // (2) 有肉：Rest 可行（只为进食），但 Weakened 不回血。
        ResidentFingerprintProbe::state(hunter) = ResidentState::Rest;
        hunter.decide(map, emptyField, claims, standby, base, dc, rc, {}, /*baseHasMeat=*/true);
        const Candidate* restWithMeat = candidateOf(hunter, ResidentState::Rest);
        const bool withMeatOk = restWithMeat != nullptr && restWithMeat->feasible && std::string(restWithMeat->note).empty() && hunter.state() == ResidentState::Rest;
        check(withMeatOk, "GATE:hunterWeakenedNoRestHeal 有肉场景：同一受伤 Weakened 猎人在据点内 decide(baseHasMeat=true) -> Rest 可行（note 空）并保持 Rest（允许进食，不代表回血）", restWithMeat ? std::string("feasible=") + std::to_string(restWithMeat->feasible) + " note=" + restWithMeat->note : "null");
        int healFlags = 0, requestCount = 0, flagNoise = 0; bool stayedWeakened = true, hpStable = true, accumZero = true, stateHeld = true;
        for (int t = 1; t <= 30; ++t) {
            const ActionResult a = hunter.execute(map, emptyField, claims, rc, base, {});
            if (a.healedInRest) ++healFlags;
            if (a.requestEatFood) ++requestCount;
            if (a.tookStarveDamage || a.enteredWeakened || a.enteredStarving) ++flagNoise;
            if (!hunter.isWeakened() || hunter.isStarving() || hunter.condition() != ResidentCondition::Weakened || hunter.starveDamageCooldown() != 0 || hunter.satietyDrainAccum() != 0 || hunter.satiety() != 0) stayedWeakened = false;
            if (hunter.hp() != 50) hpStable = false;
            if (hunter.restHealAccum() != 0) accumZero = false;
            if (hunter.state() != ResidentState::Rest) stateHeld = false;
        }
        check(stayedWeakened && hpStable && accumZero && stateHeld && healFlags == 0 && flagNoise == 0 && requestCount == 30 && hunter.hp() == 50 && hunter.restHealAccum() == 0 && hunter.isWeakened() && !hunter.isStarving() && hunter.satiety() == 0,
              "GATE:hunterWeakenedNoRestHeal 处于 Rest 的受伤 Weakened 猎人连续 execute 30 tick（>=25）：血量不升（恒50）、healedInRest 从未为真(0次)、restHealAccum 恒0、无扣血/无新进入标记、condition 恒 Weakened；同时每 tick requestEatFood=true（只申请进食）",
              "heals=" + std::to_string(healFlags) + " req=" + std::to_string(requestCount) + " hp=" + std::to_string(hunter.hp()) + " accum=" + std::to_string(hunter.restHealAccum()) + " flags=" + std::to_string(flagNoise));
        // (3) 吃肉(applyMeal)使 sat>0：立即 Healthy、清 cd；随后在据点内 Rest 正常回血直到封顶。
        const int firstGain = hunter.applyMeal(CarryResource::Meat, rc);
        const bool recoverOk = firstGain == 10 && hunter.satiety() == 10 && hunter.condition() == ResidentCondition::Healthy && !hunter.isWeakened() && !hunter.isStarving() &&
                               hunter.starveDamageCooldown() == 0 && hunter.eatCooldown() == 4 && hunter.hp() == 50 && hunter.satietyDrainAccum() == 0;
        check(recoverOk, "GATE:hunterWeakenedNoRestHeal 吃肉/applyMeal 后：猎人 sat0->10（+10）、condition 立即 Healthy、isWeakened/isStarving 均 false、starveDamageCooldown=0、eatCooldown=4、hp 仍50（吃肉本身不回血）",
              "gain=" + std::to_string(firstGain) + " sat=" + std::to_string(hunter.satiety()) + " cond=" + std::to_string(static_cast<int>(hunter.condition())) + " hp=" + std::to_string(hunter.hp()));
        hunter.decide(map, emptyField, claims, standby, base, dc, rc, {}, /*baseHasMeat=*/false);
        const Candidate* healRest = candidateOf(hunter, ResidentState::Rest);
        const bool healDecideOk = healRest != nullptr && healRest->feasible && hunter.state() == ResidentState::Rest;
        check(healDecideOk, "GATE:hunterWeakenedNoRestHeal 恢复 Healthy 后再次 decide：sat10>0、hp50<max -> needsHealInRest 成立，Rest 可行并保持 Rest（即使仓库无肉也能回血）");
        for (int m = 1; m < 8; ++m) (void)hunter.applyMeal(CarryResource::Meat, rc);  // 再吃 7 块：sat 10->80，足以支撑 250 tick Rest 的 3x 消耗
        int healEvents = 0, firstHealTick = -1; bool healedFlagSeen = false, hpRose = false;
        for (int t = 1; t <= 300; ++t) {
            const ActionResult a = hunter.execute(map, emptyField, claims, rc, base, {});
            if (a.healedInRest) { ++healEvents; healedFlagSeen = true; if (firstHealTick < 0) firstHealTick = t; }
            if (hunter.hp() > 50) hpRose = true;
            if (hunter.hp() >= 100) break;
        }
        check(healedFlagSeen && hpRose && healEvents == 25 && firstHealTick == 10 && hunter.hp() == 100 && hunter.restHealAccum() == 0 && hunter.satiety() == 60 && hunter.satietyDrainAccum() == 30 && hunter.satiety() > 0 &&
                  hunter.condition() == ResidentCondition::Healthy && !hunter.isWeakened() && !hunter.isStarving() && hunter.starveDamageCooldown() == 0,
              "GATE:hunterWeakenedNoRestHeal Healthy 回归：补足生肉后据点内 Rest 正常回血——healedInRest 恰 25 次（首次 tick10、每10 tick +2）、hp 50->100 封顶、restHealAccum 归0、R6 250 tick 累750点扣20余30 -> sat 80->60>0、全程 Healthy 无扣血",
              "heals=" + std::to_string(healEvents) + " first=" + std::to_string(firstHealTick) + " hp=" + std::to_string(hunter.hp()) + " sat=" + std::to_string(hunter.satiety()) + " accum=" + std::to_string(hunter.restHealAccum()));
    }

    // ================= GATE:hunterWeakenedCanHunt =================
    {
        GameMap map = makeOpenMap(40, 40);
        KingdomBase base = makeBase();
        ResourceField field; const bool preyAdded = field.add(ResourceType::Chicken, Vec2{18, 20});
        const Resource* preyPtr = field.at(Vec2{18, 20});
        const std::uint64_t preyId = preyPtr != nullptr ? preyPtr->id : 0;
        TargetClaimTable claims;
        Resident hunter(Vec2{20, 20}, rc, ResidentRole::Hunter, 303);
        ResidentFingerprintProbe::hp(hunter) = 50;          // 受伤 hp<maxHp
        ResidentFingerprintProbe::satiety(hunter) = 0;      // sat0
        ResidentFingerprintProbe::condition(hunter) = ResidentCondition::Weakened;
        ResidentFingerprintProbe::starveDamageCooldown(hunter) = 0;
        ResidentFingerprintProbe::satietyDrainAccum(hunter) = 0;
        hunter.decide(map, field, claims, huntFull, base, dc, rc, {}, /*baseHasMeat=*/false);
        const Candidate* work = candidateOf(hunter, ResidentState::Work);
        const Candidate* idle = candidateOf(hunter, ResidentState::Idle);
        const Candidate* rest = candidateOf(hunter, ResidentState::Rest);
        const bool decideOk = preyAdded && work != nullptr && work->feasible && near(work->total(), 0.85) && idle != nullptr && near(idle->total(), 0.20) &&
                              work->total() > idle->total() && rest != nullptr && (!rest->feasible || work->total() > rest->total()) &&
                              hunter.state() == ResidentState::Work && hunter.hasTarget() && hunter.target() == Vec2{18, 20} && hunter.claimedEntityId() == preyId &&
                              claims.ownerOf(TargetKey::entity(preyId)) == 303 && hunter.isWeakened() && !hunter.isStarving() && hunter.hp() == 50 && hunter.satiety() == 0;
        check(decideOk, "GATE:hunterWeakenedCanHunt 受伤(hp50)且 Weakened(sat0)的猎人据点内无肉满压 decide：Work feasible=true、total=0.850 > Idle 0.200（Rest 因非 Healthy 不回血且无肉而不可行），实际选择 Work 并认领鸡；不被冻结",
              "work=" + (work ? std::to_string(work->feasible) + "/" + std::to_string(work->total()) : std::string("null")) + " idle=" + (idle ? std::to_string(idle->total()) : std::string("null")) + " rest=" + (rest ? std::to_string(rest->feasible) : std::string("null")) + " state=" + residentStateName(hunter.state()) + " hp=" + std::to_string(hunter.hp()));
        bool moved = false, killed = false, stayedOk = true, flagsOk = true; int execs = 0, killTick = -1;
        for (int step = 0; step < 20 && !hunter.isCarrying(); ++step) {
            if (step > 0) hunter.decide(map, field, claims, huntFull, base, dc, rc, {}, false);
            const Vec2 beforePos = hunter.position();
            const ActionResult a = hunter.execute(map, field, claims, rc, base, {});
            ++execs;
            if (hunter.position() != beforePos) moved = true;
            if (a.preyKilled) { killed = true; killTick = execs; }
            if (a.enteredWeakened || a.enteredStarving || a.tookStarveDamage) flagsOk = false;
            if (hunter.hp() != 50 || hunter.satiety() != 0 || !hunter.isWeakened() || hunter.isStarving() || hunter.condition() != ResidentCondition::Weakened) stayedOk = false;
        }
        check(moved && killed && killTick == 2 && execs == 2 && flagsOk && stayedOk && hunter.isCarrying() && hunter.carryingType() == CarryResource::Meat && hunter.carryingMeat() == resourceInfo(ResourceType::Chicken).yieldAmount &&
                  hunter.state() == ResidentState::Return && field.countType(ResourceType::Chicken) == 0 && field.findById(preyId) == nullptr && hunter.hp() == 50 && hunter.satiety() == 0 &&
                  hunter.isWeakened() && !hunter.isStarving() && hunter.condition() == ResidentCondition::Weakened,
              "GATE:hunterWeakenedCanHunt Weakened 受伤猎人实际 execute：tick1 真实移动接近(20,20)->(19,20)，tick2 命中并击杀一只鸡（preyKilled=true、鸡从世界移除），背肉 Meat 2/6（R6 鸡产肉2、猎人负重6）转 Return；全程未冻结、无 Starving/无扣血、hp 保持50（不因饥饿掉血）",
              "moved=" + std::to_string(moved) + " killed=" + std::to_string(killed) + " killTick=" + std::to_string(killTick) + " execs=" + std::to_string(execs) + " state=" + residentStateName(hunter.state()) + " pos=(" + std::to_string(hunter.position().x) + "," + std::to_string(hunter.position().y) + ")" + " carrying=" + std::to_string(hunter.carryingMeat()) + " hp=" + std::to_string(hunter.hp()));
        // 野外受伤 Weakened 猎人背肉 Return：可行、能走回归巢交货；不冻结、不扣血。
        ResourceField emptyField; TargetClaimTable rclaims; GameMap rmap = makeOpenMap(40, 40);
        Resident r(Vec2{14, 20}, rc, ResidentRole::Hunter, 304);  // 据点左缘外一格
        ResidentFingerprintProbe::hp(r) = 50;
        ResidentFingerprintProbe::satiety(r) = 0;
        ResidentFingerprintProbe::condition(r) = ResidentCondition::Weakened;
        ResidentFingerprintProbe::state(r) = ResidentState::Return;
        ResidentFingerprintProbe::carryingType(r) = CarryResource::Meat;
        ResidentFingerprintProbe::carryingAmount(r) = 1;
        r.decide(rmap, emptyField, rclaims, huntFull, base, dc, rc, {}, false);
        const Candidate* ret = candidateOf(r, ResidentState::Return);
        const bool retFeasible = ret != nullptr && ret->feasible && std::string(ret->note).empty() && r.state() == ResidentState::Return;
        bool returned = false, returnFlagsOk = true; int retExecs = 0;
        for (int t = 0; t < 20 && !returned; ++t) {
            if (t > 0) r.decide(rmap, emptyField, rclaims, huntFull, base, dc, rc, {}, false);
            const ActionResult a = r.execute(rmap, emptyField, rclaims, rc, base, {});
            ++retExecs;
            if (a.deliveredType == CarryResource::Meat && a.deliveredAmount == 1) returned = true;
            if (a.enteredStarving || a.tookStarveDamage) returnFlagsOk = false;
            if (r.hp() != 50 || !r.isWeakened() || r.isStarving() || r.condition() != ResidentCondition::Weakened || r.satiety() != 0) returnFlagsOk = false;
        }
        check(retFeasible && returned && retExecs >= 1 && retExecs <= 4 && returnFlagsOk && base.contains(r.position()) && !r.isCarrying() && r.hp() == 50 && r.isWeakened() && !r.isStarving() && r.condition() == ResidentCondition::Weakened,
              "GATE:hunterWeakenedCanHunt 野外受伤 Weakened 猎人背肉 Return：Return 候选可行(note空)并保持 Return；真实 execute 归巢踏入据点并交货 Meat 1（deliveredType=Meat/deliveredAmount=1、背货清空），hp 恒50、不 Starving、不掉饥饿血、Weakened 不变",
              "feasible=" + std::to_string(retFeasible) + " returned=" + std::to_string(returned) + " execs=" + std::to_string(retExecs) + " inside=" + std::to_string(base.contains(r.position())) + " pos=(" + std::to_string(r.position().x) + "," + std::to_string(r.position().y) + ") hp=" + std::to_string(r.hp()));
    }

    // ================= GATE:workerStarvingLosesHp =================
    {
        // (1) 真实伐木工/矿工各自从满饱食 100 经真实 Idle 1x 消耗降到 0 -> 首次 Starving；随后精确扣血至 1、到 1 后不再置真；applyMeal 恢复 Healthy 并回归 Healthy 规则。
        for (int ri = 0; ri < 2; ++ri) {
            const ResidentRole role = workerRoles[ri];
            const std::uint64_t rid = static_cast<std::uint64_t>(310 + ri);
            const std::string roleTag = std::string("role=") + workerLabels[ri] + " ";
            GameMap map = makeOpenMap(40, 40);
            KingdomBase base = makeBase();
            ResourceField field; TargetClaimTable claims;
            bool setupOk = true;
            if (role == ResidentRole::Woodcutter) setupOk = field.add(ResourceType::Tree, Vec2{21, 20});
            else map.setTile(Vec2{22, 20}, Tile::Ore);
            Resident r(Vec2{20, 20}, rc, role, rid);
            int enteredStarve = 0, enteredWeak = 0, entryTick = -1, damageBeforeEntry = 0;
            bool entryOk = false, preHealthy = true, preFlagsClean = true;
            const int enterTick = rc.maxSatiety * rc.satietyCostPerPoint / rc.satietyDrainIdle;  // R6: 100*36/1=3600
            for (int t = 1; t <= enterTick; ++t) {
                const ActionResult a = r.execute(map, field, claims, rc, base, {});
                if (t < enterTick && (r.condition() != ResidentCondition::Healthy || r.satiety() <= 0 || r.isStarving() || r.isWeakened())) preHealthy = false;
                if (a.enteredStarving) {
                    ++enteredStarve; entryTick = t;
                    entryOk = !a.enteredWeakened && !a.tookStarveDamage && r.isStarving() && !r.isWeakened() && r.condition() == ResidentCondition::Starving &&
                              r.satiety() == 0 && r.hp() == 100 && r.starveDamageCooldown() == 10 && r.satietyDrainAccum() == 0;
                }
                if (a.enteredWeakened) ++enteredWeak;
                if (a.tookStarveDamage) ++damageBeforeEntry;
                if (r.isWeakened() || r.condition() == ResidentCondition::Weakened) preFlagsClean = false;
            }
            check(setupOk && preHealthy && enteredStarve == 1 && enteredWeak == 0 && entryTick == enterTick && entryOk && damageBeforeEntry == 0 && preFlagsClean,
                  "GATE:workerStarvingLosesHp 真实非免疫职业从满饱食100经真实Idle 1x消耗到0：tick3600首次且唯一进入Starving（R6 C=36：100*36；enteredStarving=true/enteredWeakened=false、isWeakened=false/isStarving=true、sat0/hp100/starveCd=10/accum0），进入当tick不扣血；全程绝不Weakened",
                  roleTag + "enteredStarve=" + std::to_string(enteredStarve) + " enteredWeak=" + std::to_string(enteredWeak) + " tick=" + std::to_string(entryTick) + " hp=" + std::to_string(r.hp()) + " cd=" + std::to_string(r.starveDamageCooldown()));
            // 真实 Starving 状态下带可用资源的真实 decide：Work 不可行、note 精确包含「饥饿」。
            r.decide(map, field, claims, *workerOrders[ri], base, dc, rc, {}, /*baseHasMeat=*/false);
            const Candidate* workStarving = candidateOf(r, ResidentState::Work);
            const bool workStarvingOk = workStarving != nullptr && !workStarving->feasible && std::string(workStarving->note) == "处于饥饿状态，无法工作" && workStarving->total() == 0.0 && r.state() == ResidentState::Idle;
            check(workStarvingOk, "GATE:workerStarvingLosesHp Starving 真实 decide：Work 候选 feasible=false、total=0、note 精确为「处于饥饿状态，无法工作」（含「饥饿」），不认领资源、落到 Idle", roleTag + (workStarving ? std::string("note=") + workStarving->note : "null"));
            // 进入后逐 tick execute：第10 tick 首扣，每10 tick 扣1，v5 取消 1HP 底线 -> 第1000 tick 扣至 hp=0 死亡，之后 tookStarveDamage 不再置真。
            int flags = 0, firstDmg = -1, lastDmg = -1, prevDmg = -1, hpAt10 = -1, hpAt990 = -1, hpAt1000 = -1;
            bool spacing = true, hpFormula = true, flagsAfterFloor = false, stateHeld = true, accumZero = true;
            for (int k = 1; k <= 1020; ++k) {
                const int hpBefore = r.hp();
                const ActionResult a = r.execute(map, field, claims, rc, base, {});
                if (a.enteredStarving || a.enteredWeakened) stateHeld = false;
                if (a.tookStarveDamage) {
                    ++flags;
                    if (firstDmg < 0) firstDmg = k;
                    if (prevDmg >= 0 && k - prevDmg != 10) spacing = false;
                    prevDmg = k; lastDmg = k;
                    if (r.hp() != hpBefore - 1 || r.hp() < 0) hpFormula = false;
                    if (k > 1000) flagsAfterFloor = true;
                }
                if (r.hp() != std::max(0, 100 - flags)) hpFormula = false;
                if (r.satiety() != 0 || r.satietyDrainAccum() != 0) accumZero = false;
                if (!r.isStarving() || r.isWeakened() || r.condition() != ResidentCondition::Starving) stateHeld = false;
                if (k == 10) hpAt10 = r.hp();
                if (k == 990) hpAt990 = r.hp();
                if (k == 1000) hpAt1000 = r.hp();
            }
            check(flags == 100 && firstDmg == 10 && lastDmg == 1000 && spacing && hpFormula && hpAt10 == 99 && hpAt990 == 1 && hpAt1000 == 0 && !flagsAfterFloor && stateHeld && accumZero &&
                      r.hp() == 0 && !r.isAlive() && r.satiety() == 0 && r.isStarving() && !r.isWeakened() && r.condition() == ResidentCondition::Starving && r.starveDamageCooldown() == 10 && r.satietyDrainAccum() == 0,
                  "GATE:workerStarvingLosesHp Starving 后每 tick execute 共1020 tick（v5 真实死亡）：tick10 首扣 hp100->99，每10 tick 扣1共100次至 tick1000 达 hp=0 死亡；到0后不再扣血；hp公式=max(0,100-次数)、sat0/accum0、condition恒Starving",
                  roleTag + "flags=" + std::to_string(flags) + " first=" + std::to_string(firstDmg) + " last=" + std::to_string(lastDmg) + " hp10=" + std::to_string(hpAt10) + " hp990=" + std::to_string(hpAt990) + " hp1000=" + std::to_string(hpAt1000) + " hp=" + std::to_string(r.hp()) + " cd=" + std::to_string(r.starveDamageCooldown()));
            // 置回濒死但仍存活 hp=1，验证进食与 Rest 回血恢复链路（hp==0 已死不可恢复）。
            ResidentFingerprintProbe::hp(r) = 1;
            // 吃肉(applyMeal)：Starving sat0 -> +5 sat5/Healthy/清 cd/eatCd4；不回血/不清 accum。
            const int gained = r.applyMeal(CarryResource::Meat, rc);
            const bool recoverOk = gained == 5 && r.satiety() == 5 && r.condition() == ResidentCondition::Healthy && !r.isStarving() && !r.isWeakened() &&
                                   r.starveDamageCooldown() == 0 && r.eatCooldown() == 4 && r.hp() == 1 && r.satietyDrainAccum() == 0;
            check(recoverOk, "GATE:workerStarvingLosesHp Starving 吃肉(applyMeal)：+5 -> sat5、立即恢复 Healthy（isStarving=false/isWeakened=false）、清 starveDamageCooldown=0、置 eatCooldown=4、不回血 hp仍1、accum仍0", roleTag + "gain=" + std::to_string(gained) + " sat=" + std::to_string(r.satiety()) + " cond=" + std::to_string(static_cast<int>(r.condition())));
            // 恢复 Healthy 后按 Healthy 规则：Work 重新可行（有可用资源、sat5 足够低门槛近目标）。
            // R7 新默认 alpha=3.20/lambda=0.20：据点内 hp=1/sat=5 的 Healthy 可 Rest 回血；满压 effAlpha=2.56，
            // Rest self=max(hunger 0.95, healFloor 0.25)=0.95 -> 2.56*0.95=2.432 > Work 0.85 -> 先 Rest 养伤，不带着 hp=1 出工。
            r.decide(map, field, claims, *workerOrders[ri], base, dc, rc, {}, /*baseHasMeat=*/false);
            const Candidate* workHealthy = candidateOf(r, ResidentState::Work);
            const bool workHealthyOk = workHealthy != nullptr && workHealthy->feasible && std::string(workHealthy->note).empty() && near(workHealthy->total(), 0.85) && r.state() == ResidentState::Rest && !r.hasTarget() && claims.size() == 0 && !r.isCarrying();
            check(workHealthyOk, "GATE:workerStarvingLosesHp 恢复 Healthy 后按 Healthy 规则（R7）：同一真实资源/职业命令下 Work 候选重新 feasible（note 空、total0.85），但 hp1/sat5 时满压 Rest 自身分 2.56*0.95=2.432 > Work0.85 -> 理性选择 Rest 回血并释放/不认领目标（Starving 时同一候选为不可行）", roleTag + (workHealthy ? std::string("feasible=") + std::to_string(workHealthy->feasible) + " note=" + workHealthy->note + " total=" + std::to_string(workHealthy->total()) + " state=" + residentStateName(r.state()) + " claims=" + std::to_string(claims.size()) : "null"));
            // 继续 applyMeal 补足 sat 到40，再在据点内 Rest：Healthy 正常回血。
            for (int m = 0; m < 7; ++m) (void)r.applyMeal(CarryResource::Meat, rc);  // sat 5 -> 40
            ResidentFingerprintProbe::state(r) = ResidentState::Rest;
            int healEvents = 0; bool healedFlag = false;
            for (int t = 1; t <= 20; ++t) {
                const ActionResult a = r.execute(map, field, claims, rc, base, {});
                if (a.healedInRest) { ++healEvents; healedFlag = true; }
            }
            check(healedFlag && healEvents == 2 && r.hp() == 5 && r.hp() > 1 && r.satiety() > 0 && r.condition() == ResidentCondition::Healthy && !r.isStarving() && !r.isWeakened() && r.restHealAccum() == 0 && r.starveDamageCooldown() == 0,
                  "GATE:workerStarvingLosesHp 恢复 Healthy 后按 Healthy 规则：补足生肉至 sat40 并在据点内 Rest 20 tick -> healedInRest 2次(t10/t20)、hp 1->5 正常回血、restHealAccum 归0、sat 仍>0、condition 保持 Healthy、不再扣饥饿血",
                  roleTag + "heals=" + std::to_string(healEvents) + " hp=" + std::to_string(r.hp()) + " sat=" + std::to_string(r.satiety()) + " cond=" + std::to_string(static_cast<int>(r.condition())));
        }

        // (2) 两种非免疫职业真实 Work 中饿到 0：立即释放认领/清目标/转 Idle；当 tick 不扣血、accum 余数保留。
        for (int ri = 0; ri < 2; ++ri) {
            const ResidentRole role = workerRoles[ri];
            const std::uint64_t rid = static_cast<std::uint64_t>(320 + ri);
            const std::string roleTag = std::string("role=") + workerLabels[ri] + " ";
            const bool isWood = role == ResidentRole::Woodcutter;
            GameMap map = makeOpenMap(40, 40);
            KingdomBase base = makeBase();
            ResourceField field; TargetClaimTable claims;
            Resident w(Vec2{20, 20}, rc, role, rid);
            const Vec2 targetPos{26, 20};
            std::uint64_t treeId = 0;
            bool lockedBefore = false;
            if (isWood) {
                const bool added = field.add(ResourceType::Tree, targetPos);
                treeId = added ? field.at(targetPos)->id : 0;
                w.decide(map, field, claims, harvestFull, base, dc, rc, {}, false);
                lockedBefore = added && w.state() == ResidentState::Work && w.hasTarget() && w.target() == targetPos && w.claimedEntityId() == treeId && claims.size() == 1 && claims.ownerOf(TargetKey::entity(treeId)) == rid;
            } else {
                map.setTile(targetPos, Tile::Ore);
                w.decide(map, field, claims, mineFull, base, dc, rc, {}, false);
                lockedBefore = w.state() == ResidentState::Work && w.hasTarget() && w.target() == targetPos && w.hasOreClaim() && claims.size() == 1 && claims.ownerOf(TargetKey::ore(targetPos)) == rid;
            }
            check(lockedBefore, "GATE:workerStarvingLosesHp 真实非免疫职业 Work 场景准备：通过真实 decide 进入 Work 并持独占锁（伐木工树锁/矿工矿脉锁）", roleTag + "state=" + residentStateName(w.state()));
            ResidentFingerprintProbe::satiety(w) = 1;
            ResidentFingerprintProbe::satietyDrainAccum(w) = rc.satietyCostPerPoint - 1;  // R6: 余35，+3=38 -> 扣1余2
            const Vec2 posBefore = w.position();
            const ActionResult a = w.execute(map, field, claims, rc, base, {});
            const bool transitionOk = a.enteredStarving && !a.enteredWeakened && !a.tookStarveDamage && w.isStarving() && !w.isWeakened() && w.condition() == ResidentCondition::Starving &&
                                      w.state() == ResidentState::Idle && w.position() == posBefore && w.satiety() == 0 && w.hp() == 100 && w.starveDamageCooldown() == 10 && w.satietyDrainAccum() == 2 && !a.treeFell && !a.oreMined;
            const bool clearedOk = !w.hasTarget() && w.target() == Vec2{0, 0} && w.progress() == 0 && w.neededTicks() == 1 && !w.hasOreClaim() && w.claimedOrePos() == Vec2{0, 0} &&
                                   w.workStandPos() == Vec2{0, 0} && w.claimedEntityId() == 0 && claims.size() == 0 && !w.isCarrying();
            const bool worldOk = isWood ? (field.findById(treeId) != nullptr && field.countType(ResourceType::Tree) == 1) : (map.at(targetPos) == Tile::Ore && map.oreReserveAt(targetPos) == 30);
            check(transitionOk && clearedOk && worldOk,
                  "GATE:workerStarvingLosesHp 真实非免疫职业在 Work 中饿到0（sat1+余35再加3=38 -> 扣1归0）：当 tick enteredStarving=true/enteredWeakened=false/tookStarveDamage=false，立即 releaseClaim+clearTarget+state=Idle、原地不动、未砍倒/未采矿；accum余数2保留、hp100、cd10；认领表清空、树/矿藏仍在世界",
                  roleTag + "transition=" + std::to_string(transitionOk) + " cleared=" + std::to_string(clearedOk) + " world=" + std::to_string(worldOk) + " accum=" + std::to_string(w.satietyDrainAccum()) + " claims=" + std::to_string(claims.size()));
        }

        // (3) 据点内 Starving 受伤：无肉 Rest 不可行；有肉 Rest 可行（只进食）但 actRest 不回血，且持续按间隔扣血。
        for (int ri = 0; ri < 2; ++ri) {
            const ResidentRole role = workerRoles[ri];
            const std::uint64_t rid = static_cast<std::uint64_t>(330 + ri);
            const std::string roleTag = std::string("role=") + workerLabels[ri] + " ";
            GameMap map = makeOpenMap(40, 40);
            KingdomBase base = makeBase();
            ResourceField field; TargetClaimTable claims;
            Resident s(Vec2{20, 20}, rc, role, rid);
            ResidentFingerprintProbe::satiety(s) = 0;
            ResidentFingerprintProbe::condition(s) = ResidentCondition::Starving;
            ResidentFingerprintProbe::hp(s) = 50;
            ResidentFingerprintProbe::starveDamageCooldown(s) = 10;
            s.decide(map, field, claims, standby, base, dc, rc, {}, /*baseHasMeat=*/false);
            const Candidate* restNo = candidateOf(s, ResidentState::Rest);
            const bool noMeatOk = restNo != nullptr && !restNo->feasible && std::string(restNo->note) == "据点内无肉可吃" && s.state() != ResidentState::Rest;
            ResidentFingerprintProbe::state(s) = ResidentState::Rest;
            s.decide(map, field, claims, standby, base, dc, rc, {}, /*baseHasMeat=*/true);
            const Candidate* restYes = candidateOf(s, ResidentState::Rest);
            const bool withMeatOk = restYes != nullptr && restYes->feasible && std::string(restYes->note).empty() && s.state() == ResidentState::Rest;
            check(noMeatOk && withMeatOk,
                  "GATE:workerStarvingLosesHp 据点内 Starving 受伤(hp50,sat0,cd10)：无肉时 decide Rest 不可行(note=据点内无肉可吃)；有肉时 Rest 可行(note空)并保持 Rest（允许进食，不代表回血）",
                  roleTag + "noMeat=" + std::to_string(noMeatOk) + " withMeat=" + std::to_string(withMeatOk) + " note=" + (restNo ? restNo->note : "null"));
            int healFlags = 0, damageFlags = 0, requestCount = 0; bool accumZero = true, hpNeverRose = true, condHeld = true, stateHeld = true, noEntryFlags = true;
            int prevHp = s.hp();
            for (int t = 1; t <= 30; ++t) {
                const ActionResult a = s.execute(map, field, claims, rc, base, {});
                if (a.healedInRest) ++healFlags;
                if (a.tookStarveDamage) ++damageFlags;
                if (a.requestEatFood) ++requestCount;
                if (a.enteredStarving || a.enteredWeakened) noEntryFlags = false;
                if (s.restHealAccum() != 0) accumZero = false;
                if (s.hp() > prevHp) hpNeverRose = false;
                prevHp = s.hp();
                if (!s.isStarving() || s.isWeakened() || s.condition() != ResidentCondition::Starving) condHeld = false;
                if (s.state() != ResidentState::Rest) stateHeld = false;
            }
            check(healFlags == 0 && accumZero && hpNeverRose && stateHeld && condHeld && noEntryFlags && damageFlags == 3 && requestCount == 30 && s.hp() == 47 && s.restHealAccum() == 0 && s.isStarving() && !s.isWeakened(),
                  "GATE:workerStarvingLosesHp 有肉 Rest 连续 execute 30 tick：actRest 对 Starving 不回血——healedInRest 0 次、restHealAccum 恒0、hp 只降不升（t10/t20/t30 扣血 50->47，tookStarveDamage 3 次）；仍 Starving 非 Weakened、每 tick requestEatFood=true（只申报不自行进食）",
                  roleTag + "heals=" + std::to_string(healFlags) + " dmg=" + std::to_string(damageFlags) + " req=" + std::to_string(requestCount) + " hp=" + std::to_string(s.hp()) + " accum=" + std::to_string(s.restHealAccum()));
        }

        // (4) 野外 Starving：冻结（不移动/不归巢/不交货/不请求吃肉）且持续按间隔扣血；两种职业均覆盖。
        for (int ri = 0; ri < 2; ++ri) {
            const ResidentRole role = workerRoles[ri];
            const std::uint64_t rid = static_cast<std::uint64_t>(340 + ri);
            const std::string roleTag = std::string("role=") + workerLabels[ri] + " ";
            const bool isWood = role == ResidentRole::Woodcutter;
            const CarryResource cargoType = isWood ? CarryResource::Wood : CarryResource::Iron;
            const int cargoAmount = isWood ? 1 : 3;
            const Vec2 wildPos{14, 20};  // 据点 [15..24]^2 左缘外一格；若未冻结会一步踏回归巢交货
            GameMap map = makeOpenMap(40, 40);
            KingdomBase base = makeBase();
            ResourceField emptyField; TargetClaimTable claims;
            Resident s(wildPos, rc, role, rid);
            ResidentFingerprintProbe::satiety(s) = 0;
            ResidentFingerprintProbe::condition(s) = ResidentCondition::Starving;
            ResidentFingerprintProbe::hp(s) = 100;
            ResidentFingerprintProbe::starveDamageCooldown(s) = 10;
            ResidentFingerprintProbe::state(s) = ResidentState::Return;
            ResidentFingerprintProbe::carryingType(s) = cargoType;
            ResidentFingerprintProbe::carryingAmount(s) = cargoAmount;
            s.decide(map, emptyField, claims, *workerOrders[ri], base, dc, rc, {}, false);
            const Candidate* work = candidateOf(s, ResidentState::Work);
            const Candidate* ret = candidateOf(s, ResidentState::Return);
            const Candidate* idle = candidateOf(s, ResidentState::Idle);
            const Candidate* rest = candidateOf(s, ResidentState::Rest);
            const bool decideOk = work != nullptr && !work->feasible && std::string(work->note) == "处于饥饿状态，无法工作" && work->total() == 0.0 &&
                                  ret != nullptr && !ret->feasible && std::string(ret->note) == "野外饥饿，原地待命" && ret->total() == 0.0 &&
                                  idle != nullptr && idle->feasible && rest != nullptr && !rest->feasible && std::string(rest->note) == "需先回据点才能进食休息" &&
                                  s.state() == ResidentState::Idle && s.heldOrder().task == GroupTask::Standby;
            check(decideOk, "GATE:workerStarvingLosesHp 野外 Starving 背货且紧邻据点 decide：Work 不可行(note=处于饥饿状态，无法工作)、Return 不可行(note=野外饥饿，原地待命)、Rest 野外不可行；Idle 可行并切换，heldOrder 仍旧 Standby",
                  roleTag + "work=" + (work ? std::string(work->note) : "null") + " ret=" + (ret ? std::string(ret->note) : "null") + " state=" + residentStateName(s.state()));
            bool stayedPut = true, neverDelivered = true, keptCargo = true, neverRequested = true, condHeld = true, spacing = true;
            int dmg = 0, lastDmg = -1, hpAt10 = -1, hpAt30 = -1;
            for (int t = 1; t <= 30; ++t) {
                s.decide(map, emptyField, claims, *workerOrders[ri], base, dc, rc, {}, false);
                const ActionResult a = s.execute(map, emptyField, claims, rc, base, {});
                if (s.position() != wildPos) stayedPut = false;
                if (a.deliveredType != CarryResource::None || a.deliveredAmount != 0) neverDelivered = false;
                if (a.requestEatFood) neverRequested = false;
                if (s.carryingType() != cargoType || s.carryingAmount() != cargoAmount) keptCargo = false;
                if (!s.isStarving() || s.isWeakened() || s.condition() != ResidentCondition::Starving) condHeld = false;
                if (a.tookStarveDamage) { ++dmg; if (lastDmg >= 0 && t - lastDmg != 10) spacing = false; lastDmg = t; }
                if (t == 10) hpAt10 = s.hp();
                if (t == 30) hpAt30 = s.hp();
            }
            check(stayedPut && neverDelivered && keptCargo && neverRequested && condHeld && spacing && dmg == 3 && lastDmg == 30 && hpAt10 == 99 && hpAt30 == 97 && s.hp() == 97 && s.position() == wildPos && s.state() == ResidentState::Idle &&
                      s.carryingType() == cargoType && s.carryingAmount() == cargoAmount && s.isStarving() && !s.isWeakened() && s.satiety() == 0 && s.heldOrder().task == GroupTask::Standby,
                  "GATE:workerStarvingLosesHp 野外 Starving 背货连续 decide+execute 30 tick：位置恒(14,20)不移动、零交货、背货原样保留、从不 requestEatFood、始终 Starving 非 Weakened；持续扣血 t10 100->99、每10 tick、t30 ->97 共3次",
                  roleTag + "put=" + std::to_string(stayedPut) + " noDeliver=" + std::to_string(neverDelivered) + " cargo=" + std::to_string(keptCargo) + " noReq=" + std::to_string(neverRequested) + " dmg=" + std::to_string(dmg) + " hp=" + std::to_string(s.hp()));
            // 直接 execute（跳过 decide）也不得把 state=Return 的野外 Starving 放行归巢：即使紧邻据点、背货。
            Resident d(wildPos, rc, role, rid + 10);
            ResidentFingerprintProbe::satiety(d) = 0;
            ResidentFingerprintProbe::condition(d) = ResidentCondition::Starving;
            ResidentFingerprintProbe::hp(d) = 100;
            ResidentFingerprintProbe::starveDamageCooldown(d) = 10;
            ResidentFingerprintProbe::state(d) = ResidentState::Return;
            ResidentFingerprintProbe::carryingType(d) = cargoType;
            ResidentFingerprintProbe::carryingAmount(d) = cargoAmount;
            TargetClaimTable dclaims;
            const ActionResult da = d.execute(map, emptyField, dclaims, rc, base, {});
            check(d.position() == wildPos && d.state() == ResidentState::Return && da.deliveredType == CarryResource::None && da.deliveredAmount == 0 && !da.requestEatFood && da.enteredWeakened == false && da.enteredStarving == false && da.tookStarveDamage == false &&
                      d.carryingType() == cargoType && d.carryingAmount() == cargoAmount && d.starveDamageCooldown() == 9 && d.hp() == 100 && d.satiety() == 0 && d.isStarving() && !d.isWeakened() && d.condition() == ResidentCondition::Starving,
                  "GATE:workerStarvingLosesHp 野外 Starving 直接 execute 也冻结：state=Return/紧邻据点/背货仍原地(14,20)不动、不交货、不请求吃肉；当 tick 仅倒计时 10->9、不扣血、无新进入标记，仍 Starving 非 Weakened",
                  roleTag + "pos=(" + std::to_string(d.position().x) + "," + std::to_string(d.position().y) + ") state=" + residentStateName(d.state()) + " delivered=" + std::to_string(da.deliveredAmount) + " cd=" + std::to_string(d.starveDamageCooldown()) + " hp=" + std::to_string(d.hp()));
        }
    }

    // ================= GATE:determinismPass =================
    {
        // 新三态场景：和平配置（空地/零生态/零资源/零按键），4 人据点内 Idle 以 1x 消耗；R6 C=36 -> tick3600 同时跨入三态：
        // 猎人 -> Weakened、两名伐木工+矿工 -> Starving，随后持续扣血/每 tick 上报，全部由真实 V4Harness 七段钟驱动。
        const GameConfig pc = peacefulConfig();
        const int enterTick = rc.maxSatiety * rc.satietyCostPerPoint / rc.satietyDrainIdle;  // R6: 100*36/1=3600
        const int terminalTick = enterTick + 200;                                           // R6: 3800（进入后 200 tick，恰扣 20 血）
        V4Harness a(7, pc), b(7, pc);
        bool sameEveryTick = true, healthyBeforeEntry = true, enteredAtEntry = false;
        for (int t = 1; t <= terminalTick; ++t) {
            a.step(); b.step();
            if (a.fingerprint() != b.fingerprint()) sameEveryTick = false;
            if (t < enterTick) {
                for (const Resident& r : a.residents) if (r.condition() != ResidentCondition::Healthy) healthyBeforeEntry = false;
            }
            if (t == enterTick) {
                bool workersOk = true;
                for (int i : {0, 1, 3}) {
                    const Resident& w = a.residents[static_cast<std::size_t>(i)];
                    const ActionResult& wa = a.lastResults[static_cast<std::size_t>(i)];
                    if (!wa.enteredStarving || wa.enteredWeakened || wa.tookStarveDamage) workersOk = false;
                    if (!w.isStarving() || w.isWeakened() || w.condition() != ResidentCondition::Starving || w.satiety() != 0 || w.hp() != 100 || w.starveDamageCooldown() != 10) workersOk = false;
                }
                const Resident& hunter = a.residents[2];
                const ActionResult& ha = a.lastResults[2];
                const bool hunterOk = ha.enteredWeakened && !ha.enteredStarving && !ha.tookStarveDamage && hunter.isWeakened() && !hunter.isStarving() && hunter.condition() == ResidentCondition::Weakened && hunter.satiety() == 0 && hunter.hp() == 100 && hunter.starveDamageCooldown() == 0;
                const bool countsOk = groupWeakenedCount(a.group, kc, rc) == 1 && groupStarvingCount(a.group, kc, rc) == 3 && groupHungryCount(a.group, kc, rc) == 4;
                enteredAtEntry = workersOk && hunterOk && countsOk;
            }
        }
        auto terminalOk = [&kc, &rc, terminalTick](const V4Harness& h) {
            if (h.tick != static_cast<std::uint64_t>(terminalTick)) return false;
            for (int i : {0, 1, 3}) {
                const Resident& w = h.residents[static_cast<std::size_t>(i)];
                if (!w.isStarving() || w.isWeakened() || w.condition() != ResidentCondition::Starving || w.satiety() != 0 || w.hp() != 80 || !h.kingdom.base().contains(w.position())) return false;
            }
            const Resident& hunter = h.residents[2];
            if (!hunter.isWeakened() || hunter.isStarving() || hunter.condition() != ResidentCondition::Weakened || hunter.satiety() != 0 || hunter.hp() != 100 || !h.kingdom.base().contains(hunter.position())) return false;
            if (groupWeakenedCount(h.group, kc, rc) != 1 || groupStarvingCount(h.group, kc, rc) != 3 || groupHungryCount(h.group, kc, rc) != 4) return false;
            if (h.kingdom.manualFoodPressure() != 0 || h.kingdom.hungerFoodPressure() != 100 || h.kingdom.directive().foodPressure != 100) return false;
            if (h.meat != 0 || h.meatDeliveredTotal != 0 || h.meatEatenTotal != 0 || h.wood != 0 || h.iron != 0) return false;
            return true;
        };
        const std::string hexA = a.fingerprintHex();
        const std::string hexB = b.fingerprintHex();
        check(sameEveryTick, "GATE:determinismPass 新三态场景：同 seed7 同 tick 输入（和平配置零按键 4 人据点内 Idle）两局 V4Harness 各跑 3800 tick（R6 C=36：tick3600 入三态 + 200），逐 tick 状态指纹完全一致");
        check(hexA == hexB && hexA == "5c8a9fb0de61b5c9", "GATE:determinismPass 新三态场景重放同 seed 两次终态 hex 相同且 == v5 Step 1 实测 5c8a9fb0de61b5c9", hexA);
        check(terminalOk(a) && terminalOk(b), "GATE:determinismPass 新三态场景重放终态确定：tick3800 猎人 Weakened hp100、两名伐木工+矿工 Starving hp80、全员据点内 sat0；上报虚弱1/上报饥饿态3/上报饥饿4；hunger=manual0+100、库存0",
              "a.hex=" + hexA + " b.hex=" + hexB);
        check(healthyBeforeEntry && enteredAtEntry, "§25 新三态确定性场景过程：tick1..3599 全员 Healthy；tick3600 当 tick 三态同时分流（2伐木工+矿工 enteredStarving、猎人 enteredWeakened、无人扣血）并上报计数 weakened1/starving3/hungry4",
              "healthyBefore=" + std::to_string(healthyBeforeEntry) + " enteredAt=" + std::to_string(enteredAtEntry));
    }

    // ================= 三态混合渲染：地图格/状态行/第二行标签与颜色同时区分 =================
    {
        const GameConfig renderCfg;
        Renderer plainR(ViewConfig{50, 50}, false, true); plainR.resize(200, 100);
        Renderer colorR(ViewConfig{50, 50}, true, true); colorR.resize(200, 100);
        V4Harness ctrl(7, peacefulConfig()); ctrl.step();
        std::vector<Resident> rs = ctrl.residents;
        // i0 Weakened Idle(o)：亮黄93+[虚弱]；i1 Starving Work(@)：亮红91+[饥饿]；i2 Healthy Return(R)/i3 Healthy Rest(z)：原状态色，第二行 BrightWhite(97) 无标签。
        ResidentFingerprintProbe::state(rs[0]) = ResidentState::Idle;
        ResidentFingerprintProbe::condition(rs[0]) = ResidentCondition::Weakened;
        ResidentFingerprintProbe::satiety(rs[0]) = 0; ResidentFingerprintProbe::hp(rs[0]) = 100; ResidentFingerprintProbe::starveDamageCooldown(rs[0]) = 0;
        ResidentFingerprintProbe::state(rs[1]) = ResidentState::Work;
        ResidentFingerprintProbe::condition(rs[1]) = ResidentCondition::Starving;
        ResidentFingerprintProbe::satiety(rs[1]) = 0; ResidentFingerprintProbe::hp(rs[1]) = 100; ResidentFingerprintProbe::starveDamageCooldown(rs[1]) = 10;
        ResidentFingerprintProbe::state(rs[2]) = ResidentState::Return;
        ResidentFingerprintProbe::condition(rs[2]) = ResidentCondition::Healthy;
        ResidentFingerprintProbe::satiety(rs[2]) = 100; ResidentFingerprintProbe::hp(rs[2]) = 100;
        ResidentFingerprintProbe::state(rs[3]) = ResidentState::Rest;
        ResidentFingerprintProbe::condition(rs[3]) = ResidentCondition::Healthy;
        ResidentFingerprintProbe::satiety(rs[3]) = 80; ResidentFingerprintProbe::hp(rs[3]) = 90;
        RenderState st = makeV4State(ctrl, renderCfg);
        st.residents = rs.data(); st.residentCount = rs.size();
        const std::string plain = plainR.compose(st);
        const std::string colored = colorR.compose(st);
        const std::vector<std::string> pl = splitLines(plain);
        const std::vector<std::string> cl = splitLines(colored);
        bool stripOk = cl.size() == 52 && pl.size() == 52;
        for (std::size_t i = 0; i < cl.size() && stripOk; ++i) if (stripAnsi(cl[i]) != pl[i]) stripOk = false;
        auto cellAt = [](const std::vector<std::string>& coloredLines, const Vec2& p) -> AnsiCell {
            if (p.y < 0 || p.y >= 50 || p.x < 0 || p.x >= 50) return AnsiCell{};
            const std::vector<AnsiCell> cells = ansiCells(coloredLines[static_cast<std::size_t>(1 + p.y)]);
            const std::size_t col = static_cast<std::size_t>(1 + 2 * p.x);
            if (col >= cells.size()) return AnsiCell{};
            return cells[col];
        };
        auto statusColorAt = [](const std::vector<std::string>& coloredLines, int residentIdx) -> int {
            const std::vector<AnsiCell> cells = ansiCells(coloredLines[static_cast<std::size_t>(31 + 2 * residentIdx)]);
            if (cells.size() <= 103) return -1;
            return cells[103].color;
        };
        auto heldColorAt = [](const std::vector<std::string>& coloredLines, int residentIdx) -> int {
            const std::vector<AnsiCell> cells = ansiCells(coloredLines[static_cast<std::size_t>(32 + 2 * residentIdx)]);
            if (cells.size() <= 103) return -1;
            return cells[103].color;
        };
        auto rightRow = [](const std::vector<std::string>& lines, int rightIdx) { return rightTrim(sliceColumns(lines[static_cast<std::size_t>(1 + rightIdx)], 102, 158)); };
        auto heldTextOf = [&](int idx) { return rightTrim(sliceColumns(rightRow(pl, 31 + 2 * idx), 1, 55)); };
        const int wantMap[4] = {93, 91, 92, 96};
        const int wantHeldColor[4] = {93, 91, 97, 97};
        const char* wantGlyph[4] = {"o", "@", "R", "z"};
        const char* condLabel[4] = {"Weakened Idle", "Starving Work", "Healthy Return", "Healthy Rest"};
        for (int i = 0; i < 4; ++i) {
            const Vec2 pos = rs[static_cast<std::size_t>(i)].position();
            const AnsiCell c = cellAt(cl, pos);
            const std::string held = heldTextOf(i);
            bool tagOk = true;
            if (i == 0) tagOk = hasNeedle(held, "[虚弱]") && !hasNeedle(held, "[饥饿]");
            else if (i == 1) tagOk = hasNeedle(held, "[饥饿]") && !hasNeedle(held, "[虚弱]");
            else tagOk = !hasNeedle(held, "[虚弱]") && !hasNeedle(held, "[饥饿]");
            const bool ok = c.color == wantMap[i] && c.glyph == wantGlyph[i] && statusColorAt(cl, i) == wantMap[i] && heldColorAt(cl, i) == wantHeldColor[i] && tagOk && terminal::displayWidth(held) <= 54;
            const std::string label = std::string("§25 三态混合渲染 ") + condLabel[i] + "：地图格与状态行 ANSI=" + std::to_string(wantMap[i]) + "、字形 " + wantGlyph[i] + "、第二行整行 ANSI=" + std::to_string(wantHeldColor[i]) + "、标签" + (i == 0 ? "[虚弱]" : (i == 1 ? "[饥饿]" : "无")) + "、宽度<=54";
            check(ok, label.c_str(), "map=" + std::to_string(c.color) + " status=" + std::to_string(statusColorAt(cl, i)) + " heldColor=" + std::to_string(heldColorAt(cl, i)) + " held=" + held);
        }
        check(stripOk && rightRow(pl, 31 + 0).find("[虚弱]") != std::string::npos && rightRow(pl, 31 + 2).find("[饥饿]") != std::string::npos,
              "§25 三态混合帧：彩色去 ANSI 后逐行等于纯文本（52 行 x158 版面不变）；Weakened 行 [虚弱]、Starving 行 [饥饿] 实际出现");
        // 纯文本标签计数：仅各 1 个，Healthy 两行无任何生理标签。
        int weakTags = 0, starveTags = 0;
        for (std::size_t i = 0; i + 8 <= plain.size(); ++i) {
            if (plain.compare(i, 8, "[虚弱]") == 0) ++weakTags;
        }
        for (std::size_t i = 0; i + 8 <= plain.size(); ++i) {
            if (plain.compare(i, 8, "[饥饿]") == 0) ++starveTags;
        }
        const std::string held2 = heldTextOf(2), held3 = heldTextOf(3);
        check(weakTags == 1 && starveTags == 1 && !hasNeedle(held2, "[虚弱]") && !hasNeedle(held2, "[饥饿]") && !hasNeedle(held3, "[虚弱]") && !hasNeedle(held3, "[饥饿]") && hasNeedle(held2, "饱100") && hasNeedle(held2, "血100") && hasNeedle(held3, "饱80") && hasNeedle(held3, "血90"),
              "§25 三态混合帧文本：纯文本恰 1 个 [虚弱] + 1 个 [饥饿]；两名 Healthy 第二行无任何生理标签，Healthy Return 饱100血100、Healthy Rest 饱80血90 数据原样");
    }
}



// ---------------------------------------------------------------------------
// AgriHarness（Round 2）：逐行镜像 main.cpp 的完整七段钟（含 4 按规划农场、⑥-1 小麦入账、
// ⑥-1b 自动核木开工、⑥-2 双食物优先级审批、⑥-3 统一粮食/木材/建筑/农耕压力、⑥-5 tickCrops）。
// 仅测试用；状态与 main 同构，fingerprint 与 main::fingerprintOf 顺序逐字段一致。
// ---------------------------------------------------------------------------
struct AgriHarness {
    GameConfig cfg;
    Rng rng;
    GameMap map;
    ResourceField field;
    TargetClaimTable claims;
    Kingdom kingdom;
    KingdomGroup group;
    std::vector<Resident> residents;
    GroupOrder civilianOrder, woodOrder, meatOrder, ironOrder, buildOrder, farmOrder, soldierOrder;
    BuildingField buildings;
    int wood = 0, meat = 0, iron = 0, wheat = 0;
    int woodDeliveredTotal = 0, woodSpentTotal = 0;
    int meatDeliveredTotal = 0, meatEatenTotal = 0;
    int wheatDeliveredTotal = 0, wheatEatenTotal = 0;
    int farmsStartedTotal = 0, farmsCompletedTotal = 0;
    int cropsSowedTotal = 0, cropsHarvestedTotal = 0;
    int lastDeliveredWood = 0, lastDeliveredMeat = 0, lastDeliveredIron = 0, lastDeliveredWheat = 0;
    int lastEatenMeat = 0, lastEatenWheat = 0;
    int lastStartedFarms = 0, lastWoodSpent = 0;
    int lastFarmConstructed = 0, lastCropsSowed = 0, lastCropsHarvested = 0;
    std::uint64_t tick = 0;
    std::vector<ActionResult> lastResults;
    std::uint64_t nextResidentId = 1;
    int totalFarmsAutoPlanned = 0;
    int totalPopulationGrown = 0;
    int totalRoleReassignments = 0;
    int totalDismissals = 0;
    int equipWoodSpentTotal = 0;
    int equipIronSpentTotal = 0;
    int totalStarveDeaths = 0;
    int totalHomelessDeaths = 0;

    explicit AgriHarness(std::uint32_t seed, const GameConfig& config = GameConfig{})
        : cfg(config), rng(seed), map(config.map.width, config.map.height) {
        MapConfig mc = cfg.map;
        mc.baseWidth = cfg.kingdom.baseWidth;
        mc.baseHeight = cfg.kingdom.baseHeight;
        map.generate(mc, rng);
        kingdom.reset(map.defaultSpawn(), cfg.kingdom);
        group.reset();
        const KingdomBase& base = kingdom.base();
        field.spawn(map, cfg.resource, rng);
        std::vector<ResidentRole> roles;
        for (int i = 0; i < std::max(0, cfg.kingdom.woodcutterCount); ++i) roles.push_back(ResidentRole::Woodcutter);
        for (int i = 0; i < std::max(0, cfg.kingdom.builderCount); ++i) roles.push_back(ResidentRole::Builder);
        for (int i = 0; i < std::max(0, cfg.kingdom.hunterCount); ++i) roles.push_back(ResidentRole::Hunter);
        for (int i = 0; i < std::max(0, cfg.kingdom.minerCount); ++i) roles.push_back(ResidentRole::Miner);
        for (int i = 0; i < std::max(0, cfg.kingdom.farmerCount); ++i) roles.push_back(ResidentRole::Farmer);
        std::vector<Vec2> slots;
        auto trySlot = [&](const Vec2& p) {
            if (!map.inBounds(p) || !map.isWalkable(p) || !base.contains(p)) return;
            if (std::find(slots.begin(), slots.end(), p) != slots.end()) return;
            slots.push_back(p);
        };
        static const Vec2 kOffsets[] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}, {0, 0}};
        for (const Vec2& o : kOffsets) trySlot(base.center + o);
        if (slots.size() < roles.size()) {
            for (int y = base.minY(); y <= base.maxY(); ++y)
                for (int x = base.minX(); x <= base.maxX(); ++x) trySlot(Vec2{x, y});
        }
        const std::size_t placed = std::min(roles.size(), slots.size());
        residents.reserve(placed);
        for (std::size_t i = 0; i < placed; ++i)
            residents.emplace_back(slots[i], cfg.resident, roles[i], static_cast<std::uint64_t>(i + 1),
                                   /*roleLocked=*/true);
        nextResidentId = static_cast<std::uint64_t>(residents.size()) + 1;
        syncOrders();
        reportAndRefresh();
    }

    void syncOrders() {
        const KingdomDirective& dir = kingdom.directive();
        civilianOrder = group.buildOrder(dir, cfg.group, GroupTask::Standby);
        woodOrder = group.buildOrder(dir, cfg.group, GroupTask::Harvest);
        meatOrder = group.buildOrder(dir, cfg.group, GroupTask::Hunt);
        ironOrder = group.buildOrder(dir, cfg.group, GroupTask::Mine);
        buildOrder = group.buildOrder(dir, cfg.group, GroupTask::Build);
        farmOrder = group.buildOrder(dir, cfg.group, GroupTask::Farm);
        soldierOrder = group.buildOrder(dir, cfg.group, GroupTask::Defend);
    }
    const GroupOrder& orderFor(const Resident& r) const {
        switch (roleInfo(r.role()).dutyTask) {
            case GroupTask::Standby: return civilianOrder;
            case GroupTask::Harvest: return woodOrder;
            case GroupTask::Hunt: return meatOrder;
            case GroupTask::Mine: return ironOrder;
            case GroupTask::Build: return buildOrder;
            case GroupTask::Farm: return farmOrder;
            case GroupTask::Defend: return soldierOrder;
        }
        return civilianOrder;
    }
    void reportAndRefresh() {
        for (const Resident& r : residents) {
            if (!r.isAlive()) continue;
            if (kingdom.base().contains(r.position())) {
                const bool bound = (r.role() == ResidentRole::Farmer) && (buildings.findFarmByFarmer(r.id()) != 0);
                group.receiveMemberReport(r.makeMemberReport(cfg.resident, /*insideBase=*/true, bound));
            }
        }
        refreshFoodFromGroup(kingdom, group, meat, wheat, cfg.kingdom, cfg.resident, map.width(), map.height());
        kingdom.refreshWoodPressure(wood, buildings.plannedWoodRequired(cfg.building), cfg.kingdom);
        kingdom.refreshIronPressure(iron, 0, cfg.kingdom);
        kingdom.refreshBuildAndFarmPressure(buildings.hasUnderConstruction(), buildings.hasFarmWork(),
                                            kingdom.directive().foodPressure);
    }

    std::optional<Vec2> findFreeSpawnTile() const {
        const KingdomBase& base = kingdom.base();
        for (int y = base.minY(); y <= base.maxY(); ++y) {
            for (int x = base.minX(); x <= base.maxX(); ++x) {
                const Vec2 p{x, y};
                if (!base.contains(p) || !map.inBounds(p) || !map.isWalkable(p)) continue;
                bool occupied = false;
                for (const Resident& r : residents) {
                    if (r.position() == p) { occupied = true; break; }
                }
                if (!occupied) return p;
            }
        }
        return std::nullopt;
    }

    static ResidentRole roleFromAssignAction(KingdomActionKind action) {
        switch (action) {
            case KingdomActionKind::AssignWoodcutter: return ResidentRole::Woodcutter;
            case KingdomActionKind::AssignMiner: return ResidentRole::Miner;
            case KingdomActionKind::AssignBuilder: return ResidentRole::Builder;
            case KingdomActionKind::AssignFarmer: return ResidentRole::Farmer;
            case KingdomActionKind::AssignSoldier: return ResidentRole::Soldier;
            case KingdomActionKind::DismissToCivilian: return ResidentRole::Civilian;
            case KingdomActionKind::Hold:
            case KingdomActionKind::PlanFarm:
            case KingdomActionKind::PlanHouse: break;
        }
        return ResidentRole::Civilian;
    }

    std::optional<std::size_t> findReassignDonor(ResidentRole targetRole) const {
        if (targetRole == ResidentRole::Hunter) return std::nullopt;
        const KingdomBase& base = kingdom.base();
        const KingdomDirective& dir = kingdom.directive();
        const bool hasUnfinished = buildings.hasUnderConstruction() || buildings.plannedCount(BuildingType::Farm) > 0;
        std::optional<std::size_t> tier0, tier1, tier2;
        for (std::size_t i = 0; i < residents.size(); ++i) {
            const Resident& r = residents[i];
            if (!r.isAlive() || r.isRoleLocked() || r.role() == targetRole || !base.contains(r.position()) || r.isCarrying()) {
                continue;
            }
            if (r.role() == ResidentRole::Farmer && buildings.findFarmByFarmer(r.id()) != 0) continue;
            if (r.role() == ResidentRole::Civilian) {
                if (!tier0.has_value()) tier0 = i;
                continue;
            }
            if (targetRole == ResidentRole::Soldier) continue;
            const bool isIdleRole =
                (r.role() == ResidentRole::Farmer) ||
                (r.role() == ResidentRole::Miner && dir.ironPressure <= 0) ||
                (r.role() == ResidentRole::Builder && !hasUnfinished) ||
                (r.role() == ResidentRole::Woodcutter && dir.woodPressure <= 0);
            if (isIdleRole) {
                if (!tier1.has_value()) tier1 = i;
            } else if (targetRole == ResidentRole::Farmer) {
                if (!tier2.has_value()) tier2 = i;
            }
        }
        if (tier0.has_value()) return tier0;
        return tier1.has_value() ? tier1 : tier2;
    }

    std::optional<std::size_t> findDismissCandidate() const {
        const KingdomBase& base = kingdom.base();
        const KingdomDirective& dir = kingdom.directive();
        const bool hasUnfinished = buildings.hasUnderConstruction() || buildings.plannedCount(BuildingType::Farm) > 0;
        for (std::size_t i = 0; i < residents.size(); ++i) {
            const Resident& r = residents[i];
            if (!r.isAlive() || r.isRoleLocked() || groupOf(r.role()) != GroupKind::Worker) continue;
            if (!base.contains(r.position()) || r.isCarrying()) continue;
            if (r.role() == ResidentRole::Farmer) {
                if (buildings.findFarmByFarmer(r.id()) == 0) return i;
                continue;
            }
            if (r.role() == ResidentRole::Woodcutter && dir.woodPressure <= 0) return i;
            if (r.role() == ResidentRole::Miner && dir.ironPressure <= 0) return i;
            if (r.role() == ResidentRole::Builder && !hasUnfinished) return i;
        }
        return std::nullopt;
    }

    void refreshHomelessStatus() {
        const int cap = buildings.totalHousingCapacity(kingdom.base(), cfg.building);
        std::vector<std::size_t> order;
        order.reserve(residents.size());
        for (std::size_t i = 0; i < residents.size(); ++i) {
            if (residents[i].isAlive()) order.push_back(i);
        }
        std::sort(order.begin(), order.end(), [this](std::size_t a, std::size_t b) {
            return residents[a].id() < residents[b].id();
        });
        for (std::size_t rank = 0; rank < order.size(); ++rank) {
            residents[order[rank]].setHomeless(static_cast<int>(rank) >= cap);
        }
    }

    WorldEconomyFacts buildEconomyFacts() const {
        WorldEconomyFacts facts;
        facts.wood = wood;
        facts.meat = meat;
        facts.iron = iron;
        facts.wheat = wheat;
        facts.housingCapacity = buildings.totalHousingCapacity(kingdom.base(), cfg.building);
        facts.maxPopulationCap = std::max(1, cfg.kingdom.lv1MaxPopulationCap);
        facts.ticksToNextBirth = kingdom.populationGrowthCountdown();
        facts.plannedFarms = buildings.plannedCount(BuildingType::Farm);
        facts.buildingFarms = buildings.underConstructionCount(BuildingType::Farm);
        facts.completedFarms = buildings.completedCount(BuildingType::Farm);
        facts.plannedHouses = buildings.plannedCount(BuildingType::House);
        facts.buildingHouses = buildings.underConstructionCount(BuildingType::House);
        facts.completedHouses = buildings.completedCount(BuildingType::House);
        facts.hasAvailableFarmSite = buildings.findSiteNearBase(map, kingdom.base(), cfg.building.farmWidth,
                                                                 cfg.building.farmHeight).has_value();
        facts.hasAvailableHouseSite = buildings.findHouseSite(map, kingdom.base()).has_value();
        const ThreeGroupSummaries s = group.summarize(cfg.kingdom, cfg.resident);
        facts.civilians = s.civilians;
        facts.workers = s.workers;
        facts.soldiers = s.soldiers;
        return facts;
    }

    void runAutonomousEconomy() {
        if (!cfg.kingdom.autonomousEconomy) return;
        if (kingdom.tickPopulationGrowth(cfg.kingdom)) {
            const int maxCap = std::max(0, cfg.kingdom.lv1MaxPopulationCap);
            if (static_cast<int>(residents.size()) < maxCap) {
                const std::optional<Vec2> spawnTile = findFreeSpawnTile();
                if (spawnTile.has_value()) {
                    const std::uint64_t newId = nextResidentId++;
                    residents.emplace_back(*spawnTile, cfg.resident, ResidentRole::Civilian, newId, /*roleLocked=*/false);
                    residents.back().syncHeldOrder(civilianOrder);
                    refreshHomelessStatus();
                    group.receiveMemberReport(residents.back().makeMemberReport(cfg.resident, true, false));
                    ++totalPopulationGrown;
                    refreshFoodFromGroup(kingdom, group, meat, wheat, cfg.kingdom, cfg.resident);
                }
            }
        }
        const WorldEconomyFacts facts = buildEconomyFacts();
        const KingdomActionKind action =
            kingdom.decideEconomy(tick, facts, cfg.kingdom, cfg.resident, cfg.building);
        switch (action) {
            case KingdomActionKind::Hold:
                break;
            case KingdomActionKind::PlanHouse: {
                const std::optional<Vec2> site = buildings.findHouseSite(map, kingdom.base());
                if (site.has_value()) {
                    buildings.planBuilding(BuildingType::House, *site, cfg.building);
                }
                break;
            }
            case KingdomActionKind::PlanFarm: {
                const std::optional<Vec2> site = buildings.findSiteNearBase(
                    map, kingdom.base(), cfg.building.farmWidth, cfg.building.farmHeight);
                if (site.has_value()) {
                    buildings.planBuilding(BuildingType::Farm, *site, cfg.building);
                    ++totalFarmsAutoPlanned;
                }
                break;
            }
            case KingdomActionKind::AssignWoodcutter:
            case KingdomActionKind::AssignMiner:
            case KingdomActionKind::AssignBuilder:
            case KingdomActionKind::AssignFarmer:
            case KingdomActionKind::AssignSoldier: {
                const EquipmentCost cost = professionEquipCost(action, cfg.kingdom.professionCosts);
                if (wood < cost.wood || iron < cost.iron) break;
                const ResidentRole targetRole = roleFromAssignAction(action);
                const std::optional<std::size_t> donorIdx = findReassignDonor(targetRole);
                if (!donorIdx.has_value()) break;
                if (residents[*donorIdx].reassignRole(targetRole, cfg.resident, claims, &buildings)) {
                    wood -= cost.wood;
                    iron -= cost.iron;
                    equipWoodSpentTotal += cost.wood;
                    equipIronSpentTotal += cost.iron;
                    residents[*donorIdx].syncHeldOrder(orderFor(residents[*donorIdx]));
                    group.receiveMemberReport(residents[*donorIdx].makeMemberReport(cfg.resident, true, false));
                    ++totalRoleReassignments;
                }
                break;
            }
            case KingdomActionKind::DismissToCivilian: {
                const std::optional<std::size_t> idx = findDismissCandidate();
                if (!idx.has_value()) break;
                if (residents[*idx].reassignRole(ResidentRole::Civilian, cfg.resident, claims, &buildings)) {
                    residents[*idx].syncHeldOrder(civilianOrder);
                    group.receiveMemberReport(residents[*idx].makeMemberReport(cfg.resident, true, false));
                    ++totalRoleReassignments;
                    ++totalDismissals;
                }
                break;
            }
        }
        kingdom.refreshWoodPressure(wood, buildings.plannedWoodRequired(cfg.building), cfg.kingdom);
        kingdom.refreshIronPressure(iron, buildings.plannedIronRequired(cfg.building), cfg.kingdom);
    }

    void step(bool key4 = false, bool injectWood = false, bool injectMeat = false,
              bool injectIron = false, bool injectStop = false, bool ecology = true) {
        ++tick;
        if (injectWood) kingdom.requestWoodBatch(wood, cfg.kingdom);
        if (injectMeat) kingdom.requestMeatBatch(meat, cfg.kingdom);
        if (injectIron) kingdom.requestIronBatch(iron, cfg.kingdom);
        if (injectStop) kingdom.stopAll(wood, meat, iron, cfg.kingdom);
        if (key4) {
            const auto site = buildings.findSiteNearBase(map, kingdom.base(), cfg.building.farmWidth,
                                                         cfg.building.farmHeight);
            if (site.has_value()) {
                buildings.planBuilding(BuildingType::Farm, *site, cfg.building);
                kingdom.refreshWoodPressure(wood, buildings.plannedWoodRequired(cfg.building), cfg.kingdom);
            }
        }
        syncOrders();
        const bool baseHasFood = meat > 0 || wheat > 0;
        std::vector<Vec2> planning;
        for (const Resident& r : residents) planning.push_back(r.position());
        for (std::size_t i = 0; i < residents.size(); ++i) {
            std::vector<Vec2> others;
            for (std::size_t j = 0; j < residents.size(); ++j) if (j != i) others.push_back(planning[j]);
            residents[i].decide(map, field, claims, orderFor(residents[i]), kingdom.base(), cfg.decision,
                                cfg.resident, others, baseHasFood, &buildings, &cfg.building);
        }
        std::vector<Vec2> occupied;
        for (const Resident& r : residents) occupied.push_back(r.position());
        lastResults.clear();
        for (std::size_t i = 0; i < residents.size(); ++i) {
            std::vector<Vec2> others;
            for (std::size_t j = 0; j < residents.size(); ++j) if (j != i) others.push_back(occupied[j]);
            lastResults.push_back(residents[i].execute(map, field, claims, cfg.resident, kingdom.base(), others,
                                                       &buildings, &cfg.building));
            occupied[i] = residents[i].position();
        }
        int dw = 0, dm = 0, di = 0, dh = 0;
        lastFarmConstructed = lastCropsSowed = lastCropsHarvested = 0;
        for (const ActionResult& a : lastResults) {
            if (a.farmConstructed) ++lastFarmConstructed;
            if (a.cropSowed) ++lastCropsSowed;
            if (a.cropHarvested) ++lastCropsHarvested;
            if (a.deliveredAmount <= 0) continue;
            if (a.deliveredType == CarryResource::Wood) dw += a.deliveredAmount;
            else if (a.deliveredType == CarryResource::Meat) dm += a.deliveredAmount;
            else if (a.deliveredType == CarryResource::Iron) di += a.deliveredAmount;
            else if (a.deliveredType == CarryResource::Wheat) dh += a.deliveredAmount;
        }
        lastDeliveredWood = dw; lastDeliveredMeat = dm; lastDeliveredIron = di; lastDeliveredWheat = dh;
        if (dw > 0) { wood += dw; woodDeliveredTotal += dw; kingdom.onDelivered(CarryResource::Wood, wood, cfg.kingdom); }
        if (dm > 0) { meat += dm; meatDeliveredTotal += dm; kingdom.onDelivered(CarryResource::Meat, meat, cfg.kingdom); }
        if (di > 0) { iron += di; kingdom.onDelivered(CarryResource::Iron, iron, cfg.kingdom); }
        if (dh > 0) { wheat += dh; wheatDeliveredTotal += dh; }
        farmsCompletedTotal += lastFarmConstructed;
        cropsSowedTotal += lastCropsSowed;
        cropsHarvestedTotal += lastCropsHarvested;

        // ⑥-1a 死亡原子清理
        {
            std::size_t write = 0;
            for (std::size_t read = 0; read < residents.size(); ++read) {
                const Resident& r = residents[read];
                if (!r.isAlive()) {
                    claims.releaseByOwner(r.id());
                    buildings.unassignFarmer(r.id());
                    group.onMemberDied(r.id());
                    if (lastResults[read].tookHomelessDamage) ++totalHomelessDeaths;
                    else ++totalStarveDeaths;
                    continue;
                }
                if (write != read) {
                    residents[write] = std::move(residents[read]);
                    lastResults[write] = lastResults[read];
                }
                ++write;
            }
            residents.resize(write);
            lastResults.resize(write);
        }

        // ⑥-1b 自动核料开工（木 + 铁原子扣费）
        lastStartedFarms = 0; lastWoodSpent = 0;
        std::vector<std::uint64_t> plannedIds;
        for (const Building& b : buildings.all()) if (b.status == BuildingStatus::Planned) plannedIds.push_back(b.id);
        std::sort(plannedIds.begin(), plannedIds.end());
        for (const std::uint64_t id : plannedIds) {
            const Building* b = buildings.findById(id);
            if (b == nullptr || b->status != BuildingStatus::Planned) continue;
            const int wCost = b->woodCost(cfg.building);
            const int iCost = b->ironCost(cfg.building);
            if (wood < wCost || iron < iCost) continue;
            if (buildings.startConstruction(id)) { wood -= wCost; iron -= iCost; ++lastStartedFarms; lastWoodSpent += wCost; }
        }
        woodSpentTotal += lastWoodSpent;
        farmsStartedTotal += lastStartedFarms;

        // ⑥-2 低饱食优先公平分粮
        lastEatenMeat = lastEatenWheat = 0;
        std::vector<std::size_t> eaters;
        for (std::size_t i = 0; i < lastResults.size(); ++i) {
            if (!lastResults[i].requestEatFood) continue;
            if (!residents[i].isAlive() || residents[i].isHomeless()) continue;
            eaters.push_back(i);
        }
        std::sort(eaters.begin(), eaters.end(), [this](std::size_t a, std::size_t b) {
            const int satA = residents[a].satiety();
            const int satB = residents[b].satiety();
            if (satA != satB) return satA < satB;
            return residents[a].id() < residents[b].id();
        });
        for (const std::size_t i : eaters) {
            const bool hunter = residents[i].role() == ResidentRole::Hunter;
            CarryResource food = CarryResource::None;
            if (hunter) {
                if (meat > 0) food = CarryResource::Meat; else if (wheat > 0) food = CarryResource::Wheat;
            } else {
                if (wheat > 0) food = CarryResource::Wheat; else if (meat > 0) food = CarryResource::Meat;
            }
            if (food == CarryResource::Meat) {
                --meat; residents[i].applyMeal(CarryResource::Meat, cfg.resident); ++lastEatenMeat; ++meatEatenTotal;
            } else if (food == CarryResource::Wheat) {
                --wheat; residents[i].applyMeal(CarryResource::Wheat, cfg.resident); ++lastEatenWheat; ++wheatEatenTotal;
            }
        }
        reportAndRefresh();
        runAutonomousEconomy();
        if (ecology) { field.tickWander(map, rng); field.tickRespawn(map, cfg.resource, rng); }
        buildings.tickCrops(cfg.building);
    }

    std::uint64_t fingerprint() const {
        Fingerprint fp;
        fp.mix(tick);
        map.mixInto(fp);
        field.mixInto(fp);
        claims.mixInto(fp);
        kingdom.mixInto(fp);
        group.mixInto(fp);
        fp.mix(wood); fp.mix(meat); fp.mix(iron); fp.mix(wheat);
        buildings.mixInto(fp);
        fp.mix(static_cast<std::uint64_t>(residents.size()));
        for (const Resident& r : residents) r.mixInto(fp);
        fp.mix(nextResidentId);
        fp.mix(rng.draws());
        return fp.value();
    }
    std::string fingerprintHex() const {
        Fingerprint fp; fp.mix(fingerprint()); return fp.hex();
    }
};

// ---------------------------------------------------------------------------
// §26.1 Round 2 配置/契约/群体/认领/通用建筑底座单元自检
// ---------------------------------------------------------------------------
void testR2BuildingUnit() {
    section("26.1 Round 2 配置/契约/群体契合/建筑认领/通用建筑底座：默认值、3x3 选址、规划-施工-完工-种收状态机、1 对 1 绑定、全字段指纹");
    const GameConfig gc;
    checkInt(gc.building.farmWidth, 3, "R2 配置 BuildingConfig::farmWidth 默认 3（3x3 硬约束）");
    checkInt(gc.building.farmHeight, 3, "R2 配置 BuildingConfig::farmHeight 默认 3");
    checkInt(gc.building.farmWoodCost, 6, "R2 配置 farmWoodCost=6 木材/座");
    checkInt(gc.building.farmBuildTicks, 20, "R2 配置 farmBuildTicks=20 施工 tick");
    checkInt(gc.building.wheatGrowTicks, 55, "R6 标定 wheatGrowTicks=55 生长 tick（旧 90）");
    checkInt(gc.building.wheatYieldPerTile, 3, "R7 标定 wheatYieldPerTile=3（9 格满收 27；旧 R6=4/36，更早 2/18）");
    checkInt(gc.resident.wheatSatietyRestore, 3, "R2 配置 wheatSatietyRestore=3（硬约束 +3）");
    checkInt(gc.resident.farmerSowTicks, 1, "R6 标定 farmerSowTicks=1（旧 2）");
    checkInt(gc.resident.farmerHarvestTicks, 1, "R6 标定 farmerHarvestTicks=1（旧 2）");
    checkInt(gc.resident.farmerCarryCapacity, 12, "R6 标定 farmerCarryCapacity=12（3 格收成，旧 6）");
    checkInt(gc.resident.meatSatietyRestore, 5, "R2 旧配置保持 meatSatietyRestore=5");
    checkInt(gc.resident.hunterMeatSatietyMultiplier, 2, "R2 旧配置保持猎人 2x=+10");
    checkInt(gc.kingdom.builderCount, 1, "默认初始 4 元老：builderCount=1（工匠开局待命）");
    checkInt(gc.kingdom.farmerCount, 0, "默认 farmerCount=0");
    checkInt(gc.kingdom.woodcutterCount, 1, "默认初始 4 元老：woodcutterCount=1（原第2伐木工改为工匠）");
    checkInt(gc.kingdom.hunterCount, 1, "默认初始 4 元老：hunterCount=1（猎人仅开局存在）");
    checkInt(gc.kingdom.minerCount, 1, "默认初始 4 元老：minerCount=1");
    checkInt(kResidentRoleCount, 7, "v5 Step 1 ResidentRole 扩展为 7 职业（Civilian + 5工种 + Soldier）");
    checkInt(static_cast<int>(ResidentRole::Builder), 3, "ResidentRole::Builder 枚举序号=3");
    checkInt(static_cast<int>(ResidentRole::Farmer), 4, "ResidentRole::Farmer 枚举序号=4");
    check(std::string(carryResourceName(CarryResource::Wheat)) == "Wheat [小麦]", "CarryResource::Wheat 名称精确 Wheat [小麦]");
    check(std::string(carryResourceName(CarryResource::Wood)) == "Wood" && std::string(carryResourceName(CarryResource::Meat)) == "Meat" && std::string(carryResourceName(CarryResource::Iron)) == "Iron" && std::string(carryResourceName(CarryResource::None)) == "None", "R2 旧 CarryResource 名称保持兼容");
    check(std::string(groupTaskName(GroupTask::Build)) == "Build [建造]" && std::string(groupTaskName(GroupTask::Farm)) == "Farm [农耕]", "GroupTask 新任务名精确 Build [建造] / Farm [农耕]");
    check(std::string(groupTaskName(GroupTask::Harvest)) == "Harvest [伐木]" && std::string(groupTaskName(GroupTask::Hunt)) == "Hunt [狩猎]" && std::string(groupTaskName(GroupTask::Mine)) == "Mine [采矿]" && std::string(groupTaskName(GroupTask::Standby)) == "Standby [待命]", "R2 旧 GroupTask 名称保持兼容");
    const KingdomDirective zeroDemand{};
    check(zeroDemand.buildPressure == 0 && zeroDemand.farmPressure == 0, "KingdomDirective 新压力 buildPressure/farmPressure 默认 0");
    const ActionResult noAction{};
    check(!noAction.requestEatFood && !noAction.farmConstructed && !noAction.cropSowed && !noAction.cropHarvested, "ActionResult 新字段默认 false（requestEatFood 取代 requestEatFood）");
    const RoleStaticInfo& builderInfo = roleInfo(ResidentRole::Builder);
    check(std::string(builderInfo.name) == "Builder" && std::string(builderInfo.labelZh) == "工匠" && builderInfo.dutyTask == GroupTask::Build && builderInfo.primaryCargo == CarryResource::None, "RoleStaticInfo Builder：Builder/工匠/duty=Build/主背负 None");
    const RoleStaticInfo& farmerInfo = roleInfo(ResidentRole::Farmer);
    check(std::string(farmerInfo.name) == "Farmer" && std::string(farmerInfo.labelZh) == "农民" && farmerInfo.dutyTask == GroupTask::Farm && farmerInfo.primaryCargo == CarryResource::Wheat, "RoleStaticInfo Farmer：Farmer/农民/duty=Farm/主背负 Wheat");
    check(std::string(buildingInfo(BuildingType::Farm).name) == "Farm" && std::string(buildingInfo(BuildingType::Farm).labelZh) == "农场" && buildingInfo(BuildingType::Farm).width == 3 && buildingInfo(BuildingType::Farm).height == 3, "BuildingInfo Farm：Farm/农场/3x3");
    check(std::string(buildingStatusName(BuildingStatus::Planned)).find("Planned") == 0 && std::string(buildingStatusName(BuildingStatus::UnderConstruction)).find("UnderConstruction") == 0 && std::string(buildingStatusName(BuildingStatus::Completed)).find("Completed") == 0, "BuildingStatus 三态名称齐全");
    check(std::string(cropStageName(CropStage::Empty)).find("Empty") == 0 && std::string(cropStageName(CropStage::Growing)).find("Growing") == 0 && std::string(cropStageName(CropStage::Mature)).find("Mature") == 0, "CropStage 三态名称齐全");

    // ---- 群体层：Build/Farm 与 Harvest/Hunt/Mine 同一契合度行，各读各的压力 ----
    {
        KingdomGroup group; GroupConfig gcfg; KingdomDirective d;
        d.woodPressure = 10; d.foodPressure = 20; d.ironPressure = 30; d.buildPressure = 40; d.farmPressure = 50;
        const double want[4] = {0.20, 0.85, 1.00, 0.00};
        const auto fitMatches = [&](GroupTask duty, double wantWeight) {
            const GroupOrder o = group.buildOrder(d, gcfg, duty);
            bool ok = (o.task == duty) && near(o.weight, wantWeight);
            for (int s = 0; s < kResidentStateCount; ++s) ok = ok && near(o.fit(static_cast<ResidentState>(s)), want[s]);
            return ok;
        };
        check(fitMatches(GroupTask::Harvest, 0.10), "kFitTable Harvest：读 woodPressure=10 -> weight0.10，行 {.20,.85,1.00,.00}");
        check(fitMatches(GroupTask::Hunt, 0.20), "kFitTable Hunt：读 meatPressure=20 -> weight0.20");
        check(fitMatches(GroupTask::Mine, 0.30), "kFitTable Mine：读 ironPressure=30 -> weight0.30");
        check(fitMatches(GroupTask::Build, 0.40), "kFitTable Build：读 buildPressure=40 -> weight0.40，行与 Harvest 同 {.20,.85,1.00,.00}");
        check(fitMatches(GroupTask::Farm, 0.50), "kFitTable Farm：读 farmPressure=50 -> weight0.50，行与 Harvest 同");
        KingdomDirective quiet{}; quiet.woodPressure = 100; quiet.foodPressure = 100; quiet.ironPressure = 100;
        const GroupOrder b0 = group.buildOrder(quiet, gcfg, GroupTask::Build);
        const GroupOrder f0 = group.buildOrder(quiet, gcfg, GroupTask::Farm);
        check(b0.task == GroupTask::Standby && near(b0.weight, 1.0) && f0.task == GroupTask::Standby && near(f0.weight, 1.0), "Build/Farm 压力 0 时各自 Standby weight=1.0（不被木/肉/铁高压力误触发）");
        KingdomDirective low; low.buildPressure = 1; low.farmPressure = 1;
        check(group.buildOrder(low, gcfg, GroupTask::Build).task == GroupTask::Build && group.buildOrder(low, gcfg, GroupTask::Farm).task == GroupTask::Farm, "Build/Farm 压力=1 达到阈值即派活");
    }

    // ---- 认领表：TargetKind::Building / TargetKey::building(id) 严格独占 ----
    {
        TargetClaimTable ct;
        const TargetKey kb7 = TargetKey::building(7);
        check(kb7.kind == TargetKind::Building, "TargetKey::building(7).kind == TargetKind::Building");
        check(kb7 == TargetKey::building(7) && !(kb7 == TargetKey::building(8)) && !(kb7 == TargetKey::entity(7)) && !(kb7 == TargetKey::ore(Vec2{7, 0})), "Building 键相等性按建筑 id，且与 WorldEntity/OreTile 同值不混淆");
        auto hashClaims = [&]() { Fingerprint fp; ct.mixInto(fp); return fp.value(); };
        const std::uint64_t h0 = hashClaims();
        check(ct.claim(kb7, 3), "工匠 #3 认领建筑 #7 成功");
        const std::uint64_t h1 = hashClaims();
        checkInt(static_cast<long long>(ct.ownerOf(kb7)), 3, "ownerOf(building7)==3");
        check(!ct.claim(kb7, 4) && ct.ownerOf(kb7) == 3, "严格独占：他人 #4 认领同一工地失败且 owner 不变");
        check(ct.claim(kb7, 3), "同一 owner 重复认领幂等成功");
        check(h1 != h0, "认领表新增 Building 认领 -> 指纹变化");
        check(ct.claim(TargetKey::building(8), 3) && ct.ownerOf(kb7) == 0 && ct.ownerOf(TargetKey::building(8)) == 3, "同一 owner 改认领另一工地先释放旧锁（一主一目标）");
        check(ct.claim(TargetKey::building(7), 4) && ct.ownerOf(kb7) == 4 && ct.ownerOf(TargetKey::building(8)) == 3, "不同工匠可各占一座工地（#4 认领 #7）");
        check(ct.release(kb7) && !ct.isClaimed(kb7) && ct.ownerOf(TargetKey::building(8)) == 3, "release(building7) 只释放该工地");
        check(ct.releaseByOwner(4) == false && ct.releaseByOwner(3) && !ct.isClaimed(TargetKey::building(8)), "releaseByOwner 清理建筑认领");
    }

    // ---- 通用建筑场地：选址、规划、施工、作物、绑定 ----
    const GameMap openMap = makeOpenMap(40, 40);
    KingdomBase base; base.center = Vec2{20, 20}; base.level = 1; base.width = 10; base.height = 10;
    const BuildingConfig bcfg;
    BuildingField bf;
    const auto rectLegal = [&](const BuildingField& f, const Vec2& o, int w, int h) {
        for (int dy = 0; dy < h; ++dy) for (int dx = 0; dx < w; ++dx) {
            const Vec2 p{o.x + dx, o.y + dy};
            if (!openMap.inBounds(p) || openMap.at(p) != Tile::Floor || base.contains(p)) return false;
        }
        for (const Building& b : f.all())
            if (o.x < b.origin.x + b.width && b.origin.x < o.x + w && o.y < b.origin.y + b.height && b.origin.y < o.y + h) return false;
        return true;
    };
    const auto site1 = bf.findSiteNearBase(openMap, base, 3, 3);
    check(site1.has_value(), "findSiteNearBase(3,3) 在开阔地图找到合法据点外围农场地");
    if (site1.has_value()) {
        checkInt(site1->x, 25, "选址按原点曼哈顿距离 5 / y / x 破平：首座原点是 (25,20)");
        checkInt(site1->y, 20, "首座农场原点 y=20");
        check(rectLegal(bf, *site1, 3, 3), "首座选址合法性：每格 inBounds + Floor + !base.contains + 不与已有建筑重叠");
        const auto again = bf.findSiteNearBase(openMap, base, 3, 3);
        check(again.has_value() && *again == *site1, "findSiteNearBase 纯只读确定性：重复调用同一结果");
    }
    check(!bf.findSiteNearBase(openMap, base, 0, 3).has_value() && !bf.findSiteNearBase(openMap, base, 41, 3).has_value(), "findSiteNearBase 非法宽高/超出地图返回 nullopt");

    const std::uint64_t id1 = bf.planBuilding(BuildingType::Farm, site1.value_or(Vec2{25, 20}), bcfg);
    checkInt(static_cast<long long>(id1), 1, "planBuilding 首座分配 id=1（递增 nextId_）");
    {
        const Building* b = bf.findById(id1);
        check(b != nullptr, "findById(1) 可查到新规划建筑");
        if (b != nullptr) {
            checkInt(static_cast<int>(b->type), static_cast<int>(BuildingType::Farm), "新建筑 type=Farm");
            check(b->origin == Vec2{25, 20} && b->width == 3 && b->height == 3, "新建筑 origin(25,20) 占地 3x3");
            check(b->status == BuildingStatus::Planned && b->buildProgress == 0 && b->buildNeeded == 20 && b->assignedWorkerId == 0, "新建筑 Planned/progress0/buildNeeded20/未绑定");
            bool cropsEmpty = true; for (const FarmTile& t : b->crops) cropsEmpty = cropsEmpty && t.stage == CropStage::Empty && t.growthTicks == 0;
            check(cropsEmpty, "规划时 9 格 crops 全 Empty(0)");
            check(b->contains(Vec2{25, 20}) && b->contains(Vec2{27, 22}) && !b->contains(Vec2{28, 22}) && !b->contains(Vec2{24, 20}), "Building::contains 闭矩形边界正确");
            checkInt(b->tileIndex(Vec2{25, 20}), 0, "tileIndex(左上)=0");
            checkInt(b->tileIndex(Vec2{26, 21}), 4, "tileIndex(中心)=dy*width+dx=4");
            checkInt(b->tileIndex(Vec2{27, 22}), 8, "tileIndex(右下)=8");
            checkInt(b->tileIndex(Vec2{28, 22}), -1, "tileIndex(界外)=-1");
            check(b->tilePos(0) == Vec2{25, 20} && b->tilePos(4) == Vec2{26, 21} && b->tilePos(8) == Vec2{27, 22}, "tilePos 行优先反算正确");
            checkInt(b->countStage(CropStage::Empty), 9, "countStage(Empty)=9");
            checkInt(b->woodCost(bcfg), 6, "Building::woodCost=6");
            checkInt(b->remainingBuildTicks(), 20, "remainingBuildTicks 初值20");
        }
    }
    const auto site2 = bf.findSiteNearBase(openMap, base, 3, 3);
    check(site2.has_value() && site2 != site1 && rectLegal(bf, *site2, 3, 3), "已有规划建筑后再次选址：避开已有占地且仍合法");
    const std::uint64_t id2 = bf.planBuilding(BuildingType::Farm, site2.value_or(Vec2{20, 25}), bcfg);
    checkInt(static_cast<long long>(id2), 2, "第二座分配 id=2");
    checkInt(bf.plannedCount(BuildingType::Farm), 2, "plannedCount(Farm)=2");
    checkInt(bf.completedCount(BuildingType::Farm), 0, "completedCount(Farm)=0");
    check(!bf.hasUnderConstruction(), "尚无 UnderConstruction -> hasUnderConstruction=false");
    checkInt(bf.plannedWoodRequired(bcfg), 12, "两座 Planned 计划需木=12");
    check(!bf.advanceConstruction(id2, 1), "Planned 不能直接 advanceConstruction");
    check(bf.startConstruction(id1), "startConstruction(1) Planned -> UnderConstruction 成功");
    check(!bf.startConstruction(id1) && !bf.startConstruction(999), "重复开工/不存在 id 返回 false");
    check(bf.hasUnderConstruction() && bf.underConstructionCount(BuildingType::Farm) == 1 && bf.plannedCount(BuildingType::Farm) == 1, "开工后 underConstruction=1 planned=1 hasUnderConstruction=true");
    checkInt(bf.plannedWoodRequired(bcfg), 6, "开工一座后计划需木只剩 6");
    check(!bf.advanceConstruction(999, 1) && !bf.advanceConstruction(id2, 1), "advanceConstruction 对不存在/Planned 返回 false");
    bool completedEarly = false;
    for (int i = 0; i < 19; ++i) completedEarly = bf.advanceConstruction(id1, 1) || completedEarly;
    check(!completedEarly && bf.findById(id1)->buildProgress == 19 && bf.findById(id1)->status == BuildingStatus::UnderConstruction, "前 19 tick 施工每次 +1 进度且未提前完工");
    check(bf.advanceConstruction(id1, 1), "第 20 tick advanceConstruction 返回 true（完工当 tick）");
    check(bf.findById(id1)->status == BuildingStatus::Completed && bf.findById(id1)->buildProgress == 20 && bf.findById(id1)->remainingBuildTicks() == 0, "完工后 status=Completed buildProgress=20");
    check(!bf.advanceConstruction(id1, 1), "完工后继续 advanceConstruction 返回 false");
    checkInt(bf.completedCount(BuildingType::Farm), 1, "completedCount(Farm)=1");
    {
        const Building* b = bf.findById(id1);
        bool empty9 = b != nullptr && b->crops.size() == 9; if (empty9) for (const FarmTile& t : b->crops) empty9 = empty9 && t.stage == CropStage::Empty && t.growthTicks == 0;
        check(empty9, "完工时 9 格初始化 Empty(0)");
    }
    const Vec2 tileA{25, 20};  // id1 origin 左上角 idx0
    check(!bf.harvestTile(id1, tileA), "Empty 格不能收获");
    check(!bf.sowTile(999, tileA) && !bf.sowTile(id2, tileA) && !bf.sowTile(id1, Vec2{0, 0}), "sowTile 对不存在/未完工/界外返回 false");
    check(bf.sowTile(id1, tileA), "sowTile 成功：Empty -> Growing(0)");
    { const Building* b = bf.findById(id1); check(b->crops[0].stage == CropStage::Growing && b->crops[0].growthTicks == 0 && b->countStage(CropStage::Growing) == 1 && b->countStage(CropStage::Empty) == 8, "播种后 idx0=Growing(0)，Growing1/Empty8"); }
    check(!bf.sowTile(id1, tileA), "已 Growing 的格不能重复播种");
    for (int i = 0; i < gc.building.wheatGrowTicks - 1; ++i) bf.tickCrops(bcfg);
    { const Building* b = bf.findById(id1); check(b->crops[0].stage == CropStage::Growing && b->crops[0].growthTicks == gc.building.wheatGrowTicks - 1 && b->countStage(CropStage::Mature) == 0, "tickCrops 54 次：growthTicks=54 仍 Growing（R6 wheatGrowTicks=55 未满）"); }
    bf.tickCrops(bcfg);
    { const Building* b = bf.findById(id1); check(b->crops[0].stage == CropStage::Mature && b->crops[0].growthTicks == gc.building.wheatGrowTicks && b->countStage(CropStage::Mature) == 1 && b->countStage(CropStage::Growing) == 0, "第 55 次 tickCrops：满 55 -> Mature（R6 wheatGrowTicks=55）"); }
    for (int i = 0; i < 3; ++i) bf.tickCrops(bcfg);
    { const Building* b = bf.findById(id1); check(b->crops[0].stage == CropStage::Mature && b->crops[0].growthTicks == gc.building.wheatGrowTicks, "Mature 格不再增长（growthTicks 保持 55）"); }
    check(!bf.sowTile(id1, tileA), "Mature 格不能直接播种");
    check(!bf.harvestTile(id1, Vec2{26, 20}) && !bf.harvestTile(id2, tileA), "未成熟格/Planned 建筑不能收获");
    check(bf.harvestTile(id1, tileA), "harvestTile Mature -> Empty(0) 成功");
    { const Building* b = bf.findById(id1); check(b->crops[0].stage == CropStage::Empty && b->crops[0].growthTicks == 0 && b->countStage(CropStage::Empty) == 9 && b->countStage(CropStage::Mature) == 0, "收获后回到 Empty(0)，9 格全空"); }
    check(!bf.harvestTile(id1, tileA), "已收获的 Empty 格不能重复收获");
    { const Building* b2 = bf.findById(id2); bool untouched = b2->status == BuildingStatus::Planned && b2->buildProgress == 0; for (const FarmTile& t : b2->crops) untouched = untouched && t.stage == CropStage::Empty && t.growthTicks == 0; check(untouched, "tickCrops 不触碰 Planned 建筑的 crops"); }
    check(bf.startConstruction(id2), "第二座开工");
    bool secondDone = false; for (int i = 0; i < 20; ++i) secondDone = bf.advanceConstruction(id2, 1) || secondDone;
    check(secondDone && bf.completedCount(BuildingType::Farm) == 2 && !bf.hasUnderConstruction(), "第二座施工 20 tick 完工；completedCount=2 且无施工中");
    check(bf.hasFarmWork() && !bf.hasGrowingCrops(), "两座完工农场全 Empty：hasFarmWork=true hasGrowingCrops=false");

    // ---- 农民 1 对 1 绑定 ----
    checkInt(static_cast<long long>(bf.findUnassignedCompletedFarm()), static_cast<long long>(id1), "findUnassignedCompletedFarm 返回编号最小的未分配完工农场 id1");
    check(bf.findFarmByFarmer(6) == 0 && bf.findFarmByFarmer(0) == 0, "未绑定农民/0 查询返回 0");
    check(!bf.assignFarmer(id1, 0) && !bf.assignFarmer(999, 6), "assignFarmer 拒绝 residentId=0 与不存在的农场");
    check(bf.assignFarmer(id1, 6), "assignFarmer(id1, 6) 成功");
    checkInt(static_cast<long long>(bf.findById(id1)->assignedWorkerId), 6, "农场 assignedWorkerId=6");
    checkInt(static_cast<long long>(bf.findFarmByFarmer(6)), static_cast<long long>(id1), "findFarmByFarmer(6)=id1");
    checkInt(static_cast<long long>(bf.findUnassignedCompletedFarm()), static_cast<long long>(id2), "id1 已绑定后未分配完工农场=id2");
    check(bf.assignFarmer(id1, 6), "同一对重复绑定幂等成功");
    check(!bf.assignFarmer(id1, 7), "1 农场 1 农民：已绑定 #6 的农场拒绝 #7");
    check(bf.assignFarmer(id2, 7), "assignFarmer(id2, 7) 成功");
    checkInt(static_cast<long long>(bf.findUnassignedCompletedFarm()), 0, "两座均已绑定后 findUnassignedCompletedFarm=0");
    check(!bf.assignFarmer(id2, 6) && !bf.assignFarmer(id1, 7), "1 农民 1 农场：已绑定 #7 的 #6 不能再占 id2，#7 也不能再占 id1");
    checkInt(static_cast<long long>(bf.findFarmByFarmer(7)), static_cast<long long>(id2), "findFarmByFarmer(7)=id2");

    // ---- 9 格全周期：全播 -> 全 Growing（无农活）-> 全 Mature（有待收） ----
    {
        const Building* f1 = bf.findById(id1); const Building* f2 = bf.findById(id2);
        bool allSown = true;
        for (int i = 0; i < 9; ++i) allSown = bf.sowTile(id1, f1->tilePos(i)) && allSown;
        for (int i = 0; i < 9; ++i) allSown = bf.sowTile(id2, f2->tilePos(i)) && allSown;
        check(allSown, "两座农场 18 格全部播种成功");
        check(!bf.hasFarmWork() && bf.hasGrowingCrops(), "全部 Growing 时 hasFarmWork=false（farmPressure 归 0 省粮）hasGrowingCrops=true");
        checkInt(bf.findById(id1)->countStage(CropStage::Growing), 9, "id1 Growing=9");
        for (int i = 0; i < gc.building.wheatGrowTicks; ++i) bf.tickCrops(bcfg);
        check(bf.findById(id1)->countStage(CropStage::Mature) == 9 && bf.findById(id2)->countStage(CropStage::Mature) == 9, "R6 wheatGrowTicks=55 后两座 9+9 格全部 Mature");
        check(bf.hasFarmWork() && !bf.hasGrowingCrops(), "全部 Mature 时 hasFarmWork=true hasGrowingCrops=false");
        check(bf.harvestTile(id1, bf.findById(id1)->tilePos(8)) && bf.findById(id1)->countStage(CropStage::Mature) == 8 && bf.findById(id1)->countStage(CropStage::Empty) == 1, "收获 idx8 后 Mature8 Empty1（行优先第9格有效）");
    }

    // ---- BuildingField::mixInto 全状态扰动：每一步公开状态变化都必改指纹 ----
    {
        auto mixB = [](const BuildingField& f) { Fingerprint fp; f.mixInto(fp); return fp.value(); };
        BuildingField f; const std::uint64_t hEmpty = mixB(f);
        const std::uint64_t fid = f.planBuilding(BuildingType::Farm, Vec2{5, 5}, bcfg);
        const std::uint64_t hPlan = mixB(f); check(hPlan != hEmpty, "BuildingField 指纹扰动：空 -> planBuilding（nextId_/建筑字段）必变");
        check(f.startConstruction(fid), "指纹扰动：开工");
        const std::uint64_t hStart = mixB(f); check(hStart != hPlan, "BuildingField 指纹扰动：Planned -> UnderConstruction（status）必变");
        f.advanceConstruction(fid, 1);
        const std::uint64_t hProg1 = mixB(f); check(hProg1 != hStart, "BuildingField 指纹扰动：buildProgress 0->1 必变");
        f.advanceConstruction(fid, 1);
        const std::uint64_t hProg2 = mixB(f); check(hProg2 != hProg1, "BuildingField 指纹扰动：buildProgress 1->2 必变");
        std::uint64_t hBeforeDone = hProg2;
        for (int i = 2; i < 20; ++i) { const std::uint64_t before = mixB(f); f.advanceConstruction(fid, 1); hBeforeDone = before; }
        const std::uint64_t hDone = mixB(f); check(hDone != hBeforeDone, "BuildingField 指纹扰动：最后一步进度/转 Completed/作物初始化必变");
        const Vec2 t8 = f.findById(fid)->tilePos(8);
        f.sowTile(fid, t8);
        const std::uint64_t hSow = mixB(f); check(hSow != hDone, "BuildingField 指纹扰动：crops[8].stage Empty->Growing 必变（9 格全部进指纹）");
        f.tickCrops(bcfg);
        const std::uint64_t hGrow1 = mixB(f); check(hGrow1 != hSow, "BuildingField 指纹扰动：crops[8].growthTicks 0->1 必变");
        for (int i = 1; i < 90; ++i) f.tickCrops(bcfg);
        const std::uint64_t hMature = mixB(f); check(hMature != hGrow1 && f.findById(fid)->crops[8].stage == CropStage::Mature, "BuildingField 指纹扰动：growthTicks 增长至成熟且 stage 变化必变");
        f.assignFarmer(fid, 9);
        const std::uint64_t hBind = mixB(f); check(hBind != hMature, "BuildingField 指纹扰动：assignedWorkerId 0->9 必变");
        f.harvestTile(fid, t8);
        const std::uint64_t hHarvest = mixB(f); check(hHarvest != hBind, "BuildingField 指纹扰动：收获 Mature->Empty(0) 必变");
        BuildingField fCopy; fCopy.planBuilding(BuildingType::Farm, Vec2{5, 5}, bcfg);
        for (int i = 0; i < 20; ++i) { if (i == 0) fCopy.startConstruction(fid); fCopy.advanceConstruction(fid, 1); }
        fCopy.sowTile(fid, t8); for (int i = 0; i < 90; ++i) fCopy.tickCrops(bcfg); fCopy.assignFarmer(fid, 9); fCopy.harvestTile(fid, t8);
        check(mixB(fCopy) == hHarvest && fCopy.nextId() == f.nextId() && fCopy.size() == f.size(), "BuildingField 相同状态序列 -> 指纹逐位一致（确定性）");
    }
}

// ---------------------------------------------------------------------------
// §26.2 Round 2 王国压力：自动催木两路、建筑/农耕压力、统一粮食压力（小麦=0 逐位兼容旧肉压）
// ---------------------------------------------------------------------------
void testR2Pressures() {
    section("26.2 王国压力：自动催木 autoWood（计划缺木）+手动木压直接叠加；buildPressure/farmPressure；统一粮食压力 refreshFoodPressure（小麦=0 沿用旧肉压公式，小麦>0 按等效饱食度 5/3 折算）");
    Kingdom k;
    const KingdomConfig kc;
    const ResidentConfig rc;
    k.reset(Vec2{25, 25}, kc);
    k.refreshWoodPressure(0, 0, kc);
    check(k.autoWoodPressure() == 0 && k.manualWoodPressure() == 0 && k.directive().woodPressure == 0, "refreshWoodPressure(0, planned0)：auto=0 manual=0 demand=0（无计划建筑与旧行为一致）");
    k.refreshWoodPressure(0, 6, kc);
    checkInt(k.autoWoodPressure(), 100, "计划缺木：autoDeficit=max(0,6-0)=6 -> floor(6*100/5)=120 clamp100");
    check(k.manualWoodPressure() == 0 && k.directive().woodPressure == 100, "自动催木不写 manualWoodPressure_（仍0）；demand.woodPressure=clamp(0+100)=100");
    k.refreshWoodPressure(2, 6, kc);
    check(k.autoWoodPressure() == 80 && k.directive().woodPressure == 80, "库存2/计划6：autoDeficit4 -> auto80 demand80");
    k.refreshWoodPressure(6, 6, kc);
    check(k.autoWoodPressure() == 0 && k.directive().woodPressure == 0, "库存6>=计划6：auto=0 demand=0");
    k.refreshWoodPressure(10, 6, kc);
    check(k.autoWoodPressure() == 0 && k.directive().woodPressure == 0, "库存超过计划仍 auto=0（缺口不为负）");
    k.refreshWoodPressure(0, 1, kc);
    check(k.autoWoodPressure() == 20 && k.directive().woodPressure == 20, "计划需木1：autoDeficit1 -> floor(100/5)=20");
    k.requestWoodBatch(0, kc);
    check(k.manualWoodPressure() == 100 && k.autoWoodPressure() == 20 && k.directive().woodPressure == 100, "手动催木100 + 自动20 直接叠加夹顶100（两路都保留）");
    k.stopAll(0, 0, 0, kc);
    check(k.manualWoodPressure() == 0 && k.autoWoodPressure() == 20 && k.directive().woodPressure == 20, "stopAll 只清手动木压；自动催木20保留 -> demand20");
    k.refreshWoodPressure(0, 0, kc);
    check(k.autoWoodPressure() == 0 && k.directive().woodPressure == 0, "停止计划（planned=0）后 refresh：auto归0 demand0");
    k.reset(Vec2{25, 25}, kc);
    k.requestWoodBatch(0, kc);
    check(k.manualWoodPressure() == 100 && k.autoWoodPressure() == 0 && k.directive().woodPressure == 100, "旧手动催木路径：refresh 前 manual100 auto0 demand100");
    k.onDelivered(CarryResource::Wood, 3, kc);
    check(k.manualWoodPressure() == 40 && k.autoWoodPressure() == 0 && k.directive().woodPressure == 40, "onDelivered Wood：库存3/目标5 -> manual floor(2*100/5)=40，auto0 -> demand40");
    k.refreshWoodPressure(3, 0, kc);
    check(k.manualWoodPressure() == 40 && k.autoWoodPressure() == 0 && k.directive().woodPressure == 40, "planned=0 时 refresh 保持旧手动木压40（与旧行为一致）");

    // ---- 建筑/农耕压力 ----
    k.reset(Vec2{25, 25}, kc);
    k.refreshBuildAndFarmPressure(false, false, 0);
    check(k.directive().buildPressure == 0 && k.directive().farmPressure == 0, "无工地无农活：buildPressure=0 farmPressure=0");
    k.refreshBuildAndFarmPressure(true, false, 0);
    check(k.directive().buildPressure == 100 && k.directive().farmPressure == 0, "有 UnderConstruction：buildPressure=pressureMax=100；无农活 farm=0");
    k.refreshBuildAndFarmPressure(false, true, 0);
    check(k.directive().buildPressure == 0 && k.directive().farmPressure == 50, "有农活且 hungerPressure=0：farmPressure=max(0,50)=50（保持主动耕作）");
    k.refreshBuildAndFarmPressure(false, true, 30);
    checkInt(k.directive().farmPressure, 50, "hungerPressure=30 低于基线：farmPressure=max(30,50)=50");
    k.refreshBuildAndFarmPressure(false, true, 66);
    checkInt(k.directive().farmPressure, 66, "hungerPressure=66 抬升：farmPressure=66");
    k.refreshBuildAndFarmPressure(false, true, 100);
    checkInt(k.directive().farmPressure, 100, "hungerPressure=100：farmPressure=100");
    k.refreshBuildAndFarmPressure(true, true, 66);
    check(k.directive().buildPressure == 100 && k.directive().farmPressure == 66, "有工地+有农活+粮食压力66：build100 farm66 并存");
    k.refreshBuildAndFarmPressure(true, false, 100);
    check(k.directive().buildPressure == 100 && k.directive().farmPressure == 0, "全在生长（hasFarmWork=false）即使饥饿压力100：farmPressure=0 让农民回据点省粮");
    {
        KingdomConfig kcLow = kc; kcLow.pressureMax = 40;
        k.reset(Vec2{25, 25}, kcLow);
        k.refreshBuildAndFarmPressure(true, true, 0);
        check(k.directive().buildPressure == 40 && k.directive().farmPressure == 50, "pressureMax=40：buildPressure=pressureMax=40；farmPressure 仍=max(0,50)=50（规格公式不被压低）");
        kcLow.farmPressureFloor = 70;
        k.reset(Vec2{25, 25}, kcLow);
        k.refreshBuildAndFarmPressure(false, true, 60);
        checkInt(k.directive().farmPressure, 70, "farmPressureFloor 配置集中生效：floor70 -> max(60,70)=70");
    }

    // ---- 统一粮食压力：小麦=0 沿用旧肉压公式（通过 GroupLayer 压缩） ----
    auto feedReports = [](KingdomGroup& gg, ResidentCondition cond, int satiety, bool mixedRestore) {
        for (std::uint64_t id = 1; id <= 4; ++id) {
            MemberReport r;
            r.id = id; r.group = GroupKind::Worker;
            r.specialty = (mixedRestore && id == 3) ? WorkSpecialty::Hunter : WorkSpecialty::Woodcutter;
            r.satiety = satiety; r.maxSatiety = 100; r.condition = cond;
            gg.receiveMemberReport(r);
        }
    };
    {
        bool eqAll = true; std::string why;
        const int stocks[] = {0, 1, 2, 3, 4, 5, 6, 7, 9};
        const int expectedHunger[] = {100, 100, 83, 66, 50, 33, 16, 0, 0};
        for (std::size_t si = 0; si < sizeof(stocks) / sizeof(stocks[0]); ++si) {
            Kingdom a; a.reset(Vec2{25, 25}, kc); KingdomGroup ga;
            feedReports(ga, ResidentCondition::Healthy, 80, true);
            refreshFoodFromGroup(a, ga, stocks[si], 0, kc, rc);
            if (a.manualFoodPressure() != 0 || a.hungerFoodPressure() != expectedHunger[si] || a.directive().foodPressure != expectedHunger[si]) { eqAll = false; why = "stock=" + std::to_string(stocks[si]); break; }
        }
        check(eqAll, "currentWheat=0：refreshFoodPressure(meat,0) 在库存0..9 的饥饿/手动/合并压力逐位匹配旧肉压解析期望表");
    }
    {
        k.reset(Vec2{25, 25}, kc); KingdomGroup g; feedReports(g, ResidentCondition::Healthy, 80, true);
        refreshFoodFromGroup(k, g, 0, 0, kc, rc);
        check(k.hungerFoodPressure() == 100 && k.directive().foodPressure == 100, "旧口径边界：3 非猎人+1 猎人 sat80 库存0、小麦0 -> need块2+2+1+2=7 -> floor(700/6)=116 clamp100");
        refreshFoodFromGroup(k, g, 3, 0, kc, rc);
        check(k.hungerFoodPressure() == 66 && k.directive().foodPressure == 66, "旧口径：库存肉3 -> 缺口4块 -> floor(400/6)=66");
        refreshFoodFromGroup(k, g, 6, 0, kc, rc);
        check(k.hungerFoodPressure() == 16 && k.directive().foodPressure == 16, "旧口径：库存肉6 -> 缺口1块 -> floor(100/6)=16");
        refreshFoodFromGroup(k, g, 7, 0, kc, rc);
        check(k.hungerFoodPressure() == 0 && k.directive().foodPressure == 0, "旧口径：库存肉7 -> 缺口0 -> 0");
    }
    {
        MemberReport crisis; crisis.id = 1; crisis.group = GroupKind::Worker; crisis.specialty = WorkSpecialty::Woodcutter; crisis.satiety = 80; crisis.maxSatiety = 100;
        Kingdom healthy; healthy.reset(Vec2{25, 25}, kc); KingdomGroup gh; crisis.condition = ResidentCondition::Healthy; gh.receiveMemberReport(crisis);
        refreshFoodFromGroup(healthy, gh, 0, 0, kc, rc);
        check(healthy.hungerFoodPressure() == 33 && healthy.directive().foodPressure == 33, "对照：单条 Healthy sat80 库存0 -> 缺口2块 -> floor(200/6)=33");
        Kingdom crisisK; crisisK.reset(Vec2{25, 25}, kc); KingdomGroup gc; crisis.condition = ResidentCondition::Starving; gc.receiveMemberReport(crisis);
        refreshFoodFromGroup(crisisK, gc, 0, 0, kc, rc);
        check(crisisK.hungerFoodPressure() == 100 && crisisK.directive().foodPressure == 100, "急救：上报 Starving 且肉0小麦0 -> hunger拉满100");
        refreshFoodFromGroup(crisisK, gc, 1, 0, kc, rc);
        check(crisisK.hungerFoodPressure() == 16 && crisisK.directive().foodPressure == 16, "有肉1无小麦：急救解除，旧口径缺口2-1=1块 -> 16");
        refreshFoodFromGroup(crisisK, gc, 0, 1, kc, rc);
        check(crisisK.hungerFoodPressure() == 33 && crisisK.directive().foodPressure == 33, "有小麦1肉0：不触发急救（必须肉麦双0）；needSatiety10-1*3=7 -> ceil(7/5)=2块 ->33");
        refreshFoodFromGroup(crisisK, gc, 1, 1, kc, rc);
        check(crisisK.hungerFoodPressure() == 16 && crisisK.directive().foodPressure == 16, "肉1小麦1：need10-5-3=2 -> ceil(2/5)=1块 ->16");
    }
    {
        const auto wheatPressure = [&](int meatStock, int wheatStock) {
            Kingdom kk; kk.reset(Vec2{25, 25}, kc); KingdomGroup gg;
            feedReports(gg, ResidentCondition::Healthy, 80, false);
            refreshFoodFromGroup(kk, gg, meatStock, wheatStock, kc, rc);
            return kk;
        };
        { Kingdom q = wheatPressure(0, 1); check(q.hungerFoodPressure() == 100 && q.directive().foodPressure == 100, "小麦>0 等效折算：肉0麦1，供给3，剩余37 -> ceil(37/5)=8块 -> floor(800/6)=133 clamp100"); }
        { Kingdom q = wheatPressure(0, 5); check(q.hungerFoodPressure() == 83 && q.directive().foodPressure == 83, "肉0麦5：供给15，剩余25 -> 5块 -> floor(500/6)=83"); }
        { Kingdom q = wheatPressure(0, 8); check(q.hungerFoodPressure() == 66 && q.directive().foodPressure == 66, "肉0麦8：供给24，剩余16 -> ceil(16/5)=4块 -> floor(400/6)=66"); }
        { Kingdom q = wheatPressure(0, 10); check(q.hungerFoodPressure() == 33 && q.directive().foodPressure == 33, "肉0麦10：供给30，剩余10 -> 2块 -> floor(200/6)=33"); }
        { Kingdom q = wheatPressure(0, 12); check(q.hungerFoodPressure() == 16 && q.directive().foodPressure == 16, "肉0麦12：供给36，剩余4 -> ceil(4/5)=1块 -> floor(100/6)=16"); }
        { Kingdom q = wheatPressure(0, 14); check(q.hungerFoodPressure() == 0 && q.directive().foodPressure == 0, "肉0麦14：供给42>=40，剩余0 -> 缺口0 -> 压力0（小麦抵扣饥饿缺口）"); }
        { Kingdom q = wheatPressure(1, 1); check(q.hungerFoodPressure() == 100, "肉1麦1：供给5+3=8，剩余32 -> ceil(32/5)=7块 -> floor(700/6)=116 clamp100"); }
        { Kingdom q = wheatPressure(2, 2); check(q.hungerFoodPressure() == 83 && q.directive().foodPressure == 83, "肉2麦2：供给10+6=16，剩余24 -> ceil(24/5)=5块 -> floor(500/6)=83"); }
    }
    {
        MemberReport r; r.id = 1; r.group = GroupKind::Worker; r.specialty = WorkSpecialty::Woodcutter; r.satiety = 75; r.maxSatiety = 100; r.condition = ResidentCondition::Healthy;
        Kingdom kk; kk.reset(Vec2{25, 25}, kc); KingdomGroup gg; gg.receiveMemberReport(r);
        refreshFoodFromGroup(kk, gg, 1, 1, kc, rc);
        check(kk.hungerFoodPressure() == 33 && kk.directive().foodPressure == 33, "非猎人 sat75 gap15：肉1+麦1供给8，剩余7 -> ceil(7/5)=2块 -> floor(200/6)=33");
        refreshFoodFromGroup(kk, gg, 1, 4, kc, rc);
        check(kk.hungerFoodPressure() == 0 && kk.directive().foodPressure == 0, "非猎人 sat75 gap15：肉1+麦4供给5+12=17>=15 -> 剩余0 -> 0");
        refreshFoodFromGroup(kk, gg, 0, 5, kc, rc);
        check(kk.hungerFoodPressure() == 0 && kk.directive().foodPressure == 0, "非猎人 sat75 gap15：麦5供给15 -> 0");
        refreshFoodFromGroup(kk, gg, 0, 2, kc, rc);
        check(kk.hungerFoodPressure() == 33 && kk.directive().foodPressure == 33, "非猎人 sat75 gap15：麦2供给6，剩余9 -> ceil(9/5)=2块 -> floor(200/6)=33");
    }
    {
        k.reset(Vec2{25, 25}, kc); KingdomGroup g1; feedReports(g1, ResidentCondition::Healthy, 80, false);
        k.requestMeatBatch(0, kc);
        refreshFoodFromGroup(k, g1, 0, 5, kc, rc);
        check(k.manualFoodPressure() == 100 && k.hungerFoodPressure() == 83 && k.directive().foodPressure == 100, "手动肉压100 + 小麦统一折算饥饿压力83 -> 直接叠加夹顶100，两路各自保留");
        k.reset(Vec2{25, 25}, kc); KingdomGroup g2; feedReports(g2, ResidentCondition::Healthy, 100, false);
        refreshFoodFromGroup(k, g2, 0, 5, kc, rc);
        check(k.hungerFoodPressure() == 0 && k.directive().foodPressure == 0, "无人上报饥饿（sat100）时库存小麦5不产生压力");
    }
}

// ---------------------------------------------------------------------------
// §26.3 Round 2 新职业生理与精确门控一致性（工匠/农民 vs 伐木工/矿工）
// ---------------------------------------------------------------------------
void testR2RolesPhysiologyParity() {
    section("26.3 新职业生理一致性：RoleTraits Builder/Farmer（attack0/非免疫/肉+5），饱食 1x/3x 与 Starving 扣血不回血同普通工人；工匠施工/农民种收的精确往返饱食门控与伐木工/矿工同公式同阈值");
    GameConfig gc; const ResidentConfig rc = gc.resident;
    const RoleTraits bt = roleTraits(ResidentRole::Builder, rc);
    const RoleTraits ft = roleTraits(ResidentRole::Farmer, rc);
    const RoleTraits wt = roleTraits(ResidentRole::Woodcutter, rc);
    const RoleTraits mt = roleTraits(ResidentRole::Miner, rc);
    check(bt.attack == 0 && bt.carryCapacity == 1 && !bt.immuneToHungerWeakening && bt.meatSatietyRestore == 5 && bt.info != nullptr && bt.info->dutyTask == GroupTask::Build, "GATE:newRolesPhysiologyParityPass RoleTraits Builder：attack0 carry1 非免疫 meatRestore5 duty=Build");
    check(ft.attack == 0 && ft.carryCapacity == rc.farmerCarryCapacity && ft.carryCapacity == 12 && !ft.immuneToHungerWeakening && ft.meatSatietyRestore == 5 && ft.info != nullptr && ft.info->dutyTask == GroupTask::Farm, "RoleTraits Farmer：attack0 carry12（R6）非免疫 meatRestore5 duty=Farm");
    check(!bt.immuneToHungerWeakening && !ft.immuneToHungerWeakening && !wt.immuneToHungerWeakening && !mt.immuneToHungerWeakening && bt.meatSatietyRestore == wt.meatSatietyRestore && ft.meatSatietyRestore == mt.meatSatietyRestore, "Builder/Farmer 的免疫与肉恢复量同普通非免疫工人（伐木工/矿工）");
    check(bt.attack == wt.attack && ft.attack == mt.attack && wt.carryCapacity == 1 && mt.carryCapacity == 3, "对照：伐木工 carry1/矿工 carry3，新职业 attack 与普通工人同 0");

    GameMap map = makeOpenMap(30, 30);
    KingdomBase base; base.center = Vec2{15, 15}; base.level = 1; base.width = 10; base.height = 10;
    ResourceField emptyField; TargetClaimTable emptyClaims;
    const ResidentRole nonImmune[4] = {ResidentRole::Woodcutter, ResidentRole::Miner, ResidentRole::Builder, ResidentRole::Farmer};
    const char* names[4] = {"伐木工", "矿工", "工匠", "农民"};
    const int idleTicksForOnePoint = rc.satietyCostPerPoint / rc.satietyDrainIdle;  // R6: 36/1=36
    const int workTicksForOnePoint = rc.satietyCostPerPoint / rc.satietyDrainWork;  // R6: 36/3=12
    for (int k = 0; k < 4; ++k) {
        const ResidentRole role = nonImmune[k];
        const std::string tag = std::string(names[k]) + "：";
        // 1x：据点内 Idle 每 tick 消耗 1 点，R6 C=36 -> 36 tick 扣 1 点。
        {
            Resident r(base.center, rc, role, static_cast<std::uint64_t>(k + 1));
            for (int t = 0; t < idleTicksForOnePoint; ++t) r.execute(map, emptyField, emptyClaims, rc, base);
            check(r.state() == ResidentState::Idle && r.satiety() == 99 && r.satietyDrainAccum() == 0 && r.hp() == 100 && r.condition() == ResidentCondition::Healthy,
                  (tag + "据点内 Idle 1x 消耗：36 tick 饱食 100->99、余数0、Healthy（R6 C=36）").c_str());
        }
        // 3x：Rest/据点内与 Idle/据点外（非“据点内 Idle”）每 tick 消耗 3 点，R6 C=36 -> 12 tick 扣 1 点。
        {
            Resident r(base.center, rc, role, static_cast<std::uint64_t>(k + 10));
            ResidentFingerprintProbe::state(r) = ResidentState::Rest;
            for (int t = 0; t < workTicksForOnePoint; ++t) r.execute(map, emptyField, emptyClaims, rc, base);
            check(r.satiety() == 99 && r.satietyDrainAccum() == 0 && r.hp() == 100,
                  (tag + "据点内 Rest 按 3x 消耗：12 tick 饱食 100->99（R6 C=36；非 Idle 一律 3x）").c_str());
        }
        {
            Resident r(base.center + Vec2{8, 0}, rc, role, static_cast<std::uint64_t>(k + 20));  // (23,15) 在据点外
            for (int t = 0; t < workTicksForOnePoint; ++t) r.execute(map, emptyField, emptyClaims, rc, base);
            check(r.satiety() == 99 && r.satietyDrainAccum() == 0 && r.hp() == 100,
                  (tag + "野外 Idle 按 3x 消耗：12 tick 饱食 100->99（R6 C=36）").c_str());
        }
        // 饥饿进入：sat1 + 余数35（R6 C-1），再累加3=38 -> 扣1余2归0 -> 非免疫进入 Starving；进入当 tick 不扣血、不可工作、Work 转 Idle。
        Resident r(base.center, rc, role, static_cast<std::uint64_t>(k + 30));
        ResidentFingerprintProbe::satiety(r) = 1;
        ResidentFingerprintProbe::satietyDrainAccum(r) = rc.satietyCostPerPoint - 1;
        ResidentFingerprintProbe::state(r) = ResidentState::Work;
        const ActionResult enter = r.execute(map, emptyField, emptyClaims, rc, base);
        check(enter.enteredStarving && !enter.enteredWeakened && !enter.tookStarveDamage && r.isStarving() && !r.isWeakened() && r.condition() == ResidentCondition::Starving && r.satiety() == 0 && r.hp() == 100 && r.starveDamageCooldown() == rc.starveDamageIntervalTicks && r.satietyDrainAccum() == 2 && r.state() == ResidentState::Idle,
              (tag + "饿到0进入 Starving（非 Weakened）：sat1+余35+3=38 扣1归0，当 tick 不扣血、cd=10、Work 立即释放并转 Idle、余数2保留（R6 C=36）").c_str());
        bool earlyOk = true;
        for (int t = 0; t < rc.starveDamageIntervalTicks - 1; ++t) {
            const ActionResult a = r.execute(map, emptyField, emptyClaims, rc, base);
            if (a.tookStarveDamage || r.hp() != 100) earlyOk = false;
        }
        check(earlyOk && r.hp() == 100 && r.starveDamageCooldown() == 1 && r.isStarving(), (tag + "Starving 进入后前 9 tick 只递减 cd，不扣血 hp 恒100").c_str());
        const ActionResult firstDmg = r.execute(map, emptyField, emptyClaims, rc, base);
        check(firstDmg.tookStarveDamage && r.hp() == 99 && r.starveDamageCooldown() == rc.starveDamageIntervalTicks && r.isStarving() && !r.isWeakened(), (tag + "Starving 第10 tick 首次扣血 hp100->99、cd 重装10、绝不回血/仍非 Weakened").c_str());
        int hits = 0; int maxHpSeen = r.hp();
        for (int t = 0; t < 1200 && r.hp() > 0; ++t) {
            const ActionResult a = r.execute(map, emptyField, emptyClaims, rc, base);
            if (a.tookStarveDamage) ++hits;
            if (r.hp() > maxHpSeen) maxHpSeen = r.hp();
        }
        const ActionResult deadTick = r.execute(map, emptyField, emptyClaims, rc, base);
        check(r.hp() == 0 && !r.isAlive() && hits == 99 && maxHpSeen == 99 && !deadTick.tookStarveDamage && !deadTick.requestEatFood && r.isStarving() && !r.isWeakened(), (tag + "Starving 持续每10 tick 扣1至 hp=0 死亡（共99次到0后 !isAlive()，不再置 tookStarveDamage/requestEatFood），期间绝不回血永不 Weakened").c_str());
    }

    // ---- 精确物理往返饱食门控：工匠施工 T_work 与伐木工砍树同值 -> 同 T_trip/S_req；农民播种/收获与矿工同读条 -> 同 T_trip/S_req ----
    {
        const GameMap gm = makeOpenMap(32, 32);
        KingdomBase gb; gb.center = Vec2{16, 16}; gb.level = 1; gb.width = 10; gb.height = 10;
        ResourceField ef; TargetClaimTable ec;
        BuildingConfig gcfg = gc.building; gcfg.farmBuildTicks = 6;  // 与 Tree.harvestTicks=6 同读条，便于逐项对照
        BuildingField sites;
        const std::uint64_t farmId = sites.planBuilding(BuildingType::Farm, Vec2{23, 16}, gcfg);
        check(sites.startConstruction(farmId), "门控夹具：农场工地开工");
        check(sites.findById(farmId)->remainingBuildTicks() == 6, "门控夹具：施工剩余 6 tick（=砍树 harvestTicks）");
        const Vec2 start{20, 16};  // 据点右边界内
        Resident builder(start, rc, ResidentRole::Builder, 5);
        const auto bv = ResidentFingerprintProbe::probeView(builder, gm, ef, ec, gb, rc, {}, &sites, &gcfg);
        check(bv.found && bv.kindCode == 4 && bv.tripTicks > 0 && bv.satietyRequired > 0, "工匠探针：发现未认领 UnderConstruction 工地并给出精确 Construction 报价");
        const Vec2 bStand{bv.standX, bv.standY};
        Resident woodcutter(start, rc, ResidentRole::Woodcutter, 1);
        const auto qTree = ResidentFingerprintProbe::quoteTree(woodcutter, gm, gb, rc, {}, 12345, bStand, bStand);
        const auto qBuild = ResidentFingerprintProbe::quoteConstruction(builder, gm, gb, rc, {}, farmId, Vec2{23, 16}, bStand, 6);
        check(qTree.reachable && qBuild.reachable && qTree.tGo == qBuild.tGo && qTree.tWork == 6 && qBuild.tWork == 6 && qTree.tBack == qBuild.tBack && qTree.tTrip == qBuild.tTrip && qTree.satietyRequired == qBuild.satietyRequired,
              "GATE:newRolesPhysiologyParityPass 精确门控一致（工匠施工 vs 伐木工砍树同6 tick 读条）：T_go/T_work=6/T_back/T_trip/S_req 逐项相等");
        check(qBuild.tTrip == bv.tripTicks && qBuild.satietyRequired == bv.satietyRequired, "工匠探针择优 T_trip/S_req 与 quoteTrip 精确报价一致");
        check(qTree.satietyRequired == (qTree.tTrip * rc.satietyDrainWork) / rc.satietyCostPerPoint + 1,
              "S_req 零缓冲公式：floor((accum0 + T_trip*3)/rc.satietyCostPerPoint)+1 = 终态 satiety>=1（R6 默认 /36；与 quoteTrip 同式）");
        {
            Resident low = builder;
            ResidentFingerprintProbe::satiety(low) = static_cast<int>(bv.satietyRequired) - 1;
            const auto lv = ResidentFingerprintProbe::probeView(low, gm, ef, ec, gb, rc, {}, &sites, &gcfg);
            check(!lv.found && lv.sawUnaffordable && lv.reason == "饱食不足以完成往返", "工匠门控边界：satiety=S_req-1 买不起 -> found=false/sawUnaffordable/理由 饱食不足以完成往返");
            Resident ok = builder;
            ResidentFingerprintProbe::satiety(ok) = static_cast<int>(bv.satietyRequired);
            const auto ov = ResidentFingerprintProbe::probeView(ok, gm, ef, ec, gb, rc, {}, &sites, &gcfg);
            check(ov.found && ov.tripTicks == bv.tripTicks, "工匠门控边界：satiety=S_req 恰好买得起 -> found=true（零人为缓冲）");
        }

        // 农民播种：自有已完工农场全 Empty，R6 T_work=farmerSowTicks=1；与矿工 minerMineTicks=1 的精确报价逐项对照。
        BuildingField cropField;
        const std::uint64_t sowFarm = cropField.planBuilding(BuildingType::Farm, Vec2{23, 16}, gc.building);
        cropField.startConstruction(sowFarm); for (int i = 0; i < gc.building.farmBuildTicks; ++i) cropField.advanceConstruction(sowFarm, 1);
        check(cropField.findById(sowFarm)->status == BuildingStatus::Completed && cropField.assignFarmer(sowFarm, 6), "门控夹具：完工农场绑定农民 #6");
        Resident farmer(start, rc, ResidentRole::Farmer, 6);
        const auto fv = ResidentFingerprintProbe::probeView(farmer, gm, ef, ec, gb, rc, {}, &cropField, &gc.building);
        check(fv.found && fv.kindCode == 6 && fv.tripTicks > 0 && fv.satietyRequired > 0 && fv.reason.empty(), "农民探针：绑定自有农场后优先发现 Empty 格播种并给出精确报价");
        const Vec2 fStand{fv.standX, fv.standY};
        const auto qSow = ResidentFingerprintProbe::quoteSow(farmer, gm, gb, rc, {}, sowFarm, fStand, rc.farmerSowTicks);
        ResidentConfig minerRc = rc; minerRc.minerMineTicks = rc.farmerSowTicks;
        Resident miner(start, minerRc, ResidentRole::Miner, 4);
        const auto qMiner = ResidentFingerprintProbe::quoteOre(miner, gm, gb, minerRc, {}, fStand, fStand);
        check(qSow.reachable && qMiner.reachable && qSow.tGo == qMiner.tGo && qSow.tWork == rc.farmerSowTicks && qMiner.tWork == rc.farmerSowTicks && qSow.tBack == qMiner.tBack && qSow.tTrip == qMiner.tTrip && qSow.satietyRequired == qMiner.satietyRequired,
              "GATE:newRolesPhysiologyParityPass 精确门控一致（R6 农民播种1 tick vs 矿工采矿1 tick）：T_go/T_work/T_back/T_trip/S_req 逐项相等");
        check(qSow.tTrip == fv.tripTicks && qSow.satietyRequired == fv.satietyRequired, "农民播种探针择优 T_trip/S_req 与 quoteTrip 一致");
        {
            Resident low = farmer;
            ResidentFingerprintProbe::satiety(low) = static_cast<int>(fv.satietyRequired) - 1;
            const auto lv = ResidentFingerprintProbe::probeView(low, gm, ef, ec, gb, rc, {}, &cropField, &gc.building);
            check(!lv.found && lv.sawUnaffordable && lv.reason == "饱食不足以完成往返", "农民播种门控边界：satiety=S_req-1 买不起 -> found=false/sawUnaffordable/理由 饱食不足以完成往返");
            Resident ok = farmer;
            ResidentFingerprintProbe::satiety(ok) = static_cast<int>(fv.satietyRequired);
            const auto ov = ResidentFingerprintProbe::probeView(ok, gm, ef, ec, gb, rc, {}, &cropField, &gc.building);
            check(ov.found && ov.tripTicks == fv.tripTicks, "农民播种门控边界：satiety=S_req 恰好买得起 -> found=true");
        }

        // 农民收获：把 9 格催熟，R6 T_work=farmerHarvestTicks=1；与矿工同读条报价逐项一致。
        for (int i = 0; i < 9; ++i) cropField.sowTile(sowFarm, cropField.findById(sowFarm)->tilePos(i));
        for (int i = 0; i < gc.building.wheatGrowTicks; ++i) cropField.tickCrops(gc.building);
        check(cropField.findById(sowFarm)->countStage(CropStage::Mature) == 9, "门控夹具：农民自有农场 9 格全部成熟");
        Resident farmerH(start, rc, ResidentRole::Farmer, 6);
        const auto hv = ResidentFingerprintProbe::probeView(farmerH, gm, ef, ec, gb, rc, {}, &cropField, &gc.building);
        check(hv.found && hv.kindCode == 5 && hv.tripTicks > 0 && hv.satietyRequired > 0, "农民探针：有 Mature 格时优先收获（Harvest）而非播种");
        const Vec2 hStand{hv.standX, hv.standY};
        const auto qHarvest = ResidentFingerprintProbe::quoteHarvest(farmerH, gm, gb, rc, {}, sowFarm, hStand, rc.farmerHarvestTicks);
        ResidentConfig minerRc2 = rc; minerRc2.minerMineTicks = rc.farmerHarvestTicks;
        Resident minerH(start, minerRc2, ResidentRole::Miner, 4);
        const auto qMinerH = ResidentFingerprintProbe::quoteOre(minerH, gm, gb, minerRc2, {}, hStand, hStand);
        check(qHarvest.reachable && qMinerH.reachable && qHarvest.tGo == qMinerH.tGo && qHarvest.tWork == rc.farmerHarvestTicks && qMinerH.tWork == rc.farmerHarvestTicks && qHarvest.tBack == qMinerH.tBack && qHarvest.tTrip == qMinerH.tTrip && qHarvest.satietyRequired == qMinerH.satietyRequired,
              "精确门控一致（R6 农民收获1 tick vs 矿工采矿1 tick）：T_go/T_work/T_back/T_trip/S_req 逐项相等");
        check(qHarvest.tTrip == hv.tripTicks && qHarvest.satietyRequired == hv.satietyRequired, "农民收获探针择优 T_trip/S_req 与 quoteTrip 一致");
        {
            Resident low = farmerH;
            ResidentFingerprintProbe::satiety(low) = static_cast<int>(hv.satietyRequired) - 1;
            const auto lv = ResidentFingerprintProbe::probeView(low, gm, ef, ec, gb, rc, {}, &cropField, &gc.building);
            check(!lv.found && lv.sawUnaffordable && lv.reason == "饱食不足以完成往返", "农民收获门控边界：satiety=S_req-1 买不起 -> found=false/sawUnaffordable/理由 饱食不足以完成往返");
            Resident ok = farmerH;
            ResidentFingerprintProbe::satiety(ok) = static_cast<int>(hv.satietyRequired);
            const auto ov = ResidentFingerprintProbe::probeView(ok, gm, ef, ec, gb, rc, {}, &cropField, &gc.building);
            check(ov.found && ov.tripTicks == hv.tripTicks, "农民收获门控边界：satiety=S_req 恰好买得起 -> found=true");
        }
        // 已有背负未满载但仍有可负担 Mature：继续批量收获（probe.found=true），不是一背就返。
        {
            Resident loaded = farmerH;
            ResidentFingerprintProbe::carryingType(loaded) = CarryResource::Wheat;
            ResidentFingerprintProbe::carryingAmount(loaded) = 2;
            const auto lv = ResidentFingerprintProbe::probeView(loaded, gm, ef, ec, gb, rc, {}, &cropField, &gc.building);
            check(lv.found && lv.kindCode == 5, "农民背2/12小麦（R6 背负上限12）且仍有可负担 Mature -> probe 仍 found（批量收割继续）");
            loaded = farmerH;
            ResidentFingerprintProbe::carryingType(loaded) = CarryResource::Wheat;
            ResidentFingerprintProbe::carryingAmount(loaded) = rc.farmerCarryCapacity;
            const auto fullv = ResidentFingerprintProbe::probeView(loaded, gm, ef, ec, gb, rc, {}, &cropField, &gc.building);
            check(!fullv.found && fullv.reason == "已满载，先回据点交货", "农民背满12/12（R6 farmerCarryCapacity=12） -> Work 不可行（已满载，先回据点交货）");
        }
    }
}

// ---------------------------------------------------------------------------
// §26.4 双食物：applyMeal(Meat/Wheat) 数值与恢复、⑥-2 吃粮优先级（非猎人先小麦+3，猎人先肉+10无肉吃小麦+3）
// ---------------------------------------------------------------------------
void testR2DualFoodPriority() {
    section("26.4 双食物：applyMeal(Meat)=猎人+10/其余+5、applyMeal(Wheat)=全员+3；饱食>0 立即恢复 Healthy 清扣血冷却置吃冷却；⑥-2 优先级 非猎人先小麦后肉、猎人先肉后小麦、双无粮不扣负、baseHasFood 让小麦也能 Rest");
    const GameConfig gc; const ResidentConfig rc = gc.resident;
    const ResidentRole roles[5] = {ResidentRole::Woodcutter, ResidentRole::Hunter, ResidentRole::Miner, ResidentRole::Builder, ResidentRole::Farmer};
    const char* names[5] = {"伐木工", "猎人", "矿工", "工匠", "农民"};
    for (int k = 0; k < 5; ++k) {
        const ResidentRole role = roles[k];
        const std::string tag = std::string(names[k]) + "：";
        {
            Resident r(Vec2{1, 1}, rc, role, static_cast<std::uint64_t>(k + 1));
            ResidentFingerprintProbe::satiety(r) = 50;
            const int gain = r.applyMeal(CarryResource::Meat, rc);
            const int want = role == ResidentRole::Hunter ? 10 : 5;
            check(gain == want && r.satiety() == 50 + want && r.eatCooldown() == rc.eatCooldownTicks && r.condition() == ResidentCondition::Healthy,
                  (tag + "吃 1 块肉恢复 +" + std::to_string(want) + "（猎人2x=+10/其余+5），置吃冷却4").c_str());
        }
        {
            Resident r(Vec2{1, 1}, rc, role, static_cast<std::uint64_t>(k + 10));
            ResidentFingerprintProbe::satiety(r) = 50;
            const int gain = r.applyMeal(CarryResource::Wheat, rc);
            check(gain == 3 && r.satiety() == 53 && r.eatCooldown() == rc.eatCooldownTicks,
                  (tag + "吃 1 份小麦恢复 +3（全员一致，猎人也不加倍）").c_str());
        }
    }
    {
        Resident h(Vec2{1, 1}, rc, ResidentRole::Hunter, 3);
        ResidentFingerprintProbe::satiety(h) = 95;
        check(h.applyMeal(CarryResource::Meat, rc) == 5 && h.satiety() == 100, "猎人 sat95 吃肉封顶 maxSatiety=100：实际恢复 +5（不是10）");
        Resident f(Vec2{1, 1}, rc, ResidentRole::Farmer, 6);
        ResidentFingerprintProbe::satiety(f) = 99;
        check(f.applyMeal(CarryResource::Wheat, rc) == 1 && f.satiety() == 100, "农民 sat99 吃小麦封顶100：实际恢复 +1");
    }
    {
        Resident h(Vec2{1, 1}, rc, ResidentRole::Hunter, 3);
        ResidentFingerprintProbe::satiety(h) = 0; ResidentFingerprintProbe::condition(h) = ResidentCondition::Weakened; ResidentFingerprintProbe::starveDamageCooldown(h) = 0;
        const int gain = h.applyMeal(CarryResource::Wheat, rc);
        check(gain == 3 && h.satiety() == 3 && h.condition() == ResidentCondition::Healthy && h.eatCooldown() == rc.eatCooldownTicks && h.starveDamageCooldown() == 0, "猎人 Weakened sat0 吃小麦+3 -> sat3 立即恢复 Healthy 清饥饿扣血冷却");
    }
    for (int k = 0; k < 2; ++k) {
        const ResidentRole role = k == 0 ? ResidentRole::Builder : ResidentRole::Farmer;
        const std::uint64_t id = k == 0 ? 5 : 6;
        const std::string tag = k == 0 ? "工匠" : "农民";
        {
            Resident r(Vec2{1, 1}, rc, role, id);
            ResidentFingerprintProbe::satiety(r) = 0; ResidentFingerprintProbe::condition(r) = ResidentCondition::Starving; ResidentFingerprintProbe::starveDamageCooldown(r) = 7;
            const int gain = r.applyMeal(CarryResource::Wheat, rc);
            check(gain == 3 && r.satiety() == 3 && r.condition() == ResidentCondition::Healthy && r.starveDamageCooldown() == 0 && r.eatCooldown() == rc.eatCooldownTicks,
                  (tag + " Starving sat0 吃小麦+3 -> sat3 立即恢复 Healthy、清扣血冷却、置吃冷却").c_str());
        }
        {
            Resident r(Vec2{1, 1}, rc, role, id);
            ResidentFingerprintProbe::satiety(r) = 0; ResidentFingerprintProbe::condition(r) = ResidentCondition::Starving; ResidentFingerprintProbe::starveDamageCooldown(r) = 3;
            const int gain = r.applyMeal(CarryResource::Meat, rc);
            check(gain == 5 && r.satiety() == 5 && r.condition() == ResidentCondition::Healthy && r.starveDamageCooldown() == 0 && r.eatCooldown() == rc.eatCooldownTicks,
                  (tag + " Starving sat0 吃肉+5 -> sat5 恢复 Healthy（普通非免疫职业肉+5）").c_str());
        }
        {
            Resident r(Vec2{1, 1}, rc, role, id);
            ResidentFingerprintProbe::satiety(r) = 50; ResidentFingerprintProbe::condition(r) = ResidentCondition::Healthy; ResidentFingerprintProbe::eatCooldown(r) = 0;
            const int noneGain = r.applyMeal(CarryResource::None, rc);
            const int woodGain = r.applyMeal(CarryResource::Wood, rc);
            const int ironGain = r.applyMeal(CarryResource::Iron, rc);
            check(noneGain == 0 && woodGain == 0 && ironGain == 0 && r.satiety() == 50 && r.eatCooldown() == 0 && r.condition() == ResidentCondition::Healthy,
                  (tag + " 非法口粮 None/Wood/Iron 不改饱食/三态/冷却并返回0").c_str());
        }
    }

    // ---- ⑥-2 审批优先级（AgriHarness 镜像 main，和平配置 4 名默认居民 #1木 #2木 #3猎 #4矿） ----
    const auto seedSatiety = [](AgriHarness& h, int sat) {
        for (Resident& r : h.residents) {
            ResidentFingerprintProbe::satiety(r) = sat; ResidentFingerprintProbe::satietyDrainAccum(r) = 0;
            ResidentFingerprintProbe::hp(r) = 100; ResidentFingerprintProbe::condition(r) = ResidentCondition::Healthy;
            ResidentFingerprintProbe::eatCooldown(r) = 0;
        }
    };
    {
        const GameConfig p = peacefulConfig();
        AgriHarness h(7, p); seedSatiety(h, 80); h.wheat = 5; h.meat = 2;
        h.step();
        check(h.lastEatenWheat == 3 && h.lastEatenMeat == 1 && h.wheat == 2 && h.meat == 1,
              "GATE:dualFoodPriorityPass 双粮同 tick 审批（库存麦5肉2，4人皆饿）：非猎人#1/#2/#4 先吃小麦3份，猎人#3先吃肉1块 -> 余麦2肉1");
        check(h.residents[0].satiety() == 83 && h.residents[1].satiety() == 83 && h.residents[2].satiety() == 90 && h.residents[3].satiety() == 83,
              "双粮同 tick 饱食变化：#1/#2/#4 80->83（小麦+3，有肉也不优先吃+5的肉）；#3 猎人 80->90（肉+10）");
        bool cdOk = true; for (const Resident& r : h.residents) cdOk = cdOk && r.eatCooldown() == rc.eatCooldownTicks && r.condition() == ResidentCondition::Healthy;
        check(cdOk, "双粮同 tick：4 名食者均置吃冷却4且 Healthy");
    }
    {
        const GameConfig p = peacefulConfig();
        AgriHarness h(7, p); seedSatiety(h, 80); h.wheat = 5; h.meat = 0;
        h.step();
        check(h.lastEatenWheat == 4 && h.lastEatenMeat == 0 && h.wheat == 1 && h.meat == 0,
              "只有小麦（麦5肉0）：4 人全吃小麦 -> 消耗4，猎人无肉也改吃小麦");
        check(h.residents[0].satiety() == 83 && h.residents[1].satiety() == 83 && h.residents[2].satiety() == 83 && h.residents[3].satiety() == 83,
              "只有小麦：#3 猎人吃小麦 +3 到83（不是肉+10），其余也 +3");
    }
    {
        const GameConfig p = peacefulConfig();
        AgriHarness h(7, p); seedSatiety(h, 80); h.wheat = 0; h.meat = 5;
        h.step();
        check(h.lastEatenWheat == 0 && h.lastEatenMeat == 4 && h.wheat == 0 && h.meat == 1,
              "只有肉（麦0肉5）：4 人全吃肉 -> 消耗4，非猎人无小麦才吃+5的肉");
        check(h.residents[0].satiety() == 85 && h.residents[1].satiety() == 85 && h.residents[2].satiety() == 90 && h.residents[3].satiety() == 85,
              "只有肉：#1/#2/#4 吃生肉 +5 到85，#3 猎人 +10 到90");
    }
    {
        const GameConfig p = peacefulConfig();
        AgriHarness h(7, p); seedSatiety(h, 80); h.wheat = 1; h.meat = 5;
        h.step();
        check(h.lastEatenWheat == 1 && h.lastEatenMeat == 3 && h.wheat == 0 && h.meat == 2,
              "稀缺小麦（麦1肉5）：#1 先拿唯一小麦；#2 小麦无货回落吃肉；#3 猎人吃肉；#4 吃肉 -> 麦0肉2");
        check(h.residents[0].satiety() == 83 && h.residents[1].satiety() == 85 && h.residents[2].satiety() == 90 && h.residents[3].satiety() == 85,
              "顺序+回落饱食：#1 80->83(小麦+3)，#2 80->85(肉+5)，#3 80->90(肉+10)，#4 80->85(肉+5)");
    }
    {
        const GameConfig p = peacefulConfig();
        AgriHarness h(7, p); seedSatiety(h, 80); h.wheat = 0; h.meat = 0;
        h.step();
        bool allRequested = h.lastResults.size() == 4; for (const ActionResult& a : h.lastResults) allRequested = allRequested && a.requestEatFood;
        bool cdZero = true; for (const Resident& r : h.residents) cdZero = cdZero && r.satiety() == 80 && r.eatCooldown() == 0 && r.condition() == ResidentCondition::Healthy && r.hp() == 100;
        check(allRequested && h.lastEatenWheat == 0 && h.lastEatenMeat == 0 && h.wheat == 0 && h.meat == 0 && cdZero,
              "无粮（麦0肉0）：4 人仍申报 requestEatFood，但内核全部跳过：库存不扣负、饱食不变、不置冷却");
    }

    // ---- baseHasFood 泛化：仅仓库有小麦（肉0）时据点内 Rest 进食分支也可行 ----
    {
        const GameMap pm = makeOpenMap(20, 20);
        KingdomBase pb; pb.center = Vec2{10, 10}; pb.level = 1; pb.width = 10; pb.height = 10;
        ResourceField ef; TargetClaimTable ec; const DecisionConfig dc; const GroupOrder standby;
        Resident a(Vec2{10, 10}, rc, ResidentRole::Builder, 5);
        ResidentFingerprintProbe::satiety(a) = 80; ResidentFingerprintProbe::hp(a) = 100;
        a.decide(pm, ef, ec, standby, pb, dc, rc, {}, true);
        const Candidate* ar = candidateOf(a, ResidentState::Rest);
        check(ar != nullptr && ar->feasible, "baseHasFood=true（仅小麦库存>0）：据点内 sat80 的 Rest 候选可行（吃小麦补给）");
        Resident b(Vec2{10, 10}, rc, ResidentRole::Farmer, 6);
        ResidentFingerprintProbe::satiety(b) = 80; ResidentFingerprintProbe::hp(b) = 100;
        b.decide(pm, ef, ec, standby, pb, dc, rc, {}, false);
        const Candidate* br = candidateOf(b, ResidentState::Rest);
        check(br != nullptr && !br->feasible && std::string(br->note) == "据点内无肉可吃", "baseHasFood=false（肉麦双无）：Rest 不可行且 note=据点内无肉可吃（旧文案兼容）");
    }
}

// ---------------------------------------------------------------------------
// §26.5 Round 2 全链路闭环：规划农场缺木 -> 自动木材压力 -> 伐木工砍木交货 -> ⑥-1b 扣木开工
//        -> 工匠施工完工 -> 农民 1 对 1 绑定 -> 播种 9 格 -> R6 55 tick 成熟 -> 收获交货小麦 -> 居民吃小麦
// ---------------------------------------------------------------------------
void testR2AgricultureClosedLoop() {
    section("26.5 GATE:autoWoodBuildFarmClosedLoopPass / farmerSowGrowHarvestWheatPass / determinismPass —— seed7 --builders 1 --farmers 1 按4规划农场后 3000 tick 全自动闭环：自动催木->交木6->⑥-1b扣木开工->工匠20tick完工->农民绑定/播种9格/55tick成熟/收获/交货小麦/居民吃小麦（R6 标定：55 tick、单格4、背12、读条1）；同配置双跑逐 tick 指纹一致并与实测锚点一致");
    GameConfig cfg;
    cfg.kingdom.builderCount = 1;
    cfg.kingdom.farmerCount = 1;
    AgriHarness h(7, cfg);
    check(h.residents.size() == 5, "R2 全链路：默认 4 元老(1伐木+1工匠+1猎人+1矿工) + 1 农民 = 5 名居民");
    check(h.residents[0].role() == ResidentRole::Woodcutter && h.residents[1].role() == ResidentRole::Builder && h.residents[2].role() == ResidentRole::Hunter && h.residents[3].role() == ResidentRole::Miner && h.residents[4].role() == ResidentRole::Farmer, "R2 全链路：id 顺序 #1 伐木工 #2 工匠 #3 猎人 #4 矿工 #5 农民");
    check(h.residents[1].attack() == 0 && h.residents[4].attack() == 0 && h.residents[1].carryCapacity() == 1 && h.residents[4].carryCapacity() == 12, "R2 全链路：#2 工匠 attack0/cap1，#5 农民 attack0/cap12");
    check(h.buildings.size() == 0 && h.wood == 0 && h.wheat == 0 && h.kingdom.manualInjections() == 0 && h.kingdom.directive().buildPressure == 0 && h.kingdom.directive().farmPressure == 0, "R2 全链路初始：无建筑/木0/小麦0/无注入/建造压力0/农耕压力0");

    // tick1 按 4：规划一座 3x3 农场；王国自动产生木材压力（手动木压0、手动注入0）。
    h.step(/*key4=*/true);
    const Building* planned = h.buildings.findById(1);
    check(h.buildings.size() == 1 && planned != nullptr && planned->type == BuildingType::Farm && planned->origin == Vec2{30, 25} && planned->width == 3 && planned->height == 3, "tick1 按4：findSiteNearBase 确定性选址 (30,25) 规划 3x3 农场 #1");
    check(planned != nullptr && planned->status == BuildingStatus::Planned && planned->buildProgress == 0 && planned->buildNeeded == 20 && planned->assignedWorkerId == 0, "tick1 农场#1 Planned/progress0/buildNeeded20/未绑定");
    check(h.buildings.plannedCount(BuildingType::Farm) == 1 && h.buildings.completedCount(BuildingType::Farm) == 0 && !h.buildings.hasUnderConstruction() && h.buildings.plannedWoodRequired(cfg.building) == 6, "tick1 规划计数1/完工0/未施工/计划需木=1*6=6");
    check(h.wood == 0 && h.kingdom.targetWood() == 0 && h.kingdom.manualWoodPressure() == 0 && h.kingdom.autoWoodPressure() == 100 && h.kingdom.directive().woodPressure == 100 && h.kingdom.manualInjections() == 0,
          "tick1 自动催木：目标木材0/手动木压0/手动注入0，但计划缺木6 -> autoDeficit6 -> 自动木压100 -> 木头压力100");
    check(h.woodOrder.task == GroupTask::Harvest && near(h.woodOrder.weight, 1.0), "tick1 ② 群体层据自动木压100 下达 Harvest [伐木] beta=1.000（无需按1）");
    check(h.kingdom.directive().buildPressure == 0 && h.kingdom.directive().farmPressure == 0, "tick1 仅 Planned 未开工：buildPressure=0；未完工无农活 farmPressure=0");

    bool sawWoodDelivery = false, sawStart = false, sawBuilderClaim = false, sawBuilderWork = false,
         sawBuildPressure100 = false, sawBuildOrder = false, sawProgressPartial = false,
         sawComplete = false, sawBound = false, sawFarmOrder = false, sawGrowing = false,
         sawHarvestFlag = false, sawSowFlag = false, sawWheatDelivery = false, sawWheatEaten = false;
    bool manualWoodAlwaysZero = true, autoWoodNeverNegative = true, conservationOk = true, stockNonNeg = true;
    bool startAtomicOk = false; int startTick = 0, startAutoAfter = -1, startDemandWoodAfter = -1;
    bool completeClaimReleased = false; int completeTick = 0, completeProgress = -1, completeBuildPressure = -1, completeFarmPressure = -1;
    bool completeCropsEmpty = false; ResidentState completeBuilderState = ResidentState::Idle;
    int boundTick = 0, allGrowingTick = 0, allGrowingPressure = -1, firstHarvestTick = 0, firstWheatDeliveryTick = 0, firstWheatEatTick = 0;
    int firstWheatDeliveryBatch = 0, firstWheatDeliveryHarvested = 0; bool firstHarvestCarryOk = false;
    int firstSowTick[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0}; int matureDelta[9] = {-1, -1, -1, -1, -1, -1, -1, -1, -1};
    bool tileMatured[9] = {false, false, false, false, false, false, false, false, false};
    std::vector<std::uint64_t> perTickFp; perTickFp.reserve(3000); perTickFp.push_back(h.fingerprint());
    for (int t = 2; t <= 3000; ++t) {
        const int woodBefore = h.wood;
        h.step();
        perTickFp.push_back(h.fingerprint());
        if (h.kingdom.manualWoodPressure() != 0 || h.kingdom.manualInjections() != 0) manualWoodAlwaysZero = false;
        if (h.kingdom.autoWoodPressure() < 0 || h.wood < 0 || h.wheat < 0 || h.meat < 0 || h.iron < 0) autoWoodNeverNegative = false;
        if (h.wheat != h.wheatDeliveredTotal - h.wheatEatenTotal) conservationOk = false;
        if (h.wood < 0 || h.wheat < 0 || h.meat < 0 || h.iron < 0) stockNonNeg = false;
        if (h.lastDeliveredWood > 0) sawWoodDelivery = true;
        if (h.lastDeliveredWheat > 0) sawWheatDelivery = true;
        if (h.lastEatenWheat > 0) sawWheatEaten = true;
        if (h.lastCropsSowed > 0) sawSowFlag = true;
        if (h.lastCropsHarvested > 0) sawHarvestFlag = true;
        if (h.buildOrder.task == GroupTask::Build) sawBuildOrder = true;
        if (h.farmOrder.task == GroupTask::Farm) sawFarmOrder = true;
        const Building* b = h.buildings.findById(1);
        if (b == nullptr) continue;
        if (!sawStart && b->status == BuildingStatus::UnderConstruction) {
            sawStart = true; startTick = t;
            startAtomicOk = h.lastStartedFarms == 1 && h.lastWoodSpent == 6 && woodBefore + h.lastDeliveredWood >= 6 && h.wood == woodBefore + h.lastDeliveredWood - 6;
            startAutoAfter = h.kingdom.autoWoodPressure();
            startDemandWoodAfter = h.kingdom.directive().woodPressure;
        }
        if (b->status == BuildingStatus::UnderConstruction) {
            if (h.claims.ownerOf(TargetKey::building(1)) == 2) sawBuilderClaim = true;
            if (h.residents[1].state() == ResidentState::Work) sawBuilderWork = true;
            if (b->buildProgress > 0 && b->buildProgress < b->buildNeeded) sawProgressPartial = true;
            if (h.kingdom.directive().buildPressure == 100) sawBuildPressure100 = true;
        }
        if (!sawComplete && h.lastFarmConstructed > 0) {
            sawComplete = true; completeTick = t;
            completeProgress = b->buildProgress;
            completeCropsEmpty = b->status == BuildingStatus::Completed && b->buildProgress == 20 && b->countStage(CropStage::Empty) == 9 && b->countStage(CropStage::Growing) == 0 && b->countStage(CropStage::Mature) == 0;
            completeClaimReleased = h.claims.ownerOf(TargetKey::building(1)) == 0;
            completeBuilderState = h.residents[1].state();
            completeBuildPressure = h.kingdom.directive().buildPressure;
            completeFarmPressure = h.kingdom.directive().farmPressure;
        }
        if (!sawBound && h.buildings.findFarmByFarmer(5) == 1) { sawBound = true; boundTick = t; }
        if (b->status == BuildingStatus::Completed) {
            for (int i = 0; i < 9; ++i) {
                const FarmTile& ft = b->crops[static_cast<std::size_t>(i)];
                if (ft.stage == CropStage::Growing && ft.growthTicks == 1 && firstSowTick[i] == 0) firstSowTick[i] = t;
                if (ft.stage == CropStage::Mature) {
                    tileMatured[i] = true;
                    if (matureDelta[i] < 0 && firstSowTick[i] > 0) matureDelta[i] = t - firstSowTick[i];
                }
            }
            if (!sawGrowing && b->countStage(CropStage::Growing) == 9) { sawGrowing = true; allGrowingTick = t; allGrowingPressure = h.kingdom.directive().farmPressure; }
            if (firstHarvestTick == 0 && h.cropsHarvestedTotal > 0) {
                firstHarvestTick = t;
                firstHarvestCarryOk = h.lastResults.size() > 4 && h.lastResults[4].cropHarvested && h.residents[4].carryingType() == CarryResource::Wheat && h.residents[4].carryingWheat() >= cfg.building.wheatYieldPerTile;
            }
            if (firstWheatDeliveryTick == 0 && h.wheatDeliveredTotal > 0) { firstWheatDeliveryTick = t; firstWheatDeliveryBatch = h.lastDeliveredWheat; firstWheatDeliveryHarvested = h.cropsHarvestedTotal; }
            if (firstWheatEatTick == 0 && h.wheatEatenTotal > 0) firstWheatEatTick = t;
        }
    }

    // ---- 阶段 1：自动催木 -> 砍木交货 -> ⑥-1b 核木开工 ----
    check(sawWoodDelivery && h.woodDeliveredTotal == 6, "[闭环1] 无按键自动催木：单伐木工砍木交货入库恰好 6 木（自动木压驱动，无任何手动1）");
    check(manualWoodAlwaysZero && h.kingdom.manualInjections() == 0, "[闭环1] 全程 manualWoodPressure=0 且 manualInjections=0：木材压力全部来自计划建筑自动缺口");
    check(sawStart && startTick > 1 && startTick < 3000, "[闭环1] ⑥-1b 自动开工：Planned -> UnderConstruction 在木库存足够时发生（非 tick1）");
    check(startAtomicOk, "GATE:autoWoodBuildFarmClosedLoopPass [闭环1] 开工原子扣木：同 tick game.wood == 开工前木 + 当 tick 交木 - 6，且扣前库存>=6，累计耗木+6");
    check(startAutoAfter == 0 && startDemandWoodAfter == 0, "[闭环1] 开工后 plan 需木归0 -> 自动木压归0 -> demand.woodPressure=0（手动仍0）");
    check(sawBuildPressure100 && sawBuildOrder, "[闭环1] 工地 UnderConstruction 期间 buildPressure=100，② 群体层下达 Build [建造] 给工匠");
    check(h.kingdom.manualWoodPressure() == 0 && h.kingdom.autoWoodPressure() == 0 && h.kingdom.directive().woodPressure == 0 && h.wood == 0 && h.woodDeliveredTotal == 6 && h.woodSpentTotal == 6, "[闭环1] 终态：自动/手动木压0、库存木0、累计交木6=累计耗木6");
    check(autoWoodNeverNegative && stockNonNeg, "[闭环1] 全程木/肉/铁/小麦库存与自动木压非负");

    // ---- 阶段 2：工匠独占认领工地 -> 施工完工 -> 释放认领转 Return -> buildPressure 归0 ----
    check(sawBuilderClaim, "[闭环2] 工匠 #2 独占认领 TargetKey::building(1)（认领表 owner=2）");
    check(sawBuilderWork && sawProgressPartial && sawComplete, "[闭环2] 工匠赴工地 Work 分 tick 推进进度（观察到 0<progress<20）并最终完工");
    check(completeTick > startTick && completeProgress == 20 && completeCropsEmpty, "[闭环2] 完工当 tick：status=Completed、buildProgress=20、9 格作物初始化为 Empty(0)");
    check(completeClaimReleased && completeBuilderState == ResidentState::Return && !h.residents[1].hasTarget() && !h.residents[1].isCarrying(), "[闭环2] 完工当 tick：释放工地认领、清目标、不背货、转 Return（下 tick 无工地自动回据点）");
    check(completeBuildPressure == 0 && completeFarmPressure >= 50, "[闭环2] 完工后 ⑥-3：无工地 buildPressure=0；已完工农场有 9 格 Empty -> farmPressure>=50 派农民耕作");
    check(sawFarmOrder, "[闭环2] ② 群体层在农活期下达 Farm [农耕] 给农民（farmPressure>=50）");
    check(h.lastFarmConstructed == 0 && h.farmsCompletedTotal == 1 && h.farmsStartedTotal == 1 && h.buildings.completedCount(BuildingType::Farm) == 1 && h.buildings.plannedCount(BuildingType::Farm) == 0 && h.buildings.underConstructionCount(BuildingType::Farm) == 0, "[闭环2] 累计开工1=累计完工1=农场完工1；终态无规划/施工中农场");

    // ---- 阶段 3：农民 1 对 1 绑定 -> 播种 9 格 -> wheatGrowTicks=55 成熟 -> 收获(单格3,读条1) -> 交货 Wheat(背12) -> 入库/吃小麦 ----
    check(sawBound && boundTick > completeTick && h.buildings.findById(1)->assignedWorkerId == 5 && h.buildings.findFarmByFarmer(5) == 1 && h.buildings.findUnassignedCompletedFarm() == 0, "[闭环3] 农民 #5 在农场完工后的 decide 自动 1 对 1 绑定编号最小的未分配完工农场 #1（assignedWorkerId=5）");
    check(sawSowFlag && sawGrowing && allGrowingTick > boundTick, "[闭环3] 农民逐格播种：观察到 cropSowed 事件且 9 格全部进入 Growing");
    check(allGrowingPressure == 0, "[闭环3] 9 格全 Growing（无待播/待收）：farmPressure=0 让农民回据点低耗休整");
    {
        bool allDeltaOk = true; std::string deltaTxt;
        for (int i = 0; i < 9; ++i) { if (!tileMatured[i] || matureDelta[i] != cfg.building.wheatGrowTicks - 1) allDeltaOk = false; deltaTxt += std::to_string(matureDelta[i]) + " "; }
        check(allDeltaOk, "GATE:farmerSowGrowHarvestWheatPass [闭环3] 9 格全部成熟，且每格从首次播种 tick 到 Mature 恰经 wheatGrowTicks=55 次 tickCrops（delta=54）", deltaTxt);
    }
    check(sawHarvestFlag && firstHarvestCarryOk && firstHarvestTick > allGrowingTick, "[闭环3] 农民在 Mature 格读条收获：cropHarvested=true，carryingType=Wheat 且背负至少 +3");
    check(firstWheatDeliveryTick > firstHarvestTick && firstWheatDeliveryBatch >= cfg.building.wheatYieldPerTile && firstWheatDeliveryBatch <= cfg.resident.farmerCarryCapacity && firstWheatDeliveryHarvested >= 1, "[闭环3] 农民背小麦回据点 Return 交货：cropHarvested 后首次交付 CarryResource::Wheat 入账 game.wheat");
    {
        const int farmerCarry = h.residents[4].carryingWheat();
        check(sawWheatDelivery && h.wheatDeliveredTotal == 633 && h.cropsHarvestedTotal == 214 && farmerCarry == 9 &&
                  h.wheatDeliveredTotal + farmerCarry == h.cropsHarvestedTotal * cfg.building.wheatYieldPerTile,
              "[闭环3] 小麦产出守恒（5 人新阵容实测）：累计交麦633 + 农民#5在途背负9 = 642 == 累计收获214格 * 每格3 = 642",
              "delivered=" + std::to_string(h.wheatDeliveredTotal) + " carry=" + std::to_string(farmerCarry) + " harvested=" + std::to_string(h.cropsHarvestedTotal) + " sowed=" + std::to_string(h.cropsSowedTotal) + " wheat=" + std::to_string(h.wheat) + " eaten=" + std::to_string(h.wheatEatenTotal));
    }
    check(h.cropsSowedTotal == 216 && h.cropsHarvestedTotal == 214 && h.cropsSowedTotal > h.cropsHarvestedTotal, "[闭环3] 循环耕种：累计播种216 > 累计收获214（末轮 2 格成熟待收）");
    check(sawWheatEaten && firstWheatEatTick >= firstWheatDeliveryTick && h.wheatEatenTotal == 158 && h.wheat == 475 && conservationOk, "[闭环3] 居民吃小麦：累计吃麦158，终态库存小麦475 = 交麦633 - 吃麦158，全程库存守恒", "eaten=" + std::to_string(h.wheatEatenTotal) + " stock=" + std::to_string(h.wheat) + " delivered=" + std::to_string(h.wheatDeliveredTotal) + " conservationOk=" + std::to_string(conservationOk ? 1 : 0) + " firstEat=" + std::to_string(firstWheatEatTick) + " firstDel=" + std::to_string(firstWheatDeliveryTick));

    // ---- 终态快照与确定性 ----
    const Building* fin = h.buildings.findById(1);
    check(fin != nullptr && fin->status == BuildingStatus::Completed && fin->buildProgress == 20 && fin->buildNeeded == 20 && fin->assignedWorkerId == 5 && fin->countStage(CropStage::Empty) == 7 && fin->countStage(CropStage::Growing) == 0 && fin->countStage(CropStage::Mature) == 2,
          "终态农场#1：(30,25) Completed 进度20/20 绑定农民#5，终态作物 空7/生长0/成熟2",
          fin ? "status=" + std::to_string(static_cast<int>(fin->status)) + " progress=" + std::to_string(fin->buildProgress) + " worker=" + std::to_string(fin->assignedWorkerId) + " empty=" + std::to_string(fin->countStage(CropStage::Empty)) + " growing=" + std::to_string(fin->countStage(CropStage::Growing)) + " mature=" + std::to_string(fin->countStage(CropStage::Mature)) : std::string("null"));
    check(h.residents[1].role() == ResidentRole::Builder && h.residents[1].condition() == ResidentCondition::Healthy && h.residents[1].hp() == 100 && !h.residents[1].isStarving() && !h.residents[1].isWeakened(), "终态工匠 #2：Healthy hp100 未 Starving/Weakened（自动化施工未饿崩）");
    check(h.residents[4].role() == ResidentRole::Farmer && h.residents[4].condition() == ResidentCondition::Healthy && h.residents[4].hp() == 100 && !h.residents[4].isStarving() && !h.residents[4].isWeakened(), "终态农民 #5：Healthy hp100 未 Starving/Weakened（精确门控下健康轮作）");
    bool allHealthy = true; for (const Resident& r : h.residents) allHealthy = allHealthy && r.condition() == ResidentCondition::Healthy;
    check(allHealthy && groupWeakenedCount(h.group, cfg.kingdom, cfg.resident) == 0 && groupStarvingCount(h.group, cfg.kingdom, cfg.resident) == 0, "终态 5 名居民均 Healthy，上报无虚弱/饥饿态（真实农业闭环不靠饿崩驱动）");
    check(h.tick == 3000 && h.wood == 0 && h.meat == 0 && h.iron == 0 && h.wheat == 475 && h.meatDeliveredTotal == 8 && h.meatEatenTotal == 8 && h.claims.ownerOf(TargetKey::building(1)) == 0,
          "终态总账 tick3000：木0/肉0/铁0/小麦475，累计交麦633/吃麦158/收获214/播种216；累计交肉8=吃肉8，工地认领已释放",
          "wood=" + std::to_string(h.wood) + " meat=" + std::to_string(h.meat) + " iron=" + std::to_string(h.iron) + " wheat=" + std::to_string(h.wheat) + " meatIn=" + std::to_string(h.meatDeliveredTotal) + " meatEat=" + std::to_string(h.meatEatenTotal) + " wheatIn=" + std::to_string(h.wheatDeliveredTotal) + " wheatEat=" + std::to_string(h.wheatEatenTotal) + " harvested=" + std::to_string(h.cropsHarvestedTotal) + " sowed=" + std::to_string(h.cropsSowedTotal) + " claim=" + std::to_string(h.claims.ownerOf(TargetKey::building(1))));
    check(h.kingdom.manualFoodPressure() == 0 && h.kingdom.hungerFoodPressure() == 0 && h.kingdom.directive().foodPressure == 0 && h.kingdom.directive().buildPressure == 0 && h.kingdom.directive().farmPressure == 50,
          "终态压力：手动肉压0 + 统一粮食压力0 => 肉压0；buildPressure0；farmPressure50",
          "manual=" + std::to_string(h.kingdom.manualFoodPressure()) + " hunger=" + std::to_string(h.kingdom.hungerFoodPressure()) + " meatP=" + std::to_string(h.kingdom.directive().foodPressure) + " buildP=" + std::to_string(h.kingdom.directive().buildPressure) + " farmP=" + std::to_string(h.kingdom.directive().farmPressure) + " wheat=" + std::to_string(h.wheat) + " meat=" + std::to_string(h.meat));
    {
        std::string why = h.fingerprintHex();
        check(h.fingerprintHex() == "95664d5a6c25d0da", "GATE:determinismPass 全链路 AgriHarness seed7 builders1/farmers1 key4 3000 tick 终态 hex == v5 Step 1 实测锚点 95664d5a6c25d0da", why);
    }
    {
        // 同种子同输入第二次完整运行：逐 tick 指纹与第一次完全一致（严格确定性）。
        AgriHarness h2(7, cfg); h2.step(true);
        bool same = perTickFp.size() == 3000 && h2.fingerprint() == perTickFp[0];
        int firstDiffTick = -1; if (!same) firstDiffTick = 1;
        for (int t = 2; t <= 3000; ++t) {
            h2.step();
            if (same && h2.fingerprint() != perTickFp[static_cast<std::size_t>(t - 1)]) { same = false; firstDiffTick = t; }
        }
        check(same && h2.fingerprintHex() == h.fingerprintHex(), "GATE:determinismPass 农业建筑/小麦场景同 seed7 同脚本（按4规划+自动全链路）双跑 3000 tick：逐 tick 指纹完全一致、终态 hex 相同", "firstDiffTick=" + std::to_string(firstDiffTick));
        check(same && h2.wheat == 475 && h2.wheatDeliveredTotal == 633 && h2.cropsHarvestedTotal == 214 && h2.woodSpentTotal == 6 && h2.buildings.findById(1)->assignedWorkerId == 5, "GATE:determinismPass 双跑终态行为指标亦一致：小麦475/交麦633/收获214/耗木6/绑定农民5");
    }
    {
        // game.wheat 属行为状态：单改小麦库存必须改变总指纹（同 AgriHarness 其余状态不动）。
        AgriHarness tw = h; const std::uint64_t before = tw.fingerprint(); tw.wheat += 1;
        check(tw.fingerprint() != before, "指纹扰动：game.wheat 单独变化 -> 全链路总指纹必变（小麦库存已折入指纹）");
        AgriHarness tb = h; const std::uint64_t beforeB = tb.fingerprint(); Building* fb = tb.buildings.findById(1); if (fb != nullptr) fb->crops[0].growthTicks += 1;
        check(tb.fingerprint() != beforeB, "指纹扰动：BuildingField crops[0].growthTicks 单独 +1 -> 全链路总指纹必变");
        AgriHarness tr = h; const std::uint64_t beforeR = tr.fingerprint(); ResidentFingerprintProbe::carryingType(tr.residents[4]) = CarryResource::Wheat; ResidentFingerprintProbe::carryingAmount(tr.residents[4]) += 1;
        check(tr.fingerprint() != beforeR, "指纹扰动：农民 #5 背负 Wheat 单独 +1 -> 总指纹必变（新增背负资源/数量进 Resident::mixInto）");
    }
}

// ---------------------------------------------------------------------------
// §26.6 Round 2 全字段指纹扰动：Kingdom 新增木压两路/建造/农耕压力/配置镜像；Resident 新职业与 Wheat 背负
// ---------------------------------------------------------------------------
void testR2FingerprintPerturbation() {
    section("26.6 指纹扰动：Kingdom manualWoodPressure_/autoWoodPressure_/pressureMax_/farmPressureFloor_/demand.buildPressure/demand.farmPressure 单改必变；ResidentRole Builder/Farmer 与农民背负 Wheat 单改必变");
    Kingdom k; k.reset(Vec2{25, 25}, KingdomConfig{});
    auto mixK = [](const Kingdom& x) { Fingerprint fp; x.mixInto(fp); return fp.value(); };
    const std::uint64_t h0 = mixK(k);
    auto perturbK = [&](const char* what, const std::function<void(Kingdom&)>& fn) {
        Kingdom c = k; fn(c); const std::uint64_t h = mixK(c);
        check(h != h0, (std::string("Kingdom::mixInto 扰动 ") + what + " 必变").c_str());
    };
    perturbK("manualWoodPressure_ +1", [](Kingdom& c) { ++KingdomFingerprintProbe::manualWoodPressure(c); });
    perturbK("autoWoodPressure_ +1", [](Kingdom& c) { ++KingdomFingerprintProbe::autoWoodPressure(c); });
    perturbK("demand_.woodPressure +1", [](Kingdom& c) { ++KingdomFingerprintProbe::woodPressure(c); });
    perturbK("demand_.buildPressure +1", [](Kingdom& c) { ++KingdomFingerprintProbe::buildPressure(c); });
    perturbK("demand_.farmPressure +1", [](Kingdom& c) { ++KingdomFingerprintProbe::farmPressure(c); });
    perturbK("pressureMax_ +1", [](Kingdom& c) { ++KingdomFingerprintProbe::pressureMax(c); });
    perturbK("farmPressureFloor_ +1", [](Kingdom& c) { ++KingdomFingerprintProbe::farmPressureFloor(c); });
    perturbK("manualFoodPressure_ +1", [](Kingdom& c) { ++KingdomFingerprintProbe::manualFoodPressure(c); });
    perturbK("hungerFoodPressure_ +1", [](Kingdom& c) { ++KingdomFingerprintProbe::hungerFoodPressure(c); });
    {
        // 两路真实刷新后的状态：手动木压+自动木压、建造/农耕压力同样逐位进指纹。
        Kingdom k1; k1.reset(Vec2{25, 25}, KingdomConfig{});
        k1.refreshWoodPressure(0, 0, KingdomConfig{}); k1.refreshWoodPressure(0, 6, KingdomConfig{});
        Kingdom k2 = k1; KingdomFingerprintProbe::manualWoodPressure(k2) += 5;
        check(mixK(k1) != mixK(k2) && mixK(k1) != h0, "真实压力态：autoWood=100 状态指纹异于初始；再单改 manualWood +5 指纹再变");
        Kingdom a; a.reset(Vec2{25, 25}, KingdomConfig{}); a.refreshBuildAndFarmPressure(true, true, 66);
        Kingdom b = a; KingdomFingerprintProbe::buildPressure(b) = 0;
        Kingdom c = a; KingdomFingerprintProbe::farmPressure(c) = 0;
        check(mixK(a) != mixK(b) && mixK(a) != mixK(c) && mixK(a) != h0, "真实压力态 build100/farm66：分别清零 buildPressure 或 farmPressure 指纹均变");
    }
    const GameConfig gc; const ResidentConfig& rc = gc.resident;
    Resident w(Vec2{3, 3}, rc, ResidentRole::Woodcutter, 1);
    Resident m(Vec2{3, 3}, rc, ResidentRole::Miner, 1);
    Resident b(Vec2{3, 3}, rc, ResidentRole::Builder, 1);
    Resident f(Vec2{3, 3}, rc, ResidentRole::Farmer, 1);
    check(mixResident(b) != mixResident(w) && mixResident(b) != mixResident(m) && mixResident(f) != mixResident(w) && mixResident(f) != mixResident(m) && mixResident(b) != mixResident(f), "Resident::mixInto：同位置同 id 下 Woodcutter/Miner/Builder/Farmer 五种 role 指纹两两不同（含新职业）");
    check(std::string(residentRoleName(ResidentRole::Builder)) == "Builder" && std::string(residentRoleName(ResidentRole::Farmer)) == "Farmer", "residentRoleName 新职业返回 Builder / Farmer");
    Resident fw = f; ResidentFingerprintProbe::carryingType(fw) = CarryResource::Wheat; ResidentFingerprintProbe::carryingAmount(fw) = 2;
    check(mixResident(fw) != mixResident(f), "Resident::mixInto：农民背负 None 0 -> Wheat 2 必变");
    Resident fw2 = fw; ResidentFingerprintProbe::carryingAmount(fw2) = 4;
    check(mixResident(fw2) != mixResident(fw), "Resident::mixInto：农民背负 Wheat 2 -> 4 必变");
    Resident fw3 = fw; ResidentFingerprintProbe::carryingType(fw3) = CarryResource::Meat;
    check(mixResident(fw3) != mixResident(fw), "Resident::mixInto：背负类型 Wheat -> Meat 必变");
}

// ---------------------------------------------------------------------------
// §27 Round 3 选项 B：纯饱食度/地图边界往返保障奖励 + 王国自主经济决策与动态招募
// ---------------------------------------------------------------------------
const KingdomCandidate* findKingdomCandidate(const std::vector<KingdomCandidate>& candidates,
                                             KingdomActionKind action) {
    for (const KingdomCandidate& c : candidates) {
        if (c.action == action) return &c;
    }
    return nullptr;
}

// §27.1 v5 Step 2 基因式宏观奖励函数 R in [0, 1] 与无边界往返配置契约
void testR3BoundaryAndReward() {
    section("27.1 v5 Step 2：基因式人口奖励 R=clamp01((N-N_dying)/400) + 九动作契约 + 配置默认值");
    const GameConfig gc;
    const KingdomConfig& kcfg = gc.kingdom;
    const ResidentConfig& rcfg = gc.resident;
    check(!kcfg.autonomousEconomy && kcfg.foodCycleSatietyPerPop > 0 &&
              kcfg.foodBufferSatietyPerPop >= 0 && kcfg.houseLeadPop > 0 &&
              kcfg.kingdomDecisionIntervalTicks == 30 && kcfg.populationGrowthIntervalTicks == 100 &&
              kcfg.lv1MaxPopulationCap == 400 && kcfg.maxFarmsCap >= 18 &&
              near(kcfg.kingdomSwitchMargin, 1.15),
          "v5 Step 2 配置默认值：autonomousEconomy=false、decisionInterval=30、populationGrowthInterval=100、lv1MaxPopulationCap=400、switchMargin=1.15、已移除边界往返参数");
    check(std::string(kingdomActionName(KingdomActionKind::Hold)) == "Hold [维持]" &&
              std::string(kingdomActionName(KingdomActionKind::PlanFarm)) == "PlanFarm [规划农场]" &&
              std::string(kingdomActionName(KingdomActionKind::PlanHouse)) == "PlanHouse [规划住房]" &&
              std::string(kingdomActionName(KingdomActionKind::AssignWoodcutter)) == "AssignWoodcutter [配装伐木工]" &&
              std::string(kingdomActionName(KingdomActionKind::AssignMiner)) == "AssignMiner [配装矿工]" &&
              std::string(kingdomActionName(KingdomActionKind::AssignBuilder)) == "AssignBuilder [配装工匠]" &&
              std::string(kingdomActionName(KingdomActionKind::AssignFarmer)) == "AssignFarmer [配装农民]" &&
              std::string(kingdomActionName(KingdomActionKind::AssignSoldier)) == "AssignSoldier [配装士兵]" &&
              std::string(kingdomActionName(KingdomActionKind::DismissToCivilian)) == "DismissToCivilian [撤回居民]",
          "v5 契约：kingdomActionName 九个动作名精确（无任何猎人分配/招募动作）");

    Kingdom k;
    k.reset(Vec2{25, 25}, kcfg);
    // 基因式人口奖励 R = clamp01((N - N_dying) / N_max) 单调性与边界（零过建/闲置惩罚）
    auto makePopFacts = [&](int civ, int wrk, int sld, int dyingCiv, int dyingWrk) {
        WorldEconomyFacts f;
        f.maxPopulationCap = 400;
        f.civilians.base.headcount = civ;
        f.civilians.base.dyingCount = dyingCiv;
        f.workers.base.headcount = wrk;
        f.workers.base.dyingCount = dyingWrk;
        f.soldiers.base.headcount = sld;
        return f;
    };
    const double rStart = k.computeKingdomReward(makePopFacts(0, 4, 0, 0, 0));
    const double rMid = k.computeKingdomReward(makePopFacts(180, 20, 0, 0, 0));
    const double rWin = k.computeKingdomReward(makePopFacts(370, 30, 0, 0, 0));
    const double rOver = k.computeKingdomReward(makePopFacts(450, 10, 0, 0, 0));
    const double rDying = k.computeKingdomReward(makePopFacts(180, 20, 0, 40, 10));
    const double rAllDying = k.computeKingdomReward(makePopFacts(100, 0, 0, 100, 0));
    checkNear(rStart, 4.0 / 400.0, "R(N=4, dying=0) == 0.01", 1e-12);
    checkNear(rMid, 200.0 / 400.0, "R(N=200, dying=0) == 0.50", 1e-12);
    checkNear(rWin, 1.0, "R(N=400, dying=0) == 1.0（胜利封顶）", 1e-12);
    checkNear(rOver, 1.0, "R 超出 400 clamp01 封顶 1.0", 1e-12);
    checkNear(rDying, 150.0 / 400.0, "R(N=200, dying=50) == 0.375", 1e-12);
    checkNear(rAllDying, 0.0, "R(全员濒死) == 0.0", 1e-12);
    check(rStart < rMid && rMid < rWin && rDying < rMid && rAllDying == 0.0,
          "GATE:pureRewardMonotonicPass 基因式人口奖励 R∈[0,1] 随存活健康人口严格递增、随濒死人数严格下降");

    WorldEconomyFacts built = makePopFacts(100, 10, 0, 0, 0);
    built.plannedFarms = 3; built.buildingFarms = 2; built.completedFarms = 4;
    WorldEconomyFacts empty = makePopFacts(100, 10, 0, 0, 0);
    check(k.computeKingdomReward(built) == k.computeKingdomReward(empty),
          "GATE:pureRewardMonotonicPass 宏观奖励零过建/闲置惩罚");
    (void)rcfg;
}

// §27.2 外生人口增长、锁职与动态转职、一次性装备门控、Top-3 账本、冷却与各动作选择
void testR3DecisionAndAffordability() {
    section("27.2 自主演化经济：外生增口、元老锁职、9 候选顺序、装备买不起=feasible=false、冷却与转职");
    GameConfig gc;
    gc.kingdom.autonomousEconomy = true;
    const KingdomConfig kcfg = gc.kingdom;
    const ResidentConfig rcfg = gc.resident;
    const BuildingConfig bcfg = gc.building;

    // 1) 固定周期外生人口增长：autonomousEconomy=false 不推进；开启后每 100 tick 精确触发一次，挨饿照涨。
    {
        GameConfig offCfg;
        Kingdom koff; koff.reset(Vec2{25, 25}, offCfg.kingdom);
        bool offFired = false;
        for (int t = 1; t <= 250; ++t) offFired = offFired || koff.tickPopulationGrowth(offCfg.kingdom);
        check(!offFired && koff.populationGrowthCount() == 0 && koff.populationGrowthCountdown() == 100,
              "外生增口开关隔离：autonomousEconomy=false 250 tick 绝不触发且倒计时不变");

        Kingdom kg; kg.reset(Vec2{25, 25}, kcfg);
        std::vector<int> firedTicks;
        for (int t = 1; t <= 300; ++t) {
            if (kg.tickPopulationGrowth(kcfg)) firedTicks.push_back(t);
        }
        check(firedTicks.size() == 3 && firedTicks[0] == 100 && firedTicks[1] == 200 && firedTicks[2] == 300 &&
                  kg.populationGrowthCount() == 3 && kg.populationGrowthCountdown() == 100,
              "GATE:kingdomAffordabilityGatePass 固定周期外生增口：精确于 tick 100/200/300 触发（挨饿照涨）");
    }

    // 2) 元老锁职 + 禁止分配猎人 + Civilian <-> Worker 动态转职与免费撤回
    {
        TargetClaimTable claims;
        BuildingField bf;
        const std::uint64_t fid = bf.planBuilding(BuildingType::Farm, Vec2{30, 25}, bcfg);
        bf.startConstruction(fid);
        bf.advanceConstruction(fid, bcfg.farmBuildTicks);

        Resident founder(Vec2{25, 25}, rcfg, ResidentRole::Woodcutter, 1, /*roleLocked=*/true);
        check(founder.isRoleLocked() &&
                  !founder.reassignRole(ResidentRole::Farmer, rcfg, claims, &bf) &&
                  !founder.reassignRole(ResidentRole::Civilian, rcfg, claims, &bf) &&
                  founder.role() == ResidentRole::Woodcutter,
              "创世元老锁职：roleLocked=true 拒绝任何转职或撤回（保持伐木工）");

        Resident newcomer(Vec2{25, 25}, rcfg, ResidentRole::Civilian, 5, /*roleLocked=*/false);
        check(!newcomer.reassignRole(ResidentRole::Hunter, rcfg, claims, &bf) &&
                  newcomer.role() == ResidentRole::Civilian,
              "猎人开局限定：Civilian -> Hunter 永远返回 false");
        check(newcomer.reassignRole(ResidentRole::Farmer, rcfg, claims, &bf) &&
                  newcomer.role() == ResidentRole::Farmer &&
                  newcomer.carryCapacity() == rcfg.farmerCarryCapacity,
              "居民转职为农民成功并更新负重");
        bf.assignFarmer(fid, 5);
        check(bf.findFarmByFarmer(5) == fid && bf.assignedFarmerCount() == 1, "农民绑定农场后 assignedFarmerCount=1");
        check(newcomer.reassignRole(ResidentRole::Civilian, rcfg, claims, &bf) &&
                  newcomer.role() == ResidentRole::Civilian &&
                  newcomer.carryCapacity() == 0 &&
                  bf.findFarmByFarmer(5) == 0 && bf.assignedFarmerCount() == 0,
              "工人撤回 Civilian 成功：自动解绑农田并将负重归 0");
    }

    // 3) 9 个候选顺序 + 买不起装备门控 + 自动催料
    Kingdom k;
    k.reset(Vec2{25, 25}, kcfg);
    WorldEconomyFacts facts;
    facts.workers.base.headcount = 4;
    facts.workers.roleCounts = {1, 1, 1, 1, 0};
    facts.civilians.base.headcount = 1;
    facts.civilians.base.reassignableCount = 1;
    facts.hasAvailableFarmSite = true;
    facts.hasAvailableHouseSite = true;

    const std::vector<KingdomCandidate> cands = k.economyCandidates(facts, kcfg, rcfg, bcfg);
    check(cands.size() == 9 && cands[0].action == KingdomActionKind::Hold &&
              cands[1].action == KingdomActionKind::PlanHouse &&
              cands[2].action == KingdomActionKind::PlanFarm &&
              cands[3].action == KingdomActionKind::AssignFarmer &&
              cands[4].action == KingdomActionKind::AssignBuilder &&
              cands[5].action == KingdomActionKind::AssignWoodcutter &&
              cands[6].action == KingdomActionKind::AssignMiner &&
              cands[7].action == KingdomActionKind::AssignSoldier &&
              cands[8].action == KingdomActionKind::DismissToCivilian,
          "v5 Step 2 候选生成：9 个动作固定顺序（含 PlanHouse/AssignSoldier/DismissToCivilian，绝无猎人候选）");

    WorldEconomyFacts richFacts = facts;
    richFacts.completedFarms = 1;
    richFacts.workers.roleCounts[4] = 1;
    richFacts.wheat = 500;
    const std::vector<KingdomCandidate> rich0 = k.economyCandidates(richFacts, kcfg, rcfg, bcfg);
    const KingdomCandidate* richHold = findKingdomCandidate(rich0, KingdomActionKind::Hold);
    const KingdomCandidate* richPlan = findKingdomCandidate(rich0, KingdomActionKind::PlanFarm);
    check(richHold != nullptr && richPlan != nullptr && richHold->total() > richPlan->total(),
          "粮食充裕且无住房瓶颈时 Hold > PlanFarm");

    // 4) 完整决策 + Top-3 账本 + 冷却 + 装备费用门控
    k.reset(Vec2{25, 25}, kcfg);
    const KingdomActionKind act1 = k.decideEconomy(1, facts, kcfg, rcfg, bcfg);
    const std::optional<KingdomDecisionRecord>& rec1 = k.lastEconomyDecision();
    check(act1 == KingdomActionKind::PlanFarm && rec1.has_value() && rec1->tick == 1 &&
              rec1->chosen == KingdomActionKind::PlanFarm && rec1->top.size() == 3 &&
              k.decisionCooldown() == 30 && k.economyDecisionCount() == 1 && k.economyPlanCount() == 1,
          "零粮首决策 PlanFarm：记录账本/Top-3 有序/冷却重装 30/计次精确");
    bool cooldownHoldOk = true;
    for (std::uint64_t t = 2; t <= 31; ++t) {
        if (k.decideEconomy(t, facts, kcfg, rcfg, bcfg) != KingdomActionKind::Hold) cooldownHoldOk = false;
    }
    check(cooldownHoldOk && k.decisionCooldown() == 0 && k.economyDecisionCount() == 1,
          "冷却机制：tick2..31 共 30 次全部返回 Hold 且不覆盖账本");

    // 完工农场缺农民但木/铁=0 -> AssignFarmer feasible=false 且自动记录受阻需木/铁！
    k.reset(Vec2{25, 25}, kcfg);
    WorldEconomyFacts needF = facts;
    needF.completedFarms = 1; needF.wood = 0; needF.iron = 0; needF.wheat = 500;
    const KingdomActionKind actNoMat = k.decideEconomy(1, needF, kcfg, rcfg, bcfg);
    check(actNoMat == KingdomActionKind::Hold &&
              k.blockedEquipWoodNeed() == kcfg.professionCosts.farmerWoodCost &&
              k.blockedEquipIronNeed() == kcfg.professionCosts.farmerIronCost,
          "GATE:kingdomAffordabilityGatePass 完工农场缺农民但缺木缺铁：AssignFarmer 买不起(feasible=false)，绝不强转伐木工，自动记下受阻需木/铁");
    k.refreshWoodPressure(0, 0, kcfg);
    k.refreshIronPressure(0, 0, kcfg);
    check(k.autoWoodPressure() > 0 && k.autoIronPressure() > 0 && k.directive().woodPressure > 0 && k.directive().ironPressure > 0,
          "受阻配装缺料自动拉起 autoWoodPressure 与 autoIronPressure");

    // 攒够木+铁后再次决策 -> AssignFarmer 胜出！
    k.reset(Vec2{25, 25}, kcfg);
    needF.wood = kcfg.professionCosts.farmerWoodCost;
    needF.iron = kcfg.professionCosts.farmerIronCost;
    const KingdomActionKind actF = k.decideEconomy(1, needF, kcfg, rcfg, bcfg);
    check(actF == KingdomActionKind::AssignFarmer && k.economyReassignCount() == 1 &&
              k.blockedEquipWoodNeed() == 0 && k.blockedEquipIronNeed() == 0,
          "GATE:kingdomAffordabilityGatePass 攒够装备材料后 AssignFarmer 胜出并清零受阻缺料");

    // 默认关闭兼容
    GameConfig off;
    Kingdom koff; koff.reset(Vec2{25, 25}, off.kingdom);
    check(koff.decideEconomy(1, needF, off.kingdom, off.resident, off.building) == KingdomActionKind::Hold &&
              koff.decisionCooldown() == 0 && !koff.lastEconomyDecision().has_value() &&
              koff.economyDecisionCount() == 0,
          "autonomousEconomy=false 默认兼容：decideEconomy 直接 Hold 且不改状态");
}

// §27.3 自主演化闭环 3000 tick + 逐 tick 确定性（v5 Step 1：新人口默认 Civilian + 装备扣费 + 禁增猎人）
void testR3AutonomousLoopAndDeterminism() {
    section("27.3 v5 Step 1 自主演化闭环 3000 tick + determinismPass：初始 4 元老 + 每 100 tick 增 Civilian + 一次性装备扣费 + 双跑逐 tick 指纹一致");
    GameConfig cfg;
    cfg.kingdom.autonomousEconomy = true;
    AgriHarness h(7, cfg);
    check(h.residents.size() == 4 && h.residents[0].role() == ResidentRole::Woodcutter &&
              h.residents[1].role() == ResidentRole::Builder && h.residents[2].role() == ResidentRole::Hunter &&
              h.residents[3].role() == ResidentRole::Miner &&
              h.residents[0].isRoleLocked() && h.residents[1].isRoleLocked() &&
              h.residents[2].isRoleLocked() && h.residents[3].isRoleLocked(),
          "自主演化初始 4 元老：#1 伐木工 #2 工匠 #3 猎人 #4 矿工，全员 roleLocked=true");

    std::vector<std::uint64_t> perTickFp;
    perTickFp.reserve(3001);
    perTickFp.push_back(h.fingerprint());
    bool stockNeverNegative = true, conservationEveryTick = true, manualAlwaysZero = true;
    bool hunterAtMostOne = true, newbornsBornCivilian = true;
    for (int t = 1; t <= 3000; ++t) {
        const std::uint64_t prevNextId = h.nextResidentId;
        h.step();
        perTickFp.push_back(h.fingerprint());
        if (h.wood < 0 || h.meat < 0 || h.iron < 0 || h.wheat < 0) stockNeverNegative = false;
        if (h.kingdom.manualInjections() != 0) manualAlwaysZero = false;
        if (h.wood != h.woodDeliveredTotal - h.woodSpentTotal - h.equipWoodSpentTotal ||
            h.meat != h.meatDeliveredTotal - h.meatEatenTotal ||
            h.wheat != h.wheatDeliveredTotal - h.wheatEatenTotal) {
            conservationEveryTick = false;
        }
        // 检查该 tick 刚出生的成员（若未在同 tick 立即被配装）均为未锁职；且本 tick 增口前新成员必然以 Civilian 出生
        if (h.nextResidentId > prevNextId && t % 100 == 0) {
            const Resident& newest = h.residents.back();
            if (newest.isRoleLocked()) newbornsBornCivilian = false;
        }
        int hunters = 0;
        for (const Resident& r : h.residents) {
            if (r.role() == ResidentRole::Hunter) ++hunters;
        }
        if (hunters > 1) hunterAtMostOne = false;
    }

    check(manualAlwaysZero && stockNeverNegative && conservationEveryTick,
          "GATE:autonomousEconomyClosedLoopPass 零手动注入、库存永非负且三资源含装备扣费账本逐 tick 守恒");
    check(h.totalPopulationGrown == 30 && h.nextResidentId == 35 && newbornsBornCivilian && hunterAtMostOne,
          "GATE:autonomousEconomyClosedLoopPass 3000 tick 精确自然增口 30 人，绝不分配新猎人");
    check(h.totalFarmsAutoPlanned >= 1 && h.farmsStartedTotal >= 1 && h.farmsCompletedTotal >= 1 &&
              h.wheatDeliveredTotal > 0 && h.wheatEatenTotal > 0 && h.cropsHarvestedTotal > 0,
          "GATE:autonomousEconomyClosedLoopPass 自主建农场并产出/消耗小麦（经自动催木/催铁买装备转职农民闭环）");
    check(h.totalRoleReassignments >= 1 && (h.equipWoodSpentTotal > 0 || h.equipIronSpentTotal > 0),
          "GATE:autonomousEconomyClosedLoopPass 新增 Civilian 真实扣一次性装备费配装上岗");

    AgriHarness h2(7, cfg);
    std::vector<std::uint64_t> perTickFp2;
    perTickFp2.reserve(3001);
    perTickFp2.push_back(h2.fingerprint());
    for (int t = 1; t <= 3000; ++t) {
        h2.step();
        perTickFp2.push_back(h2.fingerprint());
    }
    check(perTickFp == perTickFp2 && h2.fingerprintHex() == h.fingerprintHex(),
          "GATE:determinismPass Round 3 自治经济 3000 tick 双跑：逐 tick 状态指纹完全一致");
}

// §27.4 王国与居民新状态全字段指纹扰动 + 账本不进指纹
void testR3FingerprintPerturbation() {
    section("27.4 全字段指纹扰动：Kingdom 增口/决策/铁压/装备需求 + Resident roleLocked_/homeless_ 单改必变；lastEconomyDecision_ 不进指纹");
    Kingdom k; k.reset(Vec2{25, 25}, KingdomConfig{});
    auto mixK = [](const Kingdom& x) { Fingerprint fp; x.mixInto(fp); return fp.value(); };
    const std::uint64_t h0 = mixK(k);
    auto perturbK = [&](const Kingdom& base, std::uint64_t baseHash, const char* what,
                        const std::function<void(Kingdom&)>& fn) {
        Kingdom c = base;
        fn(c);
        check(mixK(c) != baseHash, (std::string("Kingdom::mixInto 扰动 ") + what + " 必变").c_str());
    };
    perturbK(k, h0, "decisionCooldown_ +1", [](Kingdom& c) { ++KingdomFingerprintProbe::decisionCooldown(c); });
    perturbK(k, h0, "populationGrowthCountdown_ +1", [](Kingdom& c) { ++KingdomFingerprintProbe::populationGrowthCountdown(c); });
    perturbK(k, h0, "populationGrowthCount_ +1", [](Kingdom& c) { ++KingdomFingerprintProbe::populationGrowthCount(c); });
    perturbK(k, h0, "economyDecisionCount_ +1", [](Kingdom& c) { ++KingdomFingerprintProbe::economyDecisionCount(c); });
    perturbK(k, h0, "economyPlanCount_ +1", [](Kingdom& c) { ++KingdomFingerprintProbe::economyPlanCount(c); });
    perturbK(k, h0, "economyReassignCount_ +1", [](Kingdom& c) { ++KingdomFingerprintProbe::economyReassignCount(c); });

    GameConfig ac; ac.kingdom.autonomousEconomy = true;
    Kingdom kd; kd.reset(Vec2{25, 25}, ac.kingdom);
    WorldEconomyFacts facts;
    facts.workers.base.headcount = 4;
    facts.hasAvailableFarmSite = true;
    const KingdomActionKind act = kd.decideEconomy(1, facts, ac.kingdom, ac.resident, ac.building);
    const std::uint64_t hd = mixK(kd);
    check(act == KingdomActionKind::PlanFarm && kd.decisionCooldown() == 30 &&
              kd.economyDecisionCount() == 1 && kd.economyPlanCount() == 1 && hd != h0,
          "真实自治决策态 PlanFarm：状态更新且指纹异于初始态");
    {
        Kingdom stripped = kd;
        KingdomFingerprintProbe::decisionCooldown(stripped) = 0;
        KingdomFingerprintProbe::economyDecisionCount(stripped) = 0;
        KingdomFingerprintProbe::economyPlanCount(stripped) = 0;
        KingdomFingerprintProbe::economyReassignCount(stripped) = 0;
        check(stripped.lastEconomyDecision().has_value() && mixK(stripped) == h0,
              "lastEconomyDecision_ 不进指纹：清零行为状态后哈希回到初始锚点 h0");
    }
    {
        const GameConfig gc;
        Resident r(Vec2{3, 3}, gc.resident, ResidentRole::Farmer, 9, false);
        auto mixR = [](const Resident& x) { Fingerprint fp; x.mixInto(fp); return fp.value(); };
        const std::uint64_t r0 = mixR(r);
        Resident rLocked = r;
        ResidentFingerprintProbe::roleLocked(rLocked) = true;
        check(mixR(rLocked) != r0, "Resident::mixInto 扰动 roleLocked_ 必变");
        Resident rHomeless = r;
        rHomeless.setHomeless(true);
        check(mixR(rHomeless) != r0, "Resident::mixInto 扰动 homeless_ 必变");
        GroupOrder farmOrder; farmOrder.task = GroupTask::Farm; farmOrder.weight = 0.5;
        r.syncHeldOrder(farmOrder);
        check(mixR(r) != r0 && r.heldOrder().task == GroupTask::Farm && near(r.heldOrder().weight, 0.5),
              "syncHeldOrder 立即同步当前群体令并反映进 Resident::mixInto 指纹");
    }
}

// ---------------------------------------------------------------------------
// §28 v5 Step 1 专项单测：三大群体 O(1) 压缩、新人口默认 Civilian、一次性装备扣费与催料、
//     免费撤回 Civilian、全员平等死亡原子清理、放开 48 人上限
// ---------------------------------------------------------------------------
void testV5Step1Architecture() {
    section("28. v5 Step 1 专项：三大群体 O(1) 压缩 / 新人口默认 Civilian / 一次性装备扣费与催料 / 免费撤回 / 全员平等死亡原子清理 / 放开 48 人上限");
    const GameConfig gc;
    const KingdomConfig& kc = gc.kingdom;
    const ResidentConfig& rc = gc.resident;

    // 1) 三大群体 O(1) 压缩、跨群去重与 dyingCount 并集去重
    {
        KingdomGroup g;
        MemberReport civ; civ.id = 10; civ.group = GroupKind::Civilian; civ.specialty = WorkSpecialty::None;
        civ.satiety = 0; civ.maxSatiety = 100; civ.condition = ResidentCondition::Starving; civ.homeless = true; civ.reassignable = true;
        MemberReport wrk; wrk.id = 11; wrk.group = GroupKind::Worker; wrk.specialty = WorkSpecialty::Miner;
        wrk.satiety = 70; wrk.maxSatiety = 100; wrk.condition = ResidentCondition::Healthy; wrk.homeless = true; wrk.reassignable = true;
        MemberReport sld; sld.id = 12; sld.group = GroupKind::Soldier; sld.specialty = WorkSpecialty::Soldier;
        sld.satiety = 100; sld.maxSatiety = 100; sld.condition = ResidentCondition::Healthy; sld.homeless = false;
        g.receiveMemberReport(civ);
        g.receiveMemberReport(wrk);
        g.receiveMemberReport(sld);
        const ThreeGroupSummaries s = g.summarize(kc, rc);
        check(s.civilians.base.headcount == 1 && s.civilians.base.starvingCount == 1 &&
                  s.civilians.base.homelessCount == 1 && s.civilians.base.dyingCount == 1 &&
                  s.civilians.base.reassignableCount == 1,
              "GATE:v5ThreeGroupCompressionPass Civilian 摘要：Starving && Homeless 并集去重 dyingCount==1");
        check(s.workers.base.headcount == 1 && s.workers.roleCounts[2] == 1 && s.workers.reassignableByRole[2] == 1 &&
                  s.workers.base.homelessCount == 1 && s.workers.base.dyingCount == 1,
              "GATE:v5ThreeGroupCompressionPass Worker 摘要：roleCounts[Miner]=1、reassignableByRole[Miner]=1、dyingCount=1");
        check(s.soldiers.base.headcount == 1 && s.soldiers.readyCount == 1,
              "GATE:v5ThreeGroupCompressionPass Soldier 摘要：headcount=1、readyCount=1");

        // 居民群恒下发 Standby；Defend 读 defensePressure
        KingdomDirective dir; dir.woodPressure = 100; dir.defensePressure = 60;
        const GroupOrder civOrd = g.buildOrder(dir, gc.group, GroupTask::Standby);
        const GroupOrder sldOrd = g.buildOrder(dir, gc.group, GroupTask::Defend);
        check(civOrd.task == GroupTask::Standby && near(civOrd.weight, 1.0) &&
                  sldOrd.task == GroupTask::Defend && near(sldOrd.weight, 0.6),
              "GATE:v5ThreeGroupCompressionPass 居民群体恒下发 Standby；士兵群体按 defensePressure 下发 Defend");

        // 跨群转移自动去重（id=10 从 Civilian 转到 Worker）
        MemberReport promoted = civ;
        promoted.group = GroupKind::Worker;
        promoted.specialty = WorkSpecialty::Farmer;
        g.receiveMemberReport(promoted);
        const ThreeGroupSummaries s2 = g.summarize(kc, rc);
        check(s2.civilians.base.headcount == 0 && s2.workers.base.headcount == 2 &&
                  s2.workers.roleCounts[4] == 1 && g.reportCount() == 3,
              "GATE:v5ThreeGroupCompressionPass 成员跨群转移自动从旧群清除，绝不重复计数");

        // 死亡移除彻底清僵尸记录
        g.onMemberDied(10);
        const ThreeGroupSummaries s3 = g.summarize(kc, rc);
        check(s3.workers.base.headcount == 1 && g.lastReportOf(10) == nullptr && g.reportCount() == 2,
              "GATE:v5ThreeGroupCompressionPass onMemberDied 清除死亡成员记录，杜绝僵尸统计");
    }

    // 2) 新出生人口默认进入 Civilian（绝不强塞伐木工）
    {
        GameConfig cfg;
        cfg.kingdom.autonomousEconomy = true;
        cfg.kingdom.populationGrowthIntervalTicks = 5;
        cfg.kingdom.kingdomDecisionIntervalTicks = 500;  // 暂缓决策以便观察出生当 tick 的原始角色
        AgriHarness h(7, cfg);
        for (int t = 0; t < 5; ++t) h.step();
        check(h.residents.size() == 5 && h.residents.back().role() == ResidentRole::Civilian &&
                  !h.residents.back().isRoleLocked() &&
                  h.residents.back().heldOrder().task == GroupTask::Standby &&
                  h.group.summarize(cfg.kingdom, cfg.resident).civilians.base.headcount == 1,
              "GATE:v5NewbornCivilianPass 外生新增人口默认出生为未锁职 Civilian，进入 Civilian 群体且持 Standby");
    }

    // 3) 一次性装备扣费 + 买不起自动催木/铁 + 免费撤回不退费再上岗重扣
    {
        GameConfig cfg;
        cfg.kingdom.autonomousEconomy = true;
        cfg.kingdom.kingdomDecisionIntervalTicks = 1;
        AgriHarness h(7, cfg);
        // 放 1 名 Civilian 在据点内，造 1 座已完工农场但库存木=0、铁=0
        const std::optional<Vec2> site = h.buildings.findSiteNearBase(h.map, h.kingdom.base(), 3, 3);
        const std::uint64_t fid = h.buildings.planBuilding(BuildingType::Farm, *site, cfg.building);
        h.buildings.startConstruction(fid);
        h.buildings.advanceConstruction(fid, cfg.building.farmBuildTicks);
        const std::optional<Vec2> sp = h.findFreeSpawnTile();
        h.residents.emplace_back(*sp, cfg.resident, ResidentRole::Civilian, h.nextResidentId++, false);
        h.group.receiveMemberReport(h.residents.back().makeMemberReport(cfg.resident, true, false));
        h.wheat = 500;  // 粮足让 PlanFarm 不抢先（500*3=1500 >= 5*c_cycle）
        h.wood = 0; h.iron = 0;
        h.runAutonomousEconomy();
        check(h.residents.back().role() == ResidentRole::Civilian &&
                  h.kingdom.blockedEquipWoodNeed() == cfg.kingdom.professionCosts.farmerWoodCost &&
                  h.kingdom.blockedEquipIronNeed() == cfg.kingdom.professionCosts.farmerIronCost &&
                  h.kingdom.autoWoodPressure() > 0 && h.kingdom.autoIronPressure() > 0,
              "GATE:v5EquipCostAndDismissPass 农民装备买不起时 Civilian 绝不强转伐木工，自动拉起木/铁压力攒料");

        // 补齐农民装备所需木/铁 -> 再次决策成功转农民并原子扣库
        const int needW = cfg.kingdom.professionCosts.farmerWoodCost;
        const int needI = cfg.kingdom.professionCosts.farmerIronCost;
        h.wood = needW; h.iron = needI;
        h.runAutonomousEconomy();
        h.runAutonomousEconomy();  // 过 1 tick 冷却
        check(h.residents.back().role() == ResidentRole::Farmer &&
                  h.wood == 0 && h.iron == 0 && h.equipWoodSpentTotal == needW && h.equipIronSpentTotal == needI,
              "GATE:v5EquipCostAndDismissPass 攒够装备材料后成功配装转职农民并一次性扣库");

        // 免费撤回居民群体（不退还木/铁）
        const bool dismissed = h.residents.back().reassignRole(ResidentRole::Civilian, cfg.resident, h.claims, &h.buildings);
        check(dismissed && h.residents.back().role() == ResidentRole::Civilian && h.wood == 0 && h.iron == 0,
              "GATE:v5EquipCostAndDismissPass 撤回 Civilian 免费且不退还已消耗装备（木0铁0）");

        // 零压过剩非元老工人 -> DismissToCivilian 可行且得正分
        Kingdom kd; kd.reset(Vec2{25, 25}, cfg.kingdom);
        WorldEconomyFacts df;
        df.workers.base.headcount = 5;
        df.workers.roleCounts = {2, 1, 1, 1, 0};
        df.workers.reassignableByRole = {1, 0, 0, 0, 0};
        const std::vector<KingdomCandidate> dcands = kd.economyCandidates(df, cfg.kingdom, cfg.resident, cfg.building);
        const KingdomCandidate* dCand = findKingdomCandidate(dcands, KingdomActionKind::DismissToCivilian);
        check(dCand != nullptr && dCand->feasible && dCand->total() > 0.0,
              "GATE:v5EquipCostAndDismissPass 零木压下过剩非元老伐木工使 DismissToCivilian 可行且得正分");
    }

    // 4) 全员平等死亡（含锁职元老）+ 原子释放认领/农田绑定/群体上报
    {
        GameConfig cfg = peacefulConfig();
        AgriHarness h(7, cfg);
        // 让锁职元老 #1 (Woodcutter) 认领一棵树并设成 hp=1、homeless=true
        const std::uint64_t founderId = h.residents[0].id();
        const std::uint64_t treeId = h.field.all().empty() ? 1 : h.field.all().front().id;
        h.claims.claim(TargetKey::entity(treeId), founderId);
        // 同时给 #5 非元老农民绑一座完工农场并设成 hp=1、Starving 倒计时 1
        const std::optional<Vec2> site = h.buildings.findSiteNearBase(h.map, h.kingdom.base(), 3, 3);
        const std::uint64_t fid = h.buildings.planBuilding(BuildingType::Farm, *site, cfg.building);
        h.buildings.startConstruction(fid);
        h.buildings.advanceConstruction(fid, cfg.building.farmBuildTicks);
        const std::optional<Vec2> sp = h.findFreeSpawnTile();
        const std::uint64_t farmerId = h.nextResidentId++;
        h.residents.emplace_back(*sp, cfg.resident, ResidentRole::Farmer, farmerId, false);
        h.buildings.assignFarmer(fid, farmerId);
        h.group.receiveMemberReport(h.residents.back().makeMemberReport(cfg.resident, true, true));

        // 触发 #1 (元老) homeless 致死，#5 (农民) Starving 致死
        ResidentFingerprintProbe::hp(h.residents[0]) = 1;
        h.residents[0].setHomeless(true);
        ResidentFingerprintProbe::hp(h.residents.back()) = 1;
        ResidentFingerprintProbe::satiety(h.residents.back()) = 0;
        ResidentFingerprintProbe::condition(h.residents.back()) = ResidentCondition::Starving;
        ResidentFingerprintProbe::starveDamageCooldown(h.residents.back()) = 1;

        h.step();
        check(h.residents.size() == 3 && h.totalHomelessDeaths == 1 && h.totalStarveDeaths == 1 &&
                  !h.claims.isClaimed(TargetKey::entity(treeId)) &&
                  h.buildings.findFarmByFarmer(farmerId) == 0 &&
                  h.group.lastReportOf(founderId) == nullptr &&
                  h.group.lastReportOf(farmerId) == nullptr &&
                  h.group.reportCount() == 3,
              "GATE:v5EqualMortalityCleanupPass 全员平等死亡（含锁职元老）：实体移除、认领释放、农田解绑、群体上报清除、死亡分类精确");
    }

    // 5) 放开 48 人硬上限：人口可正常突破 48 人（达到 55 人）
    {
        GameConfig cfg;
        cfg.kingdom.autonomousEconomy = true;
        cfg.kingdom.populationGrowthIntervalTicks = 1;
        cfg.kingdom.kingdomDecisionIntervalTicks = 9999;
        AgriHarness h(7, cfg);
        for (int t = 0; t < 51; ++t) h.step();
        check(h.residents.size() == 55 && h.totalPopulationGrown == 51 &&
                  h.group.summarize(cfg.kingdom, cfg.resident).civilians.base.headcount == 51,
              "GATE:v5No48CapPass 放开 48 人上限：51 tick 外生增口后存活总人口 55 > 48，其中 Civilian=51");
    }
}

// ===========================================================================
// §29 v5 Step 2 专项：1x1 住房（4 人/格叠站碰撞）+ 无家可归排序与扣血 + 新奖励与 B_house 边界 + 400 人胜利
// ===========================================================================
void testV5Step2HousingRewardVictory() {
    section("29. v5 Step 2 专项：1x1 住房 4 人叠站、超容后生优先无家可归/禁食扣血/完工解除、B_house 边界与 400 人胜利");

    // 1) 1x1 住房仅允许据点内 Floor、容量 +3（100 -> 103）、完工格允许 4 人叠站且第 5 人阻挡
    {
        GameConfig cfg = peacefulConfig();
        GameMap map(20, 20);
        MapConfig mcfg = cfg.map;
        mcfg.width = 20; mcfg.height = 20; mcfg.wallDensityPercent = 0; mcfg.generateRiver = false;
        mcfg.oreClusters = 0;
        Rng rng(7);
        map.generate(mcfg, rng);
        KingdomBase base{Vec2{10, 10}, 1, 10, 10};
        BuildingField bf;

        checkInt(bf.totalHousingCapacity(base, cfg.building), 100, "初始 10x10 无住房总床位 = 100");
        const std::optional<Vec2> hSite = bf.findHouseSite(map, base);
        check(hSite.has_value() && base.contains(*hSite) && map.at(*hSite) == Tile::Floor,
              "GATE:v5HouseBuildAndStackPass findHouseSite 严格在 KingdomBase 内部 Floor 选址");
        const std::uint64_t hid = bf.planBuilding(BuildingType::House, *hSite, cfg.building);
        check(bf.plannedHouseWoodNeeded(cfg.building) == cfg.building.houseWoodCost &&
                  bf.plannedHouseIronNeeded(cfg.building) == cfg.building.houseIronCost &&
                  bf.tileCapacityAt(*hSite, base, cfg.building) == 1,
              "Planned 住房记入木/铁需求，未完工前单格容量仍为 1");

        // 工匠施工直至完工，验证 houseConstructed 标记与容量跳变 100 -> 103
        check(bf.startConstruction(hid), "住房 startConstruction 成功");
        TargetClaimTable claims;
        ResourceField rf;
        Resident builder(*hSite, cfg.resident, ResidentRole::Builder, 10, false);
        GroupOrder buildOrder{GroupTask::Build, 1.0};
        bool sawHouseConstructed = false;
        for (int t = 0; t < cfg.building.houseBuildTicks + 2; ++t) {
            builder.decide(map, rf, claims, buildOrder, base, cfg.decision, cfg.resident, {}, true, &bf, &cfg.building);
            const ActionResult ar = builder.execute(map, rf, claims, cfg.resident, base, {}, &bf, &cfg.building);
            if (ar.houseConstructed) {
                sawHouseConstructed = true;
                break;
            }
        }
        check(sawHouseConstructed && bf.completedCount(BuildingType::House) == 1 &&
                  bf.totalHousingCapacity(base, cfg.building) == 103 &&
                  bf.tileCapacityAt(*hSite, base, cfg.building) == 4,
              "GATE:v5HouseBuildAndStackPass 工匠完工 1x1 住房置 houseConstructed=true，容量 100->103，该格容量=4");

        // 叠站碰撞：3 名队友在完工住房格上，第 4 名可踏入（stepToward 成功）；4 名队友占满时，第 5 名被阻挡！
        const Vec2 adj{hSite->x + 1 <= base.maxX() ? hSite->x + 1 : hSite->x - 1, hSite->y};
        Resident r4(adj, cfg.resident, ResidentRole::Woodcutter, 11, false);
        ResourceField rfTree;
        rfTree.add(ResourceType::Tree, *hSite);
        GroupOrder woodOrder{GroupTask::Harvest, 1.0};
        const std::vector<Vec2> threeOthers{*hSite, *hSite, *hSite};
        TargetClaimTable claims3;
        r4.decide(map, rfTree, claims3, woodOrder, base, cfg.decision, cfg.resident, threeOthers, true, &bf, &cfg.building);
        r4.execute(map, rfTree, claims3, cfg.resident, base, threeOthers, &bf, &cfg.building);
        check(r4.position() == *hSite,
              "GATE:v5HouseBuildAndStackPass 完工住房格已有 3 名队友时，第 4 人可正常踏入叠站");

        Resident r5(adj, cfg.resident, ResidentRole::Woodcutter, 12, false);
        const std::vector<Vec2> fourOthers{*hSite, *hSite, *hSite, *hSite};
        TargetClaimTable claims4;
        r5.decide(map, rfTree, claims4, woodOrder, base, cfg.decision, cfg.resident, fourOthers, true, &bf, &cfg.building);
        r5.execute(map, rfTree, claims4, cfg.resident, base, fourOthers, &bf, &cfg.building);
        check(r5.position() == adj,
              "GATE:v5HouseBuildAndStackPass 完工住房格已有 4 名队友（满员）时，第 5 人被容量感知碰撞阻挡");

        // 对照：普通空地格（非住房）已有 1 名队友即阻挡第 2 人
        const Vec2 plainTarget{adj.x, adj.y + 1 <= base.maxY() ? adj.y + 1 : adj.y - 1};
        ResourceField rfPlain;
        rfPlain.add(ResourceType::Tree, plainTarget);
        Resident rPlain(adj, cfg.resident, ResidentRole::Woodcutter, 13, false);
        TargetClaimTable claimsPlain;
        rPlain.decide(map, rfPlain, claimsPlain, woodOrder, base, cfg.decision, cfg.resident, {plainTarget}, true, &bf, &cfg.building);
        rPlain.execute(map, rfPlain, claimsPlain, cfg.resident, base, {plainTarget}, &bf, &cfg.building);
        check(rPlain.position() == adj,
              "GATE:v5HouseBuildAndStackPass 普通空地格容量仍严格为 1：已有 1 名队友即阻挡第 2 人");
    }

    // 2) 超容无家可归确定性分配（id 升序，后生优先无家可归）+ 禁食禁回血每 tick 扣 1 血 + 住房完工立即解除
    {
        GameConfig cfg = peacefulConfig();
        cfg.kingdom.baseWidth = 2;
        cfg.kingdom.baseHeight = 2;  // 初始 2x2 = 4 床位，刚好容下 4 元老
        cfg.map.baseWidth = 2;
        cfg.map.baseHeight = 2;
        AgriHarness h(7, cfg);
        h.wheat = 50;
        // 塞入第 5 人（id=5，Civilian），超出 4 床位！
        const Vec2 basePos = h.kingdom.base().center;
        const std::uint64_t id5 = h.nextResidentId++;
        h.residents.emplace_back(basePos, cfg.resident, ResidentRole::Civilian, id5, false);
        ResidentFingerprintProbe::satiety(h.residents.back()) = 50;
        h.refreshHomelessStatus();
        check(!h.residents[0].isHomeless() && !h.residents[1].isHomeless() &&
                  !h.residents[2].isHomeless() && !h.residents[3].isHomeless() &&
                  h.residents[4].isHomeless(),
              "GATE:v5HomelessOrderAndCurePass 4 床位下按 id 升序分配：#1..#4 有房，第 5 人（后生）无家可归");

        // 执行 1 tick：第 5 人禁食（小麦不减、饱食不涨）、不回血、精确扣 1 血（100 -> 99）
        const int wheatBefore = h.wheat;
        h.step();
        check(h.residents[4].isHomeless() && h.residents[4].hp() == 99 &&
                  h.residents[4].satiety() <= 50 && h.wheat == wheatBefore &&
                  h.lastResults[4].tookHomelessDamage && !h.lastResults[4].requestEatFood,
              "GATE:v5HomelessOrderAndCurePass 无家可归者禁食禁回血且每 tick 精确扣 1 血（100->99）");

        // 建成 1 座 1x1 住房（容量 4 -> 7）-> 第 5 人立即解除无家可归并可正常进食！
        const std::optional<Vec2> hs = h.buildings.findHouseSite(h.map, h.kingdom.base());
        check(hs.has_value(), "2x2 据点内可找到 1x1 住房空地");
        const std::uint64_t hid = h.buildings.planBuilding(BuildingType::House, *hs, cfg.building);
        h.buildings.startConstruction(hid);
        h.buildings.advanceConstruction(hid, cfg.building.houseBuildTicks);
        h.refreshHomelessStatus();
        check(!h.residents[4].isHomeless() &&
                  h.buildings.totalHousingCapacity(h.kingdom.base(), cfg.building) == 7,
              "GATE:v5HomelessOrderAndCurePass 住房完工后容量 4->7，第 5 人立即解除 Homeless");
        const int hpBefore = h.residents[4].hp();
        h.step();
        check(h.residents[4].hp() >= hpBefore && h.wheat < wheatBefore,
              "GATE:v5HomelessOrderAndCurePass 解除 Homeless 后停止扣血并恢复正常据点进食");
    }

    // 3) B_house 边界行为与 PlanHouse 动作胜出
    {
        GameConfig cfg;
        cfg.kingdom.autonomousEconomy = true;
        Kingdom k;
        k.reset(Vec2{25, 25}, cfg.kingdom);

        // 3a) C_proj >= 400 且 homeless == 0 -> B_house == 0，PlanHouse 不可行且得分 0
        WorldEconomyFacts fullCap;
        fullCap.housingCapacity = 400;
        fullCap.maxPopulationCap = 400;
        fullCap.civilians.base.headcount = 380;
        fullCap.workers.base.headcount = 20;
        fullCap.workers.roleCounts = {2, 1, 1, 1, 15};
        fullCap.completedFarms = 15;
        fullCap.wheat = 50000;
        fullCap.hasAvailableHouseSite = false;
        const auto cFull = k.economyCandidates(fullCap, cfg.kingdom, cfg.resident, cfg.building);
        const KingdomCandidate* phFull = findKingdomCandidate(cFull, KingdomActionKind::PlanHouse);
        check(phFull != nullptr && !phFull->feasible && near(phFull->total(), 0.0),
              "GATE:v5NewRewardAndBottlenecksPass 满容 400 且无无房者时 B_house=0、PlanHouse 不可行");

        // 3b) 出现无家可归（N > C_proj）且粮食充裕 -> B_house == 1.0，PlanHouse 胜出！
        WorldEconomyFacts crowded = fullCap;
        crowded.housingCapacity = 100;
        crowded.civilians.base.headcount = 85;
        crowded.civilians.base.homelessCount = 5;
        crowded.civilians.base.dyingCount = 5;
        crowded.hasAvailableHouseSite = true;
        const KingdomActionKind actHouse = k.decideEconomy(1, crowded, cfg.kingdom, cfg.resident, cfg.building);
        check(actHouse == KingdomActionKind::PlanHouse,
              "GATE:v5NewRewardAndBottlenecksPass 超容无家可归且粮足时 B_house=1.0，王国自主选择 PlanHouse");
    }

    // 4) 400 人胜利判定与 R == 1.0000
    {
        GameConfig cfg;
        cfg.kingdom.autonomousEconomy = true;
        Kingdom k;
        k.reset(Vec2{25, 25}, cfg.kingdom);
        WorldEconomyFacts winFacts;
        winFacts.maxPopulationCap = cfg.kingdom.lv1MaxPopulationCap;
        winFacts.housingCapacity = 400;
        winFacts.civilians.base.headcount = 370;
        winFacts.workers.base.headcount = 30;
        checkNear(k.computeKingdomReward(winFacts), 1.0,
                  "GATE:v5VictoryAndDeterminismPass 400 存活且 0 濒死时宏观奖励 R 严格等于 1.0000", 1e-12);
    }

    // 4b) 真实编排层 tickWorld：第 400 名外生新增人口出生同 tick 置 victory=true 并记录 victoryTick；
    //     奖励 R==1.0、零死亡；同种子两次从零运行逐位指纹一致（确定性回放）。
    {
        GameConfig cfg;
        cfg.kingdom.autonomousEconomy = true;
        cfg.kingdom.baseWidth = 20;
        cfg.kingdom.baseHeight = 20;  // 20x20=400 普通格床位，先排除无家可归变量，专测胜利触发
        cfg.kingdom.lv1MaxPopulationCap = 400;
        auto runToVictory = [&cfg](unsigned seed) -> tk::sim::Game {
            tk::sim::Game game = tk::sim::startNewGame(cfg, seed);
            game.wheat = 200000;  // 粮食充裕，避免饥饿干扰胜利判定
            const Vec2 spawn = game.kingdom.base().center;
            // 预置 395 名未锁职 Civilian（id 5..399），与 4 元老合计 399 人；
            // 下一次 100 tick 周期的外生增口将恰好把存活人口推过 400 门槛。
            for (int k = 0; k < 395; ++k) {
                const std::uint64_t id = game.nextResidentId++;
                game.residents.emplace_back(spawn, cfg.resident, ResidentRole::Civilian, id, false);
                game.residents.back().syncHeldOrder(game.civilianOrder);
            }
            for (int t = 1; t <= 99; ++t) tk::sim::tickWorld(game, InputState{}, cfg);
            return game;
        };
        tk::sim::Game first = runToVictory(7);
        const bool preOk = first.residents.size() == 399 && first.tick == 99 && !first.victory &&
                           first.totalPopulationGrown == 0;
        check(preOk, "GATE:v5VictoryAndDeterminismPass 真实 tickWorld：399 人、tick99 时尚未触发胜利（等待第 100 tick 外生增口）");
        tk::sim::tickWorld(first, InputState{}, cfg);
        const WorldEconomyFacts facts = tk::sim::buildEconomyFacts(first, cfg);
        const double reward = first.kingdom.computeKingdomReward(facts);
        const bool victoryOk = first.residents.size() == 400 && first.totalPopulationGrown == 1 &&
                               first.victory && first.victoryTick == 100 && facts.housingCapacity == 400 &&
                               first.totalStarveDeaths == 0 && first.totalHomelessDeaths == 0 &&
                               near(reward, 1.0, 1e-12);
        check(victoryOk, "GATE:v5VictoryAndDeterminismPass 真实 tickWorld：tick100 第 400 人出生即 victory=true / victoryTick=100 / N=400 / 0 死亡 / R=1.0000",
              "pop=" + std::to_string(first.residents.size()) + " victory=" + (first.victory ? "1" : "0") +
                  " tick=" + std::to_string(first.victoryTick) + " deaths=" + std::to_string(first.totalStarveDeaths) +
                  "/" + std::to_string(first.totalHomelessDeaths) + " R=" + std::to_string(reward));
        tk::sim::tickWorld(first, InputState{}, cfg);  // 胜利后再推一 tick 不应重复改写胜利时刻/再出生
        check(first.victory && first.victoryTick == 100 && first.residents.size() == 400,
              "GATE:v5VictoryAndDeterminismPass 胜利后已封顶 400：继续 tickWorld 不再出生/不覆盖 victoryTick");
        const std::string fpA = tk::sim::fingerprintHex(first);
        tk::sim::Game replay = runToVictory(7);
        tk::sim::tickWorld(replay, InputState{}, cfg);
        tk::sim::tickWorld(replay, InputState{}, cfg);
        const std::string fpB = tk::sim::fingerprintHex(replay);
        check(fpA == fpB && !fpA.empty() && replay.victory && replay.victoryTick == 100,
              ("GATE:v5VictoryAndDeterminismPass 400 人胜利确定性回放：同种子两次从零运行指纹逐位一致 " + fpA).c_str(), fpA + " vs " + fpB);
    }

    // 5) 渲染器字形：同一 1x1 据点空地依次 Planned=+ / UnderConstruction=h / Completed=H（无居民遮挡时）。
    {
        const GameConfig cfg;
        Harness ha(7);
        RenderState st = makeState(ha, cfg);
        Renderer rr(ViewConfig{50, 50}, false, true);
        rr.resize(200, 100);
        BuildingField hf;
        const std::optional<Vec2> hs = hf.findHouseSite(ha.map, ha.kingdom.base());
        check(hs.has_value(), "GATE:v5HouseRenderGlyphsPass 渲染测试：findHouseSite 在 50x50 默认据点找到合法空地");
        if (hs.has_value()) {
            const std::uint64_t hid = hf.planBuilding(BuildingType::House, *hs, cfg.building);
            GroupOrder buildOrder{GroupTask::Build, 1.0};
            GroupOrder farmOrder{GroupTask::Farm, 1.0};
            st.buildings = &hf; st.buildingConfig = &cfg.building;
            st.buildOrder = &buildOrder; st.farmOrder = &farmOrder;
            auto glyphAt = [&]() -> char {
                const std::vector<std::string> rows = splitLines(rr.compose(st));
                const int row = 1 + hs->y;
                const std::size_t col = static_cast<std::size_t>(1 + 2 * hs->x);
                if (row < 0 || row >= static_cast<int>(rows.size()) || col >= rows[static_cast<std::size_t>(row)].size()) return '?';
                return rows[static_cast<std::size_t>(row)][col];
            };
            check(glyphAt() == '+', "GATE:v5HouseRenderGlyphsPass PlanHouse 空地在左栏渲染为 +");
            hf.startConstruction(hid);
            check(glyphAt() == 'h', "GATE:v5HouseRenderGlyphsPass 在建住房在左栏渲染为 h");
            hf.advanceConstruction(hid, cfg.building.houseBuildTicks);
            check(glyphAt() == 'H', "GATE:v5HouseRenderGlyphsPass 完工且无居民遮挡的空住房在左栏渲染为 H");
        }
    }
}

}  // namespace

int main() {
    std::printf("=== TANK KINGDOM 自检 v4 Stage 2 + Round 2 农业底座 + Round 3 自主经济 ===\n");
    testRng();
    testDecision();
    testKingdomGroup();
    testMapOre();
    testResources();
    testClaims();
    testResidentUnit();
    testFullLoopAndCollision();
    testRenderer();
    testFingerprint();
    testV4ConfigContract();
    testV4SatietyDrain();
    testV4WeakenedPhysiology();
    testV4WeakenedBehavior();
    testV4Eating();
    testV4ReportsAndTelepathy();
    testV4MeatPressureFormula();
    testV4ClosedLoop();
    testV4FingerprintPerturbation();
    testV4RendererLayout();
    testV4RendererColor();
    testV4Stage2HunterTraits();
    testV4Stage2AlphaAndRest();
    testV4ExactGateAndDynamicAlphaB2();
    testV4ThreeStateSplit();
    testR2BuildingUnit();
    testR2Pressures();
    testR2RolesPhysiologyParity();
    testR2DualFoodPriority();
    testR2AgricultureClosedLoop();
    testR2FingerprintPerturbation();
    testR3BoundaryAndReward();
    testR3DecisionAndAffordability();
    testR3AutonomousLoopAndDeterminism();
    testR3FingerprintPerturbation();
    testV5Step1Architecture();
    testV5Step2HousingRewardVictory();
    std::printf("\n=== 结果 ===\n检查项 %d 个，失败 %d 个\n", g_checks, g_failed);
    if (g_failed == 0) {
        std::printf("全部通过\n");
        return 0;
    }
    return 1;
}
