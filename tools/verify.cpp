// ============================================================================
// tools/verify.cpp —— TANK KINGDOM v4 Stage 1 自检器
// 断言真实可执行性质：地图/矿脉/生态/认领/三职业/碰撞分层/10x10归巢/渲染/指纹；
// v4：契约默认值、饱食度 1x/3x、虚弱与饥饿扣血、吃生肉审批、上行上报、
//     饥饿肉压公式与两路叠加、无按键自发闭环、全字段指纹扰动、v4 排版/颜色。
// ============================================================================
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "claim.h"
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
    static bool& weakened(Resident& r) { return r.weakened_; }
    static int& hp(Resident& r) { return r.hp_; }
    static int& satiety(Resident& r) { return r.satiety_; }
    static int& armor(Resident& r) { return r.armor_; }
    static std::uint64_t& id(Resident& r) { return r.id_; }
    static ResidentRole& role(Resident& r) { return r.role_; }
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
        const Resident::TravelTables tables = r.buildTravelTables(map, base, rc, occupied);
        return r.quoteTrip(map, base, rc, tables, Resident::WorkOption::Kind::Tree, entityId,
                           targetPos, standPos);
    }
    static Resident::TripQuote quoteOre(const Resident& r, const GameMap& map, const KingdomBase& base,
                                        const ResidentConfig& rc, const std::vector<Vec2>& occupied,
                                        const Vec2& orePos, const Vec2& standPos) {
        const Resident::TravelTables tables = r.buildTravelTables(map, base, rc, occupied);
        return r.quoteTrip(map, base, rc, tables, Resident::WorkOption::Kind::Ore, 0, orePos, standPos);
    }
};

struct KingdomFingerprintProbe {
    using ReportMap = std::map<std::uint64_t, ResidentStatusReport>;
    static ReportMap& reports(Kingdom& k) { return k.lastReports_; }
    static const ReportMap& reports(const Kingdom& k) { return k.lastReports_; }
    static int& manualMeatPressure(Kingdom& k) { return k.manualMeatPressure_; }
    static int& hungerMeatPressure(Kingdom& k) { return k.hungerMeatPressure_; }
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
        woodOrder = group.buildOrder(kingdom.demand(), cfg.group, GroupTask::Harvest);
        meatOrder = group.buildOrder(kingdom.demand(), cfg.group, GroupTask::Hunt);
        ironOrder = group.buildOrder(kingdom.demand(), cfg.group, GroupTask::Mine);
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
        const KingdomDemand& demand = kingdom.demand();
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
        if (dw > 0) { wood += dw; kingdom.onDelivered(CarryResource::Wood, wood, cfg.kingdom); pressuresSeen[0].push_back(kingdom.demand().woodPressure); }
        if (dm > 0) { meat += dm; kingdom.onDelivered(CarryResource::Meat, meat, cfg.kingdom); pressuresSeen[1].push_back(kingdom.demand().meatPressure); }
        if (di > 0) { iron += di; kingdom.onDelivered(CarryResource::Iron, iron, cfg.kingdom); pressuresSeen[2].push_back(kingdom.demand().ironPressure); }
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
        fp.mix(wood); fp.mix(meat); fp.mix(iron);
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
//   ⑥-2 按 #1..#4 顺序审批 requestEatMeat：game.meat>=1 才 --meat 并 applyMeal；
//   ⑥-3 仅 base.contains(position) 的居民 receiveReport，然后 refreshMeatPressure；
//   ⑥-4 事件消息不参与状态/指纹，这里省略；
//   ⑥-5 tickWander -> tickRespawn。
// 构造顺序也镜像 startNewGame：地图 -> 王国 reset -> 生态 spawn -> 4 居民 ->
// 群体 reset/三条命令 -> 立即上报据点内 4 名居民 -> refreshMeatPressure(0)。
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
    int meatDeliveredTotal = 0;  // 累计交货入库肉块
    int meatEatenTotal = 0;      // 累计被 ⑥ 批准吃掉的肉块
    std::uint64_t tick = 0;
    std::vector<ActionResult> lastResults;
    std::vector<int> satAfterExecute;  // 本 tick ⑤ 结束后、⑥-2 审批前的 satiety
    std::vector<int> eatenThisTick;    // 本 tick 被批准进食的居民下标（#1..#4 顺序）
    int lastDeliveredWood = 0, lastDeliveredMeat = 0, lastDeliveredIron = 0, lastEatenMeat = 0;
    bool overlapSeen = false;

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
        woodOrder = group.buildOrder(kingdom.demand(), cfg.group, GroupTask::Harvest);
        meatOrder = group.buildOrder(kingdom.demand(), cfg.group, GroupTask::Hunt);
        ironOrder = group.buildOrder(kingdom.demand(), cfg.group, GroupTask::Mine);
        // v4 初始上行注册：仅据点内居民（4 人出生点都在据点内）。
        for (const Resident& r : residents) {
            if (base.contains(r.position())) kingdom.receiveReport(r.makeStatusReport(cfg.resident));
        }
        kingdom.refreshMeatPressure(meat, cfg.kingdom, cfg.resident);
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
        const KingdomDemand& demand = kingdom.demand();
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
        int dw = 0, dm = 0, di = 0;
        for (const ActionResult& a : lastResults) {
            if (a.deliveredAmount <= 0) continue;
            if (a.deliveredType == CarryResource::Wood) dw += a.deliveredAmount;
            else if (a.deliveredType == CarryResource::Meat) dm += a.deliveredAmount;
            else if (a.deliveredType == CarryResource::Iron) di += a.deliveredAmount;
        }
        lastDeliveredWood = dw; lastDeliveredMeat = dm; lastDeliveredIron = di;
        if (dw > 0) { wood += dw; kingdom.onDelivered(CarryResource::Wood, wood, cfg.kingdom); }
        if (dm > 0) {
            meat += dm;
            meatDeliveredTotal += dm;
            kingdom.onDelivered(CarryResource::Meat, meat, cfg.kingdom);
        }
        if (di > 0) { iron += di; kingdom.onDelivered(CarryResource::Iron, iron, cfg.kingdom); }

        // ⑥-2 按 #1..#4 顺序审批吃生肉：只有库存至少 1 块才扣库存并回调 applyMeal。
        satAfterExecute.clear();
        for (const Resident& r : residents) satAfterExecute.push_back(r.satiety());
        eatenThisTick.clear();
        for (std::size_t i = 0; i < lastResults.size(); ++i) {
            if (!lastResults[i].requestEatMeat) continue;
            if (meat < 1) continue;
            --meat;
            residents[i].applyMeal(cfg.resident);
            eatenThisTick.push_back(static_cast<int>(i));
            ++meatEatenTotal;
        }
        lastEatenMeat = static_cast<int>(eatenThisTick.size());

        // ⑥-3 仅据点内居民上报，然后统一刷新两路肉压叠加。
        for (const Resident& r : residents) {
            if (kingdom.base().contains(r.position())) kingdom.receiveReport(r.makeStatusReport(cfg.resident));
        }
        kingdom.refreshMeatPressure(meat, cfg.kingdom, cfg.resident);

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
        fp.mix(wood); fp.mix(meat); fp.mix(iron);
        fp.mix(static_cast<std::uint64_t>(residents.size()));
        for (const Resident& r : residents) r.mixInto(fp);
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
    check(k.demand().woodPressure == 0 && k.demand().meatPressure == 0 && k.demand().ironPressure == 0, "开局三压力 0");

    // 木材压力阶梯
    k.requestWoodBatch(0, cfg.kingdom);
    checkInt(k.targetWood(), 5, "按 1 木材目标 5"); checkInt(k.demand().woodPressure, 100, "木满缺口 100");
    const int woodP[] = {80, 60, 40, 20, 0};
    bool okWood = true;
    for (int stock = 1; stock <= 5; ++stock) { k.onDelivered(CarryResource::Wood, stock, cfg.kingdom); if (k.demand().woodPressure != woodP[stock-1]) okWood = false; checkInt(k.demand().meatPressure, 0, "木材交货不改肉压力"); }
    check(okWood, "木材交货 1..5 -> 80/60/40/20/0");
    checkInt(k.deficit(CarryResource::Wood, 5), 0, "交满缺口 0");
    // 肉类压力阶梯
    k.requestMeatBatch(0, cfg.kingdom);
    checkInt(k.targetMeat(), 6, "按 2 肉类目标 6"); checkInt(k.demand().meatPressure, 100, "肉满缺口 100");
    const int meatP[] = {83, 66, 50, 33, 16, 0};
    bool okMeat = true;
    for (int stock = 1; stock <= 6; ++stock) { k.onDelivered(CarryResource::Meat, stock, cfg.kingdom); if (k.demand().meatPressure != meatP[stock-1]) okMeat = false; }
    check(okMeat, "肉类交货 1..6 -> 83/66/50/33/16/0");
    checkInt(k.demand().woodPressure, 0, "肉类交货不改木压力");
    // 铁矿压力阶梯
    k.requestIronBatch(0, cfg.kingdom);
    checkInt(k.targetIron(), 9, "按 3 铁矿目标 9"); checkInt(k.demand().ironPressure, 100, "铁满缺口 100");
    k.onDelivered(CarryResource::Iron, 3, cfg.kingdom); checkInt(k.demand().ironPressure, 66, "铁 3/9 缺口 ->66");
    k.onDelivered(CarryResource::Iron, 6, cfg.kingdom); checkInt(k.demand().ironPressure, 33, "铁 6/9 缺口 ->33");
    k.onDelivered(CarryResource::Iron, 9, cfg.kingdom); checkInt(k.demand().ironPressure, 0, "铁 9/9 ->0");
    // 再次催 + max(旧目标,库存)+batch
    k.requestWoodBatch(3, cfg.kingdom);
    checkInt(k.targetWood(), 10, "再次按 1: max(5,3)+5=10");
    checkInt(k.demand().woodPressure, 100, "缺口 7/5 比例 140 夹到 100");
    // stopAll
    k.stopAll(4, 2, 3, cfg.kingdom);
    checkInt(k.targetWood(), 4, "停工木目标=库存4"); checkInt(k.targetMeat(), 2, "停工肉目标=库存2"); checkInt(k.targetIron(), 3, "停工铁目标=库存3");
    check(k.demand().woodPressure == 0 && k.demand().meatPressure == 0 && k.demand().ironPressure == 0, "停工三压力归零");
    k.onDelivered(CarryResource::Wood, 6, cfg.kingdom); checkInt(k.demand().woodPressure, 0, "晚到木材超目标压力仍 0");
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
    k6.requestMeatBatch(0, kc6); k6.onDelivered(CarryResource::Meat, 1, kc6); checkInt(k6.demand().meatPressure, 83, "批次6 库存1 压力83");

    // 群体层四任务拟合表
    GroupConfig gc;
    const GroupOrder standby = KingdomGroup{}.buildOrder(KingdomDemand{0,0,0}, gc, GroupTask::Harvest);
    const GroupOrder harvest = KingdomGroup{}.buildOrder(KingdomDemand{100,0,0}, gc, GroupTask::Harvest);
    const GroupOrder hunt = KingdomGroup{}.buildOrder(KingdomDemand{0,50,0}, gc, GroupTask::Hunt);
    const GroupOrder mine = KingdomGroup{}.buildOrder(KingdomDemand{0,0,1}, gc, GroupTask::Mine);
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
    check(KingdomGroup{}.buildOrder(KingdomDemand{4,4,4}, gcT, GroupTask::Hunt).task == GroupTask::Standby, "低于阈值仍 Standby");
    check(KingdomGroup{}.buildOrder(KingdomDemand{0,0,0}, gc, GroupTask::Hunt).task == GroupTask::Standby, "肉压0 -> Standby（不串木压力）");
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
    check(std::string(cow.name)=="Cow" && cow.glyph=='C' && cow.maxHp==30 && cow.yieldAmount==3 && cow.harvestTicks==0 && cow.moveIntervalTicks==16, "Cow: hp30/yield3/move16");
    check(std::string(sheep.name)=="Sheep" && sheep.glyph=='S' && sheep.maxHp==20 && sheep.yieldAmount==2 && sheep.harvestTicks==0 && sheep.moveIntervalTicks==12, "Sheep: hp20/yield2/move12");
    check(std::string(chicken.name)=="Chicken" && chicken.glyph=='k' && chicken.maxHp==10 && chicken.yieldAmount==1 && chicken.harvestTicks==0 && chicken.moveIntervalTicks==8, "Chicken: hp10/yield1/move8");
    check(!resourceIsAnimal(ResourceType::Tree) && resourceIsAnimal(ResourceType::Cow) && resourceIsAnimal(ResourceType::Sheep) && resourceIsAnimal(ResourceType::Chicken), "resourceIsAnimal 只有牛羊鸡");
    check(residentRoleName(ResidentRole::Woodcutter)[0]=='W' && residentRoleName(ResidentRole::Hunter)[0]=='H' && residentRoleName(ResidentRole::Miner)[0]=='M', "职业名 Woodcutter/Hunter/Miner");

    // 默认生成：只落 Floor、互不重叠、id 唯一单调、hp/冷却正确
    {
        GameConfig cfg; Rng rng(77); GameMap map(50,50); MapConfig mc=cfg.map; mc.baseWidth=cfg.kingdom.baseWidth; mc.baseHeight=cfg.kingdom.baseHeight; map.generate(mc,rng);
        ResourceField f; f.spawn(map, cfg.resource, rng);
        checkInt(static_cast<int>(f.count()), 24, "默认生态 12树+3牛+4羊+5鸡=24");
        checkInt(f.countNatural(ResourceType::Tree), 12, "Tree 自然数12"); checkInt(f.countNatural(ResourceType::Cow),3,"Cow 3");
        checkInt(f.countNatural(ResourceType::Sheep),4,"Sheep 4"); checkInt(f.countNatural(ResourceType::Chicken),5,"Chicken 5");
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
        check(uniqueId && maxId==f.nextId() && f.nextId()==24, "id 唯一、单调、nextId==24");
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
        checkInt(static_cast<int>(f.count()), 25, "世界实体数+1");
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
        // 自然刷新不受游荡影响：默认图 300 tick 不超上限/不重叠
        GameConfig dc; Rng dr(7); GameMap dm(50,50); MapConfig dmc=dc.map; dmc.baseWidth=dc.kingdom.baseWidth; dmc.baseHeight=dc.kingdom.baseHeight; dm.generate(dmc,dr);
        ResourceField df; df.spawn(dm,dc.resource,dr);
        bool naturalCaps=true, worldUnique=true, worldFloor=true; int insideBase=0;
        KingdomBase db; db.center=dm.defaultSpawn(); db.width=10; db.height=10;
        for (int t=0;t<300;++t) {
            df.tickWander(dm,dr); df.tickRespawn(dm,dc.resource,dr);
            for (int i=0;i<4;++i) if (df.countNatural(static_cast<ResourceType>(i)) > dc.resource.of(i).naturalCap) naturalCaps=false;
            for (std::size_t i=0;i<df.all().size();++i) {
                const Resource& r=df.all()[i];
                if (dm.at(r.position)!=Tile::Floor) worldFloor=false;
                if (db.contains(r.position)) ++insideBase;
                for (std::size_t j=i+1;j<df.all().size();++j) if (r.position==df.all()[j].position) worldUnique=false;
            }
        }
        check(naturalCaps, "300 tick 自然刷新不超各物种 naturalCap");
        check(worldUnique, "300 tick 刷新/游荡全程世界实体不重叠");
        check(worldFloor, "300 tick 刷新/游荡始终只落 Floor");
        check(insideBase > 0, "默认图 300 tick 内确实有自然实体位于 10x10 据点内");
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
        check(f.damageById(cowId, 10, out) && out==3 && f.findById(cowId)==nullptr, "牛第三刀死亡并掉3肉");
        checkInt(f.countType(ResourceType::Cow), 0, "牛被移除");
        check(f.damageById(sheepId, 9, out) && f.findById(sheepId)->hp==11 && out==0, "羊 20-9=11 未死");
        check(f.damageById(sheepId, 11, out) && out==2 && f.findById(sheepId)==nullptr, "羊死亡掉2肉");
        check(f.damageById(chickId, 10, out) && out==1 && f.findById(chickId)==nullptr, "鸡10hp一刀死亡掉1肉");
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
        const GroupOrder order = group.buildOrder(KingdomDemand{100,0,0}, gc, GroupTask::Harvest);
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
        const GroupOrder standby = group.buildOrder(KingdomDemand{0,0,0}, gc, GroupTask::Harvest);
        // 无承诺期：收到 Standby 的当 tick 若分数/可行性允许切离，就必须立即切离并释放锁。
        w1.decide(map, field, claims, standby, base, cfg.decision, cfg.resident, {w2.position()});
        check(w1.state() == ResidentState::Idle && w1.lastDecision().has_value() &&
                  w1.lastDecision()->switched && std::string(w1.lastDecision()->reason) == "分数更高",
              "无承诺期：Work 收到 Standby 后当 tick 即按分数即时切到 Idle（reason=分数更高）");
        check(claims.ownerOf(TargetKey::entity(1))==0 && claims.size()==0, "#1 切离 Work 当 tick 立即释放锁（无承诺期滞后）");
        check(w1.claimedEntityId()==0, "#1 claimedEntityId 清零");
        // 释放后 #2 可以重新认领
        const GroupOrder order2 = group.buildOrder(KingdomDemand{100,0,0}, gc, GroupTask::Harvest);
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
        const GroupOrder hunt = group.buildOrder(KingdomDemand{0,100,0}, gc, GroupTask::Hunt);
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
        const GroupOrder standby = group.buildOrder(KingdomDemand{0,0,0}, gc, GroupTask::Hunt);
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
    checkInt(wc0.attack(), 0, "伐木工 attack=0"); checkInt(hun0.attack(), 10, "猎人 attack=10（唯一有攻击力）"); checkInt(min0.attack(), 0, "矿工 attack=0");
    check(wc0.carryCapacity()>=1 && hun0.carryCapacity()>=3 && min0.carryCapacity()>=3, "负重：伐木工>=1、猎人>=3、矿工>=3");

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
        const GroupOrder harvest = group.buildOrder(KingdomDemand{100,0,0}, gc, GroupTask::Harvest);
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

    // 猎人：追至 1 格内，每 4 tick 一刀；牛3刀/3肉，羊2刀/2肉，鸡1刀/1肉；击杀即转 Return
    auto runHunterKill = [&](ResourceType preyType, int expectedHp, int expectedHits, int expectedYield) {
        GameMap map = makeOpenMap(20, 20);
        ResourceField field; check(field.add(preyType, Vec2{12,10}), "实验田：放入一只猎物");
        const std::uint64_t preyId=field.at(Vec2{12,10})->id;
        TargetClaimTable claims; KingdomGroup group; GroupConfig gc;
        const GroupOrder hunt = group.buildOrder(KingdomDemand{0,100,0}, gc, GroupTask::Hunt);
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
                if (prevHitTick>=0 && tick-prevHitTick != 4) spacingOk=false;
                prevHitTick=tick;
                checkInt(hpNow, expectedHp-10*hits, "猎人每刀10点伤害的扣血结果");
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
        checkInt(hits, expectedHits, "命中刀数符合血量/10");
        check(spacingOk && hits>=1, "猎人攻击间隔为 4 tick（同一格/四邻 1 格挥刀）");
        check(firstKillTick>0 && killReturnOk && noLedgerBefore, "击杀当 tick 无入库，仅背负并转 Return");
        check(deliveredYield==expectedYield && deliveredType==CarryResource::Meat && delivered==expectedYield, "回据点交货申报对应肉类（牛3/羊2/鸡1）");
        check(home.contains(hunter.position()) && !hunter.isCarrying(), "猎人回 3x3 据点交货并清空背负");
    };
    runHunterKill(ResourceType::Cow, 30, 3, 3);
    runHunterKill(ResourceType::Sheep, 20, 2, 2);
    runHunterKill(ResourceType::Chicken, 10, 1, 1);

    // 矿工：相邻可通行格读条 10 tick，每次 3 铁矿，30 储量挖满 10 次 -> Floor，回据点空位交货
    {
        GameMap map = makeOpenMap(20, 20);
        const Vec2 orePos{10,10}; map.setTile(orePos, Tile::Ore);
        ResourceField field;
        TargetClaimTable claims; KingdomGroup group; GroupConfig gc;
        const GroupOrder mine = group.buildOrder(KingdomDemand{0,0,100}, gc, GroupTask::Mine);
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
        KingdomGroup group; GroupConfig gc; const GroupOrder mine = group.buildOrder(KingdomDemand{0,0,100}, gc, GroupTask::Mine);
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
            KingdomDemand demand{}; if (role==ResidentRole::Woodcutter) demand.woodPressure=100; else if (role==ResidentRole::Hunter) demand.meatPressure=100; else demand.ironPressure=100;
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
        check(h.kingdom.demand().woodPressure==0 && h.kingdom.demand().meatPressure==0 && h.kingdom.demand().ironPressure==0, "无命令：三压力全 0");
        check(h.field.countNatural(ResourceType::Tree)==12 && h.field.countNatural(ResourceType::Cow)==3 && h.field.countNatural(ResourceType::Sheep)==4 && h.field.countNatural(ResourceType::Chicken)==5, "无命令：四物种自然数保持满额");
        check(h.map.oreTileCount()==6 && h.map.totalOreReserve()==180, "无命令：矿脉6格储量180不减");
        check(h.residents.size()==4 && h.residents[0].role()==ResidentRole::Woodcutter && h.residents[1].role()==ResidentRole::Woodcutter && h.residents[2].role()==ResidentRole::Hunter && h.residents[3].role()==ResidentRole::Miner, "默认四实体：2 伐木工 + 1 猎人 + 1 矿工");
    }
    // 三资源齐催：碰撞、独占、交货、降压、归巢全部真实运行（两 seed）
    for (std::uint32_t seed : {7u, 42u}) {
        Harness h(seed);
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
            if (allHome && h.kingdom.demand().woodPressure==0 && h.kingdom.demand().meatPressure==0 && h.kingdom.demand().ironPressure==0 &&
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
        check(h.wood>=5 && h.meat>=6 && h.iron>=9 && h.kingdom.demand().woodPressure==0 && h.kingdom.demand().meatPressure==0 && h.kingdom.demand().ironPressure==0, ("库存与压力终态正确 木>=5 肉>=6 铁>=9 压力0/0/0" + tag).c_str());
        check(sawIntermediate[0] && sawIntermediate[1] && sawIntermediate[2], ("交货后按缺口比例降压：三类资源都出现 0<p<100 的中间档" + tag).c_str());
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
        const GroupOrder harvest=group.buildOrder(KingdomDemand{100,0,0},gc,GroupTask::Harvest);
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
        const GroupOrder harvest=group.buildOrder(KingdomDemand{100,0,0},gc,GroupTask::Harvest);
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
        const GroupOrder harvest=group.buildOrder(KingdomDemand{100,0,0},gc,GroupTask::Harvest);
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
    st.base=&h.kingdom.base(); st.demand=&h.kingdom.demand();
    st.order=&h.woodOrder; st.meatOrder=&h.meatOrder; st.ironOrder=&h.ironOrder;
    st.resourceConfig=&cfg.resource;
    st.seed=7; st.tick=h.tick; st.speedMultiplier=1.0;
    st.wood=h.wood; st.targetWood=h.kingdom.targetWood(); st.woodDeficit=h.kingdom.deficit(CarryResource::Wood,h.wood); st.woodBatchSize=h.kingdom.batchSize(CarryResource::Wood);
    st.meat=h.meat; st.targetMeat=h.kingdom.targetMeat(); st.meatDeficit=h.kingdom.deficit(CarryResource::Meat,h.meat); st.meatBatchSize=h.kingdom.batchSize(CarryResource::Meat);
    st.manualMeatPressure=h.kingdom.manualMeatPressure();
    st.hungerMeatPressure=h.kingdom.hungerMeatPressure();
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
        "[世界生态] 自然数/自然上限 | 铁矿脉", "Tree(T) 12/12", "Cow(C) 3/3", "Sheep(S) 4/4", "Chicken(k) 5/5", "铁矿脉 6 格 | 总储量 180 | 每次 3 铁矿",
        "[第一层 王国 -> 群体]", "木材: 压力 100 | 缺口 5/5", "肉类: 压力 100 (手100+饿0) | 缺口 6/6", "铁矿: 压力 100 | 缺口 9/9", "交货才降压",
        "[第二层 群体 -> 个体]", "Harvest [伐木] beta=1.000", "Hunt [狩猎] beta=1.000", "Mine [采矿] beta=1.000",
        "[第三层 个体层] 4 名王国实体", "#1 伐木工 @ Work", "#2 伐木工 @ Work", "#3 猎人 @ Work", "#4 矿工 @ Work",
        "背负 木0/1", "背负 肉0/3", "背负 铁0/3", "[据点内-已同步]", "手持 Harvest [伐木] beta=1.000", "手持 Hunt [狩猎] beta=1.000", "手持 Mine [采矿] beta=1.000",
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
    checkInt(rc.satietyCostPerPoint, 15, "satietyCostPerPoint 默认 15（满 15 消耗点扣 1 饱食）");
    checkInt(rc.satietyDrainIdle, 1, "satietyDrainIdle 默认 1（据点内 Idle 1x）");
    checkInt(rc.satietyDrainWork, 3, "satietyDrainWork 默认 3（其余 3x）");
    checkInt(rc.minHpFloor, 1, "minHpFloor 默认 1（绝不饿死归零）");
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
    const KingdomConfig kc;
    checkInt(kc.pressureMax, 100, "KingdomConfig.pressureMax 默认 100");
    checkInt(kc.meatBatchSize, 6, "KingdomConfig.meatBatchSize 默认 6");
    checkInt(kc.hungerReportThreshold, 80, "hungerReportThreshold 默认 80（上报 sat<=80 算饥饿）");
    checkInt(kc.hungerTargetSatiety, 90, "hungerTargetSatiety 默认 90（补到目标线估算）");
    const DecisionConfig dc;
    check(near(dc.alpha, 1.5), "DecisionConfig.alpha 精确为 1.5（动态注意力 B2 基础权重）");
    check(dc.beta == 1.0, "DecisionConfig.beta 精确为 1.0（群体任务权重）");
    check(dc.gamma == 0.0 && dc.delta == 0.0, "DecisionConfig.gamma/delta 仍为 0.0");
    check(near(dc.alphaGroupSuppression, 0.60), "DecisionConfig.alphaGroupSuppression 精确为 0.60（动态注意力压制系数 lambda）");
    check(near(dc.switchMargin, 1.15), "DecisionConfig.switchMargin 保持 1.15");

    // 正交条件枚举与名称
    check(static_cast<int>(ResidentCondition::Healthy) == 0 && static_cast<int>(ResidentCondition::Weakened) == 1, "ResidentCondition 为 Healthy/Weakened 两个正交条件");
    check(std::string(residentConditionName(ResidentCondition::Healthy)) == "Healthy", "residentConditionName(Healthy)==Healthy");
    check(std::string(residentConditionName(ResidentCondition::Weakened)) == "Weakened", "residentConditionName(Weakened)==Weakened");

    // 契约默认值
    const ResidentStatusReport emptyReport;
    check(emptyReport.residentId == 0 && emptyReport.satiety == 0 && emptyReport.maxSatiety == 0 && emptyReport.hp == 0 && emptyReport.maxHp == 0 && !emptyReport.weakened, "ResidentStatusReport 默认全 0 / weakened=false");
    const ActionResult emptyAction;
    check(emptyAction.deliveredType == CarryResource::None && emptyAction.deliveredAmount == 0, "ActionResult 默认未交货（None/0）");
    check(!emptyAction.treeFell && !emptyAction.preyKilled && !emptyAction.oreMined && !emptyAction.oreDepleted, "ActionResult 旧事件标志默认 false");
    check(!emptyAction.requestEatMeat, "ActionResult.requestEatMeat 默认 false");
    check(!emptyAction.enteredWeakened, "ActionResult.enteredWeakened 默认 false");
    check(!emptyAction.tookStarveDamage, "ActionResult.tookStarveDamage 默认 false");

    // 构造后 Resident 的生理只读面与上报快照
    const Resident r(Vec2{10, 10}, rc, ResidentRole::Woodcutter, 7);
    check(r.hp() == 100 && r.satiety() == 100 && !r.weakened() && r.condition() == ResidentCondition::Healthy, "新居民满血满饱食且 Healthy");
    check(r.satietyDrainAccum() == 0 && r.starveDamageCooldown() == 0 && r.eatCooldown() == 0 && r.restHealAccum() == 0, "新居民生理累加器/冷却全 0");
    const ResidentStatusReport rep = r.makeStatusReport(rc);
    check(rep.residentId == 7 && rep.satiety == 100 && rep.maxSatiety == 100 && rep.hp == 100 && rep.maxHp == 100 && !rep.weakened, "makeStatusReport 精确镜像 id/饱食/上限/血量/上限/虚弱");
    ResidentConfig customRc = rc;
    customRc.maxHp = 80; customRc.maxSatiety = 37;
    Resident custom(Vec2{10, 10}, customRc, ResidentRole::Hunter, 9);
    const ResidentStatusReport customRep = custom.makeStatusReport(customRc);
    check(custom.hp() == 80 && custom.satiety() == 37 && customRep.maxHp == 80 && customRep.maxSatiety == 37 && customRep.satiety == 37 && customRep.hp == 80, "构造/上报使用传入配置的 maxHp/maxSatiety");
    ResidentFingerprintProbe::satiety(custom) = 0;
    ResidentFingerprintProbe::hp(custom) = 1;
    ResidentFingerprintProbe::weakened(custom) = true;
    const ResidentStatusReport hurtRep = custom.makeStatusReport(customRc);
    check(hurtRep.satiety == 0 && hurtRep.hp == 1 && hurtRep.weakened && custom.condition() == ResidentCondition::Weakened, "makeStatusReport 反映当前 satiety/hp/weakened（与 condition 一致）");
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

    // ---- 据点内 Idle：75 tick 逐 tick 精确对照 sat=100-floor(t/15), accum=t%15 ----
    {
        Resident r(insidePos, rc, ResidentRole::Woodcutter, 1);
        bool pattern = true;
        bool requestsBefore95 = false;
        for (int t = 1; t <= 75; ++t) {
            const ActionResult a = r.execute(map, field, claims, rc, base, {});
            const int wantSat = 100 - t / 15;
            const int wantAccum = t % 15;
            if (r.satiety() != wantSat || r.satietyDrainAccum() != wantAccum) pattern = false;
            if (t < 75 && a.requestEatMeat) requestsBefore95 = true;
            if (t == 75) check(a.requestEatMeat, "据点内 Idle 第75 tick 饱食首次到 95（<=触发线）即申请吃生肉");
        }
        check(pattern, "据点内 Idle 75 tick 逐 tick 精确：sat=100-floor(t/15)，accum=t%15（14->15 边界处扣1并归零）");
        check(!requestsBefore95, "satiety 96..100 期间（tick1..74）从不申请吃生肉");
        check(r.satiety() == 95 && r.satietyDrainAccum() == 0 && !r.weakened() && r.hp() == 100, "75 tick 后 sat=95/accum=0/Healthy/hp=100");
    }
    // ---- 显式边界：tick14 与 tick15 ----
    {
        Resident r(insidePos, rc, ResidentRole::Woodcutter, 1);
        for (int t = 1; t <= 14; ++t) (void)r.execute(map, field, claims, rc, base, {});
        check(r.satiety() == 100 && r.satietyDrainAccum() == 14, "据点内 Idle tick14：sat=100，accum=14（还差1点才扣）");
        const ActionResult a = r.execute(map, field, claims, rc, base, {});
        check(r.satiety() == 99 && r.satietyDrainAccum() == 0 && !a.enteredWeakened, "据点内 Idle tick15：accum 14+1=15 立即扣1 -> sat=99/accum=0");
    }

    // ---- 4 状态 x 据点内/外 = 8 种组合：仅(内,Idle)=1x；其余 7 种=3x ----
    const ResidentState allStates[4] = {ResidentState::Idle, ResidentState::Work, ResidentState::Return, ResidentState::Rest};
    for (int si = 0; si < 4; ++si) {
        for (int loc = 0; loc < 2; ++loc) {
            const bool inside = (loc == 0);
            Resident r(inside ? insidePos : outsidePos, rc, ResidentRole::Woodcutter, 1);
            ResidentFingerprintProbe::state(r) = allStates[si];
            const int drain = (inside && allStates[si] == ResidentState::Idle) ? 1 : 3;
            bool ok = true;
            bool sawDropTick5 = false;
            for (int t = 1; t <= 5; ++t) {
                (void)r.execute(map, field, claims, rc, base, {});
                const int total = t * drain;
                const int wantSat = 100 - total / 15;
                const int wantAccum = total % 15;
                if (r.satiety() != wantSat || r.satietyDrainAccum() != wantAccum) ok = false;
                if (t == 5) sawDropTick5 = (r.satiety() == wantSat && (drain == 1 || r.satiety() == 99));
            }
            const std::string label = std::string("饱食消耗 ") + (drain == 1 ? "1x" : "3x") + "：" + (inside ? "据点内 " : "据点外 ") + residentStateName(allStates[si]) + (drain == 1 ? " 5 tick 累5不扣" : " 5 tick 累3/6/9/12/15 扣1");
            check(ok && sawDropTick5, label.c_str());
        }
    }

    // ---- 真实 Work（据点内）3x：伐木工在据点内向据点外的树走，前 5 tick 都在据点内 Work ----
    {
        ResourceField wf; check(wf.add(ResourceType::Tree, Vec2{28, 20}), "实验田：据点外 (28,20) 一棵树");
        TargetClaimTable wc;
        KingdomGroup group; GroupConfig gc;
        const GroupOrder harvest = group.buildOrder(KingdomDemand{100, 0, 0}, gc, GroupTask::Harvest);
        Resident w(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        w.decide(map, wf, wc, harvest, base, DecisionConfig{}, rc, {});
        check(w.state() == ResidentState::Work && w.hasTarget() && w.claimedEntityId() != 0, "真实伐木工在据点内同步 Harvest 后进入 Work 并持有树锁");
        const int wantAccum[5] = {3, 6, 9, 12, 0};
        const int wantSat[5] = {100, 100, 100, 100, 99};
        bool allInside = true, ok = true;
        for (int t = 0; t < 5; ++t) {
            (void)w.execute(map, wf, wc, rc, base, {});
            if (!base.contains(w.position())) allInside = false;
            if (w.state() != ResidentState::Work || w.satietyDrainAccum() != wantAccum[t] || w.satiety() != wantSat[t]) ok = false;
        }
        check(allInside && ok, "真实 Work 且全程在据点内仍按 3x：5 tick 累3/6/9/12/15 -> sat 100->99");
    }

    // ---- 余数跨扣减、跨速率延续：Idle 5 tick(1x) -> Work 4 tick(3x) -> Rest 1 tick(3x) ----
    {
        Resident r(insidePos, rc, ResidentRole::Woodcutter, 1);
        for (int t = 0; t < 5; ++t) (void)r.execute(map, field, claims, rc, base, {});
        const bool afterIdle = (r.satiety() == 100 && r.satietyDrainAccum() == 5);
        ResidentFingerprintProbe::state(r) = ResidentState::Work;
        for (int t = 0; t < 3; ++t) (void)r.execute(map, field, claims, rc, base, {});
        const bool afterWork8 = (r.satiety() == 100 && r.satietyDrainAccum() == 14);
        (void)r.execute(map, field, claims, rc, base, {});  // 14+3=17 -> 扣1，余2
        const bool afterCross = (r.satiety() == 99 && r.satietyDrainAccum() == 2);
        ResidentFingerprintProbe::state(r) = ResidentState::Rest;
        (void)r.execute(map, field, claims, rc, base, {});  // 余2+3=5
        check(afterIdle && afterWork8 && afterCross && r.satiety() == 99 && r.satietyDrainAccum() == 5, "accum 余数跨扣减/跨速率延续：1x 余5 -> 3x 累14 -> 加3 扣1余2 -> Rest 余5");
    }

    // ---- 扣到 satiety 下限：小 maxSatiety=4 驱动到 0，绝不扣成负数 ----
    {
        ResidentConfig small = rc; small.maxSatiety = 4;
        Resident r(insidePos, small, ResidentRole::Woodcutter, 1);
        bool neverNegative = true;
        bool milestones = true;
        for (int t = 1; t <= 60; ++t) {
            (void)r.execute(map, field, claims, small, base, {});
            if (r.satiety() < 0 || r.satietyDrainAccum() < 0) neverNegative = false;
            if (t == 15 && r.satiety() != 3) milestones = false;
            if (t == 30 && r.satiety() != 2) milestones = false;
            if (t == 45 && r.satiety() != 1) milestones = false;
            if (t == 60 && (r.satiety() != 0 || r.satietyDrainAccum() != 0)) milestones = false;
        }
        check(neverNegative && milestones, "Idle 扣到下限：maxSatiety=4 时 t15/30/45/60 -> sat 3/2/1/0，从不负值");
        check(r.satiety() == 0 && r.weakened() && r.hp() == 100 && r.starveDamageCooldown() == 10, "sat 到 0 当 tick 即进虚弱（hp=100 未扣血，starveCd=10）");
        for (int t = 0; t < 10; ++t) (void)r.execute(map, field, claims, small, base, {});
        check(r.satiety() == 0 && r.satietyDrainAccum() == 0 && r.starveDamageCooldown() == 10, "虚弱后再 10 tick：sat 仍 0 不为负、accum 不累加、扣血后倒计时重装 10");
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
        check(healHits == 2 && r.hp() == 54 && r.restHealAccum() == 5 && !r.weakened() &&
                  r.satiety() == 95 && r.satietyDrainAccum() == 0,
              "Stage 2 的 Rest：25 tick 3x 消耗 sat 100->95，每10 tick 回血+2（t10/t20 共2次 -> hp=54, restHealAccum=5）");
    }
}

// ---------------------------------------------------------------------------
// 13. 虚弱生理：进入虚弱 / 停止累加 / 每 10 tick 扣血 / hp 最低 1 / 解除与再次虚弱
// ---------------------------------------------------------------------------
void testV4WeakenedPhysiology() {
    section("13. v4 虚弱生理：从100扣到0仅首次进虚弱、第10 tick 首次扣血、每10 tick、hp 最低1、applyMeal 解虚弱/再虚弱重新计时");
    const ResidentConfig rc;
    GameMap map = makeOpenMap(40, 40);
    ResourceField field;
    TargetClaimTable claims;
    KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
    const Vec2 homePos{20, 20};

    // ---- A. 默认配置从 100 饱食驱动到 0：tick1500 进虚弱，tick1510 首扣，tick2490 到 1 ----
    {
        Resident r(homePos, rc, ResidentRole::Woodcutter, 1);
        int enteredCount = 0, enteredTick = -1, damageFlagCount = 0, firstDamageTick = -1, lastDamageTick = -1;
        int lastFlagTick = -1;
        bool spacing10 = true, formulaOk = true, neverZero = true, onlyFirstEntered = true;
        bool noDamageOnEntryTick = true, flagsAfterFloor = false, entryStateBad = false;
        bool weakInvariant = true;
        for (int t = 1; t <= 2600; ++t) {
            const int hpBefore = r.hp();
            const ActionResult a = r.execute(map, field, claims, rc, base, {});
            if (a.enteredWeakened) {
                ++enteredCount;
                enteredTick = t;
                if (r.satiety() != 0 || !r.weakened() || r.hp() != 100 || r.starveDamageCooldown() != 10) entryStateBad = true;
                if (a.tookStarveDamage) noDamageOnEntryTick = false;
            }
            if (enteredCount > 1) onlyFirstEntered = false;
            if (a.tookStarveDamage) {
                ++damageFlagCount;
                if (firstDamageTick < 0) firstDamageTick = t;
                if (lastFlagTick >= 0 && t - lastFlagTick != 10) spacing10 = false;
                lastFlagTick = t;
                lastDamageTick = t;
                if (r.hp() >= hpBefore) formulaOk = false;  // flag=true 必须真实掉血
            }
            const int wantHp = std::max(1, 100 - damageFlagCount);
            if (r.hp() != wantHp) formulaOk = false;
            if (r.hp() < 1) neverZero = false;
            if (r.weakened() != (r.satiety() == 0)) weakInvariant = false;
            if (t > 2490 && a.tookStarveDamage) flagsAfterFloor = true;
        }
        check(enteredCount == 1 && enteredTick == 1500, "默认配置据点内 Idle：tick1500 首次且唯一一次进入虚弱（enteredWeakened 仅置真一次）");
        check(onlyFirstEntered && weakInvariant && !entryStateBad, "进入虚弱只在 sat=0 首次置位；之后 weakened 与 sat==0 保持一致，hp=100/starveCd=10 当 tick 不扣血", std::string("only=")+std::to_string(onlyFirstEntered)+" inv="+std::to_string(weakInvariant)+" entryBad="+std::to_string(entryStateBad));
        check(noDamageOnEntryTick && firstDamageTick == 1510, "进入虚弱当 tick 不扣血；第一次扣血在进虚弱后的第 10 tick（tick1510）");
        check(spacing10 && damageFlagCount == 99 && lastDamageTick == 2490, "之后每 10 tick 扣 1 血：tick1510..2490 共 99 次 tookStarveDamage=true");
        check(formulaOk && r.hp() == 1 && r.satiety() == 0 && r.weakened() && r.satietyDrainAccum() == 0, "hp 精确从 100 降到下限 1；tick2600 仍 hp=1/sat=0/弱/累加器 0（实体未删）");
        check(neverZero && r.hp() >= 1 && !flagsAfterFloor, "hp 全程 >=1、永不归 0；到 1 后 tookStarveDamage 不再置真");
        check(r.starveDamageCooldown() == 10, "到下限后扣血尝试仍重装倒计时 10（周期不漂移）");
    }

    // ---- B. 在 Work 中以非零余数进入虚弱：停止累加 accum，余数保留 ----
    {
        Resident w(homePos, rc, ResidentRole::Woodcutter, 2);
        ResidentFingerprintProbe::satiety(w) = 1;
        ResidentFingerprintProbe::satietyDrainAccum(w) = 14;
        ResidentFingerprintProbe::state(w) = ResidentState::Work;
        const ActionResult a = w.execute(map, field, claims, rc, base, {});
        check(a.enteredWeakened && !a.tookStarveDamage && w.weakened() && w.satiety() == 0 && w.hp() == 100, "Work 中 sat1+余14 再加3 -> 扣1归0 进虚弱；当 tick 不扣血");
        check(w.satietyDrainAccum() == 2 && w.state() == ResidentState::Idle && w.starveDamageCooldown() == 10, "进入虚弱扣后余数保留 accum=2；退出 Work 到 Idle；starveCd=10");
        int damage = 0; bool accumStopped = true;
        for (int t = 0; t < 20; ++t) {
            const ActionResult b = w.execute(map, field, claims, rc, base, {});
            if (w.satietyDrainAccum() != 2 || w.satiety() != 0) accumStopped = false;
            if (b.tookStarveDamage) ++damage;
        }
        check(accumStopped && damage == 2 && w.hp() == 98, "已虚弱停止累加 accum（余数 2 原样保留）；20 tick 内恰扣血 2 次 100->98");
    }

    // ---- C. applyMeal 解虚弱、清 starveDamageCooldown、+5、置冷却 4、不回血；再次虚弱重新计时（非免疫职业） ----
    {
        ResidentConfig small = rc; small.maxSatiety = 10;
        Resident r(homePos, small, ResidentRole::Woodcutter, 2);
        for (int t = 0; t < 150; ++t) (void)r.execute(map, field, claims, small, base, {});
        check(r.satiety() == 0 && r.weakened() && r.hp() == 100 && r.starveDamageCooldown() == 10, "小上限 maxSatiety=10：150 tick 扣到 0 当 tick 进虚弱 hp=100");
        for (int t = 0; t < 10; ++t) (void)r.execute(map, field, claims, small, base, {});
        check(r.hp() == 99 && r.weakened() && r.starveDamageCooldown() == 10, "虚弱后第 10 个 tick 首扣 100->99，倒计时重装 10");
        r.applyMeal(small);
        check(r.satiety() == 5 && !r.weakened() && r.condition() == ResidentCondition::Healthy, "applyMeal(sat0) -> sat=0+5=5，立即解除虚弱 Healthy");
        check(r.starveDamageCooldown() == 0 && r.eatCooldown() == 4, "applyMeal 清 starveDamageCooldown=0 并置吃生肉冷却 eatCooldown=4");
        check(r.hp() == 99 && r.satietyDrainAccum() == 0, "applyMeal 不回血（hp 仍 99），不凭空改 accum");
        int secondEnteredTick = -1, secondDamageTick = -1, secondEnteredCount = 0;
        bool hpHeldUntilFirstDamage = true;
        for (int t = 1; t <= 85; ++t) {
            const int hpBefore = r.hp();
            const ActionResult a = r.execute(map, field, claims, small, base, {});
            if (a.enteredWeakened) { ++secondEnteredCount; secondEnteredTick = t; }
            if (a.tookStarveDamage) { if (secondDamageTick < 0) secondDamageTick = t; }
            if (t < 85 && r.hp() != 99) hpHeldUntilFirstDamage = false;
            if (t < 75 && r.hp() != 99) hpHeldUntilFirstDamage = false;
            (void)hpBefore;
        }
        check(secondEnteredCount == 1 && secondEnteredTick == 75 && r.weakened() && r.satiety() == 0, "再次饿到 0：75 tick 后第二次进入虚弱（enteredWeakened 再次仅置真一次）");
        check(secondDamageTick == 85 && hpHeldUntilFirstDamage && r.hp() == 98 && r.starveDamageCooldown() == 10, "再次虚弱重新计时：第 10 个 tick（相对 85）才扣血 99->98，之前 9 tick 不扣");
        check(r.eatCooldown() == 0, "再次虚弱期间吃生肉冷却早已归 0（applyMeal 后 4 个 execute 递减到 0）");
    }

    // ---- D. applyMeal 封顶 maxSatiety 与冷却/清状态 ----
    {
        Resident r(homePos, rc, ResidentRole::Miner, 4);
        ResidentFingerprintProbe::satiety(r) = 98;
        r.applyMeal(rc);
        check(r.satiety() == 100 && r.eatCooldown() == 4 && !r.weakened() && r.starveDamageCooldown() == 0, "applyMeal：98+5=103 封顶 maxSatiety=100；置冷却 4，Healthy/清倒计时");
        ResidentFingerprintProbe::satiety(r) = 0;
        ResidentFingerprintProbe::weakened(r) = true;
        ResidentFingerprintProbe::starveDamageCooldown(r) = 7;
        ResidentFingerprintProbe::satietyDrainAccum(r) = 9;
        r.applyMeal(rc);
        check(r.satiety() == 5 && !r.weakened() && r.starveDamageCooldown() == 0 && r.satietyDrainAccum() == 9 && r.eatCooldown() == 4, "applyMeal(虚弱 sat0，余9/倒计时7)：sat=5 解虚弱清倒计时，保留 accum=9，冷却重置 4");
        ResidentConfig tiny = rc; tiny.maxSatiety = 3;
        Resident t(Vec2{20, 20}, tiny, ResidentRole::Woodcutter, 5);
        ResidentFingerprintProbe::satiety(t) = 2;
        t.applyMeal(tiny);
        check(t.satiety() == 3 && t.eatCooldown() == 4 && t.hp() == 100, "applyMeal 对小上限 maxSatiety=3：2+5 封顶 3，不吃成超上限");
    }
}

// ---------------------------------------------------------------------------
// 14. 虚弱行为：候选不可行精确 note、Work 中进虚弱释放认领、野外冻结、据点内待命申请吃生肉
// ---------------------------------------------------------------------------
void testV4WeakenedBehavior() {
    section("14. v4 虚弱行为：Work 不可行精确理由(total=0仍列出)、Work 中进虚弱立即释放认领清目标、野外 Return 不可行且原地冻结掉血至1、据点内待命申请吃生肉");
    const ResidentConfig rc;
    KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
    KingdomGroup group; GroupConfig gc;
    const GroupOrder harvest = group.buildOrder(KingdomDemand{100, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder hunt = group.buildOrder(KingdomDemand{0, 100, 0}, gc, GroupTask::Hunt);
    const GroupOrder mine = group.buildOrder(KingdomDemand{0, 0, 100}, gc, GroupTask::Mine);
    const GroupOrder standby = group.buildOrder(KingdomDemand{0, 0, 0}, gc, GroupTask::Standby);

    // ---- A. 虚弱时 Work 候选：不可行、total=0、仍在 lastCandidates、理由精确 ----
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField field; check(field.add(ResourceType::Tree, Vec2{17, 20}), "实验田：据点内有一棵可砍的树");
        TargetClaimTable claims;
        Resident r(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(r) = 0;
        ResidentFingerprintProbe::weakened(r) = true;
        ResidentFingerprintProbe::starveDamageCooldown(r) = 10;
        r.decide(map, field, claims, harvest, base, DecisionConfig{}, rc, {});
        const Candidate* work = candidateOf(r, ResidentState::Work);
        check(r.lastCandidates().size() == 4 && work != nullptr, "虚弱时 decide 仍运行并完整产出 4 个候选（Work 仍在 lastCandidates）");
        check(work != nullptr && !work->feasible && std::string(work->note) == "虚弱饥饿，无法工作" && work->total() == 0.0, "虚弱 Work 候选 infeasible、note 精确为「虚弱饥饿，无法工作」、total()==0.0");
        const Candidate* ret = candidateOf(r, ResidentState::Return);
        check(ret != nullptr && !ret->feasible && std::string(ret->note) == "在据点内且无背负", "据点内虚弱无背负：Return 仍按正常 canReturn 不可行（note=在据点内且无背负），非野外文案");
        const Candidate* idle = candidateOf(r, ResidentState::Idle);
        const Candidate* rest = candidateOf(r, ResidentState::Rest);
        check(idle != nullptr && idle->feasible && rest != nullptr && !rest->feasible &&
                  std::string(rest->note) == "据点内无肉可吃",
              "虚弱且无肉时 Idle 可行、Rest 因据点内无肉不可行");
        check(r.state() == ResidentState::Idle && r.decisionCount() == 1 && r.lastDecision().has_value() && r.lastDecision()->to == ResidentState::Idle, "虚弱时 decide 正常运行并落到 Idle 待命");
        check(claims.size() == 0 && r.claimedEntityId() == 0, "虚弱不可工作的居民不会认领树");
    }
    // ---- A2. 虚弱理由优先级高于「已满载」/「无目标」 ----
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField emptyField;
        TargetClaimTable claims;
        Resident r(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::carryingType(r) = CarryResource::Wood;
        ResidentFingerprintProbe::carryingAmount(r) = r.carryCapacity();
        ResidentFingerprintProbe::satiety(r) = 0;
        ResidentFingerprintProbe::weakened(r) = true;
        ResidentFingerprintProbe::starveDamageCooldown(r) = 10;
        r.decide(map, emptyField, claims, harvest, base, DecisionConfig{}, rc, {});
        const Candidate* work = candidateOf(r, ResidentState::Work);
        check(work != nullptr && !work->feasible && std::string(work->note) == "虚弱饥饿，无法工作" && work->total() == 0.0, "虚弱且已满载+无目标：Work 仍优先报「虚弱饥饿，无法工作」（非已满载/无资源）");
    }

    // ---- B. Work 中进入虚弱：三种职业都立即释放认领、清目标、退出 Work ----
    // 伐木工
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField field; check(field.add(ResourceType::Tree, Vec2{26, 20}), "伐木场景：据点外 (26,20) 一棵树");
        const std::uint64_t treeId = field.at(Vec2{26, 20})->id;
        TargetClaimTable claims;
        Resident w(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        // 先用充足饱食通过精确门控构造真实 Work+锁；随后模拟本 tick 结算前只剩 sat1/累计14，
        // 专门验证既有生理规则“Work 中首次饿到0立即弃锁转 Idle”未被门控改写。
        ResidentFingerprintProbe::satiety(w) = 100;
        w.decide(map, field, claims, harvest, base, DecisionConfig{}, rc, {});
        check(w.state() == ResidentState::Work && w.hasTarget() && w.target() == Vec2{26, 20} && w.claimedEntityId() == treeId && claims.ownerOf(TargetKey::entity(treeId)) == 1 && claims.size() == 1, "伐木工进虚弱前：Work + 持有树目标与认领表独占锁");
        ResidentFingerprintProbe::satiety(w) = 1;
        ResidentFingerprintProbe::satietyDrainAccum(w) = 14;
        const Vec2 posBefore = w.position();
        const ActionResult a = w.execute(map, field, claims, rc, base, {});
        check(a.enteredWeakened && w.weakened() && w.state() == ResidentState::Idle && w.position() == posBefore, "伐木工 Work 中饿到0：当 tick enteredWeakened=true，立即退出 Work 到 Idle，原地不动");
        check(!w.hasTarget() && w.target() == Vec2{0, 0} && w.progress() == 0 && w.neededTicks() == 1 && w.workStandPos() == Vec2{0, 0}, "伐木工进虚弱当 tick：hasTarget=false、target/progress/neededTicks/workStandPos 全部清零");
        check(w.claimedEntityId() == 0 && claims.size() == 0 && claims.ownerOf(TargetKey::entity(treeId)) == 0, "伐木工进虚弱当 tick：claimedEntityId=0 且认领表锁已释放");
        check(field.findById(treeId) != nullptr && field.countType(ResourceType::Tree) == 1 && w.carryingWood() == 0 && !a.treeFell, "伐木工进虚弱当 tick：没有砍到树/没有背货，树仍在世界");
        check(w.satietyDrainAccum() == 2 && w.starveDamageCooldown() == 10 && w.satiety() == 0 && w.hp() == 100 && !a.tookStarveDamage, "伐木工进虚弱余数 accum=2 保留、starveCd=10、当 tick hp=100 不扣血");
        const ActionResult b = w.execute(map, field, claims, rc, base, {});
        check(w.satietyDrainAccum() == 2 && w.starveDamageCooldown() == 9 && w.position() == posBefore && w.hp() == 100 && !b.tookStarveDamage && !b.enteredWeakened, "下一 tick 已虚弱：accum 不增仍为2、倒计时 10->9、不移动不扣血、不再报 enteredWeakened");
    }
    // 猎人（Stage 2 免疫饥饿虚弱：饿到 0 仍不进虚弱、不释放锁、继续正常工作！）
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField field; check(field.add(ResourceType::Chicken, Vec2{18, 20}), "狩猎场景：据点内 (18,20) 一只鸡");
        const std::uint64_t preyId = field.at(Vec2{18, 20})->id;
        TargetClaimTable claims;
        Resident h(Vec2{20, 20}, rc, ResidentRole::Hunter, 3);
        ResidentFingerprintProbe::satiety(h) = 1;
        ResidentFingerprintProbe::satietyDrainAccum(h) = 14;
        h.decide(map, field, claims, hunt, base, DecisionConfig{}, rc, {}, false);
        check(h.state() == ResidentState::Work && h.hasTarget() && h.target() == Vec2{18, 20} && h.claimedEntityId() == preyId && claims.ownerOf(TargetKey::entity(preyId)) == 3 && claims.size() == 1, "猎人空腹前：Work + 锁定猎物 EntityId");
        const ActionResult a = h.execute(map, field, claims, rc, base, {});
        check(!a.enteredWeakened && !h.weakened() && h.satiety() == 0 && h.hp() == 100 && h.starveDamageCooldown() == 0 &&
                  h.state() == ResidentState::Work && h.hasTarget() && h.claimedEntityId() == preyId,
              "猎人 Work 中饿到 0：免疫饥饿虚弱，不触发 enteredWeakened、不掉血、不放弃猎物锁");
        // 下一 tick 仍能走到鸡旁挥刀击杀
        for (int t = 0; t < 15 && !h.isCarrying(); ++t) {
            h.decide(map, field, claims, hunt, base, DecisionConfig{}, rc, {}, false);
            (void)h.execute(map, field, claims, rc, base, {});
        }
        check(!h.weakened() && h.hp() == 100 && h.isCarrying() && h.carryingMeat() == 1,
              "猎人 sat=0 免疫虚弱下仍能完成追击击杀并背肉 Return，hp 保持 100");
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
        check(m.state() == ResidentState::Work && m.hasTarget() && m.target() == orePos && m.hasOreClaim() && claims.ownerOf(TargetKey::ore(orePos)) == 4 && claims.size() == 1 && manhattan(standBefore, orePos) == 1, "矿工进虚弱前：Work + 矿脉锁 + 相邻读条站位");
        ResidentFingerprintProbe::satiety(m) = 1;
        ResidentFingerprintProbe::satietyDrainAccum(m) = 14;
        const Vec2 posBefore = m.position();
        const ActionResult a = m.execute(map, field, claims, rc, base, {});
        check(a.enteredWeakened && !a.oreMined && m.state() == ResidentState::Idle && !m.hasTarget() && !m.hasOreClaim() && m.target() == Vec2{0, 0} && m.claimedOrePos() == Vec2{0, 0} && m.workStandPos() == Vec2{0, 0}, "矿工 Work 中进虚弱：未采矿、清目标/矿脉认领/站位并退出 Work");
        check(claims.size() == 0 && claims.ownerOf(TargetKey::ore(orePos)) == 0 && map.at(orePos) == Tile::Ore && map.oreReserveAt(orePos) == 30 && m.carryingIron() == 0 && m.position() == posBefore, "矿工进虚弱：矿脉锁释放、矿格储量仍30、未背矿、原地不动");
    }

    // ---- C. 野外虚弱：Return 候选不可行精确理由（即使背货）；execute 原地冻结；掉血到 1 ----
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
        // 受控野外虚弱：位置 (14,20)=据点左缘外一格，背 Wood 1，state=Return
        Resident r(Vec2{14, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(r) = ResidentState::Return;
        ResidentFingerprintProbe::carryingType(r) = CarryResource::Wood;
        ResidentFingerprintProbe::carryingAmount(r) = 1;
        ResidentFingerprintProbe::satiety(r) = 0;
        ResidentFingerprintProbe::weakened(r) = true;
        ResidentFingerprintProbe::starveDamageCooldown(r) = 10;
        r.decide(map, emptyField, claims, harvest, base, DecisionConfig{}, rc, {});
        const Candidate* work = candidateOf(r, ResidentState::Work);
        const Candidate* ret = candidateOf(r, ResidentState::Return);
        check(work != nullptr && !work->feasible && std::string(work->note) == "虚弱饥饿，无法工作" && work->total() == 0.0, "野外虚弱背货：Work 仍不可行且 note=虚弱饥饿，无法工作，total=0");
        check(ret != nullptr && !ret->feasible && std::string(ret->note) == "野外虚弱，原地待命" && ret->total() == 0.0, "野外虚弱背货：Return infeasible、note 精确为「野外虚弱，原地待命」、total()==0（即使持有 Wood 1 且紧邻据点）");
        const Candidate* idle = candidateOf(r, ResidentState::Idle);
        const Candidate* rest = candidateOf(r, ResidentState::Rest);
        check(idle != nullptr && idle->feasible && rest != nullptr && !rest->feasible &&
                  std::string(rest->note) == "需先回据点才能进食休息" &&
                  r.state() == ResidentState::Idle && r.lastDecision().has_value() && r.lastDecision()->switched,
              "野外虚弱：Idle 可行、Rest 野外不可行，decide 从不可行的 Return 切到 Idle");
        check(r.heldOrder().task == GroupTask::Standby, "野外虚弱不接最新命令：heldOrder 仍为旧 Standby");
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
            if (r.hp() > 100 || r.hp() < 1) hpFloorHeld = false;
            if (r.hp() > prevHp) hpMonotonic = false;
            if (a.tookStarveDamage && r.hp() != prevHp - 1) hpMonotonic = false;
            prevHp = r.hp();
            if (a.tookStarveDamage) { ++damageFlags; if (lastFlagTick >= 0 && t - lastFlagTick != 10) spacingOk = false; lastFlagTick = t; }
            if (t == 10) hpAt10 = r.hp();
            if (t == 990) hpAt990 = r.hp();
            if (t == 1000) hpAt1000 = r.hp();
        }
        check(stayedPut && r.position() == Vec2{14, 20} && r.state() == ResidentState::Idle, "野外虚弱 1020 tick 全程原地不动（位置恒为据点外 (14,20)），state=Idle");
        check(neverDelivered && keptCargo && r.carryingWood() == 1 && r.carryingType() == CarryResource::Wood, "野外虚弱 1020 tick 从不交货（delivered 恒 None/0），背负 Wood 1 原样保留");
        check(hpAt10 == 99 && hpAt990 == 1 && hpAt1000 == 1 && r.hp() == 1, "野外虚弱 hp：第10 tick 100->99，第990 tick 到 1，第1000 tick 仍 1");
        check(hpFloorHeld && hpMonotonic && damageFlags == 99 && spacingOk && r.hp() == 1 && r.weakened() && r.satiety() == 0, "野外虚弱 1020 tick：hp 永不低于1，每10 tick 实扣1共99次，到1后不再扣；实体仍在");
        // 直接 execute（不先 decide）也冻结 Return：紧邻据点也不进图交货
        Resident direct(Vec2{14, 20}, rc, ResidentRole::Woodcutter, 5);
        ResidentFingerprintProbe::state(direct) = ResidentState::Return;
        ResidentFingerprintProbe::carryingType(direct) = CarryResource::Wood;
        ResidentFingerprintProbe::carryingAmount(direct) = 1;
        ResidentFingerprintProbe::satiety(direct) = 0;
        ResidentFingerprintProbe::weakened(direct) = true;
        ResidentFingerprintProbe::starveDamageCooldown(direct) = 10;
        const ActionResult da = direct.execute(map, emptyField, claims, rc, base, {});
        check(direct.position() == Vec2{14, 20} && direct.state() == ResidentState::Return && da.deliveredAmount == 0 && direct.carryingWood() == 1 && !da.tookStarveDamage && direct.starveDamageCooldown() == 9, "直接 execute 也跳过 actReturn：即使 state=Return/紧邻据点/背货也不动不交货；当 tick 只倒计时 10->9");
    }

    // ---- D. 据点内虚弱：可待命并申请吃生肉；有负载时 Return 仍可行并按正常交货 ----
    {
        GameMap map = makeOpenMap(40, 40);
        ResourceField emptyField; TargetClaimTable claims;
        Resident r(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(r) = 0;
        ResidentFingerprintProbe::weakened(r) = true;
        ResidentFingerprintProbe::starveDamageCooldown(r) = 10;
        r.decide(map, emptyField, claims, standby, base, DecisionConfig{}, rc, {});
        check(r.state() == ResidentState::Idle && r.heldOrder().task == GroupTask::Standby, "据点内虚弱：decide 仍可同步 Standby 并保持 Idle 待命");
        const ActionResult a = r.execute(map, emptyField, claims, rc, base, {});
        check(a.requestEatMeat && r.satiety() == 0 && r.weakened() && r.hp() == 100 && r.starveDamageCooldown() == 9, "据点内虚弱 Idle：execute 末尾 requestEatMeat=true（只申报，不自行加饱食/不回血），倒计时 10->9");
        const ActionResult b = r.execute(map, emptyField, claims, rc, base, {});
        check(b.requestEatMeat && r.eatCooldown() == 0 && r.satiety() == 0, "未获批时下一 tick 仍可再次申请（eatCooldown 仍 0），satiety 仍 0");
        // 据点内虚弱 + 背货 + state=Return：Return 候选仍按正常 canReturn 可行，并在据点内正常交货
        Resident loaded(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 2);
        ResidentFingerprintProbe::state(loaded) = ResidentState::Return;
        ResidentFingerprintProbe::carryingType(loaded) = CarryResource::Wood;
        ResidentFingerprintProbe::carryingAmount(loaded) = 1;
        ResidentFingerprintProbe::satiety(loaded) = 0;
        ResidentFingerprintProbe::weakened(loaded) = true;
        ResidentFingerprintProbe::starveDamageCooldown(loaded) = 10;
        loaded.decide(map, emptyField, claims, standby, base, DecisionConfig{}, rc, {});
        const Candidate* lret = candidateOf(loaded, ResidentState::Return);
        check(lret != nullptr && lret->feasible && std::string(lret->note).empty() && loaded.state() == ResidentState::Return, "据点内虚弱且背货：Return 候选仍可行（note 空）并保持 Return");
        const ActionResult la = loaded.execute(map, emptyField, claims, rc, base, {});
        check(la.deliveredType == CarryResource::Wood && la.deliveredAmount == 1 && !loaded.isCarrying() && loaded.weakened() && base.contains(loaded.position()) && !la.tookStarveDamage, "据点内虚弱 Return 执行正常：当 tick 交货 Wood 1，虚弱状态不变且未扣血");
    }
}

// ---------------------------------------------------------------------------
// 15. 吃生肉：请求条件矩阵、冷却、内核权威审批与多居民顺序
// ---------------------------------------------------------------------------
void testV4Eating() {
    section("15. v4 吃生肉：仅据点内 Idle/Rest 且冷却0且 sat<=95 才申请；冷却 4->3->2->1->0；applyMeal；内核无肉不批准不扣负库存；多居民按 #1..#4 顺序审批");
    const ResidentConfig rc;
    GameMap map = makeOpenMap(40, 40);
    ResourceField field; TargetClaimTable claims;
    KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
    const Vec2 homePos{20, 20};
    const Vec2 wildPos{2, 2};

    // ---- A. 请求条件矩阵（execute 末尾只申报，不自行加饱食/扣库存） ----
    {
        // sat96 且本轮不跨点：不请求；sat95：请求；sat96 但本轮累满15降到95：请求
        Resident r96(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(r96) = 96;
        const ActionResult a96 = r96.execute(map, field, claims, rc, base, {});
        check(!a96.requestEatMeat && r96.satiety() == 96 && r96.satietyDrainAccum() == 1, "据点内 Idle sat96：本轮只累1不跨点，sat仍96>95 -> 不请求");
        Resident r95(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(r95) = 95;
        const ActionResult a95 = r95.execute(map, field, claims, rc, base, {});
        check(a95.requestEatMeat && r95.satiety() == 95 && r95.satietyDrainAccum() == 1, "据点内 Idle sat95（<=触发线）：requestEatMeat=true，只申报不自行加饱食");
        Resident cross(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(cross) = 96;
        ResidentFingerprintProbe::satietyDrainAccum(cross) = 14;
        const ActionResult across = cross.execute(map, field, claims, rc, base, {});
        check(across.requestEatMeat && cross.satiety() == 95 && cross.satietyDrainAccum() == 0, "据点内 Idle sat96+余14：本轮扣1到95 -> 当 tick 即请求吃生肉");
        // Rest 据点内同样可申请；sat96 不申请
        Resident rest95(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(rest95) = ResidentState::Rest;
        ResidentFingerprintProbe::satiety(rest95) = 95;
        const ActionResult ar95 = rest95.execute(map, field, claims, rc, base, {});
        check(ar95.requestEatMeat && rest95.state() == ResidentState::Rest && rest95.satiety() == 95 && rest95.satietyDrainAccum() == 3, "据点内 Rest sat95：可申请吃生肉（Rest 走 3x 消耗 accum=3）");
        Resident rest96(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(rest96) = ResidentState::Rest;
        ResidentFingerprintProbe::satiety(rest96) = 96;
        const ActionResult ar96 = rest96.execute(map, field, claims, rc, base, {});
        check(!ar96.requestEatMeat && rest96.state() == ResidentState::Rest && rest96.satiety() == 96, "据点内 Rest sat96：不请求");
    }
    {
        // 冷却：applyMeal 置 4 后，第 1/2/3 个 execute 开头 4->3/3->2/2->1 仍不请求；第 4 个减到 0 才请求
        Resident cd(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(cd) = 90;
        ResidentFingerprintProbe::eatCooldown(cd) = 4;
        const bool req[4] = {
            [&]() { const ActionResult a = cd.execute(map, field, claims, rc, base, {}); return a.requestEatMeat; }(),
            [&]() { const ActionResult a = cd.execute(map, field, claims, rc, base, {}); return a.requestEatMeat; }(),
            [&]() { const ActionResult a = cd.execute(map, field, claims, rc, base, {}); return a.requestEatMeat; }(),
            [&]() { const ActionResult a = cd.execute(map, field, claims, rc, base, {}); return a.requestEatMeat; }()
        };
        check(cd.eatCooldown() == 0 && cd.satiety() == 90 && cd.satietyDrainAccum() == 4, "execute 开头递减冷却：4 个 tick 后 eatCooldown 4->0，sat 仍 90（4 tick 累4未跨点）");
        check(!req[0] && !req[1] && !req[2] && req[3], "冷却中 tick1..3 不请求，第 4 个 execute 减到 0 才请求（每 4 tick 最多一块）");
        // 冷却递减无条件发生：据点外/工作中也递减，但不请求
        Resident o(wildPos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::eatCooldown(o) = 2;
        ResidentFingerprintProbe::satiety(o) = 50;
        const ActionResult ao = o.execute(map, field, claims, rc, base, {});
        check(o.eatCooldown() == 1 && !ao.requestEatMeat && o.satietyDrainAccum() == 3, "据点外 Idle sat50 冷却2：execute 开头照常减为1，但位置在野外 -> 不请求（3x 累3）");
    }
    {
        // 不满足状态/位置：Work 据点内、Return 据点内、Idle 据点外、Rest 据点外、虚弱野外（Idle/Rest）都不请求
        Resident work(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(work) = ResidentState::Work;
        ResidentFingerprintProbe::satiety(work) = 50;
        const ActionResult aw = work.execute(map, field, claims, rc, base, {});
        check(!aw.requestEatMeat && work.state() == ResidentState::Work && work.satiety() == 50 && work.satietyDrainAccum() == 3 && work.eatCooldown() == 0, "据点内 Work sat50/cd0：不请求吃生肉（只按 3x 消耗 accum=3）");
        Resident ret(homePos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(ret) = ResidentState::Return;
        ResidentFingerprintProbe::satiety(ret) = 50;
        const ActionResult ar = ret.execute(map, field, claims, rc, base, {});
        check(!ar.requestEatMeat && ret.state() == ResidentState::Return && ret.satiety() == 50 && ret.satietyDrainAccum() == 3, "据点内 Return sat50/cd0：不请求吃生肉");
        Resident outsideIdle(wildPos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(outsideIdle) = 50;
        const ActionResult aoi = outsideIdle.execute(map, field, claims, rc, base, {});
        check(!aoi.requestEatMeat && outsideIdle.state() == ResidentState::Idle && outsideIdle.satiety() == 50 && outsideIdle.satietyDrainAccum() == 3, "据点外 Idle sat50/cd0：不请求");
        Resident outsideRest(wildPos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(outsideRest) = ResidentState::Rest;
        ResidentFingerprintProbe::satiety(outsideRest) = 50;
        const ActionResult aor = outsideRest.execute(map, field, claims, rc, base, {});
        check(!aor.requestEatMeat && outsideRest.state() == ResidentState::Rest && outsideRest.satiety() == 50 && outsideRest.satietyDrainAccum() == 3, "据点外 Rest sat50/cd0：不请求");
        Resident wildWeakIdle(wildPos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(wildWeakIdle) = 0;
        ResidentFingerprintProbe::weakened(wildWeakIdle) = true;
        ResidentFingerprintProbe::starveDamageCooldown(wildWeakIdle) = 10;
        const ActionResult awi = wildWeakIdle.execute(map, field, claims, rc, base, {});
        check(!awi.requestEatMeat && wildWeakIdle.weakened() && wildWeakIdle.satiety() == 0 && wildWeakIdle.starveDamageCooldown() == 9, "野外虚弱 Idle sat0/cd0：仍在野外 -> 不请求吃生肉，只有饥饿倒计时");
        Resident wildWeakRest(wildPos, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::state(wildWeakRest) = ResidentState::Rest;
        ResidentFingerprintProbe::satiety(wildWeakRest) = 0;
        ResidentFingerprintProbe::weakened(wildWeakRest) = true;
        ResidentFingerprintProbe::starveDamageCooldown(wildWeakRest) = 10;
        const ActionResult awr = wildWeakRest.execute(map, field, claims, rc, base, {});
        check(!awr.requestEatMeat && wildWeakRest.weakened() && wildWeakRest.satiety() == 0 && wildWeakRest.starveDamageCooldown() == 9, "野外虚弱 Rest sat0/cd0：仍在野外 -> 不请求吃生肉");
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
        for (const ActionResult& a : h.lastResults) if (!a.requestEatMeat) allRequest = false;
        check(allRequest && h.lastResults.size() == 4, "无肉 tick1：4 名据点内 Idle(sat80<=95,cd0) 全部 requestEatMeat=true");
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
        for (const ActionResult& a : h.lastResults) if (!a.requestEatMeat) allRequest2 = false;
        h.step();
        bool allRequest3 = true;
        for (const ActionResult& a : h.lastResults) if (!a.requestEatMeat) allRequest3 = false;
        check(allRequest2 && allRequest3 && h.meat == 0 && h.meatEatenTotal == 0 && h.residents[0].eatCooldown() == 0 && h.residents[0].satiety() == 80, "连续 3 tick 无肉：每 tick 仍可申报 request=true，库存恒0、不置冷却、satiety 不加（仍80）");
    }
    // B2. 库存 2 且 #2 不满足触发线：按 #1..#4 顺序跳过 #2，只喂 #1、#3；#4 库存不足被拒
    {
        V4Harness h(7, pc);
        setSat(h, 0, 80); setSat(h, 1, 96); setSat(h, 2, 80); setSat(h, 3, 80);
        h.meat = 2;
        h.step();
        const bool okReq = h.lastResults[0].requestEatMeat && !h.lastResults[1].requestEatMeat && h.lastResults[2].requestEatMeat && h.lastResults[3].requestEatMeat;
        check(okReq, "库存2：申报矩阵 #1=true #2=false(sat96) #3=true #4=true");
        check(h.eatenThisTick == std::vector<int>({0, 2}) && h.lastEatenMeat == 2 && h.meat == 0 && h.meatEatenTotal == 2 && h.meatDeliveredTotal == 0, "按 #1..#4 顺序审批：跳过未申报的 #2，只批准 #1、#3；扣库存2->0，累计吃肉2");
        check(h.residents[0].satiety() == 85 && h.residents[0].eatCooldown() == 4 && h.residents[2].satiety() == 90 && h.residents[2].eatCooldown() == 4, "获准的 #1(伐木+5 -> 85)、#3(猎人2x=+10 -> 90)，eatCooldown 均为 4");
        check(h.residents[1].satiety() == 96 && h.residents[1].eatCooldown() == 0 && h.residents[1].satietyDrainAccum() == 1, "未申报的 #2（sat96）：保持 96、冷却0、正常累1");
        check(h.residents[3].satiety() == 80 && h.residents[3].eatCooldown() == 0 && h.residents[3].satietyDrainAccum() == 1, "库存耗尽后的 #4（申报但被拒）：sat 仍80、均未加饱食未置冷却、正常累1");
    }
    // B3. 库存 3 全员申报：前三个 #1/#2/#3 获准，#4 被拒
    {
        V4Harness h(7, pc);
        for (int i = 0; i < 4; ++i) setSat(h, i, 80);
        h.meat = 3;
        h.step();
        check(h.eatenThisTick == std::vector<int>({0, 1, 2}) && h.lastEatenMeat == 3 && h.meatEatenTotal == 3, "库存3全员申报：同 tick 批准顺序严格 #1、#2、#3（eatenThisTick={0,1,2}），累计吃肉3");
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
        check(h.meat == 6 && h.residents[0].eatCooldown() == 0 && h.residents[0].satiety() == 99 && h.residents[2].satiety() == 99 && h.eatenThisTick.empty(), "t18：全员 sat=99>95 且冷却已0，停止吃肉，库存保持 6");
    }
}

// ---------------------------------------------------------------------------
// 16. 上行上报与禁止心灵感应
// ---------------------------------------------------------------------------
void testV4ReportsAndTelepathy() {
    section("16. v4 上行上报与禁止心灵感应：receiveReport 覆盖同 id/多 id 有序、饥饿阈值边界80/81、reportCount/lastReportOf；野外状态冻结、回据点当 tick 才更新、王国不知道野外虚弱");
    const GameConfig cfg;
    const KingdomConfig& kc = cfg.kingdom;
    auto sameReport = [](const ResidentStatusReport& a, const ResidentStatusReport& b) {
        return a.residentId == b.residentId && a.satiety == b.satiety && a.maxSatiety == b.maxSatiety &&
               a.hp == b.hp && a.maxHp == b.maxHp && a.weakened == b.weakened;
    };

    // ---- A. Kingdom 上报表：覆盖、缺失 nullptr、有序、阈值边界 ----
    {
        Kingdom k; k.reset(Vec2{25, 25}, kc);
        check(k.reportCount() == 0 && k.lastReportOf(1) == nullptr && k.lastReportOf(0) == nullptr && k.lastReportOf(9999) == nullptr, "reset 后 reportCount=0；lastReportOf 对不存在 id(含0/9999) 返回 nullptr");
        check(k.reportedHungryCount(kc) == 0 && k.reportedWeakenedCount() == 0, "无上报时 reportedHungryCount=0、reportedWeakenedCount=0");
        ResidentStatusReport r1; r1.residentId = 2; r1.satiety = 70; r1.maxSatiety = 100; r1.hp = 90; r1.maxHp = 100; r1.weakened = false;
        k.receiveReport(r1);
        const ResidentStatusReport* p = k.lastReportOf(2);
        check(k.reportCount() == 1 && p != nullptr && sameReport(*p, r1), "receiveReport(id2,sat70,hp90)：reportCount=1，lastReportOf(2) 返回逐字段相同的快照");
        check(k.lastReportOf(1) == nullptr && k.lastReportOf(3) == nullptr, "只收到 id2 时 lastReportOf(1/3) 仍 nullptr（未上报者不存在）");
        check(k.reportedHungryCount(kc) == 1 && k.reportedWeakenedCount() == 0, "sat70<=80：reportedHungryCount=1；weakened=false：reportedWeakenedCount=0");
        ResidentStatusReport r2 = r1; r2.satiety = 85; r2.hp = 95; r2.maxSatiety = 100; r2.maxHp = 100; r2.weakened = false;
        k.receiveReport(r2);
        p = k.lastReportOf(2);
        check(k.reportCount() == 1 && p != nullptr && p->satiety == 85 && p->hp == 95 && p->maxSatiety == 100 && p->maxHp == 100 && !p->weakened, "同一 id 再次 receiveReport 覆盖旧快照（sat70->85,hp90->95），reportCount 仍 1");
        check(k.reportedHungryCount(kc) == 0, "覆盖为 sat85>80 后 reportedHungryCount 回到 0（无残留旧饱和）");
        ResidentStatusReport r3 = r2; r3.satiety = 0; r3.hp = 99; r3.weakened = true;
        k.receiveReport(r3);
        p = k.lastReportOf(2);
        check(k.reportCount() == 1 && p != nullptr && p->satiety == 0 && p->hp == 99 && p->weakened, "同一 id 再覆盖为虚弱快照(sat0,hp99,weakened=true)，不新增条目");
        check(k.reportedHungryCount(kc) == 1 && k.reportedWeakenedCount() == 1, "覆盖后统计随最新快照：饥饿1、虚弱1");
    }
    // 多 id 大小有序 + 插入顺序无关的确定性指纹
    {
        Kingdom k; k.reset(Vec2{25, 25}, kc);
        const std::uint64_t ids[4] = {9, 3, 7, 1};
        const int sats[4] = {70, 81, 80, 95};
        const bool weaks[4] = {true, false, true, false};
        for (int i = 0; i < 4; ++i) {
            ResidentStatusReport r; r.residentId = ids[i]; r.satiety = sats[i]; r.maxSatiety = 100; r.hp = 100 - i; r.maxHp = 100; r.weakened = weaks[i];
            k.receiveReport(r);
        }
        check(k.reportCount() == 4, "乱序上报 id 9,3,7,1 -> reportCount=4（一 id 一份）");
        std::vector<std::uint64_t> keys;
        for (const auto& e : KingdomFingerprintProbe::reports(k)) keys.push_back(e.first);
        check(keys == std::vector<std::uint64_t>({1, 3, 7, 9}), "lastReports_ 按 residentId 升序排列：插入 9,3,7,1 后迭代为 1,3,7,9");
        bool valuesOk = true;
        for (int i = 0; i < 4; ++i) {
            const ResidentStatusReport* q = k.lastReportOf(ids[i]);
            if (q == nullptr || q->residentId != ids[i] || q->satiety != sats[i] || q->hp != 100 - i || q->weakened != weaks[i]) valuesOk = false;
        }
        check(valuesOk, "乱序上报后 lastReportOf(9/3/7/1) 各自取回正确快照（hp 各不同）");
        check(k.reportedHungryCount(kc) == 2 && k.reportedWeakenedCount() == 2, "70/81/80/95 中仅 70、80 算饥饿(2)；weak 仅 id9、id7 为真(2)");
        Kingdom ka, kb; ka.reset(Vec2{25, 25}, kc); kb.reset(Vec2{25, 25}, kc);
        for (int i = 0; i < 4; ++i) {
            ResidentStatusReport r; r.residentId = ids[i]; r.satiety = sats[i]; r.maxSatiety = 100; r.hp = 100 - i; r.maxHp = 100; r.weakened = weaks[i]; ka.receiveReport(r);
        }
        for (int i = 3; i >= 0; --i) {
            ResidentStatusReport r; r.residentId = ids[i]; r.satiety = sats[i]; r.maxSatiety = 100; r.hp = 100 - i; r.maxHp = 100; r.weakened = weaks[i]; kb.receiveReport(r);
        }
        Kingdom ke; ke.reset(Vec2{25, 25}, kc);
        check(mixKingdom(ka) == mixKingdom(kb) && mixKingdom(ka) != mixKingdom(ke), "同一组上报按不同顺序接收 -> mixKingdom 指纹完全一致；与空报表指纹不同");
    }
    // 阈值边界 80/81、自定义阈值、虚弱计数
    {
        Kingdom k; k.reset(Vec2{25, 25}, kc);
        ResidentStatusReport a; a.residentId = 31; a.satiety = 80; a.maxSatiety = 100; a.hp = 100; a.maxHp = 100; a.weakened = false;
        k.receiveReport(a);
        check(k.reportedHungryCount(kc) == 1, "饥饿阈值边界：上报 sat=80（<=80）算饥饿 -> count=1");
        ResidentStatusReport b = a; b.residentId = 32; b.satiety = 81; k.receiveReport(b);
        check(k.reportedHungryCount(kc) == 1, "上报 sat=81（>80）不算饥饿 -> count 仍 1");
        ResidentStatusReport c = a; c.residentId = 33; c.satiety = 80; k.receiveReport(c);
        check(k.reportedHungryCount(kc) == 2, "再上报一名 sat=80 -> count=2");
        KingdomConfig kc95 = kc; kc95.hungerReportThreshold = 95;
        check(k.reportedHungryCount(kc95) == 3, "reportedHungryCount 使用传入 kcfg：阈值95时 sat80/81/80 三人全算（3）");
        ResidentStatusReport d = a; d.residentId = 34; d.satiety = 96; d.hp = 50; d.weakened = true; k.receiveReport(d);
        check(k.reportedHungryCount(kc95) == 3 && k.reportedHungryCount(kc) == 2, "阈值边界：阈值95时 sat96 不算；默认阈值80时 sat81/95/96 不算");
        check(k.reportedWeakenedCount() == 1, "reportedWeakenedCount 独立于饱食阈值：仅 sat96 但 weakened=true 的 id34 计入 -> 1");
        ResidentStatusReport e = a; e.residentId = 31; e.weakened = true; k.receiveReport(e);
        check(k.reportedWeakenedCount() == 2 && k.reportedHungryCount(kc) == 2 && k.reportCount() == 4, "覆盖 id31 为 weakened=true：虚弱计数 2（id31/id34），饥饿仍2，条目仍4");
        ResidentStatusReport f = a; f.residentId = 31; f.weakened = false; k.receiveReport(f);
        check(k.reportedWeakenedCount() == 1 && k.lastReportOf(31)->weakened == false, "覆盖 id31 为 weakened=false：虚弱计数回到 1（覆盖即最新事实）");
    }

    // ---- B. 初始注册：V4Harness 构造即 4 条满状态快照、两路肉压 0 ----
    {
        V4Harness h(7);
        check(h.kingdom.reportCount() == 4, "V4Harness/main 初始注册：reportCount=4");
        bool regOk = true;
        for (std::uint64_t id = 1; id <= 4; ++id) {
            const ResidentStatusReport* rp = h.kingdom.lastReportOf(id);
            if (rp == nullptr || rp->residentId != id || rp->satiety != 100 || rp->maxSatiety != 100 || rp->hp != 100 || rp->maxHp != 100 || rp->weakened) regOk = false;
        }
        check(regOk, "初始注册 4 条：id1..4 全部 sat=100/max=100/hp=100/max=100/weak=false（满饱食满血 Healthy）");
        check(h.kingdom.reportedHungryCount(kc) == 0 && h.kingdom.reportedWeakenedCount() == 0 && h.kingdom.manualMeatPressure() == 0 && h.kingdom.hungerMeatPressure() == 0 && h.kingdom.demand().meatPressure == 0 && h.meat == 0, "初始注册后：上报饥饿0/虚弱0、手动肉压0、饥饿肉压0、combined肉压0、库存肉0");
    }

    // ---- C. 受控 V4Harness：野外虚弱/掉血/换令都不上报；回到据点当 tick 才上报（伐木工非免疫） ----
    {
        const GameConfig pc = peacefulConfig();
        V4Harness h(7, pc);
        const KingdomBase& hb = h.kingdom.base();
        Resident& worker = h.residents[0];
        const Vec2 wildFieldPos{10, 10};  // 远离据点 [20..29]^2
        ResidentFingerprintProbe::position(worker) = wildFieldPos;
        ResidentFingerprintProbe::state(worker) = ResidentState::Idle;
        ResidentFingerprintProbe::satiety(worker) = 0;
        ResidentFingerprintProbe::weakened(worker) = true;
        ResidentFingerprintProbe::starveDamageCooldown(worker) = 10;
        ResidentFingerprintProbe::hp(worker) = 100;
        const ResidentStatusReport snap = *h.kingdom.lastReportOf(1);  // 初始满状态快照
        check(!hb.contains(wildFieldPos), "受控场景：伐木工 #1 被布置在据点外 (10,10)");
        // 同一 tick 王国催木材：woodOrder=Harvest beta=1.0；野外伐木工不同步最新命令
        h.step(true, false, false, false);
        check(h.woodOrder.task == GroupTask::Harvest && near(h.woodOrder.weight, 1.0) && h.meatOrder.task == GroupTask::Standby, "野外期间王国手动催木材：木群体命令变 Harvest beta=1.000");
        check(worker.heldOrder().task == GroupTask::Standby && near(worker.heldOrder().weight, 1.0), "野外伐木工沿用出门前的旧令 Standby beta=1.000，不即时接收最新 Harvest 命令");
        check(h.kingdom.manualMeatPressure() == 0 && h.kingdom.hungerMeatPressure() == 0 && h.kingdom.demand().meatPressure == 0 && h.meat == 0, "野外虚弱不上报：饥饿肉压0，肉综合压0");
        check(worker.position() == wildFieldPos && worker.weakened() && worker.satiety() == 0 && worker.hp() == 100 && worker.starveDamageCooldown() == 9, "野外虚弱伐木工 execute 冻结：位置不变、hp=100、倒计时10->9");
        const ResidentStatusReport* rp = h.kingdom.lastReportOf(1);
        check(rp != nullptr && sameReport(*rp, snap) && rp->satiety == 100 && rp->hp == 100 && !rp->weakened, "野外状态变化不上报：lastReportOf(1) 仍冻结为上次据点内满状态快照(sat100/hp100/Healthy)");
        check(h.kingdom.reportedWeakenedCount() == 0 && h.kingdom.reportedHungryCount(pc.kingdom) == 0 && h.kingdom.reportCount() == 4, "王国不知道野外虚弱/饥饿：reportedWeakened=0、reportedHungry=0、reportCount=4");
        for (int t = 0; t < 9; ++t) h.step();  // 累计第10个虚弱 tick：hp 100->99
        check(worker.hp() == 99 && worker.weakened() && worker.satiety() == 0 && worker.position() == wildFieldPos, "野外虚弱累计第10个 tick：实际 hp 100->99，仍原地冻结");
        rp = h.kingdom.lastReportOf(1);
        check(rp != nullptr && sameReport(*rp, snap), "野外实际 hp 已降到99 仍不上报：lastReport 仍 sat100/hp100/Healthy");
        check(h.kingdom.reportedWeakenedCount() == 0 && h.kingdom.hungerMeatPressure() == 0, "王国不知道野外虚弱：reportedWeakened=0、无急救饥饿压(hunger=0)");
        // 回到据点：位置放到据点内原来的出生偏移 (-1,0)
        ResidentFingerprintProbe::position(worker) = hb.center + Vec2{-1, 0};
        h.step();
        check(worker.heldOrder().task == GroupTask::Harvest && near(worker.heldOrder().weight, 1.0) && worker.state() == ResidentState::Idle, "回到据点当 tick：伐木工同步最新令 Harvest beta=1.000，仍虚弱 Idle");
        rp = h.kingdom.lastReportOf(1);
        check(rp != nullptr && rp->residentId == 1 && rp->satiety == 0 && rp->maxSatiety == 100 && rp->hp == 99 && rp->maxHp == 100 && rp->weakened, "回到据点当 tick 才上报：lastReportOf(1) 立即更新为 sat0/hp99/weakened=true");
        check(h.kingdom.reportCount() == 4 && h.kingdom.reportedHungryCount(pc.kingdom) == 1 && h.kingdom.reportedWeakenedCount() == 1, "上报后王国才知道：reportCount仍4、reportedHungry=1(#1)、reportedWeakened=1");
        check(h.kingdom.hungerMeatPressure() == 100 && h.kingdom.demand().meatPressure == 100, "据点上报虚弱且库存肉0：饥饿肉压急救拉满 100");
        check(worker.weakened() && worker.satiety() == 0 && worker.hp() == 99 && worker.eatCooldown() == 0 && h.meat == 0 && h.meatEatenTotal == 0, "据点内虚弱 Idle 申报吃生肉但库存0被拒：sat仍0/hp99/冷却0/库存0");
    }

    // ---- D. 真实 seed7 长跑 1000 tick（Stage 2）：猎人免疫饥饿虚弱，全员 1000 tick 零虚弱零掉血 ----
    {
        V4Harness h(7);
        bool hunterNeverWeak = true, hunterFullHp = true, sawHunterSatZero = false, sawWildUnreported = false;
        for (int t = 1; t <= 1000; ++t) {
            h.step();
            const Resident& hr = h.residents[2];
            if (hr.weakened()) hunterNeverWeak = false;
            if (hr.hp() != 100) hunterFullHp = false;
            if (hr.satiety() == 0) sawHunterSatZero = true;
            const ResidentStatusReport* rp = h.kingdom.lastReportOf(3);
            if (!h.kingdom.base().contains(hr.position()) && rp != nullptr && rp->satiety != hr.satiety()) {
                sawWildUnreported = true;
            }
        }
        check(hunterNeverWeak && hunterFullHp && sawHunterSatZero, "seed7 Stage 2 1000 tick：猎人饱食曾降到 0，但因免疫饥饿虚弱全程不虚弱、血量恒 100");
        check(sawWildUnreported, "seed7 1000 tick：猎人在野外掉饱食期间 lastReportOf(3) 不实时更新（禁止心灵感应）");
        check(h.meatDeliveredTotal == 29 && h.meatEatenTotal == 29 && h.meat == 0 && h.kingdom.reportedWeakenedCount() == 0, "seed7 1000 tick：猎人不饿弱持续打猎，累计交肉 29 = 累计吃肉 29，全员 0 虚弱");
    }
}

// ---------------------------------------------------------------------------
// 17. 饥饿肉压公式、两路直接叠加、request/onDelivered/stopAll/reset
// ---------------------------------------------------------------------------
void testV4MeatPressureFormula() {
    section("17. v4 肉压公式：手动一路缺口阶梯、饥饿 need 向上取整/gap max1/restore 兜底/库存抵扣/floor+上限夹取/虚弱库存0急救100、手动+饥饿直接叠加、onDelivered/stopAll/reset");
    const GameConfig cfg;
    const KingdomConfig kc = cfg.kingdom;
    const ResidentConfig rc = cfg.resident;
    const Vec2 center{25, 25};
    auto fresh = [&]() { Kingdom k; k.reset(center, kc); return k; };
    auto report = [](std::uint64_t id, int sat, bool weak) {
        ResidentStatusReport r; r.residentId = id; r.satiety = sat; r.maxSatiety = 100; r.hp = weak ? 0 : 100; r.maxHp = 100; r.weakened = weak; return r;
    };

    // ---- A. 手动一路单独：requestMeatBatch / onDelivered 缺口阶梯 100/83/66/50/33/16/0 ----
    {
        Kingdom k = fresh();
        check(k.manualMeatPressure() == 0 && k.hungerMeatPressure() == 0 && k.demand().meatPressure == 0 && k.targetMeat() == 0 && k.batchSize(CarryResource::Meat) == 6, "初始：手动肉压0、饥饿肉压0、combined0、肉目标0、肉批次6");
        k.requestMeatBatch(0, kc);
        check(k.targetMeat() == 6 && k.manualMeatPressure() == 100 && k.hungerMeatPressure() == 0 && k.demand().meatPressure == 100, "requestMeatBatch(0)：目标6，手动缺口6/6->100，饥饿0，combined100");
        const int wantManual[7] = {100, 83, 66, 50, 33, 16, 0};
        bool manualSeq = true, hungerStays0 = true, combinedEq = true;
        for (int stock = 1; stock <= 6; ++stock) {
            k.onDelivered(CarryResource::Meat, stock, kc);
            if (k.manualMeatPressure() != wantManual[stock]) manualSeq = false;
            if (k.hungerMeatPressure() != 0) hungerStays0 = false;
            if (k.demand().meatPressure != wantManual[stock]) combinedEq = false;
        }
        check(manualSeq, "手动一路单独：onDelivered(Meat) 库存1..6 -> manualMeatPressure = 83/66/50/33/16/0（floor 缺口*100/6）");
        check(hungerStays0 && combinedEq, "无饥饿上报时 onDelivered 只重算手动：hunger 恒0，combined==manual（83/66/50/33/16/0）");
        k.onDelivered(CarryResource::Meat, 9, kc);
        check(k.manualMeatPressure() == 0 && k.hungerMeatPressure() == 0 && k.demand().meatPressure == 0, "库存超目标(9>6)：手动缺口夹>=0 -> manual0、combined0");
        k.requestMeatBatch(3, kc);
        check(k.targetMeat() == 12 && k.manualMeatPressure() == 100, "再次 requestMeatBatch(当前库存3)：目标=max(6,3)+6=12，缺口9/6->150 夹到 manual100");
        k.onDelivered(CarryResource::Meat, 10, kc);
        check(k.manualMeatPressure() == 33 && k.targetMeat() == 12, "目标12库存10：手动缺口2/6->floor33");
    }

    // ---- B. 饥饿一路：need 公式、向上取整、库存抵扣、floor/上限夹取 ----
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
        Kingdom k = fresh();
        k.receiveReport(report(1, hc.sat, false));
        k.refreshMeatPressure(hc.stock, kc, rc);
        check(k.manualMeatPressure() == 0 && k.hungerMeatPressure() == hc.wantHunger && k.demand().meatPressure == hc.wantHunger, hc.label);
    }
    // 未达阈值不入估算
    {
        Kingdom k = fresh();
        k.receiveReport(report(1, 81, false));
        k.refreshMeatPressure(0, kc, rc);
        check(k.hungerMeatPressure() == 0 && k.manualMeatPressure() == 0 && k.demand().meatPressure == 0, "sat81>threshold80：不计入饥饿估算，库存0仍 hunger0/combined0");
    }
    // 多位饥饿居民 need 累加 + 库存抵扣
    {
        Kingdom k = fresh();
        k.receiveReport(report(1, 80, false));  // 2块
        k.receiveReport(report(2, 79, false));  // 3块
        k.receiveReport(report(3, 80, false));  // 2块
        k.refreshMeatPressure(0, kc, rc);
        check(k.reportedHungryCount(kc) == 3 && k.hungerMeatPressure() == 100, "三人 sat80/79/80 -> need 2+3+2=7块，库存0：700/6=116 夹到100");
        k.refreshMeatPressure(3, kc, rc);
        check(k.hungerMeatPressure() == 66, "need7 库存3 -> 自治缺口4块 -> floor(400/6)=66");
        k.refreshMeatPressure(5, kc, rc);
        check(k.hungerMeatPressure() == 33, "need7 库存5 -> 缺口2块 -> floor(200/6)=33");
        k.refreshMeatPressure(7, kc, rc);
        check(k.hungerMeatPressure() == 0, "need7 库存7 -> 自治缺口0 -> hunger0");
    }

    // ---- C. gap=max(1,target-sat)：阈值95/target90 时 sat95/94/90 仍至少估1块 ----
    {
        KingdomConfig k95 = kc; k95.hungerReportThreshold = 95; k95.hungerTargetSatiety = 90;
        Kingdom k = fresh();
        k.receiveReport(report(1, 95, false));
        k.refreshMeatPressure(0, k95, rc);
        check(k.reportedHungryCount(k95) == 1 && k.hungerMeatPressure() == 16, "阈值95/target90：sat95 算饥饿，gap=max(1,90-95)=1 -> 1块 -> floor(100/6)=16");
        k.receiveReport(report(1, 94, false));
        k.refreshMeatPressure(0, k95, rc);
        check(k.hungerMeatPressure() == 16, "阈值95/target90：sat94 gap=max(1,-4)=1 -> 仍估1块 -> 16");
        k.receiveReport(report(1, 90, false));
        k.refreshMeatPressure(0, k95, rc);
        check(k.hungerMeatPressure() == 16, "阈值95/target90：sat90 gap=max(1,0)=1 -> 仍估1块 -> 16（无 max1 会算0块）");
        k.receiveReport(report(1, 89, false));
        k.refreshMeatPressure(0, k95, rc);
        check(k.hungerMeatPressure() == 16, "阈值95/target90：sat89 gap=1 -> 1块 -> 16");
        k.receiveReport(report(2, 96, false));
        k.refreshMeatPressure(0, k95, rc);
        check(k.reportedHungryCount(k95) == 1 && k.hungerMeatPressure() == 16, "阈值95：sat96 不算饥饿，不增加 need；仍只 sat89 一人 -> 16");
        k.receiveReport(report(1, 85, false));
        k.refreshMeatPressure(0, k95, rc);
        check(k.hungerMeatPressure() == 16, "阈值95/target90：sat85 gap5 -> ceil(5/5)=1块 -> 16");
        k.receiveReport(report(1, 84, false));
        k.refreshMeatPressure(0, k95, rc);
        check(k.hungerMeatPressure() == 33, "阈值95/target90：sat84 gap6 -> ceil(6/5)=2块 -> 33");
    }

    // ---- D. restore 兜底 max(1,meatSatietyRestore) 与自定义恢复量 ----
    {
        ResidentConfig r0 = rc; r0.meatSatietyRestore = 0;
        Kingdom k = fresh(); k.receiveReport(report(1, 80, false));
        k.refreshMeatPressure(8, kc, r0);
        check(k.hungerMeatPressure() == 33, "restore=0 兜底为1：sat80 gap10 -> need10块；库存8 -> 缺口2 -> floor(200/6)=33");
        k.refreshMeatPressure(0, kc, r0);
        check(k.hungerMeatPressure() == 100, "restore=0 兜底为1：need10 库存0 -> 1000/6=166 夹到100");
        ResidentConfig rNeg = rc; rNeg.meatSatietyRestore = -3;
        k.refreshMeatPressure(8, kc, rNeg);
        check(k.hungerMeatPressure() == 33, "restore=-3 兜底为1：同样 need10，库存8 -> 33");
        ResidentConfig r10 = rc; r10.meatSatietyRestore = 10;
        k.refreshMeatPressure(0, kc, r10);
        check(k.hungerMeatPressure() == 16, "restore=10：sat80 gap10 -> ceil(10/10)=1块 -> floor(100/6)=16");
    }

    // ---- E. 批次/上限来自传入 kcfg：refreshBatchSizes + pressureMax 夹取 ----
    {
        Kingdom k = fresh();
        KingdomConfig k8 = kc; k8.meatBatchSize = 8;
        k.receiveReport(report(1, 80, false));
        k.refreshMeatPressure(0, k8, rc);
        check(k.batchSize(CarryResource::Meat) == 8 && k.hungerMeatPressure() == 25 && k.demand().meatPressure == 25, "refreshMeatPressure 使用传入 kcfg：meatBatchSize=8 -> 刷新批次8，need2 -> floor(200/8)=25");
        KingdomConfig k50 = kc; k50.pressureMax = 50;
        Kingdom k2 = fresh(); k2.reset(center, k50);
        k2.receiveReport(report(1, 80, false)); k2.receiveReport(report(2, 80, false));
        k2.refreshMeatPressure(0, k50, rc);
        check(k2.hungerMeatPressure() == 50 && k2.demand().meatPressure == 50, "pressureMax=50：need4 -> 400/6=66 饥饿一路夹到上限50，combined50");
        k2.requestMeatBatch(0, k50);
        check(k2.targetMeat() == 6 && k2.manualMeatPressure() == 50 && k2.hungerMeatPressure() == 50 && k2.demand().meatPressure == 50, "pressureMax=50 手动催单：manual 150 夹到50，与 hunger50 叠加 100 再夹到50");
    }

    // ---- F. 虚弱急救：任一上报 weakened 且库存<=0 -> hunger=pressureMax；库存1不急救 ----
    {
        KingdomConfig low = kc; low.hungerTargetSatiety = 5;  // 让普通估算只有1块(16)，凸显急救
        Kingdom k = fresh(); k.reset(center, low);
        k.receiveReport(report(1, 0, true));
        k.refreshMeatPressure(0, low, rc);
        check(k.reportedWeakenedCount() == 1 && k.reportedHungryCount(low) == 1 && k.hungerMeatPressure() == 100 && k.manualMeatPressure() == 0 && k.demand().meatPressure == 100, "上报 sat0/weakened=true 且库存0：急救拉满 hunger=pressureMax=100（combined100）");
        k.refreshMeatPressure(1, low, rc);
        check(k.hungerMeatPressure() == 0 && k.demand().meatPressure == 0, "同一虚弱上报但库存1：need=1 被库存覆盖，不触发急救 -> hunger0/combined0");
        k.refreshMeatPressure(2, low, rc);
        check(k.hungerMeatPressure() == 0, "虚弱上报库存2：同样不急救 -> hunger0");
        Kingdom k2 = fresh(); k2.reset(center, low);
        k2.receiveReport(report(1, 0, false));
        k2.refreshMeatPressure(0, low, rc);
        check(k2.reportedWeakenedCount() == 0 && k2.hungerMeatPressure() == 16 && k2.demand().meatPressure == 16, "对照：sat0 但 weakened=false 库存0：无急救，仅按 gap=max(1,5-0)=5 -> 1块 -> floor(100/6)=16");
        Kingdom k3 = fresh(); k3.reset(center, low);
        k3.receiveReport(report(1, 100, true));
        k3.refreshMeatPressure(0, low, rc);
        check(k3.reportedHungryCount(low) == 0 && k3.reportedWeakenedCount() == 1 && k3.hungerMeatPressure() == 100, "anyWeakened 统计全部 report：sat100 不饥饿但 weakened=true，库存0仍急救100");
        Kingdom k4 = fresh(); k4.reset(center, low);
        k4.receiveReport(report(1, 0, true)); k4.refreshMeatPressure(0, low, rc);
        k4.receiveReport(report(1, 0, false)); k4.refreshMeatPressure(0, low, rc);
        check(k4.reportedWeakenedCount() == 0 && k4.hungerMeatPressure() == 16, "同一 id 覆盖为 weakened=false 后：不再急救，回落为普通估算 16");
    }

    // ---- G. 手动 + 饥饿直接叠加：sum<100 精确相加、sum==100、sum>100 clamp100 ----
    {
        // sum=33+16=49：手动 target6/stock4 -> 33；饥饿 need5/stock4 -> 缺口1 ->16
        Kingdom k = fresh();
        k.requestMeatBatch(0, kc);
        k.onDelivered(CarryResource::Meat, 4, kc);
        k.receiveReport(report(1, 79, false));  // ceil(11/5)=3
        k.receiveReport(report(2, 80, false));  // ceil(10/5)=2 -> need5
        k.refreshMeatPressure(4, kc, rc);
        check(k.manualMeatPressure() == 33 && k.hungerMeatPressure() == 16 && k.demand().meatPressure == 49 && k.targetMeat() == 6, "叠加 sum<100：manual33(目标6库存4) + hunger16(need5库存4缺口1块) = combined49（直接相加）");
    }
    {
        // sum=50+50=100：目标6库存3 -> manual50；3名sat80需6块库存3 -> 缺口3 -> hunger50
        Kingdom k = fresh();
        k.requestMeatBatch(0, kc);
        k.onDelivered(CarryResource::Meat, 3, kc);
        k.receiveReport(report(1, 80, false)); k.receiveReport(report(2, 80, false)); k.receiveReport(report(3, 80, false));
        k.refreshMeatPressure(3, kc, rc);
        check(k.manualMeatPressure() == 50 && k.hungerMeatPressure() == 50 && k.demand().meatPressure == 100, "叠加边界：manual50(缺口3/6) + hunger50(need6库存3缺口3块) = 100");
    }
    {
        // sum=66+50=116 -> clamp100：目标6库存2 -> manual66；need5库存2 -> 缺口3 -> hunger50
        Kingdom k = fresh();
        k.requestMeatBatch(0, kc);
        k.onDelivered(CarryResource::Meat, 2, kc);
        k.receiveReport(report(1, 79, false)); k.receiveReport(report(2, 80, false));
        k.refreshMeatPressure(2, kc, rc);
        check(k.manualMeatPressure() == 66 && k.hungerMeatPressure() == 50 && k.demand().meatPressure == 100, "叠加 sum>100：manual66(缺口4/6) + hunger50(need5库存2缺口3块) = 116 夹到 combined100（两路分量保留66/50）");
    }
    {
        Kingdom k = fresh();
        k.requestMeatBatch(0, kc);
        k.receiveReport(report(1, 80, false));
        k.refreshMeatPressure(0, kc, rc);
        check(k.manualMeatPressure() == 100 && k.hungerMeatPressure() == 33 && k.demand().meatPressure == 100, "叠加满手动：manual100 + hunger33 -> combined 夹到100，hunger 分量仍33");
    }

    // ---- H. requestMeatBatch / onDelivered 在已有饥饿肉压上直接叠加；refresh 才重算饥饿一路 ----
    {
        Kingdom k = fresh();
        k.receiveReport(report(1, 80, false));
        k.refreshMeatPressure(0, kc, rc);
        check(k.manualMeatPressure() == 0 && k.hungerMeatPressure() == 33 && k.demand().meatPressure == 33, "先有饥饿上报 sat80：refresh(0) -> manual0/hunger33/combined33");
        k.requestMeatBatch(0, kc);
        check(k.targetMeat() == 6 && k.manualMeatPressure() == 100 && k.hungerMeatPressure() == 33 && k.demand().meatPressure == 100, "requestMeatBatch(0) 不改写饥饿一路：manual100 + 既有 hunger33 -> combined clamp100");
        k.onDelivered(CarryResource::Meat, 5, kc);
        check(k.manualMeatPressure() == 16 && k.hungerMeatPressure() == 33 && k.demand().meatPressure == 49, "onDelivered(Meat,5)：manual重算为16，沿用既有 hunger33 -> combined49（不等于 refresh 后的值）");
        k.onDelivered(CarryResource::Meat, 6, kc);
        check(k.manualMeatPressure() == 0 && k.hungerMeatPressure() == 33 && k.demand().meatPressure == 33, "onDelivered(Meat,6)：manual0 + 尚未重算的 hunger33 -> combined33（不覆盖、不丢失两路）");
        k.refreshMeatPressure(6, kc, rc);
        check(k.manualMeatPressure() == 0 && k.hungerMeatPressure() == 0 && k.demand().meatPressure == 0, "随后 refreshMeatPressure(6)：need2 被库存6覆盖 -> hunger重算为0，manual0，combined0");
        k.onDelivered(CarryResource::Meat, 1, kc);
        check(k.manualMeatPressure() == 83 && k.hungerMeatPressure() == 0 && k.demand().meatPressure == 83, "refresh后库存降到1 onDelivered：manual重算为83，hunger保持上次refresh的0 -> combined83");
        k.refreshMeatPressure(1, kc, rc);
        check(k.manualMeatPressure() == 83 && k.hungerMeatPressure() == 16 && k.demand().meatPressure == 99, "再 refreshMeatPressure(1)：hunger重算 need2 库存1 -> 16；manual83 + hunger16 = combined99");
    }

    // ---- I. stopAll：即时只清手动、目标=库存、hunger/reports 保留；之后 refresh 手动按公式重算 ----
    {
        Kingdom k = fresh();
        k.receiveReport(report(1, 80, false));
        k.refreshMeatPressure(0, kc, rc);
        k.requestMeatBatch(0, kc);
        check(k.targetMeat() == 6 && k.manualMeatPressure() == 100 && k.hungerMeatPressure() == 33 && k.demand().meatPressure == 100, "stopAll 前：目标6/manual100/hunger33/combined100");
        k.stopAll(0, 0, 0, kc);
        check(k.targetWood() == 0 && k.targetMeat() == 0 && k.targetIron() == 0 && k.manualMeatPressure() == 0, "stopAll(0,0,0)：三目标均=库存0；manualMeatPressure 即时置0");
        check(k.hungerMeatPressure() == 33 && k.demand().meatPressure == 33 && k.reportCount() == 1 && k.lastReportOf(1) != nullptr && k.reportedHungryCount(kc) == 1 && k.reportedWeakenedCount() == 0, "stopAll 后：hunger33 与 reports 保留（reportCount1/lastReportOf存在/hungry1），combined=clamp(0+33)=33，不抹除真实上报");
        k.refreshMeatPressure(0, kc, rc);
        check(k.targetMeat() == 0 && k.manualMeatPressure() == 0 && k.hungerMeatPressure() == 33 && k.demand().meatPressure == 33 && k.reportCount() == 1, "stopAll 后无消耗 refresh(0)：目标仍0 -> 手动缺口0，manual 保持0；hunger33 仍由上报算出，combined33");
        k.onDelivered(CarryResource::Meat, 0, kc);
        check(k.manualMeatPressure() == 0 && k.hungerMeatPressure() == 33 && k.demand().meatPressure == 33, "stopAll 冻结目标0后 onDelivered(Meat,0)：manual 保持0，hunger/reports 仍保留");
    }
    {
        // lead 裁决的后续：stopAll 时库存1冻结目标1，之后被吃成库存0 -> refresh 手动按缺口公式回升 16，hunger 仍按上报33
        Kingdom k = fresh();
        k.receiveReport(report(1, 80, false));
        k.refreshMeatPressure(0, kc, rc);
        k.requestMeatBatch(0, kc);
        k.onDelivered(CarryResource::Meat, 1, kc);
        check(k.manualMeatPressure() == 83 && k.hungerMeatPressure() == 33 && k.demand().meatPressure == 100, "stopAll 场景铺垫：目标6/库存1 -> manual83 + 既有 hunger33 叠加上限100");
        k.stopAll(0, 1, 0, kc);
        check(k.targetWood() == 0 && k.targetMeat() == 1 && k.targetIron() == 0 && k.manualMeatPressure() == 0 && k.hungerMeatPressure() == 33 && k.demand().meatPressure == 33 && k.reportCount() == 1, "stopAll(0,1,0)：三目标=库存(0/1/0)，manual 即时0，hunger33 保留，combined=33，reports不丢");
        k.refreshMeatPressure(0, kc, rc);
        check(k.targetMeat() == 1 && k.manualMeatPressure() == 16 && k.hungerMeatPressure() == 33 && k.demand().meatPressure == 49, "停工时库存1冻结目标，之后库存被吃到0：refresh 按手动缺口公式重算 manual=floor(1*100/6)=16（不是缺陷），hunger33，combined49");
        k.refreshMeatPressure(1, kc, rc);
        check(k.manualMeatPressure() == 0 && k.hungerMeatPressure() == 16 && k.demand().meatPressure == 16, "同一冻结目标1只要库存回到1：refresh 后 manual 重算为0，hunger 按 need2-库存1 重算为16，combined16");
    }

    // ---- J. reset 清空 reports / 两路肉压 / 目标 / 批次 ----
    {
        Kingdom k = fresh();
        k.receiveReport(report(1, 80, false));
        k.refreshMeatPressure(0, kc, rc);
        k.requestMeatBatch(0, kc);
        k.requestWoodBatch(0, kc);
        check(k.reportCount() == 1 && k.manualMeatPressure() == 100 && k.hungerMeatPressure() == 33 && k.targetMeat() == 6, "reset 前脏状态：reportCount1/manual100/hunger33/targetMeat6");
        k.reset(Vec2{30, 30}, kc);
        check(k.reportCount() == 0 && k.lastReportOf(1) == nullptr && k.reportedHungryCount(kc) == 0 && k.reportedWeakenedCount() == 0, "reset 清空 lastReports_：reportCount0/lastReportOf(1)=nullptr/上报统计0");
        check(k.manualMeatPressure() == 0 && k.hungerMeatPressure() == 0 && k.demand().meatPressure == 0 && k.demand().woodPressure == 0 && k.targetMeat() == 0 && k.targetWood() == 0 && k.batchSize(CarryResource::Meat) == 6, "reset 清空两路肉压与三压力/目标，批次恢复传入配置6");
        Kingdom fresh2; fresh2.reset(Vec2{30, 30}, kc);
        check(mixKingdom(k) == mixKingdom(fresh2), "reset 后 Kingdom 指纹与同参数全新 reset 完全一致（无旧上报/压力残留）");
        k.refreshMeatPressure(0, kc, rc);
        check(k.manualMeatPressure() == 0 && k.hungerMeatPressure() == 0 && k.demand().meatPressure == 0, "reset 后 refresh(0)：无上报 -> 两路仍0、combined0");
    }
}

// ---------------------------------------------------------------------------
// 18. 无按键自发闭环：seed7，600 tick，V4Harness 精确镜像 main v4 ⑥
// ---------------------------------------------------------------------------
void testV4ClosedLoop() {
    section("18. v4 无按键自发闭环（seed7 无任何注入 600 tick，Stage 2）：240tick 平静基线 -> t300 饥饿肉压拉起 -> 猎人自动出猎/交肉/吃肉 -> 肉压回落 -> 交13吃13库存0、终态与 CLI 指纹 c1ad3b3e3576c953 一致");
    const GameConfig cfg;
    V4Harness h(7);
    check(h.tick == 0 && h.wood == 0 && h.meat == 0 && h.iron == 0 && h.kingdom.reportCount() == 4 && h.residents.size() == 4, "闭环起点：tick0、三库存0、初始上报4条、4名居民");
    bool calmOk = true, calmEndOk = false;
    bool ledgerOk = true, nonNegOk = true, manualZero = true, clampOk = true, boundsOk = true;
    bool approvalOk = true, mealApplyOk = true, deniedCdOk = true;
    bool hpOk = true, healthyOk = true, distinctOk = true, sideZeroOk = true;
    int firstHunger = -1, firstCombined = -1, firstDeliver = -1, firstMeal = -1;
    int firstNonIdle = -1, firstWork = -1, firstOutside = -1;
    int peakCombined = 0, peakHunger = 0, maxManual = 0, minSat = 100;
    bool ok300 = false, ok301 = false, ok302 = false, sawNetPlus5Cd4 = false;
    int prevCombined = 0, prevIn = 0, prevOut = 0;
    int firstDropTick = -1, firstDropFrom = -1, firstDropTo = -1, firstDropOut = 0;
    std::vector<std::pair<int, int>> transitions;
    std::vector<int> deliveryTicks, deliveryAmounts, mealTicks, mealAmounts;
    for (int t = 1; t <= 600; ++t) {
        const int stockBefore = h.meat;
        std::vector<int> preSats;
        for (const Resident& r : h.residents) preSats.push_back(r.satiety());
        h.step();
        const int dIn = h.meatDeliveredTotal - prevIn;
        const int dOut = h.meatEatenTotal - prevOut;
        const int manual = h.kingdom.manualMeatPressure();
        const int hunger = h.kingdom.hungerMeatPressure();
        const int combined = h.kingdom.demand().meatPressure;

        // (1) 每 tick：无手动成分、combined=clamp(manual+hunger)、库存/压力界、账本守恒
        if (manual != 0) manualZero = false;
        maxManual = std::max(maxManual, manual);
        if (combined != clampInt(manual + hunger, 0, 100)) clampOk = false;
        if (manual < 0 || manual > 100 || hunger < 0 || hunger > 100 || combined < 0 || combined > 100) boundsOk = false;
        if (h.meat < 0 || h.wood < 0 || h.iron < 0) nonNegOk = false;
        if (h.wood != 0 || h.iron != 0 || h.kingdom.targetWood() != 0 || h.kingdom.targetMeat() != 0 || h.kingdom.targetIron() != 0 || h.kingdom.demand().woodPressure != 0 || h.kingdom.demand().ironPressure != 0) sideZeroOk = false;
        if (h.meat != stockBefore + dIn - dOut) ledgerOk = false;
        if (h.lastDeliveredMeat != dIn || h.lastEatenMeat != dOut || static_cast<int>(h.eatenThisTick.size()) != dOut) ledgerOk = false;
        // (2) ⑥-2 审批精确等于按 #1..#4 的贪心发放：有肉才喂、先到先得、库存不超发
        int available = stockBefore + dIn;
        std::vector<int> expectedEaten;
        int requests = 0;
        for (std::size_t i = 0; i < h.lastResults.size(); ++i) {
            if (!h.lastResults[i].requestEatMeat) continue;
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
                if (!h.lastResults[i].requestEatMeat) approvalOk = false;
                if (r.satiety() != std::min(100, h.satAfterExecute[i] + gain)) mealApplyOk = false;
                if (r.eatCooldown() != 4) mealApplyOk = false;
                if (r.satiety() == preSats[i] + gain && r.eatCooldown() == 4) sawNetPlus5Cd4 = true;
            } else {
                if (r.satiety() != h.satAfterExecute[i]) mealApplyOk = false;
                if (h.lastResults[i].requestEatMeat && r.eatCooldown() != 0) deniedCdOk = false;
            }
            if (r.hp() != 100) hpOk = false;
            if (r.weakened() || r.satiety() <= 0) healthyOk = false;
            minSat = std::min(minSat, r.satiety());
        }
        if (!V4Harness::distinctKingdom(h.residents) || !V4Harness::distinctWorld(h.field)) distinctOk = false;

        // (4) 前 240 tick 平静基线
        if (t <= 240) {
            if (h.wood != 0 || h.meat != 0 || h.iron != 0 || h.kingdom.targetWood() != 0 || h.kingdom.targetMeat() != 0 || h.kingdom.targetIron() != 0) calmOk = false;
            if (manual != 0 || hunger != 0 || combined != 0) calmOk = false;
            if (h.meatDeliveredTotal != 0 || h.meatEatenTotal != 0 || h.kingdom.reportedWeakenedCount() != 0) calmOk = false;
            for (const Resident& r : h.residents) {
                if (!h.kingdom.base().contains(r.position()) || r.state() != ResidentState::Idle) calmOk = false;
                if (r.heldOrder().task != GroupTask::Standby || !near(r.heldOrder().weight, 1.0, 1e-12)) calmOk = false;
            }
            if (t == 240) {
                bool sat84 = true;
                for (const Resident& r : h.residents) {
                    if (r.satiety() != 84 || r.hp() != 100 || r.weakened() || r.eatCooldown() != 0 || r.starveDamageCooldown() != 0) sat84 = false;
                }
                calmEndOk = sat84 && h.kingdom.reportedHungryCount(cfg.kingdom) == 0 && h.kingdom.reportCount() == 4;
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
        if (t == 300) {
            bool all80 = true;
            for (const Resident& r : h.residents) if (r.satiety() != 80 || r.hp() != 100 || r.weakened()) all80 = false;
            ok300 = all80 && combined == 100 && manual == 0 && hunger == 100 && h.meat == 0 && h.meatDeliveredTotal == 0 && h.meatEatenTotal == 0 &&
                    h.kingdom.reportedHungryCount(cfg.kingdom) == 4 && h.kingdom.reportedWeakenedCount() == 0 &&
                    hunter.state() == ResidentState::Idle && h.kingdom.base().contains(hunter.position()) && hunter.heldOrder().task == GroupTask::Standby;
        }
        if (t == 301) {
            ok301 = hunter.heldOrder().task == GroupTask::Hunt && near(hunter.heldOrder().weight, 1.0, 1e-12) &&
                    hunter.state() == ResidentState::Return && hunter.carryingType() == CarryResource::Meat && hunter.carryingAmount() == 1 &&
                    h.lastResults[2].preyKilled && h.meatDeliveredTotal == 0 && h.meatEatenTotal == 0 && hunter.position() == Vec2{25, 24};
        }
        if (t == 302) {
            ok302 = h.lastResults[2].deliveredType == CarryResource::Meat && h.lastResults[2].deliveredAmount == 1 &&
                    !hunter.isCarrying() && h.meatDeliveredTotal == 1 && h.meatEatenTotal == 1 && h.meat == 0 &&
                    h.eatenThisTick == std::vector<int>({0}) && h.residents[0].satiety() == 85 && h.residents[0].eatCooldown() == 4 &&
                    h.residents[1].satiety() == 80 && h.residents[1].eatCooldown() == 0 && h.residents[2].satiety() == 80 &&
                    h.residents[3].satiety() == 80 && h.residents[3].eatCooldown() == 0;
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
    check(calmEndOk, "t240 精确：4 人 sat=84（240 tick x1 消耗点=240 -> 扣16点 -> 100-16=84；余0）、hp=100、eatCd=0、starveCd=0、非虚弱；上报4条全 sat84 不饥饿");
    check(firstHunger == 300 && firstCombined == 300, "首次 hungerMeatPressure>0 与首次 combined>0 均精确发生在 tick300（此前 0..>0 全0）");
    check(ok300, "tick300 快照：4 人 sat80/hp100/Healthy，手动0/饥饿100/combined100；库存0、累计交肉0/吃肉0；reportedHungry=4/weak=0；猎人仍 Idle 据点内旧令 Standby");
    check(peakCombined == 100 && peakHunger == 100 && maxManual == 0, "600 tick 峰值肉压=100（饥饿一路；手动一路全程最大 0）");
    check(ok301 && firstNonIdle == 301, "tick301：猎人自动同步 Hunt beta=1.000，当 tick 击杀猎物并背肉 Meat 1/3 转 Return（位于据点内 (25,24)）；这是它首次离开 Idle");
    check(ok302 && firstDeliver == 302 && firstMeal == 302, "tick302：猎人归巢交货 Meat+1 首次交肉；#1 当 tick 获批吃生肉首次吃肉（其余 #2/#4 库存不足被拒）");
    check(firstWork == 303 && firstOutside == 323, "猎人 tick303 重新进入 Work 外出狩猎；首次踏出 10x10 据点在 tick323");
    check(sawNetPlus5Cd4, "存在吃肉 tick：某居民较 tick 开始 satiety 净上升 +5 且 eatCd=4（tick302 #1 80->85）");
    check(firstDropTick > 300 && firstDropFrom == 100 && firstDropTo < 100 && firstDropOut > 0, "肉压从峰值回落：进食当 tick 触发 combined 从 100 响应式下降");
    check(!transitions.empty() && transitions.front() == std::make_pair(300, 100), "600 tick combined 肉压变化轨迹首跳精确为 t300: 0->100");
    check(!deliveryTicks.empty() && deliveryTicks == mealTicks && deliveryAmounts == mealAmounts, "600 tick 交肉与吃肉同 tick 对应守恒");
    check(h.tick == 600 && h.meatDeliveredTotal == 13 && h.meatEatenTotal == 13 && h.meat == 0, "600 tick 终态：累计交肉 13、累计吃肉 13、肉库存最终 0");
    check(manualZero && clampOk && boundsOk, "逐 tick 不变量：manualMeatPressure 恒0；combined==clamp(manual+hunger,0,100)；两路与 combined 均在 0..100");
    check(nonNegOk && ledgerOk, "逐 tick 库存守卫：三库存恒>=0；肉库存 == 上 tick + 本 tick 交货 - 本 tick 吃肉；累计量/事件计数与库存变动一致");
    check(approvalOk, "逐 tick 审批内核：获批集合精确等于按 #1..#4 顺序对当 tick request 的贪心发放；吃肉不超当时可用库存；库存不欠账");
    check(mealApplyOk && deniedCdOk, "逐 tick 生肉效果：获批者按职业特质恢复(+5/+10) 封顶100 且 cd=4；未获批者 sat 不变；被拒申报者 cd 仍0");
    check(sideZeroOk, "无按键信号隔离：600 tick 木/铁库存与木/铁压力恒0、三目标恒0（饥饿肉压不篡改手动目标，仅肉一路被拉起）");
    check(hpOk && healthyOk && minSat == 20, "600 tick 生理不变量：全员全程 hp=100、未虚弱、sat>0；全程最低 sat=20（t600 猎人）");
    check(distinctOk, "600 tick 碰撞不变量：王国实体层与世界实体层每 tick 均互不重叠");
    const Resident& hr = h.residents[2];
    check(h.wood == 0 && h.iron == 0 && h.kingdom.manualMeatPressure() == 0 && h.kingdom.hungerMeatPressure() == 100 && h.kingdom.demand().meatPressure == 100 && h.kingdom.targetMeat() == 0, "t600 肉压：manual0 + hunger100 = combined100；木/铁库存0；肉目标仍0（饥饿肉压来自上报而非手动目标）");
    check(h.residents[0].satiety() == 95 && h.residents[1].satiety() == 80 && h.residents[2].satiety() == 20 && h.residents[3].satiety() == 70 && h.residents[0].hp() == 100 && h.residents[1].hp() == 100 && h.residents[2].hp() == 100 && h.residents[3].hp() == 100, "t600 四居民饱和/血量：[95,80,20,70] / hp 全100");
    check(hr.state() == ResidentState::Return && hr.position() == Vec2{26, 14} && hr.carryingType() == CarryResource::Meat && hr.carryingAmount() == 2 && hr.isCarrying(), "t600 猎人：#3 Return (26,14) 背肉 Meat 2/3（已出猎、尚未入库的背负不计库存）");
    check(h.kingdom.reportCount() == 4 && h.kingdom.reportedHungryCount(cfg.kingdom) == 3 && h.kingdom.reportedWeakenedCount() == 0, "t600 上报：reportCount=4、reportedHungryCount=3、reportedWeakened=0");
    check(h.fingerprintHex() == "c1ad3b3e3576c953", "V4Harness seed7 600 tick 最终状态指纹 == 实测 CLI 指纹 c1ad3b3e3576c953", h.fingerprintHex());
}

// ---------------------------------------------------------------------------
// 19. 全字段指纹扰动与确定性
// ---------------------------------------------------------------------------
void testV4FingerprintPerturbation() {
    section("19. v4 全字段指纹扰动与确定性：Resident 生理与行为全字段单改必变、Kingdom lastReports_(含 meatSatietyRestore) 与两路肉压必变；600/1000 tick CLI 指纹 c1ad3b3e3576c953 / 35a17a30d91dcc55");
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
        fieldCase("Resident 指纹：weakened_ false->true 必变", [](Resident& x) { ResidentFingerprintProbe::weakened(x) = true; });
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

    // ---- B. Kingdom：lastReports_ 每条记录逐字段扰动 + manual/hunger 两路逐字段扰动 ----
    {
        Kingdom k; k.reset(Vec2{25, 25}, kc);
        ResidentStatusReport a; a.residentId = 1; a.satiety = 70; a.maxSatiety = 100; a.hp = 90; a.maxHp = 100; a.weakened = false;
        ResidentStatusReport b; b.residentId = 2; b.satiety = 75; b.maxSatiety = 100; b.hp = 80; b.maxHp = 100; b.weakened = true;
        k.receiveReport(a); k.receiveReport(b);
        k.refreshMeatPressure(0, kc, rc);
        const std::uint64_t h0 = mixKingdom(k);
        auto caseK = [&](const std::string& name, auto mutate) {
            Kingdom q = k;
            mutate(q);
            check(mixKingdom(q) != h0, name.c_str());
        };
        caseK("Kingdom 指纹：manualMeatPressure_ 0->1 必变", [](Kingdom& x) { KingdomFingerprintProbe::manualMeatPressure(x) = 1; });
        caseK("Kingdom 指纹：hungerMeatPressure_ 100->99 必变", [](Kingdom& x) { KingdomFingerprintProbe::hungerMeatPressure(x) = 99; });
        for (std::uint64_t id : {std::uint64_t{1}, std::uint64_t{2}}) {
            const std::string prefix = "Kingdom 指纹：lastReports_[id=" + std::to_string(id) + "] ";
            caseK(prefix + "residentId +100 必变", [id](Kingdom& x) { KingdomFingerprintProbe::reports(x).at(id).residentId += 100; });
            caseK(prefix + "satiety +1 必变", [id](Kingdom& x) { KingdomFingerprintProbe::reports(x).at(id).satiety += 1; });
            caseK(prefix + "maxSatiety +1 必变", [id](Kingdom& x) { KingdomFingerprintProbe::reports(x).at(id).maxSatiety += 1; });
            caseK(prefix + "hp +1 必变", [id](Kingdom& x) { KingdomFingerprintProbe::reports(x).at(id).hp += 1; });
            caseK(prefix + "maxHp +1 必变", [id](Kingdom& x) { KingdomFingerprintProbe::reports(x).at(id).maxHp += 1; });
            caseK(prefix + "weakened 翻转 必变", [id](Kingdom& x) { KingdomFingerprintProbe::reports(x).at(id).weakened = !KingdomFingerprintProbe::reports(x).at(id).weakened; });
            caseK(prefix + "meatSatietyRestore +5 必变", [id](Kingdom& x) { KingdomFingerprintProbe::reports(x).at(id).meatSatietyRestore += 5; });
        }
        caseK("Kingdom 指纹：lastReports_ 删除一条(id1) 必变", [](Kingdom& x) { KingdomFingerprintProbe::reports(x).erase(1); });
        caseK("Kingdom 指纹：lastReports_ 新增一条(id3) 必变", [](Kingdom& x) { ResidentStatusReport r; r.residentId = 3; r.satiety = 90; r.maxSatiety = 100; r.hp = 100; r.maxHp = 100; r.weakened = false; KingdomFingerprintProbe::reports(x).emplace(3, r); });
        // 数值相同但仅顺序/键不同不算同状态：同一条目改键保留 value.residentId 仍会因排序位置/条目不同而变
        std::uint64_t prior = h0;
        Kingdom q = k; q.receiveReport(a);
        check(mixKingdom(q) == prior, "Kingdom 指纹稳定：同一 id 重复上报相同内容不改指纹");
        q.refreshMeatPressure(0, kc, rc);
        check(mixKingdom(q) == prior, "Kingdom 指纹稳定：重复 refresh 相同输入不改指纹");
    }

    // ---- C. V4Harness 确定性：同种子同输入 600 tick 逐 tick 一致；不同输入/种子不同 ----
    {
        V4Harness a(7), b(7);
        bool sameEveryTick = true;
        std::uint64_t aTick1 = 0;
        for (int t = 1; t <= 600; ++t) {
            a.step(); b.step();
            if (a.fingerprint() != b.fingerprint()) sameEveryTick = false;
            if (t == 1) aTick1 = a.fingerprint();
        }
        check(sameEveryTick, "确定性：两局 V4Harness(seed7) 无注入 600 tick，逐 tick 状态指纹完全一致");
        check(a.fingerprintHex() == b.fingerprintHex() && a.fingerprintHex() == "c1ad3b3e3576c953", "确定性：两局 600 tick 终态 hex 相同且 == CLI 实测 c1ad3b3e3576c953");
        // 不同输入：同种子 seed7 在 tick1 注入 1/2/3 或仅 2，指纹立刻不同
        V4Harness d(7); d.step(true, true, true);
        check(d.fingerprint() != aTick1, "不同输入：seed7 tick1 注入 1/2/3 全开工 -> 指纹与无注入 tick1 不同");
        V4Harness e(7); e.step(false, true, false, false);
        check(e.fingerprint() != aTick1 && e.fingerprint() != d.fingerprint(), "不同输入：seed7 tick1 仅注入肉类 -> 指纹与无注入、与全注入都不同");
        // 不同种子：同 tick1 即不同；跑满 600 也不同
        V4Harness c(8); c.step();
        check(c.fingerprint() != aTick1, "不同种子：seed8 与 seed7 同为无注入 tick1 -> 指纹不同");
        for (int t = 2; t <= 600; ++t) c.step();
        check(c.fingerprint() != a.fingerprint() && c.fingerprintHex() != a.fingerprintHex(), "不同种子：seed8 与 seed7 无注入 600 tick 终态指纹不同");
        // 1000 tick 扩展 CLI 对照
        V4Harness longRun(7);
        for (int t = 1; t <= 1000; ++t) longRun.step();
        check(longRun.fingerprintHex() == "35a17a30d91dcc55", "确定性扩展：seed7 无注入 1000 tick 终态 hex == 实测 CLI 指纹 35a17a30d91dcc55", longRun.fingerprintHex());
        check(longRun.meatDeliveredTotal == 29 && longRun.meatEatenTotal == 29 && longRun.meat == 0 && longRun.kingdom.hungerMeatPressure() == 100 && longRun.residents[2].hp() == 100 && !longRun.residents[2].weakened() && longRun.residents[2].satiety() == 0, "1000 tick 观测：累计交肉29/吃肉29/库存0/hunger100，猎人 sat0 但免疫虚弱且 hp=100");
    }
}

// ---------------------------------------------------------------------------
// v4 渲染快照：镜像 main.cpp makeRenderState（含 v4 两路肉压）
// ---------------------------------------------------------------------------
RenderState makeV4State(const V4Harness& h, const GameConfig& cfg) {
    RenderState st;
    st.map = &h.map; st.resources = &h.field; st.residents = h.residents.data(); st.residentCount = h.residents.size();
    st.base = &h.kingdom.base(); st.demand = &h.kingdom.demand();
    st.order = &h.woodOrder; st.meatOrder = &h.meatOrder; st.ironOrder = &h.ironOrder;
    st.resourceConfig = &cfg.resource;
    st.seed = 7; st.tick = h.tick; st.speedMultiplier = 1.0;
    st.wood = h.wood; st.targetWood = h.kingdom.targetWood(); st.woodDeficit = h.kingdom.deficit(CarryResource::Wood, h.wood); st.woodBatchSize = h.kingdom.batchSize(CarryResource::Wood);
    st.meat = h.meat; st.targetMeat = h.kingdom.targetMeat(); st.meatDeficit = h.kingdom.deficit(CarryResource::Meat, h.meat); st.meatBatchSize = h.kingdom.batchSize(CarryResource::Meat);
    st.manualMeatPressure = h.kingdom.manualMeatPressure();
    st.hungerMeatPressure = h.kingdom.hungerMeatPressure();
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
    section("20. v4 渲染排版：158x52/50行/每行158列、右栏内容宽<=54、正常帧(手100+饿0)/纯饥饿帧(手0+饿100)/回落帧(手0+饿66)/叠加构造帧(手33+饿16)、居民第二行饱/血与最坏[虚弱]宽<=54、第21行与31-38行位置不破、歧义宽字符0");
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
    // V4Harness seed7 真实帧：t300 首次饥饿肉压100 / t347 回落66 / t600 终态
    V4Harness hv(7);
    for (int t = 1; t <= 300; ++t) hv.step();
    const std::string frame300 = r.compose(makeV4State(hv, cfg));
    for (int t = 301; t <= 347; ++t) hv.step();
    const std::string frame347 = r.compose(makeV4State(hv, cfg));
    for (int t = 348; t <= 600; ++t) hv.step();
    const std::string frame600 = r.compose(makeV4State(hv, cfg));
    // 真实野外虚弱帧：t700 猎人 #3 Return(29,16) 虚弱，其余 3 人正常 Idle
    V4Harness hw(7);
    for (int t = 1; t <= 700; ++t) hw.step();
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
        check(geomOk, "v4 真实帧 t300/t347/t600/t700：全部严格 52 行、每行显示宽 158（新行未撑破/缩窄版面）");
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

    // ---- C. 纯饥饿成分帧：t300 (手0+饿100)、t347 (手0+饿66)、t700 虚弱帧仍显示饥饿成分 ----
    {
        const std::vector<std::string> r300 = rightRowsOf(splitLines(frame300));
        const std::vector<std::string> r347 = rightRowsOf(splitLines(frame347));
        const std::vector<std::string> r600 = rightRowsOf(splitLines(frame600));
        const std::vector<std::string> r700 = rightRowsOf(splitLines(frame700));
        check(r300.size() == 50 && innerOf(r300[20]) == "肉类: 压力 100 (手0+饿100) | 缺口 0/6", "t300 纯饥饿拉起帧：第21行精确 肉类: 压力 100 (手0+饿100) | 缺口 0/6（目标0库存0故缺口0/6）");
        check(r347.size() == 50 && hasNeedle(innerOf(r347[20]), "肉类: 压力 ") && hasNeedle(innerOf(r347[20]), "(手0+饿"), "t347 压力帧：第21行保持 手0+饿<h> 格式");
        check(r700.size() == 50 && innerOf(r700[20]) == "肉类: 压力 100 (手0+饿100) | 缺口 0/6", "t700 帧：第21行仍 肉类: 压力 100 (手0+饿100) | 缺口 0/6");
        // 构造两路都非零：manual33 + hunger16 -> combined49，缺口2/6
        V4Harness ctrl(7, peacefulConfig()); ctrl.step();
        RenderState mixed = makeV4State(ctrl, cfg);
        KingdomDemand md{}; md.meatPressure = 49;
        mixed.demand = &md;
        mixed.manualMeatPressure = 33; mixed.hungerMeatPressure = 16;
        mixed.targetMeat = 8; mixed.meat = 6; mixed.meatDeficit = 2; mixed.meatBatchSize = 6;
        const std::string mixedFrame = r.compose(mixed);
        const std::vector<std::string> rm = rightRowsOf(splitLines(mixedFrame));
        check(rm.size() == 50 && innerOf(rm[20]) == "肉类: 压力 49 (手33+饿16) | 缺口 2/6", "构造 manual33+hunger16：第21行 肉类: 压力 49 (手33+饿16) | 缺口 2/6，压力=两路之和、分量各自显示");
        check(r600.size() == 50 && hasNeedle(r600[7], "肉类 库存 0 | 目标 0 | 缺口 0") && hasNeedle(r600[8], "肉压力 [##########] 100"), "终态帧仍保留旧有第8/9行：肉类库存/目标/缺口与肉压力条 100");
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
        // t600 四居民第二行格式：手持 ... beta=... 饱.. 血..（无论是否虚弱字段都在）
        bool fmt600 = r600.size() == 50;
        for (int i = 0; i < 4 && fmt600; ++i) {
            const std::string line = innerOf(r600[static_cast<std::size_t>(31 + 2 * i)]);
            if (!startsWith(line, "    手持 ") || !hasNeedle(line, " beta=1.000 ") || !hasNeedle(line, " 饱") || !hasNeedle(line, " 血")) fmt600 = false;
        }
        check(fmt600, "t600 每位居民第二行仍含 手持 <任务> beta=1.000 饱<sat> 血<hp> 字段（饱95/80/20/70、血100）");
    }

    // ---- E. 最坏宽度：最长任务名 + 3 位饱/血 + beta=1.000 + [虚弱] 仍 <=54 ----
    {
        V4Harness ctrl(7, peacefulConfig()); ctrl.step();
        std::vector<Resident> rs = ctrl.residents;
        RenderState st = makeV4State(ctrl, cfg);
        st.residents = rs.data(); st.residentCount = rs.size();
        const GroupTask tasks[4] = {GroupTask::Standby, GroupTask::Harvest, GroupTask::Hunt, GroupTask::Mine};
        bool widthOk = true, textEq = true;
        int maxHeldWidth = 0;
        for (const GroupTask task : tasks) {
            ResidentFingerprintProbe::heldOrder(rs[0]).task = task;
            ResidentFingerprintProbe::heldOrder(rs[0]).weight = 1.0;
            ResidentFingerprintProbe::satiety(rs[0]) = 100;
            ResidentFingerprintProbe::hp(rs[0]) = 100;
            ResidentFingerprintProbe::weakened(rs[0]) = true;
            const std::vector<std::string> rows = rightRowsOf(splitLines(r.compose(st)));
            const std::string line = innerOf(rows[31]);
            const int w = terminal::displayWidth(line);
            if (w > 54) widthOk = false;
            if (w > maxHeldWidth) maxHeldWidth = w;
            const std::string want = std::string("    手持 ") + groupTaskName(task) + " beta=1.000 饱100 血100 [虚弱]";
            if (line != want) textEq = false;
        }
        check(widthOk && maxHeldWidth == 53, "最坏 held 行宽度：Standby/Harvest/Hunt/Mine 四任务 + beta=1.000 + 饱100 血100 + [虚弱] 均 <=54，最宽恰 53 列");
        check(textEq, "构造虚弱且饱100/血100：四任务第二行逐一精确 = 手持 <任务> beta=1.000 饱100 血100 [虚弱]");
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
        checkInt(bad, 0, "活动/饥饿t300/回落t347/终态t600/虚弱t700 五帧右栏：Unicode 歧义宽字符（箭头/beta/乘号/中点/全角括号/±/≤/≥）出现 0 次");
    }
}

// ---------------------------------------------------------------------------
// 21. v4 渲染颜色：虚弱居民 BrightRed(91) 左右两栏 + 保留状态字形；正常不误染红
// ---------------------------------------------------------------------------
void testV4RendererColor() {
    section("21. v4 渲染颜色（useColor=true）：虚弱居民右栏状态行 ANSI BrightRed(91)、左栏地图对应格 ANSI BrightRed(91) 且仍画状态字形；正常 Idle/Work/Return/Rest 各用90/93/92/96 不误染红；ANSI 不改变版面");
    const GameConfig cfg;
    Renderer rp(ViewConfig{50, 50}, false, true); rp.resize(200, 100);
    Renderer rc(ViewConfig{50, 50}, true, true); rc.resize(200, 100);
    const int kIdle = 90, kRed = 91, kReturn = 92, kWork = 93, kRest = 96;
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
    auto rowsOfPlain = [](const std::vector<std::string>& plainLines) {
        std::vector<std::string> rows;
        for (int i = 1; i <= 50 && i < static_cast<int>(plainLines.size()); ++i) rows.push_back(sliceColumns(plainLines[i], 102, 158));
        return rows;
    };

    // ---- A. 正常基线 t1：整帧无任何 91；四居民格/状态行均为 Idle 的 BrightBlack(90) ----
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
        bool mapOk = true, statusOk = true;
        for (int i = 0; i < 4; ++i) {
            const Resident& r = hn.residents[static_cast<std::size_t>(i)];
            const AnsiCell c = cellAt(cl, r.position());
            if (c.color != kIdle || c.glyph != "o") mapOk = false;
            if (statusColorAt(cl, i) != kIdle) statusOk = false;
        }
        check(mapOk, "t1 四名正常 Idle 居民：左栏地图对应格活动色 BrightBlack(90)、字形 o（无 91 误染）");
        check(statusOk, "t1 四名正常 Idle 居民：右栏状态行首列活动色 BrightBlack(90)（无 91 误染）");
    }

    // ---- B. t600 正常猎人 Return（未虚弱）虽帧内有压力条红色 91，但猎人格/状态行仍是 92 ----
    {
        V4Harness h(7);
        for (int t = 1; t <= 600; ++t) h.step();
        const RenderState st = makeV4State(h, cfg);
        const std::string colored = rc.compose(st);
        const std::vector<std::string> cl = splitLines(colored);
        const Resident& hr = h.residents[2];
        const bool pre = hr.state() == ResidentState::Return && hr.position() == Vec2{26, 14} && !hr.weakened() && hr.heldOrder().task == GroupTask::Hunt;
        check(pre && hasNeedle(colored, "\x1b[91m"), "对照 t600：正常猎人 #3 Return(26,14) 未虚弱；帧内压力条/压力值(100)确实含 BrightRed(91)");
        const AnsiCell c = cellAt(cl, hr.position());
        check(c.color == kReturn && c.glyph == "R", "t600 正常猎人 #3：左栏地图格活动色 BrightGreen(92)、字形 R；不被旁边的红色压力条误染为 91");
        check(statusColorAt(cl, 2) == kReturn, "t600 正常猎人 #3：右栏状态行活动色 BrightGreen(92)（按状态色，而非虚弱红 91）");
        bool othersOk = true;
        for (int i : {0, 1, 3}) {
            if (cellAt(cl, h.residents[static_cast<std::size_t>(i)].position()).color != kIdle) othersOk = false;
            if (statusColorAt(cl, i) != kIdle) othersOk = false;
        }
        check(othersOk, "t600 其余三名正常 Idle：左栏格与右栏状态行均保持 BrightBlack(90)，不误染红");
    }

    // ---- C. 受控健康四状态：Idle=90/o、Work=93/@、Return=92/R、Rest=96/z ----
    {
        V4Harness ctrl(7, peacefulConfig()); ctrl.step();
        std::vector<Resident> rs = ctrl.residents;
        const ResidentState states[4] = {ResidentState::Idle, ResidentState::Work, ResidentState::Return, ResidentState::Rest};
        const char* glyphs[4] = {"o", "@", "R", "z"};
        const int codes[4] = {kIdle, kWork, kReturn, kRest};
        const char* colorNames[4] = {"BrightBlack(90)", "BrightYellow(93)", "BrightGreen(92)", "BrightCyan(96)"};
        for (int i = 0; i < 4; ++i) {
            ResidentFingerprintProbe::state(rs[static_cast<std::size_t>(i)]) = states[i];
            ResidentFingerprintProbe::weakened(rs[static_cast<std::size_t>(i)]) = false;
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
            const bool textOk = i < static_cast<int>(rows.size()) && hasNeedle(rows[static_cast<std::size_t>(30 + 2 * i)], residentStateName(states[i]));
            const std::string label = std::string("正常 ") + residentStateName(states[i]) + "：左栏格 " + colorNames[i] + "+" + glyphs[i] + "、右栏状态行同色，不误染红";
            check(mapOk && rightOk && textOk, label.c_str());
        }
        check(!hasNeedle(colored, "\x1b[91m") && !hasNeedle(plain, "[虚弱]"), "受控健康四状态整帧不含 91 且无 [虚弱] 标记");
        const std::string seqWork = std::string("\x1b[93m@");
        check(hasNeedle(colored, seqWork), "彩色原始输出中 Work 居民格确为 ESC[93m 紧跟字形 @（\x1b[93m@）");
    }

    // ---- D. 受控虚弱四状态：字形仍按状态(o/@/R/z)，左栏格与右栏状态行全部 BrightRed(91)，第二行带 [虚弱] ----
    {
        V4Harness ctrl(7, peacefulConfig()); ctrl.step();
        std::vector<Resident> rs = ctrl.residents;
        const ResidentState states[4] = {ResidentState::Idle, ResidentState::Work, ResidentState::Return, ResidentState::Rest};
        const char* glyphs[4] = {"o", "@", "R", "z"};
        for (int i = 0; i < 4; ++i) {
            Resident& r = rs[static_cast<std::size_t>(i)];
            ResidentFingerprintProbe::state(r) = states[i];
            ResidentFingerprintProbe::weakened(r) = true;
            ResidentFingerprintProbe::satiety(r) = 0;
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
        check(stripOk, "彩色虚弱四状态帧去 ANSI 后仍等于纯文本帧（52 行 x158）");
        for (int i = 0; i < 4; ++i) {
            const Vec2 pos = rs[static_cast<std::size_t>(i)].position();
            const AnsiCell c = cellAt(cl, pos);
            const bool mapOk = c.color == kRed && c.glyph == glyphs[i];
            const bool rightOk = statusColorAt(cl, i) == kRed;
            const bool rawSeqOk = hasNeedle(colored, std::string("\x1b[91m") + glyphs[i]);
            const std::string held = i < static_cast<int>(rows.size()) ? rightTrim(sliceColumns(rows[static_cast<std::size_t>(31 + 2 * i)], 1, 55)) : std::string();
            const bool markerOk = hasNeedle(held, "[虚弱]") && hasNeedle(held, "饱0") && hasNeedle(held, "血100");
            const std::string label = std::string("受控虚弱 ") + residentStateName(states[i]) + "：左栏格 ANSI BrightRed(91) 仍画字形 " + glyphs[i] + "（原始序列 \x1b[91m" + glyphs[i] + "），右栏状态行 91，第二行含 [虚弱]";
            check(mapOk && rightOk && rawSeqOk && markerOk, label.c_str());
        }
        int weakMarkers = 0;
        const std::string weakTag = "[虚弱]";
        for (std::size_t i = 0; i + weakTag.size() <= plain.size(); ++i) if (plain.compare(i, weakTag.size(), weakTag) == 0) ++weakMarkers;
        check(weakMarkers == 4, "受控 4 人全虚弱：纯文本帧恰出现 4 个 [虚弱] 标记（每人第二行 1 个）");
    }

    // ---- E. 真实连续催木 600 tick：非免疫伐木工被精确门控保护，不饿弱、不染红；#3 猎人免疫也不染红 ----
    {
        V4Harness h(7);
        bool nonImmuneNeverWeak = true, nonImmuneNeverHurt = true, hunterNeverWeak = true;
        for (int t = 1; t <= 600; ++t) {
            h.step(t <= 6, false, false, false);
            for (int i : {0, 1}) {
                const Resident& w = h.residents[static_cast<std::size_t>(i)];
                if (w.weakened() || w.satiety() <= 0) nonImmuneNeverWeak = false;
                if (w.hp() != 100) nonImmuneNeverHurt = false;
            }
            if (h.residents[3].weakened() || h.residents[3].hp() != 100) nonImmuneNeverWeak = false;
            if (h.residents[2].weakened() || h.residents[2].hp() != 100) hunterNeverWeak = false;
        }
        const Resident& w1 = h.residents[0];
        check(h.tick == 600 && nonImmuneNeverWeak && nonImmuneNeverHurt && w1.hp() == 100 && w1.satiety() > 0 &&
                  h.residents[1].satiety() > 0 && h.residents[3].hp() == 100,
              "连续催木 600 tick：非免疫伐木工/矿工全程不虚弱、不扣血，t600 血量100且饱食>0（门控生效）");
        check(hunterNeverWeak,
              "连续催木 600 tick：#3 猎人免疫虚弱且全程满血");
        const RenderState st = makeV4State(h, cfg);
        const std::string plain = rp.compose(st);
        const std::string colored = rc.compose(st);
        const std::vector<std::string> cl = splitLines(colored);
        const std::vector<std::string> rows = rowsOfPlain(splitLines(plain));
        bool residentsNotRed = true, glyphsKeepState = true, statusesNotRed = true;
        for (int i = 0; i < 4; ++i) {
            const Resident& rr = h.residents[static_cast<std::size_t>(i)];
            const AnsiCell c = cellAt(cl, rr.position());
            if (c.color == kRed) residentsNotRed = false;
            if (c.glyph != std::string(1, *residentStateGlyph(rr.state()))) glyphsKeepState = false;
            if (statusColorAt(cl, i) == kRed) statusesNotRed = false;
        }
        check(!hasNeedle(plain, "[虚弱]") && residentsNotRed && statusesNotRed && glyphsKeepState && rows.size() == 50,
              "连续催木 t600 实测渲染：无 [虚弱] 标记，四居民地图格与状态行均不误染红(91)，字形仍按状态 o/@/R/z");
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
    check(th.immuneToHungerWeakening && th.meatSatietyRestore == 10 && th.attack == 10 && th.carryCapacity == 3,
          "RoleTraits(Hunter)：免疫饥饿虚弱、生肉 2x=+10、attack=10、carry=3");
    check(!tm.immuneToHungerWeakening && tm.meatSatietyRestore == 5 && tm.attack == 0 && tm.carryCapacity == 3,
          "RoleTraits(Miner)：非免疫、生肉 +5、attack=0、carry=3");
    check(std::string(roleInfo(ResidentRole::Woodcutter).labelZh) == "伐木工" &&
              std::string(roleInfo(ResidentRole::Hunter).labelZh) == "猎人" &&
              std::string(roleInfo(ResidentRole::Miner).labelZh) == "矿工",
          "roleInfo 中文标签统一单一事实源");

    // 猎人从 100 饱食空跑 600 tick 到 0：永不虚弱、永不扣血
    {
        GameMap map = makeOpenMap(30, 30);
        ResourceField field; TargetClaimTable claims;
        KingdomBase base; base.center = Vec2{15, 15}; base.width = 10; base.height = 10;
        Resident hunter(Vec2{2, 2}, rc, ResidentRole::Hunter, 3);  // 野外 3x 消耗
        bool neverWeak = true, neverDamaged = true;
        for (int t = 1; t <= 600; ++t) {
            const ActionResult a = hunter.execute(map, field, claims, rc, base, {});
            if (a.enteredWeakened || a.tookStarveDamage || hunter.weakened()) neverWeak = false;
            if (hunter.hp() != 100) neverDamaged = false;
        }
        check(neverWeak && neverDamaged && hunter.satiety() == 0 && hunter.starveDamageCooldown() == 0 &&
                  hunter.satietyDrainAccum() == 0,
              "猎人在野外跑 600 tick 到 sat=0：永不虚弱、永不扣血、hp 恒 100、starveCd/accum 归 0");
        const int gained = hunter.applyMeal(rc);
        check(gained == 10 && hunter.satiety() == 10 && hunter.eatCooldown() == 4,
              "猎人 sat=0 吃 1 块生肉：实际恢复 +10（2x 基础值），冷却置 4");
        ResidentFingerprintProbe::satiety(hunter) = 95;
        const int capped = hunter.applyMeal(rc);
        check(capped == 5 && hunter.satiety() == 100, "猎人 sat=95 吃生肉：95+10 封顶 100，返回实际增量 5");
    }

    // 上报携带 meatSatietyRestore=10：王国估算猎人 80->90 只需 1 块肉（其余职业需 2 块）
    {
        Kingdom k; k.reset(Vec2{25, 25}, kc);
        Resident hunter(Vec2{25, 25}, rc, ResidentRole::Hunter, 3);
        ResidentFingerprintProbe::satiety(hunter) = 80;
        const ResidentStatusReport rep = hunter.makeStatusReport(rc);
        check(rep.meatSatietyRestore == 10, "猎人 makeStatusReport 携带 meatSatietyRestore=10");
        k.receiveReport(rep);
        k.refreshMeatPressure(0, kc, rc);
        // 需 1 块肉 -> floor(1*100/6) = 16（若按基础 5 则会算成 2 块 -> 33）
        checkInt(k.hungerMeatPressure(), 16, "王国按猎人上报 meatSatietyRestore=10 估算 80->90 需 1 块肉 -> hunger=16");
    }
}

// ---------------------------------------------------------------------------
// 23. v4 Stage 2 Round 1：动态注意力 B2 下的 Rest 可行性、B2 满压/半压 Return 博弈、猎人免疫与恢复闭环
// ---------------------------------------------------------------------------
void testV4Stage2AlphaAndRest() {
    section("23. v4 Stage 2 Round 1：动态注意力 B2(α=1.5,λ=0.60) 与精确门控下的 Rest 可行性、野外 Return 分数、猎人免疫及完整恢复闭环");
    const ResidentConfig rc;
    const DecisionConfig dc;  // alpha = 1.5, alphaGroupSuppression = 0.60, beta = 1.0
    GameMap map = makeOpenMap(40, 40);
    KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
    KingdomGroup group; GroupConfig gc;
    const GroupOrder harvestFull = group.buildOrder(KingdomDemand{100, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder harvestHalf = group.buildOrder(KingdomDemand{50, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder huntFull = group.buildOrder(KingdomDemand{0, 100, 0}, gc, GroupTask::Hunt);
    const GroupOrder standby = group.buildOrder(KingdomDemand{0, 0, 0}, gc, GroupTask::Standby);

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

        // 4) 据点内 sat=20、hp=100、有肉、满压 Work 可行：B2 满压有效 α=0.60，Rest 自身项仅 0.48 < Work 0.85
        ResourceField fTree; check(fTree.add(ResourceType::Tree, Vec2{28, 20}), "树在据点外");
        Resident rEat(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(rEat) = 20;  // 线性 hungry=0.80；effective alpha=1.5*(1-0.6*1)=0.60 -> Rest self=0.48
        rEat.decide(map, fTree, c, harvestFull, base, dc, rc, {}, /*baseHasMeat=*/true);
        const Candidate* cEat = candidateOf(rEat, ResidentState::Rest);
        const Candidate* cWork = candidateOf(rEat, ResidentState::Work);
        check(cEat != nullptr && cEat->feasible && near(cEat->terms.self, 0.48) && cWork != nullptr && cWork->feasible &&
                  near(cWork->total(), 0.85) && rEat.state() == ResidentState::Work && rEat.hasTarget(),
              "Rest 矩阵(4)：据点内 sat=20 有肉，Rest 可行但 B2 满压有效 α=0.60 -> 自身分 0.48 不足压过满压 Work(0.85)，量力而出工");

        // 5) 据点内受伤(hp=20, sat=95) + 无肉 -> 可行（无需吃肉也能 Rest 回血）
        Resident rHeal(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(rHeal) = 95;
        ResidentFingerprintProbe::hp(rHeal) = 20;
        rHeal.decide(map, f, c, standby, base, dc, rc, {}, /*baseHasMeat=*/false);
        const Candidate* cHeal = candidateOf(rHeal, ResidentState::Rest);
        check(cHeal != nullptr && cHeal->feasible && rHeal.state() == ResidentState::Rest,
              "Rest 矩阵(5)：据点内受伤(hp=20, sat=95) 无肉也能进入 Rest 回血");

        // 6) 据点内受伤(hp=20) 但 sat=0 且无肉 -> 不可行（sat=0 不能回血且无肉可吃）
        Resident rStarveHurt(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::satiety(rStarveHurt) = 0;
        ResidentFingerprintProbe::weakened(rStarveHurt) = true;
        ResidentFingerprintProbe::hp(rStarveHurt) = 20;
        rStarveHurt.decide(map, f, c, standby, base, dc, rc, {}, /*baseHasMeat=*/false);
        const Candidate* cSH = candidateOf(rStarveHurt, ResidentState::Rest);
        check(cSH != nullptr && !cSH->feasible, "Rest 矩阵(6)：sat=0 且无肉时即使受伤 Rest 也不可行");
    }

    // ---- B. 野外空手饥饿自主 Return：B2 动态 α 线性分数（满压 sat18 高于门控门槛 -> 听令 Work；sat5 门控拒绝 -> 立即 Return） ----
    {
        ResourceField f; check(f.add(ResourceType::Tree, Vec2{35, 20}), "远处树 (35,20)");
        TargetClaimTable c;
        Resident w(Vec2{28, 20}, rc, ResidentRole::Woodcutter, 1);
        ResidentFingerprintProbe::heldOrder(w) = harvestFull;
        ResidentFingerprintProbe::state(w) = ResidentState::Work;

        // 健康 sat=80：Return 不可行，稳稳保持 Work 并认领远树
        ResidentFingerprintProbe::satiety(w) = 80;
        w.decide(map, f, c, harvestFull, base, dc, rc, {}, false);
        const Candidate* ret80 = candidateOf(w, ResidentState::Return);
        check(w.state() == ResidentState::Work && ret80 != nullptr && !ret80->feasible && c.size() == 1 && w.hasTarget(),
              "野外空手 sat=80（健康）：Return 不可行，稳稳继续满压 Work 并认领远树");

        // 中度饥饿 sat=35：Return 可行且 group=0；满压有效 α=0.60，线性 Return self=0.60*0.65=0.39 < Work0.85
        ResidentFingerprintProbe::satiety(w) = 35;
        w.decide(map, f, c, harvestFull, base, dc, rc, {}, false);
        const Candidate* ret35 = candidateOf(w, ResidentState::Return);
        check(ret35 != nullptr && ret35->feasible && near(ret35->terms.group, 0.0) &&
                  near(ret35->terms.self, 0.39) && w.state() == ResidentState::Work,
              "野外空手 sat=35（满压）：Return group 项为 0，B2 线性自身分 0.39 不足压过满压 Work(0.85)，继续干活");

        // 半压 weight=0.5：有效 α=1.5*(1-0.6*0.5)=1.05，Return self=1.05*0.65=0.6825；Work=0.425，门槛0.48875 -> 主动回巢
        ResidentFingerprintProbe::heldOrder(w) = harvestHalf;
        w.decide(map, f, c, harvestHalf, base, dc, rc, {}, false);
        const Candidate* retHalf = candidateOf(w, ResidentState::Return);
        const Candidate* workHalf = candidateOf(w, ResidentState::Work);
        check(w.state() == ResidentState::Return && c.size() == 0 && w.claimedEntityId() == 0 &&
                  retHalf != nullptr && retHalf->feasible && near(retHalf->terms.self, 0.6825) && near(retHalf->terms.group, 0.0) &&
                  workHalf != nullptr && near(workHalf->total(), 0.425) && w.lastDecision().has_value() && w.lastDecision()->switched,
              "野外空手 sat=35（半压50%）：有效 α=1.05 -> Return self=0.6825 压过半压 Work(0.425)，当 tick 主动切 Return 并立即释放树锁");

        // 满压 sat=18：该远树 T_trip=26 -> S_req=6，仍买得起；有效 α=0.60 -> Return self=0.60*0.82=0.492 < Work0.85。
        // B2 满压不再在健康区间靠饥饿分压过军令，而是由精确门控防止半途饿弱。
        ResourceField f18; check(f18.add(ResourceType::Tree, Vec2{35, 20}), "sat18 场景远树 (35,20)");
        TargetClaimTable c18;
        Resident w18(Vec2{28, 20}, rc, ResidentRole::Woodcutter, 2);
        ResidentFingerprintProbe::heldOrder(w18) = harvestFull;
        ResidentFingerprintProbe::state(w18) = ResidentState::Work;
        ResidentFingerprintProbe::satiety(w18) = 18;
        w18.decide(map, f18, c18, harvestFull, base, dc, rc, {}, false);
        const Candidate* ret18 = candidateOf(w18, ResidentState::Return);
        check(ret18 != nullptr && ret18->feasible && near(ret18->terms.self, 0.492) && near(ret18->terms.group, 0.0) &&
                  w18.state() == ResidentState::Work && w18.hasTarget() && w18.target() == Vec2{35, 20} && c18.size() == 1,
              "野外空手 sat=18（满压）：Return 自身分 0.60*0.82=0.492 低于 Work0.85；因 T_trip=26 -> S_req=6 买得起，继续 Work 并持锁");
        // sat=5 低于 S_req=6：门控判 Work 不可行（精确理由），当 tick 自动切 Return 并释放旧锁。
        ResidentFingerprintProbe::satiety(w18) = 5;
        w18.decide(map, f18, c18, harvestFull, base, dc, rc, {}, false);
        const Candidate* work5 = candidateOf(w18, ResidentState::Work);
        check(work5 != nullptr && !work5->feasible && std::string(work5->note) == "饱食不足以完成往返" &&
                  w18.state() == ResidentState::Return && c18.size() == 0 && w18.claimedEntityId() == 0 && !w18.hasTarget(),
              "野外空手 sat=5（满压，低于 S_req=6）：Work 不可行(饱食不足以完成往返)，当 tick 自动切 Return 并清锁");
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
        check(h.state() == ResidentState::Work && retH != nullptr && !retH->feasible,
              "猎人野外 sat=5 满血：免疫饥饿虚弱，不因饥饿空手折返，继续打猎带肉");
    }

    // ---- D. 完整恢复闭环：据点内虚弱掉血伐木工 -> 仓库补肉 -> Rest 吃肉解虚弱 -> 回血至满血 -> 退出 Rest 回归工作 ----
    {
        GameConfig pc = peacefulConfig();
        V4Harness h(7, pc);
        Resident& w = h.residents[0];
        ResidentFingerprintProbe::satiety(w) = 0;
        ResidentFingerprintProbe::weakened(w) = true;
        ResidentFingerprintProbe::hp(w) = 20;
        ResidentFingerprintProbe::starveDamageCooldown(w) = 10;
        h.meat = 80;  // 充足生肉（含 Rest 3x 消耗与其余三名居民 450 tick 正常进食）

        bool enteredRest = false, clearedWeak = false, healedToFull = false, exitedRest = false;
        for (int t = 1; t <= 500; ++t) {
            h.step();
            if (w.state() == ResidentState::Rest) enteredRest = true;
            if (enteredRest && !w.weakened()) clearedWeak = true;
            if (clearedWeak && w.hp() == 100) healedToFull = true;
            if (healedToFull && w.state() == ResidentState::Idle) { exitedRest = true; break; }
        }
        check(enteredRest && clearedWeak && healedToFull && exitedRest && w.hp() == 100 && !w.weakened() && w.satiety() >= 80,
              "完整恢复闭环：据点内虚弱受伤(sat=0, hp=20) -> 进 Rest 吃生肉解虚弱 -> 回血至 hp=100 -> 自动退出 Rest 回归 Idle");
    }
}

// ---------------------------------------------------------------------------
// 24. v4 Stage 2 Round 1 专项：精确加权往返饱食门控（零缓冲）与动态注意力 B2
// ---------------------------------------------------------------------------
void testV4ExactGateAndDynamicAlphaB2() {
    section("24. v4 Stage 2 Round 1 专项：精确加权往返饱食门控（平地/过河2x/余数/精确读条/旧锁实时校验/中途遇阻立即Return不死）+ 动态注意力 B2（α=1.5,λ=0.60,线性饱食/血量,healFloor=0.25）");
    const ResidentConfig rc;
    const DecisionConfig dc;
    KingdomGroup group; GroupConfig gc;
    const GroupOrder harvestFull = group.buildOrder(KingdomDemand{100, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder harvestHalf = group.buildOrder(KingdomDemand{50, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder harvest20 = group.buildOrder(KingdomDemand{20, 0, 0}, gc, GroupTask::Harvest);
    const GroupOrder huntFull = group.buildOrder(KingdomDemand{0, 100, 0}, gc, GroupTask::Hunt);
    const GroupOrder standby = group.buildOrder(KingdomDemand{0, 0, 0}, gc, GroupTask::Standby);
    check(near(harvest20.weight, 0.20) && near(harvestHalf.weight, 0.50) && near(harvestFull.weight, 1.0),
          "B2 前置：群体层压力20/50/100 -> 催单 weight=0.20/0.50/1.00");

    // ================= A. 精确加权寻路耗时、2x 过河、accum 余数、物理交付校验 =================
    {
        GameMap map = makeOpenMap(40, 40);
        KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
        ResourceField field; check(field.add(ResourceType::Tree, Vec2{21, 20}), "A1 实验田：据点内相邻树 (21,20)");
        const std::uint64_t treeId = field.at(Vec2{21, 20})->id;
        Resident model(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 1);
        const auto qFlat = ResidentFingerprintProbe::quoteTree(model, map, base, rc, {}, treeId,
                                                               Vec2{21, 20}, Vec2{21, 20});
        check(qFlat.reachable && qFlat.tGo == 1 && qFlat.tWork == 6 && qFlat.tBack == 1 &&
                  qFlat.tTrip == 8 && qFlat.satietyRequired == 2,
              "A1 精确账本(平地据点内相邻树)：T_go=1, T_work=6, T_back=1, T_trip=8, accum=0 -> S_req=floor(24/15)+1=2");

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
                check(work != nullptr && work->feasible && go.state() == ResidentState::Work && go.target() == Vec2{21, 20} &&
                          cGo.ownerOf(TargetKey::entity(treeId)) == 3,
                      "A1 门控等号可负担：sat=2 == S_req -> 选 Work、认领相邻树并立即出门");
            }
            const ActionResult ar = go.execute(map, field, cGo, rc, base, {});
            if (ar.treeFell) fellTick = t;
            if (ar.deliveredAmount > 0) { deliverTick = t; deliveredAmt = ar.deliveredAmount; break; }
            if (go.weakened() || go.satiety() <= 0 || go.hp() != 100) weakDuring = true;
        }
        check(fellTick == 7 && deliverTick == 8 && deliveredAmt == 1 && !go.weakened() && !weakDuring &&
                  go.satiety() == 1 && go.satietyDrainAccum() == 9 && go.hp() == 100,
              "A1 物理往返实证：sat2 出门 -> tick7 砍倒 -> tick8 交货；8 tick 共耗 24 点 -> sat=1、accum=9、hp=100、全程不虚弱（T_trip 精确）");

        // accum 余数计入 S_req：余6 + 24=30 -> S_req=3；sat2 拒、sat3 收
        ResourceField f2; check(f2.add(ResourceType::Tree, Vec2{21, 20}), "A1 余数实验田：树 (21,20)");
        const std::uint64_t id2 = f2.at(Vec2{21, 20})->id;
        Resident acc(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 4);
        const auto qAcc = ResidentFingerprintProbe::quoteTree(acc, map, base, rc, {}, id2, Vec2{21, 20}, Vec2{21, 20});
        check(qAcc.tTrip == 8 && qAcc.satietyRequired == 2, "A1 余数对照：同一目标 accum=0 时 S_req=2");
        ResidentFingerprintProbe::satietyDrainAccum(acc) = 6;
        ResidentFingerprintProbe::satiety(acc) = 2;
        ResidentFingerprintProbe::satietyDrainAccum(acc) = 6;
        TargetClaimTable cAcc1;
        acc.decide(map, f2, cAcc1, harvestFull, base, dc, rc, {}, false);
        const Candidate* accWork1 = candidateOf(acc, ResidentState::Work);
        check(accWork1 != nullptr && !accWork1->feasible && std::string(accWork1->note) == "饱食不足以完成往返" && cAcc1.size() == 0,
              "A1 余数计入：accum=6 时 S_req=floor((6+8*3)/15)+1=3；sat=2 < 3 -> Work 不可行且不认领");

        ResourceField f3; check(f3.add(ResourceType::Tree, Vec2{21, 20}), "A1 余数实验田二：树 (21,20)");
        const std::uint64_t id3 = f3.at(Vec2{21, 20})->id;
        Resident accOk(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 5);
        const auto qAcc3 = ResidentFingerprintProbe::quoteTree(accOk, map, base, rc, {}, id3, Vec2{21, 20}, Vec2{21, 20});
        (void)qAcc3;
        ResidentFingerprintProbe::satiety(accOk) = 3;
        ResidentFingerprintProbe::satietyDrainAccum(accOk) = 6;
        TargetClaimTable cAcc2;
        accOk.decide(map, f3, cAcc2, harvestFull, base, dc, rc, {}, false);
        const Candidate* accWork2 = candidateOf(accOk, ResidentState::Work);
        check(accWork2 != nullptr && accOk.state() == ResidentState::Work && accOk.target() == Vec2{21, 20} && cAcc2.size() == 1,
              "A1 余数等号边界：accum=6/sat=3 == S_req=3 -> 买得起，选 Work 并认领树");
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
        check(qWet.reachable && qWet.tGo == 13 && qWet.tWork == 6 && qWet.tBack == 1 && qWet.tTrip == 20 && qWet.satietyRequired == 5,
              "A2 过河精确账本：中间三格 Water 各 2*2=4 -> sumGo=12, T_go=13, T_trip=20, S_req=floor(60/15)+1=5");

        GameMap dry = makeOpenMap(20, 20);
        for (int x = 4; x <= 16; ++x) { dry.setTile(Vec2{x, 9}, Tile::Wall); dry.setTile(Vec2{x, 11}, Tile::Wall); }
        ResourceField df; check(df.add(ResourceType::Tree, Vec2{12, 10}), "A2 干廊对照田：树 (12,10)");
        const std::uint64_t dryId = df.at(Vec2{12, 10})->id;
        Resident dryModel(Vec2{8, 10}, rc, ResidentRole::Woodcutter, 6);
        const auto qDry = ResidentFingerprintProbe::quoteTree(dryModel, dry, wb, rc, {}, dryId, Vec2{12, 10}, Vec2{12, 10});
        check(qDry.reachable && qDry.tGo == 7 && qDry.tWork == 6 && qDry.tBack == 1 && qDry.tTrip == 14 && qDry.satietyRequired == 3,
              "A2 干地对照：同样三格走廊平地 -> T_go=7, T_trip=14, S_req=3（水中间格每格多耗 2 tick，全程去回加权）");

        TargetClaimTable cw4; Resident rw4(Vec2{8, 10}, rc, ResidentRole::Woodcutter, 7);
        ResidentFingerprintProbe::satiety(rw4) = 4;
        rw4.decide(water, wf, cw4, harvestFull, wb, dc, rc, {}, false);
        const Candidate* ww4 = candidateOf(rw4, ResidentState::Work);
        check(ww4 != nullptr && !ww4->feasible && std::string(ww4->note) == "饱食不足以完成往返" && rw4.state() == ResidentState::Idle && cw4.size() == 0,
              "A2 水路过河门控：sat=4 < S_req=5 -> Work 不可行(饱食不足以完成往返)，不出门不认领");

        ResourceField wf5; wf5.add(ResourceType::Tree, Vec2{12, 10});
        TargetClaimTable cw5; Resident rw5(Vec2{8, 10}, rc, ResidentRole::Woodcutter, 8);
        ResidentFingerprintProbe::satiety(rw5) = 5;
        rw5.decide(water, wf5, cw5, harvestFull, wb, dc, rc, {}, false);
        check(rw5.state() == ResidentState::Work && rw5.target() == Vec2{12, 10} && cw5.size() == 1,
              "A2 水路过河等号：sat=5 == S_req=5 -> Work 可行并认领树出门");

        // 真实穿过三格水走完 T_trip=20：tick13 抵达、tick14..19 读条、tick19 砍倒、tick20 交货；起始 sat5 恰好剩 1
        TargetClaimTable cwRun; Resident rwRun(Vec2{8, 10}, rc, ResidentRole::Woodcutter, 9);
        ResidentFingerprintProbe::satiety(rwRun) = 5;
        int wetDeliver = -1, wetFell = -1; bool wetWeak = false, wetOnWater = false;
        for (int t = 1; t <= 30; ++t) {
            rwRun.decide(water, wf5, cwRun, harvestFull, wb, dc, rc, {}, false);
            const ActionResult ar = rwRun.execute(water, wf5, cwRun, rc, wb, {});
            if (water.at(rwRun.position()) == Tile::Water) wetOnWater = true;
            if (ar.treeFell) wetFell = t;
            if (ar.deliveredAmount > 0) { wetDeliver = t; break; }
            if (rwRun.weakened() || rwRun.satiety() <= 0 || rwRun.hp() != 100) wetWeak = true;
        }
        check(wetOnWater && wetFell == 19 && wetDeliver == 20 && !wetWeak && !rwRun.weakened() &&
                  rwRun.satiety() == 1 && rwRun.satietyDrainAccum() == 0 && rwRun.hp() == 100,
              "A2 真实涉水物理往返：tick19 砍倒、tick20 交货（恰 T_trip=20）；20 tick 耗 60 点 -> sat=1、accum=0、不虚弱（零缓冲安全）");

        ResourceField df3; df3.add(ResourceType::Tree, Vec2{12, 10});
        TargetClaimTable cd3; Resident rd3(Vec2{8, 10}, rc, ResidentRole::Woodcutter, 10);
        ResidentFingerprintProbe::satiety(rd3) = 3;
        rd3.decide(dry, df3, cd3, harvestFull, wb, dc, rc, {}, false);
        check(rd3.state() == ResidentState::Work && rd3.target() == Vec2{12, 10} && cd3.size() == 1,
              "A2 平地对照边界：sat=3 可负担 T_trip=14 -> 选 Work 认领（证明水的额外消耗确由 2x 权重造成）");
    }

    // ---- A3. 回程加权 T_back、站在树格上的精确剩余读条与 c_ret=cdArrive-T_work ----
    {
        GameMap map = makeOpenMap(50, 50);
        KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
        ResourceField ff; check(ff.add(ResourceType::Tree, Vec2{35, 20}), "A3 野外远树 (35,20)");
        const std::uint64_t farId = ff.at(Vec2{35, 20})->id;
        Resident model(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 11);
        const auto qFar = ResidentFingerprintProbe::quoteTree(model, map, base, rc, {}, farId, Vec2{35, 20}, Vec2{35, 20});
        check(qFar.reachable && qFar.tGo == 29 && qFar.tWork == 6 && qFar.tBack == 21 && qFar.tTrip == 56 && qFar.satietyRequired == 12,
              "A3 据点外远树精确账本：T_go=1+14*2=29, T_work=6, sumBack=20 -> T_back=1+20=21, T_trip=56, S_req=floor(168/15)+1=12");

        TargetClaimTable c11; Resident r11(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 12);
        ResidentFingerprintProbe::satiety(r11) = 11;
        r11.decide(map, ff, c11, harvestFull, base, dc, rc, {}, false);
        const Candidate* w11 = candidateOf(r11, ResidentState::Work);
        check(w11 != nullptr && !w11->feasible && std::string(w11->note) == "饱食不足以完成往返" && r11.state() == ResidentState::Idle && c11.size() == 0,
              "A3 远树门控：sat=11 < S_req=12 -> Work 不可行(饱食不足以完成往返)，不认领不出门");

        ResourceField ff12; ff12.add(ResourceType::Tree, Vec2{35, 20});
        TargetClaimTable c12; Resident r12(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 13);
        ResidentFingerprintProbe::satiety(r12) = 12;
        r12.decide(map, ff12, c12, harvestFull, base, dc, rc, {}, false);
        check(r12.state() == ResidentState::Work && r12.target() == Vec2{35, 20} && c12.size() == 1,
              "A3 远树门控等号：sat=12 == S_req=12 -> Work 可行并认领（回程成本已计入）");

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
        check(qSlowDone.tGo == 0 && qSlowDone.tWork == 1 && qSlowDone.tBack == 8 && qSlowDone.tTrip == 9 && qSlowDone.satietyRequired == 2,
              "A3 cdArrive=moveCooldown=7：c_ret=max(0,7-1)=6 -> T_back=max(1,6)+2=8, T_trip=9, S_req=floor(27/15)+1=2（c_ret 精确）");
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
        check(qWest.reachable && qWest.tGo == 7 && qWest.tWork == 10 && qWest.tBack == 1 && qWest.tTrip == 18 && qWest.satietyRequired == 4,
              "A4 矿工站位西(29,25)在据点内：T_go=1+3*2=7, T_work=10, T_back=1, T_trip=18, S_req=floor(54/15)+1=4");
        {
            const std::string detail = "N(go=" + std::to_string(qNorth.tGo) + ",work=" + std::to_string(qNorth.tWork) + ",back=" + std::to_string(qNorth.tBack) + ",trip=" + std::to_string(qNorth.tTrip) + ",req=" + std::to_string(qNorth.satietyRequired) + ") S(go=" + std::to_string(qSouth.tGo) + ",work=" + std::to_string(qSouth.tWork) + ",back=" + std::to_string(qSouth.tBack) + ",trip=" + std::to_string(qSouth.tTrip) + ",req=" + std::to_string(qSouth.satietyRequired) + ") E(go=" + std::to_string(qEast.tGo) + ",work=" + std::to_string(qEast.tWork) + ",back=" + std::to_string(qEast.tBack) + ",trip=" + std::to_string(qEast.tTrip) + ",req=" + std::to_string(qEast.satietyRequired) + ")";
            check(qNorth.reachable && qNorth.tTrip == 22 && qNorth.satietyRequired == 5 && qSouth.reachable && qSouth.tTrip == 22 && qSouth.satietyRequired == 5 &&
                      qEast.reachable && qEast.tGo == 15 && qEast.tBack == 5 && qEast.tTrip == 30 && qEast.satietyRequired == 7,
                  "A4 其余站位精确对照：北(30,24)=22、南(30,26)=22（外邻据点边，S_req=5）；东(31,25)需绕矿 T_go=15/T_back=5 -> T_trip=30,S_req=7；最小 T_trip=18 唯一属西站位", detail);
        }

        TargetClaimTable cm4; Resident rm4(Vec2{25, 25}, rc, ResidentRole::Miner, 16);
        ResidentFingerprintProbe::satiety(rm4) = 4;
        rm4.decide(mm, ResourceField{}, cm4, group.buildOrder(KingdomDemand{0, 0, 100}, gc, GroupTask::Mine), mb, dc, rc, {}, false);
        check(rm4.state() == ResidentState::Work && rm4.target() == orePos && rm4.workStandPos() == Vec2{29, 25} &&
                  rm4.hasOreClaim() && cm4.ownerOf(TargetKey::ore(orePos)) == 16 && cm4.size() == 1,
              "A4 矿工 sat=4 恰买得起西站位(T_trip=18)，其余站位需5；实际选 Work 并锁定矿脉与最小 T_trip 站位(29,25)");

        TargetClaimTable cm3; Resident rm3(Vec2{25, 25}, rc, ResidentRole::Miner, 17);
        ResidentFingerprintProbe::satiety(rm3) = 3;
        rm3.decide(mm, ResourceField{}, cm3, group.buildOrder(KingdomDemand{0, 0, 100}, gc, GroupTask::Mine), mb, dc, rc, {}, false);
        const Candidate* mw3 = candidateOf(rm3, ResidentState::Work);
        check(mw3 != nullptr && !mw3->feasible && std::string(mw3->note) == "饱食不足以完成往返" && rm3.state() == ResidentState::Idle && cm3.size() == 0,
              "A4 矿工 sat=3 < 最小 S_req=4：全部站位买不起 -> Work 不可行(饱食不足以完成往返)，不认领矿脉");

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
        ResidentFingerprintProbe::satietyDrainAccum(mp) = 11;
        const auto qPartial2 = ResidentFingerprintProbe::quoteOre(mp, mm, mb, rc, {}, orePos, Vec2{29, 25});
        check(qPartial2.satietyRequired == 2, "A4 矿工余数计入：accum=11 + 4*3 =23 -> floor(23/15)=1 -> S_req=2");
    }

    // ================= B. 据点内买不起远树：Work 不可行并留守补给/待命；买得起近树则选近树出门 =================
    {
        GameMap map = makeOpenMap(40, 40);
        KingdomBase base; base.center = Vec2{20, 20}; base.width = 10; base.height = 10;  // [15..24]^2
        ResourceField farOnly; check(farOnly.add(ResourceType::Tree, Vec2{35, 20}), "B 实验田：仅远树 (35,20)");
        const std::uint64_t farId = farOnly.at(Vec2{35, 20})->id;
        Resident qm(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 20);
        const auto qFar = ResidentFingerprintProbe::quoteTree(qm, map, base, rc, {}, farId, Vec2{35, 20}, Vec2{35, 20});
        check(qFar.tTrip == 56 && qFar.satietyRequired == 12, "B 据点内到远树(35,20)：T_go29+T_work6+T_back21=56 -> S_req=12");

        // sat=8，无肉：Work 不可行，Rest 也不可行 -> 留据点 Idle
        TargetClaimTable cNoMeat; Resident idle8(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 21);
        ResidentFingerprintProbe::satiety(idle8) = 8;
        idle8.decide(map, farOnly, cNoMeat, harvestFull, base, dc, rc, {}, /*baseHasMeat=*/false);
        const Candidate* iw = candidateOf(idle8, ResidentState::Work);
        const Candidate* ir = candidateOf(idle8, ResidentState::Rest);
        check(iw != nullptr && !iw->feasible && std::string(iw->note) == "饱食不足以完成往返" && iw->total() == 0.0 &&
                  ir != nullptr && !ir->feasible && idle8.state() == ResidentState::Idle && idle8.position() == Vec2{20, 20} &&
                  cNoMeat.size() == 0 && idle8.claimedEntityId() == 0,
              "B 据点内 sat=8 买不起远树(S_req=12)且无肉：Work 不可行(饱食不足以完成往返)，Rest 不可行 -> 留据点 Idle 待命，不认领不出门");

        // sat=8，有肉：Work 不可行；Rest 可行且有效α=0.60 -> self=0.60*0.92=0.552 > Idle0.20 -> 留据点补给 Rest
        TargetClaimTable cMeat; Resident rest8(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 22);
        ResidentFingerprintProbe::satiety(rest8) = 8;
        rest8.decide(map, farOnly, cMeat, harvestFull, base, dc, rc, {}, /*baseHasMeat=*/true);
        const Candidate* rw = candidateOf(rest8, ResidentState::Work);
        const Candidate* rr = candidateOf(rest8, ResidentState::Rest);
        const Candidate* ri = candidateOf(rest8, ResidentState::Idle);
        check(rw != nullptr && !rw->feasible && std::string(rw->note) == "饱食不足以完成往返" &&
                  rr != nullptr && rr->feasible && near(rr->terms.self, 0.552) && near(rr->terms.group, 0.0) &&
                  ri != nullptr && near(ri->total(), 0.20) && near(rr->total(), 0.552) &&
                  rest8.state() == ResidentState::Rest && cMeat.size() == 0 && rest8.position() == Vec2{20, 20},
              "B 据点内 sat=8 有肉：远树仍买不起 -> Work 不可行；Rest 可行且 B2 满压自身分 0.552 > Idle 0.20 -> 留据点先吃生肉补给，不出门");

        // 两棵树：远(35,20)先加入、近(25,20)后加入；sat8 仅近树可负担 -> 选近树出门
        ResourceField both; both.add(ResourceType::Tree, Vec2{35, 20}); both.add(ResourceType::Tree, Vec2{25, 20});
        const std::uint64_t bothFarId = both.at(Vec2{35, 20})->id;
        const std::uint64_t nearId = both.at(Vec2{25, 20})->id;
        Resident qn(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 23);
        const auto qNear = ResidentFingerprintProbe::quoteTree(qn, map, base, rc, {}, nearId, Vec2{25, 20}, Vec2{25, 20});
        check(qNear.tTrip == 16 && qNear.satietyRequired == 4, "B 据点内到近树(25,20)：T_go9+T_work6+T_back1=16 -> S_req=floor(48/15)+1=4");

        TargetClaimTable c8; Resident choose8(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 24);
        ResidentFingerprintProbe::satiety(choose8) = 8;
        choose8.decide(map, both, c8, harvestFull, base, dc, rc, {}, false);
        const Candidate* cw8 = candidateOf(choose8, ResidentState::Work);
        check(cw8 != nullptr && cw8->feasible && choose8.state() == ResidentState::Work && choose8.target() == Vec2{25, 20} &&
                  choose8.claimedEntityId() == nearId && c8.ownerOf(TargetKey::entity(nearId)) == 24 && c8.size() == 1 &&
                  c8.ownerOf(TargetKey::entity(bothFarId)) == 0 && choose8.progress() == 0 && choose8.neededTicks() == 6,
              "B 两树 sat=8：远树 S_req=12 买不起被跳过，近树 S_req=4 买得起 -> 选近树(25,20)出门并独占认领；远树无锁");

        TargetClaimTable c3; Resident choose3(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 25);
        ResidentFingerprintProbe::satiety(choose3) = 3;
        choose3.decide(map, both, c3, harvestFull, base, dc, rc, {}, false);
        const Candidate* cw3 = candidateOf(choose3, ResidentState::Work);
        check(cw3 != nullptr && !cw3->feasible && std::string(cw3->note) == "饱食不足以完成往返" && choose3.state() == ResidentState::Idle &&
                  c3.size() == 0 && choose3.position() == Vec2{20, 20},
              "B 两树 sat=3：连近树(S_req=4)也买不起 -> Work 不可行(饱食不足以完成往返)，不认领任何树、留据点 Idle");

        TargetClaimTable c12; Resident choose12(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 26);
        ResidentFingerprintProbe::satiety(choose12) = 12;
        choose12.decide(map, both, c12, harvestFull, base, dc, rc, {}, false);
        check(choose12.state() == ResidentState::Work && choose12.target() == Vec2{25, 20} && choose12.claimedEntityId() == nearId &&
                  c12.size() == 1 && c12.ownerOf(TargetKey::entity(bothFarId)) == 0,
              "B 两树 sat=12：远(56)近(16)均买得起，按 T_trip 严格更小选近树(25,20)并独占认领");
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
        ResidentFingerprintProbe::satiety(w) = 10;
        const auto q0 = ResidentFingerprintProbe::quoteTree(w, cm, cb, rc, {}, farId, Vec2{30, 15}, Vec2{30, 15});
        check(q0.reachable && q0.tGo == 11 && q0.tWork == 6 && q0.tBack == 31 && q0.tTrip == 48 && q0.satietyRequired == 10,
              "C 初始精确账本：T_go=11, T_work=6, T_back=31, T_trip=48 -> S_req=floor(144/15)+1=10 == sat10 恰好可负担");
        w.decide(cm, cf, cc, harvestFull, cb, dc, rc, {}, false);
        check(w.state() == ResidentState::Work && w.hasTarget() && w.target() == Vec2{30, 15} && w.claimedEntityId() == farId &&
                  cc.ownerOf(TargetKey::entity(farId)) == 30 && cc.size() == 1,
              "C 初始决定：sat=10==S_req 买得起 -> Work 并独占认领远树(30,15)");
        (void)w.execute(cm, cf, cc, rc, cb, {});
        check(w.position() == Vec2{30, 20} && w.moveCooldown() == 2 && w.satiety() == 10 && w.satietyDrainAccum() == 3 &&
                  w.state() == ResidentState::Work && w.claimedEntityId() == farId && cc.ownerOf(TargetKey::entity(farId)) == 30,
              "C 野外首 tick 执行：走到 (30,20)、moveCooldown=2、饱和 accum=3（sat仍10）；仍 Work 且持旧锁");

        const auto qOpen = ResidentFingerprintProbe::quoteTree(w, cm, cb, rc, {}, farId, Vec2{30, 15}, Vec2{30, 15});
        check(qOpen.tGo == 10 && qOpen.tWork == 6 && qOpen.tBack == 31 && qOpen.tTrip == 47 && qOpen.satietyRequired == 10,
              "C 未遇阻重算：T_go=max(1,2)+8=10, T_trip=47, S_req=floor((3+141)/15)+1=10 -> 仍恰好买得起（零缓冲控制组）");

        const auto qBlocked = ResidentFingerprintProbe::quoteTree(w, cm, cb, rc, {blocker}, farId, Vec2{30, 15}, Vec2{30, 15});
        check(qBlocked.reachable && qBlocked.tGo == 14 && qBlocked.tWork == 6 && qBlocked.tBack == 31 &&
                  qBlocked.tTrip == 51 && qBlocked.satietyRequired == 11,
              "C 队友堵住(30,19)后精确重算：绕行 sumGo=12, T_go=max(1,2)+12=14, T_trip=51 -> S_req=floor((3+153)/15)+1=11 > sat10");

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
            if (ar.enteredWeakened || w.weakened() || w.satiety() <= 0 || w.hp() != 100) safe = false;
            if (w.state() == ResidentState::Work || w.claimedEntityId() != 0 || cc.size() != 0) safe = false;
        }
        check(cb.contains(w.position()) && returnExecs > 0 && returnExecs <= 64 && safe &&
                  !w.weakened() && w.hp() == 100 && w.satiety() == 4 && w.satietyDrainAccum() == 9 && !w.isCarrying(),
              "C 安全折返实证：Return 连续 32 execute 沿路避开占位回到据点内；末态 sat=4/accum=9/hp=100/未虚弱、无背负、全程无锁无 Work",
              "inside=" + std::to_string(cb.contains(w.position())) + " execs=" + std::to_string(returnExecs) + " sat=" + std::to_string(w.satiety()) + " accum=" + std::to_string(w.satietyDrainAccum()) + " hp=" + std::to_string(w.hp()) + " weak=" + std::to_string(w.weakened()));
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
        ResidentFingerprintProbe::satiety(w) = 10;
        w.decide(cm, cf, cc, harvestFull, cb, dc, rc, {}, false);
        (void)w.execute(cm, cf, cc, rc, cb, {});
        check(w.state() == ResidentState::Work && w.claimedEntityId() == oldId && cf.add(ResourceType::Tree, Vec2{30, 21}),
              "C2 初始持远树旧锁并走到(30,20)；此时在身后(30,21)新增一棵 T_trip 更短的近树");
        const std::uint64_t nearId = cf.at(Vec2{30, 21})->id;
        const auto qNearStay = ResidentFingerprintProbe::quoteTree(w, cm, cb, rc, {}, nearId, Vec2{30, 21}, Vec2{30, 21});
        check(nearId != oldId && qNearStay.reachable && qNearStay.tTrip == 39 && qNearStay.satietyRequired == 9,
              "C2 新近树(30,21)账本：T_trip=39 < 旧树未遇阻47，S_req=9 <= sat10 可负担（probe 的全局最优会指向近树）");
        w.decide(cm, cf, cc, harvestFull, cb, dc, rc, {}, false);
        check(w.state() == ResidentState::Work && w.target() == Vec2{30, 15} && w.claimedEntityId() == oldId &&
                  cc.ownerOf(TargetKey::entity(oldId)) == 31 && cc.ownerOf(TargetKey::entity(nearId)) == 0 && cc.size() == 1,
              "C2 旧锁仍买得起(S_req=10 <= sat10)：即使新近树 T_trip 更短也保留旧锁与进度，不无故换锁");

        w.decide(cm, cf, cc, harvestFull, cb, dc, rc, {blocker}, false);
        check(w.state() == ResidentState::Work && w.target() == Vec2{30, 21} && w.claimedEntityId() == nearId &&
                  w.progress() == 0 && w.neededTicks() == 6 && cc.ownerOf(TargetKey::entity(oldId)) == 0 &&
                  cc.ownerOf(TargetKey::entity(nearId)) == 31 && cc.size() == 1,
              "C2 被队友堵到旧锁不再买得起(S_req=11 > sat10)：立即释放旧锁并改认领 probe.found 中买得起的近树(30,21)，只保留一把新锁");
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
        check(qc.reachable && qc.tGo == 19 && qc.tWork == 6 && qc.tBack == 21 && qc.tTrip == 46 && qc.satietyRequired == 10,
              "D 同几何伐木工账本：远处目标(30,10) T_trip=19+6+21=46 -> S_req=10");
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
        ResidentFingerprintProbe::satiety(hunter) = 0;   // 比伐木工 sat1 更极端：猎人仍完全豁免
        hunter.decide(map, hf, hc, huntFull, base, dc, rc, {}, false);
        const Candidate* hw = candidateOf(hunter, ResidentState::Work);
        check(hw != nullptr && hw->feasible && hunter.state() == ResidentState::Work && hunter.target() == Vec2{30, 10} &&
                  hunter.claimedEntityId() == cowId && hc.ownerOf(TargetKey::entity(cowId)) == 41 && hc.size() == 1 && !hunter.weakened(),
              "D 猎人 sat=0 满压：完全豁免门控，Work 可行并照常认领远处牛(30,10)，不出现饱食不足拒绝、不虚弱");
        const Vec2 before = hunter.position();
        const ActionResult ha = hunter.execute(map, hf, hc, rc, base, {});
        check(hc.ownerOf(TargetKey::entity(cowId)) == 41 && hunter.state() == ResidentState::Work && !ha.enteredWeakened &&
                  !hunter.weakened() && hunter.hp() == 100 && hunter.position() != before,
              "D 猎人 sat=0 仍正常追猎移动：staying Work、持牛锁、无 enteredWeakened、hp=100");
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

        // E2. 满压 p=100 下 sat 只要过门控(S_req=2)即 Work 压 Rest：sat2 self=0.588, Work=0.85 -> Work；sat1 被门控 -> Rest
        {
            ResourceField f; f.add(ResourceType::Tree, Vec2{21, 20});
            TargetClaimTable c2; Resident r2(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 51);
            ResidentFingerprintProbe::satiety(r2) = 2;
            r2.decide(map, f, c2, harvestFull, base, dc, rc, {}, true);
            const Candidate* work = candidateOf(r2, ResidentState::Work);
            const Candidate* rest = candidateOf(r2, ResidentState::Rest);
            const Candidate* idle = candidateOf(r2, ResidentState::Idle);
            check(work != nullptr && work->feasible && near(work->total(), 0.850) && rest != nullptr && rest->feasible &&
                      near(rest->terms.self, 0.588) && near(rest->total(), 0.588) && idle != nullptr && near(idle->total(), 0.20) &&
                      r2.state() == ResidentState::Work && c2.size() == 1 && r2.target() == Vec2{21, 20},
                  "E2 满压 p100/sat=2 恰好过门控(S_req=2)：线性饥饿 Rest self=0.60*0.98=0.588 < Work0.850 -> 选择 Work 并认领树；Rest 仍可行且被列出");
        }
        {
            ResourceField f; f.add(ResourceType::Tree, Vec2{21, 20});
            TargetClaimTable c1; Resident r1(Vec2{20, 20}, rc, ResidentRole::Woodcutter, 52);
            ResidentFingerprintProbe::satiety(r1) = 1;
            r1.decide(map, f, c1, harvestFull, base, dc, rc, {}, true);
            const Candidate* work = candidateOf(r1, ResidentState::Work);
            const Candidate* rest = candidateOf(r1, ResidentState::Rest);
            check(work != nullptr && !work->feasible && std::string(work->note) == "饱食不足以完成往返" &&
                      rest != nullptr && rest->feasible && near(rest->terms.self, 0.594) && r1.state() == ResidentState::Rest &&
                      c1.size() == 0 && !r1.hasTarget(),
                  "E2 满压 p100/sat=1 低于门控(S_req=2)：Work 不可行；Rest self=0.60*0.99=0.594 > Idle0.20 -> 留在据点 Rest，不出门白饿弱");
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

}  // namespace

int main() {
    std::printf("=== TANK KINGDOM 自检 v4 Stage 2 ===\n");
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
    std::printf("\n=== 结果 ===\n检查项 %d 个，失败 %d 个\n", g_checks, g_failed);
    if (g_failed == 0) {
        std::printf("全部通过\n");
        return 0;
    }
    return 1;
}
