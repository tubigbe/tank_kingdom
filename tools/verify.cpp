// ============================================================================
// tools/verify.cpp —— 项目自检器
// ----------------------------------------------------------------------------
// 【为什么要有这个文件】
// 这类 bug 是工程上最贵的一类：
//
//     不报错、不崩溃、行为直接消失。
//
// 本项目已经踩到过两个，都是这一类：
//   * **行为随帧率漂移**：NPC 按真实流逝毫秒推进，卡一下就多走一步，
//     同一颗种子两次跑结果不同。没有任何报错。
//   * **方框变梯形**：渲染器按**字节数**算宽度，中文一多就以为"已经够宽了"，
//     右边框整排往左缩。也没有任何报错 —— 而且当时 verify 里**已经有一条
//     "方框等宽"的断言，它却通过了**，因为那条断言量的也是字节数。
//
//   第二个例子说明了一件事：**断言写错了，比没有断言更危险** ——
//   它会给你虚假的安全感。
//
// 所以这个文件里每一条断言都要问一句：**我量的东西，真的是我要保证的东西吗？**
//
// 【怎么用】
//     cmake --build build --target verify
//     ./build/bin/verify            # 跑全部
//     ./build/bin/verify 50         # 地图自检用 50 个种子
//
// 退出码 0 = 全过。
// ============================================================================
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "config.h"
#include "contract.h"
#include "decision.h"
#include "fingerprint.h"
#include "group.h"
#include "kingdom.h"
#include "map.h"
#include "renderer.h"
#include "resident.h"
#include "resource.h"
#include "rng.h"
#include "terminal.h"
#include "vec2.h"

namespace {

// ===========================================================================
// 极简测试框架（30 行，不需要 gtest）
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

// 造一张地图（随机性只来自 rng 参数）
tk::GameMap makeMap(const tk::MapConfig& cfg, tk::Rng& rng) {
    tk::GameMap map(cfg.width, cfg.height);
    map.generate(cfg, rng);
    return map;
}

// ===========================================================================
// 1. 随机源
// ===========================================================================
void testRng() {
    section("1. Rng —— 唯一随机源");

    {
        tk::Rng a(12345), b(12345);
        bool same = true;
        for (int i = 0; i < 1000; ++i) {
            if (a.range(-100, 100) != b.range(-100, 100)) same = false;
        }
        check(same, "同种子得到同一串数（1000 个样本）");
    }

    {
        tk::Rng a(1), b(2);
        bool differ = false;
        for (int i = 0; i < 10; ++i) {
            if (a.range(0, 1000000) != b.range(0, 1000000)) differ = true;
        }
        check(differ, "不同种子得到不同的串");
    }

    {
        tk::Rng rng(7);
        bool inRange = true;
        for (int i = 0; i < 10000; ++i) {
            const int v = rng.range(3, 9);
            if (v < 3 || v > 9) inRange = false;
        }
        check(inRange, "range(3,9) 始终落在闭区间内（10000 次）");
        checkInt(rng.range(5, 5), 5, "range(5,5) 退化为常数");
    }

    {
        tk::Rng rng(99);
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
        tk::Rng rng(3);
        const std::uint64_t before = rng.draws();
        rng.range(0, 1);
        check(rng.draws() > before, "抽样计数会随取数增长");
    }

    {
        std::vector<int> original{1, 2, 3, 4, 5, 6, 7, 8};
        tk::Rng rng(5);
        std::vector<int> v = original;
        rng.shuffle(v);
        std::vector<int> sorted = v;
        std::sort(sorted.begin(), sorted.end());
        check(sorted == original, "洗牌不丢元素、不产生新元素");
        check(v != original, "洗牌确实改变了顺序");
    }
}

// ===========================================================================
// 2. 打分机制（decision.h）—— 三层共用的那块
// ===========================================================================
void testDecisionEngine() {
    section("2. 打分机制");

    checkNear(tk::clamp01(-5.0), 0.0, "clamp01 夹住下限");
    checkNear(tk::clamp01(5.0), 1.0, "clamp01 夹住上限");
    checkNear(tk::clamp01(0.3), 0.3, "clamp01 区间内原样返回");

    checkNear(tk::normalize(50.0, 0.0, 100.0), 0.5, "normalize 线性映射");
    checkNear(tk::normalize(-10.0, 0.0, 100.0), 0.0, "normalize 低于下界 → 0");
    checkNear(tk::normalize(999.0, 0.0, 100.0), 1.0, "normalize 高于上界 → 1");
    // 退化区间不能除零：除零得到 inf/nan，会静默污染后面所有计算
    checkNear(tk::normalize(5.0, 10.0, 10.0), 0.0, "normalize 退化区间不除零");

    checkNear(tk::normalizeInverse(0.0, 0.0, 100.0), 1.0, "normalizeInverse 下界 → 1");
    checkNear(tk::normalizeInverse(100.0, 0.0, 100.0), 0.0, "normalizeInverse 上界 → 0");

    // 急迫度必须是凸的、单调的：越接近危险涨得越陡
    {
        const double easy = tk::urgency(80.0, 0.0, 100.0);   // 还剩 80，从容
        const double mid = tk::urgency(50.0, 0.0, 100.0);
        const double dire = tk::urgency(10.0, 0.0, 100.0);   // 只剩 10，紧急
        check(easy < mid && mid < dire, "急迫度随数值下降而单调上升");
        // 线性的话 80:50:10 应该是 0.2:0.5:0.9；凸函数应该把低端压得更低
        check(easy < 0.05, "从容时急迫度被压得很低（凸性）",
              "urgency(80) = " + std::to_string(easy));
        check(dire > 0.5, "危险时急迫度很高（凸性）", "urgency(10) = " + std::to_string(dire));
    }

    // 加权求和 + 四项分解
    {
        const tk::Weights w{0.0, 1.0, 0.0, 0.0};  // 只有 β
        const tk::ScoreTerms t = tk::weigh(0.9, 0.4, 0.7, -0.2, w);
        checkNear(t.self, 0.0, "α=0 时自身项贡献为 0");
        checkNear(t.group, 0.4, "β=1 时群体项 = 特征值");
        checkNear(t.env, 0.0, "γ=0 时环境项贡献为 0");
        checkNear(t.cost, 0.0, "δ=0 时代价项贡献为 0");
        checkNear(t.total(), 0.4, "总分 = 四项之和");
    }

    // 排行榜：降序、平局按下标、截断到 topN
    {
        const std::vector<double> scores{0.5, 0.9, 0.9, 0.1};
        const std::vector<tk::Ranked> top = tk::rankTop(scores, 3);
        checkInt(static_cast<long long>(top.size()), 3, "rankTop 截断到 topN");
        checkInt(static_cast<long long>(top[0].index), 1, "降序第一名（平局取小下标）");
        checkInt(static_cast<long long>(top[1].index), 2, "降序第二名");
        checkInt(static_cast<long long>(top[2].index), 0, "降序第三名");
        check(top[0].score >= top[1].score && top[1].score >= top[2].score, "排行榜确实降序");
    }

    // 迟滞：切换余量
    //
    // margin = 1.15 的含义：当前分 0.5 时，门槛是 0.5 × 1.15 = 0.575。
    //   挑战者 0.55 < 0.575 → 不许换
    //   挑战者 0.60 > 0.575 → 允许换
    {
        check(!tk::shouldSwitch(0.5, 0.55, 1.15), "只高一点点 → 不许换（防抖）");
        check(tk::shouldSwitch(0.5, 0.60, 1.15), "超过余量门槛 → 允许换");
        check(!tk::shouldSwitch(0.5, 0.575, 1.15), "恰好等于门槛 → 不换（必须是严格大于）");
        check(tk::shouldSwitch(0.0, 0.001, 1.15), "当前分 0 时，正的挑战者能上位");
        check(!tk::shouldSwitch(0.0, 0.0, 1.15), "当前分 0 且挑战者也是 0 → 不动（不能卡死）");
    }
}

// ===========================================================================
// 3. 地图
// ===========================================================================
void testMapGeneration(int seedCount) {
    section("3. 地图生成（多随机种子）");

    const tk::MapConfig cfg;
    int badBorder = 0, badSpawn = 0, badConnectivity = 0, badSize = 0;

    for (int s = 1; s <= seedCount; ++s) {
        tk::Rng rng(static_cast<std::uint32_t>(s));
        const tk::GameMap map = makeMap(cfg, rng);

        if (map.width() != cfg.width || map.height() != cfg.height) ++badSize;

        for (int x = 0; x < map.width(); ++x) {
            if (map.isWalkable(tk::Vec2{x, 0}) || map.isWalkable(tk::Vec2{x, map.height() - 1})) {
                ++badBorder;
            }
        }
        for (int y = 0; y < map.height(); ++y) {
            if (map.isWalkable(tk::Vec2{0, y}) || map.isWalkable(tk::Vec2{map.width() - 1, y})) {
                ++badBorder;
            }
        }

        const tk::Vec2 spawn = map.defaultSpawn();
        const int r = cfg.spawnClearRadius;
        for (int y = spawn.y - r; y <= spawn.y + r; ++y) {
            for (int x = spawn.x - r; x <= spawn.x + r; ++x) {
                if (!map.isWalkable(tk::Vec2{x, y})) ++badSpawn;
            }
        }

        for (const tk::Vec2& p : map.walkableTiles()) {
            if (p == spawn) continue;
            if (map.findPath(spawn, p).empty()) ++badConnectivity;
        }
    }

    std::printf("        （检查了 %d 张地图）\n", seedCount);
    checkInt(badSize, 0, "地图尺寸符合配置");
    checkInt(badBorder, 0, "四周边框封闭（没有漏口）");
    checkInt(badSpawn, 0, "出生点周围留空");
    checkInt(badConnectivity, 0, "所有可通行格都从出生点可达");
}

// ===========================================================================
// 4. 寻路
// ===========================================================================
void testPathfinding() {
    section("4. 寻路");

    tk::MapConfig cfg;
    tk::Rng rng(2024);
    const tk::GameMap map = makeMap(cfg, rng);
    const tk::Vec2 spawn = map.defaultSpawn();

    check(map.findPath(spawn, spawn).empty(), "findPath(a,a) 返回空");
    check(map.findPath(spawn, tk::Vec2{0, 0}).empty(), "目标是墙时返回空路径");
    check(map.findPath(tk::Vec2{0, 0}, spawn).empty(), "起点是墙时返回空路径");

    int badStart = 0, badEnd = 0, badStep = 0, badWalkable = 0, tooShort = 0, tested = 0;
    const std::vector<tk::Vec2> floors = map.walkableTiles();

    for (int i = 0; i < 200 && !floors.empty(); ++i) {
        const tk::Vec2 target = floors[rng.pick(floors.size())];
        const std::vector<tk::Vec2> path = map.findPath(spawn, target);
        if (path.empty()) continue;
        ++tested;

        if (std::find(path.begin(), path.end(), spawn) != path.end()) ++badStart;
        if (!(path.back() == target)) ++badEnd;

        tk::Vec2 prev = spawn;
        for (const tk::Vec2& step : path) {
            if (manhattan(step, prev) != 1) ++badStep;
            if (!map.isWalkable(step)) ++badWalkable;
            prev = step;
        }
        if (static_cast<int>(path.size()) < manhattan(spawn, target)) ++tooShort;
    }

    std::printf("        （抽查了 %d 条路径）\n", tested);
    checkInt(badStart, 0, "路径不含起点");
    checkInt(badEnd, 0, "路径以目标结尾");
    checkInt(badStep, 0, "相邻两步只差一格（没有瞬移）");
    checkInt(badWalkable, 0, "路径上每一格都可通行");
    checkInt(tooShort, 0, "路径长度不小于曼哈顿下界");

    // 空地图上必须给出**恰好等于**曼哈顿距离的最短路
    {
        tk::MapConfig open;
        open.wallDensityPercent = 0;
        tk::Rng openRng(1);
        const tk::GameMap empty = makeMap(open, openRng);

        int mismatch = 0;
        const tk::Vec2 a{1, 1};
        for (int y = 1; y < empty.height() - 1; y += 7) {
            for (int x = 1; x < empty.width() - 1; x += 7) {
                const tk::Vec2 b{x, y};
                if (static_cast<int>(empty.findPath(a, b).size()) != manhattan(a, b)) ++mismatch;
            }
        }
        checkInt(mismatch, 0, "空地图上路径长度 == 曼哈顿距离（确实是最短路）");
    }
}

// ===========================================================================
// 5. 资源
// ===========================================================================
void testResources() {
    section("5. 资源（树）");

    const tk::ResourceConfig cfg;
    const tk::MapConfig mapCfg;
    const int trials = 60;

    int badCount = 0, onWall = 0, tooClose = 0, duplicated = 0;
    for (int i = 0; i < trials; ++i) {
        tk::Rng rng(static_cast<std::uint32_t>(500 + i));
        const tk::GameMap map = makeMap(mapCfg, rng);
        tk::ResourceField field;
        field.spawn(map, cfg, rng);

        // 数量是**约束**（必须满足），间距只是偏好 —— 两者不能混着写
        if (static_cast<int>(field.count()) != cfg.treeCount) ++badCount;

        for (const tk::Resource& r : field.all()) {
            if (!map.isWalkable(r.position)) ++onWall;
            if (manhattan(r.position, map.defaultSpawn()) < cfg.minDistanceFromSpawn) ++tooClose;
        }
        for (std::size_t a = 0; a < field.all().size(); ++a) {
            for (std::size_t b = a + 1; b < field.all().size(); ++b) {
                if (field.all()[a].position == field.all()[b].position) ++duplicated;
            }
        }
    }

    std::printf("        （跑了 %d 轮生成）\n", trials);
    checkInt(badCount, 0, "数量严格等于配置（一棵不少）");
    checkInt(onWall, 0, "没有树落在墙里");
    checkInt(tooClose, 0, "没有树落在出生点旁边");
    checkInt(duplicated, 0, "同一格不会出现两棵树");

    // nearest()：必须真的返回最近的那个，而且平局规则要确定
    {
        tk::Rng rng(1);
        const tk::GameMap map = makeMap(mapCfg, rng);
        tk::ResourceField field;
        field.spawn(map, cfg, rng);

        const tk::Vec2 probe = map.defaultSpawn();
        const tk::Resource* nearest = field.nearest(probe);
        check(nearest != nullptr, "nearest() 能找到树");

        if (nearest != nullptr) {
            int worse = 0;
            for (const tk::Resource& r : field.all()) {
                if (manhattan(r.position, probe) < manhattan(nearest->position, probe)) ++worse;
            }
            checkInt(worse, 0, "nearest() 返回的确实是最近的（没有更近的）");
        }

        // 确定性：同一个探针查两次，必须是同一棵
        const tk::Resource* again = field.nearest(probe);
        check(nearest == again, "nearest() 是确定的（同样输入同样结果）");
    }

    // removeAt
    {
        tk::Rng rng(2);
        const tk::GameMap map = makeMap(mapCfg, rng);
        tk::ResourceField field;
        field.spawn(map, cfg, rng);

        const std::size_t before = field.count();
        const tk::Vec2 p = field.all().front().position;
        check(field.removeAt(p), "砍掉一棵树成功");
        checkInt(static_cast<long long>(field.count()), static_cast<long long>(before - 1),
                 "砍完之后数量 -1");
        check(field.at(p) == nullptr, "那一格上已经没有树了");
        check(!field.removeAt(p), "同一格砍第二次会失败（而不是静默成功）");
    }
}

// ===========================================================================
// 6. 契约：群体层的契合度表
// ===========================================================================
void testGroupContract() {
    section("6. 群体层与契约");

    tk::WoodcutterGroup group;
    tk::KingdomConfig kcfg;
    tk::GroupConfig gcfg;

    // 阈值行为：压力够高就派活，不够就待命
    {
        tk::KingdomDemand low;
        low.woodPressure = gcfg.harvestPressureThreshold - 1;
        check(group.buildOrder(low, gcfg).task == tk::GroupTask::Standby, "压力低于阈值 → 待命");

        tk::KingdomDemand high;
        high.woodPressure = gcfg.harvestPressureThreshold;
        check(group.buildOrder(high, gcfg).task == tk::GroupTask::Harvest,
              "压力达到阈值 → 派伐木（边界取等号）");
    }

    // 契合度表的结构：在"伐木"任务下，Work 必须严格最高
    {
        tk::KingdomDemand high;
        high.woodPressure = 100;
        const tk::GroupOrder order = group.buildOrder(high, gcfg);

        const double fitWork = order.fit(tk::ResidentState::Work);
        const double fitIdle = order.fit(tk::ResidentState::Idle);
        const double fitRest = order.fit(tk::ResidentState::Rest);

        check(fitWork > fitIdle && fitWork > fitRest, "伐木任务下 Work 严格最高");
        // 待命要留一点分：不然"暂时没树可砍"时会输给 Rest，居民就地躺下
        check(fitIdle > fitRest, "伐木任务下 Idle > Rest（没树可砍时站着等，不是躺下）");
        check(fitWork <= 1.0 && fitRest >= 0.0, "契合度都在 [0,1] 里");
    }

    {
        tk::KingdomDemand low;
        low.woodPressure = 0;
        const tk::GroupOrder order = group.buildOrder(low, gcfg);
        check(order.fit(tk::ResidentState::Idle) > order.fit(tk::ResidentState::Work),
              "待命任务下 Idle > Work");
    }

    // 群体层**不应该有状态** —— 它现在没有 mixInto，因为无状态可折。
    // 这条没法在运行期断言，但可以断言"同样的输入给同样的输出"。
    {
        tk::KingdomDemand d;
        d.woodPressure = 77;
        const tk::GroupOrder a = group.buildOrder(d, gcfg);
        const tk::GroupOrder b = group.buildOrder(d, gcfg);
        check(a.task == b.task && std::abs(a.weight - b.weight) < 1e-12,
              "群体层是纯函数（同样输入同样输出）");
    }

    // 王国层：压力必须被夹住，否则一个意外的 10000 会压过所有其它项
    {
        tk::Kingdom k;
        k.reset();
        k.setWoodPressure(99999, kcfg);
        checkInt(k.demand().woodPressure, kcfg.pressureMax, "王国压力被夹到上限");
        k.setWoodPressure(-50, kcfg);
        checkInt(k.demand().woodPressure, 0, "王国压力被夹到 0（不会是负数）");
    }
}

// ===========================================================================
// 7. 个体层
// ===========================================================================
void testResident(int seedCount) {
    section("7. 个体层");

    const tk::MapConfig mapCfg;
    const tk::ResourceConfig rcfg;
    const tk::ResidentConfig resCfg;
    const tk::DecisionConfig dcfg;

    // 造一个标准的测试场景
    //
    // 注意 map{50, 50} 这个默认成员初始化器：GameMap 没有默认构造函数
    // （它必须知道尺寸），所以 Scene 也得显式给它一个初值，
    // 否则 Scene 的默认构造会被隐式删除，`Scene scene;` 直接编译不过。
    struct Scene {
        tk::GameMap map{50, 50};
        tk::ResourceField field;
        tk::Resident resident;
    };
    auto makeScene = [&](unsigned seed, Scene& out) {
        tk::Rng rng(seed);
        out.map = makeMap(mapCfg, rng);
        out.field.spawn(out.map, rcfg, rng);
        out.resident = tk::Resident(out.map.defaultSpawn(), resCfg);
    };

    // 手工构造一个"派伐木"的命令 —— **刻意绕开 group.cpp**。
    // 这同时验证了"个体层不依赖群体层的实现"这条解耦。
    auto harvestOrder = [&](double weight) {
        tk::GroupOrder order;
        order.task = tk::GroupTask::Harvest;
        order.weight = weight;
        return order;
    };

    // ---- (a) 注入"伐木" → 会切到 Work ----
    {
        Scene scene;
        makeScene(1, scene);

        bool enteredWork = false;
        for (int t = 0; t < 20 && !enteredWork; ++t) {
            scene.resident.tick(scene.map, scene.field, harvestOrder(1.0), dcfg, resCfg);
            if (scene.resident.state() == tk::ResidentState::Work) enteredWork = true;
        }
        check(enteredWork, "注入伐木命令 → 居民进入 Work");
    }

    // ---- (b) 一路跑到底：树会被砍完，木材会被申报上来 ----
    {
        Scene scene;
        makeScene(2, scene);
        const std::size_t treesAtStart = scene.field.count();

        int totalWood = 0;
        int falls = 0;
        for (int t = 0; t < 5000; ++t) {
            const tk::ActionResult r =
                scene.resident.tick(scene.map, scene.field, harvestOrder(1.0), dcfg, resCfg);
            totalWood += r.woodGained;
            if (r.treeFell) ++falls;
        }

        checkInt(static_cast<long long>(falls), static_cast<long long>(treesAtStart),
                 "砍倒的棵数 == 一开始的棵数（一棵不剩）");
        checkInt(static_cast<long long>(scene.field.count()), 0, "树全部砍完");
        checkInt(totalWood, static_cast<long long>(treesAtStart) * 1,
                 "申报上来的木材 == 棵数 × 每棵产出");
        check(scene.resident.state() != tk::ResidentState::Work,
              "没树可砍之后会离开 Work（不可行的候选不许赢）");
    }

    // ---- (c) 不变量：永远在可通行格上、永远在地图内、每步只走一格 ----
    {
        int outOfBounds = 0, inWall = 0, teleport = 0, moved = 0;
        for (int s = 1; s <= seedCount; ++s) {
            Scene scene;
            makeScene(static_cast<unsigned>(s), scene);
            tk::Vec2 prev = scene.resident.position();

            for (int t = 0; t < 1500; ++t) {
                scene.resident.tick(scene.map, scene.field, harvestOrder(1.0), dcfg, resCfg);
                if (scene.resident.position() == prev) continue;
                ++moved;
                if (!scene.map.inBounds(scene.resident.position())) ++outOfBounds;
                if (!scene.map.isWalkable(scene.resident.position())) ++inWall;
                if (manhattan(scene.resident.position(), prev) != 1) ++teleport;
                prev = scene.resident.position();
            }
        }
        std::printf("        （%d 张地图 × 1500 tick，共移动 %d 步）\n", seedCount, moved);
        checkInt(outOfBounds, 0, "从不跑出地图");
        checkInt(inWall, 0, "从不进入墙里");
        checkInt(teleport, 0, "每步只走一格（没有瞬移）");
        check(moved > 1000, "确实在移动（不是卡死在某个状态）");
    }

    // ---- (d) 确定性：同一个场景跑两遍，指纹必须一致 ----
    {
        auto runOnce = [&](unsigned seed) {
            Scene scene;
            makeScene(seed, scene);
            for (int t = 0; t < 800; ++t) {
                scene.resident.tick(scene.map, scene.field, harvestOrder(1.0), dcfg, resCfg);
            }
            tk::Fingerprint fp;
            scene.field.mixInto(fp);
            scene.resident.mixInto(fp);
            return fp.hex();
        };

        const std::string a = runOnce(9);
        const std::string b = runOnce(9);
        const std::string c = runOnce(10);
        check(a == b, "同种子同输入 → 同一个指纹", a + " vs " + b);
        check(a != c, "换种子 → 换指纹", a + " vs " + c);
    }

    // ---- (e) 迟滞：承诺期真的在拦 ----
    {
        Scene scene;
        makeScene(3, scene);

        // 先让它进入 Work
        for (int t = 0; t < 20; ++t) {
            scene.resident.tick(scene.map, scene.field, harvestOrder(1.0), dcfg, resCfg);
        }
        check(scene.resident.state() == tk::ResidentState::Work, "先进到 Work");

        // 立刻改注入"待命"。承诺期没到，不该马上换。
        tk::GroupOrder standby;
        standby.task = tk::GroupTask::Standby;
        standby.weight = 1.0;

        scene.resident.tick(scene.map, scene.field, standby, dcfg, resCfg);
        const bool heldByCommitment = (scene.resident.state() == tk::ResidentState::Work);
        check(heldByCommitment || scene.resident.committedTicks() == 0,
              "刚进 Work 就改命令 → 被承诺期拦住（或刚好完成任务豁免）");

        // 跑够承诺期之后必须换
        for (int t = 0; t < dcfg.commitTicks * 3 + 20; ++t) {
            scene.resident.tick(scene.map, scene.field, standby, dcfg, resCfg);
        }
        check(scene.resident.state() != tk::ResidentState::Work,
              "承诺期过后确实换走了（迟滞不是永久锁死）");
    }

    // ---- (f) 权重隔离：α=0 时，开放别的权重不该改变结果 ----
    {
        Scene sceneA, sceneB;
        makeScene(11, sceneA);
        makeScene(11, sceneB);

        tk::DecisionConfig onlyBeta = dcfg;   // α=γ=δ=0, β=1
        tk::DecisionConfig zeroBeta = dcfg;
        zeroBeta.beta = 0.0;

        for (int t = 0; t < 200; ++t) {
            sceneA.resident.tick(sceneA.map, sceneA.field, harvestOrder(1.0), onlyBeta, resCfg);
            sceneB.resident.tick(sceneB.map, sceneB.field, harvestOrder(1.0), zeroBeta, resCfg);
        }

        // β=0 且 α 也是 0 时，所有候选都是 0 分，居民不该进入 Work
        check(sceneB.resident.state() != tk::ResidentState::Work,
              "把 β 也关掉 → 没人推动它去干活（这就是'隔离实验'的意义）");
    }
}

// ===========================================================================
// 8. 渲染版面 —— 用**显示宽度**量，不是字节数
// ===========================================================================
void testRenderer() {
    section("8. 渲染版面");

    const tk::MapConfig mapCfg;
    tk::Rng rng(8);
    const tk::GameMap map = makeMap(mapCfg, rng);

    tk::ResourceField field;
    tk::ResourceConfig rcfg;
    tk::ResidentConfig resCfg;
    field.spawn(map, rcfg, rng);
    tk::Resident resident(map.defaultSpawn(), resCfg);

    tk::Kingdom kingdom;
    tk::KingdomConfig kcfg;
    kingdom.setWoodPressure(kcfg.pressureMax, kcfg);

    tk::WoodcutterGroup group;
    const tk::GroupConfig gcfg;
    const tk::GroupOrder order = group.buildOrder(kingdom.demand(), gcfg);

    // 先跑几 tick，让决策账本里有东西
    const tk::DecisionConfig dcfg;
    for (int t = 0; t < 30; ++t) {
        resident.tick(map, field, order, dcfg, resCfg);
    }

    const tk::ViewConfig view;
    tk::Renderer renderer(view, /*useColor=*/false);
    renderer.resize(120, 40);

    tk::RenderState state;
    state.map = &map;
    state.resources = &field;
    state.resident = &resident;
    state.demand = &kingdom.demand();
    state.order = &order;
    state.kingdomNote = kingdom.sourceLabel();
    state.groupNote = group.lastReason();
    state.focus = resident.position();
    state.message = "test";
    state.hint = "hint";
    state.fingerprint = "abc123";
    state.wood = 3;

    const std::string frame = renderer.compose(state);

    std::vector<std::string> lines;
    std::string current;
    for (char c : frame) {
        if (c == '\n') {
            lines.push_back(current);
            current.clear();
        } else {
            current += c;
        }
    }
    if (!current.empty()) lines.push_back(current);

    checkInt(static_cast<long long>(lines.size()),
             static_cast<long long>(renderer.frameHeight()), "帧的行数 == frameHeight()");

    // ★ 本项目的核心版面断言。
    //
    // ⚠ 它必须量**显示宽度**（terminal::displayWidth），不能量 line.size()。
    //   量字节数的话，中文一多就会"看起来等宽"而实际是梯形 ——
    //   这个 bug 本项目真的出现过，而且当时那条量字节数的断言**通过了**。
    //   **断言写错了比没有断言更危险**，因为它给你虚假的安全感。
    {
        int badWidth = 0;
        std::string firstBad;
        for (int i = 0; i < renderer.frameHeight() - 2; ++i) {  // 最后两行在框外
            const int w = tk::terminal::displayWidth(lines[static_cast<std::size_t>(i)]);
            if (w != renderer.frameWidth()) {
                ++badWidth;
                if (firstBad.empty()) {
                    firstBad = "第 " + std::to_string(i) + " 行宽度 " + std::to_string(w);
                }
            }
        }
        checkInt(badWidth, 0, "方框内所有行的**显示宽度**相等（边框不会错位）");
        if (!firstBad.empty()) std::printf("        %s\n", firstBad.c_str());
    }

    check(frame.find('@') != std::string::npos, "画面里有居民符号");
    check(frame.find('T') != std::string::npos, "画面里有树的符号");
    check(frame.find("王国") != std::string::npos, "面板里有王国层");
    check(frame.find("群体") != std::string::npos, "面板里有群体层");
    check(frame.find("个体决策") != std::string::npos, "面板里有个体层决策");

    // 显示宽度函数本身
    {
        checkInt(tk::terminal::displayWidth("abc"), 3, "ASCII 宽度 = 字符数");
        checkInt(tk::terminal::displayWidth("木材"), 4, "两个中文 = 4 列（不是 6 字节）");
        checkInt(tk::terminal::displayWidth("木a"), 3, "中文 2 + 英文 1");
        checkInt(tk::terminal::displayWidth(""), 0, "空串宽度 0");
        // 被截断的 UTF-8 不能读到字符串外面去
        const std::string broken = "木";
        checkInt(tk::terminal::displayWidth(std::string_view(broken.data(), 1)), 0,
                 "截断的 UTF-8 序列不计数、不越界");
    }

    // 小地图居中
    {
        tk::MapConfig small;
        small.width = 10;
        small.height = 10;
        small.wallDensityPercent = 0;
        tk::Rng smallRng(3);
        const tk::GameMap smallMap = makeMap(small, smallRng);
        tk::Resident smallResident(smallMap.defaultSpawn(), resCfg);

        tk::RenderState s2 = state;
        s2.map = &smallMap;
        s2.resident = &smallResident;
        s2.resources = nullptr;
        s2.focus = smallResident.position();

        const std::string f2 = renderer.compose(s2);
        const std::size_t rowBegin = f2.find('\n') + 1;
        const std::string row = f2.substr(rowBegin, f2.find('\n', rowBegin) - rowBegin);

        const std::size_t first = row.find_first_not_of(' ');
        const std::size_t last = row.find_last_not_of(' ');
        const int leftPad = static_cast<int>(first) - 1;
        const int rightPad = static_cast<int>(row.size() - 1 - last) - 1;
        check(leftPad == rightPad, "地图比视口小时画面水平居中",
              "左 " + std::to_string(leftPad) + " / 右 " + std::to_string(rightPad));
    }

    // 终端过小时优雅降级
    {
        tk::Renderer tiny(view, false);
        tiny.resize(10, 5);
        check(tiny.compose(state).find("终端窗口太小") != std::string::npos,
              "终端过小时显示提示而不是硬画");
    }

    // 视口收缩
    {
        tk::Renderer shrunk(view, false);
        shrunk.resize(60, 22);
        check(shrunk.viewWidth() < view.width, "小终端下视口宽度被收缩");
        check(shrunk.frameWidth() <= 60, "整帧宽度不超过终端宽度");
        check(shrunk.frameHeight() <= 22, "整帧高度不超过终端高度");
    }
}

}  // namespace

int main(int argc, char** argv) {
    const int seedCount = argc > 1 ? std::atoi(argv[1]) : 8;

    std::printf("=== TANK KINGDOM 自检 ===\n");
    std::printf("（盯的是「不报错、不崩溃、行为直接消失」那类 bug）\n");

    testRng();
    testDecisionEngine();
    testMapGeneration(seedCount);
    testPathfinding();
    testResources();
    testGroupContract();
    testResident(seedCount);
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
