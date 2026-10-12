// ============================================================================
// npc.h —— NPC：状态机 + 自己的移动节奏 + 自己寻路
// ----------------------------------------------------------------------------
// 【本文件想示范的一件事：把"决策"和"执行"分开】
//
//   think()  —— 只看不想动：根据"看见了什么"决定**该处于什么状态**
//   act()    —— 只动不想：按当前状态**执行一步**
//
// update() 每 tick 调一次 think，每 N 个 tick 才调一次 act。
// 这么分的好处是：调 AI 的时候你只需要读 think()，调手感的时候只需要读 act()。
// 混在一起写（"看见了就朝玩家走一格，否则随机走"）时，加一条"失去目标后
// 先去最后位置看一眼"就要把整段重写。
//
// 【迟滞三件套 —— 本项目最容易犯的 AI bug】
// 这是从另一个项目用血换来的经验：**作动器有延迟时，控制回路比执行快，
// 只会产生抖动。** 具体到这里：玩家在柱子后面一进一出，NPC 就会
// Chase ↔ Search 每 tick 抖一次，看起来像抽风。三个对策缺一不可：
//
//   ① 效用打分：进入 Chase 的条件是"距离 <= detectionRadius 且 有视线"
//   ② 切换余量：离开 Chase 的条件是"距离 > loseSightRadius 或 没视线"
//      —— 进的门槛(14) 严格小于 出的门槛(20)，中间这段距离是死区
//   ③ 承诺期：一旦进入 Chase，至少坚持 chaseCommitTicks 才准离开
//
// 只有 ① 叫"没有迟滞"，①+② 叫"有死区但还会抖"，三个都有才稳。
//
// 【C++ 知识点】
//   * std::optional<Vec2>：表达"可能没有值"。比 bool + Vec2 两个成员好，
//     因为不可能出现"has=true 但值没填"的非法组合 —— 非法状态不可表示。
//   * 枚举类 NpcState + 一张名字表：状态转字符串只在一处。
//   * 环形缓冲（std::array 固定大小）：记录最近几次决策，零堆分配。
// ============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "color.h"
#include "config.h"
#include "rng.h"
#include "vec2.h"

namespace tk {

class GameMap;

enum class NpcState {
    Idle,    // 到达目标后发呆
    Patrol,  // 随机游荡
    Chase,   // 看到玩家了，追
    Search,  // 刚丢失目标，去"最后看到玩家的位置"看一眼
};

const char* npcStateName(NpcState state);

// ---------------------------------------------------------------------------
// 一条决策记录。
// 这是原则"每个决策点记下候选与理由"的最小实现：不记分数，只记
// "什么时候、从哪个状态、因为什么、变成哪个状态"。调试 NPC 时，
// 这一行字能省掉十次 printf。
// ---------------------------------------------------------------------------
struct NpcDecision {
    std::uint64_t tick = 0;
    NpcState from = NpcState::Patrol;
    NpcState to = NpcState::Patrol;
    const char* reason = "";
};

class Npc {
public:
    Npc() = default;
    Npc(const Vec2& spawn, const NpcConfig& cfg);

    // -----------------------------------------------------------------------
    // 每 tick 调用一次。
    //   注意签名里**没有 deltaMs**：逻辑时间就是 tick 计数，
    //   不受现实时间/帧率影响。这是可复现的前提。
    //   返回本 tick 是否真的移动了一格（trace 和自检用）。
    // -----------------------------------------------------------------------
    bool update(const GameMap& map, const Vec2& playerPos, Rng& rng);

    const Vec2& position() const { return position_; }
    void setPosition(const Vec2& p);
    NpcState state() const { return state_; }
    std::uint64_t tick() const { return tick_; }

    // 地图上的符号：用朝向而不是固定的 'N'，一眼能看出它在往哪走
    char glyph() const;
    // 颜色代表状态：红=追击 / 品红=搜索 / 黄=巡逻 / 暗黄=发呆
    Color color() const;
    // HUD 上的一句话状态
    const char* statusText() const;

    // 最近一次状态变化（调试/渲染用）
    const std::optional<NpcDecision>& lastDecision() const { return lastDecision_; }
    std::uint64_t decisionCount() const { return decisionCount_; }
    // 最近若干条决策，按时间顺序（老的在前）。按需构造，不常调。
    std::vector<NpcDecision> recentDecisions() const;

    // 当前正在走的路径（调试用，渲染器可以画出来）
    const std::vector<Vec2>& debugPath() const { return path_; }
    std::size_t debugPathCursor() const { return pathCursor_; }

private:
    // --- 决策：只改状态，不动位置 ---
    void think(const GameMap& map, const Vec2& playerPos);
    // --- 执行：按当前状态走一步 ---
    bool act(const GameMap& map, const Vec2& playerPos, Rng& rng);

    // 沿"到 target 的最短路"走一格。
    // chase=true 时如果路不通会退化成贪心靠近；false 时改成换目标。
    bool stepAlongPath(const GameMap& map, const Vec2& target, Rng& rng, bool chase);
    bool wander(const GameMap& map, Rng& rng);
    bool greedyStep(const GameMap& map, const Vec2& target);
    bool pickPatrolTarget(const GameMap& map, Rng& rng);

    int stepIntervalTicks() const;  // 当前状态下几 tick 走一格
    void invalidatePath();          // 丢掉缓存的路径，下次用时会重算
    void changeState(NpcState next, const char* reason);
    void rememberDecision(const NpcDecision& decision);

    NpcConfig cfg_{};
    Vec2 position_{};
    Vec2 facing_{0, 1};  // 朝向，只影响画出来的字符
    NpcState state_ = NpcState::Patrol;

    std::uint64_t tick_ = 0;      // 内部 tick 计数（也是决策记录的时间戳）
    int moveTimer_ = 0;           // 距离"可以走下一步"还差几 tick
    int restTicks_ = 0;           // Idle 状态剩余几 tick
    int chaseHeldTicks_ = 0;      // 已经在 Chase 里待了几 tick（承诺期用）

    std::vector<Vec2> path_;        // BFS 出来的路径（不含起点、含终点）
    std::size_t pathCursor_ = 0;    // 走到路径的第几个点了
    Vec2 pathTarget_{};             // 这条路径是朝哪儿算的
    bool hasPathTarget_ = false;
    int ticksSinceRepath_ = 0;

    // "最后看到玩家的位置"。用 optional 而不是 bool + Vec2：
    // 这样"没看到过"和"看到过、位置是 (0,0)"不会混淆。
    std::optional<Vec2> lastKnownPlayer_;

    std::optional<NpcDecision> lastDecision_;
    std::uint64_t decisionCount_ = 0;

    static constexpr std::size_t kDecisionHistory = 8;
    std::array<NpcDecision, kDecisionHistory> decisionRing_{};
};

// ---------------------------------------------------------------------------
// 在地图上挑一个 NPC 出生点，尽量离 avoid 至少 minDistance 格。
// 放在 npc.h 而不是 main.cpp，是因为"NPC 从哪儿出生"属于 NPC 自己的事。
// ---------------------------------------------------------------------------
Vec2 pickNpcSpawn(const GameMap& map, Rng& rng, const Vec2& avoid, int minDistance);

}  // namespace tk
