// ============================================================================
// resident.cpp —— 个体层的实现
//
// 阅读顺序建议：
//   tick()           → 看清三段式的骨架
//   buildAndScore()  → 看那个公式怎么落地
//   choose()         → 看完成条件与迟滞怎么配合
//   actWork()        → 看第二层决策（选目标）与完成条件
// ============================================================================
#include "resident.h"

#include <algorithm>
#include <array>

#include "map.h"
#include "resource.h"
#include "fingerprint.h"

namespace tk {
namespace {

// ---------------------------------------------------------------------------
// 状态表：名字、符号、颜色。
// 加一个状态就是加一行 —— 渲染器完全不需要改。
// ---------------------------------------------------------------------------
struct StateInfo {
    const char* name;
    char glyph;
    Color color;
};

constexpr std::array<StateInfo, kResidentStateCount> kStateTable = {{
    //  name    glyph  color
    {"Idle",   'o',  Color::BrightBlack},
    {"Work",   '@',  Color::BrightYellow},
    {"Rest",   'z',  Color::BrightCyan},
}};

const StateInfo& infoOf(ResidentState state) {
    const std::size_t i = static_cast<std::size_t>(state);
    return kStateTable[i < kStateTable.size() ? i : 0];
}

}  // namespace

const char* residentStateName(ResidentState state) { return infoOf(state).name; }
const char* residentStateGlyph(ResidentState state) { return &infoOf(state).glyph; }
Color residentStateColor(ResidentState state) { return infoOf(state).color; }

// 注意：residentStateGlyph 返回的是**指向表里那个字符的指针**，
// 不是局部变量的地址。表的生命周期是整个程序，所以这个指针永远有效。
// 如果写成 `char c = ...; return &c;` 就是返回悬垂指针 —— 经典的未定义行为。

Resident::Resident(const Vec2& spawn, const ResidentConfig& cfg)
    : position_(spawn),
      hp_(cfg.maxHp),
      satiety_(cfg.maxSatiety),
      armor_(cfg.maxArmor) {}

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
// 一 tick 的三段
// ---------------------------------------------------------------------------
ActionResult Resident::tick(const GameMap& map, ResourceField& field, const GroupOrder& order,
                            const DecisionConfig& dcfg, const ResidentConfig& rcfg) {
    ++tick_;

    // ---- ① 感知 + ② 决策：只读 ----
    // 这两步完全不碰世界：不移动、不采集、不改资源。
    // 所以"谁来处理、按什么顺序处理"不会影响结果 —— 这就是同步时钟。
    const std::vector<Candidate> candidates = buildAndScore(map, field, order, dcfg, rcfg);
    choose(candidates, dcfg);

    // ---- ③ 执行：到这里才允许改世界 ----
    const ActionResult result = act(map, field, rcfg);

    // 产出不记在自己账上，回报给内核（见 contract.h）
    return result;
}

// ---------------------------------------------------------------------------
// ① 感知 + ② 打分
//
// 这个函数是那个公式的落地：
//     行为分 = α·自身需求 + β·群体任务 + γ·环境 − δ·代价
//
// 四个特征**全部先归一化到 [0,1]**，然后才交给 weigh()。
// 这一步不能省：血量 0..100 和距离 0..50 直接相加，
// 等于让量纲替你决定谁的影响力大 —— 而那是个静默失效，
// 症状是"某个权重怎么调都没感觉"。
// ---------------------------------------------------------------------------
std::vector<Candidate> Resident::buildAndScore(const GameMap& map, const ResourceField& field,
                                               const GroupOrder& order,
                                               const DecisionConfig& dcfg,
                                               const ResidentConfig& rcfg) const {
    // ---- 先把这个 tick 的世界事实查清楚 ----
    const Resource* nearestTree = field.nearest(position_);
    const bool canWork = (nearestTree != nullptr);
    const double treeDistance =
        canWork ? static_cast<double>(manhattan(position_, nearestTree->position)) : 0.0;

    // 归一化的分母：地图对角线长度量级。用它把"距离"压到 0..1。
    const double maxDistance = static_cast<double>(map.width() + map.height());

    const Weights weights{dcfg.alpha, dcfg.beta, dcfg.gamma, dcfg.delta};

    std::vector<Candidate> candidates;
    candidates.reserve(kResidentStateCount);

    for (int i = 0; i < kResidentStateCount; ++i) {
        const ResidentState state = static_cast<ResidentState>(i);

        // 特征 1（α）：这个状态对我自己的需求有多大帮助
        const double selfFeature = selfFit(state, rcfg);

        // 特征 2（β）：群体任务契合度。**王国影响个体的那条线，终点在这里。**
        const double groupFeature = order.fit(state);

        // 特征 3（γ）：环境。v1 恒 0。
        //
        // ⚠ 留个记号：一个"对所有候选给一样分"的特征不该待在打分里 ——
        //   它对 argmax 没有任何影响，只会浪费一次乘法和一行日志。
        //   等 γ 要打开时，它必须能**区分候选**（比如"这个目标旁边有没有怪物"），
        //   否则它就该挪到候选生成阶段去当过滤条件。
        const double envFeature = 0.0;

        // 特征 4（δ）：代价。只有"去干活"才有代价（要跑过去），待命和休息不用动。
        // 注意是**负数**：跑得越远越不值。
        const double costFeature =
            (state == ResidentState::Work) ? -normalize(treeDistance, 0.0, maxDistance) : 0.0;

        Candidate candidate;
        candidate.state = state;
        candidate.terms = weigh(selfFeature, groupFeature, envFeature, costFeature, weights);

        // ---- 可行性过滤 ----
        // "做不到的事"不进打分。它仍然会显示在面板上（带 note），
        // 因为"我想干但干不了"和"我压根没想过"是两件不同的事。
        if (state == ResidentState::Work && !canWork) {
            candidate.feasible = false;
            candidate.note = "地图上没有树了";
        }

        candidates.push_back(candidate);
    }

    return candidates;
}

// ---------------------------------------------------------------------------
// α 项的特征：这个状态对我自己的需求有多大帮助
//
// ⚠ v1 里 hp / satiety / armor 全挂常量，加上 α 本身也是 0 ——
//   两层保险，确保这一版个体完全听群体的。所以下面的计算现在恒等于 0。
//   结构留着，因为它就是"测试阶梯第 1 级"要打开的那个开关：
//   等饱食度开始下降、α 调成非 0，个体就会第一次**拒绝**群体的命令。
//   那一刻三层架构才真的活了。
// ---------------------------------------------------------------------------
double Resident::selfFit(ResidentState state, const ResidentConfig& cfg) const {
    switch (state) {
        case ResidentState::Work:
            // 干活不解决任何自身需求 —— 它只消耗你。
            return 0.0;

        case ResidentState::Idle:
            // 站着比躺着强一点点（不消耗，也不恢复）
            return 0.1;

        case ResidentState::Rest: {
            // 越饿 / 越缺血，休息越值钱。取两者中最急的那个。
            //
            // 用 urgency()（三次方的凸函数）而不是线性：
            // 线性加权和允许"盔甲厚"抵消"快死了"，而这两件事**不该互相抵消**。
            // 凸函数让它在接近危险时自己压过其它所有项。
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
// ③ 选择
//
// 判定顺序**不能乱**，每一步挡掉一类情况：
//
//   1. 已经是最优            → 什么都不做
//   2. 当前状态不可行了      → 强制换（比如树被砍光了）
//   3. 任务刚完成            → **豁免承诺期**，重新评估
//   4. 还在承诺期内          → 不换（防抖）
//   5. 优势不足切换余量      → 不换（防抖）
//   6. 以上都不是            → 换
//
// 第 3 条是关键：**完成条件优先于承诺期**。
// 活干完了就该重新选，不能被"还没到承诺期"按在原地砍空气。
// ---------------------------------------------------------------------------
void Resident::choose(const std::vector<Candidate>& candidates, const DecisionConfig& dcfg) {
    const ResidentState previous = state_;

    // 消费掉"上次执行完成了吗"这个标记（由 act() 设置）
    const bool justCompleted = stateComplete_;
    stateComplete_ = false;

    // 当前状态在这一 tick 的分数与可行性
    double currentScore = 0.0;
    bool currentFeasible = false;

    // 分数最高的**可行**候选
    const Candidate* best = nullptr;

    for (const Candidate& c : candidates) {
        if (c.state == state_) {
            currentScore = c.total();
            currentFeasible = c.feasible;
        }
        if (!c.feasible) continue;  // 做不到的事，不许赢
        if (best == nullptr || c.total() > best->total()) best = &c;
    }
    if (best == nullptr) return;  // 理论上不可能：Idle 永远可行

    bool switchNow = false;
    const char* reason = "";

    if (best->state == state_) {
        reason = "已是最优";
    } else if (!currentFeasible) {
        switchNow = true;
        reason = "当前状态已不可行";
    } else if (stateWasChosen_ && !justCompleted && committedTicks_ < dcfg.commitTicks) {
        // 承诺期只对"我自己选的状态"生效。一局开头那个初始状态不算 ——
        // 否则开局要先发呆 10 tick 才准动，看起来像卡住了。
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
        clearTarget();  // 换了状态，旧目标作废 —— 不然会带着旧目标进新状态
    } else {
        ++committedTicks_;
    }

    // ---- 记决策账本 ----
    lastCandidates_ = candidates;

    DecisionRecord record;
    record.tick = tick_;
    record.from = previous;
    record.to = state_;
    record.switched = switchNow;
    record.reason = reason;

    // top 3 —— 用 decision.h 的机制，因为"记前几名"这件事三层都要用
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
// ④ 执行
// ---------------------------------------------------------------------------
ActionResult Resident::act(const GameMap& map, ResourceField& field, const ResidentConfig& rcfg) {
    // 用 switch 分发到每个状态自己的执行函数。
    // 加一个状态 = 加一个 case + 写一个新函数，别的地方不用动。
    switch (state_) {
        case ResidentState::Idle: return actIdle(map, field, rcfg);
        case ResidentState::Work: return actWork(map, field, rcfg);
        case ResidentState::Rest: return actRest(map, field, rcfg);
    }
    return ActionResult{};
}

ActionResult Resident::actIdle(const GameMap&, ResourceField&, const ResidentConfig&) {
    // 待命：站着不动。
    // 将来这里会有闲散行为（四处看看、往同伴身边凑），但现在没有 ——
    // 而"什么都不做"本身就是一个有效的状态，不需要为它编造行为。
    return ActionResult{};
}

ActionResult Resident::actRest(const GameMap&, ResourceField&, const ResidentConfig&) {
    // 休息：站着恢复。
    //
    // ⚠ v1 里饱食度是常量，所以这里**没有可恢复的量** —— 它是空转的。
    //   这是知情的取舍：这一版只测"伐木工能不能正常砍树"，
    //   不想让恢复机制混进来干扰判断。
    //   等 α 打开、饱食度开始下降，这里加上 `satiety_ += 2` 就立刻有意义了。
    return ActionResult{};
}

ActionResult Resident::actWork(const GameMap& map, ResourceField& field,
                               const ResidentConfig& rcfg) {
    ActionResult result;

    // ---- 完成条件 1：目标树没了（被别人砍了，或者被采走了）----
    if (hasTarget_ && field.at(target_) == nullptr) {
        clearTarget();
        stateComplete_ = true;
        return result;
    }

    // ---- 没有目标 → 第二层决策：用规则挑一个（最近优先）----
    //
    // 为什么是规则不是打分：因为"最近的树"没有争议。
    // 等出现争议（近的树旁边有怪物 vs 远的树很安全），
    // 再把它升级成第二层打分 —— 用的是同一个 decision.h。
    if (!hasTarget_) {
        const Resource* tree = field.nearest(position_);
        if (tree == nullptr) {
            stateComplete_ = true;  // 完成条件 2：地图上没树了
            return result;
        }
        target_ = tree->position;
        hasTarget_ = true;
        progress_ = 0;
        neededTicks_ = std::max(1, resourceInfo(tree->type).harvestTicks);
        invalidatePath();
    }

    // ---- 还没走到 → 走一步 ----
    if (!(position_ == target_)) {
        if (moveCooldown_ > 0) {
            --moveCooldown_;
            return result;
        }
        moveCooldown_ = std::max(1, rcfg.moveIntervalTicks) - 1;
        stepToward(map, target_);
        return result;
    }

    // ---- 到了 → 砍 ----
    ++progress_;
    if (progress_ >= neededTicks_) {
        const Resource* tree = field.at(target_);
        if (tree != nullptr) {
            result.woodGained = resourceInfo(tree->type).yieldAmount;
            result.treeFell = true;
            field.removeAt(target_);
        }
        clearTarget();
        stateComplete_ = true;  // 干完了 → 下一 tick 重新决策
    }
    return result;
}

// ---------------------------------------------------------------------------
// 走一格：沿 BFS 最短路
//
// 路径是缓存的：目标没变就不重算。
// 换目标时要 invalidatePath()，否则会沿着"去旧目标的路"走一段 ——
// 这种 bug 看起来像"它绕了个莫名其妙的弯"，很难联想到是缓存没清。
// ---------------------------------------------------------------------------
bool Resident::stepToward(const GameMap& map, const Vec2& target) {
    if (pathCursor_ >= path_.size() || !(pathTarget_ == target)) {
        path_ = map.findPath(position_, target);
        pathCursor_ = 0;
        pathTarget_ = target;
    }
    if (pathCursor_ >= path_.size()) return false;  // 没路（理论上不该发生：地图保证连通）

    const Vec2 next = path_[pathCursor_];
    if (!map.isWalkable(next)) {
        invalidatePath();  // 缓存失效，作废重来
        return false;
    }

    position_ = next;
    ++pathCursor_;
    return true;
}

// ---------------------------------------------------------------------------
// 全部状态折进指纹（逐项对照 resident.h 里的成员清单）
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

    // 缓存的路径也算状态：路径不同，下一步走的方向就不同。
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
