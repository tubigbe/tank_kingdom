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

// 建筑默认施工工期（tick）：农场与住房共用的唯一默认基准。
// BuildingConfig::farmBuildTicks / houseBuildTicks 的默认值都取它（8），
// 每 tick 推进 1 点进度；两个字段仍各自保留，可按建筑类型单独覆盖。
inline constexpr int kDefaultBuildingBuildTicks = 8;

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
// 通用建筑参数（Round 2：农场 3x3；v6 Round 2：新增树场 2x3）
//
// 建筑底座是通用的：BuildingType::Farm 只是静态表里的第一个条目，未来加前哨站等
// 新建筑只需扩枚举 + BuildingInfo 表 + 本结构体参数，不改编排/工匠逻辑。
// 农场地块硬约束 3x3（FarmTile crops 固定 9 格，行优先 dy*width+dx）。
// ---------------------------------------------------------------------------
struct BuildingConfig {
    int farmWidth = 3;           // 农场地块宽（硬约束 3）
    int farmHeight = 3;          // 农场地块高（硬约束 3）
    // ---- v6 Round 1：造物分类生命值与新造价 ----
    int workBuildingMaxHp = 200;  // 工作造物默认最大生命值（农场/树场通用；负数钳制为 1）
    int houseMaxHp = 100;         // 居民造物住房默认最大生命值（负数钳制为 1）
    int farmWoodCost = 10;        // 开工一座农场消耗的木材数（⑥-1b 与铁一次性原子扣除）
    int farmIronCost = 10;        // 开工一座农场消耗的铁矿数（规划意向同时计入木压 + 铁压）
    int farmBuildTicks = kDefaultBuildingBuildTicks;  // 工匠在农场中心读条施工总 tick（每 tick 推进 1 点进度；默认 8，与住房同源，可按类型覆盖）
    int wheatGrowTicks = 55;     // 小麦从播种到成熟的生长 tick（⑥-5 tickCrops）
    int wheatYieldPerTile = 3;   // 单格成熟小麦收获量（9 格满收 27 小麦；R7：4 -> 3 收敛过度囤麦）

    // ---- v6 Round 2：树场（工作造物 2x3，二十木，每格独立生长 120 tick，一树一木）----
    int treeFarmWidth = 2;                  // 树场占地宽（格）；2x3=6 格，复用 9 格 FarmTile 数组
    int treeFarmHeight = 3;                 // 树场占地高（格）
    int treeFarmWoodCost = 20;              // 树场造价：20 木（ironCost 恒 0）
    int treeFarmBuildTicks = kDefaultBuildingBuildTicks;  // 树场施工工期（默认 8，与农场/住房同源）
    int treeFarmGrowTicks = 120;            // 每格种植后独立生长到成熟树的 tick（与 Tree.respawnIntervalTicks 一致）
    int treeFarmYieldPerTile = 1;           // 每棵成熟树产木量（1 木）

    // ---- v5 Step 2：1x1 住房（仅据点内普通 Floor，单格容量 1 -> 4，净增 +3）----
    int houseWoodCost = 1;        // 开工一座 1x1 住房消耗木材（由 sim_bench 标定）
    int houseIronCost = 1;        // 开工一座 1x1 住房消耗铁矿（由 sim_bench 标定）
    int houseBuildTicks = kDefaultBuildingBuildTicks;  // 工匠修建一座 1x1 住房的施工 tick（默认 8，与农场同源，可按类型覆盖）
    int houseTileCapacity = 4;    // 完工住房单格可容纳人数（Lv1 10x10 满房 = 400）
    int maxConcurrentHouses = 4;  // 同时在途（Planned + UnderConstruction）住房上限

    // ---- v6 Round 3：工匠修复（基准每 tick 回复 20 HP，材料每 tick 由内核 ⑥ 权威扣除）----
    // 缺料折算口径（用户已拍板，唯一权威报价函数 BuildingField::quoteRepairTick）：
    //   农场  ：必须木铁成对，每 tick 同时扣 farmRepairWoodPerTick 木 + farmRepairIronPerTick 铁，
    //           缺任一种本 tick 不修（0 HP / 0 料）；
    //   树场  ：满档（缺失 > 半档）扣 treeFarmRepairWoodPerTick 木修满档 HP；只剩 1 木或缺口 <= 半档时
    //           扣半档木 treeFarmRepairWoodPerTick/2（默认 1 木）修半档 HP；0 木不修；
    //   住房  ：固定扣 houseRepairWoodPerTick 木 / tick，无论受损多少（只要仍受损且有 1 木）。
    int repairHpPerTick = 20;            // 基准修复速度（每个有效修复 tick 回复的 HP 上限，封顶 maxHp）
    int farmRepairWoodPerTick = 1;       // Farm 每 tick 修复木耗（必须与铁成对）
    int farmRepairIronPerTick = 1;       // Farm 每 tick 修复铁耗（必须与木成对）
    int treeFarmRepairWoodPerTick = 2;   // TreeFarm 满档每 tick 修复木耗（半档为其 ceil(/2)，默认 1 木修 10 HP）
    int houseRepairWoodPerTick = 1;      // House 固定每 tick 修复木耗（无论受损多少）

    // ---- v6 Round 3：工匠“新建 vs 修复”动态打分权重（无硬阈值、无硬优先级）----
    //   Repair       score = repairDamageWeight * damageSeverity + repairProximityWeight * proximity
    //   Construction score = buildUrgencyWeight * (buildBaseUrgency + buildProgressBonus * progressRatio)
    //                        + buildProximityWeight * proximity
    //   proximity = 1 / (1 + T_trip / builderTaskDistanceRefTicks)
    // damageSeverity = (maxHp - hp) / max(1, maxHp)，progressRatio = buildProgress / max(1, buildNeeded)。
    // 任何 0 < hp < maxHp 的受损度都会线性进入 Repair 分（无最小受损门槛）；分数完全由本组权重决定。
    double repairDamageWeight = 1.0;        // 受损度对修复分的主导权重
    double repairProximityWeight = 0.25;    // 修复目标可达性（更近的往返）加成
    double buildUrgencyWeight = 1.0;        // 新建紧迫度整体缩放（与修复分同量纲竞争）
    double buildBaseUrgency = 0.50;         // 新建工地的基础紧迫度（有 UnderConstruction 即存在）
    double buildProgressBonus = 0.30;       // 已推进施工进度的追加紧迫度（0..1 进度线性）
    double buildProximityWeight = 0.25;     // 新建工地可达性加成
    int builderTaskDistanceRefTicks = 40;    // 往返耗时归一化参考（proximity=1/(1+T_trip/ref)）
};

// ---------------------------------------------------------------------------
// v6 Round 4：统一攻击模块（CombatConfig）与怪物（MonsterConfig）
// ----------------------------------------------------------------------------
// 【一个数只出现一次】CombatConfig 是伤害表与统一攻击间隔的唯一基准：
//   士兵 20 / 怪物 20 / 猎人 20 / 其余工人 4（士兵的 20%）/ 平民 0 / 王国造物 0；
//   所有攻击（猎人打动物、猎人/工人打怪物、怪物打居民/造物）一律 5 tick 一次。
// ResidentConfig::hunterAttack / hunterAttackIntervalTicks 与 MonsterConfig 的
// 攻击字段都直接引用 CombatConfig 的默认值，保证不出现双口径。
// 冷却语义唯一实现在 include/combat.h 的 tickAttackCooldown / triggerAttackCooldown。
// ---------------------------------------------------------------------------
struct CombatConfig {
    int attackIntervalTicks = 5;   // 全员统一攻击间隔：相邻两次伤害严格间隔 5 tick
    int soldierAttack = 20;        // 士兵每次近战伤害（§1.2 / §5.2）
    int monsterAttack = 20;        // 怪物每刀伤害
    int hunterAttack = 20;         // 猎人每刀伤害（打动物与打怪物统一）
    int workerAttack = 4;          // 其余工人（伐木工/矿工/工匠/农民）：士兵 20 的 20%
    int civilianAttack = 0;        // 平民不可攻击
    int workerDetectRadius = 1;    // 工人主动迎击感知半径 1（3x3 九宫格）
};

struct MonsterConfig {
    bool enabled = true;           // 生产默认开启；--no-monsters 仅用于隔离纯经济回归/调试
    int maxHp = 75;                // 怪物最大生命值（士兵 150 的一半）
    int attack = CombatConfig{}.monsterAttack;              // 怪物每刀伤害 20（与统一伤害表同源）
    int attackIntervalTicks = CombatConfig{}.attackIntervalTicks;  // 统一 5 tick/次
    int chaseMoveIntervalTicks = 4;   // 追击：平地 4 tick/格，水里 2 倍 = 8
    int wanderMoveIntervalTicks = 8;  // 游走：平地 8 tick/格，水里 2 倍 = 16
    int detectRadius = 1;             // 3x3 九宫格
    int spawnIntervalTicks = 100;     // 每 100 tick 刷 1 只（第 100 tick 首刷，tick 0 不刷；不设上限）
};

// 水里移动/攻击间隔的 2 倍代价（居民与怪物共用同一常量，避免散落魔法数字）。
inline constexpr int kWaterMoveIntervalMultiplier = 2;
// 统一攻击间隔（冷却触发顺序严格为 5 tick/次）的唯一编译期常量。
inline constexpr int kUnifiedAttackIntervalTicks = CombatConfig{}.attackIntervalTicks;

// ---------------------------------------------------------------------------
// 居民参数
//
// hp / satiety / armor 是 α 项以后要用的状态量，现在挂常量、不参与决策。
// 角色（ResidentRole）决定攻击力与背负上限：
//   伐木工：attack=0, 背 1 木材；砍伐耗时来自 ResourceInfo(Tree)=6。
//   v6 Round 4 统一伤害表：猎人 attack=20（打动物/打怪物统一），攻速 5 tick/刀；
//   其余工人 attack=4（士兵 20 的 20%），平民 0，士兵预留 20；数值唯一来源见 CombatConfig。
//   矿工  ：背 3 铁矿，读条 10 tick/趟。
// 地形移动基础间隔 moveIntervalTicks=2：平地 2 tick/格，水里代价 2 -> 4 tick/格。
// ---------------------------------------------------------------------------
struct ResidentConfig {
    int maxHp = 100;
    int maxSatiety = 100;
    int maxArmor = 0;

    // ---- v6 Round 6：士兵本体（§1.2~§1.5，全部集中配置）----
    // 士兵最大生命值 150（普通居民 maxHp=100）；所有存活状态下饱食消耗点恒为 6
    // （工作状态 satietyDrainWork=3 的 2 倍 -> 每 satietyCostPerPoint/soldierSatietyDrain=6 tick 掉 1 点）；
    // 随身粮袋容量 100 点等效饱食度；5x5 侦查 = 切比雪夫半径 2。
    int soldierMaxHp = 150;
    int soldierSatietyDrain = 6;
    int soldierFoodPouchCap = 100;
    int soldierDetectRadius = 2;

    int moveIntervalTicks = 2;  // 在普通地面走一格的基础间隔（tick）
    int carryCapacity = 1;      // 伐木工一次能背的木材数

    int hunterAttack = CombatConfig{}.hunterAttack;                           // v6 R4：20（与统一伤害表同源；原 15）
    int hunterAttackIntervalTicks = CombatConfig{}.attackIntervalTicks;       // v6 R4：5（与统一攻击间隔同源；原 2）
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
    int farmerTreeHarvestTicks = 6; // 农民在树场单格砍成熟树读条 tick（与 ResourceInfo(Tree).harvestTicks 一致）
    int farmerTreeCarryCapacity = 1;  // 农民在树场单趟背负木材上限（1 木；小麦仍用 farmerCarryCapacity）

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
    // 只有 Healthy && satiety_ > restExitSatiety && !homeless_ 可在据点 Rest 回血；吃粮使 satiety_>0 恢复 Healthy。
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
    int eatTriggerSatiety = 90;            // 据点内 Idle/Rest 可申请进食的上限（satiety <= 90；含等号，v6 全职业拉平）
    int eatCooldownTicks = 4;              // 吃生肉冷却（防单 tick 连吃）

    // Stage 2：据点内 Rest 回血与野外饥饿/受伤自主 Return 门控。
    int restHealIntervalTicks = 10;  // Rest 在据点内且 Healthy && satiety > restExitSatiety 时每隔多少 tick 回一次血
    int restHealAmount = 10;         // Rest 每次回血量（v6 全职业拉平；封顶 maxHp）
    int restExitSatiety = 90;        // Rest 进食/回血门槛（satiety < 90 为进食可 Rest；satiety > 90 为回血可 Rest）
    int hungryReturnThreshold = 50;  // 野外空手时饱食 <=50（或不满血）允许 Return 参与 α vs β 竞争

    // 士兵每消耗 1 点随身粮/饱食所需的 tick 数（默认 satietyCostPerPoint/soldierSatietyDrain = 36/6 = 6）。
    // 补粮/返航阈值公式统一引用本函数，避免在逻辑层散落魔法数字 6。
    [[nodiscard]] int soldierTicksPerFoodPoint() const {
        const int drain = soldierSatietyDrain > 0 ? soldierSatietyDrain : 1;
        const int cost = satietyCostPerPoint > 0 ? satietyCostPerPoint : 1;
        const int ticks = cost / drain;
        return ticks > 0 ? ticks : 1;
    }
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

    // ---- v6 Round 6：士兵群体层双重调度（§6.3）----
    // 地图固定划分为 alertZoneCols x alertZoneRows 个区域（默认 5x5=25；50x50 每区 10x10）。
    // 工人受伤权重 +1、战斗阵亡权重 +3；最高区权重达到 soldierAreaAlertThreshold 阈值时可单兵派 AreaAlert。
    int alertZoneCols = 5;
    int alertZoneRows = 5;
    int workerInjuryHazardWeight = 1;
    int workerDeathHazardWeight = 3;
    int soldierAreaAlertThreshold = 3;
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
    int soldierWoodCost = 1;     // 士兵：一次性造价 1 木 + 1 铁（v6 §1.1 拍板）
    int soldierIronCost = 1;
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
    int meatBatchSize = 6;   // 每批肉目标数 / 食物压力参考缺口（手动肉类订单仍走这一批）
    int ironBatchSize = 9;   // 每批铁矿目标数 / 铁压力参考缺口
    int baseWidth = kDefaultBaseWidth;
    int baseHeight = kDefaultBaseHeight;
    // 初始 4 位创世元老（终身锁职，不可转职）：1 伐木工 + 1 工匠（开局待命）+ 1 猎人（开局限定，永不新增）+ 1 矿工。
    int woodcutterCount = 1;  // 开局伐木工数
    int hunterCount = 1;      // 开局猎人数（特殊职业：全游戏仅开局存在，永不分配给新增人口）
    int minerCount = 1;       // 开局矿工数
    int builderCount = 1;     // 开局工匠数（默认 1，开局无工地时待命，有农场即开工）
    int farmerCount = 0;      // 开局农民数（默认 0）
    // v6 Round 5：开局士兵数显式保留默认 0（§6.2：开局士兵数默认暂定 0；>0 时 startNewGame 按此生成）。
    int soldierCount = 0;

    // ---- v6 Round 5：王国战损信号窗口与防御压力（§6.1/§6.2，全部集中在此，逻辑层零魔法数字）----
    // 近期窗口：死亡事件（饿死/无家可归死/战斗阵亡）与造物战斗受损/被毁记录在
    // [tick - casualtyWindowTicks, tick] 内有效；超过窗口且无新战损即被裁剪、防御压力自动衰减回 0。
    int casualtyWindowTicks = 300;             // 近期战损窗口长度（tick；300 tick 无新战损即衰减）
    int defenseCombatDeathWeight = 35;         // 近期每 1 名战斗阵亡居民贡献的防御压力点
    int defenseBuildingDestroyedWeight = 45;   // 近期每 1 座被怪物摧毁的造物贡献的防御压力点
    int defenseBuildingDamageHpScale = 5;      // 近期造物累计受损每 5 HP 折 1 点压力（>0 至少 1 点）
    int soldierTargetDivisor = 25;             // 动态目标士兵数 = ceil(defensePressure / divisor)
    double soldierDefenseSaturation = 0.35;    // 有效防御瓶颈 bDef 随已有士兵数柔和衰减：1/(1+saturation*N)
    int soldierReplacementCap = 4;             // 累计士兵阵亡折算的补员目标上限（防无上限狂招）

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
    int maxTreeFarmsCap = 18;                 // 树场工程总量上限（含规划/施工/完工/待建意向；避免无木连按 5 无限积压）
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
    CombatConfig combat;    // v6 Round 4：统一攻击间隔与伤害表（唯一基准）
    MonsterConfig monster;  // v6 Round 4：怪物（生产默认 enabled=true）
    DecisionConfig decision;
    GroupConfig group;
    KingdomConfig kingdom;
    ViewConfig view;

    int frameIntervalMs = 33;  // 两帧之间至少睡多久（只影响观感，逻辑只看整数 tick）
};

}  // namespace tk
