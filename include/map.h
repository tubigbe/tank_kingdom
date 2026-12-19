// ============================================================================
// map.h —— 地图：客观地形生成 + 查询 + 寻路
// ----------------------------------------------------------------------------
// 【职责边界】
// GameMap 只知道地形本身：Floor / Wall / Water / Ore。
// 它不知道居民、速度或任务；"水比地慢一倍"是伐木工传入的代价函数，
// 不是地图写死的规则。寻路算法只负责在给定单格代价下找最小总代价路径。
//
// 【生成管线（确定性，只用传入的 Rng）】
//   1) carveBorders   四周封闭山体
//   2) mountains      初始按密度撒墙 + 2~3 轮元胞自动机聚成山体
//   3) river          带惯性的整数随机游走，从一侧流到对侧，避开中心据点
//   4) clearArea      据点 3x3 与 spawnClearRadius 强制为 Floor
//   5) ore            把贴着可通行格的山体边缘替换为矿脉（地图固有地质）
//   6) pruneUnreachable 从出生点洪水填充，剪掉不可达的口袋，并把河切开
//                        或换矿后残留的孤立单格山岩归并为可通行 Floor
//
// 【寻路】
// 加权 Dijkstra，四方向固定为 Up, Down, Left, Right；优先队列按
// (累计代价, 格下标) 排序、只在严格更小时更新前驱，因此同一张图与同一
// 代价函数永远得到同一条路径。水陆代价由上层传入，寻路与真实移动共用
// 同一份代价函数，不会出现"算路按 1、走起来按 2"的漂移。
// ============================================================================
#pragma once

#include <cstddef>
#include <functional>
#include <vector>

#include "config.h"
#include "rng.h"
#include "vec2.h"

namespace tk {

enum class Tile {
    Floor,  // 普通平地：可通行、不挡视线、所有自然生态只长在这里
    Wall,   // 高山 / 山体：不可通行、阻挡视线
    Water,  // 河流：可通行、不挡视线；NPC 是否减速由各自的代价函数决定
    Ore,    // 矿脉：不可通行、阻挡视线；地图种子固有，不参与自然刷新
};

// 单格代价回调：给定"即将踏入"的格子坐标，返回正整数代价；<=0 视为不可走。
// GameMap 不关心这个代价来自哪种 NPC —— 它只做最短路。
using TileCostFn = std::function<int(const Vec2&)>;

class GameMap {
public:
    // 构造函数只做尺寸初始化，地图内容由 generate() 填。
    GameMap(int width, int height);

    // 随机生成地图，顺序见文件头。传入的 Rng 是唯一随机源。
    void generate(const MapConfig& cfg, Rng& rng);

    int width() const { return width_; }
    int height() const { return height_; }
    std::size_t tileCount() const { return tiles_.size(); }

    // 越界查询一律返回 Wall（不可走且挡视线），调用方省掉边界判断。
    bool inBounds(const Vec2& p) const;
    Tile at(const Vec2& p) const;
    bool isWalkable(const Vec2& p) const;  // Floor 与 Water 为 true
    void setTile(const Vec2& p, Tile t);

    // 出生点 / 据点中心：地图正中心。generate 保证周围至少 3x3 是 Floor。
    Vec2 defaultSpawn() const { return Vec2{width_ / 2, height_ / 2}; }

    // 所有可通行格（Floor + Water）。自然生态只取其中的 Floor。
    std::vector<Vec2> walkableTiles() const;

    // 默认等权最短路（每次进入可通行格的代价都是 1）。
    // 返回：不含起点、含终点的路径；不可达或起终点相同返回空 vector。
    std::vector<Vec2> findPath(const Vec2& from, const Vec2& to) const;

    // 自定义单格代价的加权最短路（Dijkstra）。返回不含起点、含终点的
    // 最小累计代价路径；地图层面只过滤不可通行地形，代价函数可进一步
    // 把某些格标为不可走（返回 <=0）。不修改地图。
    std::vector<Vec2> findPath(const Vec2& from, const Vec2& to,
                               const TileCostFn& tileCostFn) const;

    // 两点之间是否没有山体/矿脉挡着（Bresenham 直线采样，水不挡视线）。
    bool hasLineOfSight(const Vec2& a, const Vec2& b) const;

private:
    std::size_t index(const Vec2& p) const {
        return static_cast<std::size_t>(p.y) * static_cast<std::size_t>(width_) +
               static_cast<std::size_t>(p.x);
    }
    Vec2 fromIndex(std::size_t i) const {
        return Vec2{static_cast<int>(i % static_cast<std::size_t>(width_)),
                    static_cast<int>(i / static_cast<std::size_t>(width_))};
    }

    // 只读的洪水填充：返回与 from 通过可通行地形（Floor/Water）连通的格集合。
    std::vector<char> reachableFrom(const Vec2& from) const;

    // generate() 的各步骤，拆开是为了每段都能单独读懂。
    void carveBorders();
    void growMountains(int densityPercent, int iterations, Rng& rng);
    void carveRiver(const MapConfig& cfg, Rng& rng);
    void clearArea(const Vec2& center, int radius);
    void replaceOre(const Vec2& spawn, const MapConfig& cfg, Rng& rng);
    void pruneUnreachable(const Vec2& from);

    int width_ = 0;
    int height_ = 0;
    std::vector<Tile> tiles_;  // 行优先：tiles_[y * width_ + x]
};

}  // namespace tk
