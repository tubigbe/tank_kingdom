// ============================================================================
// simulation.cpp —— 无头模拟编排层实现（main.cpp 与 tools/sim_bench.cpp 共用）
// ----------------------------------------------------------------------------
// v5 Step 1：接入三大群体双向压缩（Civilian/Worker/Soldier）、新人口默认 Civilian、
//            一次性职业装备消耗、免费撤回居民、全员平等死亡原子清理、放开 48 人上限。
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
        case tk::GroupTask::Standby: return game.civilianOrder;
        case tk::GroupTask::Harvest: return game.woodOrder;
        case tk::GroupTask::Hunt: return game.meatOrder;
        case tk::GroupTask::Mine: return game.ironOrder;
        case tk::GroupTask::Build: return game.buildOrder;
        case tk::GroupTask::Farm: return game.farmOrder;
        case tk::GroupTask::Defend: return game.soldierOrder;
    }
    return game.civilianOrder;
}

void syncGroupOrders(Game& game, const tk::GameConfig& cfg) {
    const tk::KingdomDirective& dir = game.kingdom.directive();
    game.civilianOrder = game.group.buildOrder(dir, cfg.group, tk::GroupTask::Standby);
    game.woodOrder = game.group.buildOrder(dir, cfg.group, tk::GroupTask::Harvest);
    game.meatOrder = game.group.buildOrder(dir, cfg.group, tk::GroupTask::Hunt);
    game.ironOrder = game.group.buildOrder(dir, cfg.group, tk::GroupTask::Mine);
    game.buildOrder = game.group.buildOrder(dir, cfg.group, tk::GroupTask::Build);
    game.farmOrder = game.group.buildOrder(dir, cfg.group, tk::GroupTask::Farm);
    game.soldierOrder = game.group.buildOrder(dir, cfg.group, tk::GroupTask::Defend);
}

// 1) 据点内确定性扫描首个可通行且未被任何居民占用的出生格。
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
        case tk::KingdomActionKind::AssignMiner: return tk::ResidentRole::Miner;
        case tk::KingdomActionKind::AssignBuilder: return tk::ResidentRole::Builder;
        case tk::KingdomActionKind::AssignFarmer: return tk::ResidentRole::Farmer;
        case tk::KingdomActionKind::AssignSoldier: return tk::ResidentRole::Soldier;
        case tk::KingdomActionKind::DismissToCivilian: return tk::ResidentRole::Civilian;
        case tk::KingdomActionKind::Hold:
        case tk::KingdomActionKind::PlanFarm:
        case tk::KingdomActionKind::PlanHouse: break;
    }
    return tk::ResidentRole::Civilian;
}

// 3) 调配人选来源优先级（确定性按数组/id 升序；绝不碰锁职元老与活跃绑定农民）：
//    Tier 0（最高）：居民群体（Civilian）的据点空手成员；
//    Tier 1：当前产线压力为 0 / 无工地 / 未绑定农田的非元老空手工人；
//    Tier 2（仅目标为 Farmer 时）：其他非元老空手工人。
std::optional<std::size_t> findReassignDonor(const Game& game, tk::ResidentRole targetRole) {
    if (targetRole == tk::ResidentRole::Hunter) return std::nullopt;
    const tk::KingdomBase& base = game.kingdom.base();
    const tk::KingdomDirective& dir = game.kingdom.directive();
    const bool hasUnfinishedBuilding =
        game.buildings.hasUnderConstruction() ||
        game.buildings.plannedCount(tk::BuildingType::Farm) > 0;

    std::optional<std::size_t> tier0;
    std::optional<std::size_t> tier1;
    std::optional<std::size_t> tier2;
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        const tk::Resident& r = game.residents[i];
        if (!r.isAlive()) continue;
        if (r.isRoleLocked()) continue;
        if (r.role() == targetRole) continue;
        if (!base.contains(r.position())) continue;
        if (r.isCarrying()) continue;
        if (r.role() == tk::ResidentRole::Farmer &&
            game.buildings.findFarmByFarmer(r.id()) != 0) {
            continue;
        }
        if (r.role() == tk::ResidentRole::Civilian) {
            if (!tier0.has_value()) tier0 = i;
            continue;
        }
        if (targetRole == tk::ResidentRole::Soldier) continue;  // 征兵优先从居民群招募
        const bool isIdleRole =
            (r.role() == tk::ResidentRole::Farmer) ||
            (r.role() == tk::ResidentRole::Miner && dir.ironPressure <= 0) ||
            (r.role() == tk::ResidentRole::Builder && !hasUnfinishedBuilding) ||
            (r.role() == tk::ResidentRole::Woodcutter && dir.woodPressure <= 0);
        if (isIdleRole) {
            if (!tier1.has_value()) tier1 = i;
        } else if (targetRole == tk::ResidentRole::Farmer) {
            if (!tier2.has_value()) tier2 = i;
        }
    }
    if (tier0.has_value()) return tier0;
    return tier1.has_value() ? tier1 : tier2;
}

// 4) 查找可免费撤回居民群体的零压过剩非元老据点空手工人（按 id 升序确定性选取）。
std::optional<std::size_t> findDismissCandidate(const Game& game) {
    const tk::KingdomBase& base = game.kingdom.base();
    const tk::KingdomDirective& dir = game.kingdom.directive();
    const bool hasUnfinishedBuilding =
        game.buildings.hasUnderConstruction() ||
        game.buildings.plannedCount(tk::BuildingType::Farm) > 0;

    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        const tk::Resident& r = game.residents[i];
        if (!r.isAlive() || r.isRoleLocked()) continue;
        if (tk::groupOf(r.role()) != tk::GroupKind::Worker) continue;
        if (!base.contains(r.position()) || r.isCarrying()) continue;
        if (r.role() == tk::ResidentRole::Farmer) {
            if (game.buildings.findFarmByFarmer(r.id()) == 0) return i;
            continue;
        }
        if (r.role() == tk::ResidentRole::Woodcutter && dir.woodPressure <= 0) return i;
        if (r.role() == tk::ResidentRole::Miner && dir.ironPressure <= 0) return i;
        if (r.role() == tk::ResidentRole::Builder && !hasUnfinishedBuilding) return i;
    }
    return std::nullopt;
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

}  // namespace

// ⑥-3（以及开局初始化）：据点内居民向所属群体层递交 MemberReport -> 群体层压缩为 O(1) 摘要 ->
// 王国消费定长摘要刷新 6 路压力（粮/木/铁/建造/农耕/防御）。
void reportBaseResidentsAndRefresh(Game& game, const tk::GameConfig& cfg) {
    const tk::KingdomBase& base = game.kingdom.base();
    for (const tk::Resident& resident : game.residents) {
        if (!resident.isAlive()) continue;
        if (base.contains(resident.position())) {
            const bool boundToFarm =
                (resident.role() == tk::ResidentRole::Farmer) &&
                (game.buildings.findFarmByFarmer(resident.id()) != 0);
            game.group.receiveMemberReport(
                resident.makeMemberReport(cfg.resident, /*insideBase=*/true, boundToFarm));
        }
    }
    const tk::ThreeGroupSummaries summaries = game.group.summarize(cfg.kingdom, cfg.resident);
    game.kingdom.refreshFoodPressure(game.meat, game.wheat, summaries.civilians, summaries.workers,
                                     summaries.soldiers, cfg.kingdom, cfg.resident,
                                     game.map.width(), game.map.height());
    game.kingdom.refreshWoodPressure(game.wood, game.buildings.plannedWoodRequired(cfg.building),
                                     cfg.kingdom);
    game.kingdom.refreshIronPressure(game.iron, /*plannedIronNeeded=*/0, cfg.kingdom);
    game.kingdom.refreshBuildAndFarmPressure(game.buildings.hasUnderConstruction(),
                                             game.buildings.hasFarmWork(),
                                             game.kingdom.directive().foodPressure);
}

// 组装内核 -> 王国的世界账本与三群体 O(1) 定长压缩摘要。
tk::WorldEconomyFacts buildEconomyFacts(const Game& game, const tk::GameConfig& cfg) {
    tk::WorldEconomyFacts facts;
    facts.mapWidth = game.map.width();
    facts.mapHeight = game.map.height();
    facts.wood = game.wood;
    facts.meat = game.meat;
    facts.iron = game.iron;
    facts.wheat = game.wheat;

    const tk::KingdomBase& base = game.kingdom.base();
    facts.housingCapacity = std::max(0, base.width) * std::max(0, base.height);
    facts.maxPopulationCap = std::max(1, cfg.kingdom.lv1MaxPopulationCap);
    facts.ticksToNextBirth = game.kingdom.populationGrowthCountdown();

    const tk::BuildingField& buildings = game.buildings;
    facts.plannedFarms = buildings.plannedCount(tk::BuildingType::Farm);
    facts.buildingFarms = buildings.underConstructionCount(tk::BuildingType::Farm);
    facts.completedFarms = buildings.completedCount(tk::BuildingType::Farm);
    facts.plannedHouses = 0;
    facts.buildingHouses = 0;
    facts.completedHouses = 0;
    facts.hasAvailableFarmSite =
        buildings
            .findSiteNearBase(game.map, base, cfg.building.farmWidth, cfg.building.farmHeight)
            .has_value();
    facts.hasAvailableHouseSite = false;

    const tk::ThreeGroupSummaries summaries = game.group.summarize(cfg.kingdom, cfg.resident);
    facts.civilians = summaries.civilians;
    facts.workers = summaries.workers;
    facts.soldiers = summaries.soldiers;
    return facts;
}

// ⑥-3 末尾自主演化经济：
//   5a) 外生固定周期人口增长：每 100 tick +1 名无职业 Civilian（绝不默认转伐木工，挨饿照涨），
//       放开 48 人上限，上界为 lv1MaxPopulationCap（400）；
//   5b) 王国决策：自主规划农场、一次性扣木/铁装备费调配职业、免费撤回过剩工人回 Civilian；
//       买不起装备的候选自动推高木/铁压力，等工人攒料。
void runAutonomousEconomy(Game& game, const tk::GameConfig& cfg) {
    if (!cfg.kingdom.autonomousEconomy) return;

    // 5a) 外生固定周期人口增长（默认每 100 tick +1 名无职业 Civilian，挨饿照涨）
    if (game.kingdom.tickPopulationGrowth(cfg.kingdom)) {
        const int maxCap = std::max(0, cfg.kingdom.lv1MaxPopulationCap);
        if (static_cast<int>(game.residents.size()) < maxCap) {
            const std::optional<tk::Vec2> spawnTile = findFreeSpawnTile(game);
            if (spawnTile.has_value()) {
                const std::uint64_t newId = game.nextResidentId++;
                game.residents.emplace_back(*spawnTile, cfg.resident, tk::ResidentRole::Civilian,
                                            newId, /*roleLocked=*/false);
                game.residents.back().syncHeldOrder(game.civilianOrder);
                game.group.receiveMemberReport(game.residents.back().makeMemberReport(
                    cfg.resident, /*insideBase=*/true, /*boundToFarm=*/false));
                ++game.totalPopulationGrown;
                const tk::ThreeGroupSummaries summaries =
                    game.group.summarize(cfg.kingdom, cfg.resident);
                game.kingdom.refreshFoodPressure(game.meat, game.wheat, summaries.civilians,
                                                 summaries.workers, summaries.soldiers, cfg.kingdom,
                                                 cfg.resident, game.map.width(), game.map.height());
            }
        }
    }

    // 5b) 王国经济决策：规划农场 / 一次性扣装备费转职 / 免费撤回居民
    const tk::WorldEconomyFacts facts = buildEconomyFacts(game, cfg);
    const tk::KingdomActionKind action =
        game.kingdom.decideEconomy(game.tick, facts, cfg.kingdom, cfg.resident, cfg.building);
    switch (action) {
        case tk::KingdomActionKind::Hold:
        case tk::KingdomActionKind::PlanHouse:
            break;
        case tk::KingdomActionKind::PlanFarm: {
            const std::optional<tk::Vec2> site = game.buildings.findSiteNearBase(
                game.map, game.kingdom.base(), cfg.building.farmWidth, cfg.building.farmHeight);
            if (site.has_value()) {
                game.buildings.planBuilding(tk::BuildingType::Farm, *site, cfg.building);
                ++game.totalFarmsAutoPlanned;
            }
            break;
        }
        case tk::KingdomActionKind::AssignWoodcutter:
        case tk::KingdomActionKind::AssignMiner:
        case tk::KingdomActionKind::AssignBuilder:
        case tk::KingdomActionKind::AssignFarmer:
        case tk::KingdomActionKind::AssignSoldier: {
            const tk::EquipmentCost cost =
                tk::professionEquipCost(action, cfg.kingdom.professionCosts);
            if (game.wood < cost.wood || game.iron < cost.iron) break;
            const tk::ResidentRole targetRole = roleFromAssignAction(action);
            const std::optional<std::size_t> donorIdx = findReassignDonor(game, targetRole);
            if (!donorIdx.has_value()) break;
            tk::Resident& donor = game.residents[*donorIdx];
            if (donor.reassignRole(targetRole, cfg.resident, game.claims, &game.buildings)) {
                game.wood -= cost.wood;
                game.iron -= cost.iron;
                game.equipWoodSpentTotal += cost.wood;
                game.equipIronSpentTotal += cost.iron;
                donor.syncHeldOrder(orderForRole(game, targetRole));
                game.group.receiveMemberReport(donor.makeMemberReport(
                    cfg.resident, /*insideBase=*/true, /*boundToFarm=*/false));
                ++game.totalRoleReassignments;
            }
            break;
        }
        case tk::KingdomActionKind::DismissToCivilian: {
            const std::optional<std::size_t> idx = findDismissCandidate(game);
            if (!idx.has_value()) break;
            tk::Resident& worker = game.residents[*idx];
            if (worker.reassignRole(tk::ResidentRole::Civilian, cfg.resident, game.claims,
                                    &game.buildings)) {
                worker.syncHeldOrder(game.civilianOrder);
                game.group.receiveMemberReport(worker.makeMemberReport(
                    cfg.resident, /*insideBase=*/true, /*boundToFarm=*/false));
                ++game.totalRoleReassignments;
                ++game.totalDismissals;
            }
            break;
        }
    }

    // 无论执行了规划、扣费转职还是因装备买不起触发受阻催料，都在同 tick 立即刷新木/铁自动压力。
    game.kingdom.refreshWoodPressure(game.wood, game.buildings.plannedWoodRequired(cfg.building),
                                     cfg.kingdom);
    game.kingdom.refreshIronPressure(game.iron, /*plannedIronNeeded=*/0, cfg.kingdom);
}

Game startNewGame(const tk::GameConfig& cfg, unsigned seed) {
    Game game(seed);

    // 1) 地图：MapConfig 的据点保护尺寸与实际 KingdomConfig 对齐（单一真实来源）。
    tk::MapConfig mapCfg = cfg.map;
    mapCfg.baseWidth = cfg.kingdom.baseWidth;
    mapCfg.baseHeight = cfg.kingdom.baseHeight;
    game.map = tk::GameMap(mapCfg.width, mapCfg.height);
    game.map.generate(mapCfg, game.rng);

    // 2) 王国据点与群体层复位。
    game.kingdom.reset(game.map.defaultSpawn(), cfg.kingdom);
    game.group.reset();
    const tk::KingdomBase& base = game.kingdom.base();

    // 3) 世界生态：只落 Floor 且世界实体不重叠（可与王国据点/王国实体同格）。
    game.resources.spawn(game.map, cfg.resource, game.rng);

    // 4) 王国实体：初始 4 元老为 1 伐木工(#1) + 1 工匠(#2) + 1 猎人(#3) + 1 矿工(#4)，
    //    全部 roleLocked=true（终身锁职且免装费，但与其他人一样会饿死/无房死）。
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
    game.nextResidentId = static_cast<std::uint64_t>(game.residents.size()) + 1;

    // 5) 控制器复位：无需求 -> 全部 Standby（beta=1.0）。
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
    game.totalDismissals = 0;
    game.equipWoodSpentTotal = 0;
    game.equipIronSpentTotal = 0;
    game.totalStarveDeaths = 0;
    game.totalHomelessDeaths = 0;
    game.tick = 0;
    game.message.clear();
    game.messageTtlTicks = 0;

    char buffer[224];
    std::snprintf(buffer, sizeof(buffer),
                  "seed=%u 地图 %dx%d | 按 1 木材 2 肉类 3 铁矿 0 停工", seed,
                  game.map.width(), game.map.height());
    setMessage(game, buffer, 200);

    // 6) 初始上行注册到三大群体层并刷新全压。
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
                          cfg.building.farmWoodCost, game.kingdom.directive().woodPressure);
            setMessage(game, planMsg);
        } else {
            setMessage(game, "无法规划农场：据点外围没有合法的 3x3 空地");
        }
    }

    // --- ② 群体层：6 路压力分别翻译为群体/职业命令（动态 beta；居民恒 Standby）---
    syncGroupOrders(game, cfg);

    // --- ③④ 个体感知 + 决策 + 规划目标：全部只读世界 ---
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

    // ⑥-1 交货入账并刷新对应手动压力（库存唯一权威副本在 game.wood/meat/iron/wheat）。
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
        game.wheat += deliveredWheat;
        game.wheatDeliveredTotal += deliveredWheat;
    }
    game.farmsCompletedTotal += farmsCompleted;
    game.cropsSowedTotal += cropsSowed;
    game.cropsHarvestedTotal += cropsHarvested;

    // ⑥-1a 死亡原子清理（v5 全员平等，含初始 4 元老）：
    //      hp <= 0 立即释放一切认领、解绑农田、清除群体上报并从世界移除（保持其余成员相对顺序）。
    {
        std::size_t write = 0;
        for (std::size_t read = 0; read < game.residents.size(); ++read) {
            const tk::Resident& r = game.residents[read];
            if (!r.isAlive()) {
                game.claims.releaseByOwner(r.id());
                game.buildings.unassignFarmer(r.id());
                game.group.onMemberDied(r.id());
                if (results[read].tookHomelessDamage) {
                    ++game.totalHomelessDeaths;
                } else {
                    ++game.totalStarveDeaths;
                }
                continue;
            }
            if (write != read) {
                game.residents[write] = std::move(game.residents[read]);
                results[write] = results[read];
            }
            ++write;
        }
        game.residents.resize(write);
        results.resize(write);
    }

    // ⑥-1b 建筑开工核木：扫描 Planned 建筑按 id 升序，库存足够即原子扣木开工。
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

    // ⑥-2 低饱食优先公平分粮（双重拦截无家可归者与已死个体）。
    std::vector<std::size_t> eaters;
    for (std::size_t i = 0; i < results.size(); ++i) {
        if (!results[i].requestEatFood) continue;
        if (!game.residents[i].isAlive() || game.residents[i].isHomeless()) continue;
        eaters.push_back(i);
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
    std::string eaterIds;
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

    // ⑥-3 双向禁止心灵感应：据点内个体向所属群体上报 -> 群体 O(1) 聚合 -> 王国刷新 6 路压力。
    reportBaseResidentsAndRefresh(game, cfg);
    if (cfg.kingdom.autonomousEconomy) {
        runAutonomousEconomy(game, cfg);
    }

    // ---- Round 2：农业/建筑事件分支 ----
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
            detailed.push_back(std::string(buffer) + " | 压力 木" +
                               std::to_string(game.kingdom.directive().woodPressure) + " 肉" +
                               std::to_string(game.kingdom.directive().foodPressure) + " 铁" +
                               std::to_string(game.kingdom.directive().ironPressure));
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
            std::snprintf(buffer, sizeof(buffer), "进入虚弱%d人(居民%s) 饱食0 不扣血仍可工作",
                          enteredWeakened, weakenedIds.c_str());
            detailed.push_back(buffer);
        }
        if (anyStarving) {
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
            std::snprintf(buffer, sizeof(buffer), "砍倒树%d 击杀%d 采出铁矿%d 枯竭%d", felled,
                          killed, mined, depleted);
            detailed.push_back(buffer);
        }
        std::string message;
        for (const std::string& part : detailed) {
            if (part.empty()) continue;
            if (!message.empty()) message += " | ";
            message += part;
        }
        if (tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
            char tail[512];
            std::snprintf(
                tail, sizeof(tail),
                "吃生肉%d 吃小麦%d 开工%d 完工%d 播种%d 收获%d 入虚弱%d 入饥饿%d 扣血%d 伐%d 猎%d 矿%d",
                eatenMeat, eatenWheat, farmsStarted, farmsCompleted, cropsSowed, cropsHarvested,
                enteredWeakened, enteredStarving, tookStarveDamage, felled, killed, mined);
            message = anyDeliveryAll ? (deliveryLedger + " | " + tail) : std::string(tail);
        }
        if (tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
            std::snprintf(
                buffer, sizeof(buffer),
                "事:木%d 肉%d 铁%d 麦%d 吃%d/%d 弱%d 饥%d 血%d 开%d 完%d 种%d 收%d 伐%d 猎%d 矿%d |库木%d 肉%d 铁%d 麦%d",
                deliveredWood, deliveredMeat, deliveredIron, deliveredWheat, eatenMeat, eatenWheat,
                enteredWeakened, enteredStarving, tookStarveDamage, farmsStarted, farmsCompleted,
                cropsSowed, cropsHarvested, felled, killed, mined, game.wood, game.meat, game.iron,
                game.wheat);
            message = buffer;
        }
        if (tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
            std::snprintf(buffer, sizeof(buffer),
                          "E:W%d M%d I%d H%d e%d/%d w%d s%d d%d b%d f%d q%d h%d k%d m%d n%d",
                          deliveredWood, deliveredMeat, deliveredIron, deliveredWheat, eatenMeat,
                          eatenWheat, enteredWeakened, enteredStarving, tookStarveDamage,
                          farmsStarted, farmsCompleted, cropsSowed, cropsHarvested, felled, killed,
                          mined);
            message = buffer;
        }
        setMessage(game, message);
    }

    // ⑥-4 既有事件消息分支（无农业事件时逐字不变）。
    {
        const bool anyDelivery = deliveredWood > 0 || deliveredMeat > 0 || deliveredIron > 0;
        const bool anyMeal = eatenMeat > 0;
        const bool anyWeakened = enteredWeakened > 0;
        const bool anyStarving = enteredStarving > 0;
        const bool anyDamage = tookStarveDamage > 0;
        const bool anyHarvest = felled > 0 || killed > 0 || mined > 0 || depleted > 0;
        if (!anyAgriEvent &&
            (anyDelivery || anyMeal || anyWeakened || anyStarving || anyDamage || anyHarvest)) {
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
                              game.iron, game.kingdom.directive().woodPressure,
                              game.kingdom.directive().foodPressure,
                              game.kingdom.directive().ironPressure);
                detailed.push_back(buffer);
            }
            if (anyMeal) {
                std::snprintf(buffer, sizeof(buffer), "吃生肉%d块(居民%s) 饱食+%d 肉库存%d",
                              eatenMeat, eaterIds.c_str(), totalMeatRestore, game.meat);
                detailed.push_back(buffer);
            }
            if (anyWeakened) {
                std::snprintf(buffer, sizeof(buffer), "进入虚弱%d人(居民%s) 饱食0 不扣血仍可工作",
                              enteredWeakened, weakenedIds.c_str());
                detailed.push_back(buffer);
            }
            if (anyStarving) {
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
            constexpr int kMessageBodyMaxWidth = 90;
            std::string message = joinParts(detailed);
            if (tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
                if (anyDelivery) {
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
                        std::snprintf(buffer, sizeof(buffer), "吃生肉%d块 余肉%d", eatenMeat,
                                      game.meat);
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
                        std::snprintf(buffer, sizeof(buffer),
                                      "砍倒树%d 击杀猎物%d 采出铁矿%d 枯竭矿脉%d", felled, killed,
                                      mined, depleted);
                        compact.push_back(buffer);
                    }
                    message = joinParts(compact);
                    if (anyHarvest && !anyMeal && !anyWeakened && !anyStarving && !anyDamage &&
                        tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
                        std::snprintf(
                            buffer, sizeof(buffer),
                            "事件: 砍倒树%d 击杀猎物%d 采出铁矿%d 枯竭矿脉%d | 回据点交货才入库降压",
                            felled, killed, mined, depleted);
                        message = buffer;
                    }
                }
                if (tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
                    std::snprintf(
                        buffer, sizeof(buffer),
                        "事件: 交木+%d 肉+%d 铁+%d 吃%d 弱%d 饥%d 血%d 伐%d 猎%d 矿%d | 肉%d 压%d/%d/%d",
                        deliveredWood, deliveredMeat, deliveredIron, eatenMeat, enteredWeakened,
                        enteredStarving, tookStarveDamage, felled, killed, mined, game.meat,
                        game.kingdom.directive().woodPressure,
                        game.kingdom.directive().foodPressure,
                        game.kingdom.directive().ironPressure);
                    message = buffer;
                }
            }
            setMessage(game, message);
        }
    }

    // ⑥-5 生态与作物结算。
    game.resources.tickWander(game.map, game.rng);
    game.resources.tickRespawn(game.map, cfg.resource, game.rng);
    game.buildings.tickCrops(cfg.building);
}

std::uint64_t fingerprintOf(const Game& game) {
    tk::Fingerprint fp;
    fp.mix(game.tick);
    game.map.mixInto(fp);
    game.resources.mixInto(fp);
    game.claims.mixInto(fp);
    game.kingdom.mixInto(fp);
    game.group.mixInto(fp);        // v5：三大群体据点上报缓存
    fp.mix(game.wood);
    fp.mix(game.meat);
    fp.mix(game.iron);
    fp.mix(game.wheat);
    game.buildings.mixInto(fp);
    fp.mix(static_cast<std::uint64_t>(game.residents.size()));
    for (const tk::Resident& resident : game.residents) resident.mixInto(fp);
    fp.mix(game.nextResidentId);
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
