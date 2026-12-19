// ============================================================================
// resident.h —— 个体层：王国实体（伐木工/猎人/矿工）四状态骨架（v4 Stage 2 Round 1）
// ----------------------------------------------------------------------------
// decide() ③④ 只读世界：据点内同步本职业最新命令 -> 精确往返饱食门控探测
//           （非免疫按买得起候选中 T_trip 最小择优，零缓冲；猎人豁免）->
//           动态注意力 B2（有效 α 按群体紧迫度压制、线性饱食/血量）打分，
//           无承诺期即时选态 -> 独占认领/校验旧锁/释放。
// execute() ⑤ 执行：生理结算(1x/3x 饱食、虚弱扣血、猎人免疫) ->
//           走 / 砍 / 攻击 / 采矿 / 回据点交货 / 据点 Rest 回血 -> 申报吃生肉。
//
// 【可扩展职业特质】RoleStaticInfo + RoleTraits 统一承载三职业的名称、中文标签、
// 主资源、职责任务、不可用提示、攻击/负重、饥饿虚弱免疫与吃肉恢复量，
// 避免在逻辑/渲染/主循环里散落重复 switch 与角色特判。
//
// 【碰撞分层】
//   * 王国实体层内部互斥：寻路代价回调把 occupiedByOthers 中的格返回 0；
//     执行移动前再次校验 next 不被其他王国实体占用，被挡就重算/等待让路。
//   * 世界实体层（ResourceField）内部互斥，但王国实体可与树/动物同格。
//
// 【双向禁止心灵感应】
//   * 下行：heldOrder_ 只在 base.contains(position_) 时同步对应职业命令。
//   * 上行：makeStatusReport() 只在 base.contains(position_) 时由 ⑥ 递交王国。
// 【权威账本】砍/猎/挖只增加 carryingAmount_；吃肉只申报 requestEatMeat，
// 内核 ⑥ 扣库存后才回调 applyMeal。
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
    Hunter,      // 猎人：attack=10，免疫饥饿虚弱，吃生肉恢复 2x(+10)
    Miner,       // 矿工：attack=0，站在矿脉相邻可通行格读条 10 tick，背 3 铁矿
};

constexpr int kResidentRoleCount = 3;

// 职业静态描述表（不含动态数值参数，供个体/渲染/编排共享单一事实源）。
struct RoleStaticInfo {
    const char* name;
    const char* labelZh;
    CarryResource primaryCargo;
    GroupTask dutyTask;
    const char* noResourceReason;
    const char* allClaimedReason;
};

// 结合 ResidentConfig 解析出的职业特质视图（纯函数计算，不额外占状态字段）。
struct RoleTraits {
    const RoleStaticInfo* info = nullptr;
    int attack = 0;
    int attackIntervalTicks = 0;
    int carryCapacity = 1;
    bool immuneToHungerWeakening = false;
    int meatSatietyRestore = 5;
};

const RoleStaticInfo& roleInfo(ResidentRole role);
RoleTraits roleTraits(ResidentRole role, const ResidentConfig& rcfg);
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
    // baseHasMeat 是内核肉库存 > 0 的只读快照，用于判断据点内 Rest 进食是否可行。
    void decide(const GameMap& map, const ResourceField& field, TargetClaimTable& claims,
                const GroupOrder& latestOrder, const KingdomBase& base,
                const DecisionConfig& dcfg, const ResidentConfig& rcfg,
                const std::vector<Vec2>& occupiedByOthers = {}, bool baseHasMeat = false);

    // ⑤ 执行：可改 map（采矿枯竭）/field（砍、杀）/claims（释放）。
    // occupiedByOthers 是本 tick ⑤ 按固定顺序维护的实时其他王国实体占位。
    ActionResult execute(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                         const ResidentConfig& rcfg, const KingdomBase& base,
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
    // 按职业特质恢复 satiety_（基础 +5，猎人 2x=+10，封顶 maxSatiety）；
    // 一旦 >0 立即解除虚弱并清饥饿扣血冷却；返回本次实际增加的饱食度。
    int applyMeal(const ResidentConfig& rcfg);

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

    const std::vector<Candidate>& lastCandidates() const { return lastCandidates_; }
    const std::optional<DecisionRecord>& lastDecision() const { return lastDecision_; }
    std::uint64_t decisionCount() const { return decisionCount_; }

    // 全部行为状态进指纹（包括 id/role/attack/冷却/生理/认领/背负/工作站位等）。
    void mixInto(Fingerprint& fp) const;

private:
    // 精确物理往返估计的只读中间表（每次 decide 现算，不进入行为状态/指纹）。
    // sumGo：从当前位置出发、避开其他王国实体占位的加权最短路；
    // sumBack：从任意站位回到据点矩形的反向多源加权最短路。
    struct TravelTables {
        long long interval = 1;
        std::vector<long long> sumGo;
        std::vector<long long> sumBack;
    };
    struct TripQuote {
        bool reachable = false;
        long long tGo = 0;
        long long tWork = 0;
        long long tBack = 0;
        long long tTrip = 0;
        long long satietyRequired = 0;
    };
    struct WorkOption {
        enum class Kind { None, Tree, Animal, Ore };
        Kind kind = Kind::None;
        std::uint64_t entityId = 0;
        Vec2 position{};   // 树/动物当前位置，或矿脉格
        Vec2 standPos{};   // 矿工读条站位；树=目标格
        int distance = 0;  // 到目标（或矿石）的曼哈顿距离，用于代价特征
        long long tripTicks = 0;         // 精确物理往返 T_trip（仅非免疫职业门控用）
        long long satietyRequired = 0;   // 该目标/站位的精确饱食门槛 S_req
    };
    struct WorkProbe {
        bool found = false;
        bool anyResource = false;        // 忽略认领/占位，只看世界中是否还有该类资源
        bool sawClaimedByOther = false;  // 有候选但被别人锁定
        bool sawUnaffordable = false;    // 有可达且未被他人锁定的候选，但全部买不起
        WorkOption best{};
        const char* unavailableReason = "";
    };

    WorkProbe probeWork(const GameMap& map, const ResourceField& field,
                        const TargetClaimTable& claims,
                        const KingdomBase& base, const ResidentConfig& rcfg,
                        const std::vector<Vec2>& occupiedByOthers) const;

    [[nodiscard]] TravelTables buildTravelTables(const GameMap& map, const KingdomBase& base,
                                                 const ResidentConfig& rcfg,
                                                 const std::vector<Vec2>& occupiedByOthers) const;
    [[nodiscard]] TripQuote quoteTrip(const GameMap& map, const KingdomBase& base,
                                      const ResidentConfig& rcfg, const TravelTables& tables,
                                      WorkOption::Kind kind, std::uint64_t entityId,
                                      const Vec2& targetPos, const Vec2& standPos) const;

    [[nodiscard]] std::vector<Candidate> buildAndScore(const GameMap& map, const KingdomBase& base,
                                                       const DecisionConfig& dcfg,
                                                       const ResidentConfig& rcfg,
                                                       const WorkProbe& probe,
                                                       bool baseHasMeat) const;
    void choose(const std::vector<Candidate>& candidates, const DecisionConfig& dcfg);
    void ensureWorkTarget(const GameMap& map, const ResourceField& field, TargetClaimTable& claims,
                          const KingdomBase& base, const WorkProbe& probe, const ResidentConfig& rcfg,
                          const std::vector<Vec2>& occupiedByOthers);

    ActionResult actWorkWoodcutter(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                                   const ResidentConfig& rcfg, const std::vector<Vec2>& occupied);
    ActionResult actWorkHunter(GameMap& map, ResourceField& field, TargetClaimTable& claims,
                               const ResidentConfig& rcfg, const std::vector<Vec2>& occupied);
    ActionResult actWorkMiner(GameMap& map, TargetClaimTable& claims, const ResidentConfig& rcfg,
                              const std::vector<Vec2>& occupied);
    ActionResult actReturn(GameMap& map, TargetClaimTable& claims, const ResidentConfig& rcfg,
                           const KingdomBase& base, const std::vector<Vec2>& occupied);
    ActionResult actRest(const ResidentConfig& rcfg, const KingdomBase& base);

    // ⑤ 开头（冷却递减之后）的生理结算：累计消耗 / 扣饱食度 / 进虚弱 / 饥饿扣血（免疫职业跳过虚弱）。
    void settlePhysiology(const ResidentConfig& rcfg, const KingdomBase& base,
                          TargetClaimTable& claims, ActionResult& result);

    void deliverAtBase(ActionResult& result);
    void releaseClaim(TargetClaimTable& claims);
    void abandonWork(TargetClaimTable& claims);
    void finishWorkAndReturn(TargetClaimTable& claims, CarryResource type, int amount);

    // 重新计算加权最短路并走一格；回调把其他王国实体占位视为不可走(0)。
    bool stepToward(const GameMap& map, const Vec2& goal, const ResidentConfig& rcfg,
                    const std::vector<Vec2>& occupiedByOthers);

    [[nodiscard]] double selfUrgency(const ResidentConfig& rcfg) const;
    [[nodiscard]] double selfFit(ResidentState state, bool outside,
                                 const ResidentConfig& rcfg) const;
    static bool occupiedByOther(const Vec2& p, const std::vector<Vec2>& occupiedByOthers);

    void clearTarget();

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
    int restHealAccum_ = 0;           // Stage 2：据点 Rest 态回血累计器（满 10 回 +2 血）
    bool weakened_ = false;           // 虚弱标志（非免疫职业 satiety_==0 时置真）

    int moveCooldown_ = 0;

    GroupOrder heldOrder_{};
    CarryResource carryingType_ = CarryResource::None;
    int carryingAmount_ = 0;
    int carryCapacity_ = 1;

    std::uint64_t claimedEntityId_ = 0;
    bool hasOreClaim_ = false;
    Vec2 claimedOrePos_{};
    Vec2 workStandPos_{};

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
