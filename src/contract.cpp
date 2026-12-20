// ============================================================================
// contract.cpp —— 层间契约的纯函数实现（Round 3：王国自主动作名与候选总分）
// ----------------------------------------------------------------------------
// 只依赖 contract.h / decision.h，不含任何游戏状态或上层依赖。
// ============================================================================
#include "contract.h"

namespace tk {

const char* kingdomActionName(KingdomActionKind action) {
    switch (action) {
        case KingdomActionKind::Hold: return "Hold [维持]";
        case KingdomActionKind::PlanFarm: return "PlanFarm [规划农场]";
        case KingdomActionKind::RecruitBuilder: return "RecruitBuilder [招募工匠]";
        case KingdomActionKind::RecruitFarmer: return "RecruitFarmer [招募农民]";
        case KingdomActionKind::RecruitHunter: return "RecruitHunter [招募猎人]";
    }
    return "?";
}

double KingdomCandidate::total() const { return feasible ? terms.total() : 0.0; }

}  // namespace tk
