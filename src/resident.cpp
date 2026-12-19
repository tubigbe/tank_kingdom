// ============================================================================
// resident.cpp —— 个体层：伐木工的四状态打分与执行
// ============================================================================
#include "resident.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "fingerprint.h"
#include "map.h"
#include "resource.h"

namespace tk {
namespace {

// ---------------------------------------------------------------------------
// 状态表：名字、符号、颜色。顺序必须与 ResidentState 一致。
//   Idle   暗灰 o
//   Work   亮黄 @
//   Return 亮绿 R
//   Rest   亮青 z
// ---------------------------------------------------------------------------
struct StateInfo {
    const char* name;
    char glyph;
    Color color;
};

constexpr std::array<StateInfo, kResidentStateCount> kStateTable = {{
    //  name      glyph  color
    {"Idle",      'o',  Color::BrightBlack},
    {"Work",      '@',  Color::BrightYellow},
    {"Return",    'R',  Color::BrightGreen},
    {"Rest",      'z',  Color::BrightCyan},
}};

const StateInfo& infoOf(ResidentState state) {
    const std::size_t i = static_cast<std::size_t>(state);
    return kStateTable[i < kStateTable.size() ? i : 0];
}

// 把 double 的精确位模式折进指纹（β 权重是行为状态，不能四舍五入丢信息）。
void mixDouble(Fingerprint& fp, double value) {
    static_assert(sizeof(double) == sizeof(std::uint64_t), "64-bit IEEE double expected");
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    fp.mix(bits);
}

}  // namespace

const char* residentStateName(ResidentState state) { return infoOf(state).name; }
const char* residentStateGlyph(ResidentState state) { return &infoOf(state).glyph; }
Color residentStateColor(ResidentState state) { return infoOf(state).color; }

Resident::Resident(const Vec2& spawn, const ResidentConfig& cfg)
    : position_(spawn),
      hp_(cfg.maxHp),
      satiety_(cfg.maxSatiety),
      armor_(cfg.maxArmor),
      carryCapacity_(std::max(0, cfg.carryCapacity)) {}

// 统一地形移动代价 —— 全项目只此一份。
int Resident::terrainMoveCost(Tile tile) {
    switch (tile) {
        case Tile::Floor: return 1;
        case Tile::Water: return 2;  // 河里耗时是平地的 2 倍 => 速度减半
        case Tile::Wall:  return 0;
        case Tile::Ore:   return 0;
    }
    return 0;
}

void Resident::clearTarget() {
    hasTarget_ = false;
    target_ = Vec2{0, 0};
    progress_ = 0;
    neededTicks_ = 1;
    invalidatePath();
}

void Resident::invalidatePath() {
    path_.clear();
    pathCursor_ = 0;
}

// ---------------------------------------------------------------------------
// ③④ 只读阶段：同步命令（仅据点内）-> 打分 -> 选择 -> 规划目标
// ---------------------------------------------------------------------------
void Resident::decide(const GameMap& map, const ResourceField& field,
                      const GroupOrder& latestOrder, const KingdomBase& base,
                      const DecisionConfig& dcfg, const ResidentConfig& rcfg,
                      const std::vector<Vec2>& lockedByOthers) {
    ++tick_;

    // ---- 禁止心灵感应：只有人在据点范围内才接最新命令 ----
    // 野外个体不碰 latestOrder，严格沿用 heldOrder_；权重不因远程降压改变。
    if (base.contains(position_)) {
        heldOrder_ = latestOrder;
    }

    // ---- ③ 感知 + ④ 打分与选择：只读世界，只改自己的决策状态 ----
    const std::vector<Candidate> candidates = buildAndScore(map, field, base, dcfg, rcfg);
    choose(candidates, dcfg);

    // ---- 第二层决策：Work 的目标树（规则：最近且尽量避开队友锁） ----
    if (state_ == ResidentState::Work) ensureWorkTarget(field, lockedByOthers);
}

// ---------------------------------------------------------------------------
// ① 感知 + ② 打分
//     行为分 = α·自身需求 + (β * heldOrder_.weight)·群体契合度 + γ·环境 − δ·代价
// 四项特征先归一化到 [0,1]；群体项真实乘上手持命令的权重。
// ---------------------------------------------------------------------------
std::vector<Candidate> Resident::buildAndScore(const GameMap& map, const ResourceField& field,
                                               const KingdomBase& base,
                                               const DecisionConfig& dcfg,
                                               const ResidentConfig& rcfg) const {
    const Resource* nearestTree = field.nearestOf(position_, ResourceType::Tree);
    const bool anyTree = nearestTree != nullptr;
    const bool hasCapacity = carryingWood_ < carryCapacity_;
    const double treeDistance =
        anyTree ? static_cast<double>(manhattan(position_, nearestTree->position)) : 0.0;
    const double maxDistance = static_cast<double>(std::max(1, map.width() + map.height()));

    // ★ 关键：群体权重 = 基准 beta × 手持命令权重，而不是把权重乘进特征后丢掉。
    // 这样交货后 beta 从 1.0 降到 0.8，面板上的群体项会从 0.850 降到 0.680。
    const Weights weights{dcfg.alpha, dcfg.beta * heldOrder_.weight, dcfg.gamma, dcfg.delta};

    const bool hasWood = carryingWood_ > 0;
    const bool outside = !base.contains(position_);
    const bool passiveOrder = heldOrder_.task == GroupTask::Standby;
    const bool canReturn = hasWood || (outside && (passiveOrder || !anyTree));

    std::vector<Candidate> candidates;
    candidates.reserve(kResidentStateCount);

    for (int i = 0; i < kResidentStateCount; ++i) {
        const ResidentState state = static_cast<ResidentState>(i);

        const double selfFeature = selfFit(state, rcfg);
        // 群体任务契合度来自手持命令 —— 野外个体看不到新命令，契合度自然不变。
        const double groupFeature = heldOrder_.fit(state);
        const double envFeature = 0.0;
        // 只有去砍树才有"路远"的代价（δ 当前为 0；结构保留）。
        const double costFeature =
            (state == ResidentState::Work) ? -normalize(treeDistance, 0.0, maxDistance) : 0.0;

        Candidate candidate;
        candidate.state = state;
        candidate.terms = weigh(selfFeature, groupFeature, envFeature, costFeature, weights);

        // ---- 可行性：做不到的事标不可行，仍然显示在面板上 ----
        switch (state) {
            case ResidentState::Idle:
                break;
            case ResidentState::Work:
                if (!hasCapacity) {
                    candidate.feasible = false;
                    candidate.note = "已满载，先回据点交货";
                } else if (!anyTree) {
                    candidate.feasible = false;
                    candidate.note = "地图上没有树了";
                }
                break;
            case ResidentState::Return:
                if (!canReturn) {
                    candidate.feasible = false;
                    candidate.note = "在据点内且未背负木材";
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
        case ResidentState::Work:
            return 0.0;
        case ResidentState::Idle:
            return 0.1;
        case ResidentState::Return:
            return 0.0;  // 回据点本身不解决饥饿/伤势；保留给后续 α 阶梯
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

// ---------------------------------------------------------------------------
// ③ 选择：完成条件优先于承诺期；迟滞防止来回抖动。
// ---------------------------------------------------------------------------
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
// 目标规则：最近优先；优先避开队友已锁定的树，只剩最后一棵时可共用。
// 目标在只读决策阶段就锁定，真正动世界要等 ⑤ execute()。
// ---------------------------------------------------------------------------
void Resident::ensureWorkTarget(const ResourceField& field,
                                const std::vector<Vec2>& lockedByOthers) {
    if (state_ != ResidentState::Work) return;

    if (hasTarget_) {
        const Resource* existing = field.at(target_);
        if (existing != nullptr && existing->type == ResourceType::Tree) return;
        clearTarget();  // 目标被别人砍走了/不再是树，必须重选
    }
    if (carryingWood_ >= carryCapacity_) return;

    const Resource* tree = nullptr;
    if (!lockedByOthers.empty()) {
        tree = field.nearestOf(position_, ResourceType::Tree, lockedByOthers);
        if (tree == nullptr) {
            // 所有剩下的树都被队友锁着 => 只剩最后一棵（或已经被分完）；
            // 允许共用，避免两个人都因为谦让而站着不动。
            tree = field.nearestOf(position_, ResourceType::Tree);
        }
    } else {
        tree = field.nearestOf(position_, ResourceType::Tree);
    }

    if (tree == nullptr) {
        stateComplete_ = true;
        return;
    }

    target_ = tree->position;
    hasTarget_ = true;
    progress_ = 0;
    neededTicks_ = std::max(1, resourceInfo(tree->type).harvestTicks);
    invalidatePath();
}

// ---------------------------------------------------------------------------
// ⑤ 执行阶段
// ---------------------------------------------------------------------------
ActionResult Resident::execute(const GameMap& map, ResourceField& field, const ResidentConfig& rcfg,
                              const KingdomBase& base) {
    // 移动冷却：进入某格时已设为 interval * cost(next)。之后的每个 tick
    // （无论当前在走、砍还是看）都消耗 1；减到 0 才允许发起下一步。
    // 这样 Floor: 每 interval tick 一格；Water: 每 2*interval tick 一格，严格减半。
    if (moveCooldown_ > 0) --moveCooldown_;

    switch (state_) {
        case ResidentState::Idle: return actIdle(map, field, rcfg);
        case ResidentState::Work: return actWork(map, field, rcfg);
        case ResidentState::Return: return actReturn(map, field, rcfg, base);
        case ResidentState::Rest: return actRest(map, field, rcfg);
    }
    return ActionResult{};
}

ActionResult Resident::tick(const GameMap& map, ResourceField& field, const GroupOrder& order,
                           const KingdomBase& base, const DecisionConfig& dcfg,
                           const ResidentConfig& rcfg, const std::vector<Vec2>& lockedByOthers) {
    decide(map, field, order, base, dcfg, rcfg, lockedByOthers);
    return execute(map, field, rcfg, base);
}

ActionResult Resident::actIdle(const GameMap&, ResourceField&, const ResidentConfig&) {
    // 在据点内待命：站着不动。
    return ActionResult{};
}

ActionResult Resident::actRest(const GameMap&, ResourceField&, const ResidentConfig&) {
    // 保留状态：α 打开、饱食度可恢复后这里才有实际动作。
    return ActionResult{};
}

ActionResult Resident::actWork(const GameMap& map, ResourceField& field,
                               const ResidentConfig& rcfg) {
    ActionResult result;

    // 目标由 decide() 阶段的 ensureWorkTarget() 锁定。这里只执行。
    if (!hasTarget_) return result;
    const Resource* tree = field.at(target_);
    if (tree == nullptr || tree->type != ResourceType::Tree) {
        // 队友在我之前砍走了共用的最后一棵树：本次落空，重新决策。
        clearTarget();
        stateComplete_ = true;
        return result;
    }

    // ---- 已到树下 → 砍 ----
    if (position_ == target_) {
        ++progress_;
        if (progress_ >= neededTicks_) {
            // ★ 砍倒只增加"背负"，不申报入库、不给王国木材。
            //   ActionResult.woodGained 保持 0，直到回据点交货才申报。
            result.treeFell = true;
            carryingWood_ += resourceInfo(tree->type).yieldAmount;
            field.removeAt(target_);
            clearTarget();
            stateComplete_ = true;
        }
        return result;
    }

    // ---- 还没到 → 冷却好了就沿加权最短路走一步 ----
    if (moveCooldown_ > 0) return result;
    stepToward(map, target_, rcfg);
    return result;
}

ActionResult Resident::actReturn(const GameMap& map, ResourceField&,
                                 const ResidentConfig& rcfg, const KingdomBase& base) {
    ActionResult result;

    // 踏入（或已经位于）据点范围的这一刻交货：申报并清空背负。
    auto deliverIfInside = [&]() -> bool {
        if (!base.contains(position_)) return false;
        if (carryingWood_ > 0) {
            result.woodGained = carryingWood_;
            carryingWood_ = 0;
        }
        clearTarget();
        stateComplete_ = true;
        return true;
    };
    if (deliverIfInside()) return result;

    if (moveCooldown_ > 0) return result;

    // 规则目标：据点中心（步行中途一旦进入 3x3 范围就交货，不必走到中心）。
    stepToward(map, base.center, rcfg);
    deliverIfInside();
    return result;
}

// 沿加权最短路走一格。路径缓存：目标没变就不重算；换目标由 clearTarget
// 负责作废缓存。寻路与冷却使用同一个 Resident::terrainMoveCost。
bool Resident::stepToward(const GameMap& map, const Vec2& target, const ResidentConfig& rcfg) {
    if (pathCursor_ >= path_.size() || !(pathTarget_ == target)) {
        path_ = map.findPath(position_, target, [&map](const Vec2& p) {
            return Resident::terrainMoveCost(map.at(p));
        });
        pathCursor_ = 0;
        pathTarget_ = target;
    }
    if (pathCursor_ >= path_.size()) return false;

    const Vec2 next = path_[pathCursor_];
    if (!map.isWalkable(next)) {
        invalidatePath();
        return false;
    }
    const int cost = Resident::terrainMoveCost(map.at(next));
    if (cost <= 0) {
        invalidatePath();
        return false;
    }

    position_ = next;
    ++pathCursor_;
    // ★ 唯一的速度设置点：进入下一格的冷却 = 基础间隔 × 该格代价。
    moveCooldown_ = std::max(1, rcfg.moveIntervalTicks) * cost;
    return true;
}

// ---------------------------------------------------------------------------
// 全部行为状态折进指纹
// ---------------------------------------------------------------------------
void Resident::mixInto(Fingerprint& fp) const {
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

    fp.mix(moveCooldown_);
    fp.mix(committedTicks_);
    fp.mix(stateWasChosen_ ? 1 : 0);
    fp.mix(stateComplete_ ? 1 : 0);

    // 手持命令与背负木材：它们变了，后续评分/交货就不同 => 必须进指纹。
    fp.mix(static_cast<int>(heldOrder_.task));
    mixDouble(fp, heldOrder_.weight);
    fp.mix(carryingWood_);
    fp.mix(carryCapacity_);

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
