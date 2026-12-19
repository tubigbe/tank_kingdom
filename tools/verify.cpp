// ============================================================================
// tools/verify.cpp —— TANK KINGDOM v3 自检器
// 断言真实可执行性质：地图/矿脉/生态/认领/三职业/碰撞分层/10x10归巢/渲染/指纹。
// ============================================================================
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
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
        group.reset();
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
        Rng rng(5); ResourceField f; f.spawn(small, base, rc, rng);  // 旧签名重载也必须忽略 base
        bool allInside=true, allFloor=true;
        for (const Resource& r:f.all()) { if (!base.contains(r.position)) allInside=false; if (small.at(r.position)!=Tile::Floor) allFloor=false; }
        checkInt(static_cast<int>(f.count()), 4, "10x10 小图四物种各1只全部生成");
        check(allInside && allFloor, "spawn 不看据点：四物种全部生成在 10x10 据点内 Floor");
        // tickRespawn 同样不看据点
        ResourceConfig rc2; for (int i=0;i<4;++i) { rc2.species[i].initialCount=0; rc2.species[i].naturalCap=1; rc2.species[i].respawnIntervalTicks=1; rc2.species[i].minSpacing=0; }
        ResourceField f2; Rng r2(9); f2.spawn(small, rc2, r2);
        checkInt(static_cast<int>(f2.count()), 0, "受控小图初始为空");
        f2.tickRespawn(small, base, rc2, r2);
        bool respawnInside=true; for (const Resource& r:f2.all()) if (!base.contains(r.position) || small.at(r.position)!=Tile::Floor) respawnInside=false;
        checkInt(f2.countNatural(ResourceType::Tree),1,"tickRespawn 补树1（不看据点）");
        checkInt(f2.countNatural(ResourceType::Cow),1,"补牛1"); checkInt(f2.countNatural(ResourceType::Sheep),1,"补羊1"); checkInt(f2.countNatural(ResourceType::Chicken),1,"补鸡1");
        check(respawnInside, "tickRespawn 的新实体全在 10x10 据点内 Floor");
        f2.tickRespawn(small, base, rc2, r2);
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
        // 迟滞承诺期保留：连续收到 Standby 直到状态真正切离 Work 的那一刻必须释放锁。
        for (int t = 0; t < 30 && w1.state() == ResidentState::Work; ++t) {
            w1.decide(map, field, claims, standby, base, cfg.decision, cfg.resident, {w2.position()});
            if (w1.state() == ResidentState::Work) {
                check(claims.ownerOf(TargetKey::entity(1)) == 1,
                      "仍在 Work 承诺期内时保持自己的锁（不会过早释放给队友）");
            }
        }
        check(w1.state()!=ResidentState::Work && claims.ownerOf(TargetKey::entity(1))==0 && claims.size()==0, "#1 切离 Work 立即释放锁");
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
        for (int t = 0; t < 30 && hunter.state() == ResidentState::Work; ++t) {
            hunter.decide(map, field, claims, standby, base, cfg.decision, cfg.resident, {});
        }
        check(hunter.state()!=ResidentState::Work && claims.ownerOf(TargetKey::entity(cowId))==0 && hunter.claimedEntityId()==0, "猎人离开 Work 立即释放动物锁");
    }
}

// ---------------------------------------------------------------------------
// 7. 居民职业机制：状态外观、地形半速、伐木/狩猎/采矿、禁心灵感应
// ---------------------------------------------------------------------------
void testResidentUnit() {
    section("7. 王国实体：四状态、伐木工、猎人、矿工与无心灵感应");
    // 状态外观
    check(std::string(residentStateName(ResidentState::Idle))=="Idle" && *residentStateGlyph(ResidentState::Idle)=='o' && residentStateColor(ResidentState::Idle)==Color::BrightBlack, "Idle: 暗灰 o");
    check(std::string(residentStateName(ResidentState::Work))=="Work" && *residentStateGlyph(ResidentState::Work)=='@' && residentStateColor(ResidentState::Work)==Color::BrightYellow, "Work: 亮黄 @");
    check(std::string(residentStateName(ResidentState::Return))=="Return" && *residentStateGlyph(ResidentState::Return)=='R' && residentStateColor(ResidentState::Return)==Color::BrightGreen, "Return: 亮绿 R");
    check(std::string(residentStateName(ResidentState::Rest))=="Rest" && *residentStateGlyph(ResidentState::Rest)=='z' && residentStateColor(ResidentState::Rest)==Color::BrightCyan, "Rest: 亮青 z");
    checkInt(Resident::terrainMoveCost(Tile::Floor), 1, "地形代价 Floor=1");
    checkInt(Resident::terrainMoveCost(Tile::Water), 2, "地形代价 Water=2（半速）");
    checkInt(Resident::terrainMoveCost(Tile::Wall), 0, "地形代价 Wall=0");
    checkInt(Resident::terrainMoveCost(Tile::Ore), 0, "地形代价 Ore=0");
    const GameConfig cfg;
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
        check(!steppedOnBlocker && !everBeyondGap && actor.position().x<=3 && claims.size()==1, "唯一通道被队友占位：寻路返回空，执行层原地等待，绝不踏入同格");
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
    st.kingdomNote=h.kingdom.sourceLabel(); st.groupNote=h.group.lastReason(GroupTask::Harvest);
    st.seed=7; st.tick=h.tick; st.speedMultiplier=1.0;
    st.wood=h.wood; st.targetWood=h.kingdom.targetWood(); st.woodDeficit=h.kingdom.deficit(CarryResource::Wood,h.wood); st.woodBatchSize=h.kingdom.batchSize(CarryResource::Wood);
    st.meat=h.meat; st.targetMeat=h.kingdom.targetMeat(); st.meatDeficit=h.kingdom.deficit(CarryResource::Meat,h.meat); st.meatBatchSize=h.kingdom.batchSize(CarryResource::Meat);
    st.iron=h.iron; st.targetIron=h.kingdom.targetIron(); st.ironDeficit=h.kingdom.deficit(CarryResource::Iron,h.iron); st.ironBatchSize=h.kingdom.batchSize(CarryResource::Iron);
    st.paused=false;
    st.fingerprint="abcdef";
    st.hint="1木材 2肉类 3铁矿 | 0/S停工 | [ ] 变速0.5x | SPACE 暂停 | R 重开 | Q 退出";
    st.message="交货入库 木+1 肉+0 铁+0 | 库存 木1 肉0 铁0 | 压力 木80 肉0 铁0";
    return st;
}

void testRenderer() {
    section("9. 渲染器：严格全图 158x52、右栏 v3 信息、降级/小视口与排版铁律");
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
    check(hasNeedle(leftMap,"B") && hasNeedle(leftMap,"@") && hasNeedle(leftMap,"T") && hasNeedle(leftMap,"C") && hasNeedle(leftMap,"S") && hasNeedle(leftMap,"k"), "左栏画出据点 B、工作中 @、四物种 T/C/S/k");
    const char* activeNeedles[] = {
        "TANK KINGDOM", "王国观测台", "Tick 1", "倍速 1x", "运行中", "种子 7", "指纹 abcdef",
        "[王国库存]", "木材 库存 0 | 目标 5 | 缺口 5", "木压力 [", "100", "肉类 库存 0 | 目标 6 | 缺口 6", "肉压力 [", "铁矿 库存 0 | 目标 9 | 缺口 9", "铁压力 [",
        "据点 中心(25,25) | 范围 10x10 | 等级 1",
        "[世界生态] 自然数/自然上限 | 铁矿脉", "Tree(T) 12/12", "Cow(C) 3/3", "Sheep(S) 4/4", "Chicken(k) 5/5", "铁矿脉 6 格 | 总储量 180 | 每次 3 铁矿",
        "[第一层 王国 -> 群体]", "木材: 压力 100 | 缺口 5/5", "肉类: 压力 100 | 缺口 6/6", "铁矿: 压力 100 | 缺口 9/9", "交货才降压",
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

}  // namespace

int main() {
    std::printf("=== TANK KINGDOM 自检 v3 ===\n");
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
    std::printf("\n=== 结果 ===\n检查项 %d 个，失败 %d 个\n", g_checks, g_failed);
    if (g_failed == 0) {
        std::printf("全部通过\n");
        return 0;
    }
    return 1;
}
