// ============================================================================
// contract.cpp —— 层间契约的纯函数实现（v5 群体/专业/动作名与候选总分）
// ----------------------------------------------------------------------------
// 只依赖 contract.h / decision.h，不含任何游戏状态或上层依赖。
// ============================================================================
#include "contract.h"

namespace tk {

const char* groupKindName(GroupKind kind) {
    switch (kind) {
        case GroupKind::Civilian: return "Civilian [居民群]";
        case GroupKind::Worker: return "Worker [工作群]";
        case GroupKind::Soldier: return "Soldier [士兵群]";
    }
    return "?";
}

const char* workSpecialtyName(WorkSpecialty specialty) {
    switch (specialty) {
        case WorkSpecialty::None: return "None";
        case WorkSpecialty::Woodcutter: return "Woodcutter";
        case WorkSpecialty::Hunter: return "Hunter";
        case WorkSpecialty::Miner: return "Miner";
        case WorkSpecialty::Builder: return "Builder";
        case WorkSpecialty::Farmer: return "Farmer";
        case WorkSpecialty::Soldier: return "Soldier";
    }
    return "?";
}

const char* soldierStateName(SoldierState state) {
    switch (state) {
        case SoldierState::Alert: return "Alert [巡逻警戒]";
        case SoldierState::Combat: return "Combat [战斗]";
        case SoldierState::Resupply: return "Resupply [返航补粮]";
    }
    return "?";
}

const char* soldierMissionKindName(SoldierMissionKind kind) {
    switch (kind) {
        case SoldierMissionKind::Patrol: return "Patrol [造物巡逻]";
        case SoldierMissionKind::AreaAlert: return "AreaAlert [区域警戒]";
    }
    return "?";
}

int workerSpecialtySlot(WorkSpecialty specialty) {
    switch (specialty) {
        case WorkSpecialty::Woodcutter: return 0;
        case WorkSpecialty::Hunter: return 1;
        case WorkSpecialty::Miner: return 2;
        case WorkSpecialty::Builder: return 3;
        case WorkSpecialty::Farmer: return 4;
        case WorkSpecialty::None:
        case WorkSpecialty::Soldier: break;
    }
    return -1;
}

const char* kingdomActionName(KingdomActionKind action) {
    switch (action) {
        case KingdomActionKind::Hold: return "Hold [维持]";
        case KingdomActionKind::PlanFarm: return "PlanFarm [规划农场]";
        case KingdomActionKind::PlanHouse: return "PlanHouse [规划住房]";
        case KingdomActionKind::AssignWoodcutter: return "AssignWoodcutter [配装伐木工]";
        case KingdomActionKind::AssignMiner: return "AssignMiner [配装矿工]";
        case KingdomActionKind::AssignBuilder: return "AssignBuilder [配装工匠]";
        case KingdomActionKind::AssignFarmer: return "AssignFarmer [配装农民]";
        case KingdomActionKind::AssignSoldier: return "AssignSoldier [配装士兵]";
        case KingdomActionKind::DismissToCivilian: return "DismissToCivilian [撤回居民]";
    }
    return "?";
}

double KingdomCandidate::total() const { return feasible ? terms.total() : 0.0; }

}  // namespace tk
