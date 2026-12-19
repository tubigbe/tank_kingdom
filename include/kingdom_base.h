// ============================================================================
// kingdom_base.h —— 王国据点：任意 width x height 的空间值对象（v3）
// ----------------------------------------------------------------------------
// 不再用只能表达奇数的 radius；改为矩形宽高：
//   minX = center.x - width/2,  maxX = minX + width - 1
//   minY = center.y - height/2, maxY = minY + height - 1
// 默认 level=1,width=10,height=10；center=(25,25) -> [20..29] x [20..29] 共 100 格。
// width/height 允许任意正整数，为将来随等级扩大据点留扩展口。
//
// 只描述"地盘形状"，仍是最底层值对象：王国控制器持有权威副本，个体层用来
// 判断是否在据点内同步命令/交货；世界生态（resource/map）不再依赖它。
// ============================================================================
#pragma once

#include "config.h"
#include "fingerprint.h"
#include "vec2.h"

namespace tk {

struct KingdomBase {
    Vec2 center{};
    int level = 1;
    int width = kDefaultBaseWidth;    // 默认 10
    int height = kDefaultBaseHeight;  // 默认 10

    int minX() const { return center.x - width / 2; }
    int maxX() const { return minX() + width - 1; }
    int minY() const { return center.y - height / 2; }
    int maxY() const { return minY() + height - 1; }

    // 点 p 是否落在据点矩形内（闭区间）。空尺寸永远不包含任何格。
    bool contains(const Vec2& p) const {
        if (width <= 0 || height <= 0) return false;
        return p.x >= minX() && p.x <= maxX() && p.y >= minY() && p.y <= maxY();
    }

    // 所有行为状态进指纹：中心、等级、宽高。
    void mixInto(Fingerprint& fp) const {
        fp.mix(center.x);
        fp.mix(center.y);
        fp.mix(level);
        fp.mix(width);
        fp.mix(height);
    }
};

}  // namespace tk
