// ============================================================================
// resource.cpp —— 四物种生态、自然上限与定时刷新
// ============================================================================
#include "resource.h"

#include <algorithm>
#include <array>

#include "fingerprint.h"
#include "kingdom_base.h"
#include "map.h"

namespace tk {
namespace {

// ---------------------------------------------------------------------------
// 资源总表：加物种 = 枚举加一项 + 这张表加一行（+ config 默认参数一行）。
// 牛/羊/鸡当前不参与采集：yield=0, harvestTicks=0，且永远静止。
// ---------------------------------------------------------------------------
constexpr std::array<ResourceInfo, kResourceTypeCount> kResourceTable = {{
    // name       glyph  color               yield  harvestTicks
    {"Tree",      'T',   Color::Green,          1,            6},
    {"Cow",       'C',   Color::Yellow,         0,            0},
    {"Sheep",     'S',   Color::BrightWhite,    0,            0},
    {"Chicken",   'k',   Color::BrightYellow,   0,            0},
}};

std::size_t indexOf(ResourceType type) { return static_cast<std::size_t>(type); }

bool validType(ResourceType type) {
    return static_cast<int>(type) >= 0 && static_cast<int>(type) < kResourceTypeCount;
}

}  // namespace

const ResourceInfo& resourceInfo(ResourceType type) {
    const std::size_t i = indexOf(type);
    // 越界兜底：宁可显示成第 0 项，也不读越界内存。
    return kResourceTable[i < kResourceTable.size() ? i : 0];
}

// ---------------------------------------------------------------------------
// 开局自然生成
// ---------------------------------------------------------------------------
void ResourceField::spawn(const GameMap& map, const ResourceConfig& cfg, Rng& rng) {
    KingdomBase defaultBase;
    defaultBase.center = map.defaultSpawn();
    defaultBase.radius = 1;
    spawn(map, defaultBase, cfg, rng);
}

void ResourceField::spawn(const GameMap& map, const KingdomBase& base, const ResourceConfig& cfg,
                          Rng& rng) {
    resources_.clear();
    respawnTimers_.fill(0);

    for (int i = 0; i < kResourceTypeCount; ++i) {
        const ResourceType type = static_cast<ResourceType>(i);
        const ResourceSpeciesConfig& rule = cfg.of(i);
        // 自然初始量同时受 initialCount 与 naturalCap 约束，不会开局就超上限。
        const int want = std::min(std::max(0, rule.initialCount), std::max(0, rule.naturalCap));
        if (want <= 0) continue;

        std::vector<Vec2> candidates;
        const Vec2 spawnPoint = map.defaultSpawn();
        for (const Vec2& p : map.walkableTiles()) {
            if (map.at(p) != Tile::Floor) continue;  // 水、山、矿一律不长
            if (base.contains(p)) continue;          // 不进入王国据点范围
            if (cfg.minDistanceFromSpawn > 0 &&
                manhattan(p, spawnPoint) < cfg.minDistanceFromSpawn) {
                continue;
            }
            if (at(p) != nullptr) continue;  // 已被先前物种占用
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
        // 第一轮：尽量满足间距偏好。
        for (const Vec2& p : candidates) {
            if (placed >= want) break;
            if (tooClose(p)) continue;
            resources_.push_back(Resource{type, p, SpawnOrigin::Natural});
            ++placed;
        }
        // 第二轮：数量是硬约束，放宽间距也必须补齐（只补未被占用的合法格）。
        for (const Vec2& p : candidates) {
            if (placed >= want) break;
            if (at(p) != nullptr) continue;
            resources_.push_back(Resource{type, p, SpawnOrigin::Natural});
            ++placed;
        }
    }
}

bool ResourceField::add(ResourceType type, const Vec2& position, SpawnOrigin origin) {
    if (!validType(type)) return false;
    if (position.x < 0 || position.y < 0) return false;
    if (at(position) != nullptr) return false;
    resources_.push_back(Resource{type, position, origin});
    return true;
}

// ---------------------------------------------------------------------------
// 定时自然刷新（⑥ 结算段调用）
// ---------------------------------------------------------------------------
void ResourceField::tickRespawn(const GameMap& map, const KingdomBase& base,
                                const ResourceConfig& cfg, Rng& rng) {
    for (int i = 0; i < kResourceTypeCount; ++i) {
        const ResourceType type = static_cast<ResourceType>(i);
        const ResourceSpeciesConfig& rule = cfg.of(i);
        const int cap = std::max(0, rule.naturalCap);
        const bool needsMore = countNatural(type) < cap;

        // 满额、该物种上限为 0、或间隔配置为非正数：计时器清零，不消耗随机数。
        if (!needsMore || rule.respawnIntervalTicks <= 0) {
            respawnTimers_[static_cast<std::size_t>(i)] = 0;
            continue;
        }

        int& timer = respawnTimers_[static_cast<std::size_t>(i)];
        if (timer < rule.respawnIntervalTicks) ++timer;
        if (timer < rule.respawnIntervalTicks) continue;

        // 到期：尝试补一个。成功才清零；暂时没合法格就保持在到期点，
        // 下一 tick 继续尝试（例如整张图临时被实体占满）。
        if (spawnNaturalOne(map, base, cfg, type, rng)) timer = 0;
    }
}

bool ResourceField::spawnNaturalOne(const GameMap& map, const KingdomBase& base,
                                    const ResourceConfig& cfg, ResourceType type, Rng& rng) {
    std::vector<Vec2> candidates;
    const Vec2 spawnPoint = map.defaultSpawn();
    for (const Vec2& p : map.walkableTiles()) {
        if (map.at(p) != Tile::Floor) continue;      // 只刷普通平地
        if (base.contains(p)) continue;              // 不侵入据点 3x3
        if (cfg.minDistanceFromSpawn > 0 &&
            manhattan(p, spawnPoint) < cfg.minDistanceFromSpawn) {
            continue;
        }
        if (at(p) != nullptr) continue;              // 不重叠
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
        resources_.push_back(Resource{type, p, SpawnOrigin::Natural});
        return true;
    }
    // 间距只是偏好：实在找不到满足间距的合法格时，用第一个已洗牌的合法格兜底。
    resources_.push_back(Resource{type, candidates.front(), SpawnOrigin::Natural});
    return true;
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

const Resource* ResourceField::nearestOf(const Vec2& from, ResourceType type) const {
    const Resource* best = nullptr;
    int bestDist = 0;
    for (const Resource& r : resources_) {
        if (r.type != type) continue;
        const int d = manhattan(r.position, from);
        // 严格小于才替换：平局保留先生成的，结果确定。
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

void ResourceField::mixInto(Fingerprint& fp) const {
    // 计时器影响未来的刷新时机 => 属于行为状态，必须进指纹。
    fp.mix(static_cast<int>(respawnTimers_.size()));
    for (int timer : respawnTimers_) fp.mix(timer);

    fp.mix(static_cast<int>(resources_.size()));
    for (const Resource& r : resources_) {
        fp.mix(r.position.x);
        fp.mix(r.position.y);
        fp.mix(static_cast<int>(r.type));
        fp.mix(static_cast<int>(r.origin));
    }
}

}  // namespace tk
