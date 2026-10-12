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
// 因为移动是四方向的（不能斜着走），这个值**恰好等于**两点间的最少步数，
// 所以它不只是"距离度量"，而是真正的"还要走几步"。
// 判断玩家与 NPC 是否贴身、物品离出生点多远，都用它。
inline int manhattan(const Vec2& a, const Vec2& b) {
    return std::abs(a.x - b.x) + std::abs(a.y - b.y);
}

// 切比雪夫距离：max(|dx|, |dy|)。
// 八方向移动时它才是"步数"，本项目用不到移动，只用来表达"方圆 N 格"。
inline int chebyshev(const Vec2& a, const Vec2& b) {
    const int dx = std::abs(a.x - b.x);
    const int dy = std::abs(a.y - b.y);
    return dx > dy ? dx : dy;
}

// 四方向。用 enum class 而不是裸 enum：
//   * 不会隐式转换成 int（Direction::Up == 0 编译不过，防止拿方向当数字算）；
//   * 名字不会泄漏到外层作用域（不会和别处的 Up 撞名）。
enum class Direction { None, Up, Down, Left, Right };

// 方向 → 坐标增量。Direction::None 返回 {0,0}，
// 这样调用方可以无脑 position + toOffset(dir)，不必先判空。
inline Vec2 toOffset(Direction d) {
    switch (d) {
        case Direction::Up:    return Vec2{0, -1};  // 屏幕上方 = y 减小
        case Direction::Down:  return Vec2{0, 1};
        case Direction::Left:  return Vec2{-1, 0};
        case Direction::Right: return Vec2{1, 0};
        case Direction::None:  break;
    }
    return Vec2{0, 0};
}

// 给日志和调试输出用的可读名字
inline const char* directionName(Direction d) {
    switch (d) {
        case Direction::Up:    return "Up";
        case Direction::Down:  return "Down";
        case Direction::Left:  return "Left";
        case Direction::Right: return "Right";
        case Direction::None:  break;
    }
    return "None";
}

}  // namespace tk
