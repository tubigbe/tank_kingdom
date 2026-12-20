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

// 1) 据点内容量感知出生格选择：
//    普通格容量 1，完工住房格容量 houseTileCapacity（默认 4）。
//    优先选剩余余量 (cap - occ) 最大的格（新人口优先入住空/未满住房，避免把普通空地堵死），
//    平局按到据点中心曼哈顿距离升序（中心先满，外圈通道保留到最后）-> y 升序 -> x 升序。
std::optional<tk::Vec2> findFreeSpawnTile(const Game& game, const tk::GameConfig& cfg) {
    const tk::KingdomBase& base = game.kingdom.base();
    const int x0 = std::max(0, base.minX());
    const int x1 = std::min(game.map.width() - 1, base.maxX());
    const int y0 = std::max(0, base.minY());
    const int y1 = std::min(game.map.height() - 1, base.maxY());
    if (x0 > x1 || y0 > y1) return std::nullopt;
    const int bw = x1 - x0 + 1;
    const int bh = y1 - y0 + 1;
    std::vector<int> occ(static_cast<std::size_t>(bw) * static_cast<std::size_t>(bh), 0);
    for (const tk::Resident& r : game.residents) {
        if (!r.isAlive()) continue;
        const tk::Vec2& p = r.position();
        if (p.x >= x0 && p.x <= x1 && p.y >= y0 && p.y <= y1) {
            ++occ[static_cast<std::size_t>(p.y - y0) * static_cast<std::size_t>(bw) +
                  static_cast<std::size_t>(p.x - x0)];
        }
    }

    std::optional<tk::Vec2> best;
    int bestTier = -1;
    int bestRem = 0;
    int bestDist = 0;
    for (int y = y0; y <= y1; ++y) {
        const bool residentialRow = ((y - base.minY()) % 2) == 0;
        for (int x = x0; x <= x1; ++x) {
            const tk::Vec2 p{x, y};
            if (!base.contains(p) || !game.map.inBounds(p) || !game.map.isWalkable(p)) continue;
            const int cap = game.buildings.tileCapacityAt(p, base, cfg.building);
            const int cur =
                occ[static_cast<std::size_t>(y - y0) * static_cast<std::size_t>(bw) +
                    static_cast<std::size_t>(x - x0)];
            const int rem = cap - cur;
            if (rem <= 0) continue;
            // 分层防堵死：
            //   Tier 4：未满完工住房（rem >= 2，入住后仍 <= 3/4，保持 4 人/格大通道畅通）；
            //   Tier 3：偶数行普通平地（留出奇数行横向走廊，pop<=50 时全员 100% 邻接畅通走廊）；
            //   Tier 2：非波前完工住房（rem == 1，且据点内四邻均已完工住房，不挡工匠建下一环）；
            //   Tier 1：波前完工住房（rem == 1，邻接未完工地块的住房，尽量晚填满至 4/4）；
            //   Tier 0：奇数行普通平地（仅当无房且偶数行全满时的最后兜底）。
            bool bordersUnbuiltInside = false;
            if (cap > 1 && rem == 1) {
                for (const tk::Vec2& d : tk::kCardinalDirs) {
                    const tk::Vec2 n = p + d;
                    if (base.contains(n) && game.map.inBounds(n) &&
                        game.buildings.tileCapacityAt(n, base, cfg.building) <= 1) {
                        bordersUnbuiltInside = true;
                        break;
                    }
                }
            }
            const int tier = (cap > 1 && rem >= 2) ? 4
                             : (cap == 1 && residentialRow) ? 3
                             : (cap > 1 && !bordersUnbuiltInside) ? 2
                             : (cap > 1) ? 1
                                         : 0;
            const int dist = tk::manhattan(p, base.center);
            if (!best.has_value() || tier > bestTier ||
                (tier == bestTier &&
                 (rem > bestRem ||
                  (rem == bestRem &&
                   (dist < bestDist ||
                    (dist == bestDist &&
                     (p.y < best->y || (p.y == best->y && p.x < best->x)))))))) {
                best = p;
                bestTier = tier;
                bestRem = rem;
                bestDist = dist;
            }
        }
    }
    return best;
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
        game.buildings.plannedCount(tk::BuildingType::Farm) > 0 ||
        game.buildings.plannedCount(tk::BuildingType::House) > 0;

    std::optional<std::size_t> tier0;
    int tier0Dist = -1;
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
            // 优先选离据点外沿最近的居民（manhattan 到中心降序，平局 id 升序），避免选中内圈居民。
            const int dist = tk::manhattan(r.position(), base.center);
            if (!tier0.has_value() || dist > tier0Dist) {
                tier0 = i;
                tier0Dist = dist;
            }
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
        game.buildings.plannedCount(tk::BuildingType::Farm) > 0 ||
        game.buildings.plannedCount(tk::BuildingType::House) > 0;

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

// 确定性按 id 升序分配床位：前 housingCapacity 名存活居民有房，超出部分置 homeless=true。
void refreshHomelessStatus(Game& game, const tk::GameConfig& cfg) {
    const int cap = game.buildings.totalHousingCapacity(game.kingdom.base(), cfg.building);
    std::vector<std::size_t> order;
    order.reserve(game.residents.size());
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        if (game.residents[i].isAlive()) order.push_back(i);
    }
    std::sort(order.begin(), order.end(), [&game](std::size_t a, std::size_t b) {
        return game.residents[a].id() < game.residents[b].id();
    });
    for (std::size_t rank = 0; rank < order.size(); ++rank) {
        game.residents[order[rank]].setHomeless(static_cast<int>(rank) >= cap);
    }
}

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
                                     summaries.soldiers, cfg.kingdom, cfg.resident);
    game.kingdom.refreshWoodPressure(game.wood, game.buildings.plannedWoodRequired(cfg.building),
                                     cfg.kingdom);
    game.kingdom.refreshIronPressure(game.iron, game.buildings.plannedIronRequired(cfg.building),
                                     cfg.kingdom);
    game.kingdom.refreshBuildAndFarmPressure(game.buildings.hasUnderConstruction(),
                                             game.buildings.hasFarmWork(),
                                             game.kingdom.directive().foodPressure);
}

// 组装内核 -> 王国的世界账本与三群体 O(1) 定长压缩摘要。
tk::WorldEconomyFacts buildEconomyFacts(const Game& game, const tk::GameConfig& cfg) {
    tk::WorldEconomyFacts facts;
    facts.wood = game.wood;
    facts.meat = game.meat;
    facts.iron = game.iron;
    facts.wheat = game.wheat;

    const tk::KingdomBase& base = game.kingdom.base();
    facts.housingCapacity = game.buildings.totalHousingCapacity(base, cfg.building);
    facts.maxPopulationCap = std::max(1, cfg.kingdom.lv1MaxPopulationCap);
    facts.ticksToNextBirth = game.kingdom.populationGrowthCountdown();

    const tk::BuildingField& buildings = game.buildings;
    facts.plannedFarms = buildings.plannedCount(tk::BuildingType::Farm);
    facts.buildingFarms = buildings.underConstructionCount(tk::BuildingType::Farm);
    facts.completedFarms = buildings.completedCount(tk::BuildingType::Farm);
    facts.plannedHouses = buildings.plannedCount(tk::BuildingType::House);
    facts.buildingHouses = buildings.underConstructionCount(tk::BuildingType::House);
    facts.completedHouses = buildings.completedCount(tk::BuildingType::House);
    facts.hasAvailableFarmSite =
        buildings
            .findSiteNearBase(game.map, base, cfg.building.farmWidth, cfg.building.farmHeight)
            .has_value();
    facts.hasAvailableHouseSite = buildings.findHouseSite(game.map, base).has_value();

    const tk::ThreeGroupSummaries summaries = game.group.summarize(cfg.kingdom, cfg.resident);
    facts.civilians = summaries.civilians;
    facts.workers = summaries.workers;
    facts.soldiers = summaries.soldiers;
    return facts;
}

// ⑥-3 末尾自主演化经济：
//   5a) 外生固定周期人口增长：每 100 tick +1 名无职业 Civilian（绝不默认转伐木工，挨饿照涨），
//       上界为 lv1MaxPopulationCap（400）；超出 housingCapacity 者立即标记 homeless；
//   5b) 王国决策：自主规划农场/住房、一次性扣木/铁装备费调配职业、免费撤回过剩工人回 Civilian；
//       买不起装备的候选自动推高木/铁压力，等工人攒料。
void runAutonomousEconomy(Game& game, const tk::GameConfig& cfg) {
    if (!cfg.kingdom.autonomousEconomy) return;

    // 5a) 外生固定周期人口增长（默认每 100 tick +1 名无职业 Civilian，挨饿照涨）
    if (game.kingdom.tickPopulationGrowth(cfg.kingdom)) {
        const int maxCap = std::max(0, cfg.kingdom.lv1MaxPopulationCap);
        if (static_cast<int>(game.residents.size()) < maxCap) {
            const std::optional<tk::Vec2> spawnTile = findFreeSpawnTile(game, cfg);
            if (spawnTile.has_value()) {
                const std::uint64_t newId = game.nextResidentId++;
                game.residents.emplace_back(*spawnTile, cfg.resident, tk::ResidentRole::Civilian,
                                            newId, /*roleLocked=*/false);
                game.residents.back().syncHeldOrder(game.civilianOrder);
                refreshHomelessStatus(game, cfg);
                game.group.receiveMemberReport(game.residents.back().makeMemberReport(
                    cfg.resident, /*insideBase=*/true, /*boundToFarm=*/false));
                ++game.totalPopulationGrown;
                const tk::ThreeGroupSummaries summaries =
                    game.group.summarize(cfg.kingdom, cfg.resident);
                game.kingdom.refreshFoodPressure(game.meat, game.wheat, summaries.civilians,
                                                 summaries.workers, summaries.soldiers, cfg.kingdom,
                                                 cfg.resident);
            }
        }
    }

    // 5b) 王国经济决策：规划农场 / 规划 1x1 住房 / 一次性扣装备费转职 / 免费撤回居民
    const tk::WorldEconomyFacts facts = buildEconomyFacts(game, cfg);
    const tk::KingdomActionKind action =
        game.kingdom.decideEconomy(game.tick, facts, cfg.kingdom, cfg.resident, cfg.building);
    switch (action) {
        case tk::KingdomActionKind::Hold:
            break;
        case tk::KingdomActionKind::PlanHouse: {
            const std::optional<tk::Vec2> site =
                game.buildings.findHouseSite(game.map, game.kingdom.base());
            if (site.has_value()) {
                game.buildings.planBuilding(tk::BuildingType::House, *site, cfg.building);
                ++game.totalHousesAutoPlanned;
            }
            break;
        }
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
    game.kingdom.refreshIronPressure(game.iron, game.buildings.plannedIronRequired(cfg.building),
                                     cfg.kingdom);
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
    game.ironSpentTotal = 0;
    game.wheatDeliveredTotal = 0;
    game.wheatEatenTotal = 0;
    game.farmsStartedTotal = 0;
    game.farmsCompletedTotal = 0;
    game.housesStartedTotal = 0;
    game.housesCompletedTotal = 0;
    game.cropsSowedTotal = 0;
    game.cropsHarvestedTotal = 0;
    game.totalFarmsAutoPlanned = 0;
    game.totalHousesAutoPlanned = 0;
    game.totalPopulationGrown = 0;
    game.totalRoleReassignments = 0;
    game.totalDismissals = 0;
    game.equipWoodSpentTotal = 0;
    game.equipIronSpentTotal = 0;
    game.totalStarveDeaths = 0;
    game.totalHomelessDeaths = 0;
    game.victory = false;
    game.victoryTick = 0;
    game.tick = 0;
    game.message.clear();
    game.messageTtlTicks = 0;

    char buffer[224];
    std::snprintf(buffer, sizeof(buffer),
                  "seed=%u 地图 %dx%d | 按 1 木材 2 肉类 3 铁矿 0 停工", seed,
                  game.map.width(), game.map.height());
    setMessage(game, buffer, 200);

    // 6) 确定性床位分配 + 初始上行注册到三大群体层并刷新全压。
    refreshHomelessStatus(game, cfg);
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

    // --- 确定性床位同步（⑤ 执行与 ③④ 决策前均以最新住房容量为准）---
    refreshHomelessStatus(game, cfg);

    // --- ③④ 个体感知 + 决策 + 规划目标：全部只读世界 ---
    const bool baseHasFood = game.meat > 0 || game.wheat > 0;
    static const std::vector<tk::Vec2> kEmptyOccupied;
    std::vector<tk::Vec2> planningOccupied;
    planningOccupied.reserve(game.residents.size());
    for (const tk::Resident& r : game.residents) planningOccupied.push_back(r.position());
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        tk::Resident& resident = game.residents[i];
        const bool passiveRole = resident.role() == tk::ResidentRole::Civilian ||
                                 resident.role() == tk::ResidentRole::Soldier;
        if (passiveRole) {
            resident.decide(game.map, game.resources, game.claims,
                            orderForRole(game, resident.role()), game.kingdom.base(), cfg.decision,
                            cfg.resident, kEmptyOccupied, baseHasFood, &game.buildings,
                            &cfg.building);
        } else {
            resident.decide(game.map, game.resources, game.claims,
                            orderForRole(game, resident.role()), game.kingdom.base(), cfg.decision,
                            cfg.resident, collectOtherPositions(planningOccupied, i), baseHasFood,
                            &game.buildings, &cfg.building);
        }
    }

    // --- ⑤ 执行：到这一段才允许改世界；按固定顺序维护实时 occupiedByKingdom ---
    std::vector<tk::Vec2> occupiedByKingdom = planningOccupied;
    std::vector<tk::ActionResult> results;
    results.reserve(game.residents.size());
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        tk::Resident& resident = game.residents[i];
        const bool passiveRole = resident.role() == tk::ResidentRole::Civilian ||
                                 resident.role() == tk::ResidentRole::Soldier;
        if (passiveRole) {
            results.push_back(resident.execute(game.map, game.resources, game.claims, cfg.resident,
                                               game.kingdom.base(), kEmptyOccupied, &game.buildings,
                                               &cfg.building));
        } else {
            results.push_back(resident.execute(game.map, game.resources, game.claims, cfg.resident,
                                               game.kingdom.base(),
                                               collectOtherPositions(occupiedByKingdom, i),
                                               &game.buildings, &cfg.building));
        }
        occupiedByKingdom[i] = resident.position();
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
    int housesCompleted = 0;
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
        if (r.houseConstructed) ++housesCompleted;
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
    game.housesCompletedTotal += housesCompleted;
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
    // 若有住房完工或死亡腾出床位，立即同步 homeless 状态，使 ⑥-2 进食与 ⑥-3 上报看到最新状态。
    refreshHomelessStatus(game, cfg);

    // ⑥-1b 建筑开工核料：按优先级扫描 Planned 建筑（无房危机时住房优先，否则农场优先），
    //      高优先级建筑缺木/缺铁时为其预留材料，避免廉价 1 木住房截胡 6 木农场导致永久饿死。
    int farmsStarted = 0;
    int housesStarted = 0;
    int woodSpent = 0;
    int ironSpent = 0;
    std::string startedIds;
    {
        bool anyHomeless = false;
        for (const tk::Resident& r : game.residents) {
            if (r.isAlive() && r.isHomeless()) {
                anyHomeless = true;
                break;
            }
        }
        std::vector<std::uint64_t> plannedIds;
        for (const tk::Building& b : game.buildings.all()) {
            if (b.status == tk::BuildingStatus::Planned) plannedIds.push_back(b.id);
        }
        std::sort(plannedIds.begin(), plannedIds.end(), [&](std::uint64_t a, std::uint64_t b) {
            const tk::Building* ba = game.buildings.findById(a);
            const tk::Building* bb = game.buildings.findById(b);
            const bool aHouse = ba != nullptr && ba->type == tk::BuildingType::House;
            const bool bHouse = bb != nullptr && bb->type == tk::BuildingType::House;
            if (aHouse != bHouse) return anyHomeless ? (aHouse > bHouse) : (aHouse < bHouse);
            return a < b;
        });
        int reservedWood = 0;
        int reservedIron = 0;
        for (const std::uint64_t id : plannedIds) {
            const tk::Building* b = game.buildings.findById(id);
            if (b == nullptr || b->status != tk::BuildingStatus::Planned) continue;
            const int wCost = b->woodCost(cfg.building);
            const int iCost = b->ironCost(cfg.building);
            if (game.wood - reservedWood < wCost || game.iron - reservedIron < iCost) {
                reservedWood += wCost;
                reservedIron += iCost;
                continue;
            }
            const tk::BuildingType bType = b->type;
            if (game.buildings.startConstruction(id)) {
                game.wood -= wCost;
                game.iron -= iCost;
                woodSpent += wCost;
                ironSpent += iCost;
                if (bType == tk::BuildingType::House) {
                    ++housesStarted;
                } else {
                    ++farmsStarted;
                }
                if (!startedIds.empty()) startedIds += ",";
                startedIds += "#" + std::to_string(id);
            }
        }
        game.farmsStartedTotal += farmsStarted;
        game.housesStartedTotal += housesStarted;
        game.woodSpentTotal += woodSpent;
        game.ironSpentTotal += ironSpent;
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

    // ⑥-6 王国 400 存活人口胜利判定（仅自主演化经济模式触发）。
    if (cfg.kingdom.autonomousEconomy && !game.victory &&
        static_cast<int>(game.residents.size()) >= std::max(1, cfg.kingdom.lv1MaxPopulationCap)) {
        game.victory = true;
        game.victoryTick = game.tick;
        char vmsg[224];
        std::snprintf(vmsg, sizeof(vmsg),
                      "王国胜利! 存活人口 %zu/%d (tick=%llu 房%d 农%d 亡饿%d/房%d)",
                      game.residents.size(), cfg.kingdom.lv1MaxPopulationCap,
                      static_cast<unsigned long long>(game.tick),
                      game.buildings.completedCount(tk::BuildingType::House),
                      game.buildings.completedCount(tk::BuildingType::Farm),
                      game.totalStarveDeaths, game.totalHomelessDeaths);
        setMessage(game, vmsg, 9999);
    }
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
