// ============================================================================
// main.cpp —— TANK KINGDOM 展示层入口：命令行解析 + 帧循环/倍速 + 渲染适配 + 摘要
// ----------------------------------------------------------------------------
// 模拟编排（Game / startNewGame / tickWorld / runAutonomousEconomy / fingerprintOf）
// 在 simulation.h + src/simulation.cpp，与 tools/sim_bench.cpp 共用同一份真相源；
// 本文件不实现任何世界规则，也不改动七段同步钟或状态指纹。
//
// tick 七段顺序（规格，详见 include/simulation.h）：
//   ① 王国层需求 -> ② 群体层命令 -> ③ 感知 -> ④ 个体决策   【全是只读】
//   ─────────────────────────────────────────────────────────────
//   ⑤ 执行（走/砍/工/农） -> ⑥ 结算（内核落盘） -> ⑦ 计时与指纹   【只有这两段改世界】
// 0.5x 不引入 deltaMs：每帧仍 1 tick，只把帧间睡眠翻倍；--turbo 跳过睡眠。
// 真实时间/终端输入只存在于本文件与 input/renderer/terminal 展示层，绝不进入模拟层。
// ============================================================================
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "input.h"
#include "renderer.h"
#include "simulation.h"
#include "terminal.h"

namespace {

using Clock = std::chrono::steady_clock;

// 共享无头模拟编排层（include/simulation.h）：main 与 sim_bench 的唯一真相源。
using tk::sim::Game;
using tk::sim::buildEconomyFacts;
using tk::sim::fingerprintHex;
using tk::sim::shortFingerprint;
using tk::sim::startNewGame;
using tk::sim::tickWorld;

// ===========================================================================
// 一、命令行
// ===========================================================================
struct Options {
    tk::GameConfig config;
    std::string script;
    int maxFrames = 0;
    int traceEveryTicks = 0;
    double speed = 1.0;       // 仅当 speedSpecified 时生效
    bool speedSpecified = false;
    bool plain = false;
    bool forceColor = false;
    bool turbo = false;
    bool showHelp = false;
    bool viewSpecified = false;
};

void printHelp(const char* program) {
    std::cout
        << "TANK KINGDOM —— 终端鱼缸（C++17 / v5.1：三层压缩 + 1x1 住房 + 400 人胜利 + 观测台改版 + 备料后才落地的农场）\n"
           "\n"
           "默认严格全图：左栏完整 50x50 地图，右栏统一观测台（压力来源/群体聚合/王国规划与决策分数），不跟随任何实体。\n"
           "终端至少需要 158 列 x 52 行；不够时只显示降级提示，不裁切。\n"
           "v4 Stage 2 个体决策沿用（R7：alpha=3.20, alphaGroupSuppression=0.20, beta=1.0）：无承诺期，\n"
           "动态注意力 B2 按群体催单权重压低有效 alpha（待命/半压/满压=3.20/2.88/2.56），自身饥饿/血量线性归一化；\n"
           "非免疫职业量力而行：精确加权往返饱食门控（零缓冲）买不起不出门，猎人豁免。\n"
           "居民会饿（据点内 Idle 1x / 其余 3x），饱食归 0 后三态生理：猎人进入虚弱 Weakened\n"
           "（不回血、不扣血、仍可打猎归巢）；非免疫职业进入饥饿 Starving（不回血、不可工作、\n"
           "野外原地待命）；v5 取消不死保底：任何饥饿/无家可归者 hp<=0 即真正死亡并原子清理\n"
           "（释放认领、农田绑定与群体缓存）。猎人吃生肉 2x(+10)，其余职业 +5；进食使饱食>0 即恢复 Healthy。\n"
           "据点内上报触发自动食物压并与手动叠加。回血：据点内 Rest 且 Healthy、satiety>90（非无家可归）\n"
           "每 10 tick +10 HP（封顶 maxHp）；据点内 Idle/Rest 且 satiety<=90 可提出进食申请。\n"
           "农业：开局不送耕地（农场 规0/施0/完0）。按 4 或自治 PlanFarm 先登记待建意向并预留地块，\n"
           "同时产生 10 木 + 10 铁需求，计入建造来源木压 + 铁压（双压）并自动催料 -> 伐木工砍木、矿工挖铁入库 ->\n"
           "⑥-1b 备齐 10 木 + 10 铁并一次性原子扣除的同一刻，才生成农场实体并开工；\n"
           "工匠必须走到 3x3 农场中心格 origin+(1,1) 才逐 tick 施工（站边缘/邻格不涨进度），\n"
           "农场与住房施工默认同源 8 tick（House 仍沿用旧的占地内/四邻站位）；未备齐木铁的意向不是农场实体。\n"
           "农民(1 对 1 绑定一座完工农场)播种 9 格 -> 55 tick 成熟 -> 收获并背回小麦入库 ->\n"
           "居民吃粮（紧粮时低饱食优先）：猎人优先肉(+10)无肉吃小麦(+3)，非猎人优先小麦(+3)无小麦再吃肉(+5)。\n"
           "树场（v6 Round 2）：按 5 登记 2x3 待建树场意向（20 木，只计木压不计铁压），⑥-1b 备齐 20 木一次性原子扣木、\n"
           "按预留选址生成 TreeFarm 并同刻开工；工匠站中心 origin+(1,1) 读条 8 tick 完工；1 农民 1 对 1 全包：\n"
           "播种 6 格（每格 1 tick）-> 每格独立生长 120 tick 变熟 -> 砍树 6 tick -> 背 1 木回据点交货，该格回空地可再种；\n"
           "成熟树不写 ResourceField、不占自然树上限；左栏字形 计划p/施工h/空地./生长t/成熟Y（避开自然树 T）。\n"
            "右栏三压力真实来源：木/铁=建造(待付建材)+职业(配装受阻)+手动；食物=饥饿上报+自治周转储备+手动肉类订单。\n"
            "群体层显示三群体人数/均饱与五工种人数（据点内最近上报口径）；不再逐人上屏，个体仅画在地图上。\n"
           "右栏 v6 Round 5 战损观测（只读）：第 17 行生态行末追加存活怪物数 怪M；第 28 行死亡拆分 饿/无房/战；\n"
           "存在累计战损（阵亡/毁建/杀怪）或防御压力 > 0 时在受损造物行后插入 战损 阵亡X 毁建Y 杀怪Z | 防压W。\n"
            "右栏 v6 Round 6 士兵观测：左栏士兵画亮青单列 ASCII 'D'（与怪物 M/羊 S/树 T 区分）；右栏第 28 行在士兵人数>0 时追加 战X 补Y。\n"
            "士兵（自治经济在防御压力下征召，一次性 1 木 + 1 铁，转化后不可逆）：150 HP、攻击 20/5 tick、5x5 侦查；\n"
            "群体层双重调度：绕非 Planned 造物/据点外圈闭环巡逻 Patrol，或前往工人受伤(+1)/战斗阵亡(+3)权重最高区域警戒 AreaAlert；\n"
            "随身粮袋 100，每 6 tick 耗 1 点（先粮袋后自身），先扣小麦(+3)再扣肉(+5)可溢出封顶 100；不足返航即回据点补粮；\n"
            "非 Combat 且 Healthy 饱食>90 每 10 tick 回 10 HP（封顶 150）；阵亡时随身粮袋直接丢失；超容时豁免无家可归。\n"
           "初始 4 元老（终身锁职，不可转职）：1 伐木工 + 1 工匠（开局待命）+ 1 猎人（开局限定，\n"
           "永不新增）+ 1 矿工。--builders N / --farmers N 可自定义开局工匠/农民数量。\n"
           "自主演化经济（--auto-economy，默认关）：每 100 tick 固定新增 1 名 Civilian（挨饿照涨），\n"
           "以 R=(N-N_dying)/400 为宏观奖励、4 类瓶颈打分驱动自主建 3x3 农场与据点内 1x1 住房\n"
           "（每座完工净增 +3 床位、单格容量 4 人可叠站，满 100 座 = 400 人）；一次性扣木/铁装备配装，\n"
           "买不起即不可行并自动催料；新增人口绝不默认转伐木工、绝不新增猎人；\n"
           "超出当前住房容量的后生人口 Homeless（禁食禁回血、每 tick 扣 1 血、住房完工即解除）；\n"
           "存活人口达到 400 时触发王国胜利，优雅结束主循环并输出战报与最终指纹。\n"
           "\n"
           "用法: "
        << program
        << " [选项]\n"
           "\n"
           "世界:\n"
           "  --seed N          固定随机种子（0 = 每次随机）\n"
           "  --width N         地图宽（默认 50）\n"
           "  --height N        地图高（默认 50）\n"
           "  --walls N         初始山体密度百分比（默认 10；0 = 空地）\n"
            "  --trees N         初始/自然上限的树数量（默认 12）\n"
           "  --builders N      开局工匠数量（默认 1；新职业，修一切建筑）\n"
           "  --farmers N       开局农民数量（默认 0；新职业，1 对 1 种收农场）\n"
           "  --auto-economy    开启自主演化经济（默认关）：每 100 tick 增口 + 自主建房/农场 + 动态转职/撤回 + 400 人胜利\n"
           "  --no-monsters     关闭怪物刷新与战斗（默认生产开启怪物：每 100 tick 刷 1 只）；仅用于纯经济隔离回归/调试\n"
           "  --view WxH        显式固定视口，例如 --view 40x15（调试/自动化）\n"
           "                    不传则使用严格全图模式；传了也不跟随 NPC\n"
           "\n"
           "观看:\n"
           "  --speed N         初始倍速：0.5/1/2/5/10/30/100/500（小数可解析，取最近档）\n"
           "                    0.5x 每帧 1 tick 但帧间睡眠翻倍；默认 1x\n"
           "\n"
           "无头 / 自动化:\n"
           "  --script KEYS     用字符串模拟按键（一个 tick 消费一个字符）\n"
            "                    1/w 催木材  2 催肉类  3 催铁矿  4 规划农场(待建意向，10 木 + 10 铁双压，⑥-1b 原子扣料后开工)  5 规划树场(2x3，20 木，待建意向)  0/S 全部停工\n"
           "                    [ ] 变速（含 0.5x）  SPACE 暂停  R 重开  Q 退出  . 空帧\n"
           "  --frames N        跑够 N 帧后自动退出\n"
           "  --turbo           不 sleep，全速跑完（世界与正常速度逐位一致）\n"
           "  --trace N         每 N tick 往 stderr 打一行状态（含状态指纹）\n"
           "\n"
           "显示:\n"
           "  --plain           关闭颜色与光标控制（输出被重定向时自动开启）\n"
           "  --color           即使被重定向也保留 ANSI 颜色\n"
           "  -h, --help        显示本帮助\n"
           "\n"
           "确定性自检示例（同种子跑两遍，比较最后一行指纹）:\n"
           "  "
        << program
        << " --seed 7 --script \"1....2....\" --frames 200 --turbo --plain --view 50x50 | findstr 指纹\n";
}

bool parseTwoInts(const char* text, int& a, int& b) {
    return std::sscanf(text, "%dx%d", &a, &b) == 2 || std::sscanf(text, "%d,%d", &a, &b) == 2;
}

bool nextInt(int argc, char** argv, int& i, int& out) {
    if (i + 1 >= argc) return false;
    out = std::atoi(argv[++i]);
    return true;
}

bool parseDoubleStrict(const char* text, double& out) {
    if (text == nullptr || text[0] == '\0') return false;
    char* end = nullptr;
    const double value = std::strtod(text, &end);
    if (end == text || *end != '\0' || !std::isfinite(value)) return false;
    out = value;
    return true;
}

Options parseOptions(int argc, char** argv) {
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        int value = 0;

        if (arg == "-h" || arg == "--help") {
            opt.showHelp = true;
        } else if (arg == "--seed" && nextInt(argc, argv, i, value)) {
            opt.config.map.seed = static_cast<unsigned>(value < 0 ? 0 : value);
        } else if (arg == "--width" && nextInt(argc, argv, i, value)) {
            opt.config.map.width = value;
        } else if (arg == "--height" && nextInt(argc, argv, i, value)) {
            opt.config.map.height = value;
        } else if (arg == "--walls" && nextInt(argc, argv, i, value)) {
            opt.config.map.wallDensityPercent = value;
        } else if (arg == "--trees" && nextInt(argc, argv, i, value)) {
            const int n = std::max(0, value);
            tk::ResourceSpeciesConfig& tree =
                opt.config.resource.species[static_cast<std::size_t>(tk::ResourceType::Tree)];
            tree.initialCount = n;
            tree.naturalCap = n;
        } else if (arg == "--builders" && nextInt(argc, argv, i, value)) {
            opt.config.kingdom.builderCount = std::max(0, value);
        } else if (arg == "--farmers" && nextInt(argc, argv, i, value)) {
            opt.config.kingdom.farmerCount = std::max(0, value);
        } else if (arg == "--auto-economy") {
            opt.config.kingdom.autonomousEconomy = true;
        } else if (arg == "--no-monsters") {
            opt.config.monster.enabled = false;
        } else if (arg == "--speed" && i + 1 < argc) {
            double parsed = 0.0;
            if (parseDoubleStrict(argv[++i], parsed)) {
                opt.speed = parsed;
                opt.speedSpecified = true;
            }
        } else if (arg == "--frames" && nextInt(argc, argv, i, value)) {
            opt.maxFrames = value;
        } else if (arg == "--trace" && nextInt(argc, argv, i, value)) {
            opt.traceEveryTicks = value;
        } else if (arg == "--plain") {
            opt.plain = true;
        } else if (arg == "--color") {
            opt.forceColor = true;
        } else if (arg == "--turbo") {
            opt.turbo = true;
        } else if (arg == "--script" && i + 1 < argc) {
            opt.script = argv[++i];
        } else if (arg == "--view" && i + 1 < argc) {
            int w = 0;
            int h = 0;
            if (parseTwoInts(argv[++i], w, h)) {
                opt.config.view.width = w;
                opt.config.view.height = h;
                opt.viewSpecified = true;
            }
        } else {
            std::cout << "未知参数: " << arg << "（用 --help 查看用法）\n";
            opt.showHelp = true;
        }
    }
    return opt;
}

// ===========================================================================
// 二、倍速档位（0.5x 只影响帧间睡眠，绝不改变逻辑 tick 步长）
// ===========================================================================
constexpr double kSpeedSteps[] = {0.5, 1.0, 2.0, 5.0, 10.0, 30.0, 100.0, 500.0};
constexpr int kSpeedStepCount = static_cast<int>(sizeof(kSpeedSteps) / sizeof(kSpeedSteps[0]));
constexpr int kDefaultSpeedIndex = 1;  // 1x

int nearestSpeedIndex(double requested) {
    int best = 0;
    double bestDiff = std::fabs(requested - kSpeedSteps[0]);
    for (int i = 1; i < kSpeedStepCount; ++i) {
        const double diff = std::fabs(requested - kSpeedSteps[i]);
        if (diff < bestDiff) {
            best = i;
            bestDiff = diff;
        }
    }
    return best;
}

int ticksPerFrameFor(double speed) {
    if (speed < 1.0) return 1;  // 0.5x：每帧仍只跑 1 tick，靠睡眠翻倍降速
    return std::max(1, static_cast<int>(speed));
}

int frameSleepMsFor(double speed, int frameIntervalMs) {
    const int base = std::max(1, frameIntervalMs);
    return speed < 1.0 ? base * 2 : base;  // 0.5x -> frameIntervalMs * 2 ≈ 66ms/tick
}


// 展示层会话状态：倍速只决定每帧跑几个 tick / 睡眠多久，暂停只决定本帧是否推进世界；
// 两者都不进指纹、不进入模拟层。
struct UiState {
    int speedIndex = kDefaultSpeedIndex;
    bool paused = false;

    double speedMultiplier() const { return kSpeedSteps[speedIndex]; }
    int ticksPerFrame() const { return ticksPerFrameFor(speedMultiplier()); }
};

// ===========================================================================
// 三、渲染适配（纯只读快照）
// ===========================================================================
tk::RenderState makeRenderState(const Game& game, const UiState& ui, const tk::GameConfig& cfg,
                                bool plain, const std::string& fullFingerprint) {
    tk::RenderState state;
    state.map = &game.map;
    state.resources = &game.resources;
    state.residents = game.residents.data();
    state.residentCount = game.residents.size();
    state.buildings = &game.buildings;
    state.monsters = &game.monsters;
    state.buildingConfig = &cfg.building;
    state.base = &game.kingdom.base();
    state.directive = &game.kingdom.directive();
    state.order = &game.woodOrder;
    state.meatOrder = &game.meatOrder;
    state.ironOrder = &game.ironOrder;
    state.buildOrder = &game.buildOrder;
    state.farmOrder = &game.farmOrder;
    state.resourceConfig = &cfg.resource;

    state.seed = game.seed;
    state.tick = game.tick;
    state.speedMultiplier = ui.speedMultiplier();
    state.wood = game.wood;
    state.targetWood = game.kingdom.targetWood();
    state.woodDeficit = game.kingdom.deficit(tk::CarryResource::Wood, game.wood);
    state.woodBatchSize = game.kingdom.batchSize(tk::CarryResource::Wood);
    state.meat = game.meat;
    state.targetMeat = game.kingdom.targetMeat();
    state.meatDeficit = game.kingdom.deficit(tk::CarryResource::Meat, game.meat);
    state.meatBatchSize = game.kingdom.batchSize(tk::CarryResource::Meat);
    state.manualMeatPressure = game.kingdom.manualFoodPressure();
    state.hungerMeatPressure = game.kingdom.hungerFoodPressure();
    state.iron = game.iron;
    state.targetIron = game.kingdom.targetIron();
    state.ironDeficit = game.kingdom.deficit(tk::CarryResource::Iron, game.iron);
    state.ironBatchSize = game.kingdom.batchSize(tk::CarryResource::Iron);
    state.manualIronPressure = game.kingdom.manualIronPressure();
    state.autoIronPressure = game.kingdom.autoIronPressure();
    state.wheat = game.wheat;
    state.manualWoodPressure = game.kingdom.manualWoodPressure();
    state.autoWoodPressure = game.kingdom.autoWoodPressure();
    state.wheatDeliveredTotal = game.wheatDeliveredTotal;
    state.wheatEatenTotal = game.wheatEatenTotal;
    // v6 Round 5：三群体摘要只算一次并复用（右栏三群体行与近期战斗阵亡同源）。
    const tk::ThreeGroupSummaries summaries = game.group.summarize(cfg.kingdom, cfg.resident);
    state.hasGroupSummaries = true;
    state.groupSummaries = summaries;
    state.totalStarveDeaths = game.totalStarveDeaths;
    state.totalHomelessDeaths = game.totalHomelessDeaths;
    // v6 Round 5：战损只读观测快照（累计取内核计数；近期战死取三群体 recentCombatDeaths 之和；
    // defensePressure 已随 state.directive 指向 game.kingdom.directive()，无需重复填写）。
    state.totalCombatDeaths = game.combatResidentDeathsTotal;
    state.totalSoldierDeaths = game.totalSoldierDeaths;
    state.buildingsDestroyedByMonsters = game.buildingsDestroyedByMonstersTotal;
    state.monstersKilledTotal = game.monstersKilledTotal;
    state.recentCombatDeaths = summaries.civilians.base.recentCombatDeaths +
                               summaries.workers.base.recentCombatDeaths +
                               summaries.soldiers.base.recentCombatDeaths;
    state.recentBuildingsDestroyed = game.kingdom.recentBuildingsDestroyed();
    // 观测台改版：压力来源拆分 / 待建农场意向 / 关键矿产每格储量上限都是只读快照。
    state.pressureSources = game.kingdom.pressureSources();
    state.pendingFarmPlans = game.kingdom.pendingFarmPlans();
    state.pendingTreeFarmPlans = game.kingdom.pendingTreeFarmPlans();
    state.oreReservePerTile = cfg.map.oreReservePerTile;
    // 规划、住房与增口时钟在手动/自治两种模式下都如实填入（不再只给自治模式）。
    state.autonomousEconomy = cfg.kingdom.autonomousEconomy;
    const tk::WorldEconomyFacts facts = buildEconomyFacts(game, cfg);
    state.housingCapacity = facts.housingCapacity;
    state.maxPopulationCap = facts.maxPopulationCap;
    state.homelessCount = facts.civilians.base.homelessCount +
                          facts.workers.base.homelessCount +
                          facts.soldiers.base.homelessCount;
    state.economyCooldown = game.kingdom.decisionCooldown();
    state.populationGrowthCountdown = game.kingdom.populationGrowthCountdown();
    if (cfg.kingdom.autonomousEconomy) {
        state.kingdomReward = game.kingdom.computeKingdomReward(facts);
        state.victory = game.victory;
        const std::optional<tk::KingdomDecisionRecord>& record =
            game.kingdom.lastEconomyDecision();
        if (record.has_value()) {
            state.hasEconomyDecision = true;
            state.economyAction = record->chosen;
            state.economyReason = record->reason != nullptr ? record->reason : "";
            state.economyTop = record->top;
            state.economyChosenScore = record->chosenScore;
            state.economyDecisionTick = record->tick;
        }
    }
    state.paused = ui.paused;
    state.fingerprint = shortFingerprint(fullFingerprint, 6);
    state.hint =
        "1木材 2肉类 3铁矿 | 0/S停工 | [ ] 变速0.5x | SPACE 暂停 | R 重开 | Q 退出";
    // tickWorld 写入的事件消息（交货/砍倒/狩猎/采矿/枯竭）必须真实送到右栏。
    state.message = game.message;
    if (state.message.empty()) {
        char buffer[160];
        std::snprintf(buffer, sizeof(buffer), "seed=%u   地图 %dx%d   %s", game.seed,
                      game.map.width(), game.map.height(), plain ? "plain 模式" : "彩色模式");
        state.message = buffer;
    }
    return state;
}

std::string residentSummary(const Game& game, std::size_t i, const tk::GameConfig& cfg) {
    const tk::Resident& r = game.residents[i];
    const bool inside = game.kingdom.base().contains(r.position());
    char buffer[512];
    std::snprintf(buffer, sizeof(buffer),
                  "%s #%llu (%d,%d) 状态=%s 背负=%s %d/%d 攻击=%d 手持=%s beta=%.3f [%s] "
                  "饱食=%d/%d 血量=%d/%d 虚弱=%s 生理=%s",
                  tk::roleInfo(r.role()).labelZh, static_cast<unsigned long long>(r.id()),
                  r.position().x, r.position().y, tk::residentStateName(r.state()),
                  tk::carryResourceName(r.carryingType()), r.carryingAmount(), r.carryCapacity(),
                  r.attack(), tk::groupTaskName(r.heldOrder().task), r.heldOrder().weight,
                  inside ? "据点内-已同步" : "野外-沿用旧令", r.satiety(), cfg.resident.maxSatiety,
                  r.hp(), tk::maxHpForRole(r.role(), cfg.resident),
                  r.isWeakened() ? "是" : "否",
                  tk::residentConditionName(r.condition()));
    return buffer;
}

void printSummary(const Game& game, const tk::GameConfig& cfg) {
    const tk::ThreeGroupSummaries groups = game.group.summarize(cfg.kingdom, cfg.resident);
    const int reportedHungry =
        groups.civilians.base.hungryCount + groups.workers.base.hungryCount +
        groups.soldiers.base.hungryCount;
    const int reportedWeakened =
        groups.civilians.base.weakenedCount + groups.workers.base.weakenedCount +
        groups.soldiers.base.weakenedCount;
    const int reportedStarving =
        groups.civilians.base.starvingCount + groups.workers.base.starvingCount +
        groups.soldiers.base.starvingCount;

    std::cout << "\n===== 这一局 =====\n";
    std::cout << "种子     : " << game.seed << "\n";
    std::cout << "地图     : " << game.map.width() << " x " << game.map.height() << "\n";
    std::cout << "经过 tick: " << game.tick << "\n";
    std::cout << "木材     : " << game.wood << "\n";
    std::cout << "目标木材 : " << game.kingdom.targetWood() << "\n";
    std::cout << "木材缺口 : " << game.kingdom.deficit(tk::CarryResource::Wood, game.wood) << "\n";
    std::cout << "木头压力 : " << game.kingdom.directive().woodPressure << "\n";
    std::cout << "手动木压 : " << game.kingdom.manualWoodPressure() << "\n";
    std::cout << "自动木压 : " << game.kingdom.autoWoodPressure() << "\n";
    std::cout << "肉类     : " << game.meat << "\n";
    std::cout << "目标肉类 : " << game.kingdom.targetMeat() << "\n";
    std::cout << "肉类缺口 : " << game.kingdom.deficit(tk::CarryResource::Meat, game.meat) << "\n";
    std::cout << "食物压力 : " << game.kingdom.directive().foodPressure << "\n";
    std::cout << "手动食物压 : " << game.kingdom.manualFoodPressure() << "\n";
    std::cout << "自动食物压 : " << game.kingdom.hungerFoodPressure() << "\n";
    std::cout << "上报饥饿 : " << reportedHungry << "\n";
    std::cout << "上报虚弱 : " << reportedWeakened << "\n";
    std::cout << "上报饥饿态 : " << reportedStarving << "\n";
    std::cout << "三群体   : 居民" << groups.civilians.base.headcount << " 工作"
              << groups.workers.base.headcount << " 士兵" << groups.soldiers.base.headcount
              << " | 饿死" << game.totalStarveDeaths << " 无房死" << game.totalHomelessDeaths
              << "\n";
    if (cfg.kingdom.autonomousEconomy) {
        const tk::WorldEconomyFacts facts = buildEconomyFacts(game, cfg);
        const double reward = game.kingdom.computeKingdomReward(facts);
        char rewardText[32];
        std::snprintf(rewardText, sizeof(rewardText), "%.4f", reward);
        std::cout << "奖励分   : " << rewardText << " (" << game.residents.size() << "/"
                  << facts.maxPopulationCap << ")\n";
        std::cout << "住房容量 : " << game.residents.size() << "/" << facts.housingCapacity << "\n";
        std::cout << "住房状态 : 规划" << facts.plannedHouses << " 施工" << facts.buildingHouses
                  << " 完工" << facts.completedHouses << " (自动规划" << game.totalHousesAutoPlanned
                  << " 累计完工" << game.housesCompletedTotal << ")\n";
        std::cout << "自动建农场数 : " << game.totalFarmsAutoPlanned << "\n";
        std::cout << "自然增口 : " << game.totalPopulationGrown << "\n";
        std::cout << "动态转职 : " << game.totalRoleReassignments << "\n";
        std::cout << "撤回居民 : " << game.totalDismissals << "\n";
        std::cout << "装备耗木 : " << game.equipWoodSpentTotal << "\n";
        std::cout << "装备耗铁 : " << game.equipIronSpentTotal << "\n";
        std::cout << "增长周期 : " << cfg.kingdom.populationGrowthIntervalTicks << "\n";
        if (game.victory) {
            std::cout << "王国胜利 : 是 (耗时 " << game.victoryTick << " tick | 完工住房"
                      << facts.completedHouses << " 完工农场" << facts.completedFarms << " | 饿死"
                      << game.totalStarveDeaths << " 无房死" << game.totalHomelessDeaths << ")\n";
        }
    }
    std::cout << "累计交肉 : " << game.meatDeliveredTotal << "\n";
    std::cout << "累计吃肉 : " << game.meatEatenTotal << "\n";
    std::cout << "小麦     : " << game.wheat << "\n";
    std::cout << "累计交麦 : " << game.wheatDeliveredTotal << "\n";
    std::cout << "累计吃麦 : " << game.wheatEatenTotal << "\n";
    std::cout << "铁矿     : " << game.iron << "\n";
    std::cout << "目标铁矿 : " << game.kingdom.targetIron() << "\n";
    std::cout << "铁矿缺口 : " << game.kingdom.deficit(tk::CarryResource::Iron, game.iron) << "\n";
    std::cout << "铁矿压力 : " << game.kingdom.directive().ironPressure << "\n";
    std::cout << "手动铁压 : " << game.kingdom.manualIronPressure() << "\n";
    std::cout << "自动铁压 : " << game.kingdom.autoIronPressure() << "\n";
    std::cout << "建造压力 : " << game.kingdom.directive().buildPressure << "\n";
    std::cout << "农耕压力 : " << game.kingdom.directive().farmPressure << "\n";
    std::cout << "农场规划 : " << game.buildings.plannedCount(tk::BuildingType::Farm) << "\n";
    std::cout << "农场施工 : " << game.buildings.underConstructionCount(tk::BuildingType::Farm) << "\n";
    std::cout << "农场完工 : " << game.buildings.completedCount(tk::BuildingType::Farm) << "\n";
    std::cout << "树场规划 : " << game.buildings.plannedCount(tk::BuildingType::TreeFarm) << "\n";
    std::cout << "树场施工 : " << game.buildings.underConstructionCount(tk::BuildingType::TreeFarm) << "\n";
    std::cout << "树场完工 : " << game.buildings.completedCount(tk::BuildingType::TreeFarm) << "\n";
    std::cout << "计划需木 : " << game.buildings.plannedWoodRequired(cfg.building) << "\n";
    std::cout << "待建农场意向 : " << game.kingdom.pendingFarmPlans() << "\n";
    std::cout << "待建树场意向 : " << game.kingdom.pendingTreeFarmPlans() << "\n";
    std::cout << "累计开工 : " << game.farmsStartedTotal << "\n";
    std::cout << "累计完工 : " << game.farmsCompletedTotal << "\n";
    std::cout << "树场累计开工 : " << game.treeFarmsStartedTotal << "\n";
    std::cout << "树场累计完工 : " << game.treeFarmsCompletedTotal << "\n";
    std::cout << "累计播种 : " << game.cropsSowedTotal << "\n";
    std::cout << "累计收获 : " << game.cropsHarvestedTotal << "\n";
    for (const tk::Building& b : game.buildings.all()) {
        std::cout << "建筑 #" << b.id << " : " << tk::buildingInfo(b.type).labelZh << " (" << b.origin.x
                  << "," << b.origin.y << ") " << b.width << "x" << b.height << " 状态="
                  << tk::buildingStatusName(b.status) << " 进度=" << b.buildProgress << "/"
                  << b.buildNeeded << " 绑定农民=" << b.assignedWorkerId << " 血量=" << b.hp << "/"
                  << b.maxHp << " 作物[空地"
                  << b.countStage(tk::CropStage::Empty) << " 生长" << b.countStage(tk::CropStage::Growing)
                  << " 成熟" << b.countStage(tk::CropStage::Mature) << "]\n";
    }
    // v6 Round 5：战损与防御只读观测（纯 std::cout 追加；既有行格式逐字不变，旧正则不受影响）。
    const int recentCombatDeaths = groups.civilians.base.recentCombatDeaths +
                                   groups.workers.base.recentCombatDeaths +
                                   groups.soldiers.base.recentCombatDeaths;
    std::cout << "怪物存活 : " << game.monsters.size() << "\n";
    std::cout << "累计刷怪 : " << game.monstersSpawnedTotal << "\n";
    std::cout << "累计杀怪 : " << game.monstersKilledTotal << "\n";
    std::cout << "战死居民 : " << game.combatResidentDeathsTotal << "\n";
    std::cout << "士兵阵亡 : " << game.totalSoldierDeaths << "\n";
    std::cout << "毁建数   : " << game.buildingsDestroyedByMonstersTotal << "\n";
    std::cout << "近期战死 : " << recentCombatDeaths << "\n";
    std::cout << "近期毁建 : " << game.kingdom.recentBuildingsDestroyed() << "\n";
    std::cout << "近期造物受损 : " << game.kingdom.recentBuildingDamageHp() << "\n";
    std::cout << "防御压力 : " << game.kingdom.directive().defensePressure << "\n";
    std::cout << "士兵就绪 : " << groups.soldiers.readyCount << " 战斗 " << groups.soldiers.combatCount
              << " 补粮 " << groups.soldiers.resupplyCount << "\n";
    std::cout << "剩余树   : " << game.resources.countType(tk::ResourceType::Tree) << "\n";
    for (int i = 0; i < tk::kResourceTypeCount; ++i) {
        const tk::ResourceType t = static_cast<tk::ResourceType>(i);
        const tk::ResourceInfo& info = tk::resourceInfo(t);
        std::cout << "生态 " << info.name << " : " << game.resources.countNatural(t) << "/"
                  << cfg.resource.of(i).naturalCap << "\n";
    }
    std::cout << "铁矿脉   : " << game.map.oreTileCount() << " 格 | 总储量 "
              << game.map.totalOreReserve() << "\n";
    const tk::KingdomBase& base = game.kingdom.base();
    std::cout << "王国据点 : (" << base.center.x << "," << base.center.y << ") 范围 "
              << base.width << "x" << base.height << " 等级 " << base.level << "\n";
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        std::cout << "居民 #" << (i + 1) << "  : " << residentSummary(game, i, cfg) << "\n";
    }
    std::cout << "手动注入 : " << game.kingdom.manualInjections() << " 次\n";
    std::cout << "累计交木 : " << game.woodDeliveredTotal << "\n";
    std::cout << "累计耗木 : " << game.woodSpentTotal << "\n";
    std::cout << "累计耗铁 : " << game.ironSpentTotal << "\n";
    std::cout << "累计修复 : " << game.repairsAppliedTotal << "\n";
    std::cout << "累计修血 : " << game.repairHpRestoredTotal << "\n";
    std::cout << "累计修满 : " << game.repairsCompletedTotal << "\n";
    std::cout << "受损造物 : " << game.buildings.damagedBuildingCount() << "\n";
    std::cout << "随机抽样 : " << game.rng.draws() << " 次\n";
    std::cout << "状态指纹 : " << fingerprintHex(game) << "\n";
}

// ===========================================================================
// 五、主循环
// ===========================================================================
int runGame(const Options& opt) {
    const bool plain = opt.plain || (!opt.forceColor && !tk::terminal::isTty());

    tk::terminal::ConsoleSession session(!plain);

    // 默认严格全图：视口尺寸取地图实际宽高（默认50x50）。仅显式 --view 才覆盖。
    tk::ViewConfig viewport = opt.config.view;
    if (!opt.viewSpecified) {
        viewport.width = opt.config.map.width;
        viewport.height = opt.config.map.height;
    }
    tk::Renderer renderer(viewport, !plain, opt.viewSpecified);
    renderer.setAppendMode(plain);

    tk::Input input;
    if (!opt.script.empty()) input.useScript(opt.script);

    unsigned seed = opt.config.map.seed;
    if (seed == 0) {
        std::random_device device;  // 仅用于未指定种子时挑一个初始种子，不参与世界逻辑
        seed = (static_cast<unsigned>(device()) << 1) ^ static_cast<unsigned>(device());
        if (seed == 0) seed = 1;
    }

    // 展示层会话状态由初始 --speed/暂停复位；重开（R）与首次开局一致。
    UiState ui;
    const auto resetUi = [&opt, &ui]() {
        ui.speedIndex = kDefaultSpeedIndex;
        if (opt.speedSpecified) ui.speedIndex = nearestSpeedIndex(opt.speed);
        ui.paused = false;
    };
    resetUi();

    Game game = startNewGame(opt.config, seed);

    tk::terminal::Size termSize = tk::terminal::size();
    renderer.resize(termSize.columns, termSize.rows);
    renderer.reset();

    int frames = 0;
    bool running = true;
    auto nextFrame = Clock::now();

    while (running) {
        const tk::terminal::Size nowSize = tk::terminal::size();
        if (nowSize.columns != termSize.columns || nowSize.rows != termSize.rows) {
            termSize = nowSize;
            renderer.resize(termSize.columns, termSize.rows);
            renderer.reset();
        }

        const auto restart = [&]() {
            seed = seed * 1664525u + 1013904223u;
            if (seed == 0) seed = 1;
            game = startNewGame(opt.config, seed);
            resetUi();
            renderer.reset();
        };
        const auto applyMeta = [&](const tk::InputState& in) -> bool {
            if (in.quit) {
                running = false;
                return false;
            }
            if (in.restart) {
                restart();
                return false;
            }
            if (in.togglePause) ui.paused = !ui.paused;
            if (in.speedUp) ui.speedIndex = std::min(ui.speedIndex + 1, kSpeedStepCount - 1);
            if (in.speedDown) ui.speedIndex = std::max(ui.speedIndex - 1, 0);
            return true;
        };

        if (input.scriptMode()) {
            // 脚本输入是 tick 级：一个 tick 消费一个字符；倍速只改"一帧跑几个 tick"。
            const int steps = ui.paused ? 1 : ui.ticksPerFrame();
            for (int i = 0; i < steps && running; ++i) {
                const tk::InputState tickInput = input.poll();
                if (!applyMeta(tickInput)) break;
                if (!ui.paused) {
                    tickWorld(game, tickInput, opt.config);
                    if (game.victory) {
                        running = false;
                        break;
                    }
                }
            }
        } else {
            // 真实键盘：帧级输入；一次按键只作用于本帧第一个 tick。
            const tk::InputState in = input.poll();
            if (applyMeta(in) && !ui.paused) {
                const int steps = ui.ticksPerFrame();
                for (int i = 0; i < steps; ++i) {
                    tickWorld(game, i == 0 ? in : tk::InputState{}, opt.config);
                    if (game.victory) {
                        running = false;
                        break;
                    }
                }
            }
        }

        const std::string fullFp = fingerprintHex(game);
        renderer.draw(makeRenderState(game, ui, opt.config, plain, fullFp));

        if (opt.traceEveryTicks > 0 &&
            game.tick % static_cast<std::uint64_t>(opt.traceEveryTicks) == 0) {
            const tk::ThreeGroupSummaries tg =
                game.group.summarize(opt.config.kingdom, opt.config.resident);
            const int traceHungry =
                tg.civilians.base.hungryCount + tg.workers.base.hungryCount +
                tg.soldiers.base.hungryCount;
            const int traceWeak =
                tg.civilians.base.weakenedCount + tg.workers.base.weakenedCount +
                tg.soldiers.base.weakenedCount;
            const int traceStarving =
                tg.civilians.base.starvingCount + tg.workers.base.starvingCount +
                tg.soldiers.base.starvingCount;
            std::fprintf(stderr,
                         "# tick=%-6llu hash=%s wood=%-3d meat=%-3d iron=%-3d press=%d/%d/%d "
                         "trees=%-3d ore=%-3d residents=%zu",
                         static_cast<unsigned long long>(game.tick), fullFp.c_str(),
                         game.wood, game.meat, game.iron, game.kingdom.directive().woodPressure,
                         game.kingdom.directive().foodPressure,
                         game.kingdom.directive().ironPressure,
                         game.resources.countType(tk::ResourceType::Tree), game.map.oreTileCount(),
                         game.residents.size());
            for (std::size_t i = 0; i < game.residents.size(); ++i) {
                const tk::Resident& r = game.residents[i];
                std::fprintf(stderr, " | #%zu %s %s (%d,%d) %s %d/%d", i + 1,
                             tk::residentRoleName(r.role()), tk::residentStateName(r.state()),
                             r.position().x, r.position().y, tk::carryResourceName(r.carryingType()),
                             r.carryingAmount(), r.carryCapacity());
            }
            std::fprintf(stderr,
                         " | manualMeat=%d hungerMeat=%d hungry=%d weak=%d meatIn=%d meatOut=%d starving=%d",
                         game.kingdom.manualFoodPressure(), game.kingdom.hungerFoodPressure(),
                         traceHungry, traceWeak, game.meatDeliveredTotal,
                         game.meatEatenTotal, traceStarving);
            for (std::size_t i = 0; i < game.residents.size(); ++i) {
                const tk::Resident& r = game.residents[i];
                std::fprintf(stderr,
                             " | #%zu sat=%d hp=%d weak=%d eatCd=%d starveCd=%d starving=%d",
                             i + 1, r.satiety(), r.hp(), r.isWeakened() ? 1 : 0, r.eatCooldown(),
                             r.starveDamageCooldown(), r.isStarving() ? 1 : 0);
            }
            std::fprintf(stderr, "\n");
        }

        ++frames;
        if (opt.maxFrames > 0 && frames >= opt.maxFrames) running = false;

        // --- 帧率控制：只影响观感，不影响逻辑 ---
        if (!opt.turbo) {
            const int sleepMs = frameSleepMsFor(ui.speedMultiplier(), opt.config.frameIntervalMs);
            nextFrame += std::chrono::milliseconds(sleepMs);
            std::this_thread::sleep_until(nextFrame);
            if (Clock::now() - nextFrame > std::chrono::milliseconds(250)) {
                nextFrame = Clock::now();
            }
        }
    }

    if (!plain) std::cout << "\x1b[2J\x1b[H";
    printSummary(game, opt.config);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const Options opt = parseOptions(argc, argv);
    if (opt.showHelp) {
        printHelp(argv[0]);
        return 0;
    }
    return runGame(opt);
}
