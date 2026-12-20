// ============================================================================
// simulation.h —— 无头模拟编排层（main.cpp 与 tools/sim_bench.cpp 的唯一真相源）
// ----------------------------------------------------------------------------
// 职责：拥有整局世界状态 Game，并实现开局 startNewGame、七段同步钟 tickWorld、
//       自治经济落盘 runAutonomousEconomy 与状态指纹 fingerprintOf。
// 边界：本层只依赖下层 include/ 模块（map/resource/building/kingdom/group/resident）
//       与 tk::terminal::displayWidth（事件正文宽度），不包含任何 CLI、渲染、输入轮询、
//       帧率/倍速或真实时间逻辑；这些展示层职责留在 main.cpp。
// 约束：tick 七段顺序、随机源（只走 Game::rng）、指纹汇总顺序都是行为规格，
//       改动任何一处都会让同种子历史漂移。新增影响行为的状态必须折进 fingerprintOf。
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
    std::vector<tk::Resident> residents;  // 初始 4 元老 + 固定周期自然新增人口

    // --- 三层控制器 ---
    tk::Kingdom kingdom;
    tk::KingdomGroup group;

    // --- 本 tick 的层间数据（木/肉/铁/建造/农耕各一条群体命令）---
    tk::GroupOrder woodOrder;
    tk::GroupOrder meatOrder;
    tk::GroupOrder ironOrder;
    tk::GroupOrder buildOrder;
    tk::GroupOrder farmOrder;

    // --- 内核账本（唯一权威库存；个体背负不是库存）---
    int wood = 0;
    int meat = 0;
    int iron = 0;
    int wheat = 0;   // 小麦库存（农民交货入库、居民吃小麦扣减）

    // --- v4 观测累计（只用于摘要/--trace/验收；不参与任何决策，不进指纹）---
    int meatDeliveredTotal = 0;  // 累计交货入库的肉块数
    int meatEatenTotal = 0;      // 累计被 ⑥ 批准吃掉的生肉块数
    int woodDeliveredTotal = 0;  // 累计交货入库的木材数（观测）
    int woodSpentTotal = 0;      // 累计开工扣掉的木材数（观测）
    int wheatDeliveredTotal = 0; // 累计交货入库的小麦份数
    int wheatEatenTotal = 0;     // 累计被 ⑥-2 批准吃掉的小麦份数
    int farmsStartedTotal = 0;   // 累计开工农场数（⑥-1b 扣木）
    int farmsCompletedTotal = 0; // 累计工匠完工农场数
    int cropsSowedTotal = 0;     // 累计播种格次
    int cropsHarvestedTotal = 0; // 累计收获格次

    // --- 自主演化经济观测/状态 ---
    // nextResidentId 是行为状态（外生增口分配新 id），折进 fingerprintOf；其余仅观测不进指纹。
    std::uint64_t nextResidentId = 1;
    int totalFarmsAutoPlanned = 0;    // 王国自主规划农场数
    int totalPopulationGrown = 0;     // 固定周期自然新增人口数
    int totalRoleReassignments = 0;   // 新增人口动态转职总次数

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

// 仅据点内居民上报 -> 刷新粮食/木材/建筑农耕压力（开局与 ⑥-3 共用）。
void reportBaseResidentsAndRefresh(Game& game, const tk::GameConfig& cfg);

// 王国自主经济只读快照（只含地图尺寸/库存/在编人数与职业计数/建筑计数/压力/可转职性与可用地块）。
tk::KingdomEconomySnapshot buildEconomySnapshot(const Game& game, const tk::GameConfig& cfg);

// 状态指纹：按固定顺序汇总所有层 + 内核账本 + Rng::draws。
std::uint64_t fingerprintOf(const Game& game);
std::string fingerprintHex(const Game& game);
std::string shortFingerprint(const std::string& hex, int keep);

}  // namespace tk::sim
