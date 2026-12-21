// ============================================================================
// simulation.h —— 无头模拟编排层（main.cpp 与 tools/sim_bench.cpp 的唯一真相源）
// ----------------------------------------------------------------------------
// 职责：拥有整局世界状态 Game，并实现开局 startNewGame、七段同步钟 tickWorld、
//       自治经济落盘 runAutonomousEconomy 与状态指纹 fingerprintOf。
// 边界：本层只依赖下层 include/ 模块（map/resource/building/kingdom/group/resident）
//       与 tk::terminal::displayWidth（事件正文宽度），不包含任何 CLI、渲染、输入轮询、
//       帧率/倍速或真实时间逻辑；这些展示层职责留在 main.cpp。
// 约束：tick 七段顺序、随机源（只走 Game::rng）、指纹汇总顺序都是行为规格，
//       新增影响行为的状态必须折进 fingerprintOf。
// ============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "building.h"
#include "claim.h"
#include "config.h"
#include "contract.h"
#include "group.h"
#include "input.h"
#include "kingdom.h"
#include "map.h"
#include "monster.h"
#include "resident.h"
#include "resource.h"
#include "rng.h"

namespace tk::sim {

// 一整局的可确定状态 + 只读观测累计。展示层（速度档位/暂停/窗口）不属于这里。
struct Game {
    explicit Game(std::uint32_t initialSeed) : rng(initialSeed), seed(initialSeed) {}

    // --- 世界本身 ---
    tk::GameMap map{50, 50};
    tk::ResourceField resources;
    tk::TargetClaimTable claims;
    tk::BuildingField buildings;          // 通用建筑场地（农场/工地进度/绑定/9 格作物）
    std::vector<tk::Resident> residents;  // 初始 4 元老 + 固定周期自然新增人口（默认 Civilian）
    // ---- v6 Round 4：怪物独立层（敌对世界生态；每 100 tick 刷 1 只，不设上限）----
    // 其 nextId_/spawnTimer_/全部怪物字段折进 fingerprintOf；默认生产开启（cfg.monster.enabled）。
    tk::MonsterField monsters;

    // --- 三层控制器 ---
    tk::Kingdom kingdom;
    tk::KingdomGroup group;  // 三大群体中间层（持有 Civilian/Worker/Soldier 据点上报缓存）

    // --- 本 tick 的层间数据（居民/木/肉/铁/建造/农耕/士兵各一条群体命令）---
    tk::GroupOrder civilianOrder;
    tk::GroupOrder woodOrder;
    tk::GroupOrder meatOrder;
    tk::GroupOrder ironOrder;
    tk::GroupOrder buildOrder;
    tk::GroupOrder farmOrder;
    tk::GroupOrder soldierOrder;

    // --- 内核账本（唯一权威库存；个体背负不是库存）---
    int wood = 0;
    int meat = 0;
    int iron = 0;
    int wheat = 0;

    // --- 观测累计（只用于摘要/--trace/验收；不参与任何决策，不进指纹）---
    int meatDeliveredTotal = 0;
    int meatEatenTotal = 0;
    int woodDeliveredTotal = 0;
    int woodSpentTotal = 0;
    int ironSpentTotal = 0;
    int wheatDeliveredTotal = 0;
    int wheatEatenTotal = 0;
    int farmsStartedTotal = 0;
    int farmsCompletedTotal = 0;
    int treeFarmsStartedTotal = 0;    // v6 Round 2：树场累计开工（观测；不进指纹）
    int treeFarmsCompletedTotal = 0;  // v6 Round 2：树场累计完工（观测；不进指纹）
    int repairsAppliedTotal = 0;      // v6 Round 3：内核 ⑥ 累计落盘的修复 tick 数（观测；不进指纹）
    int repairHpRestoredTotal = 0;    // v6 Round 3：内核 ⑥ 累计实际回复的 HP（观测；不进指纹）
    int repairsCompletedTotal = 0;    // v6 Round 3：累计修至满血的造物次数（观测；不进指纹）
    // ---- v6 Round 4：战斗只读观测累计（纯观测，不进指纹；第 5 轮才接入战损信号/右栏面板）----
    int monstersSpawnedTotal = 0;             // 怪物成功刷新累计（不含夹具 spawnAt）
    int monstersKilledTotal = 0;              // 被居民击杀的怪物累计（无掉落）
    int combatResidentDeathsTotal = 0;        // 居民被怪物打死的累计（不计入饿死/无房死）
    int buildingsDestroyedByMonstersTotal = 0;  // 被怪物拆毁的造物累计（Farm/TreeFarm/House）
    int totalSoldierDeaths = 0;               // v6 Round 5：累计士兵阵亡数（每次 Soldier 死亡即累计；供王国补兵判断）
    int housesStartedTotal = 0;
    int housesCompletedTotal = 0;
    int cropsSowedTotal = 0;
    int cropsHarvestedTotal = 0;

    // --- v5 自主演化经济、住房与胜利观测/状态 ---
    // nextResidentId 是行为状态（外生增口分配新 id），折进 fingerprintOf；其余仅观测不进指纹。
    std::uint64_t nextResidentId = 1;
    int totalFarmsAutoPlanned = 0;
    int totalHousesAutoPlanned = 0;
    int totalPopulationGrown = 0;
    int totalRoleReassignments = 0;
    int totalDismissals = 0;
    int equipWoodSpentTotal = 0;
    int equipIronSpentTotal = 0;
    int totalStarveDeaths = 0;
    int totalHomelessDeaths = 0;
    bool victory = false;
    std::uint64_t victoryTick = 0;

    tk::Rng rng;
    unsigned seed = 0;

    std::uint64_t tick = 0;

    // ⑥-4 事件正文（只供渲染面板显示；不进指纹，也不参与任何决策）。
    std::string message;
    int messageTtlTicks = 0;
};

// 开一局新的：随机数消耗顺序固定为 地图 -> 资源生态；之后游荡/刷新在 ⑥ 追加。
Game startNewGame(const tk::GameConfig& cfg, unsigned seed);

// 一个 tick 的七段同步钟：①②③④只读，⑤执行，⑥结算，⑦计时/指纹按需计算。
void tickWorld(Game& game, const tk::InputState& in, const tk::GameConfig& cfg);

// ⑥-3 末尾的自治经济落盘（仅 cfg.kingdom.autonomousEconomy 开启时生效）。
void runAutonomousEconomy(Game& game, const tk::GameConfig& cfg);

// 确定性按 id 升序分配床位：前 housingCapacity 名存活居民有房，超出部分置 homeless=true。
void refreshHomelessStatus(Game& game, const tk::GameConfig& cfg);

// 仅据点内居民向所属群体上报 -> 群体聚合 O(1) 摘要 -> 王国刷新 6 路压力（开局与 ⑥-3 共用）。
void reportBaseResidentsAndRefresh(Game& game, const tk::GameConfig& cfg);

// 组装内核 -> 王国的世界账本与三群体 O(1) 定长压缩摘要。
tk::WorldEconomyFacts buildEconomyFacts(const Game& game, const tk::GameConfig& cfg);

// 状态指纹：按固定顺序汇总所有层（含 KingdomGroup 三群体上报缓存、MonsterField 怪物层）
//           + 内核账本 + Rng::draws。
std::uint64_t fingerprintOf(const Game& game);
std::string fingerprintHex(const Game& game);
std::string shortFingerprint(const std::string& hex, int keep);

}  // namespace tk::sim
