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

// 待建农场/树场意向与真实在建/待开工建筑同属“未完工建设”：预留工匠不得被调走或撤回。
bool hasUnfinishedKingdomConstruction(const Game& game) {
    return game.kingdom.pendingFarmPlans() > 0 || game.buildings.hasUnderConstruction() ||
           game.buildings.plannedCount(tk::BuildingType::Farm) > 0 ||
           game.buildings.plannedCount(tk::BuildingType::House) > 0 ||
           game.buildings.plannedCount(tk::BuildingType::TreeFarm) > 0 ||
           game.kingdom.pendingTreeFarmPlans() > 0 ||
           game.buildings.underConstructionCount(tk::BuildingType::TreeFarm) > 0;
}

// 所有待建意向的预留矩形（各自独立宽高）：3x3 农场 + 2x3 树场。
std::vector<tk::ReservedRect> reservedIntentRects(const Game& game, const tk::GameConfig& cfg) {
    std::vector<tk::ReservedRect> rects;
    rects.reserve(game.kingdom.pendingFarmSites().size() +
                  game.kingdom.pendingTreeFarmSites().size());
    for (const tk::Vec2& site : game.kingdom.pendingFarmSites()) {
        rects.push_back(tk::ReservedRect{site, cfg.building.farmWidth, cfg.building.farmHeight});
    }
    for (const tk::Vec2& site : game.kingdom.pendingTreeFarmSites()) {
        rects.push_back(tk::ReservedRect{site, cfg.building.treeFarmWidth,
                                         cfg.building.treeFarmHeight});
    }
    return rects;
}

// 为王国新农场意向找一块未被建筑、待建农场或待建树场占用的 3x3 用地。
std::optional<tk::Vec2> findReservedAwareFarmSite(const Game& game, const tk::GameConfig& cfg) {
    return game.buildings.findSiteNearBase(
        game.map, game.kingdom.base(), cfg.building.farmWidth, cfg.building.farmHeight,
        reservedIntentRects(game, cfg));
}

// 为王国新树场意向找一块未被建筑、待建农场或待建树场占用的 2x3 用地。
std::optional<tk::Vec2> findReservedAwareTreeFarmSite(const Game& game, const tk::GameConfig& cfg) {
    return game.buildings.findSiteNearBase(
        game.map, game.kingdom.base(), cfg.building.treeFarmWidth, cfg.building.treeFarmHeight,
        reservedIntentRects(game, cfg));
}

// 已存在的农场工程(规/施/完) + 待建意向：用于手动按键4的工程总量上限。
int totalFarmProjects(const Game& game) {
    return game.buildings.plannedCount(tk::BuildingType::Farm) +
           game.buildings.underConstructionCount(tk::BuildingType::Farm) +
           game.buildings.completedCount(tk::BuildingType::Farm) +
           game.kingdom.pendingFarmPlans();
}

// 树场工程总量（规/施/完 + 待建树场意向）：独立于农场统计，用于按键5上限。
int totalTreeFarmProjects(const Game& game) {
    return game.buildings.plannedCount(tk::BuildingType::TreeFarm) +
           game.buildings.underConstructionCount(tk::BuildingType::TreeFarm) +
           game.buildings.completedCount(tk::BuildingType::TreeFarm) +
           game.kingdom.pendingTreeFarmPlans();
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
    const bool hasUnfinishedBuilding = hasUnfinishedKingdomConstruction(game);

    std::optional<std::size_t> tier0;
    int tier0Dist = -1;
    std::optional<std::size_t> tier1;
    std::optional<std::size_t> tier2;
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        const tk::Resident& r = game.residents[i];
        if (!r.isAlive()) continue;
        if (r.isRoleLocked()) continue;
        if (r.role() == targetRole) continue;
        // 士兵不可逆：绝不作为任何其它职业的 donor；已是士兵者也不重复转职。
        if (r.role() == tk::ResidentRole::Soldier) continue;
        // 猎人严格排除（开局限定特殊职业；非锁职猎人夹具同样不得被强转）。
        if (r.role() == tk::ResidentRole::Hunter) continue;
        if (!base.contains(r.position())) continue;
        if (r.isCarrying()) continue;
        const bool boundFarmer = r.role() == tk::ResidentRole::Farmer &&
                                 game.buildings.findFarmByFarmer(r.id()) != 0;
        // 非征兵目标仍跳过已绑定农民（保持 Round 2/3 既有产线调配规则）。
        if (targetRole != tk::ResidentRole::Soldier && boundFarmer) continue;
        if (r.role() == tk::ResidentRole::Civilian) {
            // 优先选离据点外沿最近的居民（manhattan 到中心降序，平局 id 升序），避免选中内圈居民。
            const int dist = tk::manhattan(r.position(), base.center);
            if (!tier0.has_value() || dist > tier0Dist) {
                tier0 = i;
                tier0Dist = dist;
            }
            continue;
        }
        const bool isIdleRole =
            (r.role() == tk::ResidentRole::Farmer && !boundFarmer) ||
            (r.role() == tk::ResidentRole::Miner && dir.ironPressure <= 0) ||
            (r.role() == tk::ResidentRole::Builder && !hasUnfinishedBuilding) ||
            (r.role() == tk::ResidentRole::Woodcutter && dir.woodPressure <= 0);
        if (isIdleRole) {
            if (!tier1.has_value()) tier1 = i;
        } else if (targetRole == tk::ResidentRole::Farmer ||
                   targetRole == tk::ResidentRole::Soldier) {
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
    const bool hasUnfinishedBuilding = hasUnfinishedKingdomConstruction(game);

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

// v6 Round 6：从世界造物构建轻量只读外廓给士兵群体层（不反向传递 building.h 类型）。
std::vector<tk::SoldierBuildingView> collectSoldierBuildingViews(const Game& game) {
    std::vector<tk::SoldierBuildingView> views;
    views.reserve(game.buildings.all().size());
    for (const tk::Building& b : game.buildings.all()) {
        tk::SoldierBuildingView view;
        view.id = b.id;
        view.origin = b.origin;
        view.width = b.width;
        view.height = b.height;
        view.workBuilding =
            (b.type == tk::BuildingType::Farm || b.type == tk::BuildingType::TreeFarm);
        view.solid = (b.status != tk::BuildingStatus::Planned);
        views.push_back(view);
    }
    return views;
}

// 内核 ⑥-2b 权威补粮：库存扣减与计数全部经引用 game.wheat/game.meat 落盘。
int kernelSoldierResupply(Game& game, const tk::GameConfig& cfg, tk::Resident& soldier,
                          int target) {
    return soldier.resupplyFromStock(game.wheat, game.meat, game.wheatEatenTotal,
                                     game.meatEatenTotal, target, cfg.resident);
}

// 士兵群体层分派最新任务并回填个体（仅在据点内转化或补粮结算完成时调用）。
void assignSoldierMissionFromGroup(Game& game, const tk::GameConfig& cfg,
                                   tk::Resident& soldier) {
    const std::vector<tk::SoldierBuildingView> views = collectSoldierBuildingViews(game);
    const tk::SoldierAssignment assignment = game.group.buildSoldierAssignment(
        soldier.id(), game.map, game.kingdom.base(), views, cfg.group, cfg.resident);
    soldier.applySoldierAssignment(assignment);
}

// 按已领取路线的 routeTicks 计算补粮目标 need=min(100, ceil(routeTicks / ticksPerFoodPoint))。
int soldierResupplyTargetForRoute(const tk::GameConfig& cfg, const tk::Resident& soldier) {
    const int per = std::max(1, cfg.resident.soldierTicksPerFoodPoint());
    const int cap = std::max(0, cfg.resident.soldierFoodPouchCap);
    const long long route = std::max(0, soldier.patrolRouteTicks());
    const long long need = (route + per - 1) / per;
    return static_cast<int>(std::min<long long>(cap, need));
}

void refreshSoldierGroupReport(Game& game, const tk::GameConfig& cfg, const tk::Resident& soldier) {
    game.group.updateSoldierStatus(soldier.makeMemberReport(
        cfg.resident, game.kingdom.base().contains(soldier.position()), /*boundToFarm=*/false));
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
        tk::Resident& resident = game.residents[order[rank]];
        if (static_cast<int>(rank) < cap) {
            resident.setHomeless(false);
        } else if (resident.role() == tk::ResidentRole::Soldier) {
            // v6 Round 6 §1.6 方案 B：士兵计入人口并占前 cap 个床位；超容时轮到士兵豁免 homeless。
            resident.setHomeless(false);
        } else {
            resident.setHomeless(true);
        }
    }
}

// ---------------------------------------------------------------------------
// 造物摧毁的调用侧衔接约定（v6 Round 1）：
//   本轮只在 BuildingField 提供 damageBuilding / removeBuilding 底座，尚无怪物触发；
//   这里不新增怪物或修复逻辑，也不改七段顺序。未来任何摧毁农场/住房的调用方须：
//   1) 调用 game.claims.release(TargetKey::building(id))，清理指向该造物的认领；
//   2) House 被毁后调用 refreshHomelessStatus(game, cfg)：总住房容量已下降，让超容居民转 homeless；
//   3) 绑定农民随 erase 自然解除（findFarmByFarmer 返回 0），无需手工 unassignFarmer。
// ---------------------------------------------------------------------------

// ⑥-3（以及开局初始化）：据点内居民向所属群体层递交 MemberReport -> 群体层压缩为 O(1) 摘要 ->
// 王国消费定长摘要刷新 6 路压力（粮/木/铁/建造/农耕/防御）。
void reportBaseResidentsAndRefresh(Game& game, const tk::GameConfig& cfg) {
    const tk::KingdomBase& base = game.kingdom.base();
    game.group.setWorldTick(game.tick);
    for (tk::Resident& resident : game.residents) {
        if (!resident.isAlive()) continue;
        if (resident.role() == tk::ResidentRole::Soldier) continue;  // 士兵群体层实时状态单独同步
        if (base.contains(resident.position())) {
            const bool boundToFarm =
                (resident.role() == tk::ResidentRole::Farmer) &&
                (game.buildings.findFarmByFarmer(resident.id()) != 0);
            const bool hadPendingInjury = resident.hasPendingInjuryReport();
            game.group.receiveMemberReport(
                resident.makeMemberReport(cfg.resident, /*insideBase=*/true, boundToFarm));
            // 受击坐标已随本次 MemberReport 送达士兵/工人群体层并换算出区域权重 -> 确认消费，
            // 避免据点内每 tick 重复计权重；王国层从不接触坐标/区域。
            if (hadPendingInjury) resident.acknowledgeInjuryReport();
        }
    }
    // 士兵群体层实时可见每名士兵（含野外）的 SoldierState/生理摘要（无心灵感应仅限本群体内部）。
    for (const tk::Resident& resident : game.residents) {
        if (!resident.isAlive() || resident.role() != tk::ResidentRole::Soldier) continue;
        game.group.updateSoldierStatus(resident.makeMemberReport(
            cfg.resident, base.contains(resident.position()), /*boundToFarm=*/false));
    }
    // v6 Round 5：先按近期战损窗口裁剪过期死亡记录与造物战损记录，再做本 tick 的 O(1) 聚合，
    // 最后由王国层统一刷新 defensePressure（只计战斗阵亡 + 造物受损/被毁；饿死/无家可归死绝不计入）。
    // 开局 tick=0 空窗口 -> 防御压力 0；超过 casualtyWindowTicks 无新战损 -> 裁剪后自动衰减回 0。
    game.group.pruneCasualties(game.tick, cfg.kingdom.casualtyWindowTicks);
    game.kingdom.pruneCombatLosses(game.tick, cfg.kingdom.casualtyWindowTicks);
    const tk::ThreeGroupSummaries summaries = game.group.summarize(cfg.kingdom, cfg.resident);
    game.kingdom.refreshFoodPressure(game.meat, game.wheat, summaries.civilians, summaries.workers,
                                     summaries.soldiers, cfg.kingdom, cfg.resident);
    game.kingdom.refreshWoodPressure(
        game.wood,
        game.buildings.plannedWoodRequired(cfg.building) +
            game.kingdom.pendingFarmWoodRequired(cfg.building) +
            game.kingdom.pendingTreeFarmWoodRequired(cfg.building) +
            game.buildings.repairWoodRequired(cfg.building),
        cfg.kingdom);
    game.kingdom.refreshIronPressure(
        game.iron,
        game.buildings.plannedIronRequired(cfg.building) +
            game.kingdom.pendingFarmIronRequired(cfg.building) +
            game.buildings.repairIronRequired(cfg.building),
        cfg.kingdom);
    game.kingdom.refreshBuildAndFarmPressure(game.buildings.hasUnderConstruction(),
                                             game.buildings.hasFarmWork(),
                                             game.kingdom.directive().foodPressure,
                                             game.buildings.maxBuildingDamageRatio());
    // 防御压力只依赖「已裁剪的近期窗口 + 三群体 O(1) recentCombatDeaths」；放在最后权威落定。
    game.kingdom.refreshDefensePressure(summaries, cfg.kingdom);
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
    facts.hasAvailableFarmSite = findReservedAwareFarmSite(game, cfg).has_value();
    facts.hasAvailableHouseSite = buildings.findHouseSite(game.map, base).has_value();
    facts.damagedBuildings = buildings.damagedBuildingCount();
    // v6 Round 5：宏观战损与士兵阵亡事实（全 O(1) 标量；供 AssignSoldier 动态竞争）。
    facts.recentBuildingDamageHp = game.kingdom.recentBuildingDamageHp();
    facts.recentBuildingsDestroyed = game.kingdom.recentBuildingsDestroyed();
    facts.totalSoldierDeaths = game.totalSoldierDeaths;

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
                                            newId, /*roleLocked=*/false, cfg.combat);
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
            // 不直接生成农场实体：只登记一条待建意向，计入规划计数并同时抬高木压与铁压；
            // ⑥-1b 真正备齐并一次性扣除 farmWoodCost 木 + farmIronCost 铁（默认 10 木 + 10 铁）时，
            // 才在地图上生成农场并同刻开工。
            const std::optional<tk::Vec2> site = findReservedAwareFarmSite(game, cfg);
            if (site.has_value()) {
                game.kingdom.addPendingFarmPlan(*site);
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
            if (donor.reassignRole(targetRole, cfg.resident, game.claims, &game.buildings,
                                   cfg.combat)) {
                game.wood -= cost.wood;
                game.iron -= cost.iron;
                game.equipWoodSpentTotal += cost.wood;
                game.equipIronSpentTotal += cost.iron;
                donor.syncHeldOrder(orderForRole(game, targetRole));
                game.group.receiveMemberReport(donor.makeMemberReport(
                    cfg.resident, /*insideBase=*/true, /*boundToFarm=*/false));
                if (targetRole == tk::ResidentRole::Soldier) {
                    // §1.1：转化当刻立即领取士兵群体层分派的 SoldierAssignment，并按路线耗时 need
                    // 在据点内尝试一次初始随身补粮（粮仓空补 0 也照常出动，不阻止转化）。
                    assignSoldierMissionFromGroup(game, cfg, donor);
                    const int target = soldierResupplyTargetForRoute(cfg, donor);
                    const int added = kernelSoldierResupply(game, cfg, donor, target);
                    donor.finishSoldierResupply(added);
                    refreshSoldierGroupReport(game, cfg, donor);
                }
                ++game.totalRoleReassignments;
            }
            break;
        }
        case tk::KingdomActionKind::DismissToCivilian: {
            const std::optional<std::size_t> idx = findDismissCandidate(game);
            if (!idx.has_value()) break;
            tk::Resident& worker = game.residents[*idx];
            if (worker.reassignRole(tk::ResidentRole::Civilian, cfg.resident, game.claims,
                                    &game.buildings, cfg.combat)) {
                worker.syncHeldOrder(game.civilianOrder);
                game.group.receiveMemberReport(worker.makeMemberReport(
                    cfg.resident, /*insideBase=*/true, /*boundToFarm=*/false));
                ++game.totalRoleReassignments;
                ++game.totalDismissals;
            }
            break;
        }
    }

    // 无论执行了规划（含新增待建农场意向）、扣费转职还是因装备买不起触发受阻催料，
    // 都在同 tick 立即按「Planned 建筑 + 待建农场意向」刷新木/铁自动压力。
    game.kingdom.refreshWoodPressure(
        game.wood,
        game.buildings.plannedWoodRequired(cfg.building) +
            game.kingdom.pendingFarmWoodRequired(cfg.building) +
            game.kingdom.pendingTreeFarmWoodRequired(cfg.building) +
            game.buildings.repairWoodRequired(cfg.building),
        cfg.kingdom);
    game.kingdom.refreshIronPressure(
        game.iron,
        game.buildings.plannedIronRequired(cfg.building) +
            game.kingdom.pendingFarmIronRequired(cfg.building) +
            game.buildings.repairIronRequired(cfg.building),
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
    game.group.configureHazards(game.map.width(), game.map.height(), cfg.group);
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
    // v6 Round 5：开局默认士兵数 soldierCount = 0（§6.2 暂定）；显式配置 >0 时按此生成 Soldier。
    for (int i = 0; i < std::max(0, cfg.kingdom.soldierCount); ++i)
        roles.push_back(tk::ResidentRole::Soldier);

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
                                    static_cast<std::uint64_t>(i + 1), /*roleLocked=*/true,
                                    cfg.combat);
    }
    game.nextResidentId = static_cast<std::uint64_t>(game.residents.size()) + 1;

    // 5) 控制器复位：无需求 -> 全部 Standby（beta=1.0）。
    syncGroupOrders(game, cfg);

    game.wood = 0;
    game.meat = 0;
    game.iron = 0;
    game.wheat = 0;
    game.buildings = tk::BuildingField{};
    game.monsters = tk::MonsterField{};
    game.meatDeliveredTotal = 0;
    game.meatEatenTotal = 0;
    game.woodDeliveredTotal = 0;
    game.woodSpentTotal = 0;
    game.ironSpentTotal = 0;
    game.wheatDeliveredTotal = 0;
    game.wheatEatenTotal = 0;
    game.farmsStartedTotal = 0;
    game.farmsCompletedTotal = 0;
    game.treeFarmsStartedTotal = 0;
    game.treeFarmsCompletedTotal = 0;
    game.repairsAppliedTotal = 0;
    game.repairHpRestoredTotal = 0;
    game.repairsCompletedTotal = 0;
    game.monstersSpawnedTotal = 0;
    game.monstersKilledTotal = 0;
    game.combatResidentDeathsTotal = 0;
    game.buildingsDestroyedByMonstersTotal = 0;
    game.totalSoldierDeaths = 0;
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
    // v6 Round 6：显式配置的首发士兵（默认 0）在开局即领取士兵群体层任务并尝试一次初始补粮。
    for (tk::Resident& resident : game.residents) {
        if (resident.role() != tk::ResidentRole::Soldier) continue;
        assignSoldierMissionFromGroup(game, cfg, resident);
        const int target = soldierResupplyTargetForRoute(cfg, resident);
        const int added = kernelSoldierResupply(game, cfg, resident, target);
        resident.finishSoldierResupply(added);
        refreshSoldierGroupReport(game, cfg, resident);
    }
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
        const std::optional<tk::Vec2> site = findReservedAwareFarmSite(game, cfg);
        if (totalFarmProjects(game) >= std::max(0, cfg.kingdom.maxFarmsCap)) {
            setMessage(game, "农场工程数已达上限（含待建意向）");
        } else if (!site.has_value()) {
            setMessage(game, "无法规划农场：据点外围没有合法的 3x3 空地");
        } else {
            // 与自治经济共用「待建意向」：不立农场实体，攒够并一次性扣除 10 木 + 10 铁后
            // 由 ⑥-1b 生成并开工；立项即同时刷新木压与铁压两路自动压力。
            game.kingdom.addPendingFarmPlan(*site);
            game.kingdom.refreshWoodPressure(
                game.wood,
                game.buildings.plannedWoodRequired(cfg.building) +
                    game.kingdom.pendingFarmWoodRequired(cfg.building) +
                    game.kingdom.pendingTreeFarmWoodRequired(cfg.building) +
                    game.buildings.repairWoodRequired(cfg.building),
                cfg.kingdom);
            game.kingdom.refreshIronPressure(
                game.iron,
                game.buildings.plannedIronRequired(cfg.building) +
                    game.kingdom.pendingFarmIronRequired(cfg.building) +
                    game.buildings.repairIronRequired(cfg.building),
                cfg.kingdom);
            char planMsg[192];
            std::snprintf(planMsg, sizeof(planMsg),
                          "农场立项: 待建意向%d 需木%d 需铁%d | 自动催木压力%d 催铁压力%d",
                          game.kingdom.pendingFarmPlans(),
                          game.kingdom.pendingFarmWoodRequired(cfg.building),
                          game.kingdom.pendingFarmIronRequired(cfg.building),
                          game.kingdom.directive().woodPressure,
                          game.kingdom.directive().ironPressure);
            setMessage(game, planMsg);
        }
    }
    if (in.demandTreeFarm) {
        const std::optional<tk::Vec2> site = findReservedAwareTreeFarmSite(game, cfg);
        if (totalTreeFarmProjects(game) >= std::max(0, cfg.kingdom.maxTreeFarmsCap)) {
            setMessage(game, "树场工程数已达上限（含待建意向）");
        } else if (!site.has_value()) {
            setMessage(game, "无法规划树场：据点外围没有合法的 2x3 空地");
        } else {
            // 树场与农场共用“待建意向”模型：按 2x3 预留选址（同时避开 3x3 农场意向），
            // 只计入木压（20 木/座，不产生铁压）；⑥-1b 备齐 20 木才生成实体并开工。
            game.kingdom.addPendingTreeFarmPlan(*site);
            game.kingdom.refreshWoodPressure(
                game.wood,
                game.buildings.plannedWoodRequired(cfg.building) +
                    game.kingdom.pendingFarmWoodRequired(cfg.building) +
                    game.kingdom.pendingTreeFarmWoodRequired(cfg.building) +
                    game.buildings.repairWoodRequired(cfg.building),
                cfg.kingdom);
            game.kingdom.refreshIronPressure(
                game.iron,
                game.buildings.plannedIronRequired(cfg.building) +
                    game.kingdom.pendingFarmIronRequired(cfg.building) +
                    game.buildings.repairIronRequired(cfg.building),
                cfg.kingdom);
            char planMsg[192];
            std::snprintf(planMsg, sizeof(planMsg),
                          "树场立项: 待建意向%d 需木%d | 自动催木压力%d",
                          game.kingdom.pendingTreeFarmPlans(),
                          game.kingdom.pendingTreeFarmWoodRequired(cfg.building),
                          game.kingdom.directive().woodPressure);
            setMessage(game, planMsg);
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
        // v6 Round 6：士兵走独立三态管线（Alert/Combat/Resupply），不参与通用四态效用打分。
        if (resident.role() == tk::ResidentRole::Soldier) continue;
        const bool passiveRole = resident.role() == tk::ResidentRole::Civilian;
        if (passiveRole) {
            resident.decide(game.map, game.resources, game.claims,
                             orderForRole(game, resident.role()), game.kingdom.base(), cfg.decision,
                            cfg.resident, kEmptyOccupied, baseHasFood, &game.buildings,
                            &cfg.building, game.wood, game.iron);
        } else {
            resident.decide(game.map, game.resources, game.claims,
                            orderForRole(game, resident.role()), game.kingdom.base(), cfg.decision,
                            cfg.resident, collectOtherPositions(planningOccupied, i), baseHasFood,
                            &game.buildings, &cfg.building, game.wood, game.iron);
        }
    }

    // --- ⑤ 执行：到这一段才允许改世界；按固定顺序维护实时 occupiedByKingdom ---
    // v6 Round 4：居民先执行；居民看到的是本 tick 开始时怪物层的只读快照。
    // 唯一随机源仍只有 game.rng：怪物刷新/游走只由 MonsterField 消费传入的 game.rng。
    std::vector<tk::MonsterSnapshot> monsterSnapshots;
    monsterSnapshots.reserve(game.monsters.size());
    for (const tk::Monster& monster : game.monsters.all()) {
        monsterSnapshots.push_back(tk::MonsterSnapshot{monster.id, monster.position});
    }
    std::vector<tk::Vec2> occupiedByKingdom = planningOccupied;
    std::vector<tk::ActionResult> results;
    results.reserve(game.residents.size());
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        tk::Resident& resident = game.residents[i];
        // v6 Round 6 §1.2：士兵与工人同级占格互斥，不再享受 passiveRole 豁免。
        const bool passiveRole = resident.role() == tk::ResidentRole::Civilian;
        if (passiveRole) {
            results.push_back(resident.execute(game.map, game.resources, game.claims, cfg.resident,
                                               game.kingdom.base(), kEmptyOccupied, &game.buildings,
                                               &cfg.building, &monsterSnapshots, cfg.combat,
                                               baseHasFood));
        } else {
            results.push_back(resident.execute(game.map, game.resources, game.claims, cfg.resident,
                                               game.kingdom.base(),
                                               collectOtherPositions(occupiedByKingdom, i),
                                               &game.buildings, &cfg.building, &monsterSnapshots,
                                               cfg.combat, baseHasFood));
        }
        occupiedByKingdom[i] = resident.position();
    }

    // v6 Round 4：居民执行完毕后，怪物层按 id 升序执行 stepAll（冷却递减 -> 3x3 检测 ->
    // 追击/攻击或脱战游走），只产出攻击申报 monsterActions；伤害落盘唯一权威在 ⑥。
    // 居民目标快照 = 居民 ⑤ 走完后的存活位置（hp>0）；死亡/垂死者不作为目标。
    std::vector<tk::MonsterTargetResident> monsterTargets;
    monsterTargets.reserve(game.residents.size());
    for (const tk::Resident& resident : game.residents) {
        if (!resident.isAlive()) continue;
        monsterTargets.push_back(tk::MonsterTargetResident{resident.id(), resident.position()});
    }
    std::vector<tk::MonsterAction> monsterActions;
    game.monsters.stepAll(game.map, game.buildings, monsterTargets, cfg.monster, game.rng,
                          monsterActions);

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
    int treeFarmsCompleted = 0;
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
        if (r.treeFarmConstructed) ++treeFarmsCompleted;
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
    game.treeFarmsCompletedTotal += treeFarmsCompleted;
    game.cropsSowedTotal += cropsSowed;
    game.cropsHarvestedTotal += cropsHarvested;

    // ---- v6 Round 4：⑥-1a 战斗结算（统一攻击模块；伤害落盘唯一权威）----
    // 出招同步规则：居民与怪物都在 ⑤ 基于当 tick 的存活状态出招/申报；⑥ 按固定顺序落盘：
    //   (1) 先按居民 id 升序结算 results[i].attackMonsterId -> MonsterField::damageMonster；
    //       击杀立即移除（无掉落），monstersKilledTotal++。
    //   (2) 再按怪物 id 升序结算 monsterActions（即使该怪物在 (1) 已被击杀，其 ⑤ 已出招的
    //       申报仍然生效——出招瞬间双方均存活即互换伤害，不产生 ID 顺序导致的单边无敌偏差）。
    //   (3) 对造物伤害 -> BuildingField::damageBuilding；摧毁即释放认领、累计观测、
    //       若被毁的是 House 立刻 refreshHomelessStatus 让超容居民转 homeless。
    // 居民被怪物打到 hp<=0 时只做标记，紧接着的 ⑥-1a 原子清理与饿死/无房死完全同一套路径。
    // v6 Round 5：本 tick 的战斗事实同时收集为只读事件账本，供 ⑥ 末尾生成战损消息（不进决策/指纹）。
    std::vector<char> combatKilled(game.residents.size(), 0);
    std::vector<std::uint64_t> monsterKillIds;        // 本 tick 被居民击杀的怪物 id（按居民 id 顺序）
    struct CombatBuildingEvent {
        std::uint64_t id = 0;
        tk::BuildingType type = tk::BuildingType::Farm;
        int damageHp = 0;
        bool destroyed = false;
    };
    std::vector<CombatBuildingEvent> buildingCombatEvents;  // 本 tick 怪物对造物的真实伤害（按怪物 id）
    std::vector<std::uint64_t> slainResidentIds;            // 本 tick 被怪物击杀的居民 id（⑥-1a 填充）
    {
        // (1) 居民 -> 怪物：按居民 id 升序。
        std::vector<std::size_t> attackerIdx;
        for (std::size_t i = 0; i < results.size(); ++i) {
            if (results[i].attackMonsterId != 0 && results[i].attackMonsterDamage > 0) {
                attackerIdx.push_back(i);
            }
        }
        std::sort(attackerIdx.begin(), attackerIdx.end(), [&game](std::size_t a, std::size_t b) {
            return game.residents[a].id() < game.residents[b].id();
        });
        for (const std::size_t i : attackerIdx) {
            if (i >= game.residents.size() || !game.residents[i].isAlive()) continue;
            if (game.monsters.damageMonster(results[i].attackMonsterId,
                                            results[i].attackMonsterDamage)) {
                ++game.monstersKilledTotal;
                monsterKillIds.push_back(results[i].attackMonsterId);
            }
        }

        // (2) 怪物 -> 居民/造物：按怪物 id 升序。stepAll 已按 id 升序产出，这里再稳定排序防御。
        std::stable_sort(monsterActions.begin(), monsterActions.end(),
                         [](const tk::MonsterAction& a, const tk::MonsterAction& b) {
                             return a.monsterId < b.monsterId;
                         });
        for (const tk::MonsterAction& action : monsterActions) {
            if (action.damage <= 0) continue;
            if (action.targetKind == tk::MonsterTargetKind::Resident) {
                std::size_t targetIdx = game.residents.size();
                for (std::size_t i = 0; i < game.residents.size(); ++i) {
                    if (game.residents[i].id() == action.targetId) {
                        targetIdx = i;
                        break;
                    }
                }
                // 目标在 ⑤ 之后到结算前已死（如同 tick 饿死/先被其它怪物打死）则不再吃伤害。
                if (targetIdx >= game.residents.size()) continue;
                if (!game.residents[targetIdx].isAlive()) continue;
                const int dealt = game.residents[targetIdx].applyCombatDamage(action.damage);
                // v6 Round 6 §6.3：工人受怪物攻击真实受伤（掉血）时记录最近受击坐标，
                // 回据点上报时由群体层换算区域风险权重 +1（王国层不读坐标）。
                if (dealt > 0 && game.residents[targetIdx].role() != tk::ResidentRole::Soldier) {
                    game.residents[targetIdx].recordCombatInjury();
                }
                if (game.residents[targetIdx].hp() <= 0) combatKilled[targetIdx] = 1;
            } else if (action.targetKind == tk::MonsterTargetKind::Building) {
                const tk::Building* target = game.buildings.findById(action.targetId);
                if (target == nullptr || target->status == tk::BuildingStatus::Planned ||
                    target->hp <= 0) {
                    continue;
                }
                const tk::BuildingDestroyResult destroyed = game.buildings.damageBuilding(
                    action.targetId, action.damage, cfg.building);
                if (!destroyed.existed) continue;
                // v6 Round 5：只要怪物对造物造成真实伤害（掉血 >0 或直接摧毁）就登记进王国近期战损窗口；
                // 只受伤未摧毁同样必然计入 defensePressure（§6.1：造物被毁 + 造物受到伤害必然计入战损信号）。
                if (destroyed.damageDealt > 0 || destroyed.destroyed) {
                    game.kingdom.recordBuildingCombatLoss(game.tick, destroyed.damageDealt,
                                                           destroyed.destroyed);
                    buildingCombatEvents.push_back(CombatBuildingEvent{
                        action.targetId, destroyed.type, destroyed.damageDealt, destroyed.destroyed});
                }
                if (!destroyed.destroyed) continue;
                // 造物摧毁调用侧衔接（v6 Round 1 约定）：释放认领；住房容量下降立即重算 homeless。
                // Farm/TreeFarm 被 erase 后绑定农民自然解绑（findFarmByFarmer 返回 0，下 tick 自动放弃）。
                game.claims.release(tk::TargetKey::building(action.targetId));
                ++game.buildingsDestroyedByMonstersTotal;
                if (destroyed.type == tk::BuildingType::House) {
                    refreshHomelessStatus(game, cfg);
                }
            }
        }
    }

    // ⑥-1a 死亡原子清理（v5 全员平等，含初始 4 元老）：
    //      hp <= 0 立即释放一切认领、解绑农田、清除群体上报并从世界移除（保持其余成员相对顺序）。
    // v6 Round 4：被怪物打死的居民走同一套原子清理，计入 combatResidentDeathsTotal，
    //      绝不计入 totalStarveDeaths / totalHomelessDeaths（死因互斥）。
    // v6 Round 5：按真实死因调用带死因的 onMemberDied（Combat/Homeless/Starve），供群体层 O(1) 近期窗口
    //      区分上报；每次 Soldier 死亡累计 totalSoldierDeaths（纯观测，供王国补兵判断）。
    {
        std::size_t write = 0;
        for (std::size_t read = 0; read < game.residents.size(); ++read) {
            const tk::Resident& r = game.residents[read];
            if (!r.isAlive()) {
                const tk::ResidentRole deadRole = r.role();
                const std::uint64_t deadId = r.id();
                const tk::Vec2 deathPos = r.position();
                tk::DeathCause cause = tk::DeathCause::Starve;
                if (combatKilled[read] != 0) {
                    cause = tk::DeathCause::Combat;
                } else if (results[read].tookHomelessDamage) {
                    cause = tk::DeathCause::Homeless;
                }
                game.claims.releaseByOwner(r.id());
                game.buildings.unassignFarmer(r.id());
                game.group.onMemberDied(deadId, game.tick, tk::groupOf(deadRole), cause);
                // v6 Round 6 §6.3：工人（Worker 群体）战斗阵亡 -> 死亡位置所在区域危险权重 +3
                // （非心灵感应死亡汇报通道：只向士兵群体层登记 zoneId/权重，绝不进王国层）。
                if (cause == tk::DeathCause::Combat &&
                    tk::groupOf(deadRole) == tk::GroupKind::Worker) {
                    const int deathZone = tk::KingdomGroup::zoneIdFor(
                        deathPos, game.map.width(), game.map.height(), cfg.group);
                    game.group.recordWorkerHazard(game.tick, deathZone,
                                                  cfg.group.workerDeathHazardWeight);
                }
                if (cause == tk::DeathCause::Combat) {
                    ++game.combatResidentDeathsTotal;
                    slainResidentIds.push_back(deadId);
                } else if (cause == tk::DeathCause::Homeless) {
                    ++game.totalHomelessDeaths;
                } else {
                    ++game.totalStarveDeaths;
                }
                if (deadRole == tk::ResidentRole::Soldier) ++game.totalSoldierDeaths;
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

    // ⑥-1b 建筑开工核料：按优先级扫描 Planned 建筑（无房危机时住房优先，否则农场优先）与待建农场/树场意向，
    //      高优先级项目缺木或缺铁时同时为其预留木料与铁料，避免廉价 1 木 + 1 铁住房截胡
    //      10 木 + 10 铁的农场导致永久饿死。树场意向独立扣 20 木（0 铁），按预留 2x3 选址原子落地。
    int farmsStarted = 0;
    int housesStarted = 0;
    int treeFarmsStarted = 0;
    int woodSpent = 0;
    int ironSpent = 0;
    int treeFarmWoodSpent = 0;
    std::string startedIds;
    std::string treeFarmStartedIds;
    {
        bool anyHomeless = false;
        for (const tk::Resident& r : game.residents) {
            if (r.isAlive() && r.isHomeless()) {
                anyHomeless = true;
                break;
            }
        }
        // 计划工作项：既有 Planned 建筑 + 待建农场意向 + 待建树场意向。意向不是建筑实体：
        // 只有轮到它且所需材料都够时，才在本次结算内「一次性扣料 -> 生成对应造物 -> 同刻开工」；
        // 缺料时不扣任何料、不生成实体、不消费意向，并把需求累计进预留。
        struct PlannedWork {
            enum class Kind { Building = 0, PendingFarm = 1, PendingTreeFarm = 2 };
            Kind kind = Kind::Building;
            std::uint64_t id = 0;
            tk::Vec2 reservedSite{};  // 仅待建意向：立项时预留的 origin
            int order = 0;            // 仅 PendingTreeFarm：保证同 tick 多份意向按立项顺序 FIFO 消费
        };
        std::vector<PlannedWork> works;
        for (const tk::Building& b : game.buildings.all()) {
            if (b.status == tk::BuildingStatus::Planned) {
                works.push_back(PlannedWork{PlannedWork::Kind::Building, b.id});
            }
        }
        for (const tk::Vec2& site : game.kingdom.pendingFarmSites()) {
            works.push_back(PlannedWork{PlannedWork::Kind::PendingFarm, 0, site});
        }
        int treeOrder = 0;
        for (const tk::Vec2& site : game.kingdom.pendingTreeFarmSites()) {
            works.push_back(PlannedWork{PlannedWork::Kind::PendingTreeFarm, 0, site, treeOrder++});
        }
        const auto workIsHouse = [&](const PlannedWork& w) {
            if (w.kind != PlannedWork::Kind::Building) return false;
            const tk::Building* b = game.buildings.findById(w.id);
            return b != nullptr && b->type == tk::BuildingType::House;
        };
        std::sort(works.begin(), works.end(), [&](const PlannedWork& a, const PlannedWork& b) {
            const bool aHouse = workIsHouse(a);
            const bool bHouse = workIsHouse(b);
            if (aHouse != bHouse) return anyHomeless ? (aHouse > bHouse) : (aHouse < bHouse);
            if (a.kind != b.kind) return a.kind < b.kind;  // 已落地实体 -> 待建农场 -> 待建树场
            if (a.kind == PlannedWork::Kind::Building && a.id != b.id) return a.id < b.id;
            if (a.kind == PlannedWork::Kind::PendingTreeFarm && a.order != b.order) {
                return a.order < b.order;
            }
            return false;
        });
        int reservedWood = 0;
        int reservedIron = 0;
        for (const PlannedWork& work : works) {
            int wCost = 0;
            int iCost = 0;
            tk::BuildingType bType = tk::BuildingType::Farm;
            if (work.kind == PlannedWork::Kind::PendingFarm) {
                wCost = std::max(0, cfg.building.farmWoodCost);
                iCost = std::max(0, cfg.building.farmIronCost);
            } else if (work.kind == PlannedWork::Kind::PendingTreeFarm) {
                wCost = std::max(0, cfg.building.treeFarmWoodCost);
                iCost = 0;  // 树场不耗铁
                bType = tk::BuildingType::TreeFarm;
            } else {
                const tk::Building* b = game.buildings.findById(work.id);
                if (b == nullptr || b->status != tk::BuildingStatus::Planned) continue;
                wCost = b->woodCost(cfg.building);
                iCost = b->ironCost(cfg.building);
                bType = b->type;
            }
            // 仅对真正需要的材料做缺口预留判定：零耗材不因其它项目预留而产生负库存误判。
            const bool woodShort = wCost > 0 && game.wood - reservedWood < wCost;
            const bool ironShort = iCost > 0 && game.iron - reservedIron < iCost;
            if (woodShort || ironShort) {
                reservedWood += wCost;
                reservedIron += iCost;
                continue;
            }
            if (work.kind == PlannedWork::Kind::PendingFarm) {
                if (game.kingdom.pendingFarmPlans() <= 0) continue;
                // 选址在立项时已预留：直接使用 work.reservedSite，无需也不会重新找地
                // （避免多份意向重复占同一块地形成幽灵意向）。
                // 木铁齐备：先一次性扣足 wCost 木 + iCost 铁（扣料计数同步累加），再按预留选址
                // 生成农场实体并同刻开工；正常路径下外面看到的只会是 UnderConstruction。
                game.wood -= wCost;
                game.iron -= iCost;
                woodSpent += wCost;
                ironSpent += iCost;
                const std::uint64_t farmId =
                    game.buildings.planBuilding(tk::BuildingType::Farm, work.reservedSite, cfg.building);
                if (!game.buildings.startConstruction(farmId)) {
                    // 防御性回滚：新生成 Planned 农场开工必然成功，此分支正常不可达。
                    // 失败时同时退还木与铁并回退计数，再移除刚生成的 Planned 实体，使失败真正原子；
                    // 意向尚未 consumePendingFarmPlan，原样保留待下次核料。
                    (void)game.buildings.removeBuilding(farmId);
                    game.wood += wCost;
                    game.iron += iCost;
                    woodSpent -= wCost;
                    ironSpent -= iCost;
                    continue;
                }
                game.kingdom.consumePendingFarmPlan();
                ++farmsStarted;
                if (!startedIds.empty()) startedIds += ",";
                startedIds += "#" + std::to_string(farmId);
                continue;
            }
            if (work.kind == PlannedWork::Kind::PendingTreeFarm) {
                if (game.kingdom.pendingTreeFarmPlans() <= 0) continue;
                // 备齐 20 木才一次性原子扣木 -> 按预留 2x3 选址生成 TreeFarm -> 同刻开工；
                // 不扣铁、不消费未备齐意向；失败分支完整退还已扣 20 木并移除新建实体。
                game.wood -= wCost;
                woodSpent += wCost;
                treeFarmWoodSpent += wCost;
                const std::uint64_t treeFarmId = game.buildings.planBuilding(
                    tk::BuildingType::TreeFarm, work.reservedSite, cfg.building);
                if (!game.buildings.startConstruction(treeFarmId)) {
                    (void)game.buildings.removeBuilding(treeFarmId);
                    game.wood += wCost;
                    woodSpent -= wCost;
                    treeFarmWoodSpent -= wCost;
                    continue;
                }
                game.kingdom.consumePendingTreeFarmPlan();
                ++treeFarmsStarted;
                if (!treeFarmStartedIds.empty()) treeFarmStartedIds += ",";
                treeFarmStartedIds += "#" + std::to_string(treeFarmId);
                continue;
            }
            if (game.buildings.startConstruction(work.id)) {
                game.wood -= wCost;
                game.iron -= iCost;
                woodSpent += wCost;
                ironSpent += iCost;
                if (bType == tk::BuildingType::House) {
                    ++housesStarted;
                } else if (bType == tk::BuildingType::TreeFarm) {
                    ++treeFarmsStarted;
                    if (!treeFarmStartedIds.empty()) treeFarmStartedIds += ",";
                    treeFarmStartedIds += "#" + std::to_string(work.id);
                } else {
                    ++farmsStarted;
                    if (!startedIds.empty()) startedIds += ",";
                    startedIds += "#" + std::to_string(work.id);
                }
            }
        }
        game.farmsStartedTotal += farmsStarted;
        game.treeFarmsStartedTotal += treeFarmsStarted;
        game.housesStartedTotal += housesStarted;
        game.woodSpentTotal += woodSpent;
        game.ironSpentTotal += ironSpent;
    }

    // ⑥-1c 工匠修复落盘（v6 Round 3）：按居民顺序处理 ⑤ 的修复申报；唯一权威口径来自
    // BuildingField::quoteRepairTick。只有申报非 0 且造物仍存活、非 Planned、仍受损才可能修；
    // 扣料与 repairBuilding 在同一原子步骤内完成，材料不足则本 tick 不修（0 HP / 0 扣料）。
    int repairsApplied = 0;
    int repairHpRestored = 0;
    int repairWoodSpent = 0;
    int repairIronSpent = 0;
    int repairsCompleted = 0;
    std::string repairedFullIds;
    std::vector<std::size_t> repairRequesters;
    for (std::size_t i = 0; i < results.size() && i < game.residents.size(); ++i) {
        if (results[i].requestRepairBuildingId != 0) repairRequesters.push_back(i);
    }
    // 确定性顺序：按申报居民 id 升序逐条处理（与 resident 遍历/群体上报同序）。
    std::sort(repairRequesters.begin(), repairRequesters.end(),
              [&game](std::size_t a, std::size_t b) {
                  return game.residents[a].id() < game.residents[b].id();
              });
    for (const std::size_t i : repairRequesters) {
        const std::uint64_t reqId = results[i].requestRepairBuildingId;
        if (i >= game.residents.size() || !game.residents[i].isAlive()) continue;
        tk::Building* b = game.buildings.findById(reqId);
        if (b == nullptr || b->status == tk::BuildingStatus::Planned || b->hp <= 0 ||
            !b->isDamaged()) {
            continue;
        }
        const tk::BuildingField::RepairTickQuote quote = tk::BuildingField::quoteRepairTick(
            b->type, b->maxHp - b->hp, game.wood, game.iron, cfg.building);
        if (!quote.canRepair()) continue;
        if (quote.woodCost > game.wood || quote.ironCost > game.iron) continue;  // 防御性：报价已门控
        game.wood -= quote.woodCost;
        game.iron -= quote.ironCost;
        const int actualHealed = game.buildings.repairBuilding(b->id, quote.hpGain);
        if (actualHealed <= 0) {
            // 防御性回滚：正常不可达（上方已校验仍受损），保证不凭白扣料。
            game.wood += quote.woodCost;
            game.iron += quote.ironCost;
            continue;
        }
        repairWoodSpent += quote.woodCost;
        repairIronSpent += quote.ironCost;
        ++repairsApplied;
        repairHpRestored += actualHealed;
        if (!b->isDamaged()) {
            ++repairsCompleted;
            if (!repairedFullIds.empty()) repairedFullIds += ",";
            repairedFullIds += "#" + std::to_string(b->id);
        }
    }
    game.repairsAppliedTotal += repairsApplied;
    game.repairHpRestoredTotal += repairHpRestored;
    game.repairsCompletedTotal += repairsCompleted;
    game.woodSpentTotal += repairWoodSpent;
    game.ironSpentTotal += repairIronSpent;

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

    // ---- v6 Round 6：⑥-2b 士兵随身补粮权威落盘（按士兵 id 升序处理 requestSoldierResupply）----
    // 个体层只申报“到据点补粮至 target”；库存扣减（先小麦 +3 再肉 +5，优先补自身饱食至 100，
    // 再补 carriedFood_ 至 target，允许溢出封顶 pouchCap，能补多少补多少）全部在本内核完成。
    // 结算后立即从士兵群体层重新分派最新 SoldierAssignment 并切回 Alert 出发离基地。
    {
        std::vector<std::size_t> resupplyIdx;
        for (std::size_t i = 0; i < results.size() && i < game.residents.size(); ++i) {
            if (!results[i].requestSoldierResupply) continue;
            if (!game.residents[i].isAlive()) continue;
            if (game.residents[i].role() != tk::ResidentRole::Soldier) continue;
            resupplyIdx.push_back(i);
        }
        std::sort(resupplyIdx.begin(), resupplyIdx.end(), [&game](std::size_t a, std::size_t b) {
            return game.residents[a].id() < game.residents[b].id();
        });
        for (const std::size_t idx : resupplyIdx) {
            tk::Resident& soldier = game.residents[idx];
            if (!soldier.isAlive()) continue;
            const int added =
                kernelSoldierResupply(game, cfg, soldier, results[idx].soldierResupplyTarget);
            soldier.finishSoldierResupply(added);
            assignSoldierMissionFromGroup(game, cfg, soldier);
            refreshSoldierGroupReport(game, cfg, soldier);
        }
    }

    // ⑥-3 双向禁止心灵感应：据点内个体向所属群体上报 -> 群体 O(1) 聚合 -> 王国刷新 6 路压力。
    reportBaseResidentsAndRefresh(game, cfg);
    if (cfg.kingdom.autonomousEconomy) {
        runAutonomousEconomy(game, cfg);
    }

    // ---- Round 2：农业/建筑事件分支 ----
    const bool anyAgriEvent = farmsStarted > 0 || farmsCompleted > 0 || treeFarmsStarted > 0 ||
                              treeFarmsCompleted > 0 || deliveredWheat > 0 || eatenWheat > 0 ||
                              cropsSowed > 0 || cropsHarvested > 0;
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
                               std::to_string(game.kingdom.directive().woodPressure) + " 食物" +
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
            std::snprintf(buffer, sizeof(buffer),
                          "农场开工%d座(编号%s) 扣木%d 扣铁%d 余木%d 余铁%d", farmsStarted,
                          startedIds.c_str(), woodSpent, ironSpent, game.wood, game.iron);
            detailed.push_back(buffer);
        }
        if (farmsCompleted > 0) {
            std::snprintf(buffer, sizeof(buffer), "农场完工%d座 转Completed", farmsCompleted);
            detailed.push_back(buffer);
        }
        if (treeFarmsStarted > 0) {
            std::snprintf(buffer, sizeof(buffer),
                          "树场开工%d座(编号%s) 扣木%d 余木%d 转施工", treeFarmsStarted,
                          treeFarmStartedIds.c_str(), treeFarmWoodSpent, game.wood);
            detailed.push_back(buffer);
        }
        if (treeFarmsCompleted > 0) {
            std::snprintf(buffer, sizeof(buffer), "树场完工%d座 转Completed", treeFarmsCompleted);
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
            if (treeFarmsStarted > 0 || treeFarmsCompleted > 0) {
                std::snprintf(
                    tail, sizeof(tail),
                    "吃生肉%d 吃小麦%d 开工%d 完工%d 树场开%d 树场完%d 播种%d 收获%d 入虚弱%d "
                    "入饥饿%d 扣血%d 伐%d 猎%d 矿%d",
                    eatenMeat, eatenWheat, farmsStarted, farmsCompleted, treeFarmsStarted,
                    treeFarmsCompleted, cropsSowed, cropsHarvested, enteredWeakened,
                    enteredStarving, tookStarveDamage, felled, killed, mined);
            } else {
                std::snprintf(
                    tail, sizeof(tail),
                    "吃生肉%d 吃小麦%d 开工%d 完工%d 播种%d 收获%d 入虚弱%d 入饥饿%d 扣血%d 伐%d 猎%d "
                    "矿%d",
                    eatenMeat, eatenWheat, farmsStarted, farmsCompleted, cropsSowed,
                    cropsHarvested, enteredWeakened, enteredStarving, tookStarveDamage, felled,
                    killed, mined);
            }
            message = anyDeliveryAll ? (deliveryLedger + " | " + tail) : std::string(tail);
        }
        if (tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
            if (treeFarmsStarted > 0 || treeFarmsCompleted > 0) {
                std::snprintf(
                    buffer, sizeof(buffer),
                    "事:木%d 肉%d 铁%d 麦%d 吃%d/%d 弱%d 饥%d 血%d 开%d 完%d 树开%d 树完%d 种%d 收%d "
                    "伐%d 猎%d 矿%d |库木%d 肉%d 铁%d 麦%d",
                    deliveredWood, deliveredMeat, deliveredIron, deliveredWheat, eatenMeat,
                    eatenWheat, enteredWeakened, enteredStarving, tookStarveDamage, farmsStarted,
                    farmsCompleted, treeFarmsStarted, treeFarmsCompleted, cropsSowed,
                    cropsHarvested, felled, killed, mined, game.wood, game.meat, game.iron,
                    game.wheat);
            } else {
                std::snprintf(
                    buffer, sizeof(buffer),
                    "事:木%d 肉%d 铁%d 麦%d 吃%d/%d 弱%d 饥%d 血%d 开%d 完%d 种%d 收%d 伐%d 猎%d 矿%d "
                    "|库木%d 肉%d 铁%d 麦%d",
                    deliveredWood, deliveredMeat, deliveredIron, deliveredWheat, eatenMeat,
                    eatenWheat, enteredWeakened, enteredStarving, tookStarveDamage, farmsStarted,
                    farmsCompleted, cropsSowed, cropsHarvested, felled, killed, mined, game.wood,
                    game.meat, game.iron, game.wheat);
            }
            message = buffer;
        }
        if (tk::terminal::displayWidth(message) > kMessageBodyMaxWidth) {
            if (treeFarmsStarted > 0 || treeFarmsCompleted > 0) {
                std::snprintf(buffer, sizeof(buffer),
                              "E:W%d M%d I%d H%d e%d/%d w%d s%d d%d b%d f%d tf%d/%d q%d h%d k%d m%d n%d",
                              deliveredWood, deliveredMeat, deliveredIron, deliveredWheat, eatenMeat,
                              eatenWheat, enteredWeakened, enteredStarving, tookStarveDamage,
                              farmsStarted, farmsCompleted, treeFarmsStarted, treeFarmsCompleted,
                              cropsSowed, cropsHarvested, felled, killed, mined);
            } else {
                std::snprintf(buffer, sizeof(buffer),
                              "E:W%d M%d I%d H%d e%d/%d w%d s%d d%d b%d f%d q%d h%d k%d m%d n%d",
                              deliveredWood, deliveredMeat, deliveredIron, deliveredWheat, eatenMeat,
                              eatenWheat, enteredWeakened, enteredStarving, tookStarveDamage,
                              farmsStarted, farmsCompleted, cropsSowed, cropsHarvested, felled, killed,
                              mined);
            }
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
                              "交货入库 木+%d 肉+%d 铁+%d | 库存 木%d 肉%d 铁%d | 压力 木%d 食物%d 铁%d",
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

    // ⑥-1c 修复事件消息（放在 ⑥-4 既有事件之后，确保工匠修满时事件清晰可见；纯文本，无歧义宽字符）。
    if (repairsApplied > 0) {
        char repairBuf[320];
        if (repairsCompleted > 0) {
            std::snprintf(repairBuf, sizeof(repairBuf),
                          "工匠修复: 应用%d次 回复%d血 扣木%d 扣铁%d | 造物修满%d座(%s) 余受损%d",
                          repairsApplied, repairHpRestored, repairWoodSpent, repairIronSpent,
                          repairsCompleted, repairedFullIds.c_str(),
                          game.buildings.damagedBuildingCount());
        } else {
            std::snprintf(repairBuf, sizeof(repairBuf),
                          "工匠修复: 应用%d次 回复%d血 扣木%d 扣铁%d | 受损余%d", repairsApplied,
                          repairHpRestored, repairWoodSpent, repairIronSpent,
                          game.buildings.damagedBuildingCount());
        }
        std::string repairMessage = repairBuf;
        if (tk::terminal::displayWidth(repairMessage) > 90) {
            std::snprintf(repairBuf, sizeof(repairBuf),
                          "工匠修复: 应用%d次 回复%d血 扣木%d 扣铁%d | 修满%d座", repairsApplied,
                          repairHpRestored, repairWoodSpent, repairIronSpent, repairsCompleted);
            repairMessage = repairBuf;
        }
        setMessage(game, repairMessage);
    }

    // ---- v6 Round 5：战损事件消息（§6.4，只读观测，不进决策/指纹）----
    // 仅当本 tick 真正发生战斗事件（怪物击杀居民 / 怪物摧毁造物 / 怪物攻损造物 / 居民击杀怪物）
    // 时才生成清晰简洁的中文事件消息；无战斗事件（--no-monsters 或和平 tick）绝不动既有事件消息。
    // 对齐区只用 ASCII 符号与中文安全字符；正文 displayWidth() 严格 <= 90（超宽逐级压缩到 ASCII 兜底）。
    if (!slainResidentIds.empty() || !buildingCombatEvents.empty() || !monsterKillIds.empty()) {
        constexpr int kCombatMessageBodyMaxWidth = 90;
        std::vector<std::string> parts;
        parts.reserve(slainResidentIds.size() + buildingCombatEvents.size() + monsterKillIds.size());
        for (const std::uint64_t id : slainResidentIds) {
            parts.push_back("怪物击杀居民#" +
                            std::to_string(static_cast<unsigned long long>(id)) + "(战死)");
        }
        int damagedBuildings = 0;
        int destroyedBuildings = 0;
        int totalBuildingDamageHp = 0;
        for (const CombatBuildingEvent& ev : buildingCombatEvents) {
            totalBuildingDamageHp += std::max(0, ev.damageHp);
            const std::string label = tk::buildingInfo(ev.type).labelZh;
            const std::string idText = "#" + std::to_string(static_cast<unsigned long long>(ev.id));
            if (ev.destroyed) {
                ++destroyedBuildings;
                parts.push_back("怪物摧毁" + label + idText);
            } else {
                ++damagedBuildings;
                parts.push_back("怪物攻损" + label + idText + "(-" +
                                std::to_string(std::max(0, ev.damageHp)) + "血)");
            }
        }
        for (const std::uint64_t id : monsterKillIds) {
            parts.push_back("击杀怪物#" + std::to_string(static_cast<unsigned long long>(id)));
        }
        std::string combatMessage;
        for (const std::string& part : parts) {
            if (part.empty()) continue;
            if (!combatMessage.empty()) combatMessage += " | ";
            combatMessage += part;
        }
        if (tk::terminal::displayWidth(combatMessage) > kCombatMessageBodyMaxWidth) {
            char compact[256];
            std::snprintf(compact, sizeof(compact), "战损: 阵亡%d 毁建%d 造物损血%d | 击杀怪物%d",
                          static_cast<int>(slainResidentIds.size()), destroyedBuildings,
                          totalBuildingDamageHp, static_cast<int>(monsterKillIds.size()));
            combatMessage = compact;
        }
        if (tk::terminal::displayWidth(combatMessage) > kCombatMessageBodyMaxWidth) {
            char ascii[160];
            std::snprintf(ascii, sizeof(ascii), "C:d%d b%d h%d x%d k%d",
                          static_cast<int>(slainResidentIds.size()),
                          damagedBuildings + destroyedBuildings, totalBuildingDamageHp,
                          destroyedBuildings, static_cast<int>(monsterKillIds.size()));
            combatMessage = ascii;
        }
        setMessage(game, combatMessage);
    }

    // ⑥-5 生态与作物结算。
    game.resources.tickWander(game.map, game.rng);
    game.resources.tickRespawn(game.map, cfg.resource, game.rng);
    game.buildings.tickCrops(cfg.building);
    // v6 Round 4：怪物定时刷新（⑥ 末尾，生态刷新附近）。仅 cfg.monster.enabled 且间隔>0 时计时；
    // 每 100 tick 刷 1 只（第 100 tick 首刷，tick 0 不刷），随机源只有 game.rng，不设数量上限。
    {
        std::vector<tk::Vec2> residentPositions;
        residentPositions.reserve(game.residents.size());
        for (const tk::Resident& resident : game.residents) {
            if (resident.isAlive()) residentPositions.push_back(resident.position());
        }
        if (game.monsters.tickSpawn(game.map, game.kingdom.base(), game.buildings,
                                    residentPositions, cfg.monster, game.rng) != 0) {
            ++game.monstersSpawnedTotal;
        }
    }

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
    game.monsters.mixInto(fp);  // v6 Round 4：nextId_/spawnTimer_/每只怪物全部字段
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
