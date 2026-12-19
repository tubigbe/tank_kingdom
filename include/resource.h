// ============================================================================
// resource.h —— 世界生态（继续使用 ResourceField，不改名；v3）
// ----------------------------------------------------------------------------
// 四种资源：Tree(T) / Cow(C) / Sheep(S) / Chicken(k)。
// 每个实例有确定性唯一 id（ResourceField::nextId_ 单调递增，开局归零后重新分配），
// 行为状态 hp / moveCooldown 全部进指纹。
//
// 【世界实体层规则（与王国据点层完全解耦）】
//   * 初始生成、自然刷新、动物游荡只看 Tile::Floor + 世界实体层内部不重叠；
//     不再因为 base.contains(p) 屏蔽，也不再有 spawn 邻近距离限制。
//   * 王国实体可以与世界实体同格（跨层允许）；世界实体之间绝不同格。
//   * 生成/刷新保留 SpawnOrigin::Natural / Kingdom 各自语义与 naturalCap。
//
// 【动物】Cow/Sheep/Chicken 有 maxHp 与 moveIntervalTicks；开局 hp=maxHp，
// moveCooldown=moveIntervalTicks。ResourceField::tickWander 在 ⑥ 结算段调用：
// 每 tick 倒计时；到 0 时重置为该物种间隔，从"原地不动 + 四邻合法 Floor 空位"
// 中用 Game::rng 随机选一个结果（合法邻格为空则原地不动）。没有逃跑 AI。
// Tree 是静止可砍对象：maxHp=0 不可被攻击，harvestTicks=6。
//
// 【受伤/击杀】damageById(id,damage,outYield)：命中扣血；hp<=0 立即移除动物，
// outYield 返回该物种产肉量（Cow 3 / Sheep 2 / Chicken 1），否则 outYield=0。
// ============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "color.h"
#include "config.h"
#include "rng.h"
#include "vec2.h"

namespace tk {

class GameMap;
struct KingdomBase;  // 仅为旧签名兼容重载：参数被忽略
class Fingerprint;

enum class ResourceType {
    Tree,     // 树：可被伐木工砍倒，产木材；hp=0 不可攻击
    Cow,      // 牛：30 hp，掉 3 肉，每 16 tick 游荡
    Sheep,    // 羊：20 hp，掉 2 肉，每 12 tick 游荡
    Chicken,  // 鸡：10 hp，掉 1 肉，每 8 tick 游荡
};

enum class SpawnOrigin {
    Natural,  // 自然生态，计入自然上限
    Kingdom,  // 王国培育，不占自然上限
};

// 资源静态属性表（加物种 = 枚举 + 此表 + 配置）。
struct ResourceInfo {
    const char* name;
    char glyph;
    Color color;
    int maxHp;             // 动物开局血量；Tree = 0 表示不可攻击
    int yieldAmount;       // 砍倒/击杀后的产量：Wood 1；Meat 3/2/1
    int harvestTicks;      // Tree 砍倒耗时 6；动物 0
    int moveIntervalTicks; // 游荡间隔：Tree 0（静止）；16/12/8
};

constexpr int kResourceTypeCount = 4;
static_assert(kResourceTypeCount == kResourceSpeciesSlots,
              "ResourceConfig::species 必须为每个 ResourceType 各留一项");

const ResourceInfo& resourceInfo(ResourceType type);
bool resourceIsAnimal(ResourceType type);

// 场景里实际存在的一份世界生态实体。
struct Resource {
    ResourceType type = ResourceType::Tree;
    Vec2 position;
    SpawnOrigin origin = SpawnOrigin::Natural;
    std::uint64_t id = 0;  // 确定性唯一 EntityId（>0）
    int hp = 0;            // 动物当前血量；Tree 恒 0
    int moveCooldown = 0;  // 纯 tick 游荡倒计时；Tree 恒 0
};

// ---------------------------------------------------------------------------
// 资源场地：持有全部生态实体、自然刷新计时器与 id 分配器。
// ---------------------------------------------------------------------------
class ResourceField {
public:
    // 开局自然生成：只落 Tile::Floor 且世界实体层无重叠（不避开王国据点）。
    void spawn(const GameMap& map, const ResourceConfig& cfg, Rng& rng);
    // 旧签名兼容重载：base 被完全忽略，仅转调无 base 版本。
    void spawn(const GameMap& map, const KingdomBase& base, const ResourceConfig& cfg, Rng& rng);

    // 直接放入一个实例（王国种树等）。该格已有任意世界实体则失败。
    // 自动分配 id/初始血量/游荡冷却；origin=Kingdom 不占自然上限。
    bool add(ResourceType type, const Vec2& position, SpawnOrigin origin = SpawnOrigin::Natural);

    // ⑥ 自然刷新：只补自然数低于 naturalCap 的物种，每物种独立计时。
    // 候选只检查 Tile::Floor 且无世界实体重叠（不避开据点，也不看王国实体）。
    void tickRespawn(const GameMap& map, const ResourceConfig& cfg, Rng& rng);
    // 旧签名兼容重载：base 被完全忽略。
    void tickRespawn(const GameMap& map, const KingdomBase& base, const ResourceConfig& cfg,
                     Rng& rng);

    // ⑥ 动物随机游荡（纯 tick + 传入的 Rng，不逃跑、不避开据点）。
    void tickWander(const GameMap& map, Rng& rng);

    const std::vector<Resource>& all() const { return resources_; }
    std::size_t count() const { return resources_.size(); }
    bool empty() const { return resources_.empty(); }

    int countNatural(ResourceType type) const;
    int countType(ResourceType type) const;
    int respawnTimerTicks(ResourceType type) const;
    std::uint64_t nextId() const { return nextId_; }

    const Resource* at(const Vec2& p) const;
    const Resource* findById(std::uint64_t id) const;

    const Resource* nearestOf(const Vec2& from, ResourceType type) const;
    const Resource* nearestOf(const Vec2& from, ResourceType type,
                              const std::vector<Vec2>& excluded) const;
    const Resource* nearest(const Vec2& from) const;

    // 移除：按坐标 / 按唯一 id（找到即移除，返回是否真的移除了）。
    bool removeAt(const Vec2& p);
    bool removeById(std::uint64_t id);

    // 对指定 id 的动物造成伤害；命中返回 true 并扣血。hp<=0 时移除该动物并把
    // outYield 设为该物种产肉量（1/2/3）；未击杀 outYield=0；找不到/不是动物返回 false。
    bool damageById(std::uint64_t id, int damage, int& outYield);

    // 全部状态进指纹：计时器、nextId_、实例数、每项 id/position/type/origin/hp/moveCooldown。
    void mixInto(Fingerprint& fp) const;

private:
    Resource makeResource(ResourceType type, const Vec2& position, SpawnOrigin origin);
    bool spawnNaturalOne(const GameMap& map, const ResourceConfig& cfg, ResourceType type,
                         Rng& rng);

    std::vector<Resource> resources_;
    std::array<int, kResourceTypeCount> respawnTimers_{};
    std::uint64_t nextId_ = 0;
};

}  // namespace tk
