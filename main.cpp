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
        << "TANK KINGDOM —— 终端鱼缸（C++17 / v5 Step 2：三层压缩 + 1x1 住房 + 400 人胜利）\n"
           "\n"
           "默认严格全图：左栏完整 50x50 地图，右栏三层观测面板，不跟随任何实体。\n"
           "终端至少需要 158 列 x 52 行；不够时只显示降级提示，不裁切。\n"
           "v4 Stage 2 个体决策沿用（R7：alpha=3.20, alphaGroupSuppression=0.20, beta=1.0）：无承诺期，\n"
           "动态注意力 B2 按群体催单权重压低有效 alpha（待命/半压/满压=3.20/2.88/2.56），自身饥饿/血量线性归一化；\n"
           "非免疫职业量力而行：精确加权往返饱食门控（零缓冲）买不起不出门，猎人豁免。\n"
           "居民会饿（据点内 Idle 1x / 其余 3x），饱食归 0 后三态生理：猎人进入虚弱 Weakened\n"
           "（不回血、不扣血、仍可打猎归巢）；非免疫职业进入饥饿 Starving（不回血、不可工作、\n"
           "野外原地待命）；v5 取消不死保底：任何饥饿/无家可归者 hp<=0 即真正死亡并原子清理\n"
           "（释放认领、农田绑定与群体缓存）。吃肉恢复 Healthy；猎人吃生肉 2x(+10)，其余职业 +5；\n"
           "据点内上报触发自主肉压并与手动叠加，仅 Healthy 可在 Rest 回血。\n"
           "Round 2 农业：按 4 在据点外围规划一座 3x3 农场 -> 王国按计划缺木自动产生木材压力 ->\n"
           "伐木工砍木入库 -> ⑥-1b 扣木开工 -> 工匠(工匠职业)赴工地逐 tick 施工完工 ->\n"
           "农民(1 对 1 绑定一座完工农场)播种 9 格 -> 55 tick 成熟 -> 收获并背回小麦入库 ->\n"
           "居民吃粮（紧粮时低饱食优先）：猎人优先肉(+10)无肉吃小麦(+3)，非猎人优先小麦(+3)无小麦再吃肉(+5)。\n"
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
           "  --view WxH        显式固定视口，例如 --view 40x15（调试/自动化）\n"
           "                    不传则使用严格全图模式；传了也不跟随 NPC\n"
           "\n"
           "观看:\n"
           "  --speed N         初始倍速：0.5/1/2/5/10/30/100/500（小数可解析，取最近档）\n"
           "                    0.5x 每帧 1 tick 但帧间睡眠翻倍；默认 1x\n"
           "\n"
           "无头 / 自动化:\n"
           "  --script KEYS     用字符串模拟按键（一个 tick 消费一个字符）\n"
            "                    1/w 催木材  2 催肉类  3 催铁矿  4 规划农场  0/S 全部停工\n"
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
    state.hasGroupSummaries = true;
    state.groupSummaries = game.group.summarize(cfg.kingdom, cfg.resident);
    state.totalStarveDeaths = game.totalStarveDeaths;
    state.totalHomelessDeaths = game.totalHomelessDeaths;
    // 开启自主经济时附带基因式人口奖励 R、住房容量与最新王国决策只读快照（默认关不改变旧面板）。
    state.autonomousEconomy = cfg.kingdom.autonomousEconomy;
    if (cfg.kingdom.autonomousEconomy) {
        const tk::WorldEconomyFacts facts = buildEconomyFacts(game, cfg);
        state.kingdomReward = game.kingdom.computeKingdomReward(facts);
        state.housingCapacity = facts.housingCapacity;
        state.maxPopulationCap = facts.maxPopulationCap;
        state.homelessCount = facts.civilians.base.homelessCount +
                              facts.workers.base.homelessCount +
                              facts.soldiers.base.homelessCount;
        state.victory = game.victory;
        state.economyCooldown = game.kingdom.decisionCooldown();
        state.populationGrowthCountdown = game.kingdom.populationGrowthCountdown();
        const std::optional<tk::KingdomDecisionRecord>& record =
            game.kingdom.lastEconomyDecision();
        if (record.has_value()) {
            state.hasEconomyDecision = true;
            state.economyAction = record->chosen;
            state.economyReason = record->reason != nullptr ? record->reason : "";
            state.economyTop = record->top;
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
                  r.hp(), cfg.resident.maxHp, r.isWeakened() ? "是" : "否",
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
    std::cout << "肉类压力 : " << game.kingdom.directive().foodPressure << "\n";
    std::cout << "手动肉压 : " << game.kingdom.manualFoodPressure() << "\n";
    std::cout << "饥饿肉压 : " << game.kingdom.hungerFoodPressure() << "\n";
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
    std::cout << "计划需木 : " << game.buildings.plannedWoodRequired(cfg.building) << "\n";
    std::cout << "累计开工 : " << game.farmsStartedTotal << "\n";
    std::cout << "累计完工 : " << game.farmsCompletedTotal << "\n";
    std::cout << "累计播种 : " << game.cropsSowedTotal << "\n";
    std::cout << "累计收获 : " << game.cropsHarvestedTotal << "\n";
    for (const tk::Building& b : game.buildings.all()) {
        std::cout << "建筑 #" << b.id << " : " << tk::buildingInfo(b.type).labelZh << " (" << b.origin.x
                  << "," << b.origin.y << ") " << b.width << "x" << b.height << " 状态="
                  << tk::buildingStatusName(b.status) << " 进度=" << b.buildProgress << "/"
                  << b.buildNeeded << " 绑定农民=" << b.assignedWorkerId << " 作物[空地"
                  << b.countStage(tk::CropStage::Empty) << " 生长" << b.countStage(tk::CropStage::Growing)
                  << " 成熟" << b.countStage(tk::CropStage::Mature) << "]\n";
    }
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
