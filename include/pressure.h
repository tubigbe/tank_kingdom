// ============================================================================
// pressure.h —— 王国层三压力的只读来源拆分（观测值，不参与任何决策/不进指纹）
// ----------------------------------------------------------------------------
// 总压公式、钳位与自动/手动状态全部沿用 Kingdom 现有逻辑；这里只回答
// 「当前总压里，建造/职业/饥饿/周转/手动各占多少点」。
// 不变式：对每一资源，三路来源均为 >=0 的整数，且合计严格等于对应总压。
// 取整：自动通道按权重最大余数法分摊；封顶时三路再按原始份额最大余数法缩到总压。
// ============================================================================
#pragma once

namespace tk {

// 木压力 / 铁压力的三路来源：手动储备缺口 + 待开工建造待料 + 受阻职业配装。
struct ResourcePressureSources {
    int manual = 0;       // 手动储备目标缺口（按 1 催木 / 按 3 催铁），压力点
    int construction = 0; // 待开工 Planned 建筑 + 待建农场意向的待付建材（农场/住房木、住房铁）
    int profession = 0;   // 想转职但买不起装备的受阻配装需求（木或铁）
    [[nodiscard]] int total() const { return manual + construction + profession; }
};

// 食物压力的三路来源：手动肉类储备缺口 + 上报饥饿缺口 + 自治稳态周转储备。
struct FoodPressureSources {
    int manual = 0;    // 按 2 的肉类储备目标缺口
    int hunger = 0;    // 上报饥饿缺口（含饥饿/虚弱零库存应急抬升）
    int turnover = 0;  // 自治经济稳态口粮周转缓冲 N x foodBufferSatietyPerPop
    [[nodiscard]] int total() const { return manual + hunger + turnover; }
};

struct PressureSources {
    ResourcePressureSources wood{};
    FoodPressureSources food{};
    ResourcePressureSources iron{};
};

}  // namespace tk
