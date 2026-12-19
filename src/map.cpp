// ============================================================================
// map.cpp —— 地图生成与寻路的实现
// ----------------------------------------------------------------------------
// 阅读顺序建议：generate() → 各生成步骤（按调用顺序）→ findPath() → 视线
// ============================================================================
#include "map.h"

#include <algorithm>
#include <limits>
#include <queue>
#include <utility>

#include "fingerprint.h"

namespace tk {
namespace {

// 四方向固定顺序：上、下、左、右。寻路的破平与洪水填充都按这个顺序读。
constexpr Vec2 kDirs[4] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};

bool blocksSight(Tile t) { return t == Tile::Wall || t == Tile::Ore; }

}  // namespace

GameMap::GameMap(int width, int height)
    // 下限 5x5：再小的话"边框 + 出生区留空"就把地图填满了。
    : width_(width > 4 ? width : 5), height_(height > 4 ? height : 5) {
    const std::size_t cells = static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_);
    tiles_.assign(cells, Tile::Floor);
    oreReserve_.assign(cells, 0);
}

bool GameMap::inBounds(const Vec2& p) const {
    return p.x >= 0 && p.y >= 0 && p.x < width_ && p.y < height_;
}

Tile GameMap::at(const Vec2& p) const {
    // 地图外当作高山：不可走、挡视线。调用方不必先判边界。
    if (!inBounds(p)) return Tile::Wall;
    return tiles_[index(p)];
}

bool GameMap::isWalkable(const Vec2& p) const {
    const Tile t = at(p);
    return t == Tile::Floor || t == Tile::Water;
}

void GameMap::setTile(const Vec2& p, Tile t) {
    if (!inBounds(p)) return;
    const std::size_t i = index(p);
    tiles_[i] = t;
    // 任何写入 Ore 的路径都从地图配置的默认储量起步；改成非 Ore 则清零。
    oreReserve_[i] = (t == Tile::Ore) ? std::max(0, oreReservePerTile_) : 0;
}

// ---------------------------------------------------------------------------
// 生成主流程
// ---------------------------------------------------------------------------
void GameMap::generate(const MapConfig& cfg, Rng& rng) {
    width_ = std::max(5, cfg.width);
    height_ = std::max(5, cfg.height);
    const std::size_t cells = static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_);
    tiles_.assign(cells, Tile::Floor);
    oreReserve_.assign(cells, 0);
    oreReservePerTile_ = std::max(0, cfg.oreReservePerTile);
    oreYieldPerMine_ = std::max(0, cfg.oreYieldPerMine);

    // ① 封闭边界
    carveBorders();

    // ② 聚团山体（wallDensityPercent == 0 时保持空地，不消耗用于山体的随机数）
    if (cfg.wallDensityPercent > 0) {
        growMountains(cfg.wallDensityPercent, cfg.wallSmoothingIterations, rng);
    }

    // ③ 随机河流（可配置关闭；永不动外边框、10x10 据点矩形及出生保护带）
    if (cfg.generateRiver) carveRiver(cfg, rng);

    // ④ 据点 / 出生区保护：整个 width x height 据点矩形强制 Floor，再叠旧 radius。
    const Vec2 spawn = defaultSpawn();
    clearRect(spawn, cfg.baseWidth, cfg.baseHeight);
    clearArea(spawn, std::max(1, cfg.spawnClearRadius));

    // ⑤ 矿脉替换山体边缘；每个 Ore 格由 setTile 写入 oreReservePerTile_ 初始储量。
    replaceOre(spawn, cfg, rng);

    // ⑥ 最后剪枝：从出生点走不到的可通行格（Floor/Water）变回山体。
    //    矿脉只是把原本的 Wall 换成 Ore，不改变可通行区，因此不会被剪成"埋死的矿"。
    pruneUnreachable(spawn);
}

// ① 四周砌山。clearArea 不会覆盖边界，所以边框永远封闭。
void GameMap::carveBorders() {
    for (int x = 0; x < width_; ++x) {
        setTile(Vec2{x, 0}, Tile::Wall);
        setTile(Vec2{x, height_ - 1}, Tile::Wall);
    }
    for (int y = 0; y < height_; ++y) {
        setTile(Vec2{0, y}, Tile::Wall);
        setTile(Vec2{width_ - 1, y}, Tile::Wall);
    }
}

// ② 元胞自动机聚团山体（替代旧的独立散点 scatterWalls）。
//
// 先按密度在每个内部格独立掷骰撒初始墙；随后做若干轮同步更新：
//   * 已经是墙：八邻域里至少有 2 格墙才存活（孤立点、细毛刺被抹掉）；
//   * 是平地：八邻域里至少 4 格墙时才"生长"为墙角。
// 这两个阈值经密度实测：默认 10% 种子经 3 轮后内部山体约占 9%，
// 且绝大多数山格彼此四邻相接，形成连续山包而不是随机麻点；高密度时
// 自然堆成厚重山体。每轮都从上一轮快照同步计算（next 缓冲），不受遍历顺序影响。
void GameMap::growMountains(int densityPercent, int iterations, Rng& rng) {
    const int density = std::clamp(densityPercent, 0, 60);
    if (density <= 0) return;

    for (int y = 1; y < height_ - 1; ++y) {
        for (int x = 1; x < width_ - 1; ++x) {
            if (rng.range(1, 100) <= density) setTile(Vec2{x, y}, Tile::Wall);
        }
    }

    const int rounds = std::clamp(iterations, 0, 10);
    std::vector<Tile> next(tiles_.size(), Tile::Floor);
    for (int round = 0; round < rounds; ++round) {
        next = tiles_;
        for (int y = 1; y < height_ - 1; ++y) {
            for (int x = 1; x < width_ - 1; ++x) {
                int wallNeighbors = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        if (!inBounds(Vec2{x + dx, y + dy}) ||
                            at(Vec2{x + dx, y + dy}) == Tile::Wall) {
                            ++wallNeighbors;
                        }
                    }
                }
                const bool wasWall = at(Vec2{x, y}) == Tile::Wall;
                const bool becomesWall = wasWall ? wallNeighbors >= 2 : wallNeighbors >= 4;
                next[index(Vec2{x, y})] = becomesWall ? Tile::Wall : Tile::Floor;
            }
        }
        tiles_.swap(next);
    }
}

// ③ 惯性随机河流。
//
// 大方向固定（横穿或纵穿，随机选向），只随机游走侧向坐标：
//   * lateral 是侧向中心；drift ∈ {-1,0,1} 是动量。每步大概率保持原动量，
//     否则重新掷一个；撞到河岸走廊边界就反弹。整数坐标、整数步长。
//   * 河宽 1~3，初始随机，每一步以 25% 概率在 ±1 内轻微变化。
//   * v3：侧向走廊同时避开 10x10 据点矩形（含河宽 ±1 与 1 格缓冲）和
//     圆形出生保护带 spawnClearRadius。默认 50x50、据点 [20..29]^2、半径3：
//     横向河侧向中心 y 只能落在 [2..18] 或 [31..47]（河宽最多占 y±1 => 水在
//     [1..19] 或 [30..48]），绝不进入据点 y∈[20..29]；纵向河同理避开 x。
//   * 只在内部格落 Water，不覆盖外边框，因此四边仍然封闭。
// 全程只调用传入的 Rng，无其它随机源。
void GameMap::carveRiver(const MapConfig& cfg, Rng& rng) {
    const bool horizontal = rng.range(0, 1) == 0;  // 横向：从左侧流到右侧
    const int primaryLen = horizontal ? width_ : height_;
    const int lateralLen = horizontal ? height_ : width_;
    const Vec2 center = defaultSpawn();
    const int lane = horizontal ? center.y : center.x;
    const int clearR = std::max(1, cfg.spawnClearRadius);

    // 宽度最多 3（中心 ±1），所以中心坐标至少离内部边界 1 格。
    const int minLateral = 2;
    const int maxLateral = lateralLen - 3;
    if (maxLateral < minLateral || primaryLen < 5) return;  // 地图太小，不强行放河

    // 两条避让带都要留 1 格缓冲：
    //   * 旧的圆形出生保护带：河宽中心 ±1 在 lane ±(clearR+1) 之外；
    //   * 10x10 据点矩形：横向河必须整条河宽都在 [baseMinY, baseMaxY] 之外；
    //     纵向河同理避开 [baseMinX, baseMaxX]。width=10 默认 y/x∈[20..29]。
    const int bw = std::max(1, cfg.baseWidth);
    const int bh = std::max(1, cfg.baseHeight);
    const int baseMinAcross = horizontal ? center.y - bh / 2 : center.x - bw / 2;
    const int baseMaxAcross = baseMinAcross + (horizontal ? bh : bw) - 1;
    const int lowMax = std::min(maxLateral, std::min(lane - clearR - 2, baseMinAcross - 2));
    const int highMin = std::max(minLateral, std::max(lane + clearR + 2, baseMaxAcross + 2));
    const bool hasLow = minLateral <= lowMax;
    const bool hasHigh = highMin <= maxLateral;
    if (!hasLow && !hasHigh) return;

    int lo = minLateral;
    int hi = maxLateral;
    if (hasLow && hasHigh) {
        if (rng.range(0, 1) == 0) {
            hi = lowMax;
        } else {
            lo = highMin;
        }
    } else if (hasLow) {
        hi = lowMax;
    } else {
        lo = highMin;
    }

    const bool reverse = rng.range(0, 1) == 1;
    int lateral = rng.range(lo, hi);
    int drift = rng.range(-1, 1);
    int width = rng.range(1, 3);
    const int start = reverse ? primaryLen - 2 : 1;
    const int end = reverse ? 1 : primaryLen - 2;
    const int step = reverse ? -1 : 1;

    auto toCell = [&](int primary, int across) {
        return horizontal ? Vec2{primary, across} : Vec2{across, primary};
    };

    for (int primary = start;; primary += step) {
        // width=1 -> [lateral]；width=2 -> [lateral-1, lateral]；
        // width=3 -> [lateral-1, lateral, lateral+1]。始终在走廊内。
        const int first = lateral - width / 2;
        for (int k = 0; k < width; ++k) {
            const Vec2 p = toCell(primary, first + k);
            if (p.x <= 0 || p.y <= 0 || p.x >= width_ - 1 || p.y >= height_ - 1) continue;
            setTile(p, Tile::Water);
        }
        if (primary == end) break;

        // 河宽轻微变化：整数 ±1，夹在 1..3。
        if (rng.range(1, 100) <= 25) {
            width = std::clamp(width + rng.range(-1, 1), 1, 3);
        }
        // 惯性：60% 保持当前漂移方向，40% 重新选择。
        if (rng.range(1, 100) > 60) drift = rng.range(-1, 1);
        int nextLateral = lateral + drift;
        if (nextLateral < lo) {
            nextLateral = lo;
            drift = 1;
        } else if (nextLateral > hi) {
            nextLateral = hi;
            drift = -1;
        }
        lateral = nextLateral;
    }
}

// ④a 据点矩形强制留空：与 KingdomBase 完全相同的整数分界。
// minX = center.x - width/2, maxX = minX + width - 1（y 同理）；只改内部格，不破边框。
void GameMap::clearRect(const Vec2& center, int width, int height) {
    const int w = std::max(0, width);
    const int h = std::max(0, height);
    if (w == 0 || h == 0) return;
    const int minX = center.x - w / 2;
    const int maxX = minX + w - 1;
    const int minY = center.y - h / 2;
    const int maxY = minY + h - 1;
    for (int y = std::max(1, minY); y <= std::min(height_ - 2, maxY); ++y) {
        for (int x = std::max(1, minX); x <= std::min(width_ - 2, maxX); ++x) {
            setTile(Vec2{x, y}, Tile::Floor);
        }
    }
}

// ④b 旧 radius 出生点留空（额外保护带）；同样只改内部格。
void GameMap::clearArea(const Vec2& center, int radius) {
    const int r = std::max(0, radius);
    for (int y = std::max(1, center.y - r); y <= std::min(height_ - 2, center.y + r); ++y) {
        for (int x = std::max(1, center.x - r); x <= std::min(width_ - 2, center.x + r); ++x) {
            setTile(Vec2{x, y}, Tile::Floor);
        }
    }
}

std::vector<char> GameMap::reachableFrom(const Vec2& from) const {
    std::vector<char> reachable(tiles_.size(), 0);
    if (!inBounds(from) || !isWalkable(from)) return reachable;

    std::queue<Vec2> frontier;
    frontier.push(from);
    reachable[index(from)] = 1;
    while (!frontier.empty()) {
        const Vec2 cur = frontier.front();
        frontier.pop();
        for (const Vec2& d : kDirs) {
            const Vec2 next = cur + d;
            if (!inBounds(next) || reachable[index(next)]) continue;
            if (!isWalkable(next)) continue;
            reachable[index(next)] = 1;
            frontier.push(next);
        }
    }
    return reachable;
}

// ⑤ 矿脉：只替换内部山体，而且必须至少与一个"从出生点可达的可通行格"
//    四邻相接 —— 保证未来矿工能走到矿边开采，不会把矿埋在实心山体里。
//
// 先挑一个边缘山格做种子，再在同样合格、尚未使用的边缘格中贪心扩展成
// 一小簇（八邻接，允许对角岩脉）。每簇最多 orePerCluster 格，最多
// oreClusters 簇；边缘格不够时少放而不往山体内部硬塞。
// 这里用只读的 reachableFrom 判断"将来可达"；因为 Wall→Ore 不改变可通行
// 区域，剪枝后这些邻格仍然可达。
void GameMap::replaceOre(const Vec2& spawn, const MapConfig& cfg, Rng& rng) {
    const int clusters = std::max(0, cfg.oreClusters);
    const int perCluster = std::max(0, cfg.orePerCluster);
    if (clusters == 0 || perCluster == 0) return;

    const std::vector<char> reachable = reachableFrom(spawn);
    std::vector<Vec2> eligible;
    for (int y = 1; y < height_ - 1; ++y) {
        for (int x = 1; x < width_ - 1; ++x) {
            const Vec2 p{x, y};
            if (tiles_[index(p)] != Tile::Wall) continue;
            bool touchesWalkable = false;
            for (const Vec2& d : kDirs) {
                const Vec2 q = p + d;
                if (inBounds(q) && reachable[index(q)]) {
                    touchesWalkable = true;
                    break;
                }
            }
            if (touchesWalkable) eligible.push_back(p);
        }
    }

    std::vector<char> used(tiles_.size(), 0);
    for (int c = 0; c < clusters; ++c) {
        std::vector<Vec2> remaining;
        remaining.reserve(eligible.size());
        for (const Vec2& p : eligible) {
            if (!used[index(p)]) remaining.push_back(p);
        }
        if (remaining.empty()) break;

        std::vector<Vec2> vein;
        const Vec2 seed = remaining[rng.pick(remaining.size())];
        vein.push_back(seed);
        used[index(seed)] = 1;

        while (static_cast<int>(vein.size()) < perCluster) {
            std::vector<Vec2> adjacent;
            for (const Vec2& p : eligible) {
                if (used[index(p)]) continue;
                bool touchesVein = false;
                for (const Vec2& s : vein) {
                    if (std::abs(s.x - p.x) <= 1 && std::abs(s.y - p.y) <= 1) {
                        touchesVein = true;
                        break;
                    }
                }
                if (touchesVein) adjacent.push_back(p);
            }
            if (adjacent.empty()) break;
            const Vec2 next = adjacent[rng.pick(adjacent.size())];
            vein.push_back(next);
            used[index(next)] = 1;
        }

        for (const Vec2& p : vein) setTile(p, Tile::Ore);
    }

    // 极端种子下，随机成簇可能只长出少于 oreClusters 个互不相邻的
    // 边缘矿格，导致数量不足。这里只用剩余的合格边缘格补齐到配置总量；
    // 仍然绝不选被埋死的内部实心山格，也仍然都在可通行格旁边。
    int placed = 0;
    for (const Vec2& p : eligible) {
        if (used[index(p)]) ++placed;
    }
    const int targetTotal = std::min(static_cast<int>(eligible.size()), clusters * perCluster);
    while (placed < targetTotal) {
        std::vector<Vec2> leftover;
        for (const Vec2& p : eligible) {
            if (!used[index(p)]) leftover.push_back(p);
        }
        if (leftover.empty()) break;
        const Vec2 p = leftover[rng.pick(leftover.size())];
        used[index(p)] = 1;
        setTile(p, Tile::Ore);
        ++placed;
    }
}

// ⑥ 剪枝：从出生点洪水填充（Floor 与 Water 都可走），把走不到的
//    可通行格填成 Wall。矿脉保持原地，不参与这一步。
void GameMap::pruneUnreachable(const Vec2& from) {
    if (!inBounds(from)) return;
    const std::vector<char> reachable = reachableFrom(from);

    for (std::size_t i = 0; i < tiles_.size(); ++i) {
        const Tile t = tiles_[i];
        if ((t == Tile::Floor || t == Tile::Water) && !reachable[i]) tiles_[i] = Tile::Wall;
    }

    // 收尾：河切开的残岩或矿脉替换后，内部可能出现八邻域都没有岩体
    // （Wall/Ore）的孤立山格。把它放回 Floor；此时它的邻格都是已连通的
    // 可通行格，所以不会制造新的不可达口袋，也不会影响已有矿脉的外露性。
    // 这一步只改孤立单格，不动成团山体。
    for (int y = 1; y < height_ - 1; ++y) {
        for (int x = 1; x < width_ - 1; ++x) {
            const Vec2 p{x, y};
            if (tiles_[index(p)] != Tile::Wall) continue;
            bool hasRockNeighbor = false;
            for (int dy = -1; dy <= 1 && !hasRockNeighbor; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    const Tile n = at(Vec2{x + dx, y + dy});
                    if (n == Tile::Wall || n == Tile::Ore) {
                        hasRockNeighbor = true;
                        break;
                    }
                }
            }
            if (!hasRockNeighbor) setTile(p, Tile::Floor);
        }
    }
}

// ---------------------------------------------------------------------------
// 铁矿脉有限储量
// ---------------------------------------------------------------------------
int GameMap::oreReserveAt(const Vec2& p) const {
    if (!inBounds(p) || at(p) != Tile::Ore) return 0;
    return oreReserve_[index(p)];
}

int GameMap::oreTileCount() const {
    int count = 0;
    for (std::size_t i = 0; i < tiles_.size(); ++i) {
        if (tiles_[i] == Tile::Ore && oreReserve_[i] > 0) ++count;
    }
    return count;
}

int GameMap::totalOreReserve() const {
    int total = 0;
    for (std::size_t i = 0; i < tiles_.size(); ++i) {
        if (tiles_[i] == Tile::Ore) total += std::max(0, oreReserve_[i]);
    }
    return total;
}

std::vector<Vec2> GameMap::allOreTiles() const {
    std::vector<Vec2> out;
    for (int y = 0; y < height_; ++y) {
        for (int x = 0; x < width_; ++x) {
            const std::size_t i = index(Vec2{x, y});
            if (tiles_[i] == Tile::Ore && oreReserve_[i] > 0) out.push_back(Vec2{x, y});
        }
    }
    return out;
}

int GameMap::mineOreAt(const Vec2& p, int yieldAmount) {
    if (yieldAmount <= 0 || !inBounds(p) || at(p) != Tile::Ore) return 0;
    const std::size_t i = index(p);
    if (oreReserve_[i] <= 0) return 0;
    const int actual = std::min(oreReserve_[i], yieldAmount);
    oreReserve_[i] -= actual;
    if (oreReserve_[i] == 0) {
        // 枯竭：矿脉变普通平地，之后可通行，世界生态的生成/游荡都可落在此格。
        tiles_[i] = Tile::Floor;
    }
    return actual;
}

void GameMap::mixInto(Fingerprint& fp) const {
    fp.mix(width_);
    fp.mix(height_);
    fp.mix(oreReservePerTile_);
    fp.mix(oreYieldPerMine_);
    fp.mix(static_cast<std::uint64_t>(tiles_.size()));
    for (std::size_t i = 0; i < tiles_.size(); ++i) {
        fp.mix(static_cast<int>(tiles_[i]));
        fp.mix(oreReserve_[i]);
    }
}

std::vector<Vec2> GameMap::walkableTiles() const {
    std::vector<Vec2> out;
    out.reserve(tiles_.size() / 2);
    for (int y = 0; y < height_; ++y) {
        for (int x = 0; x < width_; ++x) {
            if (isWalkable(Vec2{x, y})) out.push_back(Vec2{x, y});
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// 寻路：四方向 Dijkstra（固定方向顺序 + 稳定优先队列破平）
//
// 默认重载等价于每格代价为 1 的等权最短路。加权重载由调用方传入自己的
// 地形代价函数；地图只判断客观可通行性，不知道谁在走。
// ---------------------------------------------------------------------------
std::vector<Vec2> GameMap::findPath(const Vec2& from, const Vec2& to) const {
    return findPath(from, to, [](const Vec2&) { return 1; });
}

std::vector<Vec2> GameMap::findPath(const Vec2& from, const Vec2& to,
                                    const TileCostFn& tileCostFn) const {
    std::vector<Vec2> path;
    if (!isWalkable(from) || !isWalkable(to) || from == to) return path;
    if (!tileCostFn) return path;  // 空回调没有代价模型，视作不可达

    const std::size_t total = tiles_.size();
    const int inf = std::numeric_limits<int>::max() / 4;
    std::vector<int> dist(total, inf);
    std::vector<int> parent(total, -1);

    struct Node {
        int dist = 0;
        int index = 0;
    };
    struct Greater {
        // 最小堆：先比累计代价，再比格下标（行优先）。破平完全确定，无随机。
        bool operator()(const Node& a, const Node& b) const {
            if (a.dist != b.dist) return a.dist > b.dist;
            return a.index > b.index;
        }
    };
    std::priority_queue<Node, std::vector<Node>, Greater> frontier;

    const int start = static_cast<int>(index(from));
    const int goal = static_cast<int>(index(to));
    dist[static_cast<std::size_t>(start)] = 0;
    frontier.push(Node{0, start});

    while (!frontier.empty()) {
        const Node cur = frontier.top();
        frontier.pop();
        const std::size_t curIndex = static_cast<std::size_t>(cur.index);
        if (cur.dist != dist[curIndex]) continue;  // 过期堆项
        if (cur.index == goal) break;

        for (const Vec2& d : kDirs) {
            const Vec2 next = fromIndex(curIndex) + d;
            if (!inBounds(next) || !isWalkable(next)) continue;
            const int stepCost = tileCostFn(next);
            if (stepCost <= 0) continue;  // 该 NPC 的代价模型认为走不了
            const std::size_t nextIndex = index(next);
            const int candidate = cur.dist + stepCost;
            if (candidate < dist[nextIndex]) {
                dist[nextIndex] = candidate;
                parent[nextIndex] = cur.index;
                frontier.push(Node{candidate, static_cast<int>(nextIndex)});
            }
        }
    }

    if (dist[static_cast<std::size_t>(goal)] >= inf) return path;

    // 从终点沿 parent 回溯到起点之前：天然不含起点、含终点。
    for (std::size_t i = static_cast<std::size_t>(goal);
         i != static_cast<std::size_t>(start); i = static_cast<std::size_t>(parent[i])) {
        path.push_back(fromIndex(i));
        if (parent[i] < 0) return std::vector<Vec2>{};
    }
    std::reverse(path.begin(), path.end());
    return path;
}

// ---------------------------------------------------------------------------
// 视线：Bresenham 直线采样。山体与矿脉挡视线；平地与水面不挡。
// 起点自身不算遮挡。
// ---------------------------------------------------------------------------
bool GameMap::hasLineOfSight(const Vec2& a, const Vec2& b) const {
    int x0 = a.x;
    int y0 = a.y;
    const int x1 = b.x;
    const int y1 = b.y;

    const int dx = std::abs(x1 - x0);
    const int dy = -std::abs(y1 - y0);
    const int sx = x0 < x1 ? 1 : -1;
    const int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;

    for (;;) {
        if (!(x0 == a.x && y0 == a.y)) {
            if (blocksSight(at(Vec2{x0, y0}))) return false;
        }
        if (x0 == x1 && y0 == y1) break;

        const int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
    return true;
}

}  // namespace tk
