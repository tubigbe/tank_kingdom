// ============================================================================
// tools/verify.cpp —— 项目自检器
// ----------------------------------------------------------------------------
// 【为什么要有这个文件】
// 这类 bug 是工程上最贵的一类：
//
//     不报错、不崩溃、行为直接消失。
//
// 举两个真实的例子（都来自同一条产品线的另一个项目）：
//   * 某个查表用了错误的键（'PLAIN' vs '1'），查出来是 undefined，
//     includes(undefined) 恒为 false —— 于是「建造候选永远返回空」，
//     王国从头到尾只会发呆，没有任何报错。
//   * 某个参数被放在了错误的层级下（P.food.starveDays vs P.pop.starveDays），
//     读出来是 undefined，`starving % undefined` 得到 NaN，
//     判断恒假 —— 于是「饿死」这条分支一次都没触发过，而人口一直在闹粮荒。
//
// 共同点：**它们都不违反任何编译规则，也不触发任何运行时错误。**
// 唯一能抓住它们的办法，是把「我以为成立的性质」写成可执行的断言。
// 这个文件就是那些断言。
//
// 【怎么用】
//     cmake --build build --target verify
//     ./build/bin/verify            # 跑全部
//     ./build/bin/verify 50         # 地图自检用 50 个种子
//
// 退出码 0 = 全过，非 0 = 有断言失败（可以直接接进冒烟脚本）。
//
// 【本文件同时是一个 C++ 练习】
// 它示范了一个只有 30 行的极简测试框架长什么样。
// 不需要 gtest、不需要任何额外依赖 —— 断言 + 计数 + 退出码就够了。
// ============================================================================
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "config.h"
#include "fingerprint.h"
#include "item.h"
#include "map.h"
#include "npc.h"
#include "player.h"
#include "renderer.h"
#include "rng.h"
#include "vec2.h"

namespace {

// ===========================================================================
// 极简测试框架
// ===========================================================================
int g_checks = 0;
int g_failed = 0;

void section(const char* name) { std::printf("\n[%s]\n", name); }

// 基本断言
void check(bool ok, const char* what, const std::string& detail = std::string()) {
    ++g_checks;
    if (ok) {
        std::printf("  ok    %s\n", what);
    } else {
        ++g_failed;
        std::printf("  FAIL  %s%s%s\n", what, detail.empty() ? "" : "  -- ", detail.c_str());
    }
}

// 数值比较（失败时把两个值都打出来，省得再跑一遍去查）
void checkInt(long long got, long long want, const char* what) {
    ++g_checks;
    if (got == want) {
        std::printf("  ok    %s (= %lld)\n", what, got);
    } else {
        ++g_failed;
        std::printf("  FAIL  %s: got %lld, want %lld\n", what, got, want);
    }
}

// 构造一张地图的便捷函数。
// 注意：随机性只来自 rng 参数，「种子」是调用方构造 rng 时给的。
tk::GameMap makeMap(const tk::MapConfig& cfg, tk::Rng& rng) {
    tk::GameMap map(cfg.width, cfg.height);
    map.generate(cfg, rng);
    return map;
}

// ===========================================================================
// 1. 随机源
// ===========================================================================
void testRng() {
    section("1. Rng —— 唯一种子源");

    // 同一个种子必须得到同一串数。这是整个可复现性的地基，
    // 如果这条不成立，后面所有「同种子同结果」的验证都没有意义。
    {
        tk::Rng a(12345);
        tk::Rng b(12345);
        bool same = true;
        for (int i = 0; i < 1000; ++i) {
            if (a.range(-100, 100) != b.range(-100, 100)) same = false;
        }
        check(same, "同种子得到同一串数（1000 个样本）");
    }

    // 不同种子应该得到不同的串（只查前 10 个，避免概率性误报）
    {
        tk::Rng a(1);
        tk::Rng b(2);
        bool differ = false;
        for (int i = 0; i < 10; ++i) {
            if (a.range(0, 1000000) != b.range(0, 1000000)) differ = true;
        }
        check(differ, "不同种子得到不同的串");
    }

    // 闭区间边界：结果必须始终落在 [lo, hi] 里
    {
        tk::Rng rng(7);
        bool inRange = true;
        for (int i = 0; i < 10000; ++i) {
            const int v = rng.range(3, 9);
            if (v < 3 || v > 9) inRange = false;
        }
        check(inRange, "range(3,9) 的结果始终落在闭区间内（10000 次）");
        checkInt(rng.range(5, 5), 5, "range(5,5) 退化为常数");
    }

    // 均匀性粗查：1..6 各出现次数应该都在期望值附近。
    // 这不是严格的统计检验，只用来抓「明显偏了」的实现错误
    // （比如忘了消取模偏差，导致靠前的几个值偏多）。
    {
        tk::Rng rng(99);
        int counts[7] = {0};
        const int total = 60000;
        for (int i = 0; i < total; ++i) ++counts[rng.range(1, 6)];

        const int expected = total / 6;
        int worst = 0;
        for (int face = 1; face <= 6; ++face) {
            worst = std::max(worst, std::abs(counts[face] - expected));
        }
        // 6 万次、期望 1 万次，偏差超过 5%（500 次）就说明不是均匀的
        check(worst < expected / 20, "骰子 1..6 的分布大致均匀",
              "最大偏差 " + std::to_string(worst) + "/" + std::to_string(expected));
    }

    // 抽样计数必须增长（指纹靠它抓「某处多抽/少抽了一次」）
    {
        tk::Rng rng(3);
        const std::uint64_t before = rng.draws();
        rng.range(0, 1);  // 可能触发拒绝采样，所以只断言「至少抽了一次」
        check(rng.draws() > before, "抽样计数会随取数增长");
    }

    // 洗牌：元素集合不变、且确实被打乱过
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
// 2. 状态指纹
// ===========================================================================
void testFingerprint() {
    section("2. Fingerprint —— 滚动状态指纹");

    // 同输入同输出
    {
        tk::Fingerprint a;
        tk::Fingerprint b;
        for (int i = 0; i < 100; ++i) {
            a.mix(i);
            b.mix(i);
        }
        check(a.value() == b.value(), "同样的输入序列得到同样的指纹");
    }

    // 顺序敏感：这是「逐字节混合」而不是「简单异或」的理由。
    // 如果实现写成 hash ^= value，{1,2} 和 {2,1} 就会撞。
    {
        tk::Fingerprint a;
        a.mix(1);
        a.mix(2);
        tk::Fingerprint b;
        b.mix(2);
        b.mix(1);
        check(a.value() != b.value(), "顺序不同 → 指纹不同");
    }

    // 单个 bit 的变化必须扩散出去
    {
        tk::Fingerprint a;
        a.mix(0);
        tk::Fingerprint b;
        b.mix(1);
        check(a.value() != b.value(), "差 1 的两个值 → 指纹不同");
    }

    // 负数不能和它的绝对值撞（这就是 mix(int) 要先过一遍 int64 的原因）
    {
        tk::Fingerprint a;
        a.mix(-1);
        tk::Fingerprint b;
        b.mix(1);
        check(a.value() != b.value(), "混入 -1 与混入 1 结果不同");
    }

    // hex() 的长度与字符集
    {
        tk::Fingerprint fp;
        fp.mix(0xDEADBEEFull);
        const std::string hex = fp.hex();
        checkInt(static_cast<long long>(hex.size()), 16, "hex() 输出 16 个字符");
        const bool allHex = std::all_of(hex.begin(), hex.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
        check(allHex, "hex() 只含小写十六进制字符", hex);
    }
}

// ===========================================================================
// 3. 地图生成
// ===========================================================================
void testMapGeneration(int seedCount) {
    section("3. 地图生成（多随机种子）");

    const tk::MapConfig cfg;  // 用默认配置
    int badSize = 0;
    int badBorder = 0;
    int badSpawn = 0;
    int badConnectivity = 0;

    for (int s = 1; s <= seedCount; ++s) {
        tk::Rng rng(static_cast<std::uint32_t>(s));
        const tk::GameMap map = makeMap(cfg, rng);

        if (map.width() != cfg.width || map.height() != cfg.height) ++badSize;

        // (a) 四周必须全是墙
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

        // (b) 出生点周围必须是空的。
        //     这条如果破了，最坏情况是出生点本身是墙 —— 那 pruneUnreachable
        //     会把整张图判成不可达从而全部填成墙，得到一张死图。
        const tk::Vec2 spawn = map.defaultSpawn();
        const int radius = cfg.spawnClearRadius;
        for (int y = spawn.y - radius; y <= spawn.y + radius; ++y) {
            for (int x = spawn.x - radius; x <= spawn.x + radius; ++x) {
                if (!map.isWalkable(tk::Vec2{x, y})) ++badSpawn;
            }
        }

        // (c) 连通性：每一个可通行格都必须从出生点走得到。
        //     这是本模块对下游最重要的承诺（物品不会刷在孤岛上）。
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

    // 墙密度要落在合理范围。太低说明撒墙没生效，太高说明夹取失效 ——
    // 两种都是「静默失效」的典型样子（不报错，但地图完全不是你要的）。
    {
        tk::Rng rng(1);
        const tk::GameMap map = makeMap(cfg, rng);
        int walls = 0;
        for (int y = 0; y < map.height(); ++y) {
            for (int x = 0; x < map.width(); ++x) {
                if (map.at(tk::Vec2{x, y}) == tk::Tile::Wall) ++walls;
            }
        }
        const double percent = 100.0 * walls / (map.width() * map.height());
        std::printf("        （种子 1 实测墙占比 %.1f%%）\n", percent);
        check(percent > 5.0 && percent < 45.0, "墙占比落在合理区间 5%~45%");
    }
}

// ===========================================================================
// 4. 寻路与视线
// ===========================================================================
void testPathfinding() {
    section("4. 寻路与视线");

    tk::MapConfig cfg;
    cfg.wallDensityPercent = 14;
    tk::Rng rng(2024);
    const tk::GameMap map = makeMap(cfg, rng);
    const tk::Vec2 spawn = map.defaultSpawn();

    // (a) 起点 = 终点 → 空路径（而不是「长度 0 的路径」或「含起点的一格路径」）
    check(map.findPath(spawn, spawn).empty(), "findPath(a,a) 返回空");

    // (b) 目标/起点不可通行 → 空路径
    check(map.findPath(spawn, tk::Vec2{0, 0}).empty(), "目标是墙时返回空路径");
    check(map.findPath(tk::Vec2{0, 0}, spawn).empty(), "起点是墙时返回空路径");

    // (c) 抽查 200 条路径，逐条检查「合法性三连」
    int badStart = 0;
    int badEnd = 0;
    int badStep = 0;
    int badWalkable = 0;
    int tooShort = 0;
    int tested = 0;

    const std::vector<tk::Vec2> floors = map.walkableTiles();
    for (int i = 0; i < 200 && !floors.empty(); ++i) {
        const tk::Vec2 target = floors[rng.pick(floors.size())];
        const std::vector<tk::Vec2> path = map.findPath(spawn, target);
        if (path.empty()) continue;  // 理论上不该发生（已保证连通）
        ++tested;

        // 路径不含起点 —— 这是接口约定，写错的话调用方会多走一步回到原地
        if (std::find(path.begin(), path.end(), spawn) != path.end()) ++badStart;
        // 含终点
        if (!(path.back() == target)) ++badEnd;

        // 每一步必须与上一步四方向相邻，且落在可通行格上
        tk::Vec2 prev = spawn;
        for (const tk::Vec2& step : path) {
            if (manhattan(step, prev) != 1) ++badStep;
            if (!map.isWalkable(step)) ++badWalkable;
            prev = step;
        }

        // 曼哈顿距离是理论下界：没有哪条四方向路径能比它更短
        if (static_cast<int>(path.size()) < manhattan(spawn, target)) ++tooShort;
    }

    std::printf("        （抽查了 %d 条路径）\n", tested);
    checkInt(badStart, 0, "路径不含起点");
    checkInt(badEnd, 0, "路径以目标结尾");
    checkInt(badStep, 0, "相邻两步只差一格（没有瞬移）");
    checkInt(badWalkable, 0, "路径上每一格都可通行");
    checkInt(tooShort, 0, "路径长度不小于曼哈顿下界");

    // (d) 无墙地图上，BFS 必须给出**恰好等于**曼哈顿距离的最短路。
    //     这是唯一能验证「确实是最短路」而不只是「一条路」的构造。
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
                const std::size_t len = empty.findPath(a, b).size();
                if (static_cast<int>(len) != manhattan(a, b)) ++mismatch;
            }
        }
        checkInt(mismatch, 0, "空地图上路径长度 == 曼哈顿距离（确实是最短路）");
    }

    // (e) 无向性：a→b 与 b→a 的**长度**必须相同（四方向网格是无向图）
    {
        int mismatch = 0;
        for (int i = 0; i < 100 && !floors.empty(); ++i) {
            const tk::Vec2 a = floors[rng.pick(floors.size())];
            const tk::Vec2 b = floors[rng.pick(floors.size())];
            if (map.findPath(a, b).size() != map.findPath(b, a).size()) ++mismatch;
        }
        checkInt(mismatch, 0, "a→b 与 b→a 的路径长度相同");
    }

    // (f) 视线
    {
        check(map.hasLineOfSight(spawn, spawn), "到自身的视线成立");

        // 找一个「可通行格 → 墙格」的用例。终点是墙时 Bresenham 会走到终点
        // 并判定它是墙，所以必须返回 false。
        bool foundWall = false;
        for (const tk::Vec2& p : floors) {
            const tk::Vec2 probe{p.x + 20, p.y};  // 拉远一点，提高中间有墙的概率
            if (!map.inBounds(probe)) continue;
            if (map.at(probe) != tk::Tile::Wall) continue;
            foundWall = true;
            check(!map.hasLineOfSight(p, probe), "终点是墙时视线不成立");
            break;
        }
        if (!foundWall) std::printf("        （没构造出合适的挡墙用例，跳过）\n");
    }
}

// ===========================================================================
// 5. 物品生成
// ===========================================================================
void testItemSpawning() {
    section("5. 物品生成");

    const tk::ItemConfig cfg;
    const tk::MapConfig mapCfg;
    const int trials = 200;

    int badCount = 0;
    int onWall = 0;
    int tooClose = 0;
    int duplicated = 0;
    int onOccupied = 0;

    for (int i = 0; i < trials; ++i) {
        // 每一轮换一张地图，尽量覆盖各种地形
        tk::Rng rng(static_cast<std::uint32_t>(1000 + i));
        const tk::GameMap map = makeMap(mapCfg, rng);
        const tk::Vec2 spawn = map.defaultSpawn();

        const int wanted = rng.range(cfg.minCount, cfg.maxCount);

        tk::ItemSpawnRequest req;
        req.count = wanted;
        req.avoid = spawn;
        req.minDistanceFromAvoid = cfg.minDistanceFromPlayer;
        req.occupied = {tk::Vec2{spawn.x + 1, spawn.y}};  // 假装这里站着 NPC

        const std::vector<tk::Item> items = tk::spawnItems(map, req, cfg, rng);

        // 数量：这是游戏规则（「随机 2~3 个」），必须严格满足。
        // 间距只是偏好，数量是约束 —— 两者不能混在一起写。
        if (static_cast<int>(items.size()) != wanted) ++badCount;

        for (std::size_t k = 0; k < items.size(); ++k) {
            if (!map.isWalkable(items[k].position)) ++onWall;
            if (manhattan(items[k].position, spawn) < cfg.minDistanceFromPlayer) ++tooClose;
            if (items[k].position == req.occupied[0]) ++onOccupied;

            for (std::size_t j = k + 1; j < items.size(); ++j) {
                if (items[k].position == items[j].position) ++duplicated;
            }
        }
    }

    std::printf("        （跑了 %d 轮随机生成）\n", trials);
    checkInt(badCount, 0, "物品数量严格等于请求数量");
    checkInt(onWall, 0, "没有物品落在墙里");
    checkInt(tooClose, 0, "没有物品落在出生点附近");
    checkInt(onOccupied, 0, "没有物品落在被占用的格子上");
    checkInt(duplicated, 0, "同一格不会出现两个物品");

    // 物品表本身的自检。
    // 表驱动的代码只有一个脆弱点：枚举加了、表忘了加 —— 那会静默串味。
    // 这里用「权重总和」当哨兵：加一项就容易忘了配权重。
    {
        const int enumCount = 3;  // ItemType 的个数
        int weightSum = 0;
        bool allUsable = true;
        for (int i = 0; i < enumCount; ++i) {
            const tk::ItemInfo& info = tk::itemInfo(static_cast<tk::ItemType>(i));
            weightSum += info.weight;
            if (info.glyph == '\0' || info.name == nullptr) allUsable = false;
        }
        check(allUsable, "物品表每一项都有名字和符号");
        checkInt(weightSum, 100, "物品权重总和为 100（加物品后记得同步这里）");
    }
}

// ===========================================================================
// 6. NPC 不变量
// ===========================================================================
void testNpcInvariants() {
    section("6. NPC 不变量");

    const tk::NpcConfig npcCfg;

    tk::MapConfig cfg;
    cfg.wallDensityPercent = 12;
    tk::Rng rng(31337);
    const tk::GameMap map = makeMap(cfg, rng);

    const tk::Vec2 spawn = map.defaultSpawn();
    tk::Npc npc(spawn, npcCfg);

    // 玩家站在远处不动，让 NPC 自己跑 3000 tick。
    // 核心性质：**它永远不会站在墙里，也永远不会跑出地图。**
    const tk::Vec2 playerPos{map.width() - 3, map.height() - 3};

    int outOfBounds = 0;
    int inWall = 0;
    int moved = 0;
    tk::Vec2 prev = npc.position();

    for (int t = 0; t < 3000; ++t) {
        if (!npc.update(map, playerPos, rng)) continue;

        ++moved;
        if (!map.inBounds(npc.position())) ++outOfBounds;
        if (!map.isWalkable(npc.position())) ++inWall;
        // 每一步只能挪一格（四方向），不能瞬移
        if (manhattan(npc.position(), prev) != 1) ++inWall;
        prev = npc.position();
    }

    std::printf("        （3000 tick 里移动了 %d 步，最终状态 %s）\n", moved,
                npcStateName(npc.state()));
    checkInt(outOfBounds, 0, "NPC 从不跑出地图");
    checkInt(inWall, 0, "NPC 从不进入墙里，且每步只走一格");
    check(moved > 100, "NPC 确实在动（不是卡死在某个状态）");

    // 出生点必须在可通行格上
    {
        bool ok = true;
        for (int i = 0; i < 100; ++i) {
            tk::Rng localRng(static_cast<std::uint32_t>(i + 1));
            const tk::GameMap localMap = makeMap(cfg, localRng);
            const tk::Vec2 pos = pickNpcSpawn(localMap, localRng, localMap.defaultSpawn(), 18);
            if (!localMap.isWalkable(pos)) ok = false;
        }
        check(ok, "NPC 出生点永远落在可通行格上（100 张地图）");
    }

    // 迟滞三件套的配置必须成立，否则 NPC 会在柱子后面疯狂抖状态
    {
        check(npcCfg.loseSightRadius > npcCfg.detectionRadius,
              "丢失半径 > 探测半径（迟滞的切换余量）");
        check(npcCfg.chaseCommitTicks > 0, "承诺期为正数（迟滞的第三条）");
    }

    // 进入 Chase：开阔地图上把玩家放在旁边，它必须发现
    {
        tk::MapConfig open;
        open.wallDensityPercent = 0;
        tk::Rng openRng(9);
        const tk::GameMap openMap = makeMap(open, openRng);

        tk::Npc hunter(openMap.defaultSpawn(), npcCfg);
        const tk::Vec2 prey{openMap.defaultSpawn().x + 3, openMap.defaultSpawn().y};

        bool enteredChase = false;
        for (int t = 0; t < 60; ++t) {
            hunter.update(openMap, prey, openRng);
            if (hunter.state() == tk::NpcState::Chase) enteredChase = true;
        }
        check(enteredChase, "玩家在探测半径内且有视线 → 进入 Chase");
        check(hunter.decisionCount() > 0, "状态变化被记进决策账本");
    }

    // 决策账本：条数上限、时间戳单调
    {
        const std::vector<tk::NpcDecision> recent = npc.recentDecisions();
        check(!recent.empty() && recent.size() <= 8, "决策账本最多保留 8 条");
        if (!recent.empty()) {
            check(recent.back().tick <= npc.tick(), "决策记录的 tick 不晚于当前 tick");
        }
    }
}

// ===========================================================================
// 7. 玩家
// ===========================================================================
void testPlayer() {
    section("7. 玩家");

    tk::MapConfig cfg;
    cfg.wallDensityPercent = 14;
    tk::Rng rng(4242);
    const tk::GameMap map = makeMap(cfg, rng);

    tk::Player player(map.defaultSpawn(), 100);

    checkInt(player.hp(), 100, "初始血量等于上限");
    check(player.alive(), "初始状态是活着的");

    // 血量夹取：不能超过上限、不能低于 0
    player.damage(1000);
    checkInt(player.hp(), 0, "超量伤害被夹到 0（不会变成负数）");
    check(!player.alive(), "血量 0 时 alive() 为假");

    player.heal(1000);
    checkInt(player.hp(), 100, "超量治疗被夹到上限");

    // 撞墙不动
    {
        tk::Player stuck(tk::Vec2{0, 0}, 100);  // (0,0) 是边框墙
        const int before = stuck.steps();
        const bool moved = stuck.tryMove(map, tk::Direction::Up);
        check(!moved, "站在墙里时移动失败");
        checkInt(stuck.steps(), before, "移动失败不计步数");
    }

    // 方向 None 什么都不做
    {
        const tk::Vec2 before = player.position();
        check(!player.tryMove(map, tk::Direction::None), "Direction::None 不产生移动");
        check(player.position() == before, "位置不变");
    }

    // 退化输入：maxHp = 0 也不能造出「开局即死」
    {
        tk::Player odd(map.defaultSpawn(), 0);
        check(odd.maxHp() >= 1 && odd.hp() >= 1, "maxHp=0 被夹到至少 1（不会开局即死）");
    }
}

// ===========================================================================
// 8. 渲染版面
// ===========================================================================
void testRenderer() {
    section("8. 渲染版面");

    tk::MapConfig cfg;
    tk::Rng rng(8);
    const tk::GameMap map = makeMap(cfg, rng);

    tk::Player player(map.defaultSpawn(), 100);
    const tk::NpcConfig npcCfg;
    tk::Npc npc(tk::Vec2{map.defaultSpawn().x + 2, map.defaultSpawn().y}, npcCfg);

    std::vector<tk::Item> items;
    tk::Item coin;
    coin.type = tk::ItemType::Coin;
    coin.position = tk::Vec2{map.defaultSpawn().x + 5, map.defaultSpawn().y};
    coin.value = 10;
    items.push_back(coin);

    const tk::ViewConfig view;
    tk::Renderer renderer(view, /*useColor=*/false);
    renderer.resize(120, 40);  // 假装终端够大

    tk::RenderState state;
    state.map = &map;
    state.player = &player;
    state.npc = &npc;
    state.items = &items;
    state.focus = player.position();
    state.message = "test message";
    state.hint = "hint";
    state.remainingItems = 1;
    state.totalItems = 2;
    state.fingerprint = "abc123";

    const std::string frame = renderer.compose(state);

    // 手动拆行（不引 sstream，省得为一个测试拖进一堆头文件）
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

    // ⚠ 这条是本项目真的踩过的坑：HUD 行少补了一个空格，
    //   右边框比别的行往左偏一格，整个画面看起来是斜的。
    //   所有「方框行」必须严格等宽。
    {
        const std::size_t expected = static_cast<std::size_t>(renderer.frameWidth());
        int badWidth = 0;
        for (int i = 0; i < renderer.frameHeight() - 2; ++i) {  // 最后两行是框外的消息与提示
            if (lines[static_cast<std::size_t>(i)].size() != expected) ++badWidth;
        }
        checkInt(badWidth, 0, "方框内所有行等宽（边框不会错位）");
    }

    // 玩家 / NPC / 物品的符号必须真的出现在画面里
    check(frame.find('@') != std::string::npos, "画面里有玩家符号 @");
    check(frame.find(npc.glyph()) != std::string::npos, "画面里有 NPC 符号");
    check(frame.find('$') != std::string::npos, "画面里有物品符号 $");

    // 小地图应当居中（左右留白对称）
    {
        tk::MapConfig small;
        small.width = 10;
        small.height = 10;
        small.wallDensityPercent = 0;
        tk::Rng smallRng(3);
        const tk::GameMap smallMap = makeMap(small, smallRng);
        tk::Player smallPlayer(smallMap.defaultSpawn(), 100);

        tk::RenderState s2 = state;
        s2.map = &smallMap;
        s2.player = &smallPlayer;
        s2.npc = nullptr;
        s2.items = nullptr;
        s2.focus = smallPlayer.position();

        const std::string f2 = renderer.compose(s2);
        const std::size_t rowBegin = f2.find('\n') + 1;  // 跳过顶边框
        const std::string row = f2.substr(rowBegin, f2.find('\n', rowBegin) - rowBegin);

        const std::size_t first = row.find_first_not_of(' ');
        const std::size_t last = row.find_last_not_of(' ');
        // row[0] 和 row[last] 都是 '|'，所以内容左右留白应当相等
        check(first == row.size() - 1 - last, "地图比视口小时画面水平居中");
    }

    // 终端太小时必须优雅降级，而不是画出一团乱七八糟的东西
    {
        tk::Renderer tiny(view, false);
        tiny.resize(10, 5);  // 远小于下限
        const std::string f3 = tiny.compose(state);
        check(f3.find("终端窗口太小") != std::string::npos, "终端过小时显示提示而不是硬画");
    }

    // 视口收缩：终端比期望视口小时，视口必须跟着变小
    {
        tk::Renderer shrunk(view, false);
        shrunk.resize(60, 20);
        check(shrunk.viewWidth() < view.width, "小终端下视口宽度被收缩");
        check(shrunk.viewHeight() < view.height, "小终端下视口高度被收缩");
        check(shrunk.frameWidth() <= 60, "整帧宽度不超过终端宽度（否则会换行错位）");
        check(shrunk.frameHeight() <= 20, "整帧高度不超过终端高度");
    }
}

}  // namespace

int main(int argc, char** argv) {
    const int seedCount = argc > 1 ? std::atoi(argv[1]) : 12;

    std::printf("=== TANK KINGDOM 自检 ===\n");
    std::printf("（这些断言盯的是「不报错、不崩溃、行为直接消失」那类 bug）\n");

    testRng();
    testFingerprint();
    testMapGeneration(seedCount);
    testPathfinding();
    testItemSpawning();
    testNpcInvariants();
    testPlayer();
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
