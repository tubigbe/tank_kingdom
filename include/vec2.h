// ============================================================================
// vec2.h —— 网格坐标与方向，全工程最底层的类型
// ----------------------------------------------------------------------------
// 这个头文件**不包含任何其它项目头文件**，是最下面那块砖。规矩是：
// 越底层的文件依赖越少。依赖方向永远单向，不允许出现环。
//
//   vec2.h  ←  color.h / config.h
//           ←  map.h / item.h / player.h / npc.h
//           ←  renderer.h
//           ←  main.cpp
//
// 【C++ 知识点】
//   * 聚合类型（aggregate）：没有自定义构造函数、没有 private 成员，
//     所以可以写 Vec2{3, 4} 做聚合初始化，也可以写 Vec2 p{}; 全零初始化。
//   * 类内默认成员初始化器（= 0）：保证 Vec2 p; 不会是随机垃圾值。
//   * operator== 是**非成员函数**：这样左右两边都能隐式转换，写法更对称。
//   * 这些函数都加 inline：头文件里定义函数，不加 inline 会违反
//     单一定义规则（ODR）—— 多个 .cpp 都包含本文件时会链接冲突。
//   * 这里刻意**没有**定义 operator< ：因为"网格坐标谁在前"没有唯一
//     自然的答案，提供了反而容易被 std::map 之类误用。要用就显式写比较器。
// ============================================================================
#pragma once

#include <array>
#include <cstdlib>

namespace tk {

// 地图格坐标。约定：左上角是 (0,0)，x 向右增大，y 向下增大（跟终端行号一致）。
// 这个约定在 renderer 里很省事：屏幕行号就是 y，不用翻转。
struct Vec2 {
    int x = 0;
    int y = 0;
};

inline bool operator==(const Vec2& a, const Vec2& b) { return a.x == b.x && a.y == b.y; }
inline bool operator!=(const Vec2& a, const Vec2& b) { return !(a == b); }

// 只提供加法与减法两种运算。刻意不提供 * 和 /：
// "坐标乘以 2" 在网格语义下几乎总是写错了什么。
inline Vec2 operator+(const Vec2& a, const Vec2& b) { return Vec2{a.x + b.x, a.y + b.y}; }
inline Vec2 operator-(const Vec2& a, const Vec2& b) { return Vec2{a.x - b.x, a.y - b.y}; }

// 曼哈顿距离：|dx| + |dy|。
// 因为移动是四方向的（不能斜着走），这个值**恰好等于**两点间的最少步数。
inline int manhattan(const Vec2& a, const Vec2& b) {
    return std::abs(a.x - b.x) + std::abs(a.y - b.y);
}

// 统一四方向邻接表（上/下/左/右），供地图寻路、动物游荡、个体站位搜索共用，
// 保持确定性遍历顺序单一事实源。
inline constexpr std::array<Vec2, 4> kCardinalDirs{{{0, -1}, {0, 1}, {-1, 0}, {1, 0}}};

}  // namespace tk
