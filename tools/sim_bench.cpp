// ============================================================================
// tools/sim_bench.cpp —— 无头高速多场景平衡性仿真基准（Round 4 基线；Round 6 物理标定；Round 7 权重与余量标定复测）
// ----------------------------------------------------------------------------
// 目标：在不改动 include/config.h 任何默认平衡参数的前提下，用同一套 C++17 内核
//       对四大赛道各跑 5 颗固定随机种子（7, 13, 42, 101, 2026），产出结构化 JSON 基线。
//
// 【零第三方依赖】JSON 由本文件手写 DOM（Json 类）序列化，严格合法 UTF-8。
// 【严格复刻】本文件不链接 main.cpp（main 入口冲突）；七段同步钟 tickWorld、开局
//   startNewGame、自治经济落盘 runAutonomousEconomy、状态指纹 fingerprintOf 等编排
//   从 main.cpp 逐字复制到本文件的匿名命名空间（仅 copied 编排，不含真实终端/渲染/输入）。
//   所有世界状态与行为都调用游戏本体的 tk::Kingdom / tk::KingdomGroup / tk::Resident /
//   tk::ResourceField / tk::BuildingField / tk::GameMap / tk::Rng / tk::Fingerprint。
//   每个 tick 调用一次 tickWorld；①②③④只读、⑤执行、⑥-1/⑥-1b/⑥-2/⑥-3/⑥-5 落盘完全同源。
//
// 【命令行】
//   sim_bench                    跑全部赛道，JSON 写到 stdout（进度写 stderr）
//   sim_bench --out <jsonPath>   跑全部赛道，UTF-8 JSON 写文件，stdout 打印简明汇总表
//   sim_bench -h | --help        帮助
//
// 【四大赛道】
//   A  单猎人产能压测：1 猎人养 3 名工作中的普通伐木工（4000 tick，稳态窗口 [1000..4000]）
//   B  单农场产能压测：1 农民 + 1 座开局即 Completed 的 3x3 农场养 6 名伐木工（4000 tick）
//   C  50x50 真实地形边界往返物理压测：每种子真实生成含山含河地图；按真实地形加权最短路
//      选真实往返耗时 T_trip 最大的可达内边界 Floor 格放 1 棵树，1 名满饱食伐木工实测往返
//   D  选项 B 纯边界饱食奖励自治压测：autonomousEconomy=true、builderCount=1，零手动输入
//      5000 tick；seed 7 独立跑两遍断言最终状态指纹逐位一致
//
// 【硬纪律】本文件只读 include/config.h 的编译期值，从不修改 config.h；所有“覆盖”只写
//   在栈上的 tk::GameConfig 副本里，并如实写入 JSON 的 configOverrides。
// ============================================================================
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <map>
#include <optional>
#include <queue>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "building.h"
#include "claim.h"
#include "config.h"
#include "contract.h"
#include "fingerprint.h"
#include "group.h"
#include "input.h"
#include "kingdom.h"
#include "kingdom_base.h"
#include "map.h"
#include "renderer.h"
#include "resident.h"
#include "resource.h"
#include "rng.h"
#include "terminal.h"

namespace {

// ===========================================================================
// 一、以下来自 main.cpp 的编排代码（逐字副本；不包含 CLI 解析 / 渲染 / 真实键盘）
// ===========================================================================

struct Options {
    tk::GameConfig config;
    std::string script;
    int maxFrames = 0;
    int traceEveryTicks = 0;
    double speed = 1.0;       // 仅当 speedSpecified 时生效
    bool speedSpecified = false;
    bool plain = false;
    bool forceColor = false;
    bool turbo = false;
    bool showHelp = false;
    bool viewSpecified = false;
};

// 二、倍速档位（0.5x 只影响帧间睡眠，绝不改变逻辑 tick 步长）
// ===========================================================================
constexpr double kSpeedSteps[] = {0.5, 1.0, 2.0, 5.0, 10.0, 30.0, 100.0, 500.0};
constexpr int kSpeedStepCount = static_cast<int>(sizeof(kSpeedSteps) / sizeof(kSpeedSteps[0]));
constexpr int kDefaultSpeedIndex = 1;  // 1x

int nearestSpeedIndex(double requested) {
    int best = 0;
    double bestDiff = std::fabs(requested - kSpeedSteps[0]);
    for (int i = 1; i < kSpeedStepCount; ++i) {
        const double diff = std::fabs(requested - kSpeedSteps[i]);
        if (diff < bestDiff) {
            best = i;
            bestDiff = diff;
        }
    }
    return best;
}

int ticksPerFrameFor(double speed) {
    if (speed < 1.0) return 1;  // 0.5x：每帧仍只跑 1 tick，靠睡眠翻倍降速
    return std::max(1, static_cast<int>(speed));
}

constexpr int kMessageTtlTicks = 90;

struct Game {
    explicit Game(std::uint32_t initialSeed) : rng(initialSeed), seed(initialSeed) {}

    // --- 世界本身 ---
    tk::GameMap map{50, 50};
    tk::ResourceField resources;
    tk::TargetClaimTable claims;
    tk::BuildingField buildings;          // Round 2：通用建筑场地（农场/工地进度/绑定/9 格作物）
    std::vector<tk::Resident> residents;  // 默认 2 伐木工 + 1 猎人 + 1 矿工；可选 +N 工匠 +M 农民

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
    int wheat = 0;   // Round 2：小麦库存（农民交货入库、居民吃小麦扣减）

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

    // --- Round 3：王国自主经济观测/状态 ---
    // nextResidentId 是行为状态（动态招募分配新 id），折进 fingerprintOf；其余仅观测不进指纹。
    std::uint64_t nextResidentId = 1;
    int totalFarmsAutoPlanned = 0;    // 王国自主规划农场数
    int totalPopulationGrown = 0;     // 固定周期自然新增人口数
    int totalRoleReassignments = 0;   // 新增人口动态转职总次数

    tk::Rng rng;
    unsigned seed = 0;

    std::uint64_t tick = 0;
    int speedIndex = kDefaultSpeedIndex;
    bool paused = false;
    std::string message;
    int messageTtlTicks = 0;

    double speedMultiplier() const { return kSpeedSteps[speedIndex]; }
    int ticksPerFrame() const { return ticksPerFrameFor(speedMultiplier()); }
};

void setMessage(Game& game, std::string text, int ttl = kMessageTtlTicks) {
    game.message = std::move(text);
    game.messageTtlTicks = ttl;
}

const tk::GroupOrder& orderForRole(const Game& game, tk::ResidentRole role) {
    switch (tk::roleInfo(role).dutyTask) {
        case tk::GroupTask::Hunt: return game.meatOrder;
        case tk::GroupTask::Mine: return game.ironOrder;
        case tk::GroupTask::Build: return game.buildOrder;
        case tk::GroupTask::Farm: return game.farmOrder;
        case tk::GroupTask::Harvest:
        case tk::GroupTask::Standby: break;
    }
    return game.woodOrder;
}

void syncGroupOrders(Game& game, const tk::GameConfig& cfg) {
    const tk::KingdomDemand& demand = game.kingdom.demand();
    game.woodOrder = game.group.buildOrder(demand, cfg.group, tk::GroupTask::Harvest);
    game.meatOrder = game.group.buildOrder(demand, cfg.group, tk::GroupTask::Hunt);
    game.ironOrder = game.group.buildOrder(demand, cfg.group, tk::GroupTask::Mine);
    game.buildOrder = game.group.buildOrder(demand, cfg.group, tk::GroupTask::Build);
    game.farmOrder = game.group.buildOrder(demand, cfg.group, tk::GroupTask::Farm);
}

// ⑥-3（以及开局初始化）：仅据点内居民上报 -> 刷新统一粮食压力、木材两路、建筑/农耕压力。
// 顺序是规格：先由最新上报/库存/小麦算出统一粮食压力，再把其中的饥饿压力喂给农场压力。
void reportBaseResidentsAndRefresh(Game& game, const tk::GameConfig& cfg) {
    const tk::KingdomBase& base = game.kingdom.base();
    for (const tk::Resident& resident : game.residents) {
        if (base.contains(resident.position())) {
            game.kingdom.receiveReport(resident.makeStatusReport(cfg.resident));
        }
    }
    game.kingdom.refreshFoodPressure(game.meat, game.wheat, cfg.kingdom, cfg.resident,
                                     game.map.width(), game.map.height(),
                                     static_cast<int>(game.residents.size()));
    game.kingdom.refreshWoodPressure(game.wood,
                                     game.buildings.plannedWoodRequired(cfg.building),
                                     cfg.kingdom);
    game.kingdom.refreshBuildAndFarmPressure(game.buildings.hasUnderConstruction(),
                                             game.buildings.hasFarmWork(),
                                             game.kingdom.demand().meatPressure);
}

// ---- Round 3：选项 B 王国自主经济的编排层只读快照与 ⑥-3 权威落盘 ----
// 1) 据点内确定性扫描首个可通行且未被任何居民占用的出生格（供快照与招募复核共用）。
std::optional<tk::Vec2> findFreeSpawnTile(const Game& game) {
    const tk::KingdomBase& base = game.kingdom.base();
    for (int y = base.minY(); y <= base.maxY(); ++y) {
        for (int x = base.minX(); x <= base.maxX(); ++x) {
            const tk::Vec2 p{x, y};
            if (!base.contains(p) || !game.map.inBounds(p) || !game.map.isWalkable(p)) continue;
            bool occupied = false;
            for (const tk::Resident& resident : game.residents) {
                if (resident.position() == p) {
                    occupied = true;
                    break;
                }
            }
            if (!occupied) return p;
        }
    }
    return std::nullopt;
}

tk::ResidentRole roleFromAssignAction(tk::KingdomActionKind action) {
    switch (action) {
        case tk::KingdomActionKind::AssignWoodcutter: return tk::ResidentRole::Woodcutter;
        case tk::KingdomActionKind::AssignBuilder: return tk::ResidentRole::Builder;
        case tk::KingdomActionKind::AssignMiner: return tk::ResidentRole::Miner;
        case tk::KingdomActionKind::AssignFarmer:
        case tk::KingdomActionKind::Hold:
        case tk::KingdomActionKind::PlanFarm: break;
    }
    return tk::ResidentRole::Farmer;
}

std::optional<std::size_t> findReassignDonor(const Game& game, tk::ResidentRole targetRole) {
    if (targetRole == tk::ResidentRole::Hunter) return std::nullopt;
    const tk::KingdomBase& base = game.kingdom.base();
    const tk::KingdomDemand& demand = game.kingdom.demand();
    const bool hasConstruction = game.buildings.hasUnderConstruction();
    std::optional<std::size_t> tier1;
    std::optional<std::size_t> tier2;
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        const tk::Resident& r = game.residents[i];
        if (r.isRoleLocked() || r.role() == targetRole || !base.contains(r.position()) ||
            r.isCarrying()) {
            continue;
        }
        if (r.role() == tk::ResidentRole::Farmer &&
            game.buildings.findFarmByFarmer(r.id()) != 0) {
            continue;
        }
        const bool isIdleRole =
            (r.role() == tk::ResidentRole::Farmer) ||
            (r.role() == tk::ResidentRole::Miner && demand.ironPressure <= 0) ||
            (r.role() == tk::ResidentRole::Builder && !hasConstruction) ||
            (r.role() == tk::ResidentRole::Woodcutter && demand.woodPressure <= 0);
        if (isIdleRole) {
            if (!tier1.has_value()) tier1 = i;
        } else if (targetRole == tk::ResidentRole::Farmer) {
            if (!tier2.has_value()) tier2 = i;
        }
    }
    return tier1.has_value() ? tier1 : tier2;
}

// 2) 组装王国自主经济只读快照
tk::KingdomEconomySnapshot buildEconomySnapshot(const Game& game, const tk::GameConfig& cfg) {
    tk::KingdomEconomySnapshot snap;
    snap.mapWidth = game.map.width();
    snap.mapHeight = game.map.height();
    snap.currentWood = game.wood;
    snap.currentMeat = game.meat;
    snap.currentWheat = game.wheat;
    snap.totalResidents = static_cast<int>(game.residents.size());
    for (const tk::Resident& resident : game.residents) {
        switch (resident.role()) {
            case tk::ResidentRole::Woodcutter: ++snap.woodcutterCount; break;
            case tk::ResidentRole::Hunter: ++snap.hunterCount; break;
            case tk::ResidentRole::Miner: ++snap.minerCount; break;
            case tk::ResidentRole::Builder: ++snap.builderCount; break;
            case tk::ResidentRole::Farmer: ++snap.farmerCount; break;
        }
    }
    const tk::BuildingField& buildings = game.buildings;
    snap.plannedFarms = buildings.plannedCount(tk::BuildingType::Farm);
    snap.buildingFarms = buildings.underConstructionCount(tk::BuildingType::Farm);
    snap.completedFarms = buildings.completedCount(tk::BuildingType::Farm);
    snap.boundFarmers = buildings.assignedFarmerCount();
    snap.woodPressure = game.kingdom.demand().woodPressure;
    snap.ironPressure = game.kingdom.demand().ironPressure;
    snap.buildPressure = game.kingdom.demand().buildPressure;
    snap.canReassignToWoodcutter =
        findReassignDonor(game, tk::ResidentRole::Woodcutter).has_value();
    snap.canReassignToBuilder = findReassignDonor(game, tk::ResidentRole::Builder).has_value();
    snap.canReassignToFarmer = findReassignDonor(game, tk::ResidentRole::Farmer).has_value();
    snap.canReassignToMiner = findReassignDonor(game, tk::ResidentRole::Miner).has_value();
    snap.hasAvailableFarmSite =
        buildings
            .findSiteNearBase(game.map, game.kingdom.base(), cfg.building.farmWidth,
                              cfg.building.farmHeight)
            .has_value();
    snap.hasAvailableSpawnTile = findFreeSpawnTile(game).has_value();
    return snap;
}

// 3) ⑥-3 末尾自主演化经济（逐字镜像 main.cpp）
void runAutonomousEconomy(Game& game, const tk::GameConfig& cfg) {
    if (!cfg.kingdom.autonomousEconomy) return;
    if (game.kingdom.tickPopulationGrowth(cfg.kingdom)) {
        const int maxCap = std::max(0, cfg.kingdom.maxResidentsCap);
        if (static_cast<int>(game.residents.size()) < maxCap) {
            const std::optional<tk::Vec2> spawnTile = findFreeSpawnTile(game);
            if (spawnTile.has_value()) {
                const tk::KingdomEconomySnapshot gsnap = buildEconomySnapshot(game, cfg);
                const tk::KingdomActionKind assignAct =
                    game.kingdom.chooseRoleForNewcomer(gsnap, cfg.kingdom, cfg.resident);
                const tk::ResidentRole role = roleFromAssignAction(assignAct);
                const std::uint64_t newId = game.nextResidentId++;
                game.residents.emplace_back(*spawnTile, cfg.resident, role, newId,
                                            /*roleLocked=*/false);
                game.residents.back().syncHeldOrder(orderForRole(game, role));
                game.kingdom.receiveReport(game.residents.back().makeStatusReport(cfg.resident));
                ++game.totalPopulationGrown;
                game.kingdom.refreshFoodPressure(game.meat, game.wheat, cfg.kingdom, cfg.resident,
                                                 game.map.width(), game.map.height(),
                                                 static_cast<int>(game.residents.size()));
            }
        }
    }
    const tk::KingdomEconomySnapshot snap = buildEconomySnapshot(game, cfg);
    const tk::KingdomActionKind action =
        game.kingdom.decideEconomy(game.tick, snap, cfg.kingdom, cfg.resident, cfg.building);
    switch (action) {
        case tk::KingdomActionKind::Hold:
            break;
        case tk::KingdomActionKind::PlanFarm: {
            const std::optional<tk::Vec2> site = game.buildings.findSiteNearBase(
                game.map, game.kingdom.base(), cfg.building.farmWidth, cfg.building.farmHeight);
            if (site.has_value()) {
                game.buildings.planBuilding(tk::BuildingType::Farm, *site, cfg.building);
                ++game.totalFarmsAutoPlanned;
                game.kingdom.refreshWoodPressure(
                    game.wood, game.buildings.plannedWoodRequired(cfg.building), cfg.kingdom);
            }
            break;
        }
        case tk::KingdomActionKind::AssignWoodcutter:
        case tk::KingdomActionKind::AssignBuilder:
        case tk::KingdomActionKind::AssignFarmer:
        case tk::KingdomActionKind::AssignMiner: {
            const tk::ResidentRole targetRole = roleFromAssignAction(action);
            const std::optional<std::size_t> donorIdx = findReassignDonor(game, targetRole);
            if (!donorIdx.has_value()) break;
            if (game.residents[*donorIdx].reassignRole(targetRole, cfg.resident, game.claims,
                                                       &game.buildings)) {
                game.residents[*donorIdx].syncHeldOrder(orderForRole(game, targetRole));
                ++game.totalRoleReassignments;
            }
            break;
        }
    }
}

std::vector<tk::Vec2> collectOtherPositions(const std::vector<tk::Vec2>& positions,
                                            std::size_t selfIdx) {
    std::vector<tk::Vec2> others;
    if (positions.size() <= 1) return others;
    others.reserve(positions.size() - 1);
    for (std::size_t j = 0; j < positions.size(); ++j) {
        if (j != selfIdx) others.push_back(positions[j]);
    }
    return others;
}

void appendResidentTag(std::string& list, std::size_t idx) {
    if (!list.empty()) list += ",";
    list += "#" + std::to_string(idx + 1);
}

// 开一局新的。随机数消耗顺序固定：地图 -> 资源生态；之后游荡/刷新在 ⑥ 追加。
Game startNewGame(const Options& opt, unsigned seed) {
    Game game(seed);
    const tk::GameConfig& cfg = opt.config;

    // 1) 地图：MapConfig 的据点保护尺寸与实际 KingdomConfig 对齐（单一真实来源）。
    tk::MapConfig mapCfg = cfg.map;
    mapCfg.baseWidth = cfg.kingdom.baseWidth;
    mapCfg.baseHeight = cfg.kingdom.baseHeight;
    game.map = tk::GameMap(mapCfg.width, mapCfg.height);
    game.map.generate(mapCfg, game.rng);

    // 2) 王国据点：中心=defaultSpawn，等级1，默认 width=height=10 -> 100 格 Floor。
    game.kingdom.reset(game.map.defaultSpawn(), cfg.kingdom);
    const tk::KingdomBase& base = game.kingdom.base();

    // 3) 世界生态：只落 Floor 且世界实体不重叠（可与王国据点/王国实体同格）。
    game.resources.spawn(game.map, cfg.resource, game.rng);

    // 4) 王国实体：先 2 伐木工，再 1 猎人，再 1 矿工，再 N 工匠、M 农民（新职业默认 0 人）；
    //    出生在据点内不同可通行格，id 按数组顺序 1..N（默认 4 人 id 与旧局完全一致）。
    std::vector<tk::ResidentRole> roles;
    for (int i = 0; i < std::max(0, cfg.kingdom.woodcutterCount); ++i)
        roles.push_back(tk::ResidentRole::Woodcutter);
    for (int i = 0; i < std::max(0, cfg.kingdom.builderCount); ++i)
        roles.push_back(tk::ResidentRole::Builder);
    for (int i = 0; i < std::max(0, cfg.kingdom.hunterCount); ++i)
        roles.push_back(tk::ResidentRole::Hunter);
    for (int i = 0; i < std::max(0, cfg.kingdom.minerCount); ++i)
        roles.push_back(tk::ResidentRole::Miner);
    for (int i = 0; i < std::max(0, cfg.kingdom.farmerCount); ++i)
        roles.push_back(tk::ResidentRole::Farmer);

    std::vector<tk::Vec2> slots;
    auto trySlot = [&](const tk::Vec2& p) {
        if (!game.map.inBounds(p) || !game.map.isWalkable(p) || !base.contains(p)) return;
        if (std::find(slots.begin(), slots.end(), p) != slots.end()) return;
        slots.push_back(p);
    };
    static const tk::Vec2 kBirthOffsets[] = {
        {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}, {0, 0},
    };
    for (const tk::Vec2& offset : kBirthOffsets) trySlot(base.center + offset);
    if (slots.size() < roles.size()) {
        for (int y = base.minY(); y <= base.maxY(); ++y) {
            for (int x = base.minX(); x <= base.maxX(); ++x) trySlot(tk::Vec2{x, y});
        }
    }
    const std::size_t placed = std::min(roles.size(), slots.size());
    game.claims.clear();
    game.residents.clear();
    game.residents.reserve(placed);
    for (std::size_t i = 0; i < placed; ++i) {
        game.residents.emplace_back(slots[i], cfg.resident, roles[i],
                                    static_cast<std::uint64_t>(i + 1), /*roleLocked=*/true);
    }
    // Round 3：下一个动态招募 id = 已有居民数 + 1（行为状态，进指纹）。
    game.nextResidentId = static_cast<std::uint64_t>(game.residents.size()) + 1;

    // 5) 控制器复位：无需求 -> 三项都是 Standby（beta=1.0）。
    syncGroupOrders(game, cfg);

    game.speedIndex = kDefaultSpeedIndex;
    if (opt.speedSpecified) game.speedIndex = nearestSpeedIndex(opt.speed);

    game.paused = false;
    game.wood = 0;
    game.meat = 0;
    game.iron = 0;
    game.wheat = 0;
    game.buildings = tk::BuildingField{};
    game.meatDeliveredTotal = 0;
    game.meatEatenTotal = 0;
    game.woodDeliveredTotal = 0;
    game.woodSpentTotal = 0;
    game.wheatDeliveredTotal = 0;
    game.wheatEatenTotal = 0;
    game.farmsStartedTotal = 0;
    game.farmsCompletedTotal = 0;
    game.cropsSowedTotal = 0;
    game.cropsHarvestedTotal = 0;
    game.totalFarmsAutoPlanned = 0;
    game.totalPopulationGrown = 0;
    game.totalRoleReassignments = 0;
    game.tick = 0;
    game.message.clear();
    game.messageTtlTicks = 0;

    char buffer[224];
    std::snprintf(buffer, sizeof(buffer),
                  "seed=%u 地图 %dx%d | 按 1 木材 2 肉类 3 铁矿 0 停工", seed,
                  game.map.width(), game.map.height());
    setMessage(game, buffer, 200);

    // 6) v4 初始上行注册 + Round 2 全压初始化：出生在据点内的居民立即上报满饱食度/满血/Healthy；
    //    无建筑/无小麦 -> 三旧压力与旧局一致（全 0）。
    reportBaseResidentsAndRefresh(game, cfg);
    return game;
}

// 四、一个 tick 的七段
// ===========================================================================
void tickWorld(Game& game, const tk::InputState& in, const tk::GameConfig& cfg) {
    ++game.tick;  // ⑦ 的一部分：时钟先走

    // --- 消息倒计时 ---
    if (game.messageTtlTicks > 0) {
        --game.messageTtlTicks;
        if (game.messageTtlTicks == 0) game.message.clear();
    }

    // --- ① 王国层：按键注入目标；压力始终由各类目标与库存缺口重算 ---
    if (in.demandWood) game.kingdom.requestWoodBatch(game.wood, cfg.kingdom);
    if (in.demandMeat) game.kingdom.requestMeatBatch(game.meat, cfg.kingdom);
    if (in.demandIron) game.kingdom.requestIronBatch(game.iron, cfg.kingdom);
    if (in.demandStop) game.kingdom.stopAll(game.wood, game.meat, game.iron, cfg.kingdom);
    // Round 2：按 4 手动规划一座 3x3 农场（据点外围最近合法空地）。规划后立即刷新木压，
    // 使同一 tick 的 ② 就能把自动催木压力翻译成 Harvest 命令（闭环无延迟起点）。
    if (in.demandFarm) {
        const std::optional<tk::Vec2> site = game.buildings.findSiteNearBase(
            game.map, game.kingdom.base(), cfg.building.farmWidth, cfg.building.farmHeight);
        if (site.has_value()) {
            const std::uint64_t farmId =
                game.buildings.planBuilding(tk::BuildingType::Farm, *site, cfg.building);
            game.kingdom.refreshWoodPressure(game.wood,
                                             game.buildings.plannedWoodRequired(cfg.building),
                                             cfg.kingdom);
            char planMsg[192];
            std::snprintf(planMsg, sizeof(planMsg),
                          "规划农场#%llu 于(%d,%d) 需木%d | 自动催木压力%d",
                          static_cast<unsigned long long>(farmId), site->x, site->y,
                          cfg.building.farmWoodCost, game.kingdom.demand().woodPressure);
            setMessage(game, planMsg);
        } else {
            setMessage(game, "无法规划农场：据点外围没有合法的 3x3 空地");
        }
    }

    // --- ② 群体层：三项压力分别翻译为职业命令（动态 beta）---
    syncGroupOrders(game, cfg);

    // --- ③④ 个体感知 + 决策 + 规划目标：全部只读世界，按 #1..#4 顺序完成 ---
    // 认领表是共享的：先规划者的新锁对后规划者立即可见；严格独占。
    // 双食物：据点里有肉或小麦都算“有粮可吃”（Rest 进食分支）。
    const bool baseHasFood = game.meat > 0 || game.wheat > 0;
    std::vector<tk::Vec2> planningOccupied;
    planningOccupied.reserve(game.residents.size());
    for (const tk::Resident& r : game.residents) planningOccupied.push_back(r.position());
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        tk::Resident& resident = game.residents[i];
        resident.decide(game.map, game.resources, game.claims, orderForRole(game, resident.role()),
                        game.kingdom.base(), cfg.decision, cfg.resident,
                        collectOtherPositions(planningOccupied, i), baseHasFood,
                        &game.buildings, &cfg.building);
    }

    // --- ⑤ 执行：到这一段才允许改世界；按固定顺序维护实时 occupiedByKingdom ---
    std::vector<tk::Vec2> occupiedByKingdom = planningOccupied;
    std::vector<tk::ActionResult> results;
    results.reserve(game.residents.size());
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        results.push_back(game.residents[i].execute(game.map, game.resources, game.claims,
                                                    cfg.resident, game.kingdom.base(),
                                                    collectOtherPositions(occupiedByKingdom, i),
                                                    &game.buildings, &cfg.building));
        occupiedByKingdom[i] = game.residents[i].position();
    }

    // --- ⑥ 结算：内核落账（只有交货申报才入库）---
    int deliveredWood = 0;
    int deliveredMeat = 0;
    int deliveredIron = 0;
    int deliveredWheat = 0;
    int felled = 0;
    int killed = 0;
    int mined = 0;
    int depleted = 0;
    int enteredWeakened = 0;
    int enteredStarving = 0;
    int tookStarveDamage = 0;
    int farmsCompleted = 0;
    int cropsSowed = 0;
    int cropsHarvested = 0;
    std::string weakenedIds;
    std::string starvingIds;
    std::string hurtIds;
    for (std::size_t i = 0; i < results.size(); ++i) {
        const tk::ActionResult& r = results[i];
        if (r.treeFell) ++felled;
        if (r.preyKilled) ++killed;
        if (r.oreMined) ++mined;
        if (r.oreDepleted) ++depleted;
        if (r.enteredWeakened) {
            ++enteredWeakened;
            appendResidentTag(weakenedIds, i);
        }
        if (r.enteredStarving) {
            ++enteredStarving;
            appendResidentTag(starvingIds, i);
        }
        if (r.tookStarveDamage) {
            ++tookStarveDamage;
            appendResidentTag(hurtIds, i);
        }
        if (r.farmConstructed) ++farmsCompleted;
        if (r.cropSowed) ++cropsSowed;
        if (r.cropHarvested) ++cropsHarvested;
        if (r.deliveredAmount <= 0) continue;
        switch (r.deliveredType) {
            case tk::CarryResource::Wood: deliveredWood += r.deliveredAmount; break;
            case tk::CarryResource::Meat: deliveredMeat += r.deliveredAmount; break;
            case tk::CarryResource::Iron: deliveredIron += r.deliveredAmount; break;
            case tk::CarryResource::Wheat: deliveredWheat += r.deliveredAmount; break;
            case tk::CarryResource::None: break;
        }
    }
    // ⑥-1 交货入账并刷新对应压力（库存唯一权威副本在 game.wood/meat/iron）。
    if (deliveredWood > 0) {
        game.wood += deliveredWood;
        game.woodDeliveredTotal += deliveredWood;
        game.kingdom.onDelivered(tk::CarryResource::Wood, game.wood, cfg.kingdom);
    }
    if (deliveredMeat > 0) {
        game.meat += deliveredMeat;
        game.meatDeliveredTotal += deliveredMeat;
        game.kingdom.onDelivered(tk::CarryResource::Meat, game.meat, cfg.kingdom);
    }
    if (deliveredIron > 0) {
        game.iron += deliveredIron;
        game.kingdom.onDelivered(tk::CarryResource::Iron, game.iron, cfg.kingdom);
    }
    if (deliveredWheat > 0) {
        // ⑥-1：小麦入账（唯一权威库存在 game.wheat），累计交货观测值同步累加。
        game.wheat += deliveredWheat;
        game.wheatDeliveredTotal += deliveredWheat;
    }
    game.farmsCompletedTotal += farmsCompleted;
    game.cropsSowedTotal += cropsSowed;
    game.cropsHarvestedTotal += cropsHarvested;

    // ⑥-1b 建筑开工核木：扫描 Planned 建筑（按 id 升序 = vector 顺序），只要库存木足够，
    // 就原子扣减 woodCost 并 Planned -> UnderConstruction；无计划建筑时是零成本空操作。
    int farmsStarted = 0;
    int woodSpent = 0;
    std::string startedIds;
    {
        std::vector<std::uint64_t> plannedIds;
        for (const tk::Building& b : game.buildings.all()) {
            if (b.status == tk::BuildingStatus::Planned) plannedIds.push_back(b.id);
        }
        std::sort(plannedIds.begin(), plannedIds.end());
        for (const std::uint64_t id : plannedIds) {
            const tk::Building* b = game.buildings.findById(id);
            if (b == nullptr || b->status != tk::BuildingStatus::Planned) continue;
            const int cost = b->woodCost(cfg.building);
            if (game.wood < cost) continue;
            // 原子语义：只有 startConstruction 真的把 Planned 转成 UnderConstruction 才扣木。
            if (game.buildings.startConstruction(id)) {
                game.wood -= cost;
                woodSpent += cost;
                ++farmsStarted;
                if (!startedIds.empty()) startedIds += ",";
                startedIds += "#" + std::to_string(id);
            }
        }
        game.farmsStartedTotal += farmsStarted;
        game.woodSpentTotal += woodSpent;
    }

    // ⑥-2 低饱食优先公平分粮：先收集本 tick 所有 requestEatFood 的居民下标，
    // 按 (resident.satiety() 升序, resident.id() 升序) 确定性排序后逐个审批（双食物优先级不变）：
    //   猎人  ：有肉先扣 1 肉(+10)，无肉再扣 1 小麦(+3)；
    //   非猎人：有小麦先扣 1 小麦(+3)，无小麦再扣 1 肉(+5)；
    //   对应库存不足则跳过（不扣负、不加饱食、不置冷却）。同 tick ⑥-1 刚入库的粮可当 tick 被吃。
    //   紧粮时最饿者先吃，避免数组靠后的居民被前面的人抢光口粮而饿进 Starving。
    std::vector<std::size_t> eaters;
    for (std::size_t i = 0; i < results.size(); ++i) {
        if (results[i].requestEatFood) eaters.push_back(i);
    }
    std::sort(eaters.begin(), eaters.end(), [&game](std::size_t a, std::size_t b) {
        const int satA = game.residents[a].satiety();
        const int satB = game.residents[b].satiety();
        if (satA != satB) return satA < satB;
        return game.residents[a].id() < game.residents[b].id();
    });
    int eatenMeat = 0;
    int eatenWheat = 0;
    int totalMeatRestore = 0;
    int totalWheatRestore = 0;
    std::string eaterIds;  // 吃肉居民（旧事件正文沿用此名，保持旧文案逐字不变）
    std::string wheatEaterIds;
    for (const std::size_t i : eaters) {
        const bool isHunter = game.residents[i].role() == tk::ResidentRole::Hunter;
        tk::CarryResource food = tk::CarryResource::None;
        if (isHunter) {
            if (game.meat > 0) food = tk::CarryResource::Meat;
            else if (game.wheat > 0) food = tk::CarryResource::Wheat;
        } else {
            if (game.wheat > 0) food = tk::CarryResource::Wheat;
            else if (game.meat > 0) food = tk::CarryResource::Meat;
        }
        if (food == tk::CarryResource::Meat) {
            --game.meat;
            totalMeatRestore += game.residents[i].applyMeal(tk::CarryResource::Meat, cfg.resident);
            ++eatenMeat;
            ++game.meatEatenTotal;
            appendResidentTag(eaterIds, i);
        } else if (food == tk::CarryResource::Wheat) {
            --game.wheat;
            totalWheatRestore += game.residents[i].applyMeal(tk::CarryResource::Wheat, cfg.resident);
            ++eatenWheat;
            ++game.wheatEatenTotal;
            appendResidentTag(wheatEaterIds, i);
        }
    }

    // ⑥-3 双向禁止心灵感应：只有此刻站在据点内的居民才上报；随后统一刷新
    //     粮食压力（肉+小麦）、木材两路压力（手动+计划建筑自动）与建筑/农耕压力。
    reportBaseResidentsAndRefresh(game, cfg);
    // ---- Round 3：⑥-3 末尾自治经济决策与权威落盘（仅 autonomousEconomy 开启时）----
    if (cfg.kingdom.autonomousEconomy) {
        runAutonomousEconomy(game, cfg);
    }

    // ---- Round 2：农业/建筑事件分支 ----
    // 仅当本 tick 真有开工/完工/小麦交货/吃小麦/播种/收获时才走这里；旧四职业场景（这些计数全 0）
    // 仍走下面原有的 ⑥-4 文案逻辑，逐字不变（旧冒烟对事件正文的精确断言继续成立）。
    const bool anyAgriEvent = farmsStarted > 0 || farmsCompleted > 0 || deliveredWheat > 0 ||
                              eatenWheat > 0 || cropsSowed > 0 || cropsHarvested > 0;
    if (anyAgriEvent) {
        constexpr int kMessageBodyMaxWidth = 90;
        const bool anyDeliveryAll = deliveredWood > 0 || deliveredMeat > 0 || deliveredIron > 0 ||
                                    deliveredWheat > 0;
        const bool anyWeakened = enteredWeakened > 0;
        const bool anyStarving = enteredStarving > 0;
        const bool anyDamage = tookStarveDamage > 0;
        const bool anyHarvest = felled > 0 || killed > 0 || mined > 0 || depleted > 0;
        char buffer[768];
        std::vector<std::string> detailed;
        std::string deliveryLedger;
        if (anyDeliveryAll) {
            std::snprintf(buffer, sizeof(buffer),
                          "交货入库 木+%d 肉+%d 铁+%d 麦+%d | 库存 木%d 肉%d 铁%d 麦%d",
                          deliveredWood, deliveredMeat, deliveredIron, deliveredWheat, game.wood,
                          game.meat, game.iron, game.wheat);
            deliveryLedger = buffer;
            detailed.push_back(std::string(buffer) + " | 压力 木" + std::to_string(game.kingdom.demand().woodPressure) +
                               " 肉" + std::to_string(game.kingdom.demand().meatPressure) + " 铁" +
                               std::to_string(game.kingdom.demand().ironPressure));
        }
        if (eatenMeat > 0) {
            std::snprintf(buffer, sizeof(buffer), "吃生肉%d块(居民%s) 饱食+%d 肉库存%d", eatenMeat,
                          eaterIds.c_str(), totalMeatRestore, game.meat);
            detailed.push_back(buffer);
        }
        if (eatenWheat > 0) {
            std::snprintf(buffer, sizeof(buffer), "吃小麦%d份(居民%s) 饱食+%d 麦库存%d", eatenWheat,
                          wheatEaterIds.c_str(), totalWheatRestore, game.wheat);
            detailed.push_back(buffer);
        }
        if (farmsStarted > 0) {
            std::snprintf(buffer, sizeof(buffer), "农场开工%d座(编号%s) 扣木%d 余木%d", farmsStarted,
                          startedIds.c_str(), woodSpent, game.wood);
            detailed.push_back(buffer);
        }
        if (farmsCompleted > 0) {
            std::snprintf(buffer, sizeof(buffer), "农场完工%d座 转Completed", farmsCompleted);
            detailed.push_back(buffer);
        }
        if (cropsSowed > 0 || cropsHarvested > 0) {
            std::snprintf(buffer, sizeof(buffer), "播种%d格 收获%d格", cropsSowed, cropsHarvested);
            detailed.push_back(buffer);
        }
        if (anyWeakened) {
            std::snprintf(buffer, sizeof(buffer), "进入虚弱%d人(居民%s) 饱食0 不扣血仍可工作", enteredWeakened,
                          weakenedIds.c_str());
            detailed.push_back(buffer);
        }
        if (anyStarving) {
            std::snprintf(buffer, sizeof(buffer), "进入饥饿%d人(居民%s) 饱食0 无法工作", enteredStarving,
                          starvingIds.c_str());
            detailed.push_back(buffer);
        }
        if (anyDamage) {
            std::snprintf(buffer, sizeof(buffer), "饥饿扣血%d人(居民%s)", tookStarveDamage, hurtIds.c_str());
            detailed.push_back(buffer);
        }
        if (anyHarvest) {
            std::snprintf(buffer, sizeof(buffer), "砍倒树%d 击杀%d 采出铁矿%d 枯竭%d", felled, killed, mined,
                          depleted);
            detailed.push_back(buffer);
        }
        std::string message;
        for (const std::string& part : detailed) {
            if (part.empty()) continue;
            if (!message.empty()) message += " | ";
            message += part;
        }
        if (tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
            // 第二层：交货主信息 + 农业计数紧凑摘要。
            char tail[512];
            std::snprintf(tail, sizeof(tail),
                          "吃生肉%d 吃小麦%d 开工%d 完工%d 播种%d 收获%d 入虚弱%d 入饥饿%d 扣血%d 伐%d 猎%d 矿%d",
                          eatenMeat, eatenWheat, farmsStarted, farmsCompleted, cropsSowed, cropsHarvested,
                          enteredWeakened, enteredStarving, tookStarveDamage, felled, killed, mined);
            message = anyDeliveryAll ? (deliveryLedger + " | " + tail) : std::string(tail);
        }
        if (tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
            // 第三层：单行短中文计数（含库存/粮库存）。
            std::snprintf(buffer, sizeof(buffer),
                          "事:木%d 肉%d 铁%d 麦%d 吃%d/%d 弱%d 饥%d 血%d 开%d 完%d 种%d 收%d 伐%d 猎%d 矿%d |库木%d 肉%d 铁%d 麦%d",
                          deliveredWood, deliveredMeat, deliveredIron, deliveredWheat, eatenMeat, eatenWheat,
                          enteredWeakened, enteredStarving, tookStarveDamage, farmsStarted, farmsCompleted,
                          cropsSowed, cropsHarvested, felled, killed, mined, game.wood, game.meat, game.iron,
                          game.wheat);
            message = buffer;
        }
        if (tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
            // 第四层：极端同 tick 多事件兜底（纯窄 ASCII 遥测，仍保证 <=90 显示列）。
            std::snprintf(buffer, sizeof(buffer),
                          "E:W%d M%d I%d H%d e%d/%d w%d s%d d%d b%d f%d q%d h%d k%d m%d n%d",
                          deliveredWood, deliveredMeat, deliveredIron, deliveredWheat, eatenMeat, eatenWheat,
                          enteredWeakened, enteredStarving, tookStarveDamage, farmsStarted, farmsCompleted,
                          cropsSowed, cropsHarvested, felled, killed, mined);
            message = buffer;
        }
        setMessage(game, message);
    }

    // ⑥-4 动态事件消息：交货 / 吃生肉 / 进入虚弱(Weakened) / 进入饥饿(Starving) / 饥饿扣血 / 砍猎挖。
    //      右栏事件消息区固定 2 行（前缀 11 列 + 正文最多 90 显示列）；
    //      多类事件同 tick 齐发时逐级退到紧凑计数，保证关键信息不被截断。
    {
        const bool anyDelivery = deliveredWood > 0 || deliveredMeat > 0 || deliveredIron > 0;
        const bool anyMeal = eatenMeat > 0;
        const bool anyWeakened = enteredWeakened > 0;
        const bool anyStarving = enteredStarving > 0;
        const bool anyDamage = tookStarveDamage > 0;
        const bool anyHarvest = felled > 0 || killed > 0 || mined > 0 || depleted > 0;
        if (!anyAgriEvent && (anyDelivery || anyMeal || anyWeakened || anyStarving || anyDamage || anyHarvest)) {
            char buffer[512];
            char prefixBuffer[320];
            std::string deliveryLedger;
            if (anyDelivery) {
                std::snprintf(prefixBuffer, sizeof(prefixBuffer),
                              "交货入库 木+%d 肉+%d 铁+%d | 库存 木%d 肉%d 铁%d", deliveredWood,
                              deliveredMeat, deliveredIron, game.wood, game.meat, game.iron);
                deliveryLedger = prefixBuffer;
            }

            std::vector<std::string> detailed;
            if (anyDelivery) {
                std::snprintf(buffer, sizeof(buffer),
                              "交货入库 木+%d 肉+%d 铁+%d | 库存 木%d 肉%d 铁%d | 压力 木%d 肉%d 铁%d",
                              deliveredWood, deliveredMeat, deliveredIron, game.wood, game.meat,
                              game.iron, game.kingdom.demand().woodPressure,
                              game.kingdom.demand().meatPressure,
                              game.kingdom.demand().ironPressure);
                detailed.push_back(buffer);
            }
            if (anyMeal) {
                std::snprintf(buffer, sizeof(buffer), "吃生肉%d块(居民%s) 饱食+%d 肉库存%d",
                              eatenMeat, eaterIds.c_str(), totalMeatRestore, game.meat);
                detailed.push_back(buffer);
            }
            if (anyWeakened) {
                // Weakened：免疫饥饿扣血的职业（猎人）首次饿到 0；不扣血、仍可工作/归巢。
                std::snprintf(buffer, sizeof(buffer), "进入虚弱%d人(居民%s) 饱食0 不扣血仍可工作",
                              enteredWeakened, weakenedIds.c_str());
                detailed.push_back(buffer);
            }
            if (anyStarving) {
                // Starving：非免疫职业首次饿到 0；停止工作、野外冻结、按间隔扣血。
                std::snprintf(buffer, sizeof(buffer), "进入饥饿%d人(居民%s) 饱食0 无法工作",
                              enteredStarving, starvingIds.c_str());
                detailed.push_back(buffer);
            }
            if (anyDamage) {
                std::snprintf(buffer, sizeof(buffer), "饥饿扣血%d人(居民%s)", tookStarveDamage,
                              hurtIds.c_str());
                detailed.push_back(buffer);
            }
            if (anyHarvest) {
                std::string note;
                if (felled > 0) note += "砍倒树: 木材记入背负, 回据点交货才入库降压";
                if (killed > 0) {
                    if (!note.empty()) note += " | ";
                    note += "击杀猎物: 肉记入背负, 回据点交货才入库降压";
                }
                if (mined > 0) {
                    if (!note.empty()) note += " | ";
                    note += "开采铁矿: 铁矿记入背负, 回据点交货才入库降压";
                }
                if (depleted > 0) {
                    if (!note.empty()) note += " | ";
                    note += "矿脉枯竭: 该格变为平地";
                }
                detailed.push_back(note);
            }
            auto joinParts = [](const std::vector<std::string>& parts) {
                std::string out;
                for (const std::string& part : parts) {
                    if (part.empty()) continue;
                    if (!out.empty()) out += " | ";
                    out += part;
                }
                return out;
            };
            constexpr int kMessageBodyMaxWidth = 90;  // 2 行 x 54 列减去 "[事件消息] " 前缀后的安全正文宽
            std::string message = joinParts(detailed);
            if (tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
                if (anyDelivery) {
                    // 交货主信息保持开头，其余事件并成可读计数（正文<=90列）；库存保留，压力在下一 tick 面板可见。
                    std::snprintf(buffer, sizeof(buffer),
                                  "%s | 吃生肉%d块 入虚弱%d 入饥饿%d 扣血%d 砍倒%d 击杀%d 采出%d",
                                  deliveryLedger.c_str(), eatenMeat, enteredWeakened,
                                  enteredStarving, tookStarveDamage, felled, killed, mined);
                    message = buffer;
                    if (depleted > 0) {
                        std::snprintf(buffer, sizeof(buffer), " 枯竭%d", depleted);
                        message += buffer;
                    }
                } else {
                    std::vector<std::string> compact;
                    if (anyMeal) {
                        std::snprintf(buffer, sizeof(buffer), "吃生肉%d块 余肉%d", eatenMeat, game.meat);
                        compact.push_back(buffer);
                    }
                    if (anyWeakened) {
                        std::snprintf(buffer, sizeof(buffer), "入虚弱%d人", enteredWeakened);
                        compact.push_back(buffer);
                    }
                    if (anyStarving) {
                        std::snprintf(buffer, sizeof(buffer), "入饥饿%d人", enteredStarving);
                        compact.push_back(buffer);
                    }
                    if (anyDamage) {
                        std::snprintf(buffer, sizeof(buffer), "饥饿扣血%d人", tookStarveDamage);
                        compact.push_back(buffer);
                    }
                    if (anyHarvest) {
                        std::snprintf(buffer, sizeof(buffer), "砍倒树%d 击杀猎物%d 采出铁矿%d 枯竭矿脉%d",
                                      felled, killed, mined, depleted);
                        compact.push_back(buffer);
                    }
                    message = joinParts(compact);
                    // 仅“砍猎挖”事件且过长：沿用 v3 的紧凑提示（含降压说明）。
                    if (anyHarvest && !anyMeal && !anyWeakened && !anyStarving && !anyDamage &&
                        tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
                        std::snprintf(buffer, sizeof(buffer),
                                      "事件: 砍倒树%d 击杀猎物%d 采出铁矿%d 枯竭矿脉%d | 回据点交货才入库降压",
                                      felled, killed, mined, depleted);
                        message = buffer;
                    }
                }
                if (tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
                    std::snprintf(buffer, sizeof(buffer),
                                  "事件: 交木+%d 肉+%d 铁+%d 吃%d 弱%d 饥%d 血%d 伐%d 猎%d 矿%d | 肉%d 压%d/%d/%d",
                                  deliveredWood, deliveredMeat, deliveredIron, eatenMeat,
                                  enteredWeakened, enteredStarving, tookStarveDamage, felled, killed,
                                  mined, game.meat,
                                  game.kingdom.demand().woodPressure,
                                  game.kingdom.demand().meatPressure,
                                  game.kingdom.demand().ironPressure);
                    message = buffer;
                }
            }
            setMessage(game, message);
        }
    }

    // ⑥-5 生态结算：先游荡再自然刷新（两者都只认 Floor + 世界实体互斥，不看据点）。
    game.resources.tickWander(game.map, game.rng);
    game.resources.tickRespawn(game.map, cfg.resource, game.rng);
    // Round 2：⑥-5 末尾推进所有 Completed 农场的 Growing 格生长；满 wheatGrowTicks 转 Mature。
    game.buildings.tickCrops(cfg.building);
}

// ===========================================================================
// 五、状态指纹
// ---------------------------------------------------------------------------
// 谁拥有状态谁负责 mixInto；这里按固定顺序汇总所有层 + 内核账本 + Rng::draws。
// ===========================================================================
std::uint64_t fingerprintOf(const Game& game) {
    tk::Fingerprint fp;
    fp.mix(game.tick);
    game.map.mixInto(fp);
    game.resources.mixInto(fp);
    game.claims.mixInto(fp);
    game.kingdom.mixInto(fp);
    fp.mix(game.wood);
    fp.mix(game.meat);
    fp.mix(game.iron);
    fp.mix(game.wheat);            // Round 2：小麦库存
    game.buildings.mixInto(fp);    // Round 2：全部建筑/工地进度/绑定/9 格作物
    fp.mix(static_cast<std::uint64_t>(game.residents.size()));
    for (const tk::Resident& resident : game.residents) resident.mixInto(fp);
    fp.mix(game.nextResidentId);   // Round 3：动态招募下一个 id（行为状态）
    fp.mix(game.rng.draws());
    return fp.value();
}

std::string fingerprintHex(const Game& game) {
    tk::Fingerprint fp;
    fp.mix(fingerprintOf(game));
    return fp.hex();
}

// ===========================================================================
// 二、无头基准专用代码（Round 4/5 baseline；零第三方依赖）
// ===========================================================================

// ---------------------------------------------------------------------------
// 2.1 手写 JSON DOM：对象保持插入顺序；数字有限性检查；字符串严格转义。
// ---------------------------------------------------------------------------
class Json {
public:
    enum class Kind { Null, Bool, Int, Double, String, Array, Object };

    Json() = default;

    static Json boolean(bool value) {
        Json j;
        j.kind_ = Kind::Bool;
        j.bool_ = value;
        return j;
    }
    static Json integer(long long value) {
        Json j;
        j.kind_ = Kind::Int;
        j.int_ = value;
        return j;
    }
    static Json real(double value) {
        Json j;
        j.kind_ = Kind::Double;
        j.double_ = value;
        return j;
    }
    static Json string(std::string value) {
        Json j;
        j.kind_ = Kind::String;
        j.string_ = std::move(value);
        return j;
    }
    static Json array() {
        Json j;
        j.kind_ = Kind::Array;
        return j;
    }
    static Json object() {
        Json j;
        j.kind_ = Kind::Object;
        return j;
    }

    Json& push(Json value) {
        if (kind_ == Kind::Array) items_.push_back(std::move(value));
        return *this;
    }
    Json& push(bool value) { return push(boolean(value)); }
    Json& push(int value) { return push(integer(value)); }
    Json& push(long long value) { return push(integer(value)); }
    Json& push(double value) { return push(real(value)); }
    Json& push(const char* value) { return push(string(value)); }
    Json& set(const std::string& key, Json value) {
        if (kind_ == Kind::Object) members_.emplace_back(key, std::move(value));
        return *this;
    }
    Json& set(const std::string& key, bool value) { return set(key, boolean(value)); }
    Json& set(const std::string& key, int value) { return set(key, integer(value)); }
    Json& set(const std::string& key, long long value) { return set(key, integer(value)); }
    Json& set(const std::string& key, unsigned value) { return set(key, integer(static_cast<long long>(value))); }
    Json& set(const std::string& key, double value) { return set(key, real(value)); }
    Json& set(const std::string& key, const char* value) { return set(key, string(value)); }
    Json& set(const std::string& key, const std::string& value) { return set(key, string(value)); }

    std::string dump(int indent = 2) const {
        std::string out;
        dumpTo(out, indent, 0);
        return out;
    }

private:
    static std::string escape(const std::string& text) {
        std::string out;
        out.reserve(text.size() + 2);
        out.push_back('"');
        for (const unsigned char c : text) {
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                        out += buf;
                    } else {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
            }
        }
        out.push_back('"');
        return out;
    }

    static std::string formatDouble(double value) {
        if (!std::isfinite(value)) return "null";
        if (value == 0.0) value = 0.0;  // 规范化 -0.0
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(15) << value;
        return out.str();
    }

    static void appendIndent(std::string& out, int indent, int depth) {
        const int count = std::max(0, indent * depth);
        out.append(static_cast<std::size_t>(count), ' ');
    }

    void dumpTo(std::string& out, int indent, int depth) const {
        switch (kind_) {
            case Kind::Null: out += "null"; break;
            case Kind::Bool: out += (bool_ ? "true" : "false"); break;
            case Kind::Int: out += std::to_string(int_); break;
            case Kind::Double: out += formatDouble(double_); break;
            case Kind::String: out += escape(string_); break;
            case Kind::Array: {
                if (items_.empty()) {
                    out += "[]";
                    break;
                }
                out += "[\n";
                for (std::size_t i = 0; i < items_.size(); ++i) {
                    appendIndent(out, indent, depth + 1);
                    items_[i].dumpTo(out, indent, depth + 1);
                    if (i + 1 < items_.size()) out += ",";
                    out += "\n";
                }
                appendIndent(out, indent, depth);
                out += "]";
                break;
            }
            case Kind::Object: {
                if (members_.empty()) {
                    out += "{}";
                    break;
                }
                out += "{\n";
                for (std::size_t i = 0; i < members_.size(); ++i) {
                    appendIndent(out, indent, depth + 1);
                    out += escape(members_[i].first);
                    out += ": ";
                    members_[i].second.dumpTo(out, indent, depth + 1);
                    if (i + 1 < members_.size()) out += ",";
                    out += "\n";
                }
                appendIndent(out, indent, depth);
                out += "}";
                break;
            }
        }
    }

    Kind kind_ = Kind::Null;
    bool bool_ = false;
    long long int_ = 0;
    double double_ = 0.0;
    std::string string_;
    std::vector<Json> items_;
    std::vector<std::pair<std::string, Json>> members_;
};

// ---------------------------------------------------------------------------
// 2.2 统计工具：均值、线性插值百分位、min/max/mean 描述对象。
//   百分位定义：升序排序后 rank = p * (n - 1)，在相邻次序统计量间线性插值。
// ---------------------------------------------------------------------------
double meanOrZero(const std::vector<double>& values) {
    if (values.empty()) return 0.0;
    double sum = 0.0;
    for (const double v : values) sum += v;
    return sum / static_cast<double>(values.size());
}

double sumOrZero(const std::vector<double>& values) {
    double sum = 0.0;
    for (const double v : values) sum += v;
    return sum;
}

double percentile(std::vector<double> values, double p) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const double rank = p * static_cast<double>(values.size() - 1);
    const std::size_t lo = static_cast<std::size_t>(std::floor(rank));
    const std::size_t hi = std::min(values.size() - 1, lo + 1);
    const double frac = rank - static_cast<double>(lo);
    return values[lo] + (values[hi] - values[lo]) * frac;
}

Json describe(const std::vector<double>& values) {
    Json o = Json::object();
    o.set("count", static_cast<long long>(values.size()));
    if (values.empty()) {
        o.set("mean", 0.0).set("min", 0.0).set("max", 0.0);
        return o;
    }
    double sum = 0.0;
    double lo = values.front();
    double hi = values.front();
    for (const double v : values) {
        sum += v;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    o.set("mean", sum / static_cast<double>(values.size()));
    o.set("min", lo);
    o.set("max", hi);
    return o;
}

std::string conditionShort(tk::ResidentCondition condition) {
    switch (condition) {
        case tk::ResidentCondition::Healthy: return "Healthy";
        case tk::ResidentCondition::Weakened: return "Weakened";
        case tk::ResidentCondition::Starving: return "Starving";
    }
    return "Unknown";
}

Options makeOptions(const tk::GameConfig& cfg) {
    Options opt;
    opt.config = cfg;
    opt.speedSpecified = false;
    return opt;
}

// ---------------------------------------------------------------------------
// 2.3 configSnapshot：直接从编译期 tk::GameConfig 默认值序列化全部关键参数，
//     不手抄数字，保证与 include/config.h 的真实值逐项一致。
// ---------------------------------------------------------------------------
Json makeConfigSnapshot(const tk::GameConfig& c) {
    Json root = Json::object();
    root.set("note", "Actual compiled defaults from tk::GameConfig (include/config.h); never modified by sim_bench. Scenario-local overrides are recorded under each scenario.configOverrides.");

    {
        Json m = Json::object();
        m.set("width", c.map.width);
        m.set("height", c.map.height);
        m.set("wallDensityPercent", c.map.wallDensityPercent);
        m.set("wallSmoothingIterations", c.map.wallSmoothingIterations);
        m.set("generateRiver", c.map.generateRiver);
        m.set("oreClusters", c.map.oreClusters);
        m.set("orePerCluster", c.map.orePerCluster);
        m.set("oreReservePerTile", c.map.oreReservePerTile);
        m.set("oreYieldPerMine", c.map.oreYieldPerMine);
        m.set("baseWidth", c.map.baseWidth);
        m.set("baseHeight", c.map.baseHeight);
        m.set("spawnClearRadius", c.map.spawnClearRadius);
        m.set("seed", c.map.seed);
        root.set("map", m);
    }
    {
        Json rc = Json::object();
        const char* names[4] = {"Tree", "Cow", "Sheep", "Chicken"};
        for (int i = 0; i < 4; ++i) {
            const tk::ResourceSpeciesConfig& sp = c.resource.species[static_cast<std::size_t>(i)];
            Json one = Json::object();
            one.set("initialCount", sp.initialCount);
            one.set("naturalCap", sp.naturalCap);
            one.set("respawnIntervalTicks", sp.respawnIntervalTicks);
            one.set("minSpacing", sp.minSpacing);
            rc.set(names[i], one);
        }
        root.set("resourceSpecies", rc);
    }
    {
        Json b = Json::object();
        b.set("farmWidth", c.building.farmWidth);
        b.set("farmHeight", c.building.farmHeight);
        b.set("farmWoodCost", c.building.farmWoodCost);
        b.set("farmBuildTicks", c.building.farmBuildTicks);
        b.set("wheatGrowTicks", c.building.wheatGrowTicks);
        b.set("wheatYieldPerTile", c.building.wheatYieldPerTile);
        root.set("building", b);
    }
    {
        Json r = Json::object();
        r.set("maxHp", c.resident.maxHp);
        r.set("maxSatiety", c.resident.maxSatiety);
        r.set("maxArmor", c.resident.maxArmor);
        r.set("moveIntervalTicks", c.resident.moveIntervalTicks);
        r.set("carryCapacity", c.resident.carryCapacity);
        r.set("hunterAttack", c.resident.hunterAttack);
        r.set("hunterAttackIntervalTicks", c.resident.hunterAttackIntervalTicks);
        r.set("hunterCarryCapacity", c.resident.hunterCarryCapacity);
        r.set("minerMineTicks", c.resident.minerMineTicks);
        r.set("minerCarryCapacity", c.resident.minerCarryCapacity);
        r.set("wheatSatietyRestore", c.resident.wheatSatietyRestore);
        r.set("farmerSowTicks", c.resident.farmerSowTicks);
        r.set("farmerHarvestTicks", c.resident.farmerHarvestTicks);
        r.set("farmerCarryCapacity", c.resident.farmerCarryCapacity);
        r.set("satietyCostPerPoint", c.resident.satietyCostPerPoint);
        r.set("satietyDrainIdle", c.resident.satietyDrainIdle);
        r.set("satietyDrainWork", c.resident.satietyDrainWork);
        r.set("minHpFloor", c.resident.minHpFloor);
        r.set("starveDamageIntervalTicks", c.resident.starveDamageIntervalTicks);
        r.set("starveDamageAmount", c.resident.starveDamageAmount);
        r.set("meatSatietyRestore", c.resident.meatSatietyRestore);
        r.set("hunterMeatSatietyMultiplier", c.resident.hunterMeatSatietyMultiplier);
        r.set("hunterImmuneToHungerWeakening", c.resident.hunterImmuneToHungerWeakening);
        r.set("eatTriggerSatiety", c.resident.eatTriggerSatiety);
        r.set("eatCooldownTicks", c.resident.eatCooldownTicks);
        r.set("restHealIntervalTicks", c.resident.restHealIntervalTicks);
        r.set("restHealAmount", c.resident.restHealAmount);
        r.set("restExitSatiety", c.resident.restExitSatiety);
        r.set("hungryReturnThreshold", c.resident.hungryReturnThreshold);
        root.set("resident", r);
    }
    {
        Json d = Json::object();
        d.set("alpha", c.decision.alpha);
        d.set("beta", c.decision.beta);
        d.set("gamma", c.decision.gamma);
        d.set("delta", c.decision.delta);
        d.set("alphaGroupSuppression", c.decision.alphaGroupSuppression);
        d.set("switchMargin", c.decision.switchMargin);
        root.set("decision", d);
    }
    {
        Json g = Json::object();
        g.set("harvestPressureThreshold", c.group.harvestPressureThreshold);
        root.set("group", g);
    }
    {
        Json k = Json::object();
        k.set("pressureMax", c.kingdom.pressureMax);
        k.set("woodBatchSize", c.kingdom.woodBatchSize);
        k.set("meatBatchSize", c.kingdom.meatBatchSize);
        k.set("ironBatchSize", c.kingdom.ironBatchSize);
        k.set("baseWidth", c.kingdom.baseWidth);
        k.set("baseHeight", c.kingdom.baseHeight);
        k.set("woodcutterCount", c.kingdom.woodcutterCount);
        k.set("hunterCount", c.kingdom.hunterCount);
        k.set("minerCount", c.kingdom.minerCount);
        k.set("builderCount", c.kingdom.builderCount);
        k.set("farmerCount", c.kingdom.farmerCount);
        k.set("farmPressureFloor", c.kingdom.farmPressureFloor);
        k.set("hungerReportThreshold", c.kingdom.hungerReportThreshold);
        k.set("hungerTargetSatiety", c.kingdom.hungerTargetSatiety);
        k.set("autonomousEconomy", c.kingdom.autonomousEconomy);
        k.set("boundaryDetourPercent", c.kingdom.boundaryDetourPercent);
        k.set("kingdomDecisionIntervalTicks", c.kingdom.kingdomDecisionIntervalTicks);
        k.set("populationGrowthIntervalTicks", c.kingdom.populationGrowthIntervalTicks);
        k.set("maxResidentsCap", c.kingdom.maxResidentsCap);
        k.set("maxFarmsCap", c.kingdom.maxFarmsCap);
        k.set("kingdomSwitchMargin", c.kingdom.kingdomSwitchMargin);
        root.set("kingdom", k);
    }
    {
        Json v = Json::object();
        v.set("width", c.view.width);
        v.set("height", c.view.height);
        root.set("view", v);
    }
    root.set("frameIntervalMs", c.frameIntervalMs);
    return root;
}

Json makeMethodology() {
    Json m = Json::object();
    m.set("tickSampling", "Every metric is sampled at the end of a complete seven-segment tick (after the 6-5 stage), over the real Game state.");
    m.set("percentile", "p10 = linear interpolation between order statistics at rank 0.10*(n-1) after ascending sort, over the pooled resident-tick samples of the stated window/population.");
    m.set("steadyWindow", "Inclusive tick range [1000..4000] for A/B and [1000..5000] for D; full-cycle ranges are inclusive [1..N].");
    m.set("workerSatietyMean", "Arithmetic mean over pooled worker-tick satiety samples (each worker weighted equally per tick).");
    m.set("workerStarvingTicks", "Number of worker-ticks whose end-of-tick condition is Starving (person-ticks; 3 workers for A, 6 for B).");
    m.set("workerHpLossTotal", "Sum over full-cycle worker-ticks of max(0, hp_before_tick - hp_after_tick), i.e. actual hit points lost to starvation damage.");
    m.set("workerWorkRatio", "Fraction of steady-window worker-ticks whose end-of-tick state is Work or Return.");
    m.set("hunterWeakenedTicks", "Number of hunter-ticks (full cycle) whose end-of-tick condition is Weakened.");
    m.set("farmerStarvingTicks", "Number of farmer-ticks (full cycle) whose end-of-tick condition is Starving.");
    m.set("scenarioA", "Default GameConfig + overrides in configOverrides. Each tick before tickWorld: if kingdom.demand().woodPressure < 50, pass demandWood=true to stage 1 (requestWoodBatch).");
    m.set("scenarioB", "Default GameConfig + overrides in configOverrides. One 3x3 Farm is placed at findSiteNearBase(...) and driven through the public BuildingField API to Completed before tick 1 (9 Empty tiles). Derived pressures are refreshed once with main.cpp's reportBaseResidentsAndRefresh so tick 1 already reflects the completed farm. Each tick: if woodPressure < 50 request a wood batch.");
    m.set("scenarioC_rank", "For each real generated 50x50 map: weighted Dijkstra on walkable terrain (Floor cost 1, Water cost 2; move interval = moveIntervalTicks; entering a tile is charged on leaving the previous walkable tile, mirroring Resident::buildTravelTables). Candidates are inner-boundary tiles (x==1 || x==W-2 || y==1 || y==H-2) with Tile::Floor reachable from the actual woodcutter spawn. T_trip mirrors Resident::quoteTrip for a Tree from a fresh woodcutter (initial moveCooldown=0, satietyDrainAccum=0): T_go = max(1,0) + sumGo; T_work = harvestTicks (6); T_back = max(1, max(0, interval*terrainCost(tile) - T_work)) + sumBack. The candidate with maximum T_trip is farthestTile; ties keep the first in row-major (y, then x) order.");
    m.set("scenarioC_run", "All resources are cleared, exactly one Natural Tree is added at farthestTile, one fresh woodcutter (satiety 100, hp 100) stands at its normal spawn tile, and requestWoodBatch sets woodPressure=100. The real seven-segment tick then runs up to 1000 ticks; the first tick whose wood delivery reaches the kingdom ledger (woodDeliveredTotal > 0) completes the round trip. tripTicksActual is that tick index (number of tickWorld calls since tick 0). endSatiety is the woodcutter's satiety at the end of the delivery tick. enteredStarving means the woodcutter's condition was Starving at any end-of-tick, or hp dropped, or satiety reached 0 during the trip.");
    m.set("scenarioD", "Default GameConfig + autonomousEconomy=true, builderCount=1, farmerCount=0. 5000 ticks with a zero InputState (no manual keys at all). Reward is recomputed after every tick via buildEconomySnapshot + computeBoundaryMetrics + computeKingdomReward, exactly as the renderer/decision observes it.");
    m.set("scenarioD_populationMetrics", "overallIdleRatio = Idle person-ticks / all resident-ticks in [1000..5000], where the denominator uses the dynamically changing resident count at each tick. nonFoodWorkerIdleRatio = same restricted to Woodcutter and Miner roles. meanSatietySteady and p10SatietySteady pool all residents present at each steady tick. minSatietyAll covers every resident at every tick [1..5000]. starvingResidentTicks / weakenedResidentTicks are full-cycle resident-ticks by end-of-tick condition.");
    m.set("scenarioD_caps", "hitMaxFarmsCap is true if at any tick end the number of Planned + UnderConstruction + Completed farms is >= kingdom.maxFarmsCap. hitMaxResidentsCap is true if at any tick end residents.size() >= kingdom.maxResidentsCap.");
    m.set("determinism", "Scenario D seed 7 is executed twice from scratch in independent Game instances. finalFingerprint is fingerprintHex(game) after tick 5000. scenarioDDeterminismPass is full-string bitwise equality of both fingerprints.");
    m.set("allBalanceGatesPass", "scenarioAPass && scenarioBPass && scenarioCPass && scenarioDDeterminismPass. This round is a pure baseline: gate results are reported truthfully and do not change exit status.");
    return m;
}

// ===========================================================================
// 三、场景 A：单猎人产能压测（1 猎人养 3 名工作中的普通伐木工）
// ===========================================================================
struct ScenarioAResult {
    unsigned seed = 0;
    double workerMeanSatiety = 0.0;
    double workerP10Satiety = 0.0;
    int workerMinSatiety = 0;
    long long workerStarvingTicks = 0;
    long long workerHpLossTotal = 0;
    double workerWorkRatio = 0.0;
    long long hunterWeakenedTicks = 0;
    long long meatDeliveredTotal = 0;
    long long meatEatenTotal = 0;
    int finalMeatStock = 0;
    // extras (context only)
    long long steadyWorkerTicks = 0;
    long long workerWorkOrReturnTicks = 0;
    int finalWoodStock = 0;
    long long woodDeliveredTotal = 0;
    long long woodSpentTotal = 0;
};

bool scenarioASeedPass(const ScenarioAResult& r) {
    return r.workerMeanSatiety >= 50.0 && r.workerP10Satiety >= 35.0 &&
           r.workerStarvingTicks == 0 && r.workerHpLossTotal == 0 && r.workerWorkRatio >= 0.30;
}

ScenarioAResult runScenarioASeed(unsigned seed, const tk::GameConfig& defaults) {
    tk::GameConfig cfg = defaults;
    cfg.kingdom.woodcutterCount = 3;
    cfg.kingdom.hunterCount = 1;
    cfg.kingdom.minerCount = 0;
    cfg.kingdom.builderCount = 0;
    cfg.kingdom.farmerCount = 0;
    cfg.kingdom.autonomousEconomy = false;
    // 防砍光树摆烂工作负载保障：仅改 Tree 物种，绝不改动物/猎人/饱食/肉量参数。
    tk::ResourceSpeciesConfig& tree =
        cfg.resource.species[static_cast<std::size_t>(tk::ResourceType::Tree)];
    tree.initialCount = 40;
    tree.naturalCap = 40;
    tree.respawnIntervalTicks = 10;
    tree.minSpacing = 2;

    Game game = startNewGame(makeOptions(cfg), seed);

    ScenarioAResult r;
    r.seed = seed;
    r.workerMinSatiety = cfg.resident.maxSatiety;
    std::vector<double> steadySamples;
    steadySamples.reserve(static_cast<std::size_t>(3 * (4000 - 1000 + 1)));
    double steadySatietySum = 0.0;
    long long steadyWorkerTicks = 0;
    long long steadyWorkOrReturn = 0;
    long long starvingTicks = 0;
    long long hpLoss = 0;
    long long hunterWeak = 0;
    std::vector<int> prevHp;
    prevHp.reserve(game.residents.size());

    for (int tick = 1; tick <= 4000; ++tick) {
        tk::InputState in;
        in.demandWood = game.kingdom.demand().woodPressure < 50;
        prevHp.clear();
        for (const tk::Resident& resident : game.residents) prevHp.push_back(resident.hp());
        tickWorld(game, in, cfg);
        for (std::size_t i = 0; i < game.residents.size(); ++i) {
            const tk::Resident& resident = game.residents[i];
            if (resident.role() == tk::ResidentRole::Woodcutter) {
                const int satiety = resident.satiety();
                if (tick >= 1000) {
                    ++steadyWorkerTicks;
                    steadySatietySum += static_cast<double>(satiety);
                    steadySamples.push_back(static_cast<double>(satiety));
                    if (resident.state() == tk::ResidentState::Work ||
                        resident.state() == tk::ResidentState::Return) {
                        ++steadyWorkOrReturn;
                    }
                }
                if (satiety < r.workerMinSatiety) r.workerMinSatiety = satiety;
                if (resident.condition() == tk::ResidentCondition::Starving) ++starvingTicks;
                if (i < prevHp.size() && prevHp[i] > resident.hp()) {
                    hpLoss += static_cast<long long>(prevHp[i] - resident.hp());
                }
            } else if (resident.role() == tk::ResidentRole::Hunter) {
                if (resident.condition() == tk::ResidentCondition::Weakened) ++hunterWeak;
            }
        }
    }

    r.steadyWorkerTicks = steadyWorkerTicks;
    r.workerMeanSatiety = steadyWorkerTicks > 0
                              ? steadySatietySum / static_cast<double>(steadyWorkerTicks)
                              : 0.0;
    r.workerP10Satiety = percentile(steadySamples, 0.10);
    r.workerStarvingTicks = starvingTicks;
    r.workerHpLossTotal = hpLoss;
    r.workerWorkOrReturnTicks = steadyWorkOrReturn;
    r.workerWorkRatio = steadyWorkerTicks > 0
                            ? static_cast<double>(steadyWorkOrReturn) / static_cast<double>(steadyWorkerTicks)
                            : 0.0;
    r.hunterWeakenedTicks = hunterWeak;
    r.meatDeliveredTotal = game.meatDeliveredTotal;
    r.meatEatenTotal = game.meatEatenTotal;
    r.finalMeatStock = game.meat;
    r.finalWoodStock = game.wood;
    r.woodDeliveredTotal = game.woodDeliveredTotal;
    r.woodSpentTotal = game.woodSpentTotal;
    return r;
}

Json scenarioASeedJson(const ScenarioAResult& r) {
    Json o = Json::object();
    o.set("seed", static_cast<long long>(r.seed));
    o.set("workerMeanSatiety", r.workerMeanSatiety);
    o.set("workerP10Satiety", r.workerP10Satiety);
    o.set("workerMinSatiety", r.workerMinSatiety);
    o.set("workerStarvingTicks", r.workerStarvingTicks);
    o.set("workerHpLossTotal", r.workerHpLossTotal);
    o.set("workerWorkRatio", r.workerWorkRatio);
    o.set("hunterWeakenedTicks", r.hunterWeakenedTicks);
    o.set("meatDeliveredTotal", r.meatDeliveredTotal);
    o.set("meatEatenTotal", r.meatEatenTotal);
    o.set("finalMeatStock", r.finalMeatStock);
    o.set("steadyWorkerTicks", r.steadyWorkerTicks);
    o.set("workerWorkOrReturnTicks", r.workerWorkOrReturnTicks);
    o.set("pass", scenarioASeedPass(r));
    return o;
}

// ===========================================================================
// 四、场景 B：单农场产能压测（1 农民 + 1 座开局已完工 3x3 农场养 6 名伐木工）
// ===========================================================================
struct ScenarioBResult {
    unsigned seed = 0;
    double workerMeanSatiety = 0.0;
    double workerP10Satiety = 0.0;
    int workerMinSatiety = 0;
    long long workerStarvingTicks = 0;
    long long farmerStarvingTicks = 0;
    long long workerHpLossTotal = 0;
    double workerWorkRatio = 0.0;
    long long cropsSowedTotal = 0;
    long long cropsHarvestedTotal = 0;
    long long wheatDeliveredTotal = 0;
    long long wheatEatenTotal = 0;
    int finalWheatStock = 0;
    // extras (context only)
    bool farmPlaced = false;
    bool farmCompleted = false;
    int farmOriginX = -1;
    int farmOriginY = -1;
    std::string farmStatusAtStart;
    int farmEmptyTilesAtStart = 0;
    long long steadyWorkerTicks = 0;
    int finalWoodStock = 0;
    long long woodDeliveredTotal = 0;
    long long woodSpentTotal = 0;
    int finalMeatStock = 0;
    int completedFarmsFinal = 0;
};

bool scenarioBSeedPass(const ScenarioBResult& r) {
    return r.workerMeanSatiety >= 60.0 && r.workerP10Satiety >= 45.0 &&
           r.workerStarvingTicks == 0 && r.farmerStarvingTicks == 0 &&
           r.workerHpLossTotal == 0 && r.workerWorkRatio >= 0.35;
}

ScenarioBResult runScenarioBSeed(unsigned seed, const tk::GameConfig& defaults) {
    tk::GameConfig cfg = defaults;
    cfg.kingdom.woodcutterCount = 6;
    cfg.kingdom.hunterCount = 0;
    cfg.kingdom.minerCount = 0;
    cfg.kingdom.builderCount = 0;
    cfg.kingdom.farmerCount = 1;
    cfg.kingdom.autonomousEconomy = false;
    // 防砍光树工作负载保障：仅改 Tree 物种，绝不改农场/小麦/农民/饱食参数。
    tk::ResourceSpeciesConfig& tree =
        cfg.resource.species[static_cast<std::size_t>(tk::ResourceType::Tree)];
    tree.initialCount = 50;
    tree.naturalCap = 50;
    tree.respawnIntervalTicks = 8;
    tree.minSpacing = 2;

    Game game = startNewGame(makeOptions(cfg), seed);

    ScenarioBResult r;
    r.seed = seed;
    r.workerMinSatiety = cfg.resident.maxSatiety;
    // 开局放置 1 座直接处于 Completed 状态（9 格 Empty）的 3x3 农场。
    const std::optional<tk::Vec2> site = game.buildings.findSiteNearBase(
        game.map, game.kingdom.base(), cfg.building.farmWidth, cfg.building.farmHeight);
    if (site.has_value()) {
        r.farmPlaced = true;
        r.farmOriginX = site->x;
        r.farmOriginY = site->y;
        const std::uint64_t farmId =
            game.buildings.planBuilding(tk::BuildingType::Farm, *site, cfg.building);
        game.buildings.startConstruction(farmId);
        r.farmCompleted = game.buildings.advanceConstruction(farmId, std::max(1, cfg.building.farmBuildTicks));
        const tk::Building* farm = game.buildings.findById(farmId);
        if (farm != nullptr) {
            r.farmStatusAtStart = tk::buildingStatusName(farm->status);
            r.farmEmptyTilesAtStart = farm->countStage(tk::CropStage::Empty);
        }
    }
    game.wheat = 0;
    game.meat = 0;
    // tick-0 派生压力刷新（与 main.cpp 开局 reportBaseResidentsAndRefresh 同源）：
    // 让第 1 tick 的 ② 就能看到已完工农场的待耕作格（farmPressure >= farmPressureFloor）。
    reportBaseResidentsAndRefresh(game, cfg);

    std::vector<double> steadySamples;
    steadySamples.reserve(static_cast<std::size_t>(6 * (4000 - 1000 + 1)));
    double steadySatietySum = 0.0;
    long long steadyWorkerTicks = 0;
    long long steadyWorkOrReturn = 0;
    long long workerStarving = 0;
    long long farmerStarving = 0;
    long long hpLoss = 0;
    std::vector<int> prevHp;
    prevHp.reserve(game.residents.size());

    for (int tick = 1; tick <= 4000; ++tick) {
        tk::InputState in;
        in.demandWood = game.kingdom.demand().woodPressure < 50;
        prevHp.clear();
        for (const tk::Resident& resident : game.residents) prevHp.push_back(resident.hp());
        tickWorld(game, in, cfg);
        for (std::size_t i = 0; i < game.residents.size(); ++i) {
            const tk::Resident& resident = game.residents[i];
            if (resident.role() == tk::ResidentRole::Woodcutter) {
                const int satiety = resident.satiety();
                if (tick >= 1000) {
                    ++steadyWorkerTicks;
                    steadySatietySum += static_cast<double>(satiety);
                    steadySamples.push_back(static_cast<double>(satiety));
                    if (resident.state() == tk::ResidentState::Work ||
                        resident.state() == tk::ResidentState::Return) {
                        ++steadyWorkOrReturn;
                    }
                }
                if (satiety < r.workerMinSatiety) r.workerMinSatiety = satiety;
                if (resident.condition() == tk::ResidentCondition::Starving) ++workerStarving;
                if (i < prevHp.size() && prevHp[i] > resident.hp()) {
                    hpLoss += static_cast<long long>(prevHp[i] - resident.hp());
                }
            } else if (resident.role() == tk::ResidentRole::Farmer) {
                if (resident.condition() == tk::ResidentCondition::Starving) ++farmerStarving;
            }
        }
    }

    r.steadyWorkerTicks = steadyWorkerTicks;
    r.workerMeanSatiety = steadyWorkerTicks > 0
                              ? steadySatietySum / static_cast<double>(steadyWorkerTicks)
                              : 0.0;
    r.workerP10Satiety = percentile(steadySamples, 0.10);
    r.workerStarvingTicks = workerStarving;
    r.farmerStarvingTicks = farmerStarving;
    r.workerHpLossTotal = hpLoss;
    r.workerWorkRatio = steadyWorkerTicks > 0
                            ? static_cast<double>(steadyWorkOrReturn) / static_cast<double>(steadyWorkerTicks)
                            : 0.0;
    r.cropsSowedTotal = game.cropsSowedTotal;
    r.cropsHarvestedTotal = game.cropsHarvestedTotal;
    r.wheatDeliveredTotal = game.wheatDeliveredTotal;
    r.wheatEatenTotal = game.wheatEatenTotal;
    r.finalWheatStock = game.wheat;
    r.finalWoodStock = game.wood;
    r.woodDeliveredTotal = game.woodDeliveredTotal;
    r.woodSpentTotal = game.woodSpentTotal;
    r.finalMeatStock = game.meat;
    r.completedFarmsFinal = game.buildings.completedCount(tk::BuildingType::Farm);
    return r;
}

Json scenarioBSeedJson(const ScenarioBResult& r) {
    Json o = Json::object();
    o.set("seed", static_cast<long long>(r.seed));
    o.set("workerMeanSatiety", r.workerMeanSatiety);
    o.set("workerP10Satiety", r.workerP10Satiety);
    o.set("workerMinSatiety", r.workerMinSatiety);
    o.set("workerStarvingTicks", r.workerStarvingTicks);
    o.set("farmerStarvingTicks", r.farmerStarvingTicks);
    o.set("workerHpLossTotal", r.workerHpLossTotal);
    o.set("workerWorkRatio", r.workerWorkRatio);
    o.set("cropsSowedTotal", r.cropsSowedTotal);
    o.set("cropsHarvestedTotal", r.cropsHarvestedTotal);
    o.set("wheatDeliveredTotal", r.wheatDeliveredTotal);
    o.set("wheatEatenTotal", r.wheatEatenTotal);
    o.set("finalWheatStock", r.finalWheatStock);
    o.set("steadyWorkerTicks", r.steadyWorkerTicks);
    o.set("pass", scenarioBSeedPass(r));
    return o;
}

// ===========================================================================
// 五、场景 C：50x50 真实地形内边界往返物理压测
// ===========================================================================
constexpr long long kUnreachableTicks = std::numeric_limits<long long>::max() / 4;

struct TerrainTravelTables {
    long long interval = 1;
    std::vector<long long> sumGo;
    std::vector<long long> sumBack;
};

// 镜像 Resident::buildTravelTables（occupiedByOthers 为空：场景 C 仅 1 名居民）。
TerrainTravelTables buildTerrainTravelTables(const tk::GameMap& map, const tk::KingdomBase& base,
                                             const tk::ResidentConfig& rcfg,
                                             const tk::Vec2& startPos) {
    TerrainTravelTables tables;
    tables.interval = static_cast<long long>(std::max(1, rcfg.moveIntervalTicks));
    const int w = map.width();
    const int h = map.height();
    if (w <= 0 || h <= 0) return tables;
    const std::size_t cellCount = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    tables.sumGo.assign(cellCount, kUnreachableTicks);
    tables.sumBack.assign(cellCount, kUnreachableTicks);
    auto indexOf = [w](const tk::Vec2& p) -> std::size_t {
        return static_cast<std::size_t>(p.y) * static_cast<std::size_t>(w) +
               static_cast<std::size_t>(p.x);
    };
    using QueueItem = std::pair<long long, std::size_t>;
    std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>> open;

    if (map.inBounds(startPos) && map.isWalkable(startPos)) {
        const std::size_t start = indexOf(startPos);
        tables.sumGo[start] = 0;
        open.push({0, start});
    }
    while (!open.empty()) {
        const QueueItem top = open.top();
        open.pop();
        const long long du = top.first;
        const std::size_t ui = top.second;
        if (du != tables.sumGo[ui]) continue;
        const tk::Vec2 u{static_cast<int>(ui % static_cast<std::size_t>(w)),
                         static_cast<int>(ui / static_cast<std::size_t>(w))};
        const long long edge =
            (u == startPos) ? 0
                            : tables.interval *
                                  static_cast<long long>(tk::Resident::terrainMoveCost(map.at(u)));
        for (const tk::Vec2& d : tk::kCardinalDirs) {
            const tk::Vec2 v = u + d;
            if (!map.inBounds(v) || !map.isWalkable(v)) continue;
            const std::size_t vi = indexOf(v);
            const long long cand = du + edge;
            if (cand < tables.sumGo[vi]) {
                tables.sumGo[vi] = cand;
                open.push({cand, vi});
            }
        }
    }

    open = std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>>();
    for (int y = std::max(0, base.minY()); y <= std::min(h - 1, base.maxY()); ++y) {
        for (int x = std::max(0, base.minX()); x <= std::min(w - 1, base.maxX()); ++x) {
            const tk::Vec2 p{x, y};
            if (!map.inBounds(p) || !map.isWalkable(p)) continue;
            const std::size_t pi = indexOf(p);
            if (tables.sumBack[pi] != 0) {
                tables.sumBack[pi] = 0;
                open.push({0, pi});
            }
        }
    }
    while (!open.empty()) {
        const QueueItem top = open.top();
        open.pop();
        const long long dv = top.first;
        const std::size_t vi = top.second;
        if (dv != tables.sumBack[vi]) continue;
        const tk::Vec2 v{static_cast<int>(vi % static_cast<std::size_t>(w)),
                         static_cast<int>(vi / static_cast<std::size_t>(w))};
        const long long edge =
            base.contains(v)
                ? 0
                : tables.interval *
                      static_cast<long long>(tk::Resident::terrainMoveCost(map.at(v)));
        for (const tk::Vec2& d : tk::kCardinalDirs) {
            const tk::Vec2 u = v + d;
            if (!map.inBounds(u) || !map.isWalkable(u)) continue;
            if (base.contains(u)) continue;
            const std::size_t ui = indexOf(u);
            const long long cand = dv + edge;
            if (cand < tables.sumBack[ui]) {
                tables.sumBack[ui] = cand;
                open.push({cand, ui});
            }
        }
    }
    return tables;
}

// 镜像 Resident::quoteTrip(..., Kind::Tree, ...) 对一棵未锁定树从初始状态的 T_trip。
long long estimateTreeTripTicks(const tk::GameMap& map, const TerrainTravelTables& tables,
                                const tk::Vec2& standPos) {
    if (!map.inBounds(standPos) || !map.isWalkable(standPos)) return -1;
    const std::size_t w = static_cast<std::size_t>(map.width());
    const std::size_t idx = static_cast<std::size_t>(standPos.y) * w +
                            static_cast<std::size_t>(standPos.x);
    if (idx >= tables.sumGo.size() || idx >= tables.sumBack.size()) return -1;
    const long long sumGo = tables.sumGo[idx];
    const long long sumBack = tables.sumBack[idx];
    if (sumGo >= kUnreachableTicks || sumBack >= kUnreachableTicks) return -1;
    const long long tGo = std::max(1LL, 0LL) + sumGo;  // fresh Resident: moveCooldown_ == 0
    const long long tWork = static_cast<long long>(
        std::max(1, tk::resourceInfo(tk::ResourceType::Tree).harvestTicks));
    const long long cdArrive =
        tables.interval *
        static_cast<long long>(tk::Resident::terrainMoveCost(map.at(standPos)));
    const long long cRet = std::max(0LL, cdArrive - tWork);
    const long long tBack = std::max(1LL, cRet) + sumBack;
    return tGo + tWork + tBack;
}

struct ScenarioCResult {
    unsigned seed = 0;
    int mapWidth = 0;
    int mapHeight = 0;
    int mapBoundaryRadius = 0;
    int tankRadius = 0;
    int targetRadius = 0;
    bool tankCoversBoundary = false;
    int boundarySatietyRequired = 0;
    int boundaryFloorTiles = 0;
    int boundaryReachableTiles = 0;
    int farthestTileX = -1;
    int farthestTileY = -1;
    long long farthestEstimatedTripTicks = -1;
    long long farthestEstimatedSatietyRequired = -1;
    int spawnX = -1;
    int spawnY = -1;
    int pressureAtStart = 0;
    bool treePlaced = false;
    bool completedRoundTrip = false;
    long long tripTicksActual = -1;
    int endSatiety = 0;
    int hpAtReturn = 0;
    std::string conditionAtReturn;
    bool enteredStarving = false;
    int minSatietyObserved = 0;
    int minHpObserved = 0;
    long long ticksRun = 0;
    long long deliveredWood = 0;
    int finalWoodStock = 0;
};

bool scenarioCSeedPass(const ScenarioCResult& r) {
    return r.tankCoversBoundary && r.completedRoundTrip && r.endSatiety >= 1 && !r.enteredStarving;
}

ScenarioCResult runScenarioCSeed(unsigned seed, const tk::GameConfig& defaults) {
    tk::GameConfig cfg = defaults;
    cfg.kingdom.woodcutterCount = 1;
    cfg.kingdom.hunterCount = 0;
    cfg.kingdom.minerCount = 0;
    cfg.kingdom.builderCount = 0;
    cfg.kingdom.farmerCount = 0;
    cfg.kingdom.autonomousEconomy = false;

    Game game = startNewGame(makeOptions(cfg), seed);

    ScenarioCResult r;
    r.seed = seed;
    r.mapWidth = game.map.width();
    r.mapHeight = game.map.height();
    const tk::BoundaryReachMetrics metrics = game.kingdom.computeBoundaryMetrics(
        r.mapWidth, r.mapHeight, cfg.resident, cfg.kingdom);
    r.mapBoundaryRadius = metrics.mapBoundaryRadius;
    r.tankRadius = metrics.tankRadius;
    r.targetRadius = metrics.targetRadius;
    r.tankCoversBoundary = metrics.tankCoversBoundary;
    r.boundarySatietyRequired = metrics.boundarySatietyRequired;

    if (game.residents.empty()) return r;
    const tk::Vec2 spawnPos = game.residents[0].position();
    r.spawnX = spawnPos.x;
    r.spawnY = spawnPos.y;
    const TerrainTravelTables tables =
        buildTerrainTravelTables(game.map, game.kingdom.base(), cfg.resident, spawnPos);

    const int W = game.map.width();
    const int H = game.map.height();
    long long bestTrip = -1;
    tk::Vec2 bestTile{-1, -1};
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            if (!(x == 1 || x == W - 2 || y == 1 || y == H - 2)) continue;
            const tk::Vec2 p{x, y};
            if (game.map.at(p) != tk::Tile::Floor) continue;
            ++r.boundaryFloorTiles;
            const long long estimate = estimateTreeTripTicks(game.map, tables, p);
            if (estimate < 0) continue;
            ++r.boundaryReachableTiles;
            if (estimate > bestTrip) {  // strict: ties keep first in row-major order
                bestTrip = estimate;
                bestTile = p;
            }
        }
    }
    r.farthestTileX = bestTile.x;
    r.farthestTileY = bestTile.y;
    r.farthestEstimatedTripTicks = bestTrip;
    if (bestTrip >= 0) {
        const long long drain =
            bestTrip * static_cast<long long>(std::max(0, cfg.resident.satietyDrainWork));
        const long long delta =
            drain / static_cast<long long>(std::max(1, cfg.resident.satietyCostPerPoint));
        r.farthestEstimatedSatietyRequired = delta + 1;  // fresh satietyDrainAccum_ == 0
    }

    // 清空其它资源，仅在该格放 1 棵 Natural Tree。
    if (bestTile.x >= 0) {
        std::vector<std::uint64_t> ids;
        ids.reserve(game.resources.count());
        for (const tk::Resource& resource : game.resources.all()) ids.push_back(resource.id);
        for (const std::uint64_t id : ids) game.resources.removeById(id);
        r.treePlaced = game.resources.add(tk::ResourceType::Tree, bestTile);
    }

    // 给 woodPressure = 100（Harvest）：一次 requestWoodBatch，库存 0、一批 5 -> 缺口 5/5 = 100%。
    game.kingdom.requestWoodBatch(game.wood, cfg.kingdom);
    r.pressureAtStart = game.kingdom.demand().woodPressure;

    const tk::Resident& woodcutter = game.residents[0];
    r.minSatietyObserved = woodcutter.satiety();
    r.minHpObserved = woodcutter.hp();
    int prevHp = woodcutter.hp();
    r.conditionAtReturn = conditionShort(woodcutter.condition());

    for (int t = 1; t <= 1000; ++t) {
        r.ticksRun = t;
        tickWorld(game, tk::InputState{}, cfg);
        const tk::Resident& resident = game.residents[0];
        const int hpNow = resident.hp();
        if (resident.satiety() < r.minSatietyObserved) r.minSatietyObserved = resident.satiety();
        if (hpNow < r.minHpObserved) r.minHpObserved = hpNow;
        const bool hpDropped = hpNow < prevHp;
        if (resident.isStarving() || resident.satiety() <= 0 || hpDropped) r.enteredStarving = true;
        prevHp = hpNow;
        if (game.woodDeliveredTotal > 0) {
            r.completedRoundTrip = true;
            r.tripTicksActual = t;
            r.endSatiety = resident.satiety();
            r.hpAtReturn = resident.hp();
            r.conditionAtReturn = conditionShort(resident.condition());
            break;
        }
    }
    if (!r.completedRoundTrip) {
        const tk::Resident& resident = game.residents[0];
        r.endSatiety = resident.satiety();
        r.hpAtReturn = resident.hp();
        r.conditionAtReturn = conditionShort(resident.condition());
    }
    r.deliveredWood = game.woodDeliveredTotal;
    r.finalWoodStock = game.wood;
    return r;
}

Json scenarioCSeedJson(const ScenarioCResult& r) {
    Json o = Json::object();
    o.set("seed", static_cast<long long>(r.seed));
    o.set("mapWidth", r.mapWidth);
    o.set("mapHeight", r.mapHeight);
    o.set("mapBoundaryRadius", r.mapBoundaryRadius);
    o.set("tankRadius", r.tankRadius);
    o.set("targetRadius", r.targetRadius);
    o.set("tankCoversBoundary", r.tankCoversBoundary);
    o.set("boundarySatietyRequired", r.boundarySatietyRequired);
    o.set("boundaryFloorTiles", r.boundaryFloorTiles);
    o.set("boundaryReachableTiles", r.boundaryReachableTiles);
    o.set("farthestTile", Json::object().set("x", r.farthestTileX).set("y", r.farthestTileY));
    o.set("farthestEstimatedTripTicks", r.farthestEstimatedTripTicks);
    o.set("farthestEstimatedSatietyRequired", r.farthestEstimatedSatietyRequired);
    o.set("spawnTile", Json::object().set("x", r.spawnX).set("y", r.spawnY));
    o.set("pressureAtStart", r.pressureAtStart);
    o.set("treePlaced", r.treePlaced);
    o.set("completedRoundTrip", r.completedRoundTrip);
    o.set("tripTicksActual", r.tripTicksActual);
    o.set("endSatiety", r.endSatiety);
    o.set("enteredStarving", r.enteredStarving);
    o.set("hpAtReturn", r.hpAtReturn);
    o.set("conditionAtReturn", r.conditionAtReturn);
    o.set("minSatietyObserved", r.minSatietyObserved);
    o.set("minHpObserved", r.minHpObserved);
    o.set("ticksRun", r.ticksRun);
    o.set("deliveredWood", r.deliveredWood);
    o.set("finalWoodStock", r.finalWoodStock);
    o.set("pass", scenarioCSeedPass(r));
    return o;
}

// ===========================================================================
// 六、场景 D：选项 B 纯边界饱食奖励自治压测（零手动输入）
// ===========================================================================
struct ScenarioDResult {
    unsigned seed = 0;
    double finalRewardScore = 0.0;
    double meanRewardScoreSteady = 0.0;
    int autoFarmsPlanned = 0;
    int farmsCompleted = 0;
    bool hitMaxFarmsCap = false;
    int finalResidents = 0;
    int recruitedHunters = 0;
    int recruitedFarmers = 0;
    int recruitedBuilders = 0;
    bool hitMaxResidentsCap = false;
    double overallIdleRatio = 0.0;
    double nonFoodWorkerIdleRatio = 0.0;
    double meanSatietySteady = 0.0;
    double p10SatietySteady = 0.0;
    int minSatietyAll = 0;
    long long starvingResidentTicks = 0;
    long long weakenedResidentTicks = 0;
    int finalWood = 0;
    int finalMeat = 0;
    int finalWheat = 0;
    long long meatDeliveredTotal = 0;
    long long wheatDeliveredTotal = 0;
    std::string finalFingerprint;
    // extras (context only)
    int finalIron = 0;
    int finalPlannedFarms = 0;
    int finalUnderConstructionFarms = 0;
    int finalCompletedFarms = 0;
    int maxFarmsObserved = 0;
    int maxResidentsObserved = 0;
    long long totalResidentTicksSteady = 0;
    long long totalNonFoodWorkerTicksSteady = 0;
    long long overallIdleTicksSteady = 0;
    long long nonFoodWorkerIdleTicksSteady = 0;
    long long totalResidentTicksAll = 0;
    long long overallIdleTicksAll = 0;
    double overallIdleRatioAll = 0.0;
    long long economyDecisionCount = 0;
    long long economyPlanCount = 0;
    long long economyRecruitCount = 0;
    long long farmsStartedTotal = 0;
    long long recruitedMeatSpentTotal = 0;
    long long recruitedWheatSpentTotal = 0;
    long long woodDeliveredTotal = 0;
    long long woodSpentTotal = 0;
    int steadyRewardSamples = 0;
};

double currentKingdomReward(const Game& game, const tk::GameConfig& cfg) {
    const tk::BoundaryReachMetrics boundary = game.kingdom.computeBoundaryMetrics(
        game.map.width(), game.map.height(), cfg.resident, cfg.kingdom);
    const tk::KingdomEconomySnapshot snap = buildEconomySnapshot(game, cfg);
    return game.kingdom.computeKingdomReward(snap, boundary, cfg.resident);
}

int totalFarmsInField(const tk::BuildingField& buildings) {
    return buildings.plannedCount(tk::BuildingType::Farm) +
           buildings.underConstructionCount(tk::BuildingType::Farm) +
           buildings.completedCount(tk::BuildingType::Farm);
}

ScenarioDResult runScenarioDSeed(unsigned seed, const tk::GameConfig& defaults) {
    tk::GameConfig cfg = defaults;
    cfg.kingdom.autonomousEconomy = true;
    cfg.kingdom.builderCount = 1;
    cfg.kingdom.farmerCount = 0;

    Game game = startNewGame(makeOptions(cfg), seed);

    ScenarioDResult r;
    r.seed = seed;
    r.minSatietyAll = cfg.resident.maxSatiety;
    double steadyRewardSum = 0.0;
    int steadyRewardSamples = 0;
    double steadySatietySum = 0.0;
    long long totalSteady = 0;
    long long idleSteady = 0;
    long long nonFoodSteady = 0;
    long long nonFoodIdleSteady = 0;
    long long totalAll = 0;
    long long idleAll = 0;
    long long starvingTicks = 0;
    long long weakenedTicks = 0;
    int maxFarms = 0;
    int maxResidents = 0;
    std::vector<double> steadySatiety;
    steadySatiety.reserve(static_cast<std::size_t>(cfg.kingdom.maxResidentsCap) * 4001u);

    for (int tick = 1; tick <= 5000; ++tick) {
        tickWorld(game, tk::InputState{}, cfg);  // 全程零手动按键
        const bool steady = tick >= 1000;
        for (const tk::Resident& resident : game.residents) {
            const bool idle = resident.state() == tk::ResidentState::Idle;
            ++totalAll;
            if (idle) ++idleAll;
            if (resident.role() == tk::ResidentRole::Woodcutter ||
                resident.role() == tk::ResidentRole::Miner) {
                if (steady) {
                    ++nonFoodSteady;
                    if (idle) ++nonFoodIdleSteady;
                }
            }
            if (resident.condition() == tk::ResidentCondition::Starving) {
                ++starvingTicks;
            } else if (resident.condition() == tk::ResidentCondition::Weakened) {
                ++weakenedTicks;
            }
            const int satiety = resident.satiety();
            if (satiety < r.minSatietyAll) r.minSatietyAll = satiety;
            if (steady) {
                ++totalSteady;
                if (idle) ++idleSteady;
                steadySatietySum += static_cast<double>(satiety);
                steadySatiety.push_back(static_cast<double>(satiety));
            }
        }
        const int farmsNow = totalFarmsInField(game.buildings);
        if (farmsNow > maxFarms) maxFarms = farmsNow;
        const int residentsNow = static_cast<int>(game.residents.size());
        if (residentsNow > maxResidents) maxResidents = residentsNow;
        if (steady) {
            steadyRewardSum += currentKingdomReward(game, cfg);
            ++steadyRewardSamples;
        }
    }

    r.finalRewardScore = currentKingdomReward(game, cfg);
    r.steadyRewardSamples = steadyRewardSamples;
    r.meanRewardScoreSteady =
        steadyRewardSamples > 0 ? steadyRewardSum / static_cast<double>(steadyRewardSamples) : 0.0;
    r.autoFarmsPlanned = game.totalFarmsAutoPlanned;
    r.farmsCompleted = game.farmsCompletedTotal;
    r.hitMaxFarmsCap = maxFarms >= cfg.kingdom.maxFarmsCap;
    r.finalResidents = static_cast<int>(game.residents.size());
    r.recruitedHunters = 0;
    r.recruitedFarmers = game.totalPopulationGrown;
    r.recruitedBuilders = game.totalRoleReassignments;
    r.hitMaxResidentsCap = maxResidents >= cfg.kingdom.maxResidentsCap;
    r.overallIdleRatio = totalSteady > 0
                             ? static_cast<double>(idleSteady) / static_cast<double>(totalSteady)
                             : 0.0;
    r.nonFoodWorkerIdleRatio =
        nonFoodSteady > 0
            ? static_cast<double>(nonFoodIdleSteady) / static_cast<double>(nonFoodSteady)
            : 0.0;
    r.meanSatietySteady = totalSteady > 0
                              ? steadySatietySum / static_cast<double>(totalSteady)
                              : 0.0;
    r.p10SatietySteady = percentile(steadySatiety, 0.10);
    r.starvingResidentTicks = starvingTicks;
    r.weakenedResidentTicks = weakenedTicks;
    r.finalWood = game.wood;
    r.finalMeat = game.meat;
    r.finalWheat = game.wheat;
    r.finalIron = game.iron;
    r.meatDeliveredTotal = game.meatDeliveredTotal;
    r.wheatDeliveredTotal = game.wheatDeliveredTotal;
    r.finalFingerprint = fingerprintHex(game);
    r.finalPlannedFarms = game.buildings.plannedCount(tk::BuildingType::Farm);
    r.finalUnderConstructionFarms = game.buildings.underConstructionCount(tk::BuildingType::Farm);
    r.finalCompletedFarms = game.buildings.completedCount(tk::BuildingType::Farm);
    r.maxFarmsObserved = maxFarms;
    r.maxResidentsObserved = maxResidents;
    r.totalResidentTicksSteady = totalSteady;
    r.totalNonFoodWorkerTicksSteady = nonFoodSteady;
    r.overallIdleTicksSteady = idleSteady;
    r.nonFoodWorkerIdleTicksSteady = nonFoodIdleSteady;
    r.totalResidentTicksAll = totalAll;
    r.overallIdleTicksAll = idleAll;
    r.overallIdleRatioAll =
        totalAll > 0 ? static_cast<double>(idleAll) / static_cast<double>(totalAll) : 0.0;
    r.economyDecisionCount = game.kingdom.economyDecisionCount();
    r.economyPlanCount = game.kingdom.economyPlanCount();
    r.economyRecruitCount = game.kingdom.economyReassignCount();
    r.farmsStartedTotal = game.farmsStartedTotal;
    r.recruitedMeatSpentTotal = 0;
    r.recruitedWheatSpentTotal = 0;
    r.woodDeliveredTotal = game.woodDeliveredTotal;
    r.woodSpentTotal = game.woodSpentTotal;
    return r;
}

Json scenarioDSeedJson(const ScenarioDResult& r, const std::string* repeatFingerprint) {
    Json o = Json::object();
    o.set("seed", static_cast<long long>(r.seed));
    o.set("finalRewardScore", r.finalRewardScore);
    o.set("meanRewardScoreSteady", r.meanRewardScoreSteady);
    o.set("autoFarmsPlanned", r.autoFarmsPlanned);
    o.set("farmsCompleted", r.farmsCompleted);
    o.set("hitMaxFarmsCap", r.hitMaxFarmsCap);
    o.set("finalResidents", r.finalResidents);
    o.set("recruitedHunters", r.recruitedHunters);
    o.set("recruitedFarmers", r.recruitedFarmers);
    o.set("recruitedBuilders", r.recruitedBuilders);
    o.set("hitMaxResidentsCap", r.hitMaxResidentsCap);
    o.set("overallIdleRatio", r.overallIdleRatio);
    o.set("nonFoodWorkerIdleRatio", r.nonFoodWorkerIdleRatio);
    o.set("meanSatietySteady", r.meanSatietySteady);
    o.set("p10SatietySteady", r.p10SatietySteady);
    o.set("minSatietyAll", r.minSatietyAll);
    o.set("starvingResidentTicks", r.starvingResidentTicks);
    o.set("weakenedResidentTicks", r.weakenedResidentTicks);
    o.set("finalWood", r.finalWood);
    o.set("finalMeat", r.finalMeat);
    o.set("finalWheat", r.finalWheat);
    o.set("meatDeliveredTotal", r.meatDeliveredTotal);
    o.set("wheatDeliveredTotal", r.wheatDeliveredTotal);
    o.set("finalFingerprint", r.finalFingerprint);
    if (repeatFingerprint != nullptr) {
        o.set("repeatFinalFingerprint", *repeatFingerprint);
        o.set("determinismPass", r.finalFingerprint == *repeatFingerprint);
    }
    // extras (context only)
    o.set("finalIron", r.finalIron);
    o.set("finalPlannedFarms", r.finalPlannedFarms);
    o.set("finalUnderConstructionFarms", r.finalUnderConstructionFarms);
    o.set("finalCompletedFarms", r.finalCompletedFarms);
    o.set("maxFarmsObserved", r.maxFarmsObserved);
    o.set("maxResidentsObserved", r.maxResidentsObserved);
    o.set("totalResidentTicksSteady", r.totalResidentTicksSteady);
    o.set("totalNonFoodWorkerTicksSteady", r.totalNonFoodWorkerTicksSteady);
    o.set("overallIdleTicksSteady", r.overallIdleTicksSteady);
    o.set("nonFoodWorkerIdleTicksSteady", r.nonFoodWorkerIdleTicksSteady);
    o.set("overallIdleRatioAll", r.overallIdleRatioAll);
    o.set("economyDecisionCount", r.economyDecisionCount);
    o.set("economyPlanCount", r.economyPlanCount);
    o.set("economyRecruitCount", r.economyRecruitCount);
    o.set("farmsStartedTotal", r.farmsStartedTotal);
    o.set("recruitedMeatSpentTotal", r.recruitedMeatSpentTotal);
    o.set("recruitedWheatSpentTotal", r.recruitedWheatSpentTotal);
    o.set("woodDeliveredTotal", r.woodDeliveredTotal);
    o.set("woodSpentTotal", r.woodSpentTotal);
    return o;
}

// ===========================================================================
// 七、CLI 与四赛道总编排
// ===========================================================================
void printUsage(const char* program) {
    std::cout << "sim_bench - headless multi-scenario balance benchmark (Round 4/5 baseline)\n"
                 "Usage:\n  "
              << program
              << " [--out <jsonPath>]\n\n"
                 "  --out <jsonPath>  write UTF-8 JSON baseline to file and print a concise summary table to stdout\n"
                 "                    (without --out the JSON is written to stdout)\n"
                 "  -h, --help        show this help\n\n"
                 "Fixed seeds: 7, 13, 42, 101, 2026. Scenarios: A single-hunter feeding 3 woodcutters; "
                 "B single completed 3x3 farm + 1 farmer feeding 6 woodcutters; C real-terrain 50x50 boundary "
                 "round-trip physics; D option-B pure boundary-satiety reward autonomous economy (zero manual keys).\n"
                 "Exit code 0 = all scenarios ran and JSON was emitted; balance gate results are reported in JSON "
                 "without failing the process (baseline measurement round). Nonzero only on CLI/IO/determinism failure.\n";
}

// 每条赛道内部各种子（含 D 的 seed 7 复跑）彼此完全独立：各自 new 一个 Game、各自 Rng。
// 用 std::thread 并行跑不同种子，只共享只读 defaults 与纯函数代码；结果按任务下标落位，
// 因此 JSON 的顺序与单线程逐位一致（同种子同状态指纹）。墙钟耗时约等于最慢单种子。
template <typename Result, typename Runner>
std::vector<Result> runInParallel(const std::vector<unsigned>& taskSeeds, Runner runner) {
    std::vector<Result> results(taskSeeds.size());
    std::vector<std::thread> workers;
    workers.reserve(taskSeeds.size());
    for (std::size_t i = 0; i < taskSeeds.size(); ++i) {
        workers.emplace_back([&results, &taskSeeds, &runner, i]() {
            results[i] = runner(taskSeeds[i]);
        });
    }
    for (std::thread& worker : workers) worker.join();
    return results;
}

int runBench(int argc, char** argv) {
    std::string outPath;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--out") {
            if (i + 1 >= argc) {
                std::cerr << "sim_bench: --out requires a path\n";
                return 2;
            }
            outPath = argv[++i];
        } else if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        } else {
            std::cerr << "sim_bench: unknown argument: " << arg << "\n";
            printUsage(argv[0]);
            return 2;
        }
    }

    const tk::GameConfig defaults;  // include/config.h defaults; never modified
    const std::array<unsigned, 5> seeds = {7u, 13u, 42u, 101u, 2026u};
    const auto benchStart = std::chrono::steady_clock::now();

    const std::vector<unsigned> seedList(seeds.begin(), seeds.end());

    // ---- Scenario A（5 seeds 并行；各 Game 完全独立）----
    std::cerr << "[sim_bench] scenario A: 1 hunter feeding 3 woodcutters, 5 seeds x 4000 ticks (parallel seeds)...\n";
    const auto tA0 = std::chrono::steady_clock::now();
    std::vector<ScenarioAResult> aResults = runInParallel<ScenarioAResult>(
        seedList, [&defaults](unsigned seed) { return runScenarioASeed(seed, defaults); });
    const double aMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tA0).count();

    // ---- Scenario B ----
    std::cerr << "[sim_bench] scenario B: 1 completed 3x3 farm + farmer feeding 6 woodcutters, 5 seeds x 4000 ticks (parallel seeds)...\n";
    const auto tB0 = std::chrono::steady_clock::now();
    std::vector<ScenarioBResult> bResults = runInParallel<ScenarioBResult>(
        seedList, [&defaults](unsigned seed) { return runScenarioBSeed(seed, defaults); });
    const double bMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tB0).count();

    // ---- Scenario C ----
    std::cerr << "[sim_bench] scenario C: real-terrain boundary round-trip physics, 5 seeds (parallel seeds)...\n";
    const auto tC0 = std::chrono::steady_clock::now();
    std::vector<ScenarioCResult> cResults = runInParallel<ScenarioCResult>(
        seedList, [&defaults](unsigned seed) { return runScenarioCSeed(seed, defaults); });
    const double cMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tC0).count();

    // ---- Scenario D（5 seeds + seed 7 独立复跑 = 6 个任务并行）----
    std::cerr << "[sim_bench] scenario D: autonomous economy, 5 seeds x 5000 ticks (+ seed 7 determinism replay) (parallel seeds)...\n";
    const auto tD0 = std::chrono::steady_clock::now();
    const std::vector<unsigned> dTaskSeeds = {7u, 13u, 42u, 101u, 2026u, 7u};
    std::vector<ScenarioDResult> dAll = runInParallel<ScenarioDResult>(
        dTaskSeeds, [&defaults](unsigned seed) { return runScenarioDSeed(seed, defaults); });
    std::vector<ScenarioDResult> dResults(dAll.begin(), dAll.begin() + static_cast<std::ptrdiff_t>(seeds.size()));
    const ScenarioDResult& dReplay = dAll[seeds.size()];
    const bool determinismPass = dResults[0].finalFingerprint == dReplay.finalFingerprint;
    const double dMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tD0).count();
    const double totalMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - benchStart).count();
    std::cerr << "[sim_bench] done in " << std::fixed << std::setprecision(0) << totalMs << " ms (wall; seeds run concurrently)\n";

    // ---- Aggregate vectors ----
    std::vector<double> aMeanSat, aP10Sat, aMinSat, aStarving, aHpLoss, aWorkRatio, aHunterWeak, aMeatDelivered, aMeatEaten, aFinalMeat;
    for (const ScenarioAResult& r : aResults) {
        aMeanSat.push_back(r.workerMeanSatiety);
        aP10Sat.push_back(r.workerP10Satiety);
        aMinSat.push_back(static_cast<double>(r.workerMinSatiety));
        aStarving.push_back(static_cast<double>(r.workerStarvingTicks));
        aHpLoss.push_back(static_cast<double>(r.workerHpLossTotal));
        aWorkRatio.push_back(r.workerWorkRatio);
        aHunterWeak.push_back(static_cast<double>(r.hunterWeakenedTicks));
        aMeatDelivered.push_back(static_cast<double>(r.meatDeliveredTotal));
        aMeatEaten.push_back(static_cast<double>(r.meatEatenTotal));
        aFinalMeat.push_back(static_cast<double>(r.finalMeatStock));
    }
    std::vector<double> bMeanSat, bP10Sat, bMinSat, bWorkerStarving, bFarmerStarving, bHpLoss, bWorkRatio, bSowed, bHarvested, bWheatDelivered, bWheatEaten, bFinalWheat;
    for (const ScenarioBResult& r : bResults) {
        bMeanSat.push_back(r.workerMeanSatiety);
        bP10Sat.push_back(r.workerP10Satiety);
        bMinSat.push_back(static_cast<double>(r.workerMinSatiety));
        bWorkerStarving.push_back(static_cast<double>(r.workerStarvingTicks));
        bFarmerStarving.push_back(static_cast<double>(r.farmerStarvingTicks));
        bHpLoss.push_back(static_cast<double>(r.workerHpLossTotal));
        bWorkRatio.push_back(r.workerWorkRatio);
        bSowed.push_back(static_cast<double>(r.cropsSowedTotal));
        bHarvested.push_back(static_cast<double>(r.cropsHarvestedTotal));
        bWheatDelivered.push_back(static_cast<double>(r.wheatDeliveredTotal));
        bWheatEaten.push_back(static_cast<double>(r.wheatEatenTotal));
        bFinalWheat.push_back(static_cast<double>(r.finalWheatStock));
    }
    std::vector<double> cMapR, cTankR, cTargetR, cBoundarySat, cFloorTiles, cReachableTiles, cEstTrip, cActualTrip, cEndSat, cMinSatObs;
    int cTankCoversCount = 0;
    int cCompletedCount = 0;
    int cEnteredStarvingCount = 0;
    int cPassCount = 0;
    for (const ScenarioCResult& r : cResults) {
        cMapR.push_back(static_cast<double>(r.mapBoundaryRadius));
        cTankR.push_back(static_cast<double>(r.tankRadius));
        cTargetR.push_back(static_cast<double>(r.targetRadius));
        cBoundarySat.push_back(static_cast<double>(r.boundarySatietyRequired));
        cFloorTiles.push_back(static_cast<double>(r.boundaryFloorTiles));
        cReachableTiles.push_back(static_cast<double>(r.boundaryReachableTiles));
        cEstTrip.push_back(static_cast<double>(r.farthestEstimatedTripTicks));
        cActualTrip.push_back(static_cast<double>(r.tripTicksActual));
        cEndSat.push_back(static_cast<double>(r.endSatiety));
        cMinSatObs.push_back(static_cast<double>(r.minSatietyObserved));
        if (r.tankCoversBoundary) ++cTankCoversCount;
        if (r.completedRoundTrip) ++cCompletedCount;
        if (r.enteredStarving) ++cEnteredStarvingCount;
        if (scenarioCSeedPass(r)) ++cPassCount;
    }
    std::vector<double> dFinalReward, dMeanReward, dAutoFarms, dFarmsCompleted, dFinalResidents, dRecHunters, dRecFarmers, dRecBuilders;
    std::vector<double> dOverallIdle, dNonFoodIdle, dMeanSatSteady, dP10SatSteady, dMinSatAll, dStarvingTicks, dWeakenedTicks;
    std::vector<double> dFinalWood, dFinalMeat, dFinalWheat, dMeatDelivered, dWheatDelivered;
    std::vector<double> dFarmsStarted;
    int dHitMaxFarmsCount = 0;
    int dHitMaxResidentsCount = 0;
    for (const ScenarioDResult& r : dResults) {
        dFinalReward.push_back(r.finalRewardScore);
        dMeanReward.push_back(r.meanRewardScoreSteady);
        dAutoFarms.push_back(static_cast<double>(r.autoFarmsPlanned));
        dFarmsCompleted.push_back(static_cast<double>(r.farmsCompleted));
        dFinalResidents.push_back(static_cast<double>(r.finalResidents));
        dRecHunters.push_back(static_cast<double>(r.recruitedHunters));
        dRecFarmers.push_back(static_cast<double>(r.recruitedFarmers));
        dRecBuilders.push_back(static_cast<double>(r.recruitedBuilders));
        dOverallIdle.push_back(r.overallIdleRatio);
        dNonFoodIdle.push_back(r.nonFoodWorkerIdleRatio);
        dMeanSatSteady.push_back(r.meanSatietySteady);
        dP10SatSteady.push_back(r.p10SatietySteady);
        dMinSatAll.push_back(static_cast<double>(r.minSatietyAll));
        dStarvingTicks.push_back(static_cast<double>(r.starvingResidentTicks));
        dWeakenedTicks.push_back(static_cast<double>(r.weakenedResidentTicks));
        dFinalWood.push_back(static_cast<double>(r.finalWood));
        dFinalMeat.push_back(static_cast<double>(r.finalMeat));
        dFinalWheat.push_back(static_cast<double>(r.finalWheat));
        dMeatDelivered.push_back(static_cast<double>(r.meatDeliveredTotal));
        dWheatDelivered.push_back(static_cast<double>(r.wheatDeliveredTotal));
        dFarmsStarted.push_back(static_cast<double>(r.farmsStartedTotal));
        if (r.hitMaxFarmsCap) ++dHitMaxFarmsCount;
        if (r.hitMaxResidentsCap) ++dHitMaxResidentsCount;
    }

    // ---- Gate evaluation ----
    bool aAllSeedsPass = true;
    for (const ScenarioAResult& r : aResults) aAllSeedsPass = aAllSeedsPass && scenarioASeedPass(r);
    const double aMeanSatMean = meanOrZero(aMeanSat);
    const double aP10Mean = meanOrZero(aP10Sat);
    const double aStarvingMean = meanOrZero(aStarving);
    const double aHpLossMean = meanOrZero(aHpLoss);
    const double aWorkRatioMean = meanOrZero(aWorkRatio);
    const bool aAggregatePass = aMeanSatMean >= 50.0 && aP10Mean >= 35.0 && aStarvingMean == 0.0 &&
                                aHpLossMean == 0.0 && aWorkRatioMean >= 0.30;
    const bool scenarioAPass = aAllSeedsPass && aAggregatePass;

    bool bAllSeedsPass = true;
    for (const ScenarioBResult& r : bResults) bAllSeedsPass = bAllSeedsPass && scenarioBSeedPass(r);
    const double bMeanSatMean = meanOrZero(bMeanSat);
    const double bP10Mean = meanOrZero(bP10Sat);
    const double bWorkerStarvingMean = meanOrZero(bWorkerStarving);
    const double bFarmerStarvingMean = meanOrZero(bFarmerStarving);
    const double bHpLossMean = meanOrZero(bHpLoss);
    const double bWorkRatioMean = meanOrZero(bWorkRatio);
    const bool bAggregatePass = bMeanSatMean >= 60.0 && bP10Mean >= 45.0 &&
                                bWorkerStarvingMean == 0.0 && bFarmerStarvingMean == 0.0 &&
                                bHpLossMean == 0.0 && bWorkRatioMean >= 0.35;
    const bool scenarioBPass = bAllSeedsPass && bAggregatePass;

    const bool scenarioCPass = cPassCount == static_cast<int>(cResults.size());
    const bool scenarioDDeterminismPass = determinismPass;
    const bool allBalanceGatesPass = scenarioAPass && scenarioBPass && scenarioCPass && scenarioDDeterminismPass;

    // ---- Build JSON ----
    Json root = Json::object();
    root.set("round", 7);
    root.set("experimentId", "tank-kingdom-food-autoloop");
    root.set("tool", "sim_bench");
    root.set("toolSource", "tools/sim_bench.cpp");
    root.set("seeds", Json::array().push(7).push(13).push(42).push(101).push(2026));
    root.set("configSnapshot", makeConfigSnapshot(defaults));
    root.set("methodology", makeMethodology());

    // Scenario A JSON
    {
        Json o = Json::object();
        o.set("name", "A: single hunter feeding 3 working woodcutters");
        o.set("ticks", 4000);
        o.set("steadyWindow", Json::array().push(1000).push(4000));
        Json overrides = Json::object();
        overrides.set("kingdom.woodcutterCount", 3);
        overrides.set("kingdom.hunterCount", 1);
        overrides.set("kingdom.minerCount", 0);
        overrides.set("kingdom.builderCount", 0);
        overrides.set("kingdom.farmerCount", 0);
        overrides.set("kingdom.autonomousEconomy", false);
        overrides.set("resource.species.Tree.initialCount", 40);
        overrides.set("resource.species.Tree.naturalCap", 40);
        overrides.set("resource.species.Tree.respawnIntervalTicks", 10);
        overrides.set("resource.species.Tree.minSpacing", 2);
        o.set("configOverrides", overrides);
        o.set("workload", "At stage 1 of every tick: if kingdom.demand().woodPressure < 50 then requestWoodBatch (demandWood=true). Animal species and all food/hunter/satiety parameters keep default config.h values.");
        Json perSeed = Json::array();
        for (const ScenarioAResult& r : aResults) perSeed.push(scenarioASeedJson(r));
        o.set("perSeed", perSeed);
        Json agg = Json::object();
        agg.set("workerMeanSatiety", describe(aMeanSat));
        agg.set("workerP10Satiety", describe(aP10Sat));
        agg.set("workerMinSatiety", describe(aMinSat));
        agg.set("workerStarvingTicks", describe(aStarving));
        agg.set("workerHpLossTotal", describe(aHpLoss));
        agg.set("workerWorkRatio", describe(aWorkRatio));
        agg.set("hunterWeakenedTicks", describe(aHunterWeak));
        agg.set("meatDeliveredTotal", describe(aMeatDelivered));
        agg.set("meatEatenTotal", describe(aMeatEaten));
        agg.set("finalMeatStock", describe(aFinalMeat));
        o.set("aggregate", agg);
        Json gate = Json::object();
        gate.set("perSeedAllPass", aAllSeedsPass);
        gate.set("aggregateMeanPass", aAggregatePass);
        gate.set("thresholds", Json::object()
                                   .set("workerMeanSatietyMin", 50.0)
                                   .set("workerP10SatietyMin", 35.0)
                                   .set("workerStarvingTicksMax", 0)
                                   .set("workerHpLossTotalMax", 0)
                                   .set("workerWorkRatioMin", 0.30));
        gate.set("aggregateValues", Json::object()
                                        .set("workerMeanSatietyMean", aMeanSatMean)
                                        .set("workerP10SatietyMean", aP10Mean)
                                        .set("workerStarvingTicksMean", aStarvingMean)
                                        .set("workerHpLossTotalMean", aHpLossMean)
                                        .set("workerWorkRatioMean", aWorkRatioMean));
        o.set("gate", gate);
        o.set("pass", scenarioAPass);
        root.set("scenarioA", o);
    }

    // Scenario B JSON
    {
        Json o = Json::object();
        o.set("name", "B: single completed 3x3 farm + 1 farmer feeding 6 working woodcutters");
        o.set("ticks", 4000);
        o.set("steadyWindow", Json::array().push(1000).push(4000));
        Json overrides = Json::object();
        overrides.set("kingdom.woodcutterCount", 6);
        overrides.set("kingdom.hunterCount", 0);
        overrides.set("kingdom.minerCount", 0);
        overrides.set("kingdom.builderCount", 0);
        overrides.set("kingdom.farmerCount", 1);
        overrides.set("kingdom.autonomousEconomy", false);
        overrides.set("resource.species.Tree.initialCount", 50);
        overrides.set("resource.species.Tree.naturalCap", 50);
        overrides.set("resource.species.Tree.respawnIntervalTicks", 8);
        overrides.set("resource.species.Tree.minSpacing", 2);
        o.set("configOverrides", overrides);
        o.set("openingStock", Json::object().set("wood", 0).set("meat", 0).set("iron", 0).set("wheat", 0));
        o.set("workload", "At stage 1 of every tick: if kingdom.demand().woodPressure < 50 then requestWoodBatch (demandWood=true). One 3x3 Farm placed at findSiteNearBase(map, base, farmWidth, farmHeight) and driven to Completed before tick 1; all farm/wheat/farmer/satiety parameters keep default config.h values.");
        Json placements = Json::array();
        for (const ScenarioBResult& r : bResults) {
            Json f = Json::object();
            f.set("seed", static_cast<long long>(r.seed));
            f.set("placed", r.farmPlaced);
            f.set("originX", r.farmOriginX);
            f.set("originY", r.farmOriginY);
            f.set("statusAtStart", r.farmStatusAtStart);
            f.set("emptyCropTilesAtStart", r.farmEmptyTilesAtStart);
            f.set("completedFarmsFinal", r.completedFarmsFinal);
            placements.push(f);
        }
        o.set("farmPlacements", placements);
        Json perSeed = Json::array();
        for (const ScenarioBResult& r : bResults) perSeed.push(scenarioBSeedJson(r));
        o.set("perSeed", perSeed);
        Json agg = Json::object();
        agg.set("workerMeanSatiety", describe(bMeanSat));
        agg.set("workerP10Satiety", describe(bP10Sat));
        agg.set("workerMinSatiety", describe(bMinSat));
        agg.set("workerStarvingTicks", describe(bWorkerStarving));
        agg.set("farmerStarvingTicks", describe(bFarmerStarving));
        agg.set("workerHpLossTotal", describe(bHpLoss));
        agg.set("workerWorkRatio", describe(bWorkRatio));
        agg.set("cropsSowedTotal", describe(bSowed));
        agg.set("cropsHarvestedTotal", describe(bHarvested));
        agg.set("wheatDeliveredTotal", describe(bWheatDelivered));
        agg.set("wheatEatenTotal", describe(bWheatEaten));
        agg.set("finalWheatStock", describe(bFinalWheat));
        o.set("aggregate", agg);
        Json gate = Json::object();
        gate.set("perSeedAllPass", bAllSeedsPass);
        gate.set("aggregateMeanPass", bAggregatePass);
        gate.set("thresholds", Json::object()
                                   .set("workerMeanSatietyMin", 60.0)
                                   .set("workerP10SatietyMin", 45.0)
                                   .set("workerStarvingTicksMax", 0)
                                   .set("farmerStarvingTicksMax", 0)
                                   .set("workerHpLossTotalMax", 0)
                                   .set("workerWorkRatioMin", 0.35));
        gate.set("aggregateValues", Json::object()
                                        .set("workerMeanSatietyMean", bMeanSatMean)
                                        .set("workerP10SatietyMean", bP10Mean)
                                        .set("workerStarvingTicksMean", bWorkerStarvingMean)
                                        .set("farmerStarvingTicksMean", bFarmerStarvingMean)
                                        .set("workerHpLossTotalMean", bHpLossMean)
                                        .set("workerWorkRatioMean", bWorkRatioMean));
        o.set("gate", gate);
        o.set("pass", scenarioBPass);
        root.set("scenarioB", o);
    }

    // Scenario C JSON
    {
        Json o = Json::object();
        o.set("name", "C: real-terrain 50x50 inner-boundary round-trip physics");
        o.set("maxTicksPerSeed", 1000);
        Json overrides = Json::object();
        overrides.set("kingdom.woodcutterCount", 1);
        overrides.set("kingdom.hunterCount", 0);
        overrides.set("kingdom.minerCount", 0);
        overrides.set("kingdom.builderCount", 0);
        overrides.set("kingdom.farmerCount", 0);
        overrides.set("kingdom.autonomousEconomy", false);
        o.set("configOverrides", overrides);
        o.set("runtimeSetup", "Every seed uses its real default-generated 50x50 mountain+river map. All world resources are cleared; exactly one Natural Tree is added at farthestTile; one fresh woodcutter with satiety=100/hp=100 is at its normal spawn tile; woodPressure set to 100 via requestWoodBatch. No other config values are overridden.");
        Json perSeed = Json::array();
        for (const ScenarioCResult& r : cResults) perSeed.push(scenarioCSeedJson(r));
        o.set("perSeed", perSeed);
        Json agg = Json::object();
        agg.set("mapBoundaryRadius", describe(cMapR));
        agg.set("tankRadius", describe(cTankR));
        agg.set("targetRadius", describe(cTargetR));
        agg.set("boundarySatietyRequired", describe(cBoundarySat));
        agg.set("boundaryFloorTiles", describe(cFloorTiles));
        agg.set("boundaryReachableTiles", describe(cReachableTiles));
        agg.set("farthestEstimatedTripTicks", describe(cEstTrip));
        agg.set("tripTicksActual", describe(cActualTrip));
        agg.set("endSatiety", describe(cEndSat));
        agg.set("minSatietyObserved", describe(cMinSatObs));
        agg.set("tankCoversBoundarySeeds", cTankCoversCount);
        agg.set("completedRoundTripSeeds", cCompletedCount);
        agg.set("enteredStarvingSeeds", cEnteredStarvingCount);
        o.set("aggregate", agg);
        Json gate = Json::object();
        gate.set("requiredSeeds", static_cast<int>(cResults.size()));
        gate.set("passingSeeds", cPassCount);
        gate.set("tankCoversBoundarySeeds", cTankCoversCount);
        gate.set("completedRoundTripSeeds", cCompletedCount);
        gate.set("enteredStarvingSeeds", cEnteredStarvingCount);
        gate.set("condition", "tankCoversBoundary == true && completedRoundTrip == true && endSatiety >= 1 && enteredStarving == false for every seed");
        o.set("gate", gate);
        o.set("pass", scenarioCPass);
        root.set("scenarioC", o);
    }

    // Scenario D JSON
    {
        Json o = Json::object();
        o.set("name", "D: option-B pure boundary-satiety reward autonomous economy (zero manual input)");
        o.set("ticks", 5000);
        o.set("steadyWindow", Json::array().push(1000).push(5000));
        Json overrides = Json::object();
        overrides.set("kingdom.autonomousEconomy", true);
        overrides.set("kingdom.builderCount", 1);
        overrides.set("kingdom.farmerCount", 0);
        o.set("configOverrides", overrides);
        o.set("manualInput", "None. Every tick receives a default-constructed zero InputState{} for all 5000 ticks.");
        Json perSeed = Json::array();
        for (std::size_t i = 0; i < dResults.size(); ++i) {
            const std::string* repeat = i == 0 ? &dReplay.finalFingerprint : nullptr;
            perSeed.push(scenarioDSeedJson(dResults[i], repeat));
        }
        o.set("perSeed", perSeed);
        Json agg = Json::object();
        agg.set("finalRewardScore", describe(dFinalReward));
        agg.set("meanRewardScoreSteady", describe(dMeanReward));
        agg.set("autoFarmsPlanned", describe(dAutoFarms));
        agg.set("farmsCompleted", describe(dFarmsCompleted));
        agg.set("finalResidents", describe(dFinalResidents));
        agg.set("recruitedHunters", describe(dRecHunters));
        agg.set("recruitedFarmers", describe(dRecFarmers));
        agg.set("recruitedBuilders", describe(dRecBuilders));
        agg.set("overallIdleRatio", describe(dOverallIdle));
        agg.set("nonFoodWorkerIdleRatio", describe(dNonFoodIdle));
        agg.set("meanSatietySteady", describe(dMeanSatSteady));
        agg.set("p10SatietySteady", describe(dP10SatSteady));
        agg.set("minSatietyAll", describe(dMinSatAll));
        agg.set("starvingResidentTicks", describe(dStarvingTicks));
        agg.set("weakenedResidentTicks", describe(dWeakenedTicks));
        agg.set("finalWood", describe(dFinalWood));
        agg.set("finalMeat", describe(dFinalMeat));
        agg.set("finalWheat", describe(dFinalWheat));
        agg.set("meatDeliveredTotal", describe(dMeatDelivered));
        agg.set("wheatDeliveredTotal", describe(dWheatDelivered));
        agg.set("hitMaxFarmsCapSeeds", dHitMaxFarmsCount);
        agg.set("hitMaxResidentsCapSeeds", dHitMaxResidentsCount);
        o.set("aggregate", agg);
        Json det = Json::object();
        det.set("seed", 7);
        det.set("firstRunFinalFingerprint", dResults[0].finalFingerprint);
        det.set("secondRunFinalFingerprint", dReplay.finalFingerprint);
        det.set("bitwiseIdentical", determinismPass);
        det.set("determinismPass", determinismPass);
        o.set("determinism", det);
        o.set("determinismPass", determinismPass);
        o.set("pass", determinismPass);
        root.set("scenarioD", o);
    }

    // Summary JSON
    {
        Json s = Json::object();
        s.set("scenarioAPass", scenarioAPass);
        s.set("scenarioBPass", scenarioBPass);
        s.set("scenarioCPass", scenarioCPass);
        s.set("scenarioDDeterminismPass", scenarioDDeterminismPass);
        s.set("scenarioD_determinismPass", scenarioDDeterminismPass);
        s.set("allBalanceGatesPass", allBalanceGatesPass);
        // Flat 5-seed aggregate scalars (means across seeds unless stated otherwise).
        s.set("scenarioA_meanSat", aMeanSatMean);
        s.set("scenarioA_p10Sat", aP10Mean);
        s.set("scenarioA_workerMinSatWorst", *std::min_element(aMinSat.begin(), aMinSat.end()));
        s.set("scenarioA_starvingTicks", aStarvingMean);
        s.set("scenarioA_starvingTicksTotal", sumOrZero(aStarving));
        s.set("scenarioA_hpLossTotal", aHpLossMean);
        s.set("scenarioA_hpLossTotalSum", sumOrZero(aHpLoss));
        s.set("scenarioA_workRatio", aWorkRatioMean);
        s.set("scenarioA_hunterWeakenedTicks", meanOrZero(aHunterWeak));
        s.set("scenarioA_meatDeliveredTotal", meanOrZero(aMeatDelivered));
        s.set("scenarioA_meatEatenTotal", meanOrZero(aMeatEaten));
        s.set("scenarioA_finalMeatStock", meanOrZero(aFinalMeat));
        s.set("scenarioA_pass", scenarioAPass);
        s.set("scenarioB_meanSat", bMeanSatMean);
        s.set("scenarioB_p10Sat", bP10Mean);
        s.set("scenarioB_workerMinSatWorst", *std::min_element(bMinSat.begin(), bMinSat.end()));
        s.set("scenarioB_starvingTicks", bWorkerStarvingMean);
        s.set("scenarioB_starvingTicksTotal", sumOrZero(bWorkerStarving));
        s.set("scenarioB_farmerStarvingTicks", bFarmerStarvingMean);
        s.set("scenarioB_farmerStarvingTicksTotal", sumOrZero(bFarmerStarving));
        s.set("scenarioB_hpLossTotal", bHpLossMean);
        s.set("scenarioB_hpLossTotalSum", sumOrZero(bHpLoss));
        s.set("scenarioB_workRatio", bWorkRatioMean);
        s.set("scenarioB_cropsSowedTotal", meanOrZero(bSowed));
        s.set("scenarioB_cropsHarvestedTotal", meanOrZero(bHarvested));
        s.set("scenarioB_wheatDeliveredTotal", meanOrZero(bWheatDelivered));
        s.set("scenarioB_wheatEatenTotal", meanOrZero(bWheatEaten));
        s.set("scenarioB_finalWheatStock", meanOrZero(bFinalWheat));
        s.set("scenarioB_pass", scenarioBPass);
        s.set("scenarioC_tankCoversBoundarySeeds", cTankCoversCount);
        s.set("scenarioC_completedRoundTripSeeds", cCompletedCount);
        s.set("scenarioC_enteredStarvingSeeds", cEnteredStarvingCount);
        s.set("scenarioC_passCount", cPassCount);
        s.set("scenarioC_tripTicksActualMean", meanOrZero(cActualTrip));
        s.set("scenarioC_tripTicksActualWorst", *std::max_element(cActualTrip.begin(), cActualTrip.end()));
        s.set("scenarioC_endSatietyMean", meanOrZero(cEndSat));
        s.set("scenarioC_endSatietyMin", *std::min_element(cEndSat.begin(), cEndSat.end()));
        s.set("scenarioC_pass", scenarioCPass);
        s.set("scenarioD_idleRatio", meanOrZero(dOverallIdle));
        s.set("scenarioD_nonFoodWorkerIdleRatio", meanOrZero(dNonFoodIdle));
        s.set("scenarioD_farmsCompleted", meanOrZero(dFarmsCompleted));
        s.set("scenarioD_farmsCompletedTotal", sumOrZero(dFarmsCompleted));
        s.set("scenarioD_autoFarmsPlanned", meanOrZero(dAutoFarms));
        s.set("scenarioD_farmsStartedTotal", meanOrZero(dFarmsStarted));
        s.set("scenarioD_recruitedHunters", meanOrZero(dRecHunters));
        s.set("scenarioD_recruitedHuntersTotal", sumOrZero(dRecHunters));
        s.set("scenarioD_recruitedFarmers", meanOrZero(dRecFarmers));
        s.set("scenarioD_recruitedFarmersTotal", sumOrZero(dRecFarmers));
        s.set("scenarioD_recruitedBuilders", meanOrZero(dRecBuilders));
        s.set("scenarioD_recruitedBuildersTotal", sumOrZero(dRecBuilders));
        s.set("scenarioD_finalResidents", meanOrZero(dFinalResidents));
        s.set("scenarioD_hitMaxFarmsCapSeeds", dHitMaxFarmsCount);
        s.set("scenarioD_hitMaxResidentsCapSeeds", dHitMaxResidentsCount);
        s.set("scenarioD_finalRewardScore", meanOrZero(dFinalReward));
        s.set("scenarioD_meanRewardScoreSteady", meanOrZero(dMeanReward));
        s.set("scenarioD_meanSatietySteady", meanOrZero(dMeanSatSteady));
        s.set("scenarioD_p10SatietySteady", meanOrZero(dP10SatSteady));
        s.set("scenarioD_minSatietyAllWorst", *std::min_element(dMinSatAll.begin(), dMinSatAll.end()));
        s.set("scenarioD_starvingResidentTicks", meanOrZero(dStarvingTicks));
        s.set("scenarioD_starvingResidentTicksTotal", sumOrZero(dStarvingTicks));
        s.set("scenarioD_weakenedResidentTicks", meanOrZero(dWeakenedTicks));
        s.set("scenarioD_weakenedResidentTicksTotal", sumOrZero(dWeakenedTicks));
        s.set("scenarioD_finalWood", meanOrZero(dFinalWood));
        s.set("scenarioD_finalMeat", meanOrZero(dFinalMeat));
        s.set("scenarioD_finalWheat", meanOrZero(dFinalWheat));
        s.set("scenarioD_meatDeliveredTotal", meanOrZero(dMeatDelivered));
        s.set("scenarioD_wheatDeliveredTotal", meanOrZero(dWheatDelivered));
        s.set("scenarioD_determinismPass", scenarioDDeterminismPass);
        root.set("summary", s);
    }

    const std::string jsonText = root.dump(2) + "\n";

    if (!outPath.empty()) {
        std::error_code ec;
        const std::filesystem::path p(outPath);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream file(outPath, std::ios::binary | std::ios::trunc);
        if (!file) {
            std::cerr << "sim_bench: cannot open output file: " << outPath << "\n";
            return 1;
        }
        file.write(jsonText.data(), static_cast<std::streamsize>(jsonText.size()));
        file.close();
        if (!file) {
            std::cerr << "sim_bench: failed writing output file: " << outPath << "\n";
            return 1;
        }
    } else {
        std::cout << jsonText;
    }

    // ---- Concise stdout summary table (only when --out is used; otherwise stdout is pure JSON) ----
    if (!outPath.empty()) {
        std::cout << "sim_bench | tank-kingdom-food-autoloop | round 7 calibration | config.h compiled defaults\n";
        std::cout << "seeds: 7, 13, 42, 101, 2026\n\n";

        std::cout << "[Scenario A] 1 hunter feeds 3 woodcutters | 4000 ticks | steady [1000..4000]\n";
        std::printf("%-5s %9s %8s %7s %11s %8s %9s %14s %11s %10s %9s %s\n", "seed", "meanSat", "p10Sat", "minSat", "starvingTk", "hpLoss", "workRatio", "hunterWeakTk", "meatDeliv", "meatEaten", "finalMeat", "pass");
        for (const ScenarioAResult& r : aResults) {
            std::printf("%-5u %9.3f %8.3f %7d %11lld %8lld %9.4f %14lld %11lld %10lld %9d %s\n", r.seed, r.workerMeanSatiety, r.workerP10Satiety, r.workerMinSatiety, r.workerStarvingTicks, r.workerHpLossTotal, r.workerWorkRatio, r.hunterWeakenedTicks, r.meatDeliveredTotal, r.meatEatenTotal, r.finalMeatStock, scenarioASeedPass(r) ? "PASS" : "FAIL");
        }
        std::printf("%-5s %9.3f %8.3f %7.0f %11.3f %8.3f %9.4f %14.3f %11.3f %10.3f %9.3f %s\n", "MEAN", aMeanSatMean, aP10Mean, meanOrZero(aMinSat), aStarvingMean, aHpLossMean, aWorkRatioMean, meanOrZero(aHunterWeak), meanOrZero(aMeatDelivered), meanOrZero(aMeatEaten), meanOrZero(aFinalMeat), scenarioAPass ? "PASS" : "FAIL");
        std::cout << "  gate A (every seed & aggregate mean): meanSat>=50 p10Sat>=35 starvingTicks==0 hpLoss==0 workRatio>=0.30 -> " << (scenarioAPass ? "PASS" : "FAIL") << "\n\n";

        std::cout << "[Scenario B] 1 farmer + 1 completed 3x3 farm feeds 6 woodcutters | 4000 ticks | steady [1000..4000]\n";
        std::printf("%-5s %9s %8s %7s %11s %12s %8s %9s %8s %8s %10s %10s %9s %s\n", "seed", "meanSat", "p10Sat", "minSat", "workerStarv", "farmerStarv", "hpLoss", "workRatio", "sowed", "harvest", "wheatDeliv", "wheatEaten", "finalWheat", "pass");
        for (const ScenarioBResult& r : bResults) {
            std::printf("%-5u %9.3f %8.3f %7d %11lld %12lld %8lld %9.4f %8lld %8lld %10lld %10lld %9d %s\n", r.seed, r.workerMeanSatiety, r.workerP10Satiety, r.workerMinSatiety, r.workerStarvingTicks, r.farmerStarvingTicks, r.workerHpLossTotal, r.workerWorkRatio, r.cropsSowedTotal, r.cropsHarvestedTotal, r.wheatDeliveredTotal, r.wheatEatenTotal, r.finalWheatStock, scenarioBSeedPass(r) ? "PASS" : "FAIL");
        }
        std::printf("%-5s %9.3f %8.3f %7.0f %11.3f %12.3f %8.3f %9.4f %8.3f %8.3f %10.3f %10.3f %9.3f %s\n", "MEAN", bMeanSatMean, bP10Mean, meanOrZero(bMinSat), bWorkerStarvingMean, bFarmerStarvingMean, bHpLossMean, bWorkRatioMean, meanOrZero(bSowed), meanOrZero(bHarvested), meanOrZero(bWheatDelivered), meanOrZero(bWheatEaten), meanOrZero(bFinalWheat), scenarioBPass ? "PASS" : "FAIL");
        std::cout << "  gate B (every seed & aggregate mean): meanSat>=60 p10Sat>=45 workerStarving==0 farmerStarving==0 hpLoss==0 workRatio>=0.35 -> " << (scenarioBPass ? "PASS" : "FAIL") << "\n\n";

        std::cout << "[Scenario C] real-terrain 50x50 inner-boundary round-trip | max 1000 ticks/seed\n";
        std::printf("%-5s %5s %5s %7s %7s %8s %6s %12s %11s %9s %7s %10s %8s %8s %s\n", "seed", "mapR", "tankR", "targetR", "covers", "satReq", "bound", "farthest", "estTripTk", "actualTk", "endSat", "minSatObs", "hpRet", "starved", "pass");
        for (const ScenarioCResult& r : cResults) {
            char tile[32];
            std::snprintf(tile, sizeof(tile), "(%d,%d)", r.farthestTileX, r.farthestTileY);
            std::printf("%-5u %5d %5d %7d %7s %8d %6d %12s %11lld %9lld %7d %10d %8d %8s %s\n", r.seed, r.mapBoundaryRadius, r.tankRadius, r.targetRadius, r.tankCoversBoundary ? "true" : "false", r.boundarySatietyRequired, r.boundaryReachableTiles, tile, r.farthestEstimatedTripTicks, r.tripTicksActual, r.endSatiety, r.minSatietyObserved, r.hpAtReturn, r.enteredStarving ? "true" : "false", scenarioCSeedPass(r) ? "PASS" : "FAIL");
        }
        std::cout << "  gate C: 5/5 seeds tankCoversBoundary && completedRoundTrip && endSatiety>=1 && !enteredStarving -> " << (scenarioCPass ? "PASS" : "FAIL") << " (" << cPassCount << "/5)\n\n";

        std::cout << "[Scenario D] option-B autonomous economy | zero manual input | 5000 ticks | steady [1000..5000]\n";
        std::printf("%-5s %9s %9s %8s %7s %8s %5s %5s %5s %5s %7s %9s %8s %8s %7s %5s %8s %8s %8s %7s %7s %7s %8s %9s %8s\n", "seed", "finalRwd", "meanRwd", "autoFarm", "farmDn", "hitFarmCap", "res", "hunt", "farmr", "build", "hitResCap", "idleRatio", "nonFoodIdle", "meanSat", "p10Sat", "minSat", "starvTk", "weakTk", "finalWood", "finalMeat", "finalWheat", "meatDeliv", "wheatDeliv", "fingerprint6", "fp16");
        for (const ScenarioDResult& r : dResults) {
            const std::string fplast = r.finalFingerprint.size() > 6 ? r.finalFingerprint.substr(r.finalFingerprint.size() - 6) : r.finalFingerprint;
            std::printf("%-5u %9.4f %9.4f %8d %7d %8s %5d %5d %5d %5d %7s %9.4f %8.4f %8.3f %7.3f %5d %8lld %8lld %8d %7d %7d %7lld %9lld %9s %s\n", r.seed, r.finalRewardScore, r.meanRewardScoreSteady, r.autoFarmsPlanned, r.farmsCompleted, r.hitMaxFarmsCap ? "true" : "false", r.finalResidents, r.recruitedHunters, r.recruitedFarmers, r.recruitedBuilders, r.hitMaxResidentsCap ? "true" : "false", r.overallIdleRatio, r.nonFoodWorkerIdleRatio, r.meanSatietySteady, r.p10SatietySteady, r.minSatietyAll, r.starvingResidentTicks, r.weakenedResidentTicks, r.finalWood, r.finalMeat, r.finalWheat, r.meatDeliveredTotal, r.wheatDeliveredTotal, fplast.c_str(), r.finalFingerprint.c_str());
        }
        std::cout << "  determinism D seed 7: first=" << dResults[0].finalFingerprint << " second=" << dReplay.finalFingerprint << " -> " << (determinismPass ? "PASS (bitwise identical)" : "FAIL") << "\n";
        std::cout << "  fingerprints (full 16 hex) are in JSON perSeed[].finalFingerprint.\n\n";

        std::cout << "Summary: scenarioAPass=" << (scenarioAPass ? "true" : "false")
                  << " scenarioBPass=" << (scenarioBPass ? "true" : "false")
                  << " scenarioCPass=" << (scenarioCPass ? "true" : "false")
                  << " scenarioDDeterminismPass=" << (scenarioDDeterminismPass ? "true" : "false")
                  << " allBalanceGatesPass=" << (allBalanceGatesPass ? "true" : "false") << "\n";
        std::cout << "Elapsed ms: A=" << std::fixed << std::setprecision(0) << aMs << " B=" << bMs << " C=" << cMs << " D=" << dMs << " total=" << totalMs << "\n";
        std::cout << "Wrote JSON baseline: " << outPath << " (" << jsonText.size() << " bytes)\n";
    }

    // 本轮是纯基线测量：平衡门槛未过不影响进程退出码；确定性/IO 失败才返回非零。
    if (!determinismPass) {
        std::cerr << "sim_bench: FAIL scenario D determinism (seed 7 fingerprints differ)\n";
        return 3;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) { return runBench(argc, argv); }
