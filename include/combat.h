// ============================================================================
// combat.h —— v6 Round 4：统一攻击模块（纯头文件、确定性、零状态）
// ----------------------------------------------------------------------------
// 【单向依赖】只包含 vec2.h 与 config.h；不反向包含 resident.h / kingdom.h /
// monster.h / building.h。任何层（个体层、怪物层、内核）都可以单向依赖本模块，
// 共用同一套探测与冷却语义，避免"猎人一套 2 tick、怪物另一套"的双口径。
//
// 【统一冷却语义（所有攻击共用）】
//   * cooldown == 0 才能出手；
//   * 出手瞬间调用 triggerAttackCooldown：cooldown = max(1, intervalTicks)（默认 5）；
//   * 此后每 tick 开头调用一次 tickAttackCooldown：cooldown > 0 时递减 1；
//   * 出手于 tick T -> T+1:4, T+2:3, T+3:2, T+4:1, T+5:0 可再次出手。
//   => 相邻两次伤害严格间隔 5 tick（不是 4，也不是 6）。
//   注意：若在"递减之后"才检查 cooldown==0 并出手，则同一 tick 只会触发一次；
//   下次出手前恰好经历 5 次 tickAttackCooldown。
//
// 【探测工具】
//   * inChebyshevRadius：3x3 九宫格（半径 1）感知；
//   * inMeleeRange：四邻/同格近战（曼哈顿 <= 1）；
//   * minManhattanToRect / inRectChebyshevRadius：多格造物（3x3 农场、2x3 树场、
//     1x1 住房）按"任意一格进入范围即被检测到"的口径计算；距离取到最近格。
// ============================================================================
#pragma once

#include <algorithm>
#include <cstdlib>
#include <limits>

#include "config.h"
#include "vec2.h"

namespace tk {

// 切比雪夫距离（棋盘距离）：max(|dx|, |dy|)。radius < 0 永远不命中。
[[nodiscard]] inline bool inChebyshevRadius(const Vec2& a, const Vec2& b, int radius) {
    if (radius < 0) return false;
    return std::max(std::abs(a.x - b.x), std::abs(a.y - b.y)) <= radius;
}

// 近战范围：同格或四邻（曼哈顿距离 <= 1）。
[[nodiscard]] inline bool inMeleeRange(const Vec2& a, const Vec2& b) {
    return manhattan(a, b) <= 1;
}

// 点 p 到半开矩形 [origin.x, origin.x+w) x [origin.y, origin.y+h) 的曼哈顿距离：
// 落在矩形内（含边上）返回 0；否则返回 |dx| + |dy| 到最近格。
// 空矩形（w<=0 或 h<=0）永远不可达，返回一个足够大的哨兵值。
[[nodiscard]] inline int minManhattanToRect(const Vec2& p, const Vec2& origin, int w, int h) {
    if (w <= 0 || h <= 0) return std::numeric_limits<int>::max() / 4;
    const int maxX = origin.x + w - 1;
    const int maxY = origin.y + h - 1;
    int dx = 0;
    if (p.x < origin.x) {
        dx = origin.x - p.x;
    } else if (p.x > maxX) {
        dx = p.x - maxX;
    }
    int dy = 0;
    if (p.y < origin.y) {
        dy = origin.y - p.y;
    } else if (p.y > maxY) {
        dy = p.y - maxY;
    }
    return dx + dy;
}

// 矩形任意一格落在以 p 为中心、切比雪夫半径 radius 的范围内即命中。
// 等价于"p 到矩形在 x/y 两轴上的最近距离都 <= radius"。
[[nodiscard]] inline bool inRectChebyshevRadius(const Vec2& p, const Vec2& origin, int w, int h,
                                                int radius) {
    if (radius < 0 || w <= 0 || h <= 0) return false;
    const int maxX = origin.x + w - 1;
    const int maxY = origin.y + h - 1;
    int dx = 0;
    if (p.x < origin.x) {
        dx = origin.x - p.x;
    } else if (p.x > maxX) {
        dx = p.x - maxX;
    }
    int dy = 0;
    if (p.y < origin.y) {
        dy = origin.y - p.y;
    } else if (p.y > maxY) {
        dy = p.y - maxY;
    }
    return std::max(dx, dy) <= radius;
}

// 每 tick 开头调用一次：冷却递减，下限 0。所有攻击者（居民与怪物）共用。
inline void tickAttackCooldown(int& cooldown) {
    if (cooldown > 0) --cooldown;
}

// 出手瞬间调用：立即把冷却置为 max(1, intervalTicks)（默认统一 5 tick）。
inline void triggerAttackCooldown(int& cooldown, int intervalTicks) {
    cooldown = std::max(1, intervalTicks);
}

}  // namespace tk
