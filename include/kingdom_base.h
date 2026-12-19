// ============================================================================
// kingdom_base.h —— 王国据点：一个只描述"家在哪、范围多大"的空间值对象
// ----------------------------------------------------------------------------
// 【为什么单独成一个头文件】
// 据点范围同时被三处需要：
//   * 王国层：维护 center / level / radius；
//   * 个体层：每 tick 判断自己是否在据点内（决定是否刷新 heldOrder_）；
//   * 生态层：自然刷新绝不把树/动物刷进据点，交货也以"踏入范围"为准。
// 如果把它塞进 kingdom.h（王国控制器），个体层和生态层就要反过来包含上层，
// 依赖方向会打结。把它降成最底层的值对象后，三方都只依赖"地盘形状"，
// 不依赖王国如何做决定。控制器仍然只有一个：Kingdom 持有权威副本。
//
// 【范围定义】
// 切比雪夫距离 max(|dx|, |dy|) <= radius。radius = 1 => 3x3。
// 用 radius 而不是写死 1，是为将来王国升级扩大据点留的口子。
// ============================================================================
#pragma once

#include "vec2.h"

namespace tk {

struct KingdomBase {
    Vec2 center{};
    int level = 1;
    int radius = 1;

    // 点 p 是否落在据点范围内（切比雪夫距离）。
    bool contains(const Vec2& p) const {
        return radius >= 0 && chebyshev(center, p) <= radius;
    }

    // 边长：radius=1 -> 3；用于面板显示 "3x3"。
    int sideLength() const { return radius >= 0 ? radius * 2 + 1 : 0; }
};

}  // namespace tk
