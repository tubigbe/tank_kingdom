// ============================================================================
// main.cpp —— TANK KINGDOM 编排：七段同步钟 + 状态指纹 + 渲染适配
// ----------------------------------------------------------------------------
// 一个 tick 的顺序是规格，不是实现细节：
//   ① 王国层   按输入注入需求 / 由缺口重算压力  -> KingdomDemand 【只读世界】
//   ② 群体层   压力翻译为任务 + 动态 beta        -> GroupOrder    【只读世界】
//   ③ 个体感知 据点内同步 heldOrder_，冻结世界事实               【只读世界】
//   ④ 个体决策 打分、选状态、规划目标（2 人全部完成，才进入 ⑤）
//   ─────────────────────────────────────────────────────────────
//   ⑤ 执行     走一步 / 砍倒（只增加背负） / 回据点交货（申报）
//   ⑥ 结算     内核落账 game.wood += woodGained；王国按剩余缺口重算压力；
//              ResourceField::tickRespawn 定时自然刷新
//   ⑦ 计时与指纹（由 fingerprintOf 在需要时计算）
//
// ①②③④ 全部完成前世界不变；只有 ⑤⑥ 修改世界。个体砍到树只增加自己的
// carryingWood_，绝不直接加木材；木材的权威账本只有 game.wood。
// ============================================================================
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "config.h"
#include "contract.h"
#include "fingerprint.h"
#include "group.h"
#include "input.h"
#include "kingdom.h"
#include "kingdom_base.h"
#include "map.h"
#include "renderer.h"
#include "resident.h"
#include "resource.h"
#include "rng.h"
#include "terminal.h"

namespace {

using Clock = std::chrono::steady_clock;

// ===========================================================================
// 一、命令行
// ===========================================================================
struct Options {
    tk::GameConfig config;
    std::string script;
    int maxFrames = 0;
    int traceEveryTicks = 0;
    int speed = 0;
    bool plain = false;
    bool forceColor = false;
    bool turbo = false;
    bool showHelp = false;
    bool viewSpecified = false;  // 只有显式 --view WxH 才关闭严格全图门控
};

void printHelp(const char* program) {
    std::cout
        << "TANK KINGDOM —— 终端鱼缸（C++17）\n"
           "\n"
           "默认严格全图：左栏完整 50x50 地图，右栏三层观测面板，不跟随任何居民。\n"
           "终端至少需要 158 列 x 52 行；不够时只显示降级提示，不裁切。\n"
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
           "  --view WxH        显式固定视口，例如 --view 40x15（调试/自动化）\n"
           "                    不传则使用严格全图模式；传了也不跟随 NPC\n"
           "\n"
           "观看:\n"
           "  --speed N         初始倍速：一帧跑几个 tick（默认 1）\n"
           "\n"
           "无头 / 自动化:\n"
           "  --script KEYS     用字符串模拟按键\n"
           "                    1/w 催木材   2/s 停工   [ ] 变速   空格 暂停   r 重开   q 退出   . 空帧\n"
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
            // --trees N 同时设定初始数量与自然上限，保证 0 棵树就是真的没有树。
            const int n = std::max(0, value);
            tk::ResourceSpeciesConfig& tree =
                opt.config.resource.species[static_cast<std::size_t>(tk::ResourceType::Tree)];
            tree.initialCount = n;
            tree.naturalCap = n;
        } else if (arg == "--speed" && nextInt(argc, argv, i, value)) {
            opt.speed = value;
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
// 二、世界
// ===========================================================================
constexpr int kMessageTtlTicks = 90;

constexpr int kSpeedSteps[] = {1, 2, 5, 10, 30, 100, 500};
constexpr int kSpeedStepCount = static_cast<int>(sizeof(kSpeedSteps) / sizeof(kSpeedSteps[0]));

struct Game {
    explicit Game(std::uint32_t initialSeed) : rng(initialSeed), seed(initialSeed) {}

    // --- 世界本身 ---
    tk::GameMap map{50, 50};
    tk::ResourceField resources;
    std::vector<tk::Resident> residents;  // 王国实体：2 名伐木工（默认）

    // --- 三层控制器 ---
    tk::Kingdom kingdom;  // 同时持有王国据点 base（center/level/radius）
    tk::WoodcutterGroup group;

    // --- 本 tick 的层间数据 ---
    tk::GroupOrder lastOrder;

    // --- 全局账本（唯一权威库存）---
    int wood = 0;

    tk::Rng rng;
    unsigned seed = 0;

    std::uint64_t tick = 0;
    int speedIndex = 0;
    bool paused = false;
    bool over = false;
    std::string message;
    int messageTtlTicks = 0;

    int speedMultiplier() const { return kSpeedSteps[speedIndex]; }
};

void setMessage(Game& game, std::string text, int ttl = kMessageTtlTicks) {
    game.message = std::move(text);
    game.messageTtlTicks = ttl;
}

const char* taskKey(tk::GroupTask task) {
    return task == tk::GroupTask::Harvest ? "Harvest" : "Standby";
}

// 开一局新的。随机数消耗顺序固定：地图 -> 资源生态；之后刷新在 ⑥ 追加。
Game startNewGame(const Options& opt, unsigned seed) {
    Game game(seed);
    const tk::GameConfig& cfg = opt.config;

    // 1) 地图
    game.map = tk::GameMap(cfg.map.width, cfg.map.height);
    game.map.generate(cfg.map, game.rng);

    // 2) 王国据点：中心=defaultSpawn，等级1，radius=1 => 3x3
    game.kingdom.reset(game.map.defaultSpawn(), cfg.kingdom);
    const tk::KingdomBase& base = game.kingdom.base();

    // 3) 自然生态（树/牛/羊/鸡只落 Floor，避开据点范围）
    game.resources.spawn(game.map, base, cfg.resource, game.rng);

    // 4) 伐木工：默认 2 人，出生在据点范围内不同的格子上。
    //    前两个槽位固定在中心左右各一格；更多槽位按确定性螺旋列表走。
    static const tk::Vec2 kBirthOffsets[] = {
        {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}, {0, 0},
    };
    const int birthSlots = static_cast<int>(sizeof(kBirthOffsets) / sizeof(kBirthOffsets[0]));
    const int workerCount = std::max(0, std::min(cfg.kingdom.woodcutterCount, birthSlots));
    game.residents.clear();
    game.residents.reserve(static_cast<std::size_t>(workerCount));
    for (int i = 0; i < workerCount; ++i) {
        const tk::Vec2 pos = base.center + kBirthOffsets[i];
        game.residents.emplace_back(pos, cfg.resident);
    }

    // 5) 控制器复位（王国已在上面 reset；群体无状态，只清理由）
    game.group.reset();
    game.lastOrder = game.group.buildOrder(game.kingdom.demand(), cfg.group);

    game.speedIndex = 0;
    if (opt.speed > 0) {
        int best = 0;
        for (int i = 0; i < kSpeedStepCount; ++i) {
            if (kSpeedSteps[i] <= opt.speed) best = i;
        }
        game.speedIndex = best;
    }

    game.paused = false;
    game.over = false;
    game.wood = 0;
    game.tick = 0;

    char buffer[192];
    std::snprintf(buffer, sizeof(buffer), "seed=%u 地图 %dx%d | 按 1 催木材 2 停工", seed,
                  game.map.width(), game.map.height());
    setMessage(game, buffer, 200);
    return game;
}

// ===========================================================================
// 三、一个 tick 的七段
// ===========================================================================
void tickWorld(Game& game, const tk::InputState& in, const tk::GameConfig& cfg) {
    ++game.tick;  // ⑦ 的一部分：时钟先走

    // --- 消息倒计时 ---
    if (game.messageTtlTicks > 0) {
        --game.messageTtlTicks;
        if (game.messageTtlTicks == 0) game.message.clear();
    }

    // --- ① 王国层：把按键翻译成需求注入；压力始终由目标与库存缺口重算 ---
    if (in.demandWood) game.kingdom.requestWoodBatch(game.wood, cfg.kingdom);
    if (in.demandStop) game.kingdom.stopWork(game.wood, cfg.kingdom);
    const tk::KingdomDemand& demand = game.kingdom.demand();

    // --- ② 群体层：需求 -> 命令（动态 beta）---
    game.lastOrder = game.group.buildOrder(demand, cfg.group);

    // --- ③④ 个体感知（含据点内命令同步）+ 决策 + 规划目标：两人全部只读完成 ---
    // 锁定列表只来自其他伐木工当前仍未消失的 Work 目标。按 #1、#2 的固定顺序
    // 规划，后规划者能看到先规划者本 tick 新锁的树，从而自然分头选树。
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        std::vector<tk::Vec2> lockedByOthers;
        for (std::size_t j = 0; j < game.residents.size(); ++j) {
            if (j == i) continue;
            const tk::Resident& other = game.residents[j];
            if (other.state() == tk::ResidentState::Work && other.hasTarget() &&
                game.resources.at(other.target()) != nullptr) {
                lockedByOthers.push_back(other.target());
            }
        }
        game.residents[i].decide(game.map, game.resources, game.lastOrder, game.kingdom.base(),
                                 cfg.decision, cfg.resident, lockedByOthers);
    }

    // --- ⑤ 执行：到这一段才允许改世界（走 / 砍 / 宣告交货）---
    std::vector<tk::ActionResult> results;
    results.reserve(game.residents.size());
    for (tk::Resident& resident : game.residents) {
        results.push_back(resident.execute(game.map, game.resources, cfg.resident,
                                            game.kingdom.base()));
    }

    // --- ⑥ 结算：内核落盘 ---
    int delivered = 0;
    int felled = 0;
    for (const tk::ActionResult& r : results) {
        if (r.treeFell) ++felled;
        if (r.woodGained > 0) delivered += r.woodGained;  // 只有交货申报才入库
    }

    if (delivered > 0) {
        game.wood += delivered;
        // 王国按剩余缺口比例重算压力；砍树/背负阶段完全不动它。
        game.kingdom.onWoodDelivered(game.wood, cfg.kingdom);
        char buffer[192];
        std::snprintf(buffer, sizeof(buffer), "据点交货 +%d 木材: 库存 %d/%d, 压力 %d", delivered,
                      game.wood, game.kingdom.targetWood(), game.kingdom.demand().woodPressure);
        setMessage(game, buffer);
    } else if (felled > 0) {
        setMessage(game, "砍倒一棵树: 木材只在背负中, 回据点交货才入库降压");
    }

    // ⑥ 结算段内的自然刷新：纯 tick 计数 + Game::rng；顺序固定在地图/资源之后。
    game.resources.tickRespawn(game.map, game.kingdom.base(), cfg.resource, game.rng);
}

// ===========================================================================
// 四、状态指纹
// ---------------------------------------------------------------------------
// 谁拥有状态谁负责 mixInto；这里只把各所有者按固定顺序折起来，再加：
//   tick、内核木材账、所有居民、Rng 抽样计数。
// ===========================================================================
std::uint64_t fingerprintOf(const Game& game) {
    tk::Fingerprint fp;
    fp.mix(game.tick);
    fp.mix(game.wood);
    game.kingdom.mixInto(fp);
    game.resources.mixInto(fp);
    fp.mix(static_cast<std::uint64_t>(game.residents.size()));
    for (const tk::Resident& resident : game.residents) resident.mixInto(fp);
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

// ===========================================================================
// 五、渲染适配（纯只读快照）
// ===========================================================================
tk::RenderState makeRenderState(const Game& game, const tk::GameConfig& cfg, bool plain) {
    tk::RenderState state;
    state.map = &game.map;
    state.resources = &game.resources;
    state.residents = game.residents.data();
    state.residentCount = game.residents.size();
    state.base = &game.kingdom.base();
    state.demand = &game.kingdom.demand();
    state.order = &game.lastOrder;
    state.resourceConfig = &cfg.resource;
    state.kingdomNote = game.kingdom.sourceLabel();
    state.groupNote = game.group.lastReason();

    state.seed = game.seed;
    state.tick = game.tick;
    state.speedMultiplier = game.speedMultiplier();
    state.wood = game.wood;
    state.targetWood = game.kingdom.targetWood();
    state.woodDeficit = game.kingdom.deficit(game.wood);
    state.orderBatchSize = game.kingdom.orderBatchSize();
    state.paused = game.paused;
    state.fingerprint = shortFingerprint(fingerprintHex(game), 6);
    state.hint = "1 催木材 | 2 停工 | SPACE 暂停\n[ ] 变速 | R 重开 | Q 退出";
    // tickWorld 写入的事件消息（交货/砍倒提示）必须真实送到右栏 [事件消息]；
    // 不能只把 game.message 留给空值回退，否则事件永远显示成 seed 行。
    state.message = game.message;

    if (state.message.empty()) {
        char buffer[160];
        std::snprintf(buffer, sizeof(buffer), "seed=%u   地图 %dx%d   %s", game.seed,
                      game.map.width(), game.map.height(), plain ? "plain 模式" : "彩色模式");
        state.message = buffer;
    }
    return state;
}

std::string residentSummary(const Game& game, std::size_t i) {
    const tk::Resident& r = game.residents[i];
    char buffer[256];
    std::snprintf(buffer, sizeof(buffer), "%s (%d,%d) 背负 %d/%d 手持 %s beta=%.3f [%s]",
                  tk::residentStateName(r.state()), r.position().x, r.position().y,
                  r.carryingWood(), r.carryCapacity(), taskKey(r.heldOrder().task),
                  r.heldOrder().weight,
                  game.kingdom.base().contains(r.position()) ? "据点内-已同步" : "野外-沿用旧令");
    return buffer;
}

void printSummary(const Game& game, const tk::GameConfig& cfg) {
    std::cout << "\n===== 这一局 =====\n";
    std::cout << "种子     : " << game.seed << "\n";
    std::cout << "地图     : " << game.map.width() << " x " << game.map.height() << "\n";
    std::cout << "经过 tick: " << game.tick << "\n";
    std::cout << "木材     : " << game.wood << "\n";
    std::cout << "目标木材 : " << game.kingdom.targetWood() << "\n";
    std::cout << "木材缺口 : " << game.kingdom.deficit(game.wood) << "\n";
    std::cout << "木头压力 : " << game.kingdom.demand().woodPressure << "\n";
    std::cout << "剩余树   : " << game.resources.countType(tk::ResourceType::Tree) << "\n";
    for (int i = 0; i < tk::kResourceTypeCount; ++i) {
        const tk::ResourceType t = static_cast<tk::ResourceType>(i);
        const tk::ResourceInfo& info = tk::resourceInfo(t);
        std::cout << "生态 " << info.name << " : " << game.resources.countNatural(t) << "/"
                  << cfg.resource.of(i).naturalCap << "\n";
    }
    std::cout << "王国据点 : (" << game.kingdom.base().center.x << ","
              << game.kingdom.base().center.y << ") 范围 "
              << game.kingdom.base().sideLength() << "x" << game.kingdom.base().sideLength()
              << " 等级 " << game.kingdom.base().level << "\n";
    for (std::size_t i = 0; i < game.residents.size(); ++i) {
        std::cout << "居民 #" << (i + 1) << "  : " << residentSummary(game, i) << "\n";
    }
    std::cout << "手动注入 : " << game.kingdom.manualInjections() << " 次\n";
    std::cout << "随机抽样 : " << game.rng.draws() << " 次\n";
    std::cout << "状态指纹 : " << fingerprintHex(game) << "\n";
}

// ===========================================================================
// 六、主循环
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

    Game game = startNewGame(opt, seed);

    tk::terminal::Size termSize = tk::terminal::size();
    renderer.resize(termSize.columns, termSize.rows);
    renderer.reset();

    int frames = 0;
    bool running = true;
    auto nextFrame = Clock::now();

    while (running) {
        // --- 终端被拉伸时重新适配；严格全图模式不缩视口，只重新判断够不够 ---
        const tk::terminal::Size nowSize = tk::terminal::size();
        if (nowSize.columns != termSize.columns || nowSize.rows != termSize.rows) {
            termSize = nowSize;
            renderer.resize(termSize.columns, termSize.rows);
            renderer.reset();
        }

        const auto restart = [&]() {
            seed = seed * 1664525u + 1013904223u;
            if (seed == 0) seed = 1;
            game = startNewGame(opt, seed);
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
            if (in.togglePause) game.paused = !game.paused;
            if (in.speedUp) game.speedIndex = std::min(game.speedIndex + 1, kSpeedStepCount - 1);
            if (in.speedDown) game.speedIndex = std::max(game.speedIndex - 1, 0);
            return true;
        };

        if (input.scriptMode()) {
            // 脚本输入是 tick 级：一个 tick 消费一个字符，倍速只改"一帧跑几个 tick"。
            const int steps = game.paused ? 1 : game.speedMultiplier();
            for (int i = 0; i < steps && running; ++i) {
                const tk::InputState tickInput = input.poll();
                if (!applyMeta(tickInput)) break;
                if (!game.paused) tickWorld(game, tickInput, opt.config);
            }
        } else {
            // 真实键盘：帧级输入；一次按键只作用于本帧第一个 tick。
            const tk::InputState in = input.poll();
            if (applyMeta(in) && !game.paused) {
                const int steps = game.speedMultiplier();
                for (int i = 0; i < steps; ++i) {
                    tickWorld(game, i == 0 ? in : tk::InputState{}, opt.config);
                }
            }
        }

        // --- 画（严格全图或显式视口）---
        renderer.draw(makeRenderState(game, opt.config, plain));

        // --- 跟踪输出（只往 stderr，不污染画面）---
        if (opt.traceEveryTicks > 0 &&
            game.tick % static_cast<std::uint64_t>(opt.traceEveryTicks) == 0) {
            std::fprintf(stderr,
                         "# tick=%-6llu hash=%s wood=%-3d target=%-3d pressure=%-3d trees=%-3d "
                         "workers=%zu r1=(%d,%d)/%s/%s r2=(%d,%d)/%s/%s\n",
                         static_cast<unsigned long long>(game.tick), fingerprintHex(game).c_str(),
                         game.wood, game.kingdom.targetWood(),
                         game.kingdom.demand().woodPressure,
                         game.resources.countType(tk::ResourceType::Tree), game.residents.size(),
                         game.residents.size() > 0 ? game.residents[0].position().x : -1,
                         game.residents.size() > 0 ? game.residents[0].position().y : -1,
                         game.residents.size() > 0
                             ? tk::residentStateName(game.residents[0].state())
                             : "-",
                         game.residents.size() > 0 ? taskKey(game.residents[0].heldOrder().task) : "-",
                         game.residents.size() > 1 ? game.residents[1].position().x : -1,
                         game.residents.size() > 1 ? game.residents[1].position().y : -1,
                         game.residents.size() > 1
                             ? tk::residentStateName(game.residents[1].state())
                             : "-",
                         game.residents.size() > 1 ? taskKey(game.residents[1].heldOrder().task) : "-");
        }

        ++frames;
        if (opt.maxFrames > 0 && frames >= opt.maxFrames) running = false;

        // --- 帧率控制：只影响观感，不影响逻辑 ---
        if (!opt.turbo) {
            nextFrame += std::chrono::milliseconds(std::max(1, opt.config.frameIntervalMs));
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
