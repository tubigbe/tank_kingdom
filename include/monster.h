// ============================================================================
// monster.h —— v6 Round 4：怪物独立层（敌对世界生态，不依赖居民/王国/编排层）
// ----------------------------------------------------------------------------
// 【单向依赖】只依赖 vec2.h / config.h / combat.h / fingerprint.h / map.h /
// kingdom_base.h / building.h / rng.h。绝不反向 include resident.h / kingdom.h /
// simulation.h：居民目标以只读轻量快照 MonsterTargetResident{id,pos} 传入，
// 造物只读 BuildingField::all()；伤害只申报 MonsterAction，由内核 ⑥ 权威落盘。
//
// 【状态机（每只怪物，全部字段进指纹）】
//   ① 每 tick 开头：moveCooldown / attackCooldown 递减（下限 0；统一 tickAttackCooldown）；
//   ② 3x3（切比雪夫半径 detectRadius=1）检测全部存活居民快照与全部
//      status != Planned && hp > 0 的造物；选曼哈顿距离最近者，
//      平局按 targetKind 升序 -> targetId 升序确定性命中；
//   ③ 3x3 内无任何目标：立刻脱战 chasing=false/targetKind=None/targetId=0/standPos 清零，
//      当 tick 若 moveCooldown==0 即进入游走；有目标：chasing=true 并锁定最近目标；
//   ④ 追击：
//        - 居民目标：曼哈顿 <=1 即近战；attackCooldown==0 申报 attack 伤害并触发统一冷却；
//          不在近战且 moveCooldown==0：寻路朝目标的合法正交邻格走 1 步
//          （避开非 Planned 造物占地与其它存活怪物；目标格被占则走邻近格）；
//        - 造物目标：站在边缘相邻可通行格（!contains && minManhattanToRect==1）即攻击；
//          否则寻路朝最近的合法边缘相邻可通行格走 1 步；
//        - 移动冷却按"踏入格"地形：平地 chase=4 / 水=8；
//   ⑤ 游走：moveCooldown==0 时用唯一随机源 Rng（Game::rng）从
//      "原地不动 + 四邻合法 Tile::Floor（不在非 Planned 造物内、无其它怪物）"均匀选一格；
//      冷却：平地 wander=8 / 原地在水里=16。
//
// 【碰撞（用户已拍板 §2.5）】
//   * 怪物同级占格互斥：任何时刻不可与另一只存活怪物叠站；
//   * 可踏入 10x10 据点内普通 Floor 格（map.isWalkable 含 Floor/Water）攻击居民与住房；
//   * 不可走进任何非 Planned 造物（Farm/TreeFarm/House）占地内部，只能从边缘邻格攻击；
//   * Planned 尚未落地的实体不是攻击目标，也不阻挡移动。
//
// 【刷新】仅当 enabled && spawnIntervalTicks>0：每 tick spawnTimer_++；
//   达到 spawnIntervalTicks 时归零，并从全图合法刷新格（Floor、不在据点 10x10、
//   不在任何已有 Building 占地内、无其它怪物；优先避开全部居民位置）用 Rng 均匀选一格，
//   生成 1 只满血怪物。第 100 tick 首刷，tick 0 不刷；不设数量上限。
// ============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "building.h"
#include "combat.h"
#include "config.h"
#include "fingerprint.h"
#include "kingdom_base.h"
#include "map.h"
#include "rng.h"
#include "vec2.h"

namespace tk {

enum class MonsterTargetKind {
    None = 0,
    Resident = 1,
    Building = 2,
};

const char* monsterTargetKindName(MonsterTargetKind kind);

// 只读轻量居民快照：怪物层不知道 Resident 的存在，只拿到 id 与位置。
struct MonsterTargetResident {
    std::uint64_t id = 0;
    Vec2 pos{};
};

// 一只怪物的全部行为状态（全部字段由 MonsterField::mixInto 折进指纹）。
struct Monster {
    std::uint64_t id = 0;
    Vec2 position{};
    int hp = MonsterConfig{}.maxHp;
    int maxHp = MonsterConfig{}.maxHp;
    int moveCooldown = 0;
    int attackCooldown = 0;
    bool chasing = false;
    MonsterTargetKind targetKind = MonsterTargetKind::None;
    std::uint64_t targetId = 0;
    Vec2 standPos{};
};

// 怪物 ⑤ 执行阶段的攻击申报：唯一权威结算在内核 ⑥（居民/造物伤害只此一处落盘）。
// 同一 tick 双方在 ⑤ 同步出招：只要出招瞬间双方均存活，⑥ 先结居民对怪伤害、
// 再结怪物对居民/造物伤害——被同 tick 击杀的怪物已申报的伤害仍然生效（互换伤害），
// 不会出现 ID 顺序导致的单边无敌偏差。
struct MonsterAction {
    std::uint64_t monsterId = 0;
    MonsterTargetKind targetKind = MonsterTargetKind::None;
    std::uint64_t targetId = 0;
    int damage = 0;
};

class MonsterField {
public:
    // ---- 只读查询 ----
    [[nodiscard]] const std::vector<Monster>& all() const { return monsters_; }
    [[nodiscard]] std::size_t size() const { return monsters_.size(); }
    [[nodiscard]] bool empty() const { return monsters_.empty(); }
    [[nodiscard]] const Monster* findById(std::uint64_t id) const;
    [[nodiscard]] Monster* findById(std::uint64_t id);
    [[nodiscard]] std::uint64_t nextId() const { return nextId_; }
    [[nodiscard]] int spawnTimer() const { return spawnTimer_; }

    // 自检夹具精准放置：在 pos 生成一只满血（mcfg.maxHp）怪物，返回递增新 id。
    // 不做地形校验；生产路径只走 tickSpawn。
    std::uint64_t spawnAt(const Vec2& pos, const MonsterConfig& mcfg);

    // ⑥ 末尾定时刷新：仅 enabled && spawnIntervalTicks>0 时推进 spawnTimer_；
    // 达到间隔归零并生成 1 只，返回新怪物 id（未刷出返回 0）。
    // residentPositions：现有存活居民位置（优先避开；无可用格时仅避开怪物/建筑/据点）。
    std::uint64_t tickSpawn(const GameMap& map, const KingdomBase& base,
                            const BuildingField& buildings,
                            const std::vector<Vec2>& residentPositions, const MonsterConfig& mcfg,
                            Rng& rng);

    // ⑤ 执行：按 id 升序逐只更新全部怪物，并把对居民/造物的攻击申报追加到 outActions。
    // outActions 由调用方清空或传入空 vector；本函数只追加、不结算任何伤害。
    void stepAll(const GameMap& map, const BuildingField& buildings,
                 const std::vector<MonsterTargetResident>& residents, const MonsterConfig& mcfg,
                 Rng& rng, std::vector<MonsterAction>& outActions);

    // ⑥ 权威伤害入口：hp = max(0, hp - max(0,amount))；hp<=0 立即从列表移除（无掉落）。
    // 返回是否"本次击杀"（不存在 / amount<=0 / 未致死返回 false）。
    bool damageMonster(std::uint64_t id, int amount);

    // 全部行为状态进指纹：nextId_、spawnTimer_、怪物数、每只怪物的每个字段。
    void mixInto(Fingerprint& fp) const;

private:
    [[nodiscard]] bool occupiedByOtherMonster(std::uint64_t selfId, const Vec2& p) const;

    std::vector<Monster> monsters_;  // 始终按 id 升序（追加 + 删除保持相对顺序）
    std::uint64_t nextId_ = 0;
    int spawnTimer_ = 0;

    // tools/verify.cpp 的“全字段指纹扰动”探针：仅在测试里直接扰动私有成员，
    // 证明每个状态位都真的进入 mixInto()；生产代码绝不使用（与 ResidentFingerprintProbe 同规）。
    friend struct MonsterFieldFingerprintProbe;
};

}  // namespace tk
