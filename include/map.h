// ============================================================================
// map.h —— 地图：生成 + 查询 + 寻路
// ----------------------------------------------------------------------------
// 【职责边界 —— 这是本项目最重要的一条设计约束】
// 这一层**完全不知道**玩家、NPC、物品的存在。它只回答关于地形的客观事实：
//
//     "这一格能走吗？"        isWalkable()
//     "从 A 到 B 怎么走？"    findPath()
//     "A 能看见 B 吗？"       hasLineOfSight()
//     "能站的格子都有哪些？"   walkableTiles()
//
// 它不知道"谁"在走，也不知道走过去要干什么。好处是：
//   * 想加第二个 NPC、想让 NPC 抢物品，map 一行都不用改；
//   * map 可以脱离整个游戏单独测试（tools/verify.cpp 就是这么干的）。
//
// 这个叫"依赖倒置得比较干净"：上层知道下层，下层完全不知道上层。
// 一旦 map 里出现一句 "if (player.position() == ...)"，这个性质就没了。
//
// 【C++ 知识点在本文件的分布】
//   * 枚举类 Tile 的取值与字符无关（渲染时才翻译成符号）；
//   * 成员函数里的 const：at()/isWalkable() 声明为 const，
//     编译器会保证它们不改对象 —— 这也是 const GameMap& 能传进来的前提；
//   * private 里的小工具函数 index() / fromIndex() 直接写在头里（内联）；
//   * 用 std::vector<Tile> 一维数组存二维地图，靠 index() 换算 ——
//     为什么不用 vector<vector<Tile>>：一次分配 vs N+1 次分配，
//     而且缓存局部性好得多（相邻格子物理相邻）。
// ============================================================================
#pragma once

#include <cstddef>
#include <vector>

#include "config.h"
#include "rng.h"
#include "vec2.h"

namespace tk {

enum class Tile {
    Floor,  // 可通行
    Wall,   // 不可通行，且阻挡视线
};

class GameMap {
public:
    // 构造函数只做尺寸初始化，地图内容由 generate() 填。
    // 分开的理由：构造不该有"随机"这种副作用，而且 generate 需要外部传 Rng。
    GameMap(int width, int height);

    // ---------------------------------------------------------------------
    // 随机生成地图，四步（每一步的目的都写在 map.cpp 里对应函数上）：
    //   1) 四周砌墙
    //   2) 内部按密度撒随机墙
    //   3) 出生点周围留空
    //   4) 从出生点洪水填充，把所有走不到的地面重新填成墙
    //
    // 第 4 步是本模块的核心保证：**可通行区域一定整体连通**。
    // 有了它，下游（物品生成、NPC 巡逻选点、寻路）就不需要任何"这条路
    // 可能不存在"的兜底分支 —— 少写一堆永远不触发的代码，也就少一堆
    // 永远测不到的 bug。
    // ---------------------------------------------------------------------
    void generate(const MapConfig& cfg, Rng& rng);

    int width() const { return width_; }
    int height() const { return height_; }
    std::size_t tileCount() const { return tiles_.size(); }

    // 越界查询一律返回"墙"。这是刻意的：让所有调用方省掉边界判断。
    // 代价是越界与真墙不可区分，但本项目不需要区分它们。
    bool inBounds(const Vec2& p) const;
    Tile at(const Vec2& p) const;
    bool isWalkable(const Vec2& p) const;
    void setTile(const Vec2& p, Tile t);

    // 出生点：地图正中心。generate() 保证它周围一圈是空的，所以一定可通行。
    // 由地图决定"人从哪儿来"，而不是让 main 自己算 50/2。
    Vec2 defaultSpawn() const { return Vec2{width_ / 2, height_ / 2}; }

    // 所有可通行格。物品随机生成、NPC 出生点随机挑选都从它里面选。
    std::vector<Vec2> walkableTiles() const;

    // 四方向 BFS 最短路。
    //   返回值：不含起点、**含终点**的路径；不可达或起终点相同则返回空 vector。
    //   为什么不含起点：调用方通常已经有起点了，重复一次容易写错下标。
    std::vector<Vec2> findPath(const Vec2& from, const Vec2& to) const;

    // 两点之间是否没有墙挡着（Bresenham 直线采样）。
    // 起点自身不算遮挡（你站的地方当然看得见）。
    // 用途：NPC 的"看见玩家"判定 —— 所以躲到墙后面就能甩掉它。
    bool hasLineOfSight(const Vec2& a, const Vec2& b) const;

private:
    // 二维 (x,y) ↔ 一维下标的换算。私有且内联，外面看不到。
    std::size_t index(const Vec2& p) const {
        return static_cast<std::size_t>(p.y) * static_cast<std::size_t>(width_) +
               static_cast<std::size_t>(p.x);
    }
    Vec2 fromIndex(std::size_t i) const {
        return Vec2{static_cast<int>(i % static_cast<std::size_t>(width_)),
                    static_cast<int>(i / static_cast<std::size_t>(width_))};
    }

    // generate() 的四个步骤，拆开是为了每段都能单独读懂
    void carveBorders();
    void scatterWalls(int densityPercent, Rng& rng);
    void clearArea(const Vec2& center, int radius);
    void pruneUnreachable(const Vec2& from);

    int width_ = 0;
    int height_ = 0;
    std::vector<Tile> tiles_;  // 行优先：tiles_[y * width_ + x]
};

}  // namespace tk
