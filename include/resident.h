// ============================================================================
// resident.h —— 个体层
// ----------------------------------------------------------------------------
// 这一个类里同时发生了两件事，必须分清楚：
//
//   **决策**（选哪个状态）—— 用打分。可扩展、可解释、可调权重。
//   **执行**（怎么把这个状态做出来）—— 用规则。现在只有"走到树下、砍"。
//
// 为什么目标的选择（去砍哪棵树）不用打分：
//   因为"最近的树"没有争议，它是个**规则**不是个**权衡**。
//   等出现争议（近的树旁边有怪物 vs 远的树很安全），
//   再把它升级成第二层打分 —— 用的是同一个 decision.h，白拿。
//
// ----------------------------------------------------------------------------
// 【一个 tick 里发生的事，顺序不能乱】
//
//     buildAndScore()  只读：这一 tick 的世界是什么样，我各个选择各值多少分
//     choose()         只读世界，只改自己：选状态（含完成条件 + 迟滞）
//     act()            到这里才允许改世界：走一步 / 砍一刀
//
// 这三步的边界就是"同步时钟"的边界。如果让 buildAndScore 顺手挪一下位置，
// 遍历顺序就会偷偷影响结果 —— 而且不报错，只在某天表现为"两次跑不一样"。
//
// 【这个类里所有的状态，将来都必须进指纹】
//   position_ / state_ / target_ / progress_ / moveCooldown_ / committedTicks_
// 漏掉任何一个，它就是"隐藏状态"：两次跑可能不一样，而你还查不出为什么。
// 判断标准很简单：**这个东西变了，后面的行为会不同吗？** 会 → 进指纹。
// ----------------------------------------------------------------------------
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "color.h"
#include "config.h"
#include "contract.h"
#include "decision.h"
#include "vec2.h"

namespace tk {

class GameMap;
class ResourceField;
class Fingerprint;

// 状态的外观。放在这里是为了让渲染器保持"哑"的 ——
// 渲染器不该自己写一个 switch(state) 来决定画什么符号。
const char* residentStateGlyph(ResidentState state);
Color residentStateColor(ResidentState state);

// ---------------------------------------------------------------------------
// 一个候选：某个状态 + 它的分数分解 + 可行性
//
// ⚠ feasible 这个字段很重要，它对应一条踩过的教训：
//     **买不起 = 根本不许赢，不是"分数低一点"。**
//   （上游有个 bug 是"买不起的候选只是 score *= 0.08，当所有候选都很差时
//     它照样拿第一，然后库存被扣成 -15"。）
//   所以"做不到的事"不进打分，直接标成不可行 —— 但它**仍然显示在面板上**，
//   因为"我想干但干不了"和"我压根没想过"是两件完全不同的事，
//   你要能一眼分清。
// ---------------------------------------------------------------------------
struct Candidate {
    ResidentState state = ResidentState::Idle;
    ScoreTerms terms;             // 四项分解，面板要逐项显示
    bool feasible = true;
    const char* note = "";        // 不可行的原因，给面板看

    [[nodiscard]] double total() const { return feasible ? terms.total() : 0.0; }
};

// 一次决策的记录 —— 这就是"唯一的为什么面板"的数据来源
struct DecisionRecord {
    std::uint64_t tick = 0;
    ResidentState from = ResidentState::Idle;
    ResidentState to = ResidentState::Idle;
    bool switched = false;
    const char* reason = "";
    std::vector<Candidate> top;  // 最多 3 条，按分数降序
};

class Resident {
public:
    Resident() = default;
    Resident(const Vec2& spawn, const ResidentConfig& cfg);

    // -----------------------------------------------------------------------
    // 一 tick。
    //
    // 参数里**没有 deltaMs**：逻辑时间就是 tick 计数，不看现实时间。
    // 参数里也**没有 Rng**：个体层现在不需要随机性。
    //   —— 这不是偶然。它意味着"给定同样的输入，个体一定给同样的输出"，
    //      于是个体层可以脱离整个世界单独测（verify 里就是这么干的）。
    //      哪天你发现必须给它塞一个 Rng，先问一句：那个随机性真的必要吗？
    //
    // 返回值是"我干了什么"，由内核落盘。个体不自己记账 ——
    // 一个事实，一个权威副本。
    // -----------------------------------------------------------------------
    ActionResult tick(const GameMap& map, ResourceField& field, const GroupOrder& order,
                      const DecisionConfig& dcfg, const ResidentConfig& rcfg);

    // --- 只读查询（渲染与自检用）---
    const Vec2& position() const { return position_; }
    ResidentState state() const { return state_; }

    bool hasTarget() const { return hasTarget_; }
    const Vec2& target() const { return target_; }
    int progress() const { return progress_; }
    int neededTicks() const { return neededTicks_; }

    int hp() const { return hp_; }
    int satiety() const { return satiety_; }
    int armor() const { return armor_; }

    int committedTicks() const { return committedTicks_; }

    const std::vector<Candidate>& lastCandidates() const { return lastCandidates_; }
    const std::optional<DecisionRecord>& lastDecision() const { return lastDecision_; }
    std::uint64_t decisionCount() const { return decisionCount_; }
    std::uint64_t tick() const { return tick_; }

    // -----------------------------------------------------------------------
    // 把这个个体的**全部**状态折进指纹。
    //
    // ⚠ 这是本项目最容易出静默 bug 的地方。上面那些 private 成员里，
    //   每一个都影响后续行为，所以每一个都必须在这里出现：
    //     位置 / 状态 / 目标 / 进度 / 需要几 tick / 血量 / 饱食度 / 护甲 /
    //     移动冷却 / 承诺计数 / 两个 bool 标记 / 缓存的路径
    //
    //   特别容易被忘的是 **moveCooldown_ 和 path_** ——
    //   它们是"内部记账"，看起来不像状态，但它们确实会改变下一步做什么。
    //   判据永远是那一句：**它变了，后面的行为会不同吗？**
    //
    //   不折进去的只有 tick_ / decisionCount_ / lastDecision_ 这类纯观测量：
    //   它们变了不影响行为，折进去反而会让指纹无谓地抖动。
    // -----------------------------------------------------------------------
    void mixInto(Fingerprint& fp) const;

private:
    // ① 感知 + ② 打分（纯只读：不改自己，也不改世界）
    [[nodiscard]] std::vector<Candidate> buildAndScore(const GameMap& map,
                                                       const ResourceField& field,
                                                       const GroupOrder& order,
                                                       const DecisionConfig& dcfg,
                                                       const ResidentConfig& rcfg) const;

    // ③ 选择：完成条件优先于承诺期，然后才轮到分数和切换余量
    void choose(const std::vector<Candidate>& candidates, const DecisionConfig& dcfg);

    // ④ 执行（到这里才允许改世界）
    ActionResult act(const GameMap& map, ResourceField& field, const ResidentConfig& rcfg);
    ActionResult actIdle(const GameMap& map, ResourceField& field, const ResidentConfig& rcfg);
    ActionResult actWork(const GameMap& map, ResourceField& field, const ResidentConfig& rcfg);
    ActionResult actRest(const GameMap& map, ResourceField& field, const ResidentConfig& rcfg);

    // 第二层决策：状态内部的"选哪个目标"。现在只有一条规则 —— 最近优先。
    //
    // 刻意**不加 [[nodiscard]]**：调用方（actWork）不关心这一步成没成 ——
    // 走不动就下一 tick 再走，没有后果。
    // [[nodiscard]] 要用在"忽略返回值就是 bug"的地方（比如 shouldSwitch），
    // 到处乱加只会让人学会用 (void) 去压警告，反而失去意义。
    bool stepToward(const GameMap& map, const Vec2& target);

    // α 项的特征：这个状态对我自己的需求有多大帮助
    [[nodiscard]] double selfFit(ResidentState state, const ResidentConfig& rcfg) const;

    void clearTarget();
    void invalidatePath();  // 丢掉缓存的路径，下次用时会重算

    // ---------------- 状态（全部必须进指纹）----------------
    Vec2 position_{};
    ResidentState state_ = ResidentState::Idle;

    Vec2 target_{};
    bool hasTarget_ = false;
    int progress_ = 0;
    int neededTicks_ = 1;

    int hp_ = 100;
    int satiety_ = 100;  // v1 挂常量，不参与决策（见 config.h）
    int armor_ = 0;      // 同上

    int moveCooldown_ = 0;
    int committedTicks_ = 0;
    bool stateWasChosen_ = false;  // 当前状态是"我选的"吗（初始状态不算）
    bool stateComplete_ = false;   // 上一次执行把活干完了吗

    std::vector<Vec2> path_;
    std::size_t pathCursor_ = 0;
    Vec2 pathTarget_{};

    // ---------------- 观测用（不影响行为，不进指纹）----------------
    std::uint64_t tick_ = 0;
    std::uint64_t decisionCount_ = 0;
    std::vector<Candidate> lastCandidates_;
    std::optional<DecisionRecord> lastDecision_;
};

}  // namespace tk
