// ============================================================================
// tools/verify.cpp —— 项目可执行规格 / 自检器（Round 1 v2）
// ----------------------------------------------------------------------------
// 退出码 0 表示全部断言通过。这里量的是真正要保证的性质：
//   1 Rng 唯一随机源            2 打分机制
//   3 聚团山体/河流/矿脉/连通   4 加权寻路与地形移动代价
//   5 四物种生态/来源/刷新      6 王国库存/压力与群体契合度契约
//   7 伐木工四状态/交货/同步    8 王国层与群体层契约
//   9 严格全图双栏渲染与降级    10 双伐木工与全链路结算/无心灵感应
// 所有“宽度”断言都用 tk::terminal::displayWidth，不用字节数。
// ============================================================================
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "config.h"
#include "contract.h"
#include "decision.h"
#include "fingerprint.h"
#include "group.h"
#include "kingdom.h"
#include "kingdom_base.h"
#include "map.h"
#include "renderer.h"
#include "resident.h"
#include "resource.h"
#include "rng.h"
#include "terminal.h"
#include "vec2.h"

namespace {

using namespace tk;

// ===========================================================================
// 极简测试框架
// ===========================================================================
int g_checks = 0;
int g_failed = 0;

void section(const char* name) { std::printf("\n[%s]\n", name); }

void check(bool ok, const char* what, const std::string& detail = std::string()) {
    ++g_checks;
    if (ok) {
        std::printf("  ok    %s\n", what);
    } else {
        ++g_failed;
        std::printf("  FAIL  %s%s%s\n", what, detail.empty() ? "" : "  -- ", detail.c_str());
    }
}

void checkInt(long long got, long long want, const char* what) {
    ++g_checks;
    if (got == want) {
        std::printf("  ok    %s (= %lld)\n", what, got);
    } else {
        ++g_failed;
        std::printf("  FAIL  %s: got %lld, want %lld\n", what, got, want);
    }
}

void checkNear(double got, double want, const char* what, double eps = 1e-9) {
    ++g_checks;
    if (std::abs(got - want) <= eps) {
        std::printf("  ok    %s (= %.6f)\n", what, got);
    } else {
        ++g_failed;
        std::printf("  FAIL  %s: got %.6f, want %.6f\n", what, got, want);
    }
}

GameMap makeMap(const MapConfig& cfg, Rng& rng) {
    GameMap map(cfg.width, cfg.height);
    map.generate(cfg, rng);
    return map;
}

MapConfig openMapConfig() {
    MapConfig cfg;
    cfg.wallDensityPercent = 0;
    cfg.generateRiver = false;
    cfg.oreClusters = 0;
    cfg.orePerCluster = 0;
    return cfg;
}

const Candidate* candidateOf(const Resident& r, ResidentState state) {
    for (const Candidate& c : r.lastCandidates()) {
        if (c.state == state) return &c;
    }
    return nullptr;
}

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::string current;
    for (char c : text) {
        if (c == '\n') {
            lines.push_back(current);
            current.clear();
        } else {
            current += c;
        }
    }
    if (!current.empty()) lines.push_back(current);
    return lines;
}

std::string intsToString(const std::vector<int>& values) {
    std::string out;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) out += ",";
        out += std::to_string(values[i]);
    }
    return out;
}

// 全链路无头小世界：与 main.cpp 的七段钟保持一致，用于王国/群体/个体联动断言。
struct Harness {
    GameConfig cfg;
    Rng rng;
    GameMap map;
    ResourceField field;
    Kingdom kingdom;
    WoodcutterGroup group;
    std::vector<Resident> residents;
    GroupOrder lastOrder;
    int wood = 0;
    std::vector<ActionResult> lastResults;

    Harness(unsigned seed, const GameConfig& config)
        : cfg(config),
          rng(seed),
          map(config.map.width, config.map.height) {
        map.generate(cfg.map, rng);
        kingdom.reset(map.defaultSpawn(), cfg.kingdom);
        const KingdomBase& base = kingdom.base();
        field.spawn(map, base, cfg.resource, rng);
        residents.emplace_back(base.center + Vec2{-1, 0}, cfg.resident);
        residents.emplace_back(base.center + Vec2{1, 0}, cfg.resident);
        group.reset();
        lastOrder = group.buildOrder(kingdom.demand(), cfg.group);
    }

    void step(bool injectHarvest = false, bool injectStop = false) {
        // ① 王国
        if (injectHarvest) kingdom.requestWoodBatch(wood, cfg.kingdom);
        if (injectStop) kingdom.stopWork(wood, cfg.kingdom);
        // ② 群体
        lastOrder = group.buildOrder(kingdom.demand(), cfg.group);
        // ③④ 所有伐木工只读决策（含同步与目标规划）
        for (std::size_t i = 0; i < residents.size(); ++i) {
            std::vector<Vec2> locked;
            for (std::size_t j = 0; j < residents.size(); ++j) {
                if (j == i) continue;
                const Resident& other = residents[j];
                if (other.state() == ResidentState::Work && other.hasTarget() &&
                    field.at(other.target()) != nullptr) {
                    locked.push_back(other.target());
                }
            }
            residents[i].decide(map, field, lastOrder, kingdom.base(), cfg.decision,
                                cfg.resident, locked);
        }
        // ⑤ 执行
        lastResults.clear();
        for (Resident& r : residents) {
            lastResults.push_back(r.execute(map, field, cfg.resident, kingdom.base()));
        }
        // ⑥ 结算
        int delivered = 0;
        for (const ActionResult& r : lastResults) delivered += r.woodGained;
        if (delivered > 0) {
            wood += delivered;
            kingdom.onWoodDelivered(wood, cfg.kingdom);
        }
        field.tickRespawn(map, kingdom.base(), cfg.resource, rng);
    }

    const Candidate* candidate(std::size_t i, ResidentState state) const {
        return candidateOf(residents[i], state);
    }
};

// ===========================================================================
// 1. 随机源
// ===========================================================================
void testRng() {
    section("1. Rng —— 唯一随机源");

    {
        Rng a(12345), b(12345);
        bool same = true;
        for (int i = 0; i < 1000; ++i) {
            if (a.range(-100, 100) != b.range(-100, 100)) same = false;
        }
        check(same, "同种子得到同一串数（1000 个样本）");
    }
    {
        Rng a(1), b(2);
        bool differ = false;
        for (int i = 0; i < 10; ++i) {
            if (a.range(0, 1000000) != b.range(0, 1000000)) differ = true;
        }
        check(differ, "不同种子得到不同的串");
    }
    {
        Rng rng(7);
        bool inRange = true;
        for (int i = 0; i < 10000; ++i) {
            const int v = rng.range(3, 9);
            if (v < 3 || v > 9) inRange = false;
        }
        check(inRange, "range(3,9) 始终落在闭区间内（10000 次）");
        checkInt(rng.range(5, 5), 5, "range(5,5) 退化为常数");
    }
    {
        Rng rng(99);
        int counts[7] = {0};
        const int total = 60000;
        for (int i = 0; i < total; ++i) ++counts[rng.range(1, 6)];
        const int expected = total / 6;
        int worst = 0;
        for (int face = 1; face <= 6; ++face) worst = std::max(worst, std::abs(counts[face] - expected));
        check(worst < expected / 20, "骰子 1..6 的分布大致均匀",
              "最大偏差 " + std::to_string(worst) + "/" + std::to_string(expected));
    }
    {
        Rng rng(3);
        const std::uint64_t before = rng.draws();
        rng.range(0, 1);
        check(rng.draws() > before, "抽样计数会随取数增长");
    }
    {
        std::vector<int> original{1, 2, 3, 4, 5, 6, 7, 8};
        Rng rng(5);
        std::vector<int> v = original;
        rng.shuffle(v);
        std::vector<int> sorted = v;
        std::sort(sorted.begin(), sorted.end());
        check(sorted == original, "洗牌不丢元素、不产生新元素");
        check(v != original, "洗牌确实改变了顺序");
    }
}

// ===========================================================================
// 2. 打分机制（共享的纯函数）
// ===========================================================================
void testDecisionEngine() {
    section("2. 打分机制（归一化 / 加权 / 排行 / 迟滞）");

    checkNear(clamp01(-5.0), 0.0, "clamp01 夹住下限");
    checkNear(clamp01(5.0), 1.0, "clamp01 夹住上限");
    checkNear(clamp01(0.3), 0.3, "clamp01 区间内原样返回");

    checkNear(normalize(50.0, 0.0, 100.0), 0.5, "normalize 线性映射");
    checkNear(normalize(-10.0, 0.0, 100.0), 0.0, "normalize 低于下界 -> 0");
    checkNear(normalize(999.0, 0.0, 100.0), 1.0, "normalize 高于上界 -> 1");
    checkNear(normalize(5.0, 10.0, 10.0), 0.0, "normalize 退化区间不除零");
    checkNear(normalizeInverse(0.0, 0.0, 100.0), 1.0, "normalizeInverse 下界 -> 1");
    checkNear(normalizeInverse(100.0, 0.0, 100.0), 0.0, "normalizeInverse 上界 -> 0");

    {
        const double easy = urgency(80.0, 0.0, 100.0);
        const double mid = urgency(50.0, 0.0, 100.0);
        const double dire = urgency(10.0, 0.0, 100.0);
        check(easy < mid && mid < dire, "急迫度随数值下降而单调上升");
        check(easy < 0.05, "从容时急迫度被压得很低（凸性）");
        check(dire > 0.5, "危险时急迫度很高（凸性）");
    }
    {
        const Weights w{0.0, 0.8, 0.0, 0.0};
        const ScoreTerms t = weigh(0.9, 0.5, 0.7, -0.2, w);
        checkNear(t.self, 0.0, "α=0 时自身项贡献为 0");
        checkNear(t.group, 0.4, "群体项 = beta(.8) * 特征(.5)");
        checkNear(t.env, 0.0, "γ=0 时环境项贡献为 0");
        checkNear(t.cost, 0.0, "δ=0 时代价项贡献为 0");
        checkNear(t.total(), 0.4, "总分 = 四项之和");
    }
    {
        const std::vector<double> scores{0.5, 0.9, 0.9, 0.1};
        const std::vector<Ranked> top = rankTop(scores, 3);
        checkInt(static_cast<long long>(top.size()), 3, "rankTop 截断到 topN");
        checkInt(static_cast<long long>(top[0].index), 1, "降序第一名（平局取小下标）");
        checkInt(static_cast<long long>(top[1].index), 2, "降序第二名");
        checkInt(static_cast<long long>(top[2].index), 0, "降序第三名");
        check(top[0].score >= top[1].score && top[1].score >= top[2].score, "排行榜确实降序");
    }
    {
        check(!shouldSwitch(0.5, 0.55, 1.15), "只高一点点 -> 不许换（防抖）");
        check(shouldSwitch(0.5, 0.60, 1.15), "超过余量门槛 -> 允许换");
        check(!shouldSwitch(0.5, 0.575, 1.15), "恰好等于门槛 -> 不换（必须严格大于）");
        check(shouldSwitch(0.0, 0.001, 1.15), "当前分 0 时，正的挑战者能上位");
        check(!shouldSwitch(0.0, 0.0, 1.15), "当前分 0 且挑战者也是 0 -> 不动");
    }
}

// ===========================================================================
// 3. 地图生成：聚团山体 / 河流 / 矿脉 / 连通 / 视线
// ===========================================================================
void testMapGeneration(int seedCount) {
    section("3. 地图生成管线（聚团山体 / 河流 / 矿脉 / 连通）");

    const MapConfig cfg;
    checkInt(cfg.width, 50, "默认地图宽保持 50");
    checkInt(cfg.height, 50, "默认地图高保持 50");

    int badSize = 0, badBorder = 0, badSpawn = 0, badConnectivity = 0;
    int noWater = 0, waterInBase = 0, badOreCount = 0, buriedOre = 0, borderOre = 0;
    int interiorWalls = 0, clusteredWalls = 0, isolatedInteriorWalls = 0;
    int oreWithOreNeighbor = 0, totalWater = 0, totalOre = 0;
    const int expectedOre = cfg.oreClusters * cfg.orePerCluster;
    const int clearR = std::max(1, cfg.spawnClearRadius);

    for (int s = 1; s <= seedCount; ++s) {
        Rng rng(static_cast<std::uint32_t>(s));
        const GameMap map = makeMap(cfg, rng);
        if (map.width() != cfg.width || map.height() != cfg.height) ++badSize;

        const Vec2 spawn = map.defaultSpawn();
        const KingdomBase defaultBase{spawn, 1, 1};

        // 四边必须仍是封闭山体（河与矿都不得开口）。
        for (int x = 0; x < map.width(); ++x) {
            if (map.at(Vec2{x, 0}) != Tile::Wall) ++badBorder;
            if (map.at(Vec2{x, map.height() - 1}) != Tile::Wall) ++badBorder;
        }
        for (int y = 0; y < map.height(); ++y) {
            if (map.at(Vec2{0, y}) != Tile::Wall) ++badBorder;
            if (map.at(Vec2{map.width() - 1, y}) != Tile::Wall) ++badBorder;
        }
        // 出生区至少覆盖 3x3 据点与 spawnClearRadius，且必须全是普通 Floor。
        for (int y = spawn.y - clearR; y <= spawn.y + clearR; ++y) {
            for (int x = spawn.x - clearR; x <= spawn.x + clearR; ++x) {
                if (map.at(Vec2{x, y}) != Tile::Floor) ++badSpawn;
            }
        }

        int waterHere = 0;
        for (int y = 0; y < map.height(); ++y) {
            for (int x = 0; x < map.width(); ++x) {
                const Vec2 p{x, y};
                const Tile t = map.at(p);
                const bool interior = x > 0 && y > 0 && x < map.width() - 1 && y < map.height() - 1;
                if (t == Tile::Water) {
                    ++waterHere;
                    ++totalWater;
                    if (!map.isWalkable(p)) ++badConnectivity;  // 水必须可通行
                    if (defaultBase.contains(p)) ++waterInBase;
                } else if (t == Tile::Ore) {
                    ++totalOre;
                    if (!interior) ++borderOre;
                    if (map.isWalkable(p)) ++badConnectivity;  // 矿脉不可通行
                    bool touchesWalkable = false;
                    for (const Vec2& d : {Vec2{0, -1}, Vec2{0, 1}, Vec2{-1, 0}, Vec2{1, 0}}) {
                        if (map.isWalkable(p + d)) {
                            touchesWalkable = true;
                            break;
                        }
                    }
                    if (!touchesWalkable) ++buriedOre;
                    bool nextToOre = false;
                    for (const Vec2& d : {Vec2{0, -1}, Vec2{0, 1}, Vec2{-1, 0}, Vec2{1, 0}}) {
                        if (map.at(p + d) == Tile::Ore) nextToOre = true;
                    }
                    if (nextToOre) ++oreWithOreNeighbor;
                } else if (t == Tile::Wall && interior) {
                    ++interiorWalls;
                    bool hasWallNeighbor4 = false;
                    bool hasWallNeighbor8 = false;
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            if (dx == 0 && dy == 0) continue;
                            const Tile neighbor = map.at(p + Vec2{dx, dy});
                            if (neighbor == Tile::Wall || neighbor == Tile::Ore) {
                                hasWallNeighbor8 = true;  // 矿脉也是岩体的一部分
                                if (dx == 0 || dy == 0) hasWallNeighbor4 = true;
                            }
                        }
                    }
                    if (hasWallNeighbor4) ++clusteredWalls;
                    if (!hasWallNeighbor8) ++isolatedInteriorWalls;
                }
            }
        }
        if (waterHere == 0) ++noWater;
        int oreHere = 0;
        for (int y = 0; y < map.height(); ++y) {
            for (int x = 0; x < map.width(); ++x) {
                if (map.at(Vec2{x, y}) == Tile::Ore) ++oreHere;
            }
        }
        if (oreHere != expectedOre) ++badOreCount;

        for (const Vec2& p : map.walkableTiles()) {
            if (p == spawn) continue;
            if (map.findPath(spawn, p).empty()) ++badConnectivity;
        }
    }

    std::printf("        （检查了 %d 张默认地图；总水格 %d，总矿格 %d，内部山格 %d）\n",
                seedCount, totalWater, totalOre, interiorWalls);
    checkInt(badSize, 0, "地图尺寸符合 50x50 配置");
    checkInt(badBorder, 0, "四周边框全为封闭山体（河/矿都不开口）");
    checkInt(badSpawn, 0, "出生点周围 3x3 据点与 spawnClearRadius 全是普通平地");
    checkInt(badConnectivity, 0, "水可通行、矿不可通行；所有可通行格都从出生点可达");
    checkInt(noWater, 0, "默认种子全部生成了随机河流");
    checkInt(waterInBase, 0, "河流避开地图中心据点 3x3 区域");
    checkInt(badOreCount, 0, "每张默认地图的矿脉数 == oreClusters * orePerCluster");
    checkInt(borderOre, 0, "矿脉不占外边框（只替换内部山体）");
    checkInt(buriedOre, 0, "所有矿脉都贴着可通行格（不埋死在实心山里）");
    check(interiorWalls > 0, "默认密度下确实长出了内部山体");
    check(clusteredWalls * 10 >= interiorWalls * 8,
          "元胞自动机山体成团：至少 80% 内部山格有四邻山体",
          std::to_string(interiorWalls - clusteredWalls) + " 个孤立内部山格 / " +
              std::to_string(interiorWalls));
    checkInt(isolatedInteriorWalls, 0, "没有完全孤立的单格内部山（八邻域内至少连着山，聚团而非散点）");
    check(oreWithOreNeighbor > 0, "存在相邻矿格（矿脉按簇分布而非纯散点）");

    // wallDensityPercent == 0 的纯空地必须可控：无山、无河、无矿。
    {
        const MapConfig open = openMapConfig();
        Rng rng(123);
        const GameMap empty = makeMap(open, rng);
        int nonFloorInterior = 0;
        for (int y = 1; y < empty.height() - 1; ++y) {
            for (int x = 1; x < empty.width() - 1; ++x) {
                if (empty.at(Vec2{x, y}) != Tile::Floor) ++nonFloorInterior;
            }
        }
        checkInt(nonFloorInterior, 0, "wallDensityPercent=0 且关河关矿：内部保持纯空地");
    }
    // 河可单独关闭；山体仍由元胞自动机生成。
    {
        MapConfig dry = cfg;
        dry.generateRiver = false;
        Rng rng(4);
        const GameMap dryMap = makeMap(dry, rng);
        int water = 0, ore = 0;
        for (int y = 0; y < dryMap.height(); ++y) {
            for (int x = 0; x < dryMap.width(); ++x) {
                if (dryMap.at(Vec2{x, y}) == Tile::Water) ++water;
                if (dryMap.at(Vec2{x, y}) == Tile::Ore) ++ore;
            }
        }
        checkInt(water, 0, "generateRiver=false 时不生成任何 Water");
        check(ore > 0, "关河后山体/矿脉仍正常生成");
    }
    // 密度 0 只关闭山体，不强制关河：河是独立配置。
    {
        MapConfig grass = cfg;
        grass.wallDensityPercent = 0;
        grass.oreClusters = 0;
        grass.orePerCluster = 0;
        Rng rng(5);
        const GameMap grassMap = makeMap(grass, rng);
        int walls = 0, water = 0;
        for (int y = 1; y < grassMap.height() - 1; ++y) {
            for (int x = 1; x < grassMap.width() - 1; ++x) {
                if (grassMap.at(Vec2{x, y}) == Tile::Wall) ++walls;
                if (grassMap.at(Vec2{x, y}) == Tile::Water) ++water;
            }
        }
        checkInt(walls, 0, "wallDensityPercent=0 时元胞自动机不生成任何内部山");
        check(water > 0, "河流是否生成由 generateRiver 独立控制");
    }

    // Tile 语义与视线：Wall/Ore 挡视线，Floor/Water 不挡。
    {
        GameMap lab(9, 5);
        check(lab.isWalkable(Vec2{1, 2}), "Floor 可通行");
        check(lab.hasLineOfSight(Vec2{1, 2}, Vec2{7, 2}), "Floor 不挡视线");
        lab.setTile(Vec2{4, 2}, Tile::Water);
        check(lab.isWalkable(Vec2{4, 2}), "Water 可通行");
        check(lab.hasLineOfSight(Vec2{1, 2}, Vec2{7, 2}), "Water 不挡视线");
        lab.setTile(Vec2{4, 2}, Tile::Ore);
        check(!lab.isWalkable(Vec2{4, 2}), "Ore 不可通行");
        check(!lab.hasLineOfSight(Vec2{1, 2}, Vec2{7, 2}), "Ore 阻挡视线");
        lab.setTile(Vec2{4, 2}, Tile::Wall);
        check(!lab.isWalkable(Vec2{4, 2}), "Wall 不可通行");
        check(!lab.hasLineOfSight(Vec2{1, 2}, Vec2{7, 2}), "Wall 阻挡视线");
    }
}

// ===========================================================================
// 4. 寻路：默认等权 + NPC 自定义代价的加权 Dijkstra
// ===========================================================================
void testPathfinding() {
    section("4. 寻路（默认等权 / NPC 加权最短耗时）");

    checkInt(Resident::terrainMoveCost(Tile::Floor), 1, "伐木工地形代价 Floor -> 1");
    checkInt(Resident::terrainMoveCost(Tile::Water), 2, "伐木工地形代价 Water -> 2");
    checkInt(Resident::terrainMoveCost(Tile::Wall), 0, "伐木工地形代价 Wall -> 0 不可走");
    checkInt(Resident::terrainMoveCost(Tile::Ore), 0, "伐木工地形代价 Ore -> 0 不可走");

    // 手工 7x5 全 Floor：直线穿 3 格水是 4 步但耗时 7；绕行上侧是 6 步全陆耗时 6。
    {
        GameMap lab(7, 5);
        const Vec2 from{1, 2};
        const Vec2 to{5, 2};
        lab.setTile(Vec2{2, 2}, Tile::Water);
        lab.setTile(Vec2{3, 2}, Tile::Water);
        lab.setTile(Vec2{4, 2}, Tile::Water);

        const std::vector<Vec2> unitPath = lab.findPath(from, to);
        checkInt(static_cast<long long>(unitPath.size()), 4, "默认等权最短路：直线 4 步（可穿水）");

        const TileCostFn cost = [&lab](const Vec2& p) { return Resident::terrainMoveCost(lab.at(p)); };
        const std::vector<Vec2> weighted = lab.findPath(from, to, cost);
        int totalCost = 0;
        int waterSteps = 0;
        Vec2 prev = from;
        bool validSteps = true;
        for (const Vec2& step : weighted) {
            if (manhattan(prev, step) != 1 || !lab.isWalkable(step)) validSteps = false;
            if (lab.at(step) == Tile::Water) ++waterSteps;
            totalCost += cost(step);
            prev = step;
        }
        check(validSteps, "加权路径每一步四邻相邻且可通行");
        check(!weighted.empty() && weighted.back() == to, "加权路径以目标结尾");
        check(std::find(weighted.begin(), weighted.end(), from) == weighted.end(), "加权路径不含起点");
        checkInt(static_cast<long long>(weighted.size()), 6, "加权最短路绕开 3 格水（6 步）而不是穿水（4 步）");
        checkInt(waterSteps, 0, "加权最短路选择全陆绕行");
        checkInt(totalCost, 6, "加权最短路累计耗时 6 < 穿水耗时 7");
        check(lab.findPath(from, to, cost) == weighted, "同一地图与代价函数 -> 同一条路径（确定破平）");

        // 把绕行封死，只剩水路：加权路径必须仍能穿水，代价 = 2+2+2+1 = 7。
        lab.setTile(Vec2{1, 1}, Tile::Wall);
        lab.setTile(Vec2{2, 1}, Tile::Wall);
        lab.setTile(Vec2{3, 1}, Tile::Wall);
        lab.setTile(Vec2{4, 1}, Tile::Wall);
        lab.setTile(Vec2{5, 1}, Tile::Wall);
        lab.setTile(Vec2{1, 3}, Tile::Wall);
        lab.setTile(Vec2{2, 3}, Tile::Wall);
        lab.setTile(Vec2{3, 3}, Tile::Wall);
        lab.setTile(Vec2{4, 3}, Tile::Wall);
        lab.setTile(Vec2{5, 3}, Tile::Wall);
        const std::vector<Vec2> forced = lab.findPath(from, to, cost);
        int forcedCost = 0;
        for (const Vec2& step : forced) forcedCost += cost(step);
        checkInt(static_cast<long long>(forced.size()), 4, "只有水路可走时加权路径仍可达");
        checkInt(forcedCost, 7, "强迫穿 3 格水的累计耗时为 3*2+1=7");
    }

    // 默认生成图：路径合法、不含起点、含终点、不短于曼哈顿下界。
    {
        const MapConfig cfg;
        Rng rng(2024);
        const GameMap map = makeMap(cfg, rng);
        const Vec2 spawn = map.defaultSpawn();

        check(map.findPath(spawn, spawn).empty(), "findPath(a,a) 返回空");
        check(map.findPath(spawn, Vec2{0, 0}).empty(), "目标是墙时返回空路径");
        check(map.findPath(Vec2{0, 0}, spawn).empty(), "起点是墙时返回空路径");

        int badStart = 0, badEnd = 0, badStep = 0, badWalkable = 0, tooShort = 0, tested = 0;
        const std::vector<Vec2> floors = map.walkableTiles();
        for (int i = 0; i < 200 && !floors.empty(); ++i) {
            const Vec2 target = floors[rng.pick(floors.size())];
            const std::vector<Vec2> path = map.findPath(spawn, target);
            if (path.empty() && target != spawn) ++badEnd;
            if (path.empty()) continue;
            ++tested;
            if (std::find(path.begin(), path.end(), spawn) != path.end()) ++badStart;
            if (!(path.back() == target)) ++badEnd;
            Vec2 prev = spawn;
            for (const Vec2& step : path) {
                if (manhattan(step, prev) != 1) ++badStep;
                if (!map.isWalkable(step)) ++badWalkable;
                prev = step;
            }
            if (static_cast<int>(path.size()) < manhattan(spawn, target)) ++tooShort;
        }
        std::printf("        （在含山/河/矿的默认图上抽查了 %d 条路径）\n", tested);
        checkInt(badStart, 0, "路径不含起点");
        checkInt(badEnd, 0, "路径以目标结尾");
        checkInt(badStep, 0, "相邻两步只差一格（没有瞬移）");
        checkInt(badWalkable, 0, "路径上每一格都可通行（可含水面）");
        checkInt(tooShort, 0, "路径长度不小于曼哈顿下界");
    }

    // 纯空地：默认等权最短路长度 == 曼哈顿距离。
    {
        const MapConfig open = openMapConfig();
        Rng rng(1);
        const GameMap empty = makeMap(open, rng);
        int mismatch = 0;
        const Vec2 a{1, 1};
        for (int y = 1; y < empty.height() - 1; y += 7) {
            for (int x = 1; x < empty.width() - 1; x += 7) {
                const Vec2 b{x, y};
                if (static_cast<int>(empty.findPath(a, b).size()) != manhattan(a, b)) ++mismatch;
            }
        }
        checkInt(mismatch, 0, "空地图上路径长度 == 曼哈顿距离（等权 BFS/Dijkstra 正确）");
    }
}

// ===========================================================================
// 5. 世界生态：四物种 / 只刷 Floor / 来源 / 上限 / 定时刷新 / 指纹
// ===========================================================================
void testResources() {
    section("5. 世界生态（四物种 ResourceField / 来源 / 上限 / 定时刷新）");

    // (a) 表驱动：四项名字、符号、颜色、产出与砍伐耗时。
    checkInt(kResourceTypeCount, 4, "ResourceType 扩展为 4 种");
    checkInt(kResourceTypeCount, kResourceSpeciesSlots, "资源表与 config 槽位手工同步哨兵");
    {
        const ResourceInfo& tree = resourceInfo(ResourceType::Tree);
        const ResourceInfo& cow = resourceInfo(ResourceType::Cow);
        const ResourceInfo& sheep = resourceInfo(ResourceType::Sheep);
        const ResourceInfo& chicken = resourceInfo(ResourceType::Chicken);
        check(std::string(tree.name) == "Tree" && tree.glyph == 'T' && tree.color == Color::Green &&
                  tree.yieldAmount == 1 && tree.harvestTicks == 6,
              "Tree: T/Green/yield 1/harvestTicks 6");
        check(std::string(cow.name) == "Cow" && cow.glyph == 'C' && cow.color == Color::Yellow &&
                  cow.yieldAmount == 0,
              "Cow: C/Yellow/不产木材");
        check(std::string(sheep.name) == "Sheep" && sheep.glyph == 'S' &&
                  sheep.color == Color::BrightWhite && sheep.yieldAmount == 0,
              "Sheep: S/BrightWhite/不产木材");
        check(std::string(chicken.name) == "Chicken" && chicken.glyph == 'k' &&
                  chicken.color == Color::BrightYellow && chicken.yieldAmount == 0,
              "Chicken: k/BrightYellow/不产木材");
    }

    // (b) 默认生态：只落普通 Floor、不进据点、不重叠、初始数量正确、动物静止。
    {
        const ResourceConfig cfg;
        const MapConfig mapCfg;
        const int trials = 20;
        int badCount = 0, badSpeciesCount = 0, notFloor = 0, inBase = 0, duplicated = 0;
        int animalsMoved = 0, animalCountChanged = 0;
        for (int i = 0; i < trials; ++i) {
            Rng rng(static_cast<std::uint32_t>(500 + i));
            const GameMap map = makeMap(mapCfg, rng);
            const Vec2 spawn = map.defaultSpawn();
            const KingdomBase base{spawn, 1, 1};
            ResourceField field;
            field.spawn(map, base, cfg, rng);

            int expectedTotal = 0;
            for (int k = 0; k < kResourceTypeCount; ++k) {
                const int want = std::min(cfg.of(k).initialCount, cfg.of(k).naturalCap);
                expectedTotal += want;
                if (field.countNatural(static_cast<ResourceType>(k)) != want) ++badSpeciesCount;
            }
            if (static_cast<int>(field.count()) != expectedTotal) ++badCount;

            for (const Resource& r : field.all()) {
                if (map.at(r.position) != Tile::Floor) ++notFloor;
                if (base.contains(r.position)) ++inBase;
                if (r.origin != SpawnOrigin::Natural) ++badSpeciesCount;
            }
            for (std::size_t a = 0; a < field.all().size(); ++a) {
                for (std::size_t b = a + 1; b < field.all().size(); ++b) {
                    if (field.all()[a].position == field.all()[b].position) ++duplicated;
                }
            }

            std::vector<Vec2> animalsBefore;
            for (const Resource& r : field.all()) {
                if (r.type != ResourceType::Tree) animalsBefore.push_back(r.position);
            }
            for (int t = 0; t < 120; ++t) field.tickRespawn(map, base, cfg, rng);
            std::vector<Vec2> animalsAfter;
            for (const Resource& r : field.all()) {
                if (r.type != ResourceType::Tree) animalsAfter.push_back(r.position);
            }
            if (animalsBefore != animalsAfter) ++animalsMoved;
            if (field.countNatural(ResourceType::Cow) != cfg.of(1).naturalCap ||
                field.countNatural(ResourceType::Sheep) != cfg.of(2).naturalCap ||
                field.countNatural(ResourceType::Chicken) != cfg.of(3).naturalCap) {
                ++animalCountChanged;
            }
        }
        std::printf("        （跑了 %d 轮默认生态生成，动物各观察 120 tick）\n", trials);
        checkInt(badSpeciesCount, 0, "四物种初始自然数 == min(initialCount, naturalCap)，来源均为 Natural");
        checkInt(badCount, 0, "生态总数 == 各物种初始数之和");
        checkInt(notFloor, 0, "所有自然生态只生成在普通平地 Tile::Floor");
        checkInt(inBase, 0, "自然生态不生成在王国据点 3x3 范围内");
        checkInt(duplicated, 0, "同一格不会出现两个实体（任意物种都不重叠）");
        checkInt(animalsMoved, 0, "Cow/Sheep/Chicken 全部静止：120 tick 内位置不变");
        checkInt(animalCountChanged, 0, "满额动物不被自然刷新器重复补充");
    }

    // (c) 定时自然刷新：纯 tick 计数、四种间隔、Floor/据点约束、自然上限。
    GameMap lab(12, 10);
    for (int y = 0; y < lab.height(); ++y) {
        for (int x = 0; x < lab.width(); ++x) lab.setTile(Vec2{x, y}, Tile::Water);
    }
    for (int y = 1; y <= 3; ++y) {
        for (int x = 1; x <= 10; ++x) lab.setTile(Vec2{x, y}, Tile::Floor);
    }
    KingdomBase labBase;
    labBase.center = Vec2{6, 5};
    labBase.radius = 1;
    labBase.level = 1;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) lab.setTile(labBase.center + Vec2{dx, dy}, Tile::Floor);
    }
    // 故意在山体/水边留几格非 Floor 地形，确保刷新只挑普通平地。
    lab.setTile(Vec2{1, 1}, Tile::Wall);
    lab.setTile(Vec2{2, 1}, Tile::Ore);

    ResourceConfig refreshCfg;
    for (ResourceSpeciesConfig& s : refreshCfg.species) s = ResourceSpeciesConfig{0, 0, 0, 1};
    refreshCfg.minDistanceFromSpawn = 0;
    refreshCfg.species[0] = ResourceSpeciesConfig{2, 3, 3, 1};  // Tree: +1 every 3 tick to cap 3
    refreshCfg.species[1] = ResourceSpeciesConfig{0, 2, 4, 1};  // Cow: every 4 to cap 2
    refreshCfg.species[2] = ResourceSpeciesConfig{0, 1, 2, 1};  // Sheep: every 2 to cap 1
    refreshCfg.species[3] = ResourceSpeciesConfig{0, 3, 5, 1};  // Chicken: every 5 to cap 3

    Rng labRng(77);
    ResourceField labField;
    labField.spawn(lab, labBase, refreshCfg, labRng);
    checkInt(labField.countNatural(ResourceType::Tree), 2, "受控实验田：初始 Tree 2");
    checkInt(labField.countNatural(ResourceType::Cow), 0, "受控实验田：初始 Cow 0");
    checkInt(labField.countNatural(ResourceType::Sheep), 0, "受控实验田：初始 Sheep 0");
    checkInt(labField.countNatural(ResourceType::Chicken), 0, "受控实验田：初始 Chicken 0");

    bool everInvalid = false, everOverCap = false, everDuplicate = false;
    std::array<int, 4> at2{0, 0, 0, 0}, at3{0, 0, 0, 0}, at5{0, 0, 0, 0}, at20{0, 0, 0, 0};
    for (int t = 1; t <= 20; ++t) {
        labField.tickRespawn(lab, labBase, refreshCfg, labRng);
        for (const Resource& r : labField.all()) {
            if (lab.at(r.position) != Tile::Floor || labBase.contains(r.position)) everInvalid = true;
            if (r.origin != SpawnOrigin::Natural) everInvalid = true;
        }
        for (std::size_t a = 0; a < labField.all().size(); ++a) {
            for (std::size_t b = a + 1; b < labField.all().size(); ++b) {
                if (labField.all()[a].position == labField.all()[b].position) everDuplicate = true;
            }
        }
        for (int k = 0; k < kResourceTypeCount; ++k) {
            const ResourceType type = static_cast<ResourceType>(k);
            if (labField.countNatural(type) > refreshCfg.of(k).naturalCap) everOverCap = true;
            if (t == 2) at2[static_cast<std::size_t>(k)] = labField.countNatural(type);
            if (t == 3) at3[static_cast<std::size_t>(k)] = labField.countNatural(type);
            if (t == 5) at5[static_cast<std::size_t>(k)] = labField.countNatural(type);
            if (t == 20) at20[static_cast<std::size_t>(k)] = labField.countNatural(type);
        }
    }
    check(!everInvalid, "定时刷新只生成在 Floor、不进据点、来源 Natural");
    check(!everDuplicate, "定时刷新不与其他实体重叠");
    check(!everOverCap, "任何时刻自然数量都不超过 naturalCap");
    checkInt(at2[2], 1, "Sheep 间隔 2：第 2 tick 到点补 1 只");
    checkInt(at3[0], 3, "Tree 间隔 3：第 3 tick 补到自然上限 3");
    checkInt(at3[1], 0, "Cow 间隔 4：第 3 tick 尚未刷新");
    checkInt(at5[1], 1, "Cow 间隔 4：第 5 tick 已补到 1");
    checkInt(at5[3], 1, "Chicken 间隔 5：第 5 tick 已补到 1");
    check(at20[0] == 3 && at20[1] == 2 && at20[2] == 1 && at20[3] == 3,
          "20 tick 后四物种分别补到自然上限 3/2/1/3");
    {
        const std::uint64_t drawsAtCap = labRng.draws();
        for (int t = 0; t < 20; ++t) labField.tickRespawn(lab, labBase, refreshCfg, labRng);
        check(labRng.draws() == drawsAtCap, "自然数满额时不消耗 Rng、不再刷新");
        checkInt(static_cast<long long>(labField.count()), 9, "满额后生态总数稳定为 9");
    }

    // (d) Kingdom 来源不占用自然上限：先种一棵王国树，自然刷新仍能补满自然额度。
    {
        ResourceConfig kcfg;
        for (ResourceSpeciesConfig& s : kcfg.species) s = ResourceSpeciesConfig{0, 0, 0, 1};
        kcfg.minDistanceFromSpawn = 0;
        kcfg.species[0] = ResourceSpeciesConfig{0, 1, 2, 1};
        Rng r(9);
        ResourceField kf;
        kf.spawn(lab, labBase, kcfg, r);
        checkInt(kf.countNatural(ResourceType::Tree), 0, "王国林实验：初始自然树 0");
        const Vec2 kingdomTreePos{3, 2};
        check(lab.at(kingdomTreePos) == Tile::Floor && !labBase.contains(kingdomTreePos),
              "王国种树点选在据点外普通平地");
        check(kf.add(ResourceType::Tree, kingdomTreePos, SpawnOrigin::Kingdom), "add(Kingdom) 种下一棵王国树");
        checkInt(kf.countNatural(ResourceType::Tree), 0, "Kingdom 树不计入 countNatural（不占自然上限）");
        checkInt(kf.countType(ResourceType::Tree), 1, "countType 包含王国树，总数 1");
        check(!kf.add(ResourceType::Cow, kingdomTreePos, SpawnOrigin::Natural), "重叠位置 add 会失败");
        kf.tickRespawn(lab, labBase, kcfg, r);
        checkInt(kf.countNatural(ResourceType::Tree), 0, "间隔未到（第 1 tick）自然树还没补");
        kf.tickRespawn(lab, labBase, kcfg, r);
        checkInt(kf.countNatural(ResourceType::Tree), 1, "第 2 tick 自然刷新补出 1 棵：Kingdom 树没堵住自然额度");
        checkInt(kf.countType(ResourceType::Tree), 2, "自然树 + 王国树共存，总数 2");
        const Resource* kingdomTree = kf.at(kingdomTreePos);
        check(kingdomTree != nullptr && kingdomTree->origin == SpawnOrigin::Kingdom,
              "王国树种在指定格且 origin 仍为 Kingdom");
        for (int t = 0; t < 12; ++t) kf.tickRespawn(lab, labBase, kcfg, r);
        checkInt(kf.countNatural(ResourceType::Tree), 1, "自然树已满额：后续不再超刷");
        checkInt(kf.countType(ResourceType::Tree), 2, "王国树始终不占用自然上限");
        Vec2 secondKingdomPos{-1, -1};
        for (int y = 1; y <= 3 && secondKingdomPos.x < 0; ++y) {
            for (int x = 1; x <= 10; ++x) {
                const Vec2 p{x, y};
                if (lab.at(p) == Tile::Floor && !labBase.contains(p) && kf.at(p) == nullptr) {
                    secondKingdomPos = p;
                    break;
                }
            }
        }
        check(secondKingdomPos.x >= 0 &&
                  kf.add(ResourceType::Tree, secondKingdomPos, SpawnOrigin::Kingdom),
              "自然满额时仍可在空闲平地种下第二棵王国树");
        for (int t = 0; t < 6; ++t) kf.tickRespawn(lab, labBase, kcfg, r);
        checkInt(kf.countNatural(ResourceType::Tree), 1, "再加王国树也不会让自然计数超过上限");
        checkInt(kf.countType(ResourceType::Tree), 3, "自然 1 + 王国 2 共存");
    }

    // (e) nearestOf 物种过滤、确定平局、排除列表。
    {
        ResourceField nf;
        check(nf.add(ResourceType::Tree, Vec2{1, 0}, SpawnOrigin::Natural), "测试资源：树 A");
        check(nf.add(ResourceType::Cow, Vec2{0, 0}, SpawnOrigin::Natural), "测试资源：牛（更近但不是树）");
        check(nf.add(ResourceType::Tree, Vec2{5, 0}, SpawnOrigin::Kingdom), "测试资源：王国树 B");
        check(nf.add(ResourceType::Tree, Vec2{9, 0}, SpawnOrigin::Natural), "测试资源：树 C");
        check(nf.add(ResourceType::Chicken, Vec2{0, 1}, SpawnOrigin::Natural), "测试资源：鸡");
        const Vec2 probe{0, 0};
        const Resource* nearestTree = nf.nearestOf(probe, ResourceType::Tree);
        check(nearestTree != nullptr && nearestTree->position == Vec2{1, 0},
              "nearestOf(Tree) 只找树：忽略距离 0 的牛，也包含 Kingdom 树");
        const Resource* nearestCow = nf.nearestOf(probe, ResourceType::Cow);
        check(nearestCow != nullptr && nearestCow->position == Vec2{0, 0}, "nearestOf(Cow) 精确返回牛");
        const Resource* nearestSheep = nf.nearestOf(probe, ResourceType::Sheep);
        check(nearestSheep == nullptr, "nearestOf(Sheep) 无该物种时返回 nullptr");
        const Resource* nearestChicken = nf.nearestOf(probe, ResourceType::Chicken);
        check(nearestChicken != nullptr && nearestChicken->position == Vec2{0, 1}, "nearestOf(Chicken) 返回鸡");
        const Resource* after1 = nf.nearestOf(probe, ResourceType::Tree, {Vec2{1, 0}});
        check(after1 != nullptr && after1->position == Vec2{5, 0}, "排除列表：跳过错过的队友锁定树 A -> 树 B");
        const Resource* after2 =
            nf.nearestOf(probe, ResourceType::Tree, {Vec2{1, 0}, Vec2{5, 0}});
        check(after2 != nullptr && after2->position == Vec2{9, 0}, "排除列表：继续跳过 B -> 树 C");
        const Resource* afterAll =
            nf.nearestOf(probe, ResourceType::Tree, {Vec2{1, 0}, Vec2{5, 0}, Vec2{9, 0}});
        check(afterAll == nullptr, "排除列表过滤全部候选时返回 nullptr（由调用方决定共用最后一棵）");
        check(nf.nearest(probe) == nearestTree, "旧接口 nearest() 等价于 nearestOf(Tree)");
        check(nf.removeAt(Vec2{0, 0}) && nf.removeAt(Vec2{0, 1}), "removeAt 可移除任意物种");
        check(nf.countType(ResourceType::Cow) == 0 && nf.countNatural(ResourceType::Chicken) == 0,
              "移除后物种计数同步变化");
    }

    // (f) 指纹：position / type / origin / 刷新计时器全部影响 mixInto。
    {
        auto hashOf = [](const ResourceField& f) {
            Fingerprint fp;
            f.mixInto(fp);
            return fp.value();
        };
        ResourceField a, b, c, d;
        a.add(ResourceType::Tree, Vec2{2, 2}, SpawnOrigin::Natural);
        b.add(ResourceType::Tree, Vec2{2, 2}, SpawnOrigin::Kingdom);
        c.add(ResourceType::Cow, Vec2{2, 2}, SpawnOrigin::Natural);
        d.add(ResourceType::Tree, Vec2{3, 2}, SpawnOrigin::Natural);
        check(hashOf(a) != hashOf(b), "origin 不同 -> ResourceField 指纹不同");
        check(hashOf(a) != hashOf(c), "type 不同 -> 指纹不同");
        check(hashOf(a) != hashOf(d), "position 不同 -> 指纹不同");

        ResourceConfig tf;
        for (ResourceSpeciesConfig& s : tf.species) s = ResourceSpeciesConfig{0, 0, 0, 1};
        tf.minDistanceFromSpawn = 0;
        tf.species[0] = ResourceSpeciesConfig{1, 2, 3, 1};
        Rng ra(31), rb(31);
        ResourceField fa, fb;
        fa.spawn(lab, labBase, tf, ra);
        fb.spawn(lab, labBase, tf, rb);
        checkInt(fa.countNatural(ResourceType::Tree), 1, "计时器指纹实验：两田各种 1 棵自然树");
        check(hashOf(fa) == hashOf(fb), "同种子同配置生态初始指纹一致");
        fa.tickRespawn(lab, labBase, tf, ra);
        checkInt(fa.respawnTimerTicks(ResourceType::Tree), 1, "刷新计时器随 tick 走到 1");
        check(hashOf(fa) != hashOf(fb), "仅刷新计时器不同 -> 指纹不同（计时器已进 mixInto）");
    }
}

// ===========================================================================
// 6. 王国层与群体层契约：缺口比例压力、动态 beta、契合度表
// ===========================================================================
void testKingdomAndGroup() {
    section("6. 王国库存压力与群体契约");

    KingdomConfig kcfg;
    GroupConfig gcfg;
    WoodcutterGroup group;
    checkInt(gcfg.harvestPressureThreshold, 1, "群体压力阈值默认 1（按缺口比例适配）");
    checkInt(kcfg.orderBatchSize, 5, "王国一批目标默认 5 根");
    checkInt(kcfg.baseRadius, 1, "王国据点默认半径 1（3x3）");

    // ---- 契合度表：列顺序 Idle, Work, Return, Rest ----
    {
        KingdomDemand zero;
        zero.woodPressure = 0;
        const GroupOrder standby = group.buildOrder(zero, gcfg);
        check(standby.task == GroupTask::Standby, "压力 0 -> Standby");
        checkNear(standby.weight, 1.0, "Standby 的权重固定 1.0");
        checkNear(standby.fit(ResidentState::Idle), 0.70, "Standby fit[Idle] = 0.70");
        checkNear(standby.fit(ResidentState::Work), 0.00, "Standby fit[Work] = 0.00");
        checkNear(standby.fit(ResidentState::Return), 1.00, "Standby fit[Return] = 1.00");
        checkNear(standby.fit(ResidentState::Rest), 0.40, "Standby fit[Rest] = 0.40");

        KingdomDemand full;
        full.woodPressure = 100;
        const GroupOrder harvest = group.buildOrder(full, gcfg);
        check(harvest.task == GroupTask::Harvest, "压力 100 -> Harvest");
        checkNear(harvest.weight, 1.0, "Harvest 满压力时 beta = 1.0");
        checkNear(harvest.fit(ResidentState::Idle), 0.20, "Harvest fit[Idle] = 0.20");
        checkNear(harvest.fit(ResidentState::Work), 0.85, "Harvest fit[Work] = 0.85");
        checkNear(harvest.fit(ResidentState::Return), 1.00, "Harvest fit[Return] = 1.00");
        checkNear(harvest.fit(ResidentState::Rest), 0.00, "Harvest fit[Rest] = 0.00");
        check(harvest.fit(ResidentState::Return) > harvest.fit(ResidentState::Work),
              "Harvest 下 Return > Work：背木/满载者优先交货");
    }

    // ---- 动态 beta = clamp01(pressure / 100)；阈值边界 ----
    {
        KingdomDemand d;
        d.woodPressure = 0;
        check(group.buildOrder(d, gcfg).task == GroupTask::Standby, "阈值边界：压力 0 -> Standby");
        d.woodPressure = 1;
        GroupOrder o = group.buildOrder(d, gcfg);
        check(o.task == GroupTask::Harvest, "阈值边界：压力 1 -> Harvest（取等号）");
        checkNear(o.weight, 0.01, "压力 1 -> beta 0.01");
        d.woodPressure = 50;
        checkNear(group.buildOrder(d, gcfg).weight, 0.50, "压力 50 -> beta 0.50");
        d.woodPressure = 80;
        checkNear(group.buildOrder(d, gcfg).weight, 0.80, "压力 80 -> beta 0.80");
        d.woodPressure = 100;
        checkNear(group.buildOrder(d, gcfg).weight, 1.00, "压力 100 -> beta 1.00");
        d.woodPressure = 150;
        checkNear(group.buildOrder(d, gcfg).weight, 1.00, "压力超出 100 时 beta 仍夹在 1.00");
    }
    {
        KingdomDemand d;
        d.woodPressure = 73;
        const GroupOrder a = group.buildOrder(d, gcfg);
        const GroupOrder b = group.buildOrder(d, gcfg);
        check(a.task == b.task && a.weight == b.weight, "群体层是纯函数：同输入同输出");
    }

    // ---- KingdomBase：切比雪夫距离半径 -> 3x3（可配置扩大）----
    {
        const Vec2 center{25, 25};
        const KingdomBase base{center, 1, 1};
        int inside = 0;
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                if (base.contains(Vec2{center.x + dx, center.y + dy})) ++inside;
            }
        }
        checkInt(inside, 9, "radius=1 的据点恰好包含 9 格（3x3）");
        check(base.contains(Vec2{center.x - 1, center.y - 1}) &&
                  base.contains(Vec2{center.x + 1, center.y + 1}),
              "据点边界按切比雪夫距离包含四个角");
        check(!base.contains(Vec2{center.x + 2, center.y}), "据点外的格不属于 3x3 范围");
        checkInt(base.sideLength(), 3, "radius=1 -> 边长 3");
    }

    // ---- Kingdom：目标、缺口比例压力、交货重算 ----
    {
        Kingdom k;
        const Vec2 center{25, 25};
        k.reset(center, kcfg);
        const KingdomBase& base = k.base();
        check(base.center == center && base.level == 1 && base.radius == 1,
              "reset 后据点 center=默认出生点、level=1、radius=1");
        checkInt(base.sideLength(), 3, "reset 后据点范围 3x3");
        checkInt(k.targetWood(), 0, "开局目标木材 = 0");
        checkInt(k.deficit(0), 0, "开局缺口 = 0");
        checkInt(k.demand().woodPressure, 0, "开局木头压力 = 0");
        checkInt(k.orderBatchSize(), kcfg.orderBatchSize, "参考缺口 orderBatchSize = 配置批次");

        k.requestWoodBatch(0, kcfg);
        checkInt(k.targetWood(), 5, "按 1：目标 = max(旧目标, 库存) + 5 = 5");
        checkInt(k.deficit(0), 5, "按 1 后缺口 = 5");
        checkInt(k.demand().woodPressure, 100, "满缺口 5/5 -> 压力 100");
        const int expectedPressure[] = {80, 60, 40, 20, 0};
        for (int stock = 1; stock <= 5; ++stock) {
            k.onWoodDelivered(stock, kcfg);
            checkInt(k.demand().woodPressure, expectedPressure[stock - 1],
                     ("交货后库存 " + std::to_string(stock) + " -> 缺口比例压力").c_str());
            checkInt(k.targetWood(), 5, "交货只降压力，不篡改本批目标");
        }
        checkInt(k.deficit(5), 0, "交满后缺口归零");

        // 再按 1：在 max(旧目标5, 当前库存3)+5 = 10；缺口7，压力按比例夹到100。
        k.requestWoodBatch(3, kcfg);
        checkInt(k.targetWood(), 10, "再次按 1：目标 = max(旧目标 5, 库存 3) + 5 = 10");
        checkInt(k.deficit(3), 7, "当前库存 3 -> 缺口 7");
        checkInt(k.demand().woodPressure, 100, "缺口 7/5 比例压力 140 被夹到 100");
        k.onWoodDelivered(5, kcfg);
        checkInt(k.demand().woodPressure, 100, "库存 5 缺口 5 -> 压力 100");
        k.onWoodDelivered(6, kcfg);
        checkInt(k.demand().woodPressure, 80, "库存 6 缺口 4 -> 压力 80");
        k.onWoodDelivered(8, kcfg);
        checkInt(k.demand().woodPressure, 40, "库存 8 缺口 2 -> 压力 40");
        k.onWoodDelivered(10, kcfg);
        checkInt(k.demand().woodPressure, 0, "库存 10 缺口 0 -> 压力 0");

        // 按 2 停工：目标=当前库存，压力立即归零，之后交货不会反弹。
        k.requestWoodBatch(10, kcfg);
        checkInt(k.targetWood(), 15, "库存 10 时按 1 -> 目标 15");
        checkInt(k.demand().woodPressure, 100, "目标 15 库存 10 -> 缺口 5 满压力");
        k.stopWork(4, kcfg);
        checkInt(k.targetWood(), 4, "按 2：目标降到当前库存 4");
        checkInt(k.deficit(4), 0, "停工后缺口 0");
        checkInt(k.demand().woodPressure, 0, "停工后压力 0");
        k.onWoodDelivered(7, kcfg);
        checkInt(k.demand().woodPressure, 0, "停工后晚到的交货使库存超过目标，压力仍为 0");
        k.onWoodDelivered(20, kcfg);
        checkInt(k.demand().woodPressure, 0, "库存超过目标时缺口夹到 >=0，不出现负压力");
    }
    // ---- 不同批次大小：压力 = clamp(缺口*100 / orderBatchSize) ----
    {
        KingdomConfig kc = kcfg;
        kc.orderBatchSize = 6;
        Kingdom k;
        k.reset(Vec2{10, 10}, kc);
        k.requestWoodBatch(0, kc);
        checkInt(k.targetWood(), 6, "批次 6：目标 6");
        checkInt(k.demand().woodPressure, 100, "批次 6：满缺口压力 100");
        const int expected[] = {83, 66, 50, 33, 16, 0};
        for (int stock = 1; stock <= 6; ++stock) {
            k.onWoodDelivered(stock, kc);
            checkInt(k.demand().woodPressure, expected[stock - 1],
                     ("批次 6 库存 " + std::to_string(stock) + " 的整数比例压力").c_str());
        }
    }
    // ---- radius 可配置 / 随等级扩展的预留 ----
    {
        KingdomConfig kc = kcfg;
        kc.baseRadius = 2;
        Kingdom k;
        k.reset(Vec2{20, 20}, kc);
        int inside = 0;
        for (int dy = -3; dy <= 3; ++dy) {
            for (int dx = -3; dx <= 3; ++dx) {
                if (k.base().contains(Vec2{20 + dx, 20 + dy})) ++inside;
            }
        }
        checkInt(k.base().sideLength(), 5, "baseRadius=2 -> 范围 5x5");
        checkInt(inside, 25, "baseRadius=2 的据点包含 25 格");
        check(k.base().level == 1, "开局等级仍为 1（范围由可配置 radius 决定）");
    }
    // ---- Kingdom 状态进指纹：压力/目标/据点变化必须改变指纹 ----
    {
        auto hashOf = [](const Kingdom& k) {
            Fingerprint fp;
            k.mixInto(fp);
            return fp.value();
        };
        Kingdom a, b, c, d, e;
        a.reset(Vec2{25, 25}, kcfg);
        b.reset(Vec2{25, 25}, kcfg);
        check(hashOf(a) == hashOf(b), "同状态 Kingdom 指纹一致");
        b.requestWoodBatch(0, kcfg);
        check(hashOf(a) != hashOf(b), "下目标后目标/压力变化 -> 指纹不同");
        c.reset(Vec2{25, 25}, kcfg);
        c.stopWork(2, kcfg);
        d.reset(Vec2{25, 25}, kcfg);
        d.onWoodDelivered(2, kcfg);
        check(hashOf(c) != hashOf(d), "目标不同 -> Kingdom 指纹不同");
        e.reset(Vec2{26, 25}, kcfg);
        check(hashOf(a) != hashOf(e), "据点坐标变化 -> 指纹不同");
    }
}

// ===========================================================================
// 7. 伐木工个体：四状态外观 / 地形移动速度 / 只砍树 / 双人分树
// ===========================================================================
void testResidentUnit() {
    section("7. 伐木工个体（四状态 / 河半速 / 只砍树 / 分头选树）");

    // ---- 四状态符号/颜色 ----
    checkInt(kResidentStateCount, 4, "ResidentState 有 4 个状态");
    check(std::string(residentStateName(ResidentState::Idle)) == "Idle", "状态名 Idle");
    check(std::string(residentStateName(ResidentState::Work)) == "Work", "状态名 Work");
    check(std::string(residentStateName(ResidentState::Return)) == "Return", "状态名 Return");
    check(std::string(residentStateName(ResidentState::Rest)) == "Rest", "状态名 Rest");
    check(*residentStateGlyph(ResidentState::Idle) == 'o' &&
              residentStateColor(ResidentState::Idle) == Color::BrightBlack,
          "Idle: 暗灰 o");
    check(*residentStateGlyph(ResidentState::Work) == '@' &&
              residentStateColor(ResidentState::Work) == Color::BrightYellow,
          "Work: 亮黄 @");
    check(*residentStateGlyph(ResidentState::Return) == 'R' &&
              residentStateColor(ResidentState::Return) == Color::BrightGreen,
          "Return: 亮绿 R（或亮绿 @ 均可）");
    check(*residentStateGlyph(ResidentState::Rest) == 'z' &&
              residentStateColor(ResidentState::Rest) == Color::BrightCyan,
          "Rest: 亮青 z");

    ResidentConfig rcfg;
    DecisionConfig dcfg;
    GroupOrder harvestOrder;
    harvestOrder.task = GroupTask::Harvest;
    harvestOrder.weight = 1.0;

    // ---- 河水中速度严格减半：强迫走廊，对照全陆地 ----
    {
        GameMap corridor(12, 7);
        for (int y = 0; y < corridor.height(); ++y) {
            for (int x = 0; x < corridor.width(); ++x) corridor.setTile(Vec2{x, y}, Tile::Wall);
        }
        for (int x = 1; x <= 10; ++x) corridor.setTile(Vec2{x, 3}, Tile::Floor);
        corridor.setTile(Vec2{4, 3}, Tile::Water);
        corridor.setTile(Vec2{5, 3}, Tile::Water);
        corridor.setTile(Vec2{6, 3}, Tile::Water);
        const KingdomBase base{Vec2{2, 3}, 1, 1};
        const Vec2 treePos{9, 3};

        auto runCorridor = [&](const GameMap& map, std::vector<std::pair<int, Vec2>>& moves) {
            ResourceField rf;
            rf.add(ResourceType::Tree, treePos, SpawnOrigin::Natural);
            Resident r({2, 3}, rcfg);
            Vec2 prev = r.position();
            for (int tick = 1; tick <= 30; ++tick) {
                r.tick(map, rf, harvestOrder, base, dcfg, rcfg);
                if (r.position() != prev) {
                    moves.push_back(std::make_pair(tick, r.position()));
                    prev = r.position();
                }
                if (r.position() == treePos) break;
            }
            return r;
        };

        GameMap dry(12, 7);
        for (int y = 0; y < dry.height(); ++y) {
            for (int x = 0; x < dry.width(); ++x) dry.setTile(Vec2{x, y}, Tile::Wall);
        }
        for (int x = 1; x <= 10; ++x) dry.setTile(Vec2{x, 3}, Tile::Floor);

        std::vector<std::pair<int, Vec2>> dryMoves;
        std::vector<std::pair<int, Vec2>> wetMoves;
        Resident dryR = runCorridor(dry, dryMoves);
        Resident wetR = runCorridor(corridor, wetMoves);
        check(wetR.position() == treePos && dryR.position() == treePos, "对照实验：两人都走到目标树");
        checkInt(static_cast<long long>(dryMoves.size()), 7, "全陆地走廊：7 次移动到达 (9,3)");
        checkInt(static_cast<long long>(wetMoves.size()), 7, "含 3 格水走廊：仍走同一条 7 步直线");
        const int expectedDryTicks[] = {1, 3, 5, 7, 9, 11, 13};
        const int expectedWetTicks[] = {1, 3, 7, 11, 15, 17, 19};
        bool dryOk = dryMoves.size() == 7;
        bool wetOk = wetMoves.size() == 7;
        for (std::size_t i = 0; i < dryMoves.size() && i < 7; ++i) {
            if (dryMoves[i].first != expectedDryTicks[i] || dryMoves[i].second.x != 3 + static_cast<int>(i)) dryOk = false;
        }
        for (std::size_t i = 0; i < wetMoves.size() && i < 7; ++i) {
            if (wetMoves[i].first != expectedWetTicks[i] || wetMoves[i].second.x != 3 + static_cast<int>(i)) wetOk = false;
        }
        check(dryOk, "全陆地：每 2 tick 走一格（tick 1,3,5,7,9,11,13）");
        check(wetOk, "含水路：进入水格后间隔 4 tick，出水平地恢复 2 tick（1,3,7,11,15,17,19）",
              "实际 " + std::to_string(wetMoves.empty() ? 0 : wetMoves.back().first));
    }

    // ---- 只砍 Tree：动物更近也不碰；无树时待在据点 ----
    {
        GameMap lab(13, 7);  // 全 Floor 的受控地图
        const KingdomBase base{Vec2{3, 3}, 1, 1};
        ResourceField rf;
        rf.add(ResourceType::Sheep, Vec2{2, 4}, SpawnOrigin::Natural);    // 距居民 1，更近
        rf.add(ResourceType::Chicken, Vec2{1, 3}, SpawnOrigin::Natural);  // 距居民 1，更近
        rf.add(ResourceType::Cow, Vec2{4, 3}, SpawnOrigin::Natural);      // 距居民 2
        rf.add(ResourceType::Tree, Vec2{9, 3}, SpawnOrigin::Natural);     // 真正的树最远
        Resident r({2, 3}, rcfg);
        bool touchedAnimal = false;
        int felled = 0;
        int carriedAtCut = 0;
        for (int tick = 0; tick < 200 && felled == 0; ++tick) {
            const ActionResult res = r.tick(lab, rf, harvestOrder, base, dcfg, rcfg);
            if (res.treeFell) {
                ++felled;
                carriedAtCut = r.carryingWood();
                if (res.woodGained != 0) touchedAnimal = true;
            }
            if (r.hasTarget() && rf.at(r.target()) != nullptr &&
                rf.at(r.target())->type != ResourceType::Tree) {
                touchedAnimal = true;
            }
        }
        checkInt(felled, 1, "只砍 Tree：最终砍倒 1 棵树");
        check(!touchedAnimal, "目标永远是 Tree，ActionResult.woodGained 在砍倒时为 0");
        checkInt(r.carryingWood(), 1, "砍倒后背负 +1（尚未入库）");
        checkInt(carriedAtCut, 1, "砍倒瞬间 carryingWood_ 已经增加");
        check(rf.at(Vec2{9, 3}) == nullptr, "被砍的树已从 ResourceField 移除");
        check(rf.at(Vec2{2, 4}) != nullptr && rf.at(Vec2{1, 3}) != nullptr &&
                  rf.at(Vec2{4, 3}) != nullptr,
              "更近的 Sheep/Chicken/Cow 全部毫发无损");
        checkInt(rf.countNatural(ResourceType::Cow) + rf.countNatural(ResourceType::Sheep) +
                     rf.countNatural(ResourceType::Chicken),
                 3, "三只动物仍在场");

        ResourceField onlyAnimals;
        onlyAnimals.add(ResourceType::Cow, Vec2{4, 3}, SpawnOrigin::Natural);
        onlyAnimals.add(ResourceType::Sheep, Vec2{2, 4}, SpawnOrigin::Natural);
        onlyAnimals.add(ResourceType::Chicken, Vec2{1, 3}, SpawnOrigin::Natural);
        Resident idle({2, 3}, rcfg);
        for (int tick = 0; tick < 60; ++tick) idle.tick(lab, onlyAnimals, harvestOrder, base, dcfg, rcfg);
        check(idle.state() == ResidentState::Idle, "没有 Tree 时 Harvest 也派不动：驻点伐木工保持 Idle");
        checkInt(idle.carryingWood(), 0, "没有树可砍时不会误采动物");
        checkInt(static_cast<long long>(onlyAnimals.count()), 3, "动物-only 场景资源一个不少");
        const Candidate* workCandidate = candidateOf(idle, ResidentState::Work);
        check(workCandidate != nullptr && !workCandidate->feasible,
              "无树时 Work 候选仍显示在面板上，但标为不可行");
        const Candidate* returnCandidate = candidateOf(idle, ResidentState::Return);
        check(returnCandidate != nullptr && !returnCandidate->feasible,
              "在据点内且未背负木材时 Return 不可行");
    }

    // ---- 双人目标规划：优先避开队友锁定的树；只剩一棵时可共用 ----
    {
        GameMap lab(15, 11);
        const KingdomBase base{Vec2{7, 5}, 1, 1};
        GroupOrder order;
        order.task = GroupTask::Harvest;
        order.weight = 1.0;

        ResourceField twoTrees;
        twoTrees.add(ResourceType::Tree, Vec2{7, 2}, SpawnOrigin::Natural);  // A：两人都最近
        twoTrees.add(ResourceType::Tree, Vec2{2, 5}, SpawnOrigin::Natural);  // B：#2 的后备
        Resident r1({6, 5}, rcfg);
        Resident r2({8, 5}, rcfg);
        r1.decide(lab, twoTrees, order, base, dcfg, rcfg, {});
        std::vector<Vec2> locked;
        if (r1.state() == ResidentState::Work && r1.hasTarget()) locked.push_back(r1.target());
        r2.decide(lab, twoTrees, order, base, dcfg, rcfg, locked);
        check(r1.state() == ResidentState::Work && r2.state() == ResidentState::Work,
              "两名伐木工收到 Harvest 都进入 Work");
        check(r1.hasTarget() && r1.target() == Vec2{7, 2}, "#1 锁定最近的树 A(7,2)");
        check(r2.hasTarget() && r2.target() == Vec2{2, 5},
              "#2 避开队友已锁定的 A，转选次近的树 B(2,5)");
        check(r1.target() != r2.target(), "有两棵树时两人分头行动，不挤同一棵");

        ResourceField oneTree;
        oneTree.add(ResourceType::Tree, Vec2{7, 2}, SpawnOrigin::Natural);
        Resident s1({6, 5}, rcfg);
        Resident s2({8, 5}, rcfg);
        s1.decide(lab, oneTree, order, base, dcfg, rcfg, {});
        std::vector<Vec2> lockedLast;
        if (s1.hasTarget()) lockedLast.push_back(s1.target());
        s2.decide(lab, oneTree, order, base, dcfg, rcfg, lockedLast);
        check(s1.hasTarget() && s2.hasTarget() && s1.target() == s2.target() &&
                  s1.target() == Vec2{7, 2},
              "只剩最后一棵树时允许共用目标，不因互相谦让而站着不动");
        int fellCount = 0;
        int totalReportedWood = 0;
        for (int tick = 0; tick < 100 && fellCount == 0; ++tick) {
            const ActionResult a1 = s1.execute(lab, oneTree, rcfg, base);
            const ActionResult a2 = s2.execute(lab, oneTree, rcfg, base);
            if (a1.treeFell) ++fellCount;
            if (a2.treeFell) ++fellCount;
            totalReportedWood += a1.woodGained + a2.woodGained;
            if (a1.treeFell && a1.woodGained != 0) totalReportedWood += 1000;
            if (a2.treeFell && a2.woodGained != 0) totalReportedWood += 1000;
        }
        checkInt(fellCount, 1, "共用最后一棵树：只有一名伐木工成功砍倒");
        checkInt(totalReportedWood, 0, "砍倒瞬间没有任何木材被申报入库（woodGained 仍为 0）");
        checkInt(s1.carryingWood() + s2.carryingWood(), 1, "整棵树只产出 1 根，装在一名伐木工背上");
    }
}

// ===========================================================================
// 8. 全链路七段钟：库存/压力/动态权重/交货/禁止心灵感应/全员归巢
// ===========================================================================
void testFullKingdomLoop() {
    section("8. 全链路：交货前不入库、缺口降压、beta 权重分、无心灵感应、全员归巢");

    const GameConfig cfg;  // 默认：50x50，2 伐木工，批次 5，carryCapacity 1

    // ---- (a) 王国没有命令：所有伐木工从开局起留/回到 3x3 据点，不砍树 ----
    {
        Harness h(5, cfg);
        for (int t = 0; t < 240; ++t) h.step();
        bool allHomeIdle = true;
        for (const Resident& r : h.residents) {
            if (!h.kingdom.base().contains(r.position()) || r.state() != ResidentState::Idle) {
                allHomeIdle = false;
            }
        }
        checkInt(h.wood, 0, "无命令 240 tick：库存木材始终 0");
        checkInt(h.kingdom.demand().woodPressure, 0, "无命令：木头压力 0");
        check(h.lastOrder.task == GroupTask::Standby && h.lastOrder.weight == 1.0,
              "无命令群体任务 Standby，权重 1.0");
        check(allHomeIdle, "无命令：2 名伐木工都在 3x3 据点内待命（Idle）");
        checkInt(h.field.countType(ResourceType::Tree), 12, "无命令：一棵树都没砍");
    }

    // ---- (b) 催木材：完整观察砍倒 / 交货 / 压力阶梯 / 权重分 / 最终归巢 ----
    {
        Harness h(7, cfg);
        struct AnimalSnap {
            ResourceType type;
            Vec2 position;
            SpawnOrigin origin;
        };
        std::vector<AnimalSnap> animalsBefore;
        for (const Resource& r : h.field.all()) {
            if (r.type != ResourceType::Tree) animalsBefore.push_back(AnimalSnap{r.type, r.position, r.origin});
        }
        checkInt(static_cast<long long>(animalsBefore.size()), 12, "初始动物 3 牛 + 4 羊 + 5 鸡 = 12 只");

        h.step(/*injectHarvest=*/true);
        checkInt(h.kingdom.targetWood(), 5, "按 1 催木材：本批目标木材 = 5");
        checkInt(h.kingdom.demand().woodPressure, 100, "满缺口：压力 100");
        checkInt(h.wood, 0, "刚催木材尚未交货：库存仍 0");
        check(h.lastOrder.task == GroupTask::Harvest && std::abs(h.lastOrder.weight - 1.0) < 1e-12,
              "压力 100 -> 群体 Harvest，beta = 1.000");
        const Candidate* firstWork = h.candidate(0, ResidentState::Work);
        const double initialGroupTerm = firstWork != nullptr ? firstWork->terms.group : -1.0;
        checkNear(initialGroupTerm, 0.85, "首 tick #1 Work 群体项 = beta(1.0) * fit(0.85) = 0.85");

        std::vector<int> pressuresAtDelivery;  // 初始压力 + 每次有交货的结算后压力
        pressuresAtDelivery.push_back(100);
        bool settlementBug = false;
        bool sawCutBeforeDelivery = false;
        bool cutStayedOutOfLedger = false;
        bool cutCarried = false;
        bool cutBetaUnchanged = false;
        bool sawOutsideOldBeta = false;
        double outsideOldHeldWeight = -1.0;
        double outsideNewGroupWeight = -1.0;
        bool betaCheckDone = false;
        bool betaScoreDropped = false;
        bool needBetaCheckNextTick = false;
        std::string betaDebug;
        int loopEndTick = -1;

        for (int tick = 2; tick <= 3000; ++tick) {
            if (h.kingdom.demand().woodPressure == 0 && h.wood >= h.kingdom.targetWood()) break;
            const int beforeWood = h.wood;
            const int beforePressure = h.kingdom.demand().woodPressure;
            const bool checkBetaNow = needBetaCheckNextTick;
            needBetaCheckNextTick = false;
            h.step();  // 无额外注入：玩家只下过开局那一次催木材

            int delivered = 0;
            bool anyFell = false;
            for (std::size_t i = 0; i < h.lastResults.size(); ++i) {
                const ActionResult& r = h.lastResults[i];
                if (r.treeFell) {
                    anyFell = true;
                    if (r.woodGained != 0) settlementBug = true;  // 砍倒同一 tick 不应交货
                    if (h.residents[i].carryingWood() < 1) settlementBug = true;
                }
                if (r.woodGained > 0) delivered += r.woodGained;
            }

            if (delivered > 0) {
                pressuresAtDelivery.push_back(h.kingdom.demand().woodPressure);
                if (h.wood != beforeWood + delivered) settlementBug = true;
                if (pressuresAtDelivery.size() == 2) needBetaCheckNextTick = true;  // 首次交货 -> 80
            } else {
                if (h.wood != beforeWood) settlementBug = true;
                if (h.kingdom.demand().woodPressure != beforePressure) settlementBug = true;
            }

            if (anyFell && !sawCutBeforeDelivery && pressuresAtDelivery.size() == 1 && delivered == 0) {
                sawCutBeforeDelivery = true;
                bool carrySeen = false;
                for (std::size_t i = 0; i < h.lastResults.size(); ++i) {
                    if (h.lastResults[i].treeFell && h.residents[i].carryingWood() >= 1) carrySeen = true;
                }
                cutCarried = carrySeen;
                // 砍倒只到背负层：库存仍 0、目标仍 5、压力仍 100、群体权重仍 1.000。
                cutStayedOutOfLedger = (h.wood == 0 && h.kingdom.targetWood() == 5 &&
                                        h.kingdom.demand().woodPressure == 100 && h.lastOrder.task == GroupTask::Harvest &&
                                        std::abs(h.lastOrder.weight - 1.0) < 1e-12 && h.kingdom.deficit(h.wood) == 5);
                const Candidate* cutWork = h.candidate(0, ResidentState::Work);
                cutBetaUnchanged = cutWork != nullptr && std::abs(cutWork->terms.group - 0.85) < 1e-9;
            }

            if (checkBetaNow) {
                for (std::size_t i = 0; i < h.residents.size(); ++i) {
                    const Resident& r = h.residents[i];
                    const Candidate* w = candidateOf(r, ResidentState::Work);
                    char dbg[192];
                    std::snprintf(dbg, sizeof(dbg), "#%zu pos(%d,%d) inside=%d state=%s held=%s heldW=%.6f workTerm=%.9f; ",
                                  i + 1, r.position().x, r.position().y,
                                  h.kingdom.base().contains(r.position()) ? 1 : 0,
                                  residentStateName(r.state()),
                                  r.heldOrder().task == GroupTask::Harvest ? "Harvest" : "Standby",
                                  r.heldOrder().weight, w != nullptr ? w->terms.group : -999.0);
                    betaDebug += dbg;
                    if (w != nullptr && r.heldOrder().task == GroupTask::Harvest &&
                        std::abs(r.heldOrder().weight - 0.8) < 1e-9) {
                        betaCheckDone = true;
                        if (std::abs(w->terms.group - 0.68) < 1e-9) betaScoreDropped = true;
                    }
                }
            }

            // 首次交货后群体 beta 已降到 0.8；仍在野外的另一人应静止在旧权重 1.0，群体分不降。
            if (pressuresAtDelivery.size() >= 2 && !sawOutsideOldBeta &&
                h.lastOrder.task == GroupTask::Harvest && h.lastOrder.weight > 0.0 &&
                h.lastOrder.weight < 0.999) {
                for (std::size_t i = 0; i < h.residents.size(); ++i) {
                    const Resident& r = h.residents[i];
                    if (!h.kingdom.base().contains(r.position()) &&
                        r.heldOrder().task == GroupTask::Harvest &&
                        r.heldOrder().weight > h.lastOrder.weight + 1e-9) {
                        sawOutsideOldBeta = true;
                        outsideOldHeldWeight = r.heldOrder().weight;
                        outsideNewGroupWeight = h.lastOrder.weight;
                    }
                }
            }
            loopEndTick = tick;
        }
        (void)loopEndTick;

        check(sawCutBeforeDelivery, "观察到首次砍倒（此时还没有任何交货）");
        check(cutStayedOutOfLedger && cutBetaUnchanged,
              "砍倒只增加背负：库存 0、目标 5、压力 100、beta 1.000、Work 群体分 0.850 全不变");
        check(cutCarried, "砍倒者的 carryingWood_ 增加，而 ActionResult.woodGained == 0");
        check(!settlementBug, "结算守恒：库存只在 woodGained>0 的 tick 增加，增量 == 申报之和");
        const std::vector<int> expectedPressures{100, 80, 60, 40, 20, 0};
        check(pressuresAtDelivery == expectedPressures,
              "交货后按剩余缺口比例降压：100 -> 80 -> 60 -> 40 -> 20 -> 0",
              "实际 " + intsToString(pressuresAtDelivery));
        check(h.kingdom.targetWood() == 5 && h.kingdom.deficit(h.wood) == 0 &&
                  h.kingdom.demand().woodPressure == 0 && h.wood >= 5,
              "交满本批后：目标 5、缺口 0、压力 0、库存至少 5");
        check(betaCheckDone && betaScoreDropped,
              "压力 80 后据点内个体同步 beta=0.800：#1 Work 群体项从 0.850 降到 0.680", betaDebug);
        check(sawOutsideOldBeta && std::abs(outsideOldHeldWeight - 1.0) < 1e-12 && outsideNewGroupWeight < 0.999,
              "降压后仍在野外的伐木工手持 beta 仍为 1.000，不随最新群体 beta 下降（禁止心灵感应）");

        // 不再按任何键：压力已 0 -> 群体 Standby。所有野外者必须陆续回据点并停留。
        bool settled = false;
        bool stayedHome = true;
        int stableTicks = 0;
        int stableWood = -1;
        for (int tick = 0; tick < 4000; ++tick) {
            h.step();
            bool allHomeIdle = true;
            for (const Resident& r : h.residents) {
                if (!h.kingdom.base().contains(r.position()) || r.state() != ResidentState::Idle ||
                    r.carryingWood() != 0) {
                    allHomeIdle = false;
                }
            }
            if (allHomeIdle) {
                if (stableTicks == 0) stableWood = h.wood;
                if (h.wood != stableWood) stayedHome = false;
                ++stableTicks;
                if (stableTicks >= 200) {
                    settled = true;
                    break;
                }
            } else {
                stableTicks = 0;
                stableWood = -1;
            }
        }
        check(settled && stayedHome, "无命令后所有伐木工都回到 3x3 据点并连续 200 tick 保持 Idle");
        check(h.lastOrder.task == GroupTask::Standby && std::abs(h.lastOrder.weight - 1.0) < 1e-12,
              "达标后群体派发 Standby，权重为 1.0");
        bool heldStandby = true;
        for (const Resident& r : h.residents) {
            if (r.heldOrder().task != GroupTask::Standby || std::abs(r.heldOrder().weight - 1.0) > 1e-12 ||
                !h.kingdom.base().contains(r.position()) || r.state() != ResidentState::Idle) {
                heldStandby = false;
            }
        }
        check(heldStandby, "两名伐木工都在据点内同步到 Standby/beta=1.000 并稳定 Idle");
        check(h.wood >= 5 && h.kingdom.deficit(h.wood) == 0 && h.kingdom.demand().woodPressure == 0,
              "归巢稳定后库存不再变化、缺口/压力保持 0");

        // 动物全程静止且数量/位置/来源未变：伐木工只砍 Tree。
        std::vector<AnimalSnap> animalsAfter;
        for (const Resource& r : h.field.all()) {
            if (r.type != ResourceType::Tree) animalsAfter.push_back(AnimalSnap{r.type, r.position, r.origin});
        }
        bool animalsSame = animalsBefore.size() == animalsAfter.size();
        for (std::size_t i = 0; i < animalsBefore.size() && i < animalsAfter.size(); ++i) {
            if (animalsBefore[i].type != animalsAfter[i].type ||
                animalsBefore[i].position != animalsAfter[i].position ||
                animalsBefore[i].origin != animalsAfter[i].origin) {
                animalsSame = false;
            }
        }
        check(animalsSame, "整局砍伐/交货/刷新过程中 Cow/Sheep/Chicken 位置、类型、来源始终不变");
    }

    // ---- (c) 禁止心灵感应：中途按 2 停工，野外个体沿用旧令完成当前工作再归巢 ----
    {
        Harness h(7, cfg);
        h.step(true);
        int chosen = -1;
        for (int t = 0; t < 80 && chosen < 0; ++t) {
            for (std::size_t i = 0; i < h.residents.size(); ++i) {
                const Resident& r = h.residents[i];
                if (!h.kingdom.base().contains(r.position()) && r.state() == ResidentState::Work &&
                    r.carryingWood() == 0) {
                    chosen = static_cast<int>(i);
                    break;
                }
            }
            if (chosen < 0) {
                if (h.wood > 0) break;
                h.step();
            }
        }
        check(chosen >= 0, "找到一名正在野外伐木、未背负木材的伐木工");
        if (chosen >= 0) {
            Resident& w = h.residents[static_cast<std::size_t>(chosen)];
            const GroupOrder oldHeld = w.heldOrder();
            const Candidate* beforeWork = candidateOf(w, ResidentState::Work);
            const double beforeGroup = beforeWork != nullptr ? beforeWork->terms.group : -1.0;
            check(oldHeld.task == GroupTask::Harvest && std::abs(oldHeld.weight - 1.0) < 1e-12,
                  "出门时领到 Harvest，beta=1.000");
            checkNear(beforeGroup, 0.85, "停工前该野外伐木工 Work 群体分 = 0.85");

            const int woodBeforeStop = h.wood;
            h.step(/*injectHarvest=*/false, /*injectStop=*/true);  // 玩家按 2
            checkInt(h.kingdom.targetWood(), woodBeforeStop, "中途停工：目标降为当前库存");
            checkInt(h.kingdom.demand().woodPressure, 0, "中途停工：王国压力立刻归零");
            check(h.lastOrder.task == GroupTask::Standby && std::abs(h.lastOrder.weight - 1.0) < 1e-12,
                  "最新群体命令变为 Standby，beta=1.0");
            check(w.heldOrder().task == GroupTask::Harvest &&
                      std::abs(w.heldOrder().weight - oldHeld.weight) < 1e-12,
                  "野外个体手持命令仍是出门前的 Harvest/beta=1.000（没被远程改写）");
            const Candidate* afterWork = candidateOf(w, ResidentState::Work);
            check(afterWork != nullptr && std::abs(afterWork->terms.group - beforeGroup) < 1e-12,
                  "野外个体群体分仍是 0.850：没有因停工瞬间改权重分");
            check(w.state() == ResidentState::Work,
                  "野外个体没有因 0 压力瞬间切回 Return/Idle，仍执行旧令");

            bool stillOutsideOldOrder = true;
            bool latestAlwaysStandby = true;
            bool entered = false;
            int outsideTicks = 0;
            for (int t = 0; t < 3000 && !entered; ++t) {
                h.step();
                if (h.lastOrder.task != GroupTask::Standby ||
                    std::abs(h.lastOrder.weight - 1.0) > 1e-12) {
                    latestAlwaysStandby = false;
                }
                const bool inside = h.kingdom.base().contains(w.position());
                if (inside) {
                    entered = true;
                } else {
                    ++outsideTicks;
                    if (w.heldOrder().task != GroupTask::Harvest ||
                        std::abs(w.heldOrder().weight - oldHeld.weight) > 1e-12) {
                        stillOutsideOldOrder = false;
                    }
                }
            }
            check(latestAlwaysStandby && h.lastOrder.task == GroupTask::Standby,
                  "等待归巢期间最新群体命令持续为 Standby");
            check(entered && outsideTicks > 0 && stillOutsideOldOrder,
                  "该伐木工在野外期间始终手持旧 Harvest/beta=1.000，最终带着木材回到 3x3 据点");
            h.step();  // 进入据点后的下一 tick 开头才允许同步最新命令
            check(w.heldOrder().task == GroupTask::Standby &&
                      std::abs(w.heldOrder().weight - 1.0) < 1e-12,
                  "踏入 3x3 据点后下一 tick 才同步到 Standby/beta=1.000");
            check(h.kingdom.base().contains(w.position()) && w.state() == ResidentState::Idle &&
                      w.carryingWood() == 0,
                  "同步后留在据点内 Idle，已交货不再背负");
            checkInt(h.kingdom.demand().woodPressure, 0, "晚到的交货入库后压力仍为 0（停工目标=旧库存）");
            check(h.wood > woodBeforeStop, "野外伐木工按旧令砍到的木材在归巢交货时正确入库");
        }
    }
}

// ==== VERIFY_PART_4 ====
void testRenderer() {
    section("9. 严格全图左右分栏渲染（displayWidth / 降级 / --view 固定视口）");

    // 直接测量终端显示宽度函数本身。
    checkInt(terminal::displayWidth("abc"), 3, "ASCII 宽度 = 字符数");
    checkInt(terminal::displayWidth("木材"), 4, "两个中文 = 4 列（不是 6 字节）");
    checkInt(terminal::displayWidth("木a"), 3, "中文 2 + 英文 1");
    checkInt(terminal::displayWidth(""), 0, "空串宽度 0");
    {
        const std::string broken = "木";
        checkInt(terminal::displayWidth(std::string_view(broken.data(), 1)), 0,
                 "截断的 UTF-8 不计数、不越界");
    }

    // 造一个真实状态：第 1 tick 后 #1 仍在据点内已同步、#2 已在野外沿用旧令。
    Harness h(7, GameConfig{});
    h.step(/*injectHarvest=*/true);
    RenderState state;
    state.map = &h.map;
    state.resources = &h.field;
    state.residents = h.residents.data();
    state.residentCount = h.residents.size();
    state.base = &h.kingdom.base();
    state.demand = &h.kingdom.demand();
    state.order = &h.lastOrder;
    state.resourceConfig = &h.cfg.resource;
    state.kingdomNote = h.kingdom.sourceLabel();
    state.groupNote = h.group.lastReason();
    state.seed = 4242;
    state.tick = 12345;
    state.speedMultiplier = 10;
    state.wood = h.wood;
    state.targetWood = h.kingdom.targetWood();
    state.woodDeficit = h.kingdom.deficit(h.wood);
    state.orderBatchSize = h.kingdom.orderBatchSize();
    state.message = "EVENT_MSG 交货测试";
    state.hint = "HINT_ONE 催木材\nHINT_TWO 停工";
    state.fingerprint = "abc123";
    state.paused = false;

    checkInt(state.residentCount, 2, "渲染状态携带 2 名伐木工");
    check(h.kingdom.base().contains(h.residents[0].position()), "第 1 tick：#1 位于据点内");
    check(!h.kingdom.base().contains(h.residents[1].position()), "第 1 tick：#2 已到野外");

    // ---- 显式全图视口：即使终端很小也正常出图（--view 覆盖门控）----
    ViewConfig fullView;
    fullView.width = 50;
    fullView.height = 50;
    Renderer explicitFull(fullView, /*useColor=*/false, /*explicitViewport=*/true);
    explicitFull.resize(20, 5);  // 故意给很小的终端：显式视口不受门控
    checkInt(explicitFull.viewWidth(), 50, "显式 --view 50x50：视口宽 50（不跟随 NPC、不缩）");
    checkInt(explicitFull.viewHeight(), 50, "显式 --view 50x50：视口高 50");
    checkInt(explicitFull.requiredWidth(), 158, "完整分栏所需最小宽 = 50*2+2+56 = 158");
    checkInt(explicitFull.requiredHeight(), 52, "完整分栏所需最小高 = 50+2 = 52");
    checkInt(explicitFull.frameWidth(), 158, "正常帧宽 158");
    checkInt(explicitFull.frameHeight(), 52, "正常帧高 52");

    const std::string frame = explicitFull.compose(state);
    const std::vector<std::string> lines = splitLines(frame);
    checkInt(static_cast<long long>(lines.size()), 52, "compose 实际输出 52 行 == frameHeight()");
    int badWidth = 0;
    std::string firstBadWidth;
    for (const std::string& line : lines) {
        const int w = terminal::displayWidth(line);
        if (w != explicitFull.frameWidth()) {
            ++badWidth;
            if (firstBadWidth.empty()) firstBadWidth = "宽度 " + std::to_string(w);
        }
    }
    checkInt(badWidth, 0, "全部 52 行（左右两栏）显示宽度严格等于 158");
    if (!firstBadWidth.empty()) std::printf("        首个异常: %s\n", firstBadWidth.c_str());

    // 左栏完整 50x50：逐行取出纯 ASCII 的 102 列地图框核查。
    bool leftRowsOk = true;
    std::string leftMap;
    for (int y = 0; y < 50; ++y) {
        const std::string& line = lines[static_cast<std::size_t>(y + 1)];
        const std::string left = line.substr(0, 102);
        if (left.size() != 102 || left.front() != '|' || left.back() != '|') leftRowsOk = false;
        leftMap += left;
        leftMap += '\n';
    }
    check(leftRowsOk, "左栏 50 行地图数据各自以 | 起始/结束且宽 102 列（完整 50x50）");
    check(lines[0].rfind("+- TANK KINGDOM", 0) == 0, "左上角标题框以 +- TANK KINGDOM 开头");
    check(frame.find("王国观测台") != std::string::npos, "右栏顶部有观测台标题");
    check(leftMap.find("##") != std::string::npos, "地图左栏画出了山体 ##");
    check(leftMap.find("~~") != std::string::npos, "地图左栏画出了河流 ~~");
    check(leftMap.find("**") != std::string::npos, "地图左栏画出了矿脉 **");
    check(leftMap.find("B ") != std::string::npos, "据点中心画出了亮青标识 B");
    check(leftMap.find("T ") != std::string::npos && leftMap.find("C ") != std::string::npos &&
              leftMap.find("S ") != std::string::npos && leftMap.find("k ") != std::string::npos,
          "地图左栏画出四物种符号 T/C/S/k");
    check(leftMap.find('@') != std::string::npos, "地图左栏画出了工作状态伐木工 @");

    // ---- 右栏内容逐项核查 ----
    const std::vector<std::pair<std::string, std::string>> required = {
        {"标题", "TANK KINGDOM"},
        {"Tick", "Tick 12345"},
        {"倍速", "倍速 10x"},
        {"运行状态", "运行中"},
        {"种子", "种子 4242"},
        {"指纹", "指纹 abc123"},
        {"库存木材", "木材 0"},
        {"目标木材", "目标 5"},
        {"木材缺口", "缺口 5"},
        {"压力数值", "木头压力 [##########] 100"},
        {"据点坐标/范围/等级", "据点 (25,25) | 范围 3x3 | 半径 1 | 等级 1"},
        {"生态 Tree", "Tree(T) 12/12"},
        {"生态 Cow", "Cow(C) 3/3"},
        {"生态 Sheep", "Sheep(S) 4/4"},
        {"生态 Chicken", "Chicken(k) 5/5"},
        {"第一层标题", "[第一层 王国 -> 群体]"},
        {"第一层缺口解释", "缺口 5 / 参考缺口 5"},
        {"第二层标题", "[第二层 群体 -> 个体]"},
        {"第二层任务", "任务 Harvest [伐木]"},
        {"第二层权重", "beta = 1.000"},
        {"第二层理由", "理由: 有木头缺口"},
        {"第三层标题", "[第三层 个体层: 2 名伐木工]"},
        {"伐木工 #1", "#1 @ Work"},
        {"伐木工 #2", "#2 @ Work"},
        {"背负数", "背负 0/1"},
        {"据点内同步标记", "[据点内-已同步]"},
        {"野外沿用旧令标记", "[野外-沿用旧令]"},
        {"手持命令", "手持命令: Harvest [伐木] beta=1.000"},
        {"主观测个体", "主观测 #1: Work 0.850"},
        {"四项标签", "四项 自身 0.000 | 群体 0.850 | 环境 0.000"},
        {"代价与总分", "代价 0.000 | 总分 0.850"},
        {"Top3 第一名", "Top3 #1 Work 0.850 [采纳]"},
        {"Top3 第二名", "Top3 #2 Idle 0.200"},
        {"Top3 第三名", "Top3 #3 Return 0.000 [不可行]"},
        {"事件消息标题", "[事件消息]"},
        {"事件消息正文", "EVENT_MSG 交货测试"},
        {"按键提示标题", "[按键提示]"},
        {"按键提示第一行", "HINT_ONE 催木材"},
        {"按键提示第二行", "HINT_TWO 停工"},
    };
    int missingRequired = 0;
    for (const auto& item : required) {
        if (frame.find(item.second) == std::string::npos) {
            ++missingRequired;
            std::printf("        右栏缺少[%s]: %s\n", item.first.c_str(), item.second.c_str());
        }
    }
    checkInt(missingRequired, 0, "右栏 39 项信息全部出现（标题/库存/生态/三层/#1#2/分数/Top3/消息/按键）");

    // 需要对齐的区域不出现 Unicode 歧义宽度字符。
    const char* banned[] = {"→", "←", "·", "β", "×", "（", "）"};
    int ambiguousFound = 0;
    for (const char* token : banned) {
        if (frame.find(token) != std::string::npos) ++ambiguousFound;
    }
    checkInt(ambiguousFound, 0, "对齐区域无 Unicode 歧义宽度字符（-> / | / beta / x / () 全 ASCII）");

    // 暂停状态也在面板上可见。
    {
        RenderState paused = state;
        paused.paused = true;
        paused.speedMultiplier = 5;
        const std::string pf = explicitFull.compose(paused);
        check(pf.find("已暂停") != std::string::npos && pf.find("倍速 5x") != std::string::npos,
              "暂停时右栏显式显示 已暂停 与当前倍速");
    }

    // ---- 取消镜头跟随：视口固定居中，不读任何居民坐标 ----
    {
        const ViewConfig smallView{20, 15};
        Renderer fixed(smallView, false, /*explicitViewport=*/true);
        fixed.resize(80, 20);
        checkInt(fixed.frameWidth(), 98, "显式 20x15 视口帧宽 = 20*2+2+56 = 98");
        checkInt(fixed.frameHeight(), 17, "显式 20x15 视口帧高 = 15+2 = 17");

        const Resident centerResident(h.map.defaultSpawn(), h.cfg.resident);
        const Resident farResident(Vec2{2, 2}, h.cfg.resident);
        RenderState nearState = state;
        nearState.residents = &centerResident;
        nearState.residentCount = 1;
        RenderState farState = state;
        farState.residents = &farResident;
        farState.residentCount = 1;

        const std::vector<std::string> nearLines = splitLines(fixed.compose(nearState));
        const std::vector<std::string> farLines = splitLines(fixed.compose(farState));
        bool shapeOk = nearLines.size() == 17 && farLines.size() == 17;
        for (const std::string& line : nearLines) {
            if (terminal::displayWidth(line) != 98) shapeOk = false;
        }
        int differingRowsOtherThanCenter = 0;
        std::string nearCell;
        std::string farCell;
        for (int y = 0; y < 15 && shapeOk; ++y) {
            const std::string& a = nearLines[static_cast<std::size_t>(y + 1)];
            const std::string& b = farLines[static_cast<std::size_t>(y + 1)];
            const std::string aLeft = a.substr(0, 42);
            const std::string bLeft = b.substr(0, 42);
            if (aLeft != bLeft) {
                // 地图中心 (25,25) 在固定取景 origin(15,17) 下是视口第 8 行第 10 列。
                if (y != 8) {
                    ++differingRowsOtherThanCenter;
                } else {
                    nearCell = aLeft.substr(1 + 10 * 2, 2);
                    farCell = bLeft.substr(1 + 10 * 2, 2);
                }
            }
        }
        check(shapeOk, "固定小视口仍输出 17 行 x 98 列等宽帧");
        checkInt(differingRowsOtherThanCenter, 0,
                 "居民从地图中心移到 (2,2)：固定视口下其余地图行完全不动（取消跟随）");
        check(nearCell == "o " && farCell == "B ",
              "中心居民被画成人形 o；远处居民不改变取景，中心格仍是据点 B");
        const std::string renderedFar = fixed.compose(farState);
        check(renderedFar.find('o') != std::string::npos, "远处居民的对象仍存在于状态中（只是不在固定视口内）");
    }

    // ---- 严格全图降级：终端太小只显示提示，列当前/所需，不偷偷裁切 ----
    {
        Renderer strict(fullView, /*useColor=*/false, /*explicitViewport=*/false);
        strict.resize(157, 51);
        const std::string hint = strict.compose(state);
        check(hint.find("终端窗口太小") != std::string::npos, "严格全图：小于 158x52 显示明确降级提示");
        check(hint.find("157") != std::string::npos && hint.find("51") != std::string::npos,
              "降级提示列出当前终端宽高 157 x 51");
        check(hint.find("158") != std::string::npos && hint.find("52") != std::string::npos,
              "降级提示列出所需最小宽高 158 x 52");
        check(hint.find("拉大") != std::string::npos && hint.find("字号") != std::string::npos,
              "降级提示建议拉大窗口或调小字号");
        check(hint.find("+- TANK KINGDOM") == std::string::npos && hint.find("##") == std::string::npos,
              "降级时不偷偷渲染被裁切的地图/面板");
        const std::vector<std::string> hintLines = splitLines(hint);
        checkInt(static_cast<long long>(hintLines.size()), strict.frameHeight(),
                 "降级提示行数 == frameHeight()");
        int badHintWidth = 0;
        for (const std::string& line : hintLines) {
            if (terminal::displayWidth(line) != strict.frameWidth()) ++badHintWidth;
        }
        checkInt(badHintWidth, 0, "降级提示每行显示宽度 == frameWidth()（等宽提示块）");

        strict.resize(158, 51);
        check(strict.compose(state).find("终端窗口太小") != std::string::npos, "高度差 1 行（158x51）仍然降级");
        strict.resize(157, 52);
        check(strict.compose(state).find("终端窗口太小") != std::string::npos, "宽度差 1 列（157x52）仍然降级");

        strict.resize(158, 52);
        const std::string restored = strict.compose(state);
        const std::vector<std::string> restoredLines = splitLines(restored);
        check(restored.find("终端窗口太小") == std::string::npos &&
                  restoredLines.size() == static_cast<std::size_t>(strict.frameHeight()),
              "终端达到 158x52 后恢复正常完整帧（无需重启）");
        checkInt(terminal::displayWidth(restoredLines.empty() ? std::string() : restoredLines[0]), 158,
                 "恢复后的首行显示宽度为 158");
    }

    // 显式小视口（--view 40x15）：按指定尺寸固定渲染，不受终端门控。
    {
        Renderer explicitSmall(ViewConfig{40, 15}, false, /*explicitViewport=*/true);
        explicitSmall.resize(60, 10);  // 终端比所需 138x17 小也不降级：显式覆盖
        const std::string smallFrame = explicitSmall.compose(state);
        const std::vector<std::string> smallLines = splitLines(smallFrame);
        check(smallFrame.find("终端窗口太小") == std::string::npos, "--view 40x15：显式视口覆盖严格门控");
        checkInt(static_cast<long long>(smallLines.size()), 17, "--view 40x15：帧高 17 行（15+2）");
        bool widthsOk = true;
        for (const std::string& line : smallLines) {
            if (terminal::displayWidth(line) != 138) widthsOk = false;
        }
        check(widthsOk, "--view 40x15：每行显示宽度 138（40*2+2+56），左右等高");
        checkInt(explicitSmall.viewWidth(), 40, "--view 显式视口宽生效");
        checkInt(explicitSmall.viewHeight(), 15, "--view 显式视口高生效");
    }
}

}  // namespace

int main(int argc, char** argv) {
    const int seedCount = argc > 1 ? std::atoi(argv[1]) : 8;
    std::printf("=== TANK KINGDOM 自检 v2 ===\n");
    testRng();
    testDecisionEngine();
    testMapGeneration(seedCount);
    testPathfinding();
    testResources();
    testKingdomAndGroup();
    testResidentUnit();
    testFullKingdomLoop();
    testRenderer();
    std::printf("\n=== 结果 ===\n");
    std::printf("检查项 %d 个，失败 %d 个\n", g_checks, g_failed);
    if (g_failed == 0) {
        std::printf("全部通过\n");
        return 0;
    }
    std::printf("有失败项 —— 上面带 FAIL 的行就是\n");
    return 1;
}
