// ============================================================================
// config.h —— 所有可调参数集中在这一个文件
// ----------------------------------------------------------------------------
// 【纪律】一个数只许出现一次。逻辑代码里出现魔法数字就算违规。
//
// 【时间单位：tick，不是毫秒】
// 逻辑世界只有一个固定步长：
//     一帧 = 一个 tick = tickMs 毫秒（默认 33ms ≈ 30 tick/秒）
// 现实时间只用来决定"下一帧之前睡多久"。0.5x 档不引入任何 deltaMs：
//     每帧仍只跑 1 tick，只是帧间睡眠翻倍（frameIntervalMs * 2）。
// 所以 0.5x / 1x / 10x / --turbo 在同一串 tick 级输入下世界逐位一致。
//
// 【效用公式的四个权重】
// DecisionConfig 是效用公式的四个权重：
//     行为分 = α·自身需求 + β·群体任务 + γ·环境 − δ·代价
// v4 Stage 2 Round 1 的动态注意力 B2：
//   * 自身需求与血量采用线性归一化 normalizeInverse（不再三次方压弯）；
//   * 有效 α = alpha * (1 - alphaGroupSuppression * groupUrgency)，群体催单越急，
//     个体分给自身的注意力越少（R7：alpha=3.20, lambda=0.20；待命/半压/满压
//     有效 α = 3.20 / 2.88 / 2.56，保留单调压制梯度）；
//   * 群体下发的 β 有效值 = DecisionConfig::beta * GroupOrder::weight。
// 非免疫职业的 Work 另受“精确物理往返饱食门控”约束（见 resident.cpp）。
// ============================================================================
#pragma once

#include <array>
#include <cstddef>

namespace tk {

// 10×10 王国据点默认尺寸。MapConfig 与 KingdomConfig 共用这两个唯一常量，
// 保证地图生成（留空/河流避让）与王国实际据点范围不会各写一份数字。
inline constexpr int kDefaultBaseWidth = 10;
inline constexpr int kDefaultBaseHeight = 10;

// ---------------------------------------------------------------------------
// 地图生成参数
//
// 生成管线（顺序是规格）：封边 -> 元胞自动机聚团山体 -> 惯性河流 ->
// 10×10 据点/出生区保护 -> 山体边缘矿脉 -> 洪水填充剪枝。
// wallDensityPercent == 0 时不长山（元胞自动机不介入），保证空地图可控。
// oreClusters / orePerCluster 是矿脉数量与每簇格数；它们只替换山体边缘，
// 不会把可通行格堵死。generateRiver 为 false 时可得到纯陆地的测试地图。
//
// 【铁矿储量】每格 Tile::Ore 开局带 oreReservePerTile=30 点储量；
// 矿工每趟挖 oreYieldPerMine=3 点 -> 每格恰好可挖 10 次，归零后变回 Floor。
// baseWidth/baseHeight 与 KingdomConfig 的同名字段保持同步（main 生成前对齐），
// 用于 clearRect 与 carveRiver 避开整个据点矩形。
// ---------------------------------------------------------------------------
struct MapConfig {
    int width = 50;
    int height = 50;
    int wallDensityPercent = 10;      // 初始撒墙密度，随后做聚团平滑
    int wallSmoothingIterations = 3;  // 元胞自动机轮数，建议 2~3
    bool generateRiver = true;        // 是否生成惯性随机河流
    int oreClusters = 3;              // 矿脉簇数
    int orePerCluster = 2;            // 每簇矿脉格数
    int oreReservePerTile = 30;       // 每格铁矿脉初始剩余储量（10 次 x 3）
    int oreYieldPerMine = 3;          // 每次开采产出的铁矿数量
    int baseWidth = kDefaultBaseWidth;    // 王国据点宽：默认 10 -> [20..29]
    int baseHeight = kDefaultBaseHeight;  // 王国据点高：默认 10 -> [20..29]
    int spawnClearRadius = 3;         // 额外的出生点强制留空半径（兼容旧配置）
    unsigned seed = 0;                // 0 = 每次随机
};

// ---------------------------------------------------------------------------
// 世界生态（ResourceField）
//
// 每种资源分别配置：初始自然数量、自然上限、自然刷新间隔、最小间距。
// 只有 origin == SpawnOrigin::Natural 的实例才计入自然数量、占用自然上限；
// 王国来源的实例用 SpawnOrigin::Kingdom，不占自然额度。
// 【v3 解耦】生成/自然刷新只检查 Tile::Floor 与世界实体层不重叠；
// 不再避开王国据点，也不再有 minDistanceFromSpawn 这类据点邻近屏蔽。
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
    // 开局稳定；树被砍掉、动物被击杀后才出现自然缺口，由定时刷新慢慢补回。
    std::array<ResourceSpeciesConfig, kResourceSpeciesSlots> species{{
        /* Tree    */ {12, 12, 120, 3},
        /* Cow     */ {5, 5, 80, 3},     // R7：90 -> 80，前期建仓补肉余量
        /* Sheep   */ {6, 6, 65, 3},     // R7：75 -> 65
        /* Chicken */ {7, 7, 55, 2},     // R7：60 -> 55
    }};

    const ResourceSpeciesConfig& of(int typeIndex) const {
        const std::size_t i = static_cast<std::size_t>(typeIndex);
        return species[i < species.size() ? i : 0];
    }
};

// ---------------------------------------------------------------------------
// 通用建筑参数（Round 2：农场 3x3）
//
// 建筑底座是通用的：BuildingType::Farm 只是静态表里的第一个条目，未来加前哨站等
// 新建筑只需扩枚举 + BuildingInfo 表 + 本结构体参数，不改编排/工匠逻辑。
// 农场地块硬约束 3x3（FarmTile crops 固定 9 格，行优先 dy*width+dx）。
// ---------------------------------------------------------------------------
struct BuildingConfig {
    int farmWidth = 3;           // 农场地块宽（硬约束 3）
    int farmHeight = 3;          // 农场地块高（硬约束 3）
    int farmWoodCost = 6;        // 开工一座农场消耗的木材数（⑥-1b 原子扣木）
    int farmBuildTicks = 20;     // 工匠在工地读条施工总 tick（每 tick 推进 1 点进度）
    int wheatGrowTicks = 55;     // 小麦从播种到成熟的生长 tick（⑥-5 tickCrops）
    int wheatYieldPerTile = 3;   // 单格成熟小麦收获量（9 格满收 27 小麦；R7：4 -> 3 收敛过度囤麦）

    // ---- v5 Step 2：1x1 住房（仅据点内普通 Floor，单格容量 1 -> 4，净增 +3）----
    int houseWoodCost = 1;        // 开工一座 1x1 住房消耗木材（由 sim_bench 标定）
    int houseIronCost = 1;        // 开工一座 1x1 住房消耗铁矿（由 sim_bench 标定）
    int houseBuildTicks = 8;      // 工匠修建一座 1x1 住房的施工 tick（由 sim_bench 标定）
    int houseTileCapacity = 4;    // 完工住房单格可容纳人数（Lv1 10x10 满房 = 400）
    int maxConcurrentHouses = 4;  // 同时在途（Planned + UnderConstruction）住房上限
};

// ---------------------------------------------------------------------------
// 居民参数
//
// hp / satiety / armor 是 α 项以后要用的状态量，现在挂常量、不参与决策。
// 角色（ResidentRole）决定攻击力与背负上限：
//   伐木工：attack=0, 背 1 木材；砍伐耗时来自 ResourceInfo(Tree)=6。
//   猎人  ：attack=15（唯一有攻击力），攻速 2 tick/刀，背 6 块肉（匹配牛掉 6 肉）。
//   矿工  ：attack=0, 背 3 铁矿，读条 10 tick/趟。
// 地形移动基础间隔 moveIntervalTicks=2：平地 2 tick/格，水里代价 2 -> 4 tick/格。
// ---------------------------------------------------------------------------
struct ResidentConfig {
    int maxHp = 100;
    int maxSatiety = 100;
    int maxArmor = 0;

    int moveIntervalTicks = 2;  // 在普通地面走一格的基础间隔（tick）
    int carryCapacity = 1;      // 伐木工一次能背的木材数

    int hunterAttack = 15;             // 猎人每刀伤害（牛30->2刀，羊20->2刀，鸡10->1刀）
    int hunterAttackIntervalTicks = 2; // 猎人攻击间隔（tick）
    int hunterCarryCapacity = 6;       // 猎人负重上限 >= 牛一次掉落的 6 块肉

    int minerMineTicks = 10;    // 矿工在矿脉相邻格读条多少 tick 挖一次
    int minerCarryCapacity = 3; // 矿工一趟背 3 铁矿

    // ---- Round 2：新食物小麦 + 农民读条/负重 ----
    // 小麦每份恢复的饱食度（硬约束 +3；肉基础 +5、猎人 2x=+10）。
    // 吃粮优先级由 ⑥-2 按职业决定：猎人优先肉，非猎人优先小麦，无首选再吃另一种。
    int wheatSatietyRestore = 3;    // 每份小麦恢复 +3 饱食度（全员一致）
    int farmerSowTicks = 1;         // 农民单格播种读条 tick
    int farmerHarvestTicks = 1;     // 农民单格收获读条 tick
    int farmerCarryCapacity = 12;   // 农民单趟最多背 12 小麦（3 格收成）回据点交货

    // ---- v4 生理三态（Healthy / Weakened / Starving）+ 饱食消耗 / 猎人特质 / 吃生肉 / Rest 回血 ----
    // 饱食度按“消耗点”累计：只有据点内 Idle 按 satietyDrainIdle(1) 累加（1×），
    // 其余所有状态与位置（Work/Return/Rest、任何据点外）一律 satietyDrainWork(3)（3×）。
    // 每累计满 satietyCostPerPoint(36) 点扣 1 点 satiety_：故 Idle 36 tick 掉 1 点，
    // 工作/野外 12 tick 掉 1 点（严格 3x 比例不变）。
    int satietyCostPerPoint = 36;  // 满多少消耗点扣 1 点饱食度
    int satietyDrainIdle = 1;      // 据点内 Idle 每 tick 累加的消耗点（1×）
    int satietyDrainWork = 3;      // 其余状态/位置每 tick 累加的消耗点（3×）

    // 饿到 satiety_<=0 时按职业特质分流：
    //   * 免疫职业（猎人 hunterImmuneToHungerWeakening=true）进入 Weakened（虚弱）：
    //     不回血、绝不扣血，仍可正常 Work 打猎与 Return 归巢；starveDamageCooldown_/accum 清零。
    //   * 非免疫职业进入 Starving（饥饿）：停止累计消耗点，每 starveDamageIntervalTicks
    //     扣 starveDamageAmount 点血，扣至 hp<=0 即真正死亡并从世界移除（v5 全员平等死亡，
    //     含初始 4 元老，不再保留 minHpFloor 不死保底）；不可 Work、野外原地待命。
    //   * 无家可归（homeless_==true）：每 tick 固定扣 homelessDamagePerTick 点血，且禁食禁回血。
    // 只有 Healthy && satiety_>0 && !homeless_ 可在据点 Rest 回血；吃粮使 satiety_>0 恢复 Healthy。
    int starveDamageIntervalTicks = 10; // Starving 后每隔多少 tick 扣血一次
    int starveDamageAmount = 1;         // 每次 Starving 饥饿扣血量
    int homelessDamagePerTick = 1;      // 无家可归时每 tick 固定扣血量（满血 100 最多撑 100 tick）

    // 据点内吃生肉：satiety_ <= eatTriggerSatiety 的 Idle/Rest 可申请吃 1 块，
    // 由内核 ⑥ 权威扣库存肉 1 块后才调用 applyMeal。
    // 职业特质：猎人免疫饥饿扣血（饿到 0 只进 Weakened，不扣血），且每块生肉恢复量为基础值的
    // hunterMeatSatietyMultiplier 倍（默认 2x = +10）。
    int meatSatietyRestore = 5;            // 基础职业每块生肉恢复的饱食度
    int hunterMeatSatietyMultiplier = 2;   // 猎人吃生肉的饱食恢复倍率（5 * 2 = 10）
    bool hunterImmuneToHungerWeakening = true;  // 猎人不进 Starving/不扣饥饿血；饿到 0 只进 Weakened
    int eatTriggerSatiety = 95;            // 据点内允许申请吃生肉的上限（satiety <= 95）
    int eatCooldownTicks = 4;              // 吃生肉冷却（防单 tick 连吃）

    // Stage 2：据点内 Rest 回血与野外饥饿/受伤自主 Return 门控。
    int restHealIntervalTicks = 10;  // Rest 在据点内且 Healthy && satiety>0 时每隔多少 tick 回一次血
    int restHealAmount = 2;          // Rest 每次回血量（封顶 maxHp）
    int restExitSatiety = 90;        // Rest 吃肉恢复的目标退出线（satiety>=90 且满血后退出）
    int hungryReturnThreshold = 50;  // 野外空手时饱食 <=50（或不满血）允许 Return 参与 α vs β 竞争
};

// ---------------------------------------------------------------------------
// ★ 决策权重与迟滞
//
// 行为分 = α·自身需求 + β_eff·群体任务 + γ·环境 − δ·代价
// β_eff = DecisionConfig::beta * heldOrder_.weight
// heldOrder_ 只在个体踏入 10×10 据点范围内时同步；野外沿用出门前的旧令。
// ---------------------------------------------------------------------------
struct DecisionConfig {
    double alpha = 3.20; // 自身需求的基础权重（动态注意力 B2；R7：1.5 -> 3.20）
    double beta = 1.0;   // 群体任务的基准权重
    double gamma = 0.0;  // 环境 —— 关闭
    double delta = 0.0;  // 代价（距离） —— 关闭

    // R7 标定 λ=0.20（旧 0.60）：满压只压制 20% -> 有效 α=2.56，仍保留
    // 待命 3.20 > 半压 2.88 > 满压 2.56 的单调梯度；满压据点内有粮时
    // Rest 自身分足以压过 Work(0.85)，让工人主动吃饭而不是硬扛到门控拒绝。
    double alphaGroupSuppression = 0.20;  // λ：动态注意力压制系数（按群体催单紧迫度压低有效 α）

    double switchMargin = 1.15;  // 迟滞：切换余量（无承诺期，当前不可行立即切换）
};

// ---------------------------------------------------------------------------
// 群体层参数
//
// 每个职业读自己的压力：木->Harvest，肉->Hunt，铁->Mine。
// 压力达到阈值（默认 1）派活并令 beta=clamp01(pressure/100)；否则 Standby beta=1.0。
// ---------------------------------------------------------------------------
struct GroupConfig {
    int harvestPressureThreshold = 1;
};

// ---------------------------------------------------------------------------
// v5 职业一次性装备消耗与王国动作打分权重（集中配置，禁止逻辑硬编码）
// ---------------------------------------------------------------------------
struct ProfessionCostConfig {
    int woodcutterWoodCost = 0;  // 伐木工：永久免费
    int woodcutterIronCost = 0;
    int minerWoodCost = 2;       // 矿工：一次性耗木
    int minerIronCost = 0;
    int builderWoodCost = 0;     // 工匠：一次性耗铁
    int builderIronCost = 2;
    int farmerWoodCost = 2;      // 农民：一次性耗木 + 铁（sim_bench 标定铁 1，保障 400 人铁矿预算）
    int farmerIronCost = 1;
    int soldierWoodCost = 0;     // 士兵：预留配置位
    int soldierIronCost = 3;
};

struct KingdomWeights {
    double wHouse = 1.0;
    double wFood = 1.0;
    double wRole = 0.95;
    double wCrisis = 0.50;
    double wEquipCost = 0.15;
    double wDismiss = 0.45;
};

// ---------------------------------------------------------------------------
// 王国层参数
//
// 三类资源各自维护 {target, batchSize}：木 5 / 肉 6 / 铁 9。
// 压力 = clamp(缺口 * 100 / batchSize, 0, pressureMax)；只有回据点交货入库后才重算。
// 据点为任意 width × height（默认 10×10=100 格），不再用只能表达奇数的 radius。
// ---------------------------------------------------------------------------
struct KingdomConfig {
    int pressureMax = 100;
    int woodBatchSize = 5;   // 每批木材目标数 / 木压力参考缺口
    int meatBatchSize = 6;   // 每批肉目标数 / 肉压力参考缺口
    int ironBatchSize = 9;   // 每批铁矿目标数 / 铁压力参考缺口
    int baseWidth = kDefaultBaseWidth;
    int baseHeight = kDefaultBaseHeight;
    // 初始 4 位创世元老（终身锁职，不可转职）：1 伐木工 + 1 工匠（开局待命）+ 1 猎人（开局限定，永不新增）+ 1 矿工。
    int woodcutterCount = 1;  // 开局伐木工数
    int hunterCount = 1;      // 开局猎人数（特殊职业：全游戏仅开局存在，永不分配给新增人口）
    int minerCount = 1;       // 开局矿工数
    int builderCount = 1;     // 开局工匠数（默认 1，开局无工地时待命，有农场即开工）
    int farmerCount = 0;      // 开局农民数（默认 0）

    // 已完工农场存在待播种/待收获格时，farmPressure 至少保持该基线（让农民主动耕作）；
    // 有统一粮食压力时取 max(该压力, 基线)。全在生长时压力归 0，农民回据点省粮。
    int farmPressureFloor = 50;

    // ---- v4/v5 上行饥饿上报 -> 王国自主粮食压力 ----
    // 群体层聚合据点内上报的 satiety <= hungerReportThreshold 成员，汇总为 O(1) GroupSummary 上交王国。
    int hungerReportThreshold = 80;  // 上报 satiety <= 80 视为饥饿
    int hungerTargetSatiety = 90;    // 每位饥饿居民的目标饱食度

    // ---- v5 自主演化经济（--auto-economy；默认关闭，保持手工/旧回归场景可控）----
    // 固定周期外生人口增长（每 100 tick +1 名无职业 Civilian，挨饿照涨），放开 48 人硬上限，
    // 物理上界由 Lv1 理论满房容量 lv1MaxPopulationCap=400 决定。
    bool autonomousEconomy = false;
    int foodCycleSatietyPerPop = 170;         // c_cycle：当前 N 人短期周转窗所需等效饱食/人（sim_bench 标定）
    int foodBufferSatietyPerPop = 8;          // S_buffer：foodPressure 稳态口粮周转余量/人（sim_bench 标定）
    int houseLeadPop = 90;                    // L_house：造完一批住房期间的建造提前量（人数，sim_bench 标定）
    int kingdomDecisionIntervalTicks = 30;    // 自主经济两次完整决策间的冷却 tick
    int populationGrowthIntervalTicks = 100;  // 外生固定周期人口增长间隔（每 100 tick 必涨 1 人，挨饿照涨）
    int lv1MaxPopulationCap = 400;            // Lv1 10x10 理论满房人口上限（100 格 * 4）
    int maxFarmsCap = 18;                     // 防 OOM 工程硬上限（18 座农场足供 400 人口且不挤压造房木材）
    double kingdomSwitchMargin = 1.15;        // 复用 decision.h 迟滞余量（对 Hold 基准的切换门槛）
    ProfessionCostConfig professionCosts;
    KingdomWeights weights;
};

// ---------------------------------------------------------------------------
// 显式视口（仅 --view WxH 时生效）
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
    BuildingConfig building;
    ResidentConfig resident;
    DecisionConfig decision;
    GroupConfig group;
    KingdomConfig kingdom;
    ViewConfig view;

    int frameIntervalMs = 33;  // 两帧之间至少睡多久（只影响观感，逻辑只看整数 tick）
};

}  // namespace tk
