// ============================================================================
// map.h —— 地图：客观地形生成 + 查询 + 寻路 + 铁矿脉有限储量（v3）
// ----------------------------------------------------------------------------
// 【职责边界】GameMap 只认识地形：Floor / Wall / Water / Ore 与每格铁矿储量。
// 它不知道居民、速度、王国据点或生态；"水比地慢一倍"由居民传入代价回调。
//
// 【生成管线（确定性，只用传入的 Rng）】
//   1) carveBorders      四周封闭山体
//   2) growMountains     初始按密度撒墙 + 元胞自动机聚成山体
//   3) carveRiver        惯性整数随机游走，避开 10x10 据点矩形与出生保护带
//   4) clearRect/Area    据点 width x height 全置 Floor，另清 spawnClearRadius
//   5) replaceOre        贴着可达可通行格的山体边缘替换为矿脉并赋予初始储量
//   6) pruneUnreachable  剪掉不可达格、归并孤立残岩
//
// 【矿脉储量】oreReserve_ 与 tiles_ 等长：只有 Tile::Ore 的格有剩余储量。
// mineOreAt 扣减 actual=min(reserve,yieldAmount)；归零立即把该格改成 Floor。
// GameMap::mixInto 折进全部地形与储量（矿脉会随开采变化 => 必须是行为状态）。
//
// 【寻路】加权 Dijkstra，四方向 Up/Down/Left/Right，最小堆键(代价, 行优先下标)，
// 只在严格更小时更新前驱；回调返回 <=0 即认为不可走（可用于避让队友占位）。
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
    Floor,  // 普通平地：可通行、不挡视线、世界生态只落在这里
    Wall,   // 山体：不可通行、挡视线
    Water,  // 河流：可通行、不挡视线；是否减速由上层代价函数决定
    Ore,    // 铁矿脉：不可通行、挡视线；带有限储量，枯竭后变 Floor
};

// 单格代价回调：给定"即将踏入"的坐标，返回正整数代价；<=0 视为不可走。
using TileCostFn = std::function<int(const Vec2&)>;

class Fingerprint;

class GameMap {
public:
    GameMap(int width, int height);

    // 随机生成地图；同时为每个 Ore 格写入 cfg.oreReservePerTile 点储量。
    void generate(const MapConfig& cfg, Rng& rng);

    int width() const { return width_; }
    int height() const { return height_; }
    std::size_t tileCount() const { return tiles_.size(); }

    bool inBounds(const Vec2& p) const;
    Tile at(const Vec2& p) const;
    bool isWalkable(const Vec2& p) const;  // Floor 与 Water
    // 写入地形：Ore 自动获得当前默认储量；非 Ore 储量清零。
    void setTile(const Vec2& p, Tile t);

    // 出生点 / 据点中心：地图正中心。
    Vec2 defaultSpawn() const { return Vec2{width_ / 2, height_ / 2}; }

    // 全部可通行格（Floor + Water），行优先。
    std::vector<Vec2> walkableTiles() const;

    // ---- 铁矿脉有限储量接口 ----
    int oreReserveAt(const Vec2& p) const;        // 非 Ore / 越界返回 0
    int oreTileCount() const;                     // 仍有储量的 Ore 格数
    int totalOreReserve() const;                  // 全部 Ore 剩余储量之和
    std::vector<Vec2> allOreTiles() const;        // 仍有储量的矿脉格，行优先
    // 开采：校验 at(p)==Ore && reserve>0；扣减 actual=min(reserve,yieldAmount)；
    // 剩余归零时立刻把该格地形改为 Tile::Floor。返回实际采出数量（非法/空则 0）。
    int mineOreAt(const Vec2& p, int yieldAmount);
    int oreYieldPerMine() const { return oreYieldPerMine_; }

    std::vector<Vec2> findPath(const Vec2& from, const Vec2& to) const;
    std::vector<Vec2> findPath(const Vec2& from, const Vec2& to,
                               const TileCostFn& tileCostFn) const;

    bool hasLineOfSight(const Vec2& a, const Vec2& b) const;

    // 全部地形与每格剩余储量/生成参数进指纹。
    void mixInto(Fingerprint& fp) const;

private:
    std::size_t index(const Vec2& p) const {
        return static_cast<std::size_t>(p.y) * static_cast<std::size_t>(width_) +
               static_cast<std::size_t>(p.x);
    }
    Vec2 fromIndex(std::size_t i) const {
        return Vec2{static_cast<int>(i % static_cast<std::size_t>(width_)),
                    static_cast<int>(i / static_cast<std::size_t>(width_))};
    }

    std::vector<char> reachableFrom(const Vec2& from) const;

    void carveBorders();
    void growMountains(int densityPercent, int iterations, Rng& rng);
    void carveRiver(const MapConfig& cfg, Rng& rng);
    void clearRect(const Vec2& center, int width, int height);
    void clearArea(const Vec2& center, int radius);
    void replaceOre(const Vec2& spawn, const MapConfig& cfg, Rng& rng);
    void pruneUnreachable(const Vec2& from);

    int width_ = 0;
    int height_ = 0;
    std::vector<Tile> tiles_;       // 行优先：tiles_[y * width_ + x]
    std::vector<int> oreReserve_;   // 与 tiles_ 等长，仅 Ore 格非零
    int oreReservePerTile_ = MapConfig{}.oreReservePerTile;
    int oreYieldPerMine_ = MapConfig{}.oreYieldPerMine;
};

}  // namespace tk
