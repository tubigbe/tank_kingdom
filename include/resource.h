// ============================================================================
// resource.h —— 地图上可采集的资源（现在只有树）
// ----------------------------------------------------------------------------
// 【加一种新资源要改几处？答案：两处。】
//   1. ResourceType 加一个枚举值
//   2. resourceInfo() 的表里加一行
// 别的地方（渲染、采集、生成）全部自动适配，因为它们只查表，从不写
// switch(type)。这条纪律叫**数据驱动**，是对"不要硬编码"最实际的回答。
//
// 判据始终是那一句：**加一种新东西，要改几个地方？** 改一处 = 好。
//
// 【为什么资源是个"场地"而不是散在各处的变量】
// ResourceField 持有全部资源，对外只给只读查询 + 一个"砍掉"的动作。
// 这样"地图上有几棵树"只有一个权威副本。如果让每个居民自己记着
// "我看到的那棵树还在不在"，就会出现"两个居民对同一棵树的状态判断不一致"
// —— 这类 bug 盯着任何一方看都是对的，极难查。
// ============================================================================
#pragma once

#include <cstddef>
#include <vector>

#include "color.h"
#include "config.h"
#include "rng.h"
#include "vec2.h"

namespace tk {

class GameMap;   // 前置声明：这里只需要"有这么一个类型"，不必包含 map.h
class Fingerprint;

enum class ResourceType {
    Tree,  // 树：砍倒产出木材
};

// 一种资源的全部静态属性。改数值、改颜色、改产出都在这张表里。
struct ResourceInfo {
    const char* name;
    char glyph;          // 地图上的符号，必须是 1 个字符宽
    Color color;
    int yieldAmount;     // 采集完给多少产出
    int harvestTicks;    // 采集要几 tick
    int spawnWeight;     // 生成时的抽取权重
};

// 资源表的项数。verify 里有一条断言盯着它和 ResourceType 的个数一致 ——
// 表驱动的代码只有一个脆弱点：枚举加了、表忘了加，那会静默串味。
constexpr int kResourceTypeCount = 1;

const ResourceInfo& resourceInfo(ResourceType type);

// 场景里实际存在的一份资源
struct Resource {
    ResourceType type = ResourceType::Tree;
    Vec2 position;
};

// ---------------------------------------------------------------------------
// 资源场地：持有全部资源，对外只读 + 一个采集动作
// ---------------------------------------------------------------------------
class ResourceField {
public:
    // 在地图上随机撒资源。
    // 算法和物品生成是同一套：筛候选格 → 洗牌 → 间距优先 → 数量兜底。
    void spawn(const GameMap& map, const ResourceConfig& cfg, Rng& rng);

    const std::vector<Resource>& all() const { return resources_; }
    std::size_t count() const { return resources_.size(); }
    bool empty() const { return resources_.empty(); }

    // 这一格上有什么？（没有就返回 nullptr）
    const Resource* at(const Vec2& p) const;

    // 离 from 最近的一份资源，没有就返回 nullptr。
    //
    // ⚠ 这里用的是**曼哈顿距离**，不是"真的走几步"。
    //    有墙的时候两者不一样：直线 3 格，中间隔着墙，可能实际要绕 15 格。
    //    v1 先用曼哈顿（便宜、够用），将来要"真的最近"，
    //    把 findPath(...).size() 拿来比就行 —— 接口不用改，换个实现。
    //
    // 平局规则：先遇到的赢（严格小于才替换）。因为生成顺序是确定的，
    // 所以"两棵树一样近时选哪棵"也是确定的 —— 这是可复现性的一部分。
    const Resource* nearest(const Vec2& from) const;

    // 采掉某一格的资源。返回是否真的采到了。
    bool removeAt(const Vec2& p);

    // 把全部状态折进指纹（数量 + 每一个的位置与类型）。
    // 顺序也要稳定：资源是按生成顺序存的，删一个只是后面的前移，
    // 相对顺序不变，所以遍历顺序也就确定。
    void mixInto(Fingerprint& fp) const;

private:
    std::vector<Resource> resources_;
};

}  // namespace tk
