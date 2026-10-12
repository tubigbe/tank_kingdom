// ============================================================================
// resource.cpp
// ============================================================================
#include "resource.h"

#include <algorithm>
#include <array>

#include "map.h"
#include "fingerprint.h"

namespace tk {
namespace {  // 匿名命名空间：里面的东西只在本文件可见

// ---------------------------------------------------------------------------
// 资源总表。这就是"加一种资源只改两处"里的第二处。
//
// std::array + constexpr：编译期就躺在只读段里，运行时零初始化成本。
// 加一种资源就是加一行 —— 这是数据驱动最直接的样子。
// ---------------------------------------------------------------------------
constexpr std::array<ResourceInfo, kResourceTypeCount> kResourceTable = {{
    // name    glyph  color              yield  harvestTicks  weight
    {"Tree",   'T',  Color::Green,          1,            6,    100},
}};

std::size_t indexOf(ResourceType type) { return static_cast<std::size_t>(type); }

}  // namespace

const ResourceInfo& resourceInfo(ResourceType type) {
    const std::size_t i = indexOf(type);
    // 越界兜底：宁可显示成第 0 项，也不要读越界内存。
    // （越界读是未定义行为，可能崩、也可能静默读到垃圾 —— 后者更可怕。）
    return kResourceTable[i < kResourceTable.size() ? i : 0];
}

const Resource* ResourceField::at(const Vec2& p) const {
    for (const Resource& r : resources_) {
        if (r.position == p) return &r;  // 返回指针而不是拷贝，调用方零成本
    }
    return nullptr;
}

const Resource* ResourceField::nearest(const Vec2& from) const {
    const Resource* best = nullptr;
    int bestDist = 0;

    for (const Resource& r : resources_) {
        const int d = manhattan(r.position, from);
        // 严格小于才替换 —— 平局时保留先遇到的那个（见头文件里的说明）
        if (best == nullptr || d < bestDist) {
            best = &r;
            bestDist = d;
        }
    }
    return best;
}

bool ResourceField::removeAt(const Vec2& p) {
    const auto it = std::find_if(resources_.begin(), resources_.end(),
                                 [&p](const Resource& r) { return r.position == p; });
    if (it == resources_.end()) return false;
    resources_.erase(it);
    return true;
}

void ResourceField::mixInto(Fingerprint& fp) const {
    fp.mix(static_cast<int>(resources_.size()));
    for (const Resource& r : resources_) {
        fp.mix(r.position.x);
        fp.mix(r.position.y);
        fp.mix(static_cast<int>(r.type));
    }
}

// ---------------------------------------------------------------------------
// 随机撒资源
//
// 三步，和物品生成一模一样：
//   1) 筛出所有合法候选格
//   2) 洗牌后贪心挑"彼此间距 >= minSpacing"的
//   3) 凑不够数量就放宽间距（数量是约束，间距是偏好）
//
// 为什么洗牌而不是"每次随机取一个"：洗牌保证不会重复取到同一格。
// （批量随机取点不去重，会让所有点落在同一格 —— 这是踩过的坑。）
// ---------------------------------------------------------------------------
void ResourceField::spawn(const GameMap& map, const ResourceConfig& cfg, Rng& rng) {
    resources_.clear();

    // ---- 第 1 步：候选格 ----
    std::vector<Vec2> candidates;
    const Vec2 spawnPoint = map.defaultSpawn();

    for (const Vec2& p : map.walkableTiles()) {
        if (cfg.minDistanceFromSpawn > 0 &&
            manhattan(p, spawnPoint) < cfg.minDistanceFromSpawn) {
            continue;  // 离出生点太近
        }
        candidates.push_back(p);
    }
    rng.shuffle(candidates);

    const int want = std::max(0, std::min(cfg.treeCount, static_cast<int>(candidates.size())));

    auto tooCloseToExisting = [&](const Vec2& p) {
        return std::any_of(resources_.begin(), resources_.end(), [&](const Resource& r) {
            return manhattan(r.position, p) < cfg.minSpacing;
        });
    };

    // ---- 第 2 步：带间距约束地挑 ----
    for (const Vec2& p : candidates) {
        if (static_cast<int>(resources_.size()) >= want) break;
        if (tooCloseToExisting(p)) continue;
        resources_.push_back(Resource{ResourceType::Tree, p});
    }

    // ---- 第 3 步：放宽间距，把数量补齐 ----
    for (const Vec2& p : candidates) {
        if (static_cast<int>(resources_.size()) >= want) break;
        if (at(p) != nullptr) continue;
        resources_.push_back(Resource{ResourceType::Tree, p});
    }
}

}  // namespace tk
