// ============================================================================
// resident.h —— 个体层：伐木工（四状态 + 背负 + 据点内同步命令）
// ----------------------------------------------------------------------------
// 一个伐木工每 tick 分两段参与全局七段钟：
//   decide()  —— ③④ 只读世界：据点内同步 heldOrder_ -> 打分 -> 选状态 -> 规划目标
//   execute() —— ⑤ 执行：走一步 / 砍倒（只增加背负）/ 回据点交货（申报）
// 单测/单人可以继续用 tick() = decide() + execute() 的便捷封装。
//
// 【禁止心灵感应】
// 每个 Resident 私有 heldOrder_。只有当 position 落在 KingdomBase 范围内时，
// decide() 开头才把它刷新为群体层最新 GroupOrder；野外严格沿用出门前的旧令。
// 群体系数真正乘进评分：群体项 = DecisionConfig::beta * heldOrder_.weight * fit。
//
// 【权威账本】
// 砍倒树只增加 carryingWood_，ActionResult.woodGained 仍为 0；
// 踏入据点范围交货时才申报 woodGained 并清空背负。木材库存只在内核入账。
//
// 【统一地形代价】
// terrainMoveCost(Tile)：Floor=1, Water=2, Wall/Ore=0。
// 加权寻路回调与移动冷却 moveCooldown_ = moveIntervalTicks * cost(next)
// 共用这一个函数，因此水中速度严格减半且寻路与真实速度不漂移。
// ============================================================================
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "color.h"
#include "config.h"
#include "contract.h"
#include "decision.h"
#include "kingdom_base.h"
#include "vec2.h"

namespace tk {

class GameMap;
class ResourceField;
class Fingerprint;
enum class Tile;

// 状态的外观（渲染器保持哑的，只查表）。
const char* residentStateGlyph(ResidentState state);
Color residentStateColor(ResidentState state);

struct Candidate {
    ResidentState state = ResidentState::Idle;
    ScoreTerms terms;             // 四项分解，面板逐项显示
    bool feasible = true;
    const char* note = "";        // 不可行原因
    [[nodiscard]] double total() const { return feasible ? terms.total() : 0.0; }
};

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

    // 统一地形移动代价：Floor -> 1，Water -> 2，Wall/Ore（及未知） -> 0 不可走。
    // 寻路的 tileCost 回调与 stepToward 设置 moveCooldown_ 都只调用它。
    [[nodiscard]] static int terrainMoveCost(Tile tile);

    // ---- 严格七段钟使用的两段式接口 ----
    // ③④ 只读阶段（只改自己的决策状态，不改地图/资源/他体）。
    // latestOrder 是群体层这一 tick 的最新命令。lockedByOthers 是队友已锁定
    // 的树木坐标，用于"优先避开队友目标，只剩最后一棵时可共用"。
    void decide(const GameMap& map, const ResourceField& field, const GroupOrder& latestOrder,
                const KingdomBase& base, const DecisionConfig& dcfg, const ResidentConfig& rcfg,
                const std::vector<Vec2>& lockedByOthers = {});

    // ⑤ 执行阶段：走/砍/交货申报。decide() 已完成状态与目标规划。
    ActionResult execute(const GameMap& map, ResourceField& field, const ResidentConfig& rcfg,
                         const KingdomBase& base);

    // 便捷封装：单人测试一次性跑完 decide + execute（多人编排必须分两段调用）。
    ActionResult tick(const GameMap& map, ResourceField& field, const GroupOrder& order,
                      const KingdomBase& base, const DecisionConfig& dcfg,
                      const ResidentConfig& rcfg, const std::vector<Vec2>& lockedByOthers = {});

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

    int carryingWood() const { return carryingWood_; }
    int carryCapacity() const { return carryCapacity_; }
    const GroupOrder& heldOrder() const { return heldOrder_; }
    int moveCooldown() const { return moveCooldown_; }
    int committedTicks() const { return committedTicks_; }

    const std::vector<Candidate>& lastCandidates() const { return lastCandidates_; }
    const std::optional<DecisionRecord>& lastDecision() const { return lastDecision_; }
    std::uint64_t decisionCount() const { return decisionCount_; }
    std::uint64_t tick() const { return tick_; }

    // 全部行为状态折进指纹：位置/状态/目标/进度/血量/冷却/承诺/路径缓存，
    // 以及 heldOrder_(task+weight 位模式)、carryingWood_、carryCapacity_。
    void mixInto(Fingerprint& fp) const;

private:
    // ① 感知 + ② 打分（只读；用 heldOrder_，不是外部最新命令）
    [[nodiscard]] std::vector<Candidate> buildAndScore(const GameMap& map,
                                                       const ResourceField& field,
                                                       const KingdomBase& base,
                                                       const DecisionConfig& dcfg,
                                                       const ResidentConfig& rcfg) const;

    // ③ 选择：完成条件优先于承诺期，然后才轮到分数和切换余量
    void choose(const std::vector<Candidate>& candidates, const DecisionConfig& dcfg);

    // ④ 状态内部的目标规则：最近的树，优先排除队友已锁定目标。
    void ensureWorkTarget(const ResourceField& field, const std::vector<Vec2>& lockedByOthers);

    // ⑤ 执行
    ActionResult actIdle(const GameMap& map, ResourceField& field, const ResidentConfig& rcfg);
    ActionResult actWork(const GameMap& map, ResourceField& field, const ResidentConfig& rcfg);
    ActionResult actReturn(const GameMap& map, ResourceField& field, const ResidentConfig& rcfg,
                           const KingdomBase& base);
    ActionResult actRest(const GameMap& map, ResourceField& field, const ResidentConfig& rcfg);

    // 沿缓存路径走一格；成功进入 next 后按 terrainMoveCost(next) 设置冷却。
    bool stepToward(const GameMap& map, const Vec2& target, const ResidentConfig& rcfg);

    // α 项：这个状态对我自己的需求有多大帮助（当前 α=0）
    [[nodiscard]] double selfFit(ResidentState state, const ResidentConfig& rcfg) const;

    void clearTarget();
    void invalidatePath();

    // ---------------- 状态（全部必须进指纹）----------------
    Vec2 position_{};
    ResidentState state_ = ResidentState::Idle;

    Vec2 target_{};
    bool hasTarget_ = false;
    int progress_ = 0;
    int neededTicks_ = 1;

    int hp_ = 100;
    int satiety_ = 100;
    int armor_ = 0;

    int moveCooldown_ = 0;
    int committedTicks_ = 0;
    bool stateWasChosen_ = false;
    bool stateComplete_ = false;

    GroupOrder heldOrder_{};   // 上一次在据点内同步到的命令（野外不更新）
    int carryingWood_ = 0;     // 手上背着的木材，交货前不属于王国库存
    int carryCapacity_ = 1;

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
