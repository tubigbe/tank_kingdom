// ============================================================================
// resident.cpp —— 个体层：伐木工 / 猎人 / 矿工 三职业共用四状态骨架（v4 Stage 1）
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
    {"Idle",      'o',  Color::BrightBlack},
    {"Work",      '@',  Color::BrightYellow},
    {"Return",    'R',  Color::BrightGreen},
    {"Rest",      'z',  Color::BrightCyan},
}};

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

constexpr Vec2 kNeighborDirs[4] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};

}  // namespace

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

const char* residentRoleName(ResidentRole role) {
    switch (role) {
        case ResidentRole::Woodcutter: return "Woodcutter";
        case ResidentRole::Hunter: return "Hunter";
        case ResidentRole::Miner: return "Miner";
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
    weakened_ = (satiety_ <= 0);
    switch (role_) {
        case ResidentRole::Woodcutter:
            attack_ = 0;
            carryCapacity_ = std::max(0, cfg.carryCapacity);
            break;
        case ResidentRole::Hunter:
            attack_ = std::max(0, cfg.hunterAttack);  // 唯一有攻击力的角色：10
            carryCapacity_ = std::max(0, cfg.hunterCarryCapacity);
            break;
        case ResidentRole::Miner:
            attack_ = 0;
            carryCapacity_ = std::max(0, cfg.minerCarryCapacity);
            break;
    }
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
    return std::find(occupiedByOthers.begin(), occupiedByOthers.end(), p) !=
           occupiedByOthers.end();
}

void Resident::clearTarget() {
    hasTarget_ = false;
    target_ = Vec2{0, 0};
    progress_ = 0;
    neededTicks_ = 1;
    workStandPos_ = Vec2{0, 0};
    invalidatePath();
}

void Resident::invalidatePath() {
    path_.clear();
    pathCursor_ = 0;
    pathTarget_ = Vec2{0, 0};
}

void Resident::releaseClaim(TargetClaimTable& claims) {
    claims.releaseByOwner(id_);
    claimedEntityId_ = 0;
    hasOreClaim_ = false;
    claimedOrePos_ = Vec2{0, 0};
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

    if (role_ == ResidentRole::Woodcutter) {
        for (const Resource& r : field.all()) {
            if (r.type != ResourceType::Tree) continue;
            probe.anyResource = true;
            const OwnerId owner = claims.ownerOf(TargetKey::entity(r.id));
            if (owner != 0 && owner != id_) {
                probe.sawClaimedByOther = true;
                continue;
            }
            sawFreeCandidate = true;
            // 伐木必须站到树格；若被其他王国实体占着，当前无法踏入（允许等待/换树）。
            if (occupiedByOther(r.position, occupiedByOthers)) continue;
            const int d = manhattan(position_, r.position);
            if (!probe.found || d < probe.best.distance) {
                probe.found = true;
                probe.best.kind = WorkOption::Kind::Tree;
                probe.best.entityId = r.id;
                probe.best.resource = &r;
                probe.best.position = r.position;
                probe.best.standPos = r.position;
                probe.best.distance = d;
            }
        }
    } else if (role_ == ResidentRole::Hunter) {
        for (const Resource& r : field.all()) {
            if (!resourceIsAnimal(r.type) || r.hp <= 0) continue;
            probe.anyResource = true;
            const OwnerId owner = claims.ownerOf(TargetKey::entity(r.id));
            if (owner != 0 && owner != id_) {
                probe.sawClaimedByOther = true;
                continue;
            }
            sawFreeCandidate = true;
            const int d = manhattan(position_, r.position);
            if (!probe.found || d < probe.best.distance) {
                probe.found = true;
                probe.best.kind = WorkOption::Kind::Animal;
                probe.best.entityId = r.id;
                probe.best.resource = &r;
                probe.best.position = r.position;
                probe.best.standPos = r.position;
                probe.best.distance = d;
            }
        }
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
            for (const Vec2& d : kNeighborDirs) {
                const Vec2 s = orePos + d;
                if (!map.isWalkable(s)) continue;
                if (occupiedByOther(s, occupiedByOthers)) continue;
                stands.push_back(s);
            }
            std::sort(stands.begin(), stands.end(), [&](const Vec2& a, const Vec2& b) {
                const int da = manhattan(position_, a);
                const int db = manhattan(position_, b);
                if (da != db) return da < db;
                if (a.y != b.y) return a.y < b.y;
                return a.x < b.x;
            });
            bool hasStand = false;
            Vec2 chosenStand{};
            for (const Vec2& s : stands) {
                if (s == position_) {
                    hasStand = true;
                    chosenStand = s;
                    break;
                }
                const std::vector<Vec2> path = map.findPath(
                    position_, s, [&](const Vec2& p) {
                        if (occupiedByOther(p, occupiedByOthers)) return 0;
                        return terrainMoveCost(map.at(p));
                    });
                if (!path.empty()) {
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
                probe.best.resource = nullptr;
                probe.best.position = orePos;
                probe.best.standPos = chosenStand;
                probe.best.distance = d;
            }
        }
    }

    if (!probe.found) {
        if (!probe.anyResource) {
            switch (role_) {
                case ResidentRole::Woodcutter: probe.unavailableReason = "地图上没有树了"; break;
                case ResidentRole::Hunter: probe.unavailableReason = "地图上没有可狩猎的动物"; break;
                case ResidentRole::Miner: probe.unavailableReason = "地图上没有可开采的矿脉"; break;
            }
        } else if (!sawFreeCandidate && probe.sawClaimedByOther) {
            switch (role_) {
                case ResidentRole::Woodcutter: probe.unavailableReason = "所有树已被队友锁定"; break;
                case ResidentRole::Hunter: probe.unavailableReason = "所有猎物已被队友锁定"; break;
                case ResidentRole::Miner: probe.unavailableReason = "所有矿脉已被队友锁定"; break;
            }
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
                      const std::vector<Vec2>& occupiedByOthers) {
    ++tick_;

    // 禁止心灵感应：只有站在 10x10 据点矩形内才同步本职业最新命令。
    if (base.contains(position_)) heldOrder_ = latestOrder;

    const WorkProbe probe = probeWork(map, field, claims, occupiedByOthers);
    const std::vector<Candidate> candidates = buildAndScore(map, field, base, dcfg, rcfg, probe);
    choose(candidates, dcfg);

    if (state_ == ResidentState::Work) {
        ensureWorkTarget(map, field, claims, probe, rcfg, occupiedByOthers);
    } else {
        // 离开 Work（含完成后转 Return、停工回 Idle）立即释放自己的认领。
        releaseClaim(claims);
    }
}

std::vector<Candidate> Resident::buildAndScore(const GameMap& map, const ResourceField& field,
                                               const KingdomBase& base,
                                               const DecisionConfig& dcfg,
                                               const ResidentConfig& rcfg,
                                               const WorkProbe& probe) const {
    (void)field;
    const bool hasCapacity = carryingAmount_ < carryCapacity_;
    const bool hasLoad = isCarrying();
    const bool outside = !base.contains(position_);
    const bool passiveOrder = heldOrder_.task == GroupTask::Standby;
    const bool workPossible = hasCapacity && probe.found;
    const bool canReturn = hasLoad || (outside && (passiveOrder || !workPossible));

    const double workDistance = probe.found ? static_cast<double>(probe.best.distance) : 0.0;
    const double maxDistance = static_cast<double>(std::max(1, map.width() + map.height()));
    const Weights weights{dcfg.alpha, dcfg.beta * heldOrder_.weight, dcfg.gamma, dcfg.delta};

    std::vector<Candidate> candidates;
    candidates.reserve(kResidentStateCount);
    for (int i = 0; i < kResidentStateCount; ++i) {
        const ResidentState state = static_cast<ResidentState>(i);
        const double selfFeature = selfFit(state, rcfg);
        const double groupFeature = heldOrder_.fit(state);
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
                // 野外虚弱：连 Return 都不可行，只能原地待命扣血（据点内虚弱仍可正常回巢/交货）。
                if (weakened_ && outside) {
                    candidate.feasible = false;
                    candidate.note = "野外虚弱，原地待命";
                } else if (!canReturn) {
                    candidate.feasible = false;
                    candidate.note = hasLoad ? "-" : (outside ? "尚有可用目标，继续旧令" : "在据点内且无背负");
                }
                break;
            case ResidentState::Rest:
                break;
        }
        candidates.push_back(candidate);
    }
    return candidates;
}

double Resident::selfFit(ResidentState state, const ResidentConfig& cfg) const {
    switch (state) {
        case ResidentState::Work: return 0.0;
        case ResidentState::Idle: return 0.1;
        case ResidentState::Return: return 0.0;
        case ResidentState::Rest: {
            const double hungry = urgency(static_cast<double>(satiety_), 0.0,
                                          static_cast<double>(cfg.maxSatiety));
            const double hurt =
                urgency(static_cast<double>(hp_), 0.0, static_cast<double>(cfg.maxHp));
            return std::max(hungry, hurt);
        }
    }
    return 0.0;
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
            // 移动中的动物：按 EntityId 跟踪到最新坐标，不因位置变化脱锁/重选。
            if (!(target_ == prey->position)) {
                target_ = prey->position;
                invalidatePath();
            }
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
        if (tree == nullptr || tree->type != ResourceType::Tree) {
            stateComplete_ = true;
            return;
        }
        if (!claims.claim(TargetKey::entity(tree->id), id_)) {
            stateComplete_ = true;
            return;
        }
        claimedEntityId_ = tree->id;
        hasTarget_ = true;
        target_ = tree->position;
        workStandPos_ = tree->position;
        progress_ = 0;
        neededTicks_ = std::max(1, resourceInfo(tree->type).harvestTicks);
        invalidatePath();
    } else if (choice.kind == WorkOption::Kind::Animal) {
        const Resource* prey = field.findById(choice.entityId);
        if (prey == nullptr || !resourceIsAnimal(prey->type) || prey->hp <= 0) {
            stateComplete_ = true;
            return;
        }
        if (!claims.claim(TargetKey::entity(prey->id), id_)) {
            stateComplete_ = true;
            return;
        }
        claimedEntityId_ = prey->id;
        hasTarget_ = true;
        target_ = prey->position;
        progress_ = 0;
        neededTicks_ = 1;
        invalidatePath();
    } else if (choice.kind == WorkOption::Kind::Ore) {
        if (map.at(choice.position) != Tile::Ore || map.oreReserveAt(choice.position) <= 0) {
            stateComplete_ = true;
            return;
        }
        if (!claims.claim(TargetKey::ore(choice.position), id_)) {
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
        invalidatePath();
    } else {
        stateComplete_ = true;
    }
}

// ---------------------------------------------------------------------------
// ⑤ 执行阶段
// ---------------------------------------------------------------------------
void Resident::settlePhysiology(const ResidentConfig& rcfg, const KingdomBase& base,
                                TargetClaimTable& claims, ActionResult& result) {
    const bool inside = base.contains(position_);

    if (satiety_ > 0) {
        // 1× / 3×：只有据点内 Idle 算“闲居”，其余状态与位置一律按工作强度消耗。
        const int drain = (inside && state_ == ResidentState::Idle) ? rcfg.satietyDrainIdle
                                                                   : rcfg.satietyDrainWork;
        if (drain > 0) satietyDrainAccum_ += drain;
        const int cost = rcfg.satietyCostPerPoint;
        if (cost > 0) {
            while (satiety_ > 0 && satietyDrainAccum_ >= cost) {
                satietyDrainAccum_ -= cost;
                --satiety_;
            }
        }
    }

    if (satiety_ <= 0) {
        const bool newlyWeakened = !weakened_;
        if (newlyWeakened) {
            // 刚进入虚弱：置位、报事件、装填第一次扣血倒计时（满 interval 后才扣第一滴血）。
            weakened_ = true;
            result.enteredWeakened = true;
            starveDamageCooldown_ = std::max(1, rcfg.starveDamageIntervalTicks);
            // 正在 Work 中进入虚弱：立刻释放认领、清目标并退出 Work（待命）。
            if (state_ == ResidentState::Work) {
                releaseClaim(claims);
                clearTarget();
                state_ = ResidentState::Idle;
            }
        } else {
            // 已虚弱：停止累加饱食消耗点；按倒计时扣血，最低 minHpFloor，绝不删实体。
            if (starveDamageCooldown_ > 0) --starveDamageCooldown_;
            if (starveDamageCooldown_ <= 0) {
                const int before = hp_;
                const int floorHp = rcfg.minHpFloor;
                hp_ = std::max(floorHp, hp_ - std::max(0, rcfg.starveDamageAmount));
                if (hp_ < before) result.tookStarveDamage = true;
                starveDamageCooldown_ = std::max(1, rcfg.starveDamageIntervalTicks);
            }
        }
    }
}

void Resident::applyMeal(const ResidentConfig& rcfg) {
    satiety_ = std::min(rcfg.maxSatiety, satiety_ + rcfg.meatSatietyRestore);
    if (satiety_ > 0) {
        weakened_ = false;
        starveDamageCooldown_ = 0;
    }
    eatCooldown_ = rcfg.eatCooldownTicks;
}

ResidentStatusReport Resident::makeStatusReport(const ResidentConfig& rcfg) const {
    ResidentStatusReport report;
    report.residentId = id_;
    report.satiety = satiety_;
    report.maxSatiety = rcfg.maxSatiety;
    report.hp = hp_;
    report.maxHp = rcfg.maxHp;
    report.weakened = weakened_;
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

    const bool inside = base.contains(position_);
    // 野外虚弱：原地待命，不移动、不工作、不归巢（连 Return 也被冻结）；扣血已在上面结算。
    if (!(weakened_ && !inside)) {
        ActionResult action;
        switch (state_) {
            case ResidentState::Idle: action = actIdle(); break;
            case ResidentState::Rest: action = actRest(); break;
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
                        action = actWorkMiner(map, field, claims, rcfg, occupiedByOthers);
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
    }

    // ⑤ 吃生肉申请：仅据点内 Idle/Rest、冷却结束、饱食度 <= 触发线。
    // 这里只申报，不扣库存、不加饱食度；等 ⑥ 内核确认扣掉 1 块肉后回调 applyMeal。
    if (inside && (state_ == ResidentState::Idle || state_ == ResidentState::Rest) &&
        eatCooldown_ == 0 && satiety_ <= rcfg.eatTriggerSatiety) {
        result.requestEatMeat = true;
    }
    return result;
}

ActionResult Resident::tick(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                           const GroupOrder& order, const KingdomBase& base,
                           const DecisionConfig& dcfg, const ResidentConfig& rcfg,
                           const std::vector<Vec2>& occupiedByOthers) {
    decide(map, field, claims, order, base, dcfg, rcfg, occupiedByOthers);
    return execute(map, field, claims, rcfg, base, occupiedByOthers);
}

ActionResult Resident::actIdle() { return ActionResult{}; }
ActionResult Resident::actRest() { return ActionResult{}; }

ActionResult Resident::actWorkWoodcutter(GameMap& map, ResourceField& field,
                                         TargetClaimTable& claims, const ResidentConfig& rcfg,
                                         const std::vector<Vec2>& occupiedByOthers) {
    ActionResult result;
    if (!hasTarget_ || claimedEntityId_ == 0) return result;
    const Resource* tree = field.findById(claimedEntityId_);
    if (tree == nullptr || tree->type != ResourceType::Tree) {
        releaseClaim(claims);
        clearTarget();
        stateComplete_ = true;
        return result;
    }
    target_ = tree->position;

    if (position_ == target_) {
        ++progress_;
        if (progress_ >= neededTicks_) {
            result.treeFell = true;
            carryingType_ = CarryResource::Wood;
            carryingAmount_ += resourceInfo(ResourceType::Tree).yieldAmount;
            field.removeById(claimedEntityId_);
            releaseClaim(claims);
            clearTarget();
            stateComplete_ = true;
            state_ = ResidentState::Return;  // 背负即转 Return，下一次 ④ 继续回据点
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
        releaseClaim(claims);
        clearTarget();
        stateComplete_ = true;
        return result;
    }
    // 每 tick 跟踪动物最新坐标（它在 ⑥ 才游荡）。
    target_ = prey->position;
    const int distance = manhattan(position_, target_);

    // 同格或四邻 1 格即可挥刀；不逃跑的动物按攻击间隔吃伤害。
    if (distance <= 1) {
        if (attackCooldown_ > 0) return result;
        int outYield = 0;
        const bool hit = field.damageById(claimedEntityId_, attack_, outYield);
        if (!hit) {
            releaseClaim(claims);
            clearTarget();
            stateComplete_ = true;
            return result;
        }
        attackCooldown_ = std::max(1, rcfg.hunterAttackIntervalTicks);
        if (outYield > 0) {
            result.preyKilled = true;
            carryingType_ = CarryResource::Meat;
            carryingAmount_ += outYield;  // 整只猎物一次性入背：牛3/羊2/鸡1
            releaseClaim(claims);
            clearTarget();
            stateComplete_ = true;
            state_ = ResidentState::Return;  // 击杀即转 Return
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
    for (const Vec2& d : kNeighborDirs) {
        const Vec2 n = target_ + d;
        if (!map.isWalkable(n) || occupiedByOther(n, occupiedByOthers)) continue;
        goals.push_back(n);
    }
    std::sort(goals.begin(), goals.end(), [&](const Vec2& a, const Vec2& b) {
        const int da = manhattan(position_, a);
        const int db = manhattan(position_, b);
        if (da != db) return da < db;
        if (a.y != b.y) return a.y < b.y;
        return a.x < b.x;
    });
    for (const Vec2& goal : goals) {
        if (stepToward(map, goal, rcfg, occupiedByOthers)) break;
    }
    return result;
}

ActionResult Resident::actWorkMiner(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                                    const ResidentConfig& rcfg,
                                    const std::vector<Vec2>& occupiedByOthers) {
    (void)field;
    ActionResult result;
    if (!hasTarget_ || !hasOreClaim_) return result;
    const Vec2 orePos = target_;
    if (map.at(orePos) != Tile::Ore || map.oreReserveAt(orePos) <= 0) {
        releaseClaim(claims);
        clearTarget();
        stateComplete_ = true;
        return result;
    }

    if (!(position_ == workStandPos_)) {
        if (moveCooldown_ > 0) return result;
        if (manhattan(workStandPos_, orePos) != 1 || !map.isWalkable(workStandPos_) ||
            occupiedByOther(workStandPos_, occupiedByOthers)) {
            // 站位被挡或失效：放弃本次锁定，下一 tick 只读决策重新选最近的可用矿脉/站位。
            releaseClaim(claims);
            clearTarget();
            stateComplete_ = true;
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
            carryingType_ = CarryResource::Iron;
            carryingAmount_ += actual;
            releaseClaim(claims);
            clearTarget();
            stateComplete_ = true;
            state_ = ResidentState::Return;  // 背负 3 铁矿转 Return
        } else {
            releaseClaim(claims);
            clearTarget();
            stateComplete_ = true;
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

    // 候选 = 据点矩形内、地图内、可通行、未被其他王国实体占用的空格。
    // 按到当前位置的曼哈顿距离升序（同行列坐标破平）；依次尝试直到有一条实际可走的路。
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
    std::sort(slots.begin(), slots.end(), [&](const Vec2& a, const Vec2& b) {
        const int da = manhattan(position_, a);
        const int db = manhattan(position_, b);
        if (da != db) return da < db;
        if (a.y != b.y) return a.y < b.y;
        return a.x < b.x;
    });
    for (const Vec2& slot : slots) {
        if (stepToward(map, slot, rcfg, occupiedByOthers)) break;
    }
    if (base.contains(position_)) {
        releaseClaim(claims);
        deliverAtBase(result);
    }
    return result;
}

// 沿加权最短路走一格：每次重新计算，回调把其他王国实体当前占位视为不可走(0)。
bool Resident::stepToward(const GameMap& map, const Vec2& goal, const ResidentConfig& rcfg,
                          const std::vector<Vec2>& occupiedByOthers) {
    path_ = map.findPath(position_, goal, [&](const Vec2& p) {
        if (occupiedByOther(p, occupiedByOthers)) return 0;
        return terrainMoveCost(map.at(p));
    });
    pathCursor_ = 0;
    pathTarget_ = goal;
    if (path_.empty()) return false;

    const Vec2 next = path_.front();
    // 执行层二次硬校验：目标格绝不允许被任何其他王国实体占用。
    if (occupiedByOther(next, occupiedByOthers) || !map.isWalkable(next)) {
        path_.clear();
        return false;
    }
    const int cost = terrainMoveCost(map.at(next));
    if (cost <= 0) {
        path_.clear();
        return false;
    }

    position_ = next;
    pathCursor_ = 1;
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

    fp.mix(static_cast<int>(path_.size()));
    fp.mix(static_cast<int>(pathCursor_));
    fp.mix(pathTarget_.x);
    fp.mix(pathTarget_.y);
    for (const Vec2& step : path_) {
        fp.mix(step.x);
        fp.mix(step.y);
    }
}

}  // namespace tk
