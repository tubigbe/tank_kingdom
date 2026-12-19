// ============================================================================
// resident.cpp —— 个体层：伐木工 / 猎人 / 矿工 三职业共用四状态骨架（v4 Stage 2）
// ============================================================================
#include "resident.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "claim.h"
#include "fingerprint.h"
#include "map.h"
#include "resource.h"

namespace tk {
namespace {

struct StateInfo {
    const char* name;
    char glyph;
    Color color;
};

constexpr std::array<StateInfo, kResidentStateCount> kStateTable = {{
    {"Idle",   'o', Color::BrightBlack},
    {"Work",   '@', Color::BrightYellow},
    {"Return", 'R', Color::BrightGreen},
    {"Rest",   'z', Color::BrightCyan},
}};

constexpr std::array<RoleStaticInfo, kResidentRoleCount> kRoleTable = {{
    {"Woodcutter", "伐木工", CarryResource::Wood, GroupTask::Harvest,
     "地图上没有树了", "所有树已被队友锁定"},
    {"Hunter",     "猎人",   CarryResource::Meat, GroupTask::Hunt,
     "地图上没有可狩猎的动物", "所有猎物已被队友锁定"},
    {"Miner",      "矿工",   CarryResource::Iron, GroupTask::Mine,
     "地图上没有可开采的矿脉", "所有矿脉已被队友锁定"},
}};

static_assert(static_cast<int>(ResidentRole::Woodcutter) == 0, "kRoleTable 顺序：Woodcutter");
static_assert(static_cast<int>(ResidentRole::Hunter) == 1, "kRoleTable 顺序：Hunter");
static_assert(static_cast<int>(ResidentRole::Miner) == 2, "kRoleTable 顺序：Miner");

const StateInfo& infoOf(ResidentState state) {
    const std::size_t i = static_cast<std::size_t>(state);
    return kStateTable[i < kStateTable.size() ? i : 0];
}

void mixDouble(Fingerprint& fp, double value) {
    static_assert(sizeof(double) == sizeof(std::uint64_t), "64-bit IEEE double expected");
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    fp.mix(bits);
}

void sortByDistanceFrom(std::vector<Vec2>& pts, const Vec2& origin) {
    std::sort(pts.begin(), pts.end(), [&](const Vec2& a, const Vec2& b) {
        const int da = manhattan(origin, a);
        const int db = manhattan(origin, b);
        if (da != db) return da < db;
        if (a.y != b.y) return a.y < b.y;
        return a.x < b.x;
    });
}

bool hasOccupied(const Vec2& p, const std::vector<Vec2>& occupiedByOthers) {
    return std::find(occupiedByOthers.begin(), occupiedByOthers.end(), p) !=
           occupiedByOthers.end();
}

std::vector<Vec2> findPathAvoiding(const GameMap& map, const Vec2& from, const Vec2& to,
                                   const std::vector<Vec2>& occupiedByOthers) {
    return map.findPath(from, to, [&](const Vec2& p) {
        if (hasOccupied(p, occupiedByOthers)) return 0;
        return Resident::terrainMoveCost(map.at(p));
    });
}

}  // namespace

const RoleStaticInfo& roleInfo(ResidentRole role) {
    const std::size_t i = static_cast<std::size_t>(role);
    return kRoleTable[i < kRoleTable.size() ? i : 0];
}

RoleTraits roleTraits(ResidentRole role, const ResidentConfig& rcfg) {
    RoleTraits t;
    t.info = &roleInfo(role);
    const int baseMeatRestore = std::max(0, rcfg.meatSatietyRestore);
    switch (role) {
        case ResidentRole::Woodcutter:
            t.attack = 0;
            t.carryCapacity = std::max(0, rcfg.carryCapacity);
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
        case ResidentRole::Hunter:
            t.attack = std::max(0, rcfg.hunterAttack);
            t.attackIntervalTicks = std::max(1, rcfg.hunterAttackIntervalTicks);
            t.carryCapacity = std::max(0, rcfg.hunterCarryCapacity);
            t.immuneToHungerWeakening = rcfg.hunterImmuneToHungerWeakening;
            t.meatSatietyRestore =
                baseMeatRestore * std::max(1, rcfg.hunterMeatSatietyMultiplier);
            break;
        case ResidentRole::Miner:
            t.attack = 0;
            t.carryCapacity = std::max(0, rcfg.minerCarryCapacity);
            t.immuneToHungerWeakening = false;
            t.meatSatietyRestore = baseMeatRestore;
            break;
    }
    return t;
}

const char* residentRoleName(ResidentRole role) { return roleInfo(role).name; }
const char* residentStateName(ResidentState state) { return infoOf(state).name; }
const char* residentStateGlyph(ResidentState state) { return &infoOf(state).glyph; }
Color residentStateColor(ResidentState state) { return infoOf(state).color; }

const char* residentConditionName(ResidentCondition condition) {
    switch (condition) {
        case ResidentCondition::Healthy: return "Healthy";
        case ResidentCondition::Weakened: return "Weakened";
    }
    return "?";
}

const char* carryResourceName(CarryResource resource) {
    switch (resource) {
        case CarryResource::None: return "None";
        case CarryResource::Wood: return "Wood";
        case CarryResource::Meat: return "Meat";
        case CarryResource::Iron: return "Iron";
    }
    return "?";
}

Resident::Resident(const Vec2& spawn, const ResidentConfig& cfg, ResidentRole role,
                   std::uint64_t id)
    : id_(id == 0 ? 1u : id),
      role_(role),
      position_(spawn),
      hp_(cfg.maxHp),
      satiety_(cfg.maxSatiety),
      armor_(cfg.maxArmor) {
    const RoleTraits traits = roleTraits(role_, cfg);
    attack_ = traits.attack;
    carryCapacity_ = traits.carryCapacity;
    weakened_ = (satiety_ <= 0 && !traits.immuneToHungerWeakening);
}

int Resident::terrainMoveCost(Tile tile) {
    switch (tile) {
        case Tile::Floor: return 1;
        case Tile::Water: return 2;  // 河里耗时是平地的 2 倍 => 速度减半
        case Tile::Wall:  return 0;
        case Tile::Ore:   return 0;
    }
    return 0;
}

bool Resident::occupiedByOther(const Vec2& p, const std::vector<Vec2>& occupiedByOthers) {
    return hasOccupied(p, occupiedByOthers);
}

void Resident::clearTarget() {
    hasTarget_ = false;
    target_ = Vec2{0, 0};
    progress_ = 0;
    neededTicks_ = 1;
    workStandPos_ = Vec2{0, 0};
}

void Resident::releaseClaim(TargetClaimTable& claims) {
    claims.releaseByOwner(id_);
    claimedEntityId_ = 0;
    hasOreClaim_ = false;
    claimedOrePos_ = Vec2{0, 0};
}

void Resident::abandonWork(TargetClaimTable& claims) {
    releaseClaim(claims);
    clearTarget();
    stateComplete_ = true;
}

void Resident::finishWorkAndReturn(TargetClaimTable& claims, CarryResource type, int amount) {
    carryingType_ = type;
    carryingAmount_ += amount;
    abandonWork(claims);
    state_ = ResidentState::Return;
}

// ---------------------------------------------------------------------------
// ④a 目标探测：只看世界 + 认领表 + 其他王国实体当前占位；不修改任何东西。
// 严格跳过他人已认领目标；本职业自己的有效旧锁视为可用。
// ---------------------------------------------------------------------------
Resident::WorkProbe Resident::probeWork(const GameMap& map, const ResourceField& field,
                                        const TargetClaimTable& claims,
                                        const std::vector<Vec2>& occupiedByOthers) const {
    WorkProbe probe;
    bool sawFreeCandidate = false;

    auto scanWorldEntity = [&](WorkOption::Kind kind, bool requireUnoccupied, auto&& matches) {
        for (const Resource& r : field.all()) {
            if (!matches(r)) continue;
            probe.anyResource = true;
            const OwnerId owner = claims.ownerOf(TargetKey::entity(r.id));
            if (owner != 0 && owner != id_) {
                probe.sawClaimedByOther = true;
                continue;
            }
            sawFreeCandidate = true;
            if (requireUnoccupied && occupiedByOther(r.position, occupiedByOthers)) continue;
            const int d = manhattan(position_, r.position);
            if (!probe.found || d < probe.best.distance) {
                probe.found = true;
                probe.best.kind = kind;
                probe.best.entityId = r.id;
                probe.best.position = r.position;
                probe.best.standPos = r.position;
                probe.best.distance = d;
            }
        }
    };

    if (role_ == ResidentRole::Woodcutter) {
        scanWorldEntity(WorkOption::Kind::Tree, /*requireUnoccupied=*/true,
                        [](const Resource& r) { return r.type == ResourceType::Tree; });
    } else if (role_ == ResidentRole::Hunter) {
        scanWorldEntity(WorkOption::Kind::Animal, /*requireUnoccupied=*/false,
                        [](const Resource& r) { return resourceIsAnimal(r.type) && r.hp > 0; });
    } else {  // Miner：最近矿脉格（曼哈顿，行优先破平）；至少一个可达且未被占的相邻可通行格
        for (const Vec2& orePos : map.allOreTiles()) {
            if (map.at(orePos) != Tile::Ore || map.oreReserveAt(orePos) <= 0) continue;
            probe.anyResource = true;
            const OwnerId owner = claims.ownerOf(TargetKey::ore(orePos));
            if (owner != 0 && owner != id_) {
                probe.sawClaimedByOther = true;
                continue;
            }
            sawFreeCandidate = true;

            std::vector<Vec2> stands;
            for (const Vec2& d : kCardinalDirs) {
                const Vec2 s = orePos + d;
                if (!map.isWalkable(s) || occupiedByOther(s, occupiedByOthers)) continue;
                stands.push_back(s);
            }
            sortByDistanceFrom(stands, position_);

            bool hasStand = false;
            Vec2 chosenStand{};
            for (const Vec2& s : stands) {
                if (s == position_ || !findPathAvoiding(map, position_, s, occupiedByOthers).empty()) {
                    hasStand = true;
                    chosenStand = s;
                    break;
                }
            }
            if (!hasStand) continue;
            const int d = manhattan(position_, orePos);
            if (!probe.found || d < probe.best.distance) {
                probe.found = true;
                probe.best.kind = WorkOption::Kind::Ore;
                probe.best.entityId = 0;
                probe.best.position = orePos;
                probe.best.standPos = chosenStand;
                probe.best.distance = d;
            }
        }
    }

    if (!probe.found) {
        const RoleStaticInfo& info = roleInfo(role_);
        if (!probe.anyResource) {
            probe.unavailableReason = info.noResourceReason;
        } else if (!sawFreeCandidate && probe.sawClaimedByOther) {
            probe.unavailableReason = info.allClaimedReason;
        } else {
            probe.unavailableReason = "无可用未锁定资源";
        }
    }
    return probe;
}

// ---------------------------------------------------------------------------
// ③④ 只读阶段：同步命令（仅据点内）-> 探测 -> 打分选择 -> 认领/释放目标
// ---------------------------------------------------------------------------
void Resident::decide(const GameMap& map, const ResourceField& field, TargetClaimTable& claims,
                      const GroupOrder& latestOrder, const KingdomBase& base,
                      const DecisionConfig& dcfg, const ResidentConfig& rcfg,
                      const std::vector<Vec2>& occupiedByOthers, bool baseHasMeat) {
    ++tick_;

    // 禁止心灵感应：只有站在 10x10 据点矩形内才同步本职业最新命令。
    if (base.contains(position_)) heldOrder_ = latestOrder;

    const WorkProbe probe = probeWork(map, field, claims, occupiedByOthers);
    const std::vector<Candidate> candidates =
        buildAndScore(map, base, dcfg, rcfg, probe, baseHasMeat);
    choose(candidates, dcfg);

    if (state_ == ResidentState::Work) {
        ensureWorkTarget(map, field, claims, probe, rcfg, occupiedByOthers);
    } else {
        // 离开 Work（含完成后转 Return、停工回 Idle、饥饿转 Rest/Return）立即释放自己的认领。
        releaseClaim(claims);
    }
}

double Resident::selfUrgency(const ResidentConfig& cfg) const {
    const double hungry = urgency(static_cast<double>(satiety_), 0.0,
                                  static_cast<double>(cfg.maxSatiety));
    const double hurt = urgency(static_cast<double>(hp_), 0.0, static_cast<double>(cfg.maxHp));
    return std::max(hungry, hurt);
}

double Resident::selfFit(ResidentState state, bool outside, const ResidentConfig& cfg) const {
    switch (state) {
        case ResidentState::Work: return 0.0;
        case ResidentState::Idle: return 0.0;
        case ResidentState::Return: {
            if (!outside) return 0.0;
            // 免疫饥饿虚弱的职业（如猎人）在野外不因饥饿空手折返（否则带不回肉，形成空跑抖动）；
            // 仅受伤时触发野外回巢，回据点有肉时再由 Rest 吃肉补满。
            const RoleTraits traits = roleTraits(role_, cfg);
            const double hurt =
                urgency(static_cast<double>(hp_), 0.0, static_cast<double>(cfg.maxHp));
            return traits.immuneToHungerWeakening ? hurt : selfUrgency(cfg);
        }
        case ResidentState::Rest: {
            // 已在 Rest 中回血且尚未满血时保持温和休养底分(0.15)，防止被 Standby Idle 提前打断，
            // 同时远低于满压 Work(0.85)，不阻碍高优先级群体调度。
            const double healFloor =
                (state_ == ResidentState::Rest && hp_ < cfg.maxHp) ? 0.15 : 0.0;
            return std::max(selfUrgency(cfg), healFloor);
        }
    }
    return 0.0;
}

std::vector<Candidate> Resident::buildAndScore(const GameMap& map, const KingdomBase& base,
                                               const DecisionConfig& dcfg,
                                               const ResidentConfig& rcfg,
                                               const WorkProbe& probe,
                                               bool baseHasMeat) const {
    const bool inside = base.contains(position_);
    const bool outside = !inside;
    const bool hasCapacity = carryingAmount_ < carryCapacity_;
    const bool hasLoad = isCarrying();
    const bool passiveOrder = heldOrder_.task == GroupTask::Standby;
    const bool workPossible = !weakened_ && hasCapacity && probe.found;

    // 群体希望回据点：满载/背货、野外待命或无活可干。
    const bool groupWantsReturn = hasLoad || (outside && (passiveOrder || !workPossible));
    // 自身需求希望回据点（Stage 2 α 博弈）：非免疫职业野外空手饥饿，或任何职业不满血。
    const RoleTraits traits = roleTraits(role_, rcfg);
    const bool needsBaseCare =
        (!traits.immuneToHungerWeakening && satiety_ <= rcfg.hungryReturnThreshold) ||
        (hp_ < rcfg.maxHp);
    const bool canReturn = !(weakened_ && outside) && (groupWantsReturn || (outside && needsBaseCare));

    // Stage 2 Rest 可行性（买不起 = 不许赢）：
    //   1) 必须在据点内；
    //   2) 仓库有肉且饱食低于退出线（<90），或需要回血且饱食 > 0。
    // 空仓且满血时 Rest 不可行，保证饥饿猎人不会卡在空仓库里躺平。
    const bool needsEatInRest = baseHasMeat && (satiety_ < rcfg.restExitSatiety);
    const bool needsHealInRest = (hp_ < rcfg.maxHp) && (satiety_ > 0);
    const bool canRest = inside && (needsEatInRest || needsHealInRest);

    const double workDistance = probe.found ? static_cast<double>(probe.best.distance) : 0.0;
    const double maxDistance = static_cast<double>(std::max(1, map.width() + map.height()));
    const Weights weights{dcfg.alpha, dcfg.beta * heldOrder_.weight, dcfg.gamma, dcfg.delta};

    std::vector<Candidate> candidates;
    candidates.reserve(kResidentStateCount);
    for (int i = 0; i < kResidentStateCount; ++i) {
        const ResidentState state = static_cast<ResidentState>(i);
        const double selfFeature = selfFit(state, outside, rcfg);
        // 空手在野外且群体正在催活时，主动回据点不享受群体的 Return=1.0 加成，
        // 迫使 α·自身急迫度 与 β·Work(0.85) 真刀真枪竞争。
        const double groupFeature = (state == ResidentState::Return && !groupWantsReturn)
                                        ? 0.0
                                        : heldOrder_.fit(state);
        const double envFeature = 0.0;
        const double costFeature =
            (state == ResidentState::Work) ? -normalize(workDistance, 0.0, maxDistance) : 0.0;

        Candidate candidate;
        candidate.state = state;
        candidate.terms = weigh(selfFeature, groupFeature, envFeature, costFeature, weights);

        switch (state) {
            case ResidentState::Idle:
                break;
            case ResidentState::Work:
                // 虚弱优先级最高：只要 weakened_ 为真，无论是否满载/有没有目标都不可工作。
                if (weakened_) {
                    candidate.feasible = false;
                    candidate.note = "虚弱饥饿，无法工作";
                } else if (!hasCapacity) {
                    candidate.feasible = false;
                    candidate.note = "已满载，先回据点交货";
                } else if (!probe.found) {
                    candidate.feasible = false;
                    candidate.note = probe.unavailableReason[0] != '\0'
                                         ? probe.unavailableReason
                                         : "无可用未锁定资源";
                }
                break;
            case ResidentState::Return:
                if (weakened_ && outside) {
                    candidate.feasible = false;
                    candidate.note = "野外虚弱，原地待命";
                } else if (!canReturn) {
                    candidate.feasible = false;
                    candidate.note = hasLoad ? "-" : (outside ? "尚有可用目标，继续旧令" : "在据点内且无背负");
                }
                break;
            case ResidentState::Rest:
                if (outside) {
                    candidate.feasible = false;
                    candidate.note = "需先回据点才能进食休息";
                } else if (!canRest) {
                    candidate.feasible = false;
                    candidate.note = (!baseHasMeat && satiety_ < rcfg.restExitSatiety && !needsHealInRest)
                                         ? "据点内无肉可吃"
                                         : "饱食与血量已充足，无需休养";
                }
                break;
        }
        candidates.push_back(candidate);
    }
    return candidates;
}

void Resident::choose(const std::vector<Candidate>& candidates, const DecisionConfig& dcfg) {
    const ResidentState previous = state_;
    const bool justCompleted = stateComplete_;
    stateComplete_ = false;

    double currentScore = 0.0;
    bool currentFeasible = false;
    const Candidate* best = nullptr;
    for (const Candidate& c : candidates) {
        if (c.state == state_) {
            currentScore = c.total();
            currentFeasible = c.feasible;
        }
        if (!c.feasible) continue;
        if (best == nullptr || c.total() > best->total()) best = &c;
    }
    if (best == nullptr) return;

    bool switchNow = false;
    const char* reason = "";
    if (best->state == state_) {
        reason = "已是最优";
    } else if (!currentFeasible) {
        switchNow = true;
        reason = "当前状态已不可行";
    } else if (stateWasChosen_ && !justCompleted && committedTicks_ < dcfg.commitTicks) {
        reason = "承诺期内，不换";
    } else if (!shouldSwitch(currentScore, best->total(), dcfg.switchMargin)) {
        reason = "优势不足切换余量";
    } else {
        switchNow = true;
        reason = justCompleted ? "任务完成，重新选择" : "分数更高";
    }

    if (switchNow) {
        state_ = best->state;
        stateWasChosen_ = true;
        committedTicks_ = 0;
        clearTarget();
    } else {
        ++committedTicks_;
    }

    lastCandidates_ = candidates;

    DecisionRecord record;
    record.tick = tick_;
    record.from = previous;
    record.to = state_;
    record.switched = switchNow;
    record.reason = reason;

    std::vector<double> scores;
    scores.reserve(candidates.size());
    for (const Candidate& c : candidates) scores.push_back(c.total());
    for (const Ranked& ranked : rankTop(scores, 3)) {
        record.top.push_back(candidates[ranked.index]);
    }
    lastDecision_ = record;
    ++decisionCount_;
}

// ---------------------------------------------------------------------------
// ④b 目标锁定：有效旧锁保留（猎人同步最新坐标）；否则释放旧锁后独占认领 probe 的 best。
// ---------------------------------------------------------------------------
void Resident::ensureWorkTarget(const GameMap& map, const ResourceField& field,
                                TargetClaimTable& claims, const WorkProbe& probe,
                                const ResidentConfig& rcfg,
                                const std::vector<Vec2>& occupiedByOthers) {
    if (state_ != ResidentState::Work) return;

    bool keep = false;
    if (role_ == ResidentRole::Woodcutter && hasTarget_ && claimedEntityId_ != 0 &&
        claims.ownerOf(TargetKey::entity(claimedEntityId_)) == id_) {
        const Resource* tree = field.findById(claimedEntityId_);
        if (tree != nullptr && tree->type == ResourceType::Tree &&
            !occupiedByOther(tree->position, occupiedByOthers)) {
            target_ = tree->position;
            keep = true;
        }
    } else if (role_ == ResidentRole::Hunter && hasTarget_ && claimedEntityId_ != 0 &&
               claims.ownerOf(TargetKey::entity(claimedEntityId_)) == id_) {
        const Resource* prey = field.findById(claimedEntityId_);
        if (prey != nullptr && resourceIsAnimal(prey->type) && prey->hp > 0) {
            target_ = prey->position;
            keep = true;
        }
    } else if (role_ == ResidentRole::Miner && hasTarget_ && hasOreClaim_ &&
               claims.ownerOf(TargetKey::ore(target_)) == id_) {
        const bool oreAlive = map.at(target_) == Tile::Ore && map.oreReserveAt(target_) > 0;
        const bool standValid = map.isWalkable(workStandPos_) &&
                                manhattan(workStandPos_, target_) == 1 &&
                                !occupiedByOther(workStandPos_, occupiedByOthers);
        if (oreAlive && standValid) keep = true;
    }
    if (keep) return;

    releaseClaim(claims);
    clearTarget();
    if (!probe.found) {
        stateComplete_ = true;
        return;
    }

    const WorkOption& choice = probe.best;
    if (choice.kind == WorkOption::Kind::Tree) {
        const Resource* tree = field.findById(choice.entityId);
        if (tree == nullptr || tree->type != ResourceType::Tree ||
            !claims.claim(TargetKey::entity(tree->id), id_)) {
            stateComplete_ = true;
            return;
        }
        claimedEntityId_ = tree->id;
        hasTarget_ = true;
        target_ = tree->position;
        workStandPos_ = tree->position;
        progress_ = 0;
        neededTicks_ = std::max(1, resourceInfo(tree->type).harvestTicks);
    } else if (choice.kind == WorkOption::Kind::Animal) {
        const Resource* prey = field.findById(choice.entityId);
        if (prey == nullptr || !resourceIsAnimal(prey->type) || prey->hp <= 0 ||
            !claims.claim(TargetKey::entity(prey->id), id_)) {
            stateComplete_ = true;
            return;
        }
        claimedEntityId_ = prey->id;
        hasTarget_ = true;
        target_ = prey->position;
        progress_ = 0;
        neededTicks_ = 1;
    } else if (choice.kind == WorkOption::Kind::Ore) {
        if (map.at(choice.position) != Tile::Ore || map.oreReserveAt(choice.position) <= 0 ||
            !claims.claim(TargetKey::ore(choice.position), id_)) {
            stateComplete_ = true;
            return;
        }
        hasOreClaim_ = true;
        claimedOrePos_ = choice.position;
        hasTarget_ = true;
        target_ = choice.position;
        workStandPos_ = choice.standPos;
        progress_ = 0;
        neededTicks_ = std::max(1, rcfg.minerMineTicks);
    } else {
        stateComplete_ = true;
    }
}

// ---------------------------------------------------------------------------
// ⑤ 执行阶段
// ---------------------------------------------------------------------------
void Resident::settlePhysiology(const ResidentConfig& rcfg, const KingdomBase& base,
                                TargetClaimTable& claims, ActionResult& result) {
    // 只有“据点内且处于 Idle”按 1× 消耗；其余一切状态与位置（Work/Return/Rest 及野外）一律 3×。
    const bool isBaseIdle = base.contains(position_) && state_ == ResidentState::Idle;
    const int drain = isBaseIdle ? std::max(0, rcfg.satietyDrainIdle)
                                 : std::max(0, rcfg.satietyDrainWork);
    const int cost = std::max(1, rcfg.satietyCostPerPoint);

    if (satiety_ > 0) {
        satietyDrainAccum_ += drain;
        while (satietyDrainAccum_ >= cost && satiety_ > 0) {
            satietyDrainAccum_ -= cost;
            --satiety_;
        }
    }

    if (satiety_ <= 0) {
        const RoleTraits traits = roleTraits(role_, rcfg);
        if (traits.immuneToHungerWeakening) {
            // 猎人特质：不会因饥饿进入虚弱或扣血，可继续正常打猎与归巢。
            weakened_ = false;
            starveDamageCooldown_ = 0;
            satietyDrainAccum_ = 0;
            return;
        }

        if (!weakened_) {
            weakened_ = true;
            result.enteredWeakened = true;
            starveDamageCooldown_ = std::max(1, rcfg.starveDamageIntervalTicks);
            if (state_ == ResidentState::Work) {
                releaseClaim(claims);
                clearTarget();
                state_ = ResidentState::Idle;
            }
        } else {
            if (starveDamageCooldown_ > 0) --starveDamageCooldown_;
            if (starveDamageCooldown_ <= 0) {
                const int before = hp_;
                hp_ = std::max(rcfg.minHpFloor, hp_ - std::max(0, rcfg.starveDamageAmount));
                if (hp_ < before) result.tookStarveDamage = true;
                starveDamageCooldown_ = std::max(1, rcfg.starveDamageIntervalTicks);
            }
        }
    }
}

int Resident::applyMeal(const ResidentConfig& rcfg) {
    const RoleTraits traits = roleTraits(role_, rcfg);
    const int before = satiety_;
    satiety_ = std::min(rcfg.maxSatiety, satiety_ + traits.meatSatietyRestore);
    if (satiety_ > 0) {
        weakened_ = false;
        starveDamageCooldown_ = 0;
    }
    eatCooldown_ = rcfg.eatCooldownTicks;
    return satiety_ - before;
}

ResidentStatusReport Resident::makeStatusReport(const ResidentConfig& rcfg) const {
    const RoleTraits traits = roleTraits(role_, rcfg);
    ResidentStatusReport report;
    report.residentId = id_;
    report.satiety = satiety_;
    report.maxSatiety = rcfg.maxSatiety;
    report.hp = hp_;
    report.maxHp = rcfg.maxHp;
    report.weakened = weakened_;
    report.meatSatietyRestore = traits.meatSatietyRestore;
    return report;
}

ActionResult Resident::execute(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                               const ResidentConfig& rcfg, const KingdomBase& base,
                               const std::vector<Vec2>& occupiedByOthers) {
    if (moveCooldown_ > 0) --moveCooldown_;
    if (attackCooldown_ > 0) --attackCooldown_;
    if (eatCooldown_ > 0) --eatCooldown_;

    ActionResult result;
    settlePhysiology(rcfg, base, claims, result);

    if (state_ != ResidentState::Rest) restHealAccum_ = 0;

    const bool inside = base.contains(position_);
    // 野外虚弱：原地待命，不移动、不工作、不归巢（扣血已在上面结算）。
    if (!(weakened_ && !inside)) {
        ActionResult action;
        switch (state_) {
            case ResidentState::Idle:
                break;
            case ResidentState::Rest:
                action = actRest(rcfg, base);
                break;
            case ResidentState::Return:
                action = actReturn(map, claims, rcfg, base, occupiedByOthers);
                break;
            case ResidentState::Work:
                switch (role_) {
                    case ResidentRole::Woodcutter:
                        action = actWorkWoodcutter(map, field, claims, rcfg, occupiedByOthers);
                        break;
                    case ResidentRole::Hunter:
                        action = actWorkHunter(map, field, claims, rcfg, occupiedByOthers);
                        break;
                    case ResidentRole::Miner:
                        action = actWorkMiner(map, claims, rcfg, occupiedByOthers);
                        break;
                }
                break;
        }
        result.deliveredType = action.deliveredType;
        result.deliveredAmount = action.deliveredAmount;
        result.treeFell = action.treeFell;
        result.preyKilled = action.preyKilled;
        result.oreMined = action.oreMined;
        result.oreDepleted = action.oreDepleted;
        result.healedInRest = action.healedInRest;
    }

    // ⑤ 吃生肉申请：仅据点内 Idle/Rest、冷却结束、饱食度 <= 触发线。
    // 这里只申报，不扣库存、不加饱食度；等 ⑥ 内核确认扣掉 1 块肉后回调 applyMeal。
    if (base.contains(position_) &&
        (state_ == ResidentState::Idle || state_ == ResidentState::Rest) &&
        eatCooldown_ == 0 && satiety_ <= rcfg.eatTriggerSatiety) {
        result.requestEatMeat = true;
    }
    return result;
}

ActionResult Resident::actRest(const ResidentConfig& rcfg, const KingdomBase& base) {
    ActionResult result;
    if (base.contains(position_) && satiety_ > 0 && hp_ < rcfg.maxHp) {
        ++restHealAccum_;
        const int interval = std::max(1, rcfg.restHealIntervalTicks);
        if (restHealAccum_ >= interval) {
            restHealAccum_ -= interval;
            const int before = hp_;
            hp_ = std::min(rcfg.maxHp, hp_ + std::max(0, rcfg.restHealAmount));
            if (hp_ > before) result.healedInRest = true;
        }
    } else {
        restHealAccum_ = 0;
    }
    if (satiety_ >= rcfg.restExitSatiety && hp_ >= rcfg.maxHp) {
        stateComplete_ = true;
    }
    return result;
}

ActionResult Resident::actWorkWoodcutter(GameMap& map, ResourceField& field,
                                         TargetClaimTable& claims, const ResidentConfig& rcfg,
                                         const std::vector<Vec2>& occupiedByOthers) {
    ActionResult result;
    if (!hasTarget_ || claimedEntityId_ == 0) return result;
    const Resource* tree = field.findById(claimedEntityId_);
    if (tree == nullptr || tree->type != ResourceType::Tree) {
        abandonWork(claims);
        return result;
    }
    target_ = tree->position;

    if (position_ == target_) {
        ++progress_;
        if (progress_ >= neededTicks_) {
            result.treeFell = true;
            const int yield = resourceInfo(ResourceType::Tree).yieldAmount;
            field.removeById(claimedEntityId_);
            finishWorkAndReturn(claims, CarryResource::Wood, yield);
        }
        return result;
    }

    if (moveCooldown_ > 0) return result;
    stepToward(map, target_, rcfg, occupiedByOthers);
    return result;
}

ActionResult Resident::actWorkHunter(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                                     const ResidentConfig& rcfg,
                                     const std::vector<Vec2>& occupiedByOthers) {
    ActionResult result;
    if (!hasTarget_ || claimedEntityId_ == 0) return result;
    const Resource* prey = field.findById(claimedEntityId_);
    if (prey == nullptr || !resourceIsAnimal(prey->type) || prey->hp <= 0) {
        abandonWork(claims);
        return result;
    }
    target_ = prey->position;

    if (manhattan(position_, target_) <= 1) {
        if (attackCooldown_ > 0) return result;
        int outYield = 0;
        if (!field.damageById(claimedEntityId_, attack_, outYield)) {
            abandonWork(claims);
            return result;
        }
        attackCooldown_ = std::max(1, rcfg.hunterAttackIntervalTicks);
        if (outYield > 0) {
            result.preyKilled = true;
            finishWorkAndReturn(claims, CarryResource::Meat, outYield);
        }
        return result;
    }

    if (moveCooldown_ > 0) return result;
    if (!occupiedByOther(target_, occupiedByOthers)) {
        stepToward(map, target_, rcfg, occupiedByOthers);
        return result;
    }
    // 猎物格恰好被队友占着：走到它相邻的空格继续接近（仍不侵占队友格）。
    std::vector<Vec2> goals;
    for (const Vec2& d : kCardinalDirs) {
        const Vec2 n = target_ + d;
        if (!map.isWalkable(n) || occupiedByOther(n, occupiedByOthers)) continue;
        goals.push_back(n);
    }
    sortByDistanceFrom(goals, position_);
    for (const Vec2& goal : goals) {
        if (stepToward(map, goal, rcfg, occupiedByOthers)) break;
    }
    return result;
}

ActionResult Resident::actWorkMiner(GameMap& map, TargetClaimTable& claims,
                                    const ResidentConfig& rcfg,
                                    const std::vector<Vec2>& occupiedByOthers) {
    ActionResult result;
    if (!hasTarget_ || !hasOreClaim_) return result;
    const Vec2 orePos = target_;
    if (map.at(orePos) != Tile::Ore || map.oreReserveAt(orePos) <= 0) {
        abandonWork(claims);
        return result;
    }

    if (!(position_ == workStandPos_)) {
        if (moveCooldown_ > 0) return result;
        if (manhattan(workStandPos_, orePos) != 1 || !map.isWalkable(workStandPos_) ||
            occupiedByOther(workStandPos_, occupiedByOthers)) {
            abandonWork(claims);
            return result;
        }
        stepToward(map, workStandPos_, rcfg, occupiedByOthers);
        return result;
    }

    ++progress_;
    if (progress_ >= neededTicks_) {
        const int actual = map.mineOreAt(orePos, map.oreYieldPerMine());
        if (actual > 0) {
            result.oreMined = true;
            result.oreDepleted = (map.at(orePos) != Tile::Ore || map.oreReserveAt(orePos) <= 0);
            finishWorkAndReturn(claims, CarryResource::Iron, actual);
        } else {
            abandonWork(claims);
        }
    }
    return result;
}

void Resident::deliverAtBase(ActionResult& result) {
    if (isCarrying()) {
        result.deliveredType = carryingType_;
        result.deliveredAmount = carryingAmount_;
    }
    carryingType_ = CarryResource::None;
    carryingAmount_ = 0;
    clearTarget();
    stateComplete_ = true;
}

ActionResult Resident::actReturn(GameMap& map, TargetClaimTable& claims, const ResidentConfig& rcfg,
                                 const KingdomBase& base,
                                 const std::vector<Vec2>& occupiedByOthers) {
    ActionResult result;
    if (base.contains(position_)) {
        releaseClaim(claims);
        deliverAtBase(result);
        return result;
    }
    if (moveCooldown_ > 0) return result;

    std::vector<Vec2> slots;
    for (int y = base.minY(); y <= base.maxY(); ++y) {
        for (int x = base.minX(); x <= base.maxX(); ++x) {
            const Vec2 slot{x, y};
            if (!map.inBounds(slot) || !map.isWalkable(slot)) continue;
            if (occupiedByOther(slot, occupiedByOthers)) continue;
            slots.push_back(slot);
        }
    }
    if (slots.empty()) return result;
    sortByDistanceFrom(slots, position_);
    for (const Vec2& slot : slots) {
        if (stepToward(map, slot, rcfg, occupiedByOthers)) break;
    }
    if (base.contains(position_)) {
        releaseClaim(claims);
        deliverAtBase(result);
    }
    return result;
}

bool Resident::stepToward(const GameMap& map, const Vec2& goal, const ResidentConfig& rcfg,
                          const std::vector<Vec2>& occupiedByOthers) {
    const std::vector<Vec2> path = findPathAvoiding(map, position_, goal, occupiedByOthers);
    if (path.empty()) return false;

    const Vec2 next = path.front();
    // 执行层二次硬校验：目标格绝不允许被任何其他王国实体占用。
    if (occupiedByOther(next, occupiedByOthers) || !map.isWalkable(next)) return false;
    const int cost = terrainMoveCost(map.at(next));
    if (cost <= 0) return false;

    position_ = next;
    moveCooldown_ = std::max(1, rcfg.moveIntervalTicks) * cost;
    return true;
}

void Resident::mixInto(Fingerprint& fp) const {
    fp.mix(id_);
    fp.mix(static_cast<int>(role_));
    fp.mix(attack_);
    fp.mix(attackCooldown_);

    fp.mix(position_.x);
    fp.mix(position_.y);
    fp.mix(static_cast<int>(state_));

    fp.mix(target_.x);
    fp.mix(target_.y);
    fp.mix(hasTarget_ ? 1 : 0);
    fp.mix(progress_);
    fp.mix(neededTicks_);

    fp.mix(hp_);
    fp.mix(satiety_);
    fp.mix(armor_);

    // v4 生理状态：一个都不能漏。
    fp.mix(satietyDrainAccum_);
    fp.mix(starveDamageCooldown_);
    fp.mix(eatCooldown_);
    fp.mix(restHealAccum_);
    fp.mix(weakened_ ? 1 : 0);

    fp.mix(moveCooldown_);
    fp.mix(committedTicks_);
    fp.mix(stateWasChosen_ ? 1 : 0);
    fp.mix(stateComplete_ ? 1 : 0);

    fp.mix(static_cast<int>(heldOrder_.task));
    mixDouble(fp, heldOrder_.weight);
    fp.mix(static_cast<int>(carryingType_));
    fp.mix(carryingAmount_);
    fp.mix(carryCapacity_);

    fp.mix(claimedEntityId_);
    fp.mix(hasOreClaim_ ? 1 : 0);
    fp.mix(claimedOrePos_.x);
    fp.mix(claimedOrePos_.y);
    fp.mix(workStandPos_.x);
    fp.mix(workStandPos_.y);
}

}  // namespace tk
