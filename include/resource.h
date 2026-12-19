// ============================================================================
// resource.h —— 世界生态（继续使用 ResourceField，不改名）
// ----------------------------------------------------------------------------
// 生态里有四种资源：Tree(T) / Cow(C) / Sheep(S) / Chicken(k)。
// 只有树会被伐木工采集；牛、羊、鸡当前全部静止，也不参与任何采集目标。
//
// 【来源标记：SpawnOrigin】
//   Natural  —— 自然生成的生态，占用 naturalCap；
//   Kingdom  —— 未来王国自己种下的（例如人工林），不占自然上限。
// 自然刷新器只数 type==X && origin==Natural 的实例：countNatural(type) < cap。
//
// 【生成约束】
// 自然生成/刷新只落在 Tile::Floor：不落 Wall/Water/Ore，不进王国据点
// 3x3，不与其他实体（任意物种）重叠。数量是约束，minSpacing 是偏好：
// 先按间距挑，凑不够再放宽间距补齐。
//
// 【刷新计时器】
// 每种资源一个纯 tick 计数器（respawnTimers_）。低于自然上限时累加，
// 到 respawnIntervalTicks 尝试补一个 Natural 实例；成功则清零，满额也清零。
// 计时器与所有实例的 position/type/origin 全部折进 mixInto()。
// ============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <vector>

#include "color.h"
#include "config.h"
#include "rng.h"
#include "vec2.h"

namespace tk {

class GameMap;
struct KingdomBase;
class Fingerprint;

enum class ResourceType {
    Tree,     // 树：可被伐木，产木材
    Cow,      // 牛：当前静止
    Sheep,    // 羊：当前静止
    Chicken,  // 鸡：当前静止
};

enum class SpawnOrigin {
    Natural,  // 自然生态，计入自然上限
    Kingdom,  // 王国培育，不占自然上限
};

// 一种资源的全部静态属性（数据驱动：加物种主要改枚举 + 这张表 + 配置）。
struct ResourceInfo {
    const char* name;
    char glyph;        // 地图上的 1 列符号
    Color color;
    int yieldAmount;   // 砍倒后获得多少木材；动物为 0（不可采集）
    int harvestTicks;  // 砍倒需要多少 tick；动物为 0
};

// 与 ResourceType 的项数一致；config.h 的 species 数组长度由 static_assert 对齐。
constexpr int kResourceTypeCount = 4;
static_assert(kResourceTypeCount == kResourceSpeciesSlots,
              "ResourceConfig::species 必须为每个 ResourceType 各留一项");

const ResourceInfo& resourceInfo(ResourceType type);

// 场景里实际存在的一份生态实体
struct Resource {
    ResourceType type = ResourceType::Tree;
    Vec2 position;
    SpawnOrigin origin = SpawnOrigin::Natural;
};

// ---------------------------------------------------------------------------
// 资源场地：持有全部生态实体与自然刷新计时器，对外只读查询 + 受控变更
// ---------------------------------------------------------------------------
class ResourceField {
public:
    // 开局自然生成。带 base 的重载会避开该据点；三参数重载为兼容旧调用，
    // 以地图中心半径 1 的默认 3x3 作为保护区。
    void spawn(const GameMap& map, const ResourceConfig& cfg, Rng& rng);
    void spawn(const GameMap& map, const KingdomBase& base, const ResourceConfig& cfg, Rng& rng);

    // 直接放入一个实例（供王国种树等使用）。若该格已有任意实体则失败。
    // origin 显式传入：Kingdom 实例不计入 countNatural()，也不占自然上限。
    bool add(ResourceType type, const Vec2& position, SpawnOrigin origin = SpawnOrigin::Natural);

    // ⑥ 结算段的自然刷新：只补 type 的自然数低于 naturalCap 的物种，
    // 每物种独立计时，到期尝试在合法 Floor 格生成一个 Natural 实例。
    // 纯 tick 计数 + 传入的 Rng；计时器属于 ResourceField 状态并进指纹。
    void tickRespawn(const GameMap& map, const KingdomBase& base, const ResourceConfig& cfg,
                     Rng& rng);

    const std::vector<Resource>& all() const { return resources_; }
    std::size_t count() const { return resources_.size(); }
    bool empty() const { return resources_.empty(); }

    // 只数自然来源的指定物种（Kingdom 来源不计）。
    int countNatural(ResourceType type) const;
    // 数指定物种的全部来源（含 Kingdom），主要供测试/调试。
    int countType(ResourceType type) const;
    // 当前自然刷新计时器读数（观测/自检用）。
    int respawnTimerTicks(ResourceType type) const;

    const Resource* at(const Vec2& p) const;

    // 离 from 最近的指定物种；平局先遇到的赢（生成顺序确定 => 结果确定）。
    const Resource* nearestOf(const Vec2& from, ResourceType type) const;

    // 带排除名单的版本：跳过位于 excluded 的候选（队友已锁定的目标）。
    // 若所有候选都被排除则返回 nullptr，由调用方决定是否复用最后一棵。
    const Resource* nearestOf(const Vec2& from, ResourceType type,
                              const std::vector<Vec2>& excluded) const;

    // 旧接口：等价于 nearestOf(from, ResourceType::Tree)。
    const Resource* nearest(const Vec2& from) const;

    // 采掉某一格的资源（任意物种）。返回是否真的移除了。
    bool removeAt(const Vec2& p);

    // 全部状态进指纹：刷新计时器数组 + 实例数量 + 每项 position/type/origin。
    void mixInto(Fingerprint& fp) const;

private:
    bool spawnNaturalOne(const GameMap& map, const KingdomBase& base, const ResourceConfig& cfg,
                         ResourceType type, Rng& rng);

    std::vector<Resource> resources_;
    std::array<int, kResourceTypeCount> respawnTimers_{};
};

}  // namespace tk
