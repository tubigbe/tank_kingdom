// ============================================================================
// resource.cpp —— 世界生态：唯一 id、血量、随机游荡、自然刷新（v3）
// ============================================================================
#include "resource.h"

#include <algorithm>
#include <array>

#include "fingerprint.h"
#include "map.h"

namespace tk {
namespace {

// 资源总表：顺序必须与 ResourceType 一致。
// Tree: hp=0 不可攻击，harvestTicks=6，产 1 Wood，静止。
// Cow 30hp/3肉/16tick；Sheep 20hp/2肉/12tick；Chicken 10hp/1肉/8tick。
constexpr std::array<ResourceInfo, kResourceTypeCount> kResourceTable = {{
    // name       glyph  color               maxHp  yield  harvest  move
    {"Tree",      'T',   Color::Green,           0,     1,     6,      0},
    {"Cow",       'C',   Color::Yellow,         30,     3,     0,     16},
    {"Sheep",     'S',   Color::BrightWhite,    20,     2,     0,     12},
    {"Chicken",   'k',   Color::BrightYellow,   10,     1,     0,      8},
}};

constexpr Vec2 kNeighborDirs[4] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};

std::size_t indexOf(ResourceType type) { return static_cast<std::size_t>(type); }

bool validType(ResourceType type) {
    return static_cast<int>(type) >= 0 && static_cast<int>(type) < kResourceTypeCount;
}

}  // namespace

const ResourceInfo& resourceInfo(ResourceType type) {
    const std::size_t i = indexOf(type);
    return kResourceTable[i < kResourceTable.size() ? i : 0];
}

bool resourceIsAnimal(ResourceType type) { return validType(type) && type != ResourceType::Tree; }

Resource ResourceField::makeResource(ResourceType type, const Vec2& position, SpawnOrigin origin) {
    const ResourceInfo& info = resourceInfo(type);
    Resource r;
    r.type = type;
    r.position = position;
    r.origin = origin;
    r.id = ++nextId_;
    r.hp = info.maxHp;
    r.moveCooldown = info.moveIntervalTicks;
    return r;
}

// ---------------------------------------------------------------------------
// 开局自然生成：只落 Floor + 世界实体不重叠；完全不管据点。
// ---------------------------------------------------------------------------
void ResourceField::spawn(const GameMap& map, const ResourceConfig& cfg, Rng& rng) {
    resources_.clear();
    respawnTimers_.fill(0);
    nextId_ = 0;

    for (int i = 0; i < kResourceTypeCount; ++i) {
        const ResourceType type = static_cast<ResourceType>(i);
        const ResourceSpeciesConfig& rule = cfg.of(i);
        const int want = std::min(std::max(0, rule.initialCount), std::max(0, rule.naturalCap));
        if (want <= 0) continue;

        std::vector<Vec2> candidates;
        for (const Vec2& p : map.walkableTiles()) {
            if (map.at(p) != Tile::Floor) continue;   // 只落普通平地
            if (at(p) != nullptr) continue;           // 世界实体层互斥
            candidates.push_back(p);
        }
        rng.shuffle(candidates);

        const int spacing = std::max(0, rule.minSpacing);
        auto tooClose = [&](const Vec2& p) {
            return std::any_of(resources_.begin(), resources_.end(), [&](const Resource& r) {
                return manhattan(r.position, p) < spacing;
            });
        };

        int placed = 0;
        for (const Vec2& p : candidates) {
            if (placed >= want) break;
            if (tooClose(p)) continue;
            resources_.push_back(makeResource(type, p, SpawnOrigin::Natural));
            ++placed;
        }
        // 数量是硬约束：间距只是偏好，第二轮只补仍未被占用的合法格。
        for (const Vec2& p : candidates) {
            if (placed >= want) break;
            if (at(p) != nullptr) continue;
            resources_.push_back(makeResource(type, p, SpawnOrigin::Natural));
            ++placed;
        }
    }
}

void ResourceField::spawn(const GameMap& map, const KingdomBase& /*base*/, const ResourceConfig& cfg,
                          Rng& rng) {
    // 旧签名兼容：据点层与世界生态层已解耦，base 不参与任何生成判定。
    spawn(map, cfg, rng);
}

bool ResourceField::add(ResourceType type, const Vec2& position, SpawnOrigin origin) {
    if (!validType(type)) return false;
    if (position.x < 0 || position.y < 0) return false;
    if (at(position) != nullptr) return false;
    resources_.push_back(makeResource(type, position, origin));
    return true;
}

// ---------------------------------------------------------------------------
// 定时自然刷新（⑥）：只认 Floor + 世界实体不重叠，不避开据点。
// ---------------------------------------------------------------------------
void ResourceField::tickRespawn(const GameMap& map, const ResourceConfig& cfg, Rng& rng) {
    for (int i = 0; i < kResourceTypeCount; ++i) {
        const ResourceType type = static_cast<ResourceType>(i);
        const ResourceSpeciesConfig& rule = cfg.of(i);
        const int cap = std::max(0, rule.naturalCap);
        const bool needsMore = countNatural(type) < cap;

        if (!needsMore || rule.respawnIntervalTicks <= 0) {
            respawnTimers_[static_cast<std::size_t>(i)] = 0;
            continue;
        }

        int& timer = respawnTimers_[static_cast<std::size_t>(i)];
        if (timer < rule.respawnIntervalTicks) ++timer;
        if (timer < rule.respawnIntervalTicks) continue;

        if (spawnNaturalOne(map, cfg, type, rng)) timer = 0;
    }
}

void ResourceField::tickRespawn(const GameMap& map, const KingdomBase& /*base*/,
                                const ResourceConfig& cfg, Rng& rng) {
    tickRespawn(map, cfg, rng);
}

bool ResourceField::spawnNaturalOne(const GameMap& map, const ResourceConfig& cfg,
                                    ResourceType type, Rng& rng) {
    std::vector<Vec2> candidates;
    for (const Vec2& p : map.walkableTiles()) {
        if (map.at(p) != Tile::Floor) continue;
        if (at(p) != nullptr) continue;
        candidates.push_back(p);
    }
    if (candidates.empty()) return false;

    rng.shuffle(candidates);
    const int spacing = std::max(0, cfg.of(static_cast<int>(type)).minSpacing);
    for (const Vec2& p : candidates) {
        bool tooClose = false;
        for (const Resource& r : resources_) {
            if (manhattan(r.position, p) < spacing) {
                tooClose = true;
                break;
            }
        }
        if (tooClose) continue;
        resources_.push_back(makeResource(type, p, SpawnOrigin::Natural));
        return true;
    }
    resources_.push_back(makeResource(type, candidates.front(), SpawnOrigin::Natural));
    return true;
}

// ---------------------------------------------------------------------------
// 动物随机游荡（⑥）：纯 tick + 传入 Rng；不逃跑、不避开据点。
// 合法选项 = 原地不动 + 四邻中可以踏入的 Floor 空格；无合法邻格时原地不动。
// 顺序遍历 resources_（生成/刷新决定唯一顺序），原地更新位置，天然不重叠。
// ---------------------------------------------------------------------------
void ResourceField::tickWander(const GameMap& map, Rng& rng) {
    for (Resource& r : resources_) {
        const ResourceInfo& info = resourceInfo(r.type);
        if (!resourceIsAnimal(r.type) || info.moveIntervalTicks <= 0) continue;

        if (r.moveCooldown > 0) --r.moveCooldown;
        if (r.moveCooldown > 0) continue;
        r.moveCooldown = info.moveIntervalTicks;

        std::vector<Vec2> choices;
        choices.reserve(5);
        choices.push_back(r.position);  // 允许不动
        for (const Vec2& d : kNeighborDirs) {
            const Vec2 next = r.position + d;
            if (map.at(next) != Tile::Floor) continue;  // 不进墙/水/矿/越界
            if (at(next) != nullptr) continue;          // 不与其他世界实体重叠
            choices.push_back(next);
        }
        const std::size_t chosen = rng.pick(choices.size());
        r.position = choices[chosen];
    }
}

// ---------------------------------------------------------------------------
// 查询
// ---------------------------------------------------------------------------
int ResourceField::countNatural(ResourceType type) const {
    return static_cast<int>(std::count_if(resources_.begin(), resources_.end(),
                                          [&](const Resource& r) {
                                              return r.type == type &&
                                                     r.origin == SpawnOrigin::Natural;
                                          }));
}

int ResourceField::countType(ResourceType type) const {
    return static_cast<int>(std::count_if(resources_.begin(), resources_.end(),
                                          [&](const Resource& r) { return r.type == type; }));
}

int ResourceField::respawnTimerTicks(ResourceType type) const {
    return validType(type) ? respawnTimers_[indexOf(type)] : 0;
}

const Resource* ResourceField::at(const Vec2& p) const {
    for (const Resource& r : resources_) {
        if (r.position == p) return &r;
    }
    return nullptr;
}

const Resource* ResourceField::findById(std::uint64_t id) const {
    if (id == 0) return nullptr;
    for (const Resource& r : resources_) {
        if (r.id == id) return &r;
    }
    return nullptr;
}

const Resource* ResourceField::nearestOf(const Vec2& from, ResourceType type) const {
    const Resource* best = nullptr;
    int bestDist = 0;
    for (const Resource& r : resources_) {
        if (r.type != type) continue;
        const int d = manhattan(r.position, from);
        if (best == nullptr || d < bestDist) {
            best = &r;
            bestDist = d;
        }
    }
    return best;
}

const Resource* ResourceField::nearestOf(const Vec2& from, ResourceType type,
                                         const std::vector<Vec2>& excluded) const {
    const Resource* best = nullptr;
    int bestDist = 0;
    for (const Resource& r : resources_) {
        if (r.type != type) continue;
        if (std::find(excluded.begin(), excluded.end(), r.position) != excluded.end()) continue;
        const int d = manhattan(r.position, from);
        if (best == nullptr || d < bestDist) {
            best = &r;
            bestDist = d;
        }
    }
    return best;
}

const Resource* ResourceField::nearest(const Vec2& from) const {
    return nearestOf(from, ResourceType::Tree);
}

bool ResourceField::removeAt(const Vec2& p) {
    const auto it = std::find_if(resources_.begin(), resources_.end(),
                                 [&p](const Resource& r) { return r.position == p; });
    if (it == resources_.end()) return false;
    resources_.erase(it);
    return true;
}

bool ResourceField::removeById(std::uint64_t id) {
    if (id == 0) return false;
    const auto it = std::find_if(resources_.begin(), resources_.end(),
                                 [id](const Resource& r) { return r.id == id; });
    if (it == resources_.end()) return false;
    resources_.erase(it);
    return true;
}

bool ResourceField::damageById(std::uint64_t id, int damage, int& outYield) {
    outYield = 0;
    if (id == 0) return false;
    for (auto it = resources_.begin(); it != resources_.end(); ++it) {
        if (it->id != id) continue;
        const ResourceInfo& info = resourceInfo(it->type);
        if (!resourceIsAnimal(it->type) || info.maxHp <= 0 || it->hp <= 0) return false;
        const int dealt = std::max(0, damage);
        it->hp = std::max(0, it->hp - dealt);
        if (it->hp <= 0) {
            outYield = info.yieldAmount;
            resources_.erase(it);  // id 永不回收；nextId_ 只增不减
        }
        return true;
    }
    return false;
}

void ResourceField::mixInto(Fingerprint& fp) const {
    fp.mix(static_cast<int>(respawnTimers_.size()));
    for (int timer : respawnTimers_) fp.mix(timer);
    fp.mix(nextId_);

    fp.mix(static_cast<int>(resources_.size()));
    for (const Resource& r : resources_) {
        fp.mix(r.id);
        fp.mix(r.position.x);
        fp.mix(r.position.y);
        fp.mix(static_cast<int>(r.type));
        fp.mix(static_cast<int>(r.origin));
        fp.mix(r.hp);
        fp.mix(r.moveCooldown);
    }
}

}  // namespace tk
