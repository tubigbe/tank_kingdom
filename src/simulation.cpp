// ============================================================================
// simulation.cpp —— 无头模拟编排层实现（main.cpp 与 tools/sim_bench.cpp 共用）
// ----------------------------------------------------------------------------
// 本文件由原 main.cpp 内联编排与 tools/sim_bench.cpp 的逐字副本合并而来：
//   startNewGame / tickWorld / runAutonomousEconomy / buildEconomySnapshot /
//   reportBaseResidentsAndRefresh / findReassignDonor / fingerprintOf 等只有这一份。
// 展示层（CLI、渲染、输入、倍速/暂停、真实时间）不在此处；tickWorld 不读现实时间。
// ============================================================================
#include "simulation.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "terminal.h"

namespace tk::sim {

namespace {

constexpr int kMessageTtlTicks = 90;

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

// ---- Round 3：选项 B 王国自主经济的编排层只读快照与 ⑥-3 权威落盘 ----
// 1) 据点内确定性扫描首个可通行且未被任何居民占用的出生格（供快照与自然增口落地共用）。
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

// 2) 将王国职业分配动作翻译为 ResidentRole（猎人永不可达）。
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

// 3) 查找据点内可动态转职为 targetRole 的非元老空手居民（确定性按数组/id 升序；绝不碰锁职元老与活跃绑定农民）。
std::optional<std::size_t> findReassignDonor(const Game& game, tk::ResidentRole targetRole) {
    if (targetRole == tk::ResidentRole::Hunter) return std::nullopt;
    const tk::KingdomBase& base = game.kingdom.base();
    const tk::KingdomDemand& demand = game.kingdom.demand();
    const bool hasConstruction = game.buildings.hasUnderConstruction();

    std::optional<std::size_t> tier1;
    std::optional<std::size_t> tier2;
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        const tk::Resident& r = game.residents[i];
        if (r.isRoleLocked()) continue;
        if (r.role() == targetRole) continue;
        if (!base.contains(r.position())) continue;
        if (r.isCarrying()) continue;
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

}  // namespace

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

// 4) 组装王国自主经济只读快照：只含地图尺寸/库存/在编人数与职业计数/建筑计数/压力/可转职性与可用地块。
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
    return snap;
}

// 5) ⑥-3 末尾自主演化经济：
//    先推进固定周期外生人口增长（不管挨不挨饿都照涨；受工程上限与据点空位约束，落地即由王国定职，绝不分配猎人），
//    再由 decideEconomy 决策规划农场或对据点内非元老新增人口执行动态转职。
void runAutonomousEconomy(Game& game, const tk::GameConfig& cfg) {
    if (!cfg.kingdom.autonomousEconomy) return;

    // 5a) 外生固定周期人口增长（默认每 100 tick +1 人，挨饿照涨）
    if (game.kingdom.tickPopulationGrowth(cfg.kingdom)) {
        const int maxCap = std::max(0, cfg.kingdom.maxResidentsCap);
        if (static_cast<int>(game.residents.size()) < maxCap) {
            const std::optional<tk::Vec2> spawnTile = findFreeSpawnTile(game);
            if (spawnTile.has_value()) {
                const tk::KingdomEconomySnapshot growthSnap = buildEconomySnapshot(game, cfg);
                const tk::KingdomActionKind assignAct =
                    game.kingdom.chooseRoleForNewcomer(growthSnap, cfg.kingdom, cfg.resident);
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

    // 5b) 王国经济决策：自主规划农场 或 对新增人口执行动态转职
    const tk::KingdomEconomySnapshot snap = buildEconomySnapshot(game, cfg);
    const tk::KingdomActionKind action =
        game.kingdom.decideEconomy(game.tick, snap, cfg.kingdom, cfg.resident, cfg.building);
    switch (action) {
        case tk::KingdomActionKind::Hold:
            break;
        case tk::KingdomActionKind::PlanFarm: {
            // 复核同一选址规则后规划；成功后立即重算木压，使下一 tick ② 即可自动催木。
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
            tk::Resident& donor = game.residents[*donorIdx];
            if (donor.reassignRole(targetRole, cfg.resident, game.claims, &game.buildings)) {
                donor.syncHeldOrder(orderForRole(game, targetRole));
                ++game.totalRoleReassignments;
            }
            break;
        }
    }
}

namespace {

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

}  // namespace

Game startNewGame(const tk::GameConfig& cfg, unsigned seed) {
    Game game(seed);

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

    // 4) 王国实体：初始 4 元老为 1 伐木工(#1) + 1 工匠(#2，开局吃闲饭) + 1 猎人(#3，特殊职业) + 1 矿工(#4)；
    //    全部标记 roleLocked=true（终身锁职，绝不转职）；后续固定周期新增人口 roleLocked=false 可随时转职。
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
    // 下一个自然增口 id = 已有居民数 + 1（行为状态，进指纹）。
    game.nextResidentId = static_cast<std::uint64_t>(game.residents.size()) + 1;

    // 5) 控制器复位：无需求 -> 三项都是 Standby（beta=1.0）。
    syncGroupOrders(game, cfg);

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

// ===========================================================================
// 一个 tick 的七段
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
// 状态指纹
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
    fp.mix(game.nextResidentId);   // 下一个自然增口 id（行为状态）
    fp.mix(game.rng.draws());
    return fp.value();
}

std::string fingerprintHex(const Game& game) {
    tk::Fingerprint fp;
    fp.mix(fingerprintOf(game));
    return fp.hex();
}

std::string shortFingerprint(const std::string& hex, int keep) {
    const std::size_t n = static_cast<std::size_t>(std::max(1, std::min(16, keep)));
    return hex.substr(hex.size() - n);
}

}  // namespace tk::sim
