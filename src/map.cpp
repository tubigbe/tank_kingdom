// ============================================================================
// map.cpp —— 地图生成与寻路的实现
// ----------------------------------------------------------------------------
// 阅读顺序建议：generate() → 四个私有步骤 → findPath() → hasLineOfSight()
// ============================================================================
#include "map.h"

#include <algorithm>
#include <queue>
#include <utility>

namespace tk {

GameMap::GameMap(int width, int height)
    // 下限 5x5：再小的话"边框 + 出生区留空"就把地图填满了，
    // 会得到一张没有任何可走格子的图。与其让下游处理这种退化情况，
    // 不如在入口直接夹住。
    : width_(width > 4 ? width : 5), height_(height > 4 ? height : 5) {
    tiles_.assign(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_),
                  Tile::Floor);
}

bool GameMap::inBounds(const Vec2& p) const {
    return p.x >= 0 && p.y >= 0 && p.x < width_ && p.y < height_;
}

Tile GameMap::at(const Vec2& p) const {
    // 地图外当作墙。这样 findPath / hasLineOfSight / 渲染循环里
    // 都不用先写一遍 inBounds 判断 —— 少写三处边界判断，就少三处写漏的机会。
    if (!inBounds(p)) return Tile::Wall;
    return tiles_[index(p)];
}

bool GameMap::isWalkable(const Vec2& p) const { return at(p) == Tile::Floor; }

void GameMap::setTile(const Vec2& p, Tile t) {
    if (inBounds(p)) tiles_[index(p)] = t;
}

// ---------------------------------------------------------------------------
// 生成主流程
// ---------------------------------------------------------------------------
void GameMap::generate(const MapConfig& cfg, Rng& rng) {
    // 允许通过 config 改变尺寸（CLI 的 --width/--height 走这条路）
    width_ = std::max(5, cfg.width);
    height_ = std::max(5, cfg.height);
    tiles_.assign(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_),
                  Tile::Floor);

    carveBorders();
    scatterWalls(cfg.wallDensityPercent, rng);

    const Vec2 spawn = defaultSpawn();
    clearArea(spawn, std::max(0, cfg.spawnClearRadius));

    // 必须放在最后：它会根据"从 spawn 能不能走到"来改写地形，
    // 所以前面的撒墙、留空都得先生效。
    pruneUnreachable(spawn);
}

// 第 1 步：四周砌墙。
// 这一步让"地图外"这个概念在物理上也有边界，方便调试时一眼看出范围。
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

// 第 2 步：内部按密度撒随机墙。
//
// 注意这里"每一格各掷一次骰子"，所以墙是**独立同分布**的，
// 会出现大片空地和零星孤点。想做出"房间/走廊"那种结构感，
// 该换成别的算法（BSP 分割、元胞自动机、随机游走挖洞），
// 但只要保持"生成完之后调用 pruneUnreachable"，下游代码完全不用动。
void GameMap::scatterWalls(int densityPercent, Rng& rng) {
    const int density = std::clamp(densityPercent, 0, 60);  // 夹住上限：太密会退化成迷宫
    if (density <= 0) return;

    for (int y = 1; y < height_ - 1; ++y) {          // 跳过最外圈（那圈已经是墙）
        for (int x = 1; x < width_ - 1; ++x) {
            if (rng.range(1, 100) <= density) setTile(Vec2{x, y}, Tile::Wall);
        }
    }
}

// 第 3 步：出生点周围强制留空。
// 保证玩家不会一睁眼就被墙夹住 —— 如果出生点本身是墙，
// 后面的 pruneUnreachable 会把整张图判成"走不到"从而填满，直接废图。
void GameMap::clearArea(const Vec2& center, int radius) {
    for (int y = center.y - radius; y <= center.y + radius; ++y) {
        for (int x = center.x - radius; x <= center.x + radius; ++x) {
            setTile(Vec2{x, y}, Tile::Floor);  // setTile 自带边界检查
        }
    }
}

// 第 4 步（核心）：从出生点洪水填充，把走不到的地面重新填成墙。
//
// 洪水填充 = BFS。这里不需要记录路径，只需要"访问过没有"这张布尔表。
//
// 为什么值得单独花这一步：如果不做，随机撒墙会产生大量封闭的小口袋。
// 那些口袋里如果刷出物品，玩家永远拿不到 —— 游戏就卡在"还差 1 个物品"
// 但地图上根本走不到的死局里，而且这种局是随机出现的、极难复现。
// 与其在下游到处写"这个位置可能不可达"的兜底，不如在地图生成时一次根治。
void GameMap::pruneUnreachable(const Vec2& from) {
    if (!inBounds(from)) return;

    std::vector<char> reachable(tiles_.size(), 0);  // 用 char 而不是 bool：bool 也是 1 字节，
                                                    // 但 vector<bool> 是位压缩的特化，取地址会踩坑
    std::queue<Vec2> frontier;
    frontier.push(from);
    reachable[index(from)] = 1;

    // static const 数组：函数第一次调用时初始化一次，之后复用。
    // 四方向写成常量表，比在循环里写四个 if 更不容易看漏一个方向。
    static const Vec2 kDirs[4] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};

    while (!frontier.empty()) {
        const Vec2 cur = frontier.front();
        frontier.pop();

        for (const Vec2& d : kDirs) {
            const Vec2 next = cur + d;
            if (!inBounds(next)) continue;
            if (reachable[index(next)]) continue;              // 已经处理过
            if (tiles_[index(next)] != Tile::Floor) continue;  // 是墙，走不了
            reachable[index(next)] = 1;
            frontier.push(next);
        }
    }

    // 填不上的地面 → 墙。注意：这一步只"删"不"连"，
    // 所以它不会让地图变得更好看，只会让"走不到的地方"从"看着像路"变成"明摆着是墙"。
    for (std::size_t i = 0; i < tiles_.size(); ++i) {
        if (tiles_[i] == Tile::Floor && !reachable[i]) tiles_[i] = Tile::Wall;
    }
}

std::vector<Vec2> GameMap::walkableTiles() const {
    std::vector<Vec2> out;
    out.reserve(tiles_.size() / 2);  // 预留一半：省掉扩容拷贝，实际用量差不多这个量级
    for (int y = 0; y < height_; ++y) {
        for (int x = 0; x < width_; ++x) {
            if (tiles_[index(Vec2{x, y})] == Tile::Floor) out.push_back(Vec2{x, y});
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// 寻路：四方向 BFS 最短路
//
// 为什么用 BFS 而不是 A*：本图边长全为 1（每步代价相同），
// BFS 就已经是最优解，A* 的启发式在这里只能省常数、省不了复杂度，
// 却要多写一个优先队列和启发函数 —— 不值得。
// 地图大了（比如 500×500）再考虑 A*，那时"访问的格子数"才真的成为瓶颈。
//
// 复杂度：O(格子数)，50×50 = 2500 格，一次寻路微秒级，
// 所以 NPC 每 tick 重算路径都毫无压力（这也是为什么代码里敢写得比较直白）。
// ---------------------------------------------------------------------------
std::vector<Vec2> GameMap::findPath(const Vec2& from, const Vec2& to) const {
    std::vector<Vec2> path;

    // 三种退化情况：起终点不可通行、或起终点相同 → 空路径
    if (!isWalkable(from) || !isWalkable(to)) return path;
    if (from == to) return path;

    const std::size_t total = tiles_.size();
    std::vector<int> parent(total, -1);   // 回溯用的前驱表，存的是"上一步的下标"
    std::vector<char> visited(total, 0);

    std::queue<Vec2> frontier;
    frontier.push(from);
    visited[index(from)] = 1;

    static const Vec2 kDirs[4] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};

    bool found = false;
    while (!frontier.empty()) {
        const Vec2 cur = frontier.front();
        frontier.pop();

        if (cur == to) {  // BFS 第一次弹出终点，就是最短路
            found = true;
            break;
        }

        for (const Vec2& d : kDirs) {
            const Vec2 next = cur + d;
            if (!inBounds(next) || visited[index(next)]) continue;
            if (tiles_[index(next)] != Tile::Floor) continue;

            visited[index(next)] = 1;
            parent[index(next)] = static_cast<int>(index(cur));
            frontier.push(next);
        }
    }
    if (!found) return path;  // 不连通（正常情况下不该发生，见 pruneUnreachable）

    // 从终点沿 parent 往回走，再翻转。
    // 注意循环条件写的是 i != index(from)，而起点没有前驱，
    // 所以正好走到起点前一步停下 —— 得到的路径天然不含起点、含终点。
    for (std::size_t i = index(to); i != index(from);
         i = static_cast<std::size_t>(parent[i])) {
        path.push_back(fromIndex(i));
        if (parent[i] < 0) return std::vector<Vec2>{};  // 理论不可达，防御性兜底
    }
    std::reverse(path.begin(), path.end());
    return path;
}

// ---------------------------------------------------------------------------
// 视线：Bresenham 直线采样
//
// 从 a 向 b 走一条"格子版直线"，沿途任何一格是墙就判定看不见。
// Bresenham 的经典整数实现：err 记录累积误差，每步按误差决定是否推进另一个轴。
//
// 已知局限（够用，但要知道）：Bresenham 允许斜穿两堵墙的夹角。
// 也就是说 (0,0) 到 (1,1) 之间的两个墙角不会挡住视线。
// 想要更严格就上"超覆盖"算法（每条轴各采样一遍再取与），本项目用不上。
// ---------------------------------------------------------------------------
bool GameMap::hasLineOfSight(const Vec2& a, const Vec2& b) const {
    int x0 = a.x;
    int y0 = a.y;
    const int x1 = b.x;
    const int y1 = b.y;

    const int dx = std::abs(x1 - x0);
    const int dy = -std::abs(y1 - y0);  // 注意：负数。这样下面统一用 err >= dy / err <= dx 判方向
    const int sx = x0 < x1 ? 1 : -1;
    const int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;

    for (;;) {
        // 起点自身不算遮挡：你站的这格哪怕被判定成墙也不该让你瞎
        if (!(x0 == a.x && y0 == a.y)) {
            if (at(Vec2{x0, y0}) == Tile::Wall) return false;
        }
        if (x0 == x1 && y0 == y1) break;  // 到终点了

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
