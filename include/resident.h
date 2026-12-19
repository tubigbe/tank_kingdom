// ============================================================================
// resident.h —— 个体层：王国实体（伐木工/猎人/矿工）四状态骨架（v4 Stage 1）
// ----------------------------------------------------------------------------
// decide() ③④ 只读世界：据点内同步本职业最新命令 -> 打分选状态 -> 独占认领目标；
// execute() ⑤ 执行：走 / 砍 / 攻击 / 采矿 / 回据点交货。
//
// 【碰撞分层】
//   * 王国实体层内部互斥：寻路代价回调把 occupiedByOthers 中的格返回 0；
//     执行移动前再次校验 next 不被其他王国实体占用，被挡就重算/等待让路。
//   * 世界实体层（ResourceField）内部互斥，但王国实体可与树/动物同格。
//
// 【10x10 归巢】Return 不写死走 base.center：每次朝据点矩形内最近的未占用
// 可通行空格走；一踏入据点内任意合法空格就立刻交货并停稳。
//
// 【禁止心灵感应】heldOrder_ 只在 base.contains(position_) 时同步对应职业命令。
// 【权威账本】砍/猎/挖只增加 carryingAmount_；ActionResult 只在踏入据点交货时
// 携带 deliveredType/Amount。
//
// 【v4 生理（Stage 1，α=0 β=1 隔离闭环）】
//   * 饱食度消耗：仅据点内 Idle 每 tick 累加 satietyDrainIdle(1)，其余状态/位置一律
//     satietyDrainWork(3)；累计满 satietyCostPerPoint(15) 扣 1 点 satiety_。
//   * 饿到 0 进虚弱（weakened_）：停止累计；每 starveDamageIntervalTicks 扣血到
//     minHpFloor(1)，绝不饿死/删实体；虚弱时 Work 不可行，野外 Return 也不可行。
//   * 据点内 Idle/Rest 且 satiety<=eatTriggerSatiety 时只在 ActionResult 申报
//     requestEatMeat；内核 ⑥ 扣了库存肉才回调 applyMeal（+meatSatietyRestore, 清虚弱）。
//   * 以上全部新成员（含预留的 restHealAccum_）都折进 mixInto()。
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
class TargetClaimTable;
class Fingerprint;
enum class Tile;
enum class ResourceType;
struct Resource;

enum class ResidentRole {
    Woodcutter,  // 伐木工：attack=0，砍树 6 tick，背 1 木材
    Hunter,      // 猎人：attack=10，唯一有攻击力；击杀即整只背肉转 Return
    Miner,       // 矿工：attack=0，站在矿脉相邻可通行格读条 10 tick，背 3 铁矿
};

const char* residentRoleName(ResidentRole role);

const char* residentStateGlyph(ResidentState state);
Color residentStateColor(ResidentState state);

struct Candidate {
    ResidentState state = ResidentState::Idle;
    ScoreTerms terms;
    bool feasible = true;
    const char* note = "";
    [[nodiscard]] double total() const { return feasible ? terms.total() : 0.0; }
};

struct DecisionRecord {
    std::uint64_t tick = 0;
    ResidentState from = ResidentState::Idle;
    ResidentState to = ResidentState::Idle;
    bool switched = false;
    const char* reason = "";
    std::vector<Candidate> top;
};

class Resident {
public:
    Resident() = default;
    Resident(const Vec2& spawn, const ResidentConfig& cfg,
             ResidentRole role = ResidentRole::Woodcutter, std::uint64_t id = 1);

    // 统一地形移动代价：Floor=1, Water=2（半速）, Wall/Ore=0。
    [[nodiscard]] static int terrainMoveCost(Tile tile);

    // ---- 严格七段钟 ----
    // ③④ 只读：同步命令（仅据点内）、探测未锁定目标、打分、选择、认领/释放。
    void decide(const GameMap& map, const ResourceField& field, TargetClaimTable& claims,
                const GroupOrder& latestOrder, const KingdomBase& base,
                const DecisionConfig& dcfg, const ResidentConfig& rcfg,
                const std::vector<Vec2>& occupiedByOthers = {});

    // ⑤ 执行：可改 map（采矿枯竭）/field（砍、杀、动物移动以外）/claims（释放）。
    // occupiedByOthers 是本 tick ⑤ 按固定顺序维护的实时其他王国实体占位。
    ActionResult execute(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                         const ResidentConfig& rcfg, const KingdomBase& base,
                         const std::vector<Vec2>& occupiedByOthers = {});

    // 单人便捷封装：decide + execute。多人编排必须分两段按顺序调用。
    ActionResult tick(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                      const GroupOrder& order, const KingdomBase& base,
                      const DecisionConfig& dcfg, const ResidentConfig& rcfg,
                      const std::vector<Vec2>& occupiedByOthers = {});

    // --- 只读查询 ---
    std::uint64_t id() const { return id_; }
    ResidentRole role() const { return role_; }
    int attack() const { return attack_; }
    int attackCooldown() const { return attackCooldown_; }
    const Vec2& position() const { return position_; }
    ResidentState state() const { return state_; }

    bool hasTarget() const { return hasTarget_; }
    const Vec2& target() const { return target_; }
    int progress() const { return progress_; }
    int neededTicks() const { return neededTicks_; }
    std::uint64_t claimedEntityId() const { return claimedEntityId_; }
    bool hasOreClaim() const { return hasOreClaim_; }
    const Vec2& claimedOrePos() const { return claimedOrePos_; }
    const Vec2& workStandPos() const { return workStandPos_; }

    int hp() const { return hp_; }
    int satiety() const { return satiety_; }
    int armor() const { return armor_; }

    // ---- v4 生理只读查询 ----
    bool weakened() const { return weakened_; }
    ResidentCondition condition() const {
        return weakened_ ? ResidentCondition::Weakened : ResidentCondition::Healthy;
    }
    int satietyDrainAccum() const { return satietyDrainAccum_; }
    int starveDamageCooldown() const { return starveDamageCooldown_; }
    int eatCooldown() const { return eatCooldown_; }
    int restHealAccum() const { return restHealAccum_; }

    // ⑥ 权威审批：内核已成功扣 1 块 game.meat 后才调用。
    // 恢复 satiety_（封顶 maxSatiety）；一旦 >0 立即解除虚弱并清饥饿扣血冷却；
    // 无论是否解除虚弱都置吃生肉冷却。
    void applyMeal(const ResidentConfig& rcfg);

    // 上行快照：仅在据点内由编排层交给 Kingdom::receiveReport。
    ResidentStatusReport makeStatusReport(const ResidentConfig& rcfg) const;

    CarryResource carryingType() const { return carryingType_; }
    int carryingAmount() const { return carryingAmount_; }
    int carryingWood() const { return carryingType_ == CarryResource::Wood ? carryingAmount_ : 0; }
    int carryingMeat() const { return carryingType_ == CarryResource::Meat ? carryingAmount_ : 0; }
    int carryingIron() const { return carryingType_ == CarryResource::Iron ? carryingAmount_ : 0; }
    int carryCapacity() const { return carryCapacity_; }
    bool isCarrying() const { return carryingType_ != CarryResource::None && carryingAmount_ > 0; }

    const GroupOrder& heldOrder() const { return heldOrder_; }
    int moveCooldown() const { return moveCooldown_; }
    int committedTicks() const { return committedTicks_; }

    const std::vector<Candidate>& lastCandidates() const { return lastCandidates_; }
    const std::optional<DecisionRecord>& lastDecision() const { return lastDecision_; }
    std::uint64_t decisionCount() const { return decisionCount_; }
    std::uint64_t tick() const { return tick_; }

    // 全部行为状态进指纹（包括 id/role/attack/冷却/认领/背负类型数量/工作站位等）。
    void mixInto(Fingerprint& fp) const;

private:
    struct WorkOption {
        enum class Kind { None, Tree, Animal, Ore };
        Kind kind = Kind::None;
        std::uint64_t entityId = 0;
        const Resource* resource = nullptr;
        Vec2 position{};   // 树/动物当前位置，或矿脉格
        Vec2 standPos{};   // 矿工读条站位；树=目标格
        int distance = 0;  // 到目标（或矿石）的曼哈顿距离，用于代价特征
    };
    struct WorkProbe {
        bool found = false;
        bool anyResource = false;        // 忽略认领/占位，只看世界中是否还有该类资源
        bool sawClaimedByOther = false;  // 有候选但被别人锁定
        WorkOption best{};
        const char* unavailableReason = "";
    };

    WorkProbe probeWork(const GameMap& map, const ResourceField& field,
                        const TargetClaimTable& claims,
                        const std::vector<Vec2>& occupiedByOthers) const;

    [[nodiscard]] std::vector<Candidate> buildAndScore(const GameMap& map, const ResourceField& field,
                                                       const KingdomBase& base,
                                                       const DecisionConfig& dcfg,
                                                       const ResidentConfig& rcfg,
                                                       const WorkProbe& probe) const;
    void choose(const std::vector<Candidate>& candidates, const DecisionConfig& dcfg);
    void ensureWorkTarget(const GameMap& map, const ResourceField& field, TargetClaimTable& claims,
                          const WorkProbe& probe, const ResidentConfig& rcfg,
                          const std::vector<Vec2>& occupiedByOthers);

    ActionResult actIdle();
    ActionResult actWorkWoodcutter(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                                   const ResidentConfig& rcfg, const std::vector<Vec2>& occupied);
    ActionResult actWorkHunter(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                               const ResidentConfig& rcfg, const std::vector<Vec2>& occupied);
    ActionResult actWorkMiner(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                              const ResidentConfig& rcfg, const std::vector<Vec2>& occupied);
    ActionResult actReturn(GameMap& map, TargetClaimTable& claims, const ResidentConfig& rcfg,
                           const KingdomBase& base, const std::vector<Vec2>& occupied);
    ActionResult actRest();

    // ⑤ 开头（冷却递减之后）的生理结算：累计消耗 / 扣饱食度 / 进虚弱 / 饥饿扣血。
    // 若在 Work 中首次进入虚弱，立即释放认领、清目标并退出到 Idle。
    void settlePhysiology(const ResidentConfig& rcfg, const KingdomBase& base,
                          TargetClaimTable& claims, ActionResult& result);

    void deliverAtBase(ActionResult& result);
    void releaseClaim(TargetClaimTable& claims);

    // 重新计算加权最短路并走一格；回调把其他王国实体占位视为不可走(0)。
    bool stepToward(const GameMap& map, const Vec2& goal, const ResidentConfig& rcfg,
                    const std::vector<Vec2>& occupiedByOthers);

    [[nodiscard]] double selfFit(ResidentState state, const ResidentConfig& rcfg) const;
    static bool occupiedByOther(const Vec2& p, const std::vector<Vec2>& occupiedByOthers);

    void clearTarget();
    void invalidatePath();

    // ---------------- 状态（全部必须进指纹）----------------
    std::uint64_t id_ = 1;
    ResidentRole role_ = ResidentRole::Woodcutter;
    int attack_ = 0;
    int attackCooldown_ = 0;

    Vec2 position_{};
    ResidentState state_ = ResidentState::Idle;

    Vec2 target_{};
    bool hasTarget_ = false;
    int progress_ = 0;
    int neededTicks_ = 1;

    int hp_ = 100;
    int satiety_ = 100;
    int armor_ = 0;

    // ---- v4 生理状态（全部进指纹）----
    int satietyDrainAccum_ = 0;       // 累计消耗点（满 satietyCostPerPoint 扣 1 点饱食度）
    int starveDamageCooldown_ = 0;    // 虚弱扣血倒计时（10 -> ... -> 0 扣血并重装）
    int eatCooldown_ = 0;             // 吃生肉冷却（applyMeal 置 4，每 tick execute 开头递减）
    int restHealAccum_ = 0;           // 预留给 Stage 2 Rest 回血的累计器（Stage 1 恒 0）
    bool weakened_ = false;           // 等价于 satiety_ == 0

    int moveCooldown_ = 0;
    int committedTicks_ = 0;
    bool stateWasChosen_ = false;
    bool stateComplete_ = false;

    GroupOrder heldOrder_{};
    CarryResource carryingType_ = CarryResource::None;
    int carryingAmount_ = 0;
    int carryCapacity_ = 1;

    std::uint64_t claimedEntityId_ = 0;
    bool hasOreClaim_ = false;
    Vec2 claimedOrePos_{};
    Vec2 workStandPos_{};

    std::vector<Vec2> path_;
    std::size_t pathCursor_ = 0;
    Vec2 pathTarget_{};

    // ---------------- 观测用（不进指纹）----------------
    std::uint64_t tick_ = 0;
    std::uint64_t decisionCount_ = 0;
    std::vector<Candidate> lastCandidates_;
    std::optional<DecisionRecord> lastDecision_;

    // tools/verify.cpp 的“全字段指纹扰动”探针：仅在测试里直接扰动私有成员，
    // 证明每个新状态位都真的进入 mixInto()；生产代码绝不使用。
    friend struct ResidentFingerprintProbe;
};

}  // namespace tk
