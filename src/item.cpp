// ============================================================================
// item.cpp —— 物品表与随机选点生成
// ============================================================================
#include "item.h"

#include <algorithm>
#include <array>

#include "map.h"

namespace tk {
namespace {  // 匿名命名空间：里面的一切只在本文件可见，相当于 private 的"文件级"

// ---------------------------------------------------------------------------
// 物品总表。这就是"加一种新物品只需要改两处"里的第二处。
//
// std::array 而不是 C 数组：可以被赋值、可以 .size()、传入函数不会退化成指针。
// constexpr 让它编译期就确定，运行时直接躺在只读段。
//
// 注意枚举值顺序必须和表的下标一一对应 —— 这是表驱动代码**唯一**的脆弱点。
// 下面 indexOf() 里有一道防御：越界就回落到第 0 项，而不是读越界内存。
// 真实项目里更稳的做法是让每个枚举值显式等于自己的下标（Coin = 0, Ammo = 1…），
// 并在 verify 自检里断言"表长 == 枚举个数"。
// ---------------------------------------------------------------------------
constexpr std::array<ItemInfo, 3> kItemTable = {{
    // name      glyph  color                 effect              min  max  weight
    {"Coin",     '$',  Color::BrightYellow,  ItemEffect::Score,    5,  15,   50},
    {"Ammo",     '*',  Color::BrightCyan,    ItemEffect::Score,   15,  30,   25},
    {"Medkit",   '+',  Color::BrightGreen,   ItemEffect::Heal,    15,  30,   25},
}};

std::size_t indexOf(ItemType type) { return static_cast<std::size_t>(type); }

// 按权重抽一种物品。
// 做法：把权重累加成总权重，抽一个 [1, total] 的数，然后依次减各权重，
// 第一次减到 <= 0 的那一项就是结果。这是"轮盘赌选择"的最简形式。
ItemType rollType(Rng& rng) {
    int total = 0;
    for (const ItemInfo& info : kItemTable) total += info.weight;

    int pick = rng.range(1, total > 0 ? total : 1);
    for (std::size_t i = 0; i < kItemTable.size(); ++i) {
        pick -= kItemTable[i].weight;
        if (pick <= 0) return static_cast<ItemType>(i);
    }
    return ItemType::Coin;  // 权重全为 0 时的兜底
}

Item makeRandomItem(const Vec2& position, Rng& rng) {
    const ItemType type = rollType(rng);
    const ItemInfo& info = itemInfo(type);

    Item item;
    item.type = type;
    item.position = position;
    item.value = rng.range(info.minValue, info.maxValue);  // 每个实例的数值都不同
    return item;
}

// 判断某个坐标是否已经在已选中的物品里
bool alreadyChosen(const std::vector<Item>& items, const Vec2& p) {
    return std::any_of(items.begin(), items.end(),
                       [&p](const Item& it) { return it.position == p; });
}

}  // namespace

const ItemInfo& itemInfo(ItemType type) {
    const std::size_t i = indexOf(type);
    // 越界兜底：宁可显示成金币，也不要读越界内存（那是未定义行为，可能崩可能静默出错）
    return kItemTable[i < kItemTable.size() ? i : 0];
}

const char* itemEffectName(ItemEffect effect) {
    return effect == ItemEffect::Heal ? "Heal" : "Score";
}

// ---------------------------------------------------------------------------
// 随机选点生成
//
// 三步走：
//   1) 筛出所有合法候选格（可通行、离 avoid 够远、没被占）
//   2) 打乱候选顺序，贪心地挑"彼此间距 >= minSpacing"的
//   3) 如果地图太挤没挑够，第二轮放宽间距限制，把数量补齐
//
// 为什么要第 3 步：物品数量是游戏规则的一部分（"随机 2~3 个"），
// 不能因为地图随机长成什么样就变成 0 个。规则要硬，间距只是偏好。
// 这就是"约束"和"偏好"必须分开处理的典型例子 —— 混在一起写，
// 就会出现"偶尔一局一个物品都没有"这种极难复现的怪局。
// ---------------------------------------------------------------------------
std::vector<Item> spawnItems(const GameMap& map, const ItemSpawnRequest& request,
                             const ItemConfig& cfg, Rng& rng) {
    // ---- 第 1 步：收集候选格 ----
    std::vector<Vec2> candidates;
    for (const Vec2& p : map.walkableTiles()) {
        if (request.minDistanceFromAvoid > 0 &&
            manhattan(p, request.avoid) < request.minDistanceFromAvoid) {
            continue;  // 太靠近出生点，玩家一睁眼就捡到，没意思
        }
        const bool blocked =
            std::any_of(request.occupied.begin(), request.occupied.end(),
                        [&p](const Vec2& o) { return o == p; });
        if (!blocked) candidates.push_back(p);
    }

    // 洗牌而不是"每次随机取一个下标"：洗牌保证不会重复取到同一格。
    // （Little Kingdom 项目踩过这个坑：批量随机取点不去重 → 全落在同一格。）
    rng.shuffle(candidates);

    const int want = std::max(0, std::min(request.count, static_cast<int>(candidates.size())));
    std::vector<Item> chosen;
    chosen.reserve(static_cast<std::size_t>(want));

    // ---- 第 2 步：带间距约束地挑 ----
    for (const Vec2& p : candidates) {
        if (static_cast<int>(chosen.size()) >= want) break;

        // Lambda 捕获 [&] 是"按引用捕获用到的外部变量"。
        // 这里捕获了 chosen 和 cfg，闭包体里直接当普通变量用。
        const bool tooClose = std::any_of(chosen.begin(), chosen.end(), [&](const Item& it) {
            return manhattan(it.position, p) < cfg.minSpacing;
        });
        if (tooClose) continue;

        chosen.push_back(makeRandomItem(p, rng));
    }

    // ---- 第 3 步：放宽间距，把数量补齐 ----
    // 这一轮不再看间距，所以它一定会填满 want 个（候选够的话）。
    for (const Vec2& p : candidates) {
        if (static_cast<int>(chosen.size()) >= want) break;
        if (alreadyChosen(chosen, p)) continue;
        chosen.push_back(makeRandomItem(p, rng));
    }

    return chosen;
}

}  // namespace tk
