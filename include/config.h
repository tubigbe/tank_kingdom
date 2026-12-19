// ============================================================================
// config.h —— 所有可调参数集中在这一个文件
// ----------------------------------------------------------------------------
// 【纪律】一个数只许出现一次。逻辑代码里出现魔法数字就算违规。
//
// 【时间单位：tick，不是毫秒】
// 逻辑世界只有一个固定步长：
//     一帧 = 一个 tick = tickMs 毫秒（默认 33ms ≈ 30 tick/秒）
// 现实时间只用来决定"下一帧之前睡多久"。机器卡顿时游戏变慢动作，
// 而不是"多跳一步" —— 这是"同一颗种子 + 同一串输入必得同一结果"的前提。
//
// 【权重全 0 是什么意思】
// DecisionConfig 是效用公式的四个权重：
//     行为分 = α·自身需求 + β·群体任务 + γ·环境 − δ·代价
// 当前只有 β = 1.0，其余全 0。这是故意的隔离实验：
// 只开 β 时，个体 100% 服从群体给出的契合度表；α/γ/δ 的开关留给后续阶梯。
// 群体下发的 β 有效值 = DecisionConfig::beta * GroupOrder::weight，
// 后者随王国缺口比例实时变化。
// ============================================================================
#pragma once

#include <array>
#include <cstddef>

namespace tk {

// ---------------------------------------------------------------------------
// 地图生成参数
//
// 生成管线（顺序是规格）：封边 -> 元胞自动机聚团山体 -> 惯性河流 ->
// 据点/出生区保护 -> 山体边缘矿脉 -> 洪水填充剪枝。
// wallDensityPercent == 0 时不长山（元胞自动机不介入），保证空地图可控。
// oreClusters / orePerCluster 是矿脉数量与每簇格数；它们只替换山体边缘，
// 不会把可通行格堵死。generateRiver 为 false 时可得到纯陆地的测试地图。
// ---------------------------------------------------------------------------
struct MapConfig {
    int width = 50;
    int height = 50;
    int wallDensityPercent = 10;      // 初始撒墙密度，随后做聚团平滑
    int wallSmoothingIterations = 3;  // 元胞自动机轮数，建议 2~3
    bool generateRiver = true;        // 是否生成惯性随机河流
    int oreClusters = 3;              // 矿脉簇数
    int orePerCluster = 2;            // 每簇矿脉格数
    int spawnClearRadius = 3;         // 出生点周围强制留成普通平地的半径
    unsigned seed = 0;                // 0 = 每次随机
};

// ---------------------------------------------------------------------------
// 世界生态（ResourceField）
//
// 每种资源分别配置：初始自然数量、自然上限、自然刷新间隔、最小间距。
// 只有 origin == SpawnOrigin::Natural 的实例才计入自然数量、占用自然上限；
// 未来王国自己种下的树用 SpawnOrigin::Kingdom，不占自然额度。
// 数量是约束（初始尽量满足），间距是偏好（太挤时放宽，保证数量）。
//
// species 的下标与 resource.h 的 ResourceType 枚举顺序一一对应：
//   0 Tree / 1 Cow / 2 Sheep / 3 Chicken
// resource.cpp 里有 static_assert 盯住两边的长度。
// ---------------------------------------------------------------------------
struct ResourceSpeciesConfig {
    int initialCount = 0;          // 开局自然生成多少
    int naturalCap = 0;            // 自然来源的上限（不含 Kingdom 来源）
    int respawnIntervalTicks = 0;  // 低于自然上限时，每隔多少 tick 尝试补一只/棵
    int minSpacing = 1;            // 同类/异类之间尽量隔开的曼哈顿距离
};

constexpr int kResourceSpeciesSlots = 4;

struct ResourceConfig {
    // 顺序：Tree, Cow, Sheep, Chicken。默认初始数 == 自然上限：
    // 开局稳定；树被砍掉后才出现自然缺口，由定时刷新慢慢补回。
    std::array<ResourceSpeciesConfig, kResourceSpeciesSlots> species{{
        /* Tree    */ {12, 12, 120, 3},
        /* Cow     */ {3, 3, 240, 4},
        /* Sheep   */ {4, 4, 180, 3},
        /* Chicken */ {5, 5, 150, 2},
    }};
    int minDistanceFromSpawn = 2;  // 除据点 3x3 外，离出生点至少这么远的曼哈顿距离

    const ResourceSpeciesConfig& of(int typeIndex) const {
        const std::size_t i = static_cast<std::size_t>(typeIndex);
        return species[i < species.size() ? i : 0];
    }
};

// ---------------------------------------------------------------------------
// 居民参数
//
// hp / satiety / armor 是 α 项以后要用的状态量，现在挂常量、不参与决策。
// carryCapacity 是单个伐木工一次能背负的木材数，默认 1。
// 砍伐耗时在各资源的 ResourceInfo 表里（Tree = 6），不在这里重复。
// ---------------------------------------------------------------------------
struct ResidentConfig {
    int maxHp = 100;
    int maxSatiety = 100;
    int maxArmor = 0;

    int moveIntervalTicks = 2;  // 在普通地面走一格的基础间隔（tick）
    int carryCapacity = 1;      // 一次能背回据点的木材数
};

// ---------------------------------------------------------------------------
// ★ 决策权重与迟滞
//
// 行为分 = α·自身需求 + β_eff·群体任务 + γ·环境 − δ·代价
// β_eff = DecisionConfig::beta * heldOrder_.weight
// heldOrder_ 只在个体踏入 3x3 据点范围内时同步；野外沿用出门前的旧令。
// 所以群体权重分是真乘上去的：交货后压力下降 -> beta 下降 -> 群体项变小。
// ---------------------------------------------------------------------------
struct DecisionConfig {
    double alpha = 0.0;  // 自身需求 —— 留给后续阶梯
    double beta = 1.0;   // 群体任务的基准权重
    double gamma = 0.0;  // 环境 —— 关闭
    double delta = 0.0;  // 代价（距离） —— 关闭

    double switchMargin = 1.15;  // 迟滞：切换余量
    int commitTicks = 10;        // 迟滞：承诺期
};

// ---------------------------------------------------------------------------
// 群体层参数
//
// 压力达到阈值（默认 1，按缺口比例的一档）派 Harvest；压力为 0 派 Standby。
// Harvest 的 beta = clamp01(woodPressure / 100.0)；Standby 的 beta 恒为 1.0。
// ---------------------------------------------------------------------------
struct GroupConfig {
    int harvestPressureThreshold = 1;
};

// ---------------------------------------------------------------------------
// 王国层参数
//
// orderBatchSize 是每次催木材记下的"一批目标"的数量，也是缺口比例的参考
// 分母：压力 = clamp(缺口 * 100 / orderBatchSize, 0, pressureMax)。
// baseRadius = 1 对应 (2*radius+1)^2 = 3x3 的切比雪夫据点范围。
// ---------------------------------------------------------------------------
struct KingdomConfig {
    int pressureMax = 100;        // 压力上限
    int orderBatchSize = 5;       // 每批目标木材数 / 参考缺口
    int baseRadius = 1;           // 据点半径，1 = 3x3
    int woodcutterCount = 2;      // 王国开局拥有的伐木工数
};

// ---------------------------------------------------------------------------
// 显式视口（仅 --view WxH 时生效）
//
// 默认模式是严格全图：视口尺寸直接取地图宽高（默认 50x50），终端装不下
// 就显示降级提示，不裁切。只有显式传 --view 时才用这里的 W x H 作为
// 固定视口；视口不再跟随任何居民。默认值仍给全图尺寸方便直接构造 Renderer。
// ---------------------------------------------------------------------------
struct ViewConfig {
    int width = 50;
    int height = 50;
};

// ---------------------------------------------------------------------------
// 整体
// ---------------------------------------------------------------------------
struct GameConfig {
    MapConfig map;
    ResourceConfig resource;
    ResidentConfig resident;
    DecisionConfig decision;
    GroupConfig group;
    KingdomConfig kingdom;
    ViewConfig view;

    int tickMs = 33;                     // 一个逻辑 tick 多长（逻辑时间的唯一来源）
    int frameIntervalMs = 33;            // 两帧之间至少睡多久（只影响观感）
    int defaultSpeedMultiplier = 1;      // 初始倍速：一帧跑几个 tick
};

}  // namespace tk
