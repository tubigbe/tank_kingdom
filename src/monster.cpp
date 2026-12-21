// ============================================================================
// monster.cpp —— v6 Round 4：怪物独立层实现（确定性；唯一随机源为传入的 Rng）
// ----------------------------------------------------------------------------
// 所有坐标计算、目标排序、刷新候选与游走选项都按固定行优先 / 枚举顺序构造，
// 随机选择只调用 Rng::pick（内部走拒绝采样的 range），不引入任何标准分布或时间。
// 依赖方向严格单向：monster.h 只依赖底层头文件；居民以 MonsterTargetResident
// 只读快照进入，造物只读 BuildingField，伤害仅以 MonsterAction 申报。
// ============================================================================
#include "monster.h"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <vector>

namespace tk {

namespace {

// 非 Planned 造物（施工中/已完工）占地阻挡怪物移动；Planned 蓝图尚未落地，不阻挡。
bool insideNonPlannedBuilding(const BuildingField& buildings, const Vec2& p) {
    for (const Building& b : buildings.all()) {
        if (b.status == BuildingStatus::Planned) continue;
        if (b.contains(p)) return true;
    }
    return false;
}

// 怪物可踏入的格：地形可走（Floor/Water，含据点 10x10 内普通 Floor）+ 不在非 Planned 造物内。
// 注意：据点不阻挡怪物（用户已拍板 §2.5）；是否被其它怪物占据由调用方另行检查。
bool monsterCanStandOn(const GameMap& map, const BuildingField& buildings, const Vec2& p) {
    if (!map.inBounds(p) || !map.isWalkable(p)) return false;
    if (insideNonPlannedBuilding(buildings, p)) return false;
    return true;
}

// 追击杀怪物的移动冷却：按"踏入格"地形计，平地 chaseMoveIntervalTicks(4)，水里 2 倍(8)。
int chaseCooldownFor(const GameMap& map, const Vec2& pos, const MonsterConfig& mcfg) {
    const int base = std::max(1, mcfg.chaseMoveIntervalTicks);
    if (map.at(pos) == Tile::Water) return base * kWaterMoveIntervalMultiplier;
    return base;
}

// 游走冷却：平地 wanderMoveIntervalTicks(8)，水里 2 倍(16)。原地不动时的 dest 即当前格。
int wanderCooldownFor(const GameMap& map, const Vec2& pos, const MonsterConfig& mcfg) {
    const int base = std::max(1, mcfg.wanderMoveIntervalTicks);
    if (map.at(pos) == Tile::Water) return base * kWaterMoveIntervalMultiplier;
    return base;
}

// 目标候选平局规则：距离升序 -> targetKind 升序 -> targetId 升序（严格确定性）。
bool betterTarget(int dist, MonsterTargetKind kind, std::uint64_t id, bool hasBest, int bestDist,
                  MonsterTargetKind bestKind, std::uint64_t bestId) {
    if (!hasBest) return true;
    if (dist != bestDist) return dist < bestDist;
    const int k = static_cast<int>(kind);
    const int bk = static_cast<int>(bestKind);
    if (k != bk) return k < bk;
    return id < bestId;
}

}  // namespace

const char* monsterTargetKindName(MonsterTargetKind kind) {
    switch (kind) {
        case MonsterTargetKind::None: return "None";
        case MonsterTargetKind::Resident: return "Resident";
        case MonsterTargetKind::Building: return "Building";
    }
    return "?";
}

const Monster* MonsterField::findById(std::uint64_t id) const {
    if (id == 0) return nullptr;
    for (const Monster& m : monsters_) {
        if (m.id == id) return &m;
    }
    return nullptr;
}

Monster* MonsterField::findById(std::uint64_t id) {
    if (id == 0) return nullptr;
    for (Monster& m : monsters_) {
        if (m.id == id) return &m;
    }
    return nullptr;
}

std::uint64_t MonsterField::spawnAt(const Vec2& pos, const MonsterConfig& mcfg) {
    Monster m;
    m.id = ++nextId_;
    m.position = pos;
    m.maxHp = std::max(1, mcfg.maxHp);
    m.hp = m.maxHp;
    m.moveCooldown = 0;
    m.attackCooldown = 0;
    m.chasing = false;
    m.targetKind = MonsterTargetKind::None;
    m.targetId = 0;
    m.standPos = Vec2{0, 0};
    monsters_.push_back(m);
    return m.id;
}

bool MonsterField::occupiedByOtherMonster(std::uint64_t selfId, const Vec2& p) const {
    for (const Monster& other : monsters_) {
        if (other.id == selfId) continue;
        if (other.position == p) return true;
    }
    return false;
}

std::uint64_t MonsterField::tickSpawn(const GameMap& map, const KingdomBase& base,
                                       const BuildingField& buildings,
                                       const std::vector<Vec2>& residentPositions,
                                       const MonsterConfig& mcfg, Rng& rng) {
    if (!mcfg.enabled || mcfg.spawnIntervalTicks <= 0) return 0;

    // 每 tick 递增；到达 spawnIntervalTicks 时尝试刷新（tick 0 不调用本函数，因此第 100 tick 首刷）。
    if (spawnTimer_ < mcfg.spawnIntervalTicks) ++spawnTimer_;
    if (spawnTimer_ < mcfg.spawnIntervalTicks) return 0;

    // 合法刷新格：行优先枚举 -> Floor、在界内、不在据点 10x10、不在任何已有 Building 占地内、
    // 不被其它怪物占据。先收集"同时避开所有现有居民位置"的优先集合；若为空再退回基础集合。
    std::vector<Vec2> allCandidates;
    std::vector<Vec2> preferred;
    const int w = map.width();
    const int h = map.height();
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const Vec2 p{x, y};
            if (!map.inBounds(p) || map.at(p) != Tile::Floor) continue;
            if (base.contains(p)) continue;
            bool inAnyBuilding = false;
            for (const Building& b : buildings.all()) {
                if (b.contains(p)) {
                    inAnyBuilding = true;
                    break;
                }
            }
            if (inAnyBuilding) continue;
            bool monsterThere = false;
            for (const Monster& m : monsters_) {
                if (m.position == p) {
                    monsterThere = true;
                    break;
                }
            }
            if (monsterThere) continue;
            allCandidates.push_back(p);
            const bool residentThere =
                std::find(residentPositions.begin(), residentPositions.end(), p) !=
                residentPositions.end();
            if (!residentThere) preferred.push_back(p);
        }
    }
    const std::vector<Vec2>& pool = !preferred.empty() ? preferred : allCandidates;
    if (pool.empty()) return 0;  // 无合法格：保留计时器到下一 tick 重试

    spawnTimer_ = 0;
    const std::size_t chosen = rng.pick(pool.size());
    return spawnAt(pool[chosen], mcfg);
}

void MonsterField::stepAll(const GameMap& map, const BuildingField& buildings,
                           const std::vector<MonsterTargetResident>& residents,
                           const MonsterConfig& mcfg, Rng& rng,
                           std::vector<MonsterAction>& outActions) {
    const int detectRadius = std::max(0, mcfg.detectRadius);
    const int attackDamage = std::max(0, mcfg.attack);

    // monsters_ 按 id 升序；原地更新位置/冷却，逐只顺序执行（前一只的移动已被后一只看到）。
    for (Monster& m : monsters_) {
        // ① 冷却递减（下限 0）。攻击冷却唯一语义来自 combat.h 的统一模块。
        if (m.moveCooldown > 0) --m.moveCooldown;
        tickAttackCooldown(m.attackCooldown);

        // ② 3x3 检测 + 目标选择：曼哈顿最近；同距 targetKind 升序 -> targetId 升序。
        bool hasBest = false;
        int bestDist = 0;
        MonsterTargetKind bestKind = MonsterTargetKind::None;
        std::uint64_t bestId = 0;
        Vec2 bestPos{};
        for (const MonsterTargetResident& r : residents) {
            if (!inChebyshevRadius(m.position, r.pos, detectRadius)) continue;
            const int dist = manhattan(m.position, r.pos);
            if (betterTarget(dist, MonsterTargetKind::Resident, r.id, hasBest, bestDist, bestKind,
                             bestId)) {
                hasBest = true;
                bestDist = dist;
                bestKind = MonsterTargetKind::Resident;
                bestId = r.id;
                bestPos = r.pos;
            }
        }
        for (const Building& b : buildings.all()) {
            if (b.status == BuildingStatus::Planned || b.hp <= 0) continue;
            if (!inRectChebyshevRadius(m.position, b.origin, b.width, b.height, detectRadius)) {
                continue;
            }
            const int dist = minManhattanToRect(m.position, b.origin, b.width, b.height);
            if (betterTarget(dist, MonsterTargetKind::Building, b.id, hasBest, bestDist, bestKind,
                             bestId)) {
                hasBest = true;
                bestDist = dist;
                bestKind = MonsterTargetKind::Building;
                bestId = b.id;
                bestPos = b.origin;
            }
        }

        // ③ 脱战：3x3 内无任何目标 -> 立刻清空目标并进入游走。
        if (!hasBest) {
            m.chasing = false;
            m.targetKind = MonsterTargetKind::None;
            m.targetId = 0;
            m.standPos = Vec2{0, 0};

            // ⑤ 游走：moveCooldown==0 时从"原地 + 四邻合法 Floor 格"均匀随机选一格。
            if (m.moveCooldown > 0) continue;
            std::vector<Vec2> choices;
            choices.reserve(5);
            choices.push_back(m.position);  // 原地不动；若当前在水里则冷却按水里 2 倍计
            for (const Vec2& d : kCardinalDirs) {
                const Vec2 next = m.position + d;
                if (!map.inBounds(next) || map.at(next) != Tile::Floor) continue;
                if (insideNonPlannedBuilding(buildings, next)) continue;
                if (occupiedByOtherMonster(m.id, next)) continue;
                choices.push_back(next);
            }
            const std::size_t chosen = rng.pick(choices.size());
            const Vec2 dest = choices[chosen];
            m.position = dest;
            m.moveCooldown = wanderCooldownFor(map, dest, mcfg);
            continue;
        }

        // 锁定最近目标（每 tick 重新按当前 3x3 选取；目标离开范围即脱战）。
        m.chasing = true;
        m.targetKind = bestKind;
        m.targetId = bestId;

        // 怪物寻路代价：非 Planned 造物占地与其它存活怪物不可走；水格代价 2。
        const auto tileCost = [&](const Vec2& p) -> int {
            if (insideNonPlannedBuilding(buildings, p)) return 0;
            if (occupiedByOtherMonster(m.id, p)) return 0;
            if (!map.inBounds(p) || !map.isWalkable(p)) return 0;
            return map.at(p) == Tile::Water ? kWaterMoveIntervalMultiplier : 1;
        };
        // 把寻路结果的前进一步落盘（执行层二次硬校验，绝不叠站/进入造物/越界）。
        const auto advanceAlong = [&](const std::vector<Vec2>& path) {
            if (path.empty()) return;
            const Vec2 next = path.front();
            if (!monsterCanStandOn(map, buildings, next)) return;
            if (occupiedByOtherMonster(m.id, next)) return;
            m.position = next;
            m.moveCooldown = chaseCooldownFor(map, next, mcfg);
        };

        if (bestKind == MonsterTargetKind::Resident) {
            // ④ 居民目标：曼哈顿 <= 1 即近战；否则追到其正交邻格。
            if (inMeleeRange(m.position, bestPos)) {
                m.standPos = m.position;
                if (m.attackCooldown == 0) {
                    outActions.push_back(MonsterAction{m.id, MonsterTargetKind::Resident, bestId,
                                                       attackDamage});
                    triggerAttackCooldown(m.attackCooldown, mcfg.attackIntervalTicks);
                }
                continue;
            }
            // 候选站位 = 目标四邻中合法可站立且未被其它怪物占据的格；
            // 排序：到怪物当前格的曼哈顿距离升序 -> y 升序 -> x 升序（确定性）。
            std::vector<Vec2> goals;
            goals.reserve(4);
            for (const Vec2& d : kCardinalDirs) {
                const Vec2 c = bestPos + d;
                if (!monsterCanStandOn(map, buildings, c)) continue;
                if (occupiedByOtherMonster(m.id, c)) continue;
                goals.push_back(c);
            }
            std::sort(goals.begin(), goals.end(), [&](const Vec2& a, const Vec2& b) {
                const int da = manhattan(m.position, a);
                const int db = manhattan(m.position, b);
                if (da != db) return da < db;
                if (a.y != b.y) return a.y < b.y;
                return a.x < b.x;
            });
            if (goals.empty()) {
                m.standPos = Vec2{0, 0};
                continue;  // 目标四邻全被堵死：原地等待
            }
            m.standPos = goals.front();
            if (m.moveCooldown > 0) continue;
            for (const Vec2& goal : goals) {
                const std::vector<Vec2> path = map.findPath(m.position, goal, tileCost);
                if (path.empty()) continue;
                m.standPos = goal;
                advanceAlong(path);
                break;
            }
            continue;
        }

        // ④ 造物目标：只从边缘相邻可通行格攻击，绝不进入占地内部。
        const Building* building = buildings.findById(bestId);
        if (building == nullptr || building->status == BuildingStatus::Planned ||
            building->hp <= 0) {
            // 防御性：⑤ 期间造物不会变化；若异常失效则当 tick 脱战。
            m.chasing = false;
            m.targetKind = MonsterTargetKind::None;
            m.targetId = 0;
            m.standPos = Vec2{0, 0};
            continue;
        }
        const int rectDist =
            minManhattanToRect(m.position, building->origin, building->width, building->height);
        const bool edgeAdjacent = !building->contains(m.position) && rectDist == 1;
        if (edgeAdjacent) {
            m.standPos = m.position;
            if (m.attackCooldown == 0) {
                outActions.push_back(MonsterAction{m.id, MonsterTargetKind::Building, bestId,
                                                   attackDamage});
                triggerAttackCooldown(m.attackCooldown, mcfg.attackIntervalTicks);
            }
            continue;
        }
        // 枚举造物外缘外扩 1 格包围盒内的全部合法边缘相邻可通行格（行优先，无重复）。
        std::vector<Vec2> goals;
        for (int y = building->origin.y - 1; y <= building->origin.y + building->height; ++y) {
            for (int x = building->origin.x - 1; x <= building->origin.x + building->width; ++x) {
                const Vec2 p{x, y};
                if (building->contains(p)) continue;
                if (minManhattanToRect(p, building->origin, building->width, building->height) !=
                    1) {
                    continue;
                }
                if (!monsterCanStandOn(map, buildings, p)) continue;
                if (occupiedByOtherMonster(m.id, p)) continue;
                goals.push_back(p);
            }
        }
        std::sort(goals.begin(), goals.end(), [&](const Vec2& a, const Vec2& b) {
            const int da = manhattan(m.position, a);
            const int db = manhattan(m.position, b);
            if (da != db) return da < db;
            if (a.y != b.y) return a.y < b.y;
            return a.x < b.x;
        });
        if (goals.empty()) {
            m.standPos = Vec2{0, 0};
            continue;  // 造物四周全被堵死：原地等待
        }
        m.standPos = goals.front();
        if (m.moveCooldown > 0) continue;
        if (building->contains(m.position)) {
            // 极端防御：造物在怪物脚下的 Planned 格开工落地（怪物按规则从未主动走进造物）。
            // 此时允许它沿最短路径离开该造物占地，到最近边缘邻格后再正常攻击；绝不借此进入别的造物。
            const auto escapeCost = [&](const Vec2& p) -> int {
                if (occupiedByOtherMonster(m.id, p)) return 0;
                if (!map.inBounds(p) || !map.isWalkable(p)) return 0;
                if (insideNonPlannedBuilding(buildings, p) && !building->contains(p)) return 0;
                return map.at(p) == Tile::Water ? kWaterMoveIntervalMultiplier : 1;
            };
            for (const Vec2& goal : goals) {
                const std::vector<Vec2> path = map.findPath(m.position, goal, escapeCost);
                if (path.empty()) continue;
                const Vec2 next = path.front();
                if (!map.inBounds(next) || !map.isWalkable(next)) continue;
                if (occupiedByOtherMonster(m.id, next)) continue;
                if (insideNonPlannedBuilding(buildings, next) && !building->contains(next)) {
                    continue;
                }
                m.standPos = goal;
                m.position = next;
                m.moveCooldown = chaseCooldownFor(map, next, mcfg);
                break;
            }
            continue;
        }
        for (const Vec2& goal : goals) {
            const std::vector<Vec2> path = map.findPath(m.position, goal, tileCost);
            if (path.empty()) continue;
            m.standPos = goal;
            advanceAlong(path);
            break;
        }
    }
}

bool MonsterField::damageMonster(std::uint64_t id, int amount) {
    if (id == 0 || amount <= 0) return false;
    for (auto it = monsters_.begin(); it != monsters_.end(); ++it) {
        if (it->id != id) continue;
        it->hp = std::max(0, it->hp - amount);
        if (it->hp <= 0) {
            monsters_.erase(it);  // 立即移除；无掉落；剩余元素保持 id 升序
            return true;
        }
        return false;
    }
    return false;
}

void MonsterField::mixInto(Fingerprint& fp) const {
    fp.mix(nextId_);
    fp.mix(spawnTimer_);
    fp.mix(static_cast<std::uint64_t>(monsters_.size()));
    for (const Monster& m : monsters_) {
        fp.mix(m.id);
        fp.mix(m.position.x);
        fp.mix(m.position.y);
        fp.mix(m.hp);
        fp.mix(m.maxHp);
        fp.mix(m.moveCooldown);
        fp.mix(m.attackCooldown);
        fp.mix(m.chasing ? 1 : 0);
        fp.mix(static_cast<int>(m.targetKind));
        fp.mix(m.targetId);
        fp.mix(m.standPos.x);
        fp.mix(m.standPos.y);
    }
}

}  // namespace tk
