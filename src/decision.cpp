// ============================================================================
// decision.cpp —— 打分机制的实现
//
// 这个文件的所有函数都是**纯函数**：给定同样的输入，永远给同样的输出，
// 而且不碰任何外部状态。
//
// 为什么强调这一点：一个纯函数可以脱离整个游戏单独测（verify 里就这么干的），
// 也可以在调试时手工调一次看结果。一旦它偷偷读了全局变量或 static 变量，
// 这两个能力同时消失。
// ============================================================================
#include "decision.h"

#include <algorithm>
#include <cmath>

namespace tk {

double clamp01(double value) {
    if (value < 0.0) return 0.0;
    if (value > 1.0) return 1.0;
    return value;
}

double normalize(double value, double lo, double hi) {
    if (hi <= lo) return 0.0;  // 退化区间：防除零（除零会得到 inf/nan 并静默污染一切）
    return clamp01((value - lo) / (hi - lo));
}

double normalizeInverse(double value, double lo, double hi) {
    return 1.0 - normalize(value, lo, hi);
}

double urgency(double value, double lo, double hi) {
    // 先线性归一化，再取三次方把它"压弯"：
    //   归一化值 0.5 → 0.125（还很从容）
    //   归一化值 0.2 → 0.008（几乎无所谓）
    //   归一化值 0.9 → 0.729（已经压倒一切）
    // 用三次方而不是平方，是为了让"从容区间"更平、"危险区间"更陡。
    const double t = normalizeInverse(value, lo, hi);
    return t * t * t;
}

ScoreTerms weigh(double selfFeature, double groupFeature, double envFeature, double costFeature,
                 const Weights& weights) {
    ScoreTerms terms;
    // 这里只做乘法。**归一化是调用方的责任** ——
    // 因为每个特征的范围不一样，只有调用方知道该怎么归一化。
    terms.self = weights.alpha * selfFeature;
    terms.group = weights.beta * groupFeature;
    terms.env = weights.gamma * envFeature;
    terms.cost = weights.delta * costFeature;
    return terms;
}

std::vector<Ranked> rankTop(const std::vector<double>& scores, std::size_t topN) {
    std::vector<Ranked> ranked;
    ranked.reserve(scores.size());
    for (std::size_t i = 0; i < scores.size(); ++i) {
        ranked.push_back(Ranked{i, scores[i]});
    }

    // 降到 topN 就行了，没必要全排序。
    // 但候选只有三五个，所以直接全排 —— 简单优先。
    // （真到了几千个候选的时候，这里应该换成 partial_sort 或 nth_element。）
    //
    // ⚠ 比较器必须是**严格弱序**：分数相同时按 index 比，保证排序结果稳定。
    //    如果写成 a.score >= b.score，std::sort 在等值元素上行为未定义，
    //    可能崩、也可能给出不确定的顺序 —— 而不确定的顺序会破坏可复现性。
    std::sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.index < b.index;
    });

    if (ranked.size() > topN) ranked.resize(topN);
    return ranked;
}

bool shouldSwitch(double currentScore, double challengerScore, double margin) {
    // 挑战者必须超过"当前分 × 余量"才准上位。
    //
    // 边界情况：当前分 <= 0 时（比如当前状态根本做不了），
    // 只要挑战者是正的就应该换 —— 否则 0 × 1.15 = 0，
    // 挑战者 0.001 也能过，但挑战者恰好 0 就永远换不动，会卡死。
    if (currentScore <= 0.0) return challengerScore > 0.0;
    return challengerScore > currentScore * margin;
}

}  // namespace tk
