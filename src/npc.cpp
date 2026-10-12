// ============================================================================
// npc.cpp —— NPC 的完整控制逻辑
// ----------------------------------------------------------------------------
// 状态机全貌（箭头上的字就是 decision 里记的 reason）：
//
//        ┌──────────────── 看见玩家 ────────────────┐
//        │                                          v
//    [Patrol] ──── 到达巡逻点 ────> [Idle]      [Chase]
//        ^            (发呆 N tick)                 │
//        │                                          │ 跟丢
//        └──── 到了最后位置，没人 ──── [Search] <────┘
//
// 移动一律走 GameMap::findPath 的 BFS 最短路，所以墙是真的会绕的。
// ============================================================================
#include "npc.h"

#include <algorithm>
#include <utility>

#include "map.h"

namespace tk {

const char* npcStateName(NpcState state) {
    switch (state) {
        case NpcState::Idle:   return "Idle";
        case NpcState::Patrol: return "Patrol";
        case NpcState::Chase:  return "Chase";
        case NpcState::Search: return "Search";
    }
    return "?";
}

// ---------------------------------------------------------------------------
// 出生点选择：和物品选点同一套思路（收集候选 → 过滤 → 随机取一个）
// ---------------------------------------------------------------------------
Vec2 pickNpcSpawn(const GameMap& map, Rng& rng, const Vec2& avoid, int minDistance) {
    std::vector<Vec2> preferred;  // 满足距离要求的
    std::vector<Vec2> fallback;   // 所有可通行格（地图太小时用它兜底）

    for (const Vec2& p : map.walkableTiles()) {
        fallback.push_back(p);
        if (minDistance > 0 && manhattan(p, avoid) < minDistance) continue;
        preferred.push_back(p);
    }

    // 约束（离玩家足够远）是偏好，可用性（能站人）是硬要求。
    // 小地图上挑不出"足够远"的位置时，退而求其次也不能不生成 NPC。
    const std::vector<Vec2>& pool = preferred.empty() ? fallback : preferred;
    if (pool.empty()) return map.defaultSpawn();  // 理论上不可能：至少出生点能站

    return pool[rng.pick(pool.size())];
}

Npc::Npc(const Vec2& spawn, const NpcConfig& cfg) : cfg_(cfg), position_(spawn) {
    // 初始状态是 Patrol：出生时不作弊地"已经知道玩家在哪"，
    // 第一 tick 的 think() 会按真实距离和视线重新判定。
    state_ = NpcState::Patrol;
}

void Npc::setPosition(const Vec2& p) {
    const Vec2 delta = p - position_;
    if (delta.x != 0 || delta.y != 0) facing_ = delta;  // 朝向跟着移动方向变
    position_ = p;
}

char Npc::glyph() const {
    if (facing_.x > 0) return '>';
    if (facing_.x < 0) return '<';
    if (facing_.y > 0) return 'v';
    if (facing_.y < 0) return '^';
    return 'N';  // 还没动过
}

Color Npc::color() const {
    switch (state_) {
        case NpcState::Chase:  return Color::BrightRed;      // 危险
        case NpcState::Search: return Color::BrightMagenta;  // 半警觉
        case NpcState::Patrol: return Color::BrightYellow;
        case NpcState::Idle:   return Color::Yellow;         // 最弱的存在感
    }
    return Color::BrightYellow;
}

const char* Npc::statusText() const {
    switch (state_) {
        case NpcState::Idle:   return "standing by";
        case NpcState::Patrol: return "on patrol";
        case NpcState::Chase:  return "HUNTING YOU";
        case NpcState::Search: return "checking last contact";
    }
    return "?";
}

std::vector<NpcDecision> Npc::recentDecisions() const {
    std::vector<NpcDecision> out;
    if (decisionCount_ == 0) return out;

    // 环形缓冲的读法：最早的一条在下标 (count - n) % kDecisionHistory
    const std::size_t n = static_cast<std::size_t>(
        std::min<std::uint64_t>(decisionCount_, kDecisionHistory));
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t slot =
            static_cast<std::size_t>((decisionCount_ - n + i) % kDecisionHistory);
        out.push_back(decisionRing_[slot]);
    }
    return out;
}

// 当前状态下"几 tick 走一格"。
// 追击时更频繁 —— 这个差值就是难度的来源，改 config 里的两个数即可。
int Npc::stepIntervalTicks() const {
    const int base = state_ == NpcState::Chase ? cfg_.chaseIntervalTicks
                                               : cfg_.patrolIntervalTicks;
    return std::max(1, base);  // 至少 1，否则除零/每 tick 多步
}

void Npc::invalidatePath() {
    path_.clear();
    pathCursor_ = 0;
    hasPathTarget_ = false;
    ticksSinceRepath_ = 0;
}

void Npc::changeState(NpcState next, const char* reason) {
    if (next == state_) return;  // 没变化就不记，否则日志会被刷屏

    NpcDecision decision;
    decision.tick = tick_;
    decision.from = state_;
    decision.to = next;
    decision.reason = reason;

    state_ = next;
    rememberDecision(decision);

    // 承诺期只在**进入** Chase 时重置。离开时不重置，因为下次进来还要重新计时。
    if (next == NpcState::Chase) chaseHeldTicks_ = 0;
}

void Npc::rememberDecision(const NpcDecision& decision) {
    lastDecision_ = decision;
    decisionRing_[static_cast<std::size_t>(decisionCount_ % kDecisionHistory)] = decision;
    ++decisionCount_;
}

// ---------------------------------------------------------------------------
// update：每 tick 一次
//
// 分工：
//   think() 每 tick 都跑（反应要快）
//   act()   每 stepIntervalTicks 才跑一次（移动要慢）
//
// 这就是"决策频率"和"执行频率"解耦。现实里的控制系统也是这样：
// 传感器高频采样，作动器低频动作。
// ---------------------------------------------------------------------------
bool Npc::update(const GameMap& map, const Vec2& playerPos, Rng& rng) {
    ++tick_;

    think(map, playerPos);

    if (moveTimer_ > 0) {
        --moveTimer_;
        return false;  // 还没到能走下一步的时候
    }
    moveTimer_ = stepIntervalTicks() - 1;

    ++ticksSinceRepath_;
    return act(map, playerPos, rng);
}

// ---------------------------------------------------------------------------
// think：只决定状态，不动位置
//
// 这一段的三个 if 块就是"迟滞三件套"的落点，逐条对着头文件的说明看：
//   ① 进入条件：距离内 + 有视线          → sees
//   ② 切换余量：detectionRadius(14) vs loseSightRadius(20)
//   ③ 承诺期：chaseHeldTicks_ 不到数就不许走
// ---------------------------------------------------------------------------
void Npc::think(const GameMap& map, const Vec2& playerPos) {
    const int dist = manhattan(position_, playerPos);
    const bool los = map.hasLineOfSight(position_, playerPos);  // 墙会挡视线
    const bool sees = los && dist <= cfg_.detectionRadius;

    if (state_ == NpcState::Chase) ++chaseHeldTicks_;

    // ---- ① 看见了就追（任何状态都能转进来）----
    if (sees) {
        if (state_ != NpcState::Chase) {
            invalidatePath();  // 换了目标，缓存的路径作废
            changeState(NpcState::Chase, "sees player");
        }
        // 每 tick 刷新"最后看到的位置"，这样跟丢时知道去哪儿找
        lastKnownPlayer_ = playerPos;
        return;
    }

    // ---- ②③ 跟丢判定：既要超出切换余量，也要熬过承诺期 ----
    if (state_ == NpcState::Chase) {
        const bool farEnough = dist > cfg_.loseSightRadius || !los;
        const bool committed = chaseHeldTicks_ >= cfg_.chaseCommitTicks;

        if (farEnough && committed) {
            // 有最后位置就去看看（Search），没有就放弃（Patrol）
            changeState(lastKnownPlayer_.has_value() ? NpcState::Search : NpcState::Patrol,
                        farEnough ? "lost sight" : "gave up");
            invalidatePath();
        }
        // farEnough 但还没熬过承诺期 → 什么都不做，继续追。
        // 这一支就是防止"柱子后面一进一出导致每 tick 抖一次"的关键。
        return;
    }

    // ---- Search 状态但已经没有线索了：回巡逻 ----
    if (state_ == NpcState::Search && !lastKnownPlayer_.has_value()) {
        changeState(NpcState::Patrol, "nothing to search");
        invalidatePath();
    }
}

// ---------------------------------------------------------------------------
// act：按当前状态执行一步
// ---------------------------------------------------------------------------
bool Npc::act(const GameMap& map, const Vec2& playerPos, Rng& rng) {
    switch (state_) {
        case NpcState::Chase:
            // 注意这里传的是玩家的**实时位置**，不是 lastKnownPlayer_ ——
            // 追的时候它一直看得见你。playerPos 每 tick 变，所以路径每 tick 重算。
            return stepAlongPath(map, playerPos, rng, /*chase=*/true);

        case NpcState::Search: {
            if (!lastKnownPlayer_.has_value()) {
                changeState(NpcState::Patrol, "no lead");
                invalidatePath();
                return false;
            }
            if (position_ == *lastKnownPlayer_) {
                // 到了最后看到你的地方，没人 —— 线索作废，回去巡逻
                lastKnownPlayer_.reset();
                changeState(NpcState::Patrol, "arrived, nobody here");
                invalidatePath();
                return false;
            }
            return stepAlongPath(map, *lastKnownPlayer_, rng, /*chase=*/false);
        }

        case NpcState::Idle:
            // 发呆：只倒计时，不动
            if (--restTicks_ <= 0) {
                changeState(NpcState::Patrol, "rest over");
                invalidatePath();
            }
            return false;

        case NpcState::Patrol:
        default:
            return wander(map, rng);
    }
}

// ---------------------------------------------------------------------------
// 沿 BFS 最短路走一格
//
// 路径缓存策略：
//   * 目标变了 → 重算（追击时玩家每动一格都会触发，但 BFS 只要几十微秒）
//   * 路走完了 → 重算
//   * 走了太久没重算（repathTicks）→ 重算，避免被"旧路径"困住
// ---------------------------------------------------------------------------
bool Npc::stepAlongPath(const GameMap& map, const Vec2& target, Rng& rng, bool chase) {
    const bool needsRepath = pathCursor_ >= path_.size() || !hasPathTarget_ ||
                             pathTarget_ != target ||
                             ticksSinceRepath_ >= std::max(1, cfg_.repathTicks);
    if (needsRepath) {
        path_ = map.findPath(position_, target);
        pathCursor_ = 0;
        pathTarget_ = target;
        hasPathTarget_ = true;
        ticksSinceRepath_ = 0;
    }

    if (path_.empty() || pathCursor_ >= path_.size()) {
        if (chase) {
            // 理论不该发生（地图保证连通），但玩家可能正好站在刚被墙围住的角落。
            // 兜底：退化成"哪边更近往哪边走"，至少不会原地卡死。
            return greedyStep(map, target);
        }
        // 巡逻目标不可达：换一个目标，而不是卡在这里
        invalidatePath();
        changeState(NpcState::Patrol, "patrol target unreachable");
        return wander(map, rng);
    }

    const Vec2 next = path_[pathCursor_];
    if (!map.isWalkable(next)) {
        // 路径是缓存下来的，理论上不会失效（地图生成后不再变），
        // 但"理论上不会"不等于"不会"。这里显式作废并放弃这一步。
        invalidatePath();
        return false;
    }

    setPosition(next);
    ++pathCursor_;
    return true;
}

// ---------------------------------------------------------------------------
// 巡逻：走到一个随机目标点，到了就发呆几 tick
// ---------------------------------------------------------------------------
bool Npc::wander(const GameMap& map, Rng& rng) {
    if (pathCursor_ >= path_.size()) {
        if (!pickPatrolTarget(map, rng)) {
            // 方圆 patrolRadius 内一个能站的格子都挑不出来（被墙围死了）
            restTicks_ = std::max(1, cfg_.restTicksMin);
            changeState(NpcState::Idle, "nowhere to patrol");
            return false;
        }
    }

    const Vec2 next = path_[pathCursor_];
    if (!map.isWalkable(next)) {
        invalidatePath();
        return false;
    }
    setPosition(next);
    ++pathCursor_;

    if (pathCursor_ >= path_.size()) {
        // 走完了：发呆一小会儿再走。
        // 随机化发呆时长是为了让它的走位不那么机械 —— 固定节奏的 NPC
        // 一眼就能被看穿是"每 8 格停 3 tick"。
        const int lo = std::min(cfg_.restTicksMin, cfg_.restTicksMax);
        const int hi = std::max(cfg_.restTicksMin, cfg_.restTicksMax);
        restTicks_ = rng.range(lo, hi);
        changeState(NpcState::Idle, "reached patrol point");
        invalidatePath();
    }
    return true;
}

// ---------------------------------------------------------------------------
// 随机挑一个可达的巡逻目标
//
// "随机 + 可达性检查"而不是"从所有可通行格里挑"：
// 前者让 NPC 只在自己附近活动（有领地感），后者会让它满地图乱窜。
// ---------------------------------------------------------------------------
bool Npc::pickPatrolTarget(const GameMap& map, Rng& rng) {
    const int radius = std::max(2, cfg_.patrolRadius);

    // 最多试 24 次。为什么是 24 而不是 while(true)：
    // 在被墙围住的角落里，随机点可能永远落在墙上，必须有次数上限。
    // 这类"重试上限"是防御随机性的标准手法 —— 有上限的失败好过没上限的卡死。
    for (int attempt = 0; attempt < 24; ++attempt) {
        const Vec2 candidate{position_.x + rng.range(-radius, radius),
                             position_.y + rng.range(-radius, radius)};

        if (candidate == position_) continue;      // 原地不动没意义
        if (!map.isWalkable(candidate)) continue;  // 落在墙里

        // 光"是地面"不够，还得真的走得到 —— 连通性保证它一定走得到，
        // 但这里仍然查一遍：万一以后有人改了地图生成，这里是第二道防线。
        std::vector<Vec2> path = map.findPath(position_, candidate);
        if (path.empty()) continue;

        path_ = std::move(path);  // move：把 path 的内部缓冲直接搬过来，不拷贝
        pathCursor_ = 0;
        pathTarget_ = candidate;
        hasPathTarget_ = true;
        ticksSinceRepath_ = 0;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// 贪心兜底：朝目标方向能走就走
//
// 只在"BFS 说不可达"时使用。先把主轴方向（差值大的那个轴）排在前面，
// 再排副轴，最后排反方向 —— 这样它至少不会往反方向跑。
// ---------------------------------------------------------------------------
bool Npc::greedyStep(const GameMap& map, const Vec2& target) {
    static const Direction kAll[4] = {Direction::Up, Direction::Down, Direction::Left,
                                      Direction::Right};

    const Vec2 wanted = target - position_;
    Direction ordered[4];
    int count = 0;

    if (std::abs(wanted.x) >= std::abs(wanted.y)) {
        ordered[count++] = wanted.x > 0 ? Direction::Right : Direction::Left;
        ordered[count++] = wanted.y > 0 ? Direction::Down : Direction::Up;
    } else {
        ordered[count++] = wanted.y > 0 ? Direction::Down : Direction::Up;
        ordered[count++] = wanted.x > 0 ? Direction::Right : Direction::Left;
    }
    // 把剩下两个方向补进候选表。这样 ordered[] 一定被填满 4 个，
    // 不存在"读未初始化元素"的风险。
    for (Direction d : kAll) {
        if (d != ordered[0] && d != ordered[1]) ordered[count++] = d;
    }

    for (int i = 0; i < count; ++i) {
        const Vec2 next = position_ + toOffset(ordered[i]);
        if (!map.isWalkable(next)) continue;
        setPosition(next);
        return true;
    }
    return false;  // 四面都是墙：原地不动
}

}  // namespace tk
