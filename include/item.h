// ============================================================================
// item.h —— 物品：类型表 + 随机选点生成
// ----------------------------------------------------------------------------
// 【加一种新物品要动几处？答案：两处。】
//   1. ItemType 加一个枚举值；
//   2. itemInfo() 的表里加一行。
// 别的地方（渲染、拾取结算、随机抽取）全部自动适配 —— 因为它们都只查询
// itemInfo()，从来不写 switch(type)。这条纪律叫"数据驱动"：
// 把"每种物品长什么样"变成数据，而不是散在代码里的分支。
//
// 反例（不要这么写）：
//     if (type == ItemType::Coin)      color = Yellow;
//     else if (type == ItemType::Ammo) color = Cyan;
// 这种写法加第三种物品时，你得搜遍全项目找有多少处 if。
//
// 【C++ 知识点】
//   * ItemInfo 是 POD（平凡可拷贝的纯数据），表可以做成 constexpr 数组，
//     编译期就躺在只读段里，运行时零初始化成本；
//   * 返回 const ItemInfo& 而不是 ItemInfo：避免每次查询都拷一份结构体；
//   * ItemSpawnRequest 把 4 个参数打包成一个结构体，
//     这样调用点写的是 request.count = 3 而不是一堆位置参数 —— 位置参数
//     一多，{3, spawn, 5} 和 {3, 5, spawn} 编译器都拦不住。
// ============================================================================
#pragma once

#include <vector>

#include "color.h"
#include "config.h"
#include "rng.h"
#include "vec2.h"

namespace tk {

class GameMap;  // 前置声明：这里只需要"有这么一个类型"，不需要它的定义。
                // 好处是 item.h 不必包含 map.h，编译依赖少了，改 map.h
                // 不会牵连所有包含 item.h 的文件重新编译。

enum class ItemType {
    Coin,    // 金币：加分
    Ammo,    // 弹药：加更多分
    Medkit,  // 医疗包：回血
};

// 拿起来之后作用在玩家的哪个属性上
enum class ItemEffect { Score, Heal };

// 一种物品的全部静态属性。改数值、改颜色、改权重都在这张表里。
struct ItemInfo {
    const char* name;   // 显示名（HUD 消息里用）
    char glyph;         // 地图上的符号，必须是 1 个字符宽
    Color color;        // 渲染颜色
    ItemEffect effect;  // 作用目标
    int minValue;       // 数值下限（分或血量）
    int maxValue;       // 数值上限
    int weight;         // 随机抽取权重，不必和为 100
};

// 查询物品表。传非法枚举值时会回落到第 0 项而不是崩 —— 表驱动的常见兜底。
const ItemInfo& itemInfo(ItemType type);

const char* itemEffectName(ItemEffect effect);

// 地图上实际存在的一个物品实例
struct Item {
    ItemType type = ItemType::Coin;
    Vec2 position;
    int value = 0;  // 分数增量或回血量，具体看 itemInfo(type).effect
};

// 一次生成请求。
// 打包成结构体的另一个好处：以后加参数（比如"物品不能在 NPC 巡逻路线上"）
// 不用改所有调用点的参数列表。
struct ItemSpawnRequest {
    int count = 3;                  // 要生成几个
    Vec2 avoid{};                   // 要躲开的位置（一般传玩家出生点）
    int minDistanceFromAvoid = 0;   // 与 avoid 的最小曼哈顿距离；<=0 表示不限制
    std::vector<Vec2> occupied;     // 已经被占用的格子（比如 NPC 站位）
};

// 在地图的随机可通行格上生成 count 个物品。
//
// 参数里的 cfg 提供 minSpacing（物品之间尽量保持的距离）。
// 注意"尽量"：地图小的时候凑不够数量，会自动放宽间距，保证数量达标 ——
// 见 item.cpp 里的两轮挑选。
std::vector<Item> spawnItems(const GameMap& map, const ItemSpawnRequest& request,
                             const ItemConfig& cfg, Rng& rng);

}  // namespace tk
