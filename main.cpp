// ============================================================================
// main.cpp —— 游戏编排
// ----------------------------------------------------------------------------
// 【这是鱼缸，不是游戏】
// 玩家在缸外面，不操控任何角色。缸里发生的是：
//
//        王国层  ──KingdomDemand──▶  群体层  ──GroupOrder──▶  个体层
//           ▲                                                    │
//           └──────────── ActionResult（申报产出）────────────────┘
//
// main.cpp 负责把它们串成一条时间轴，别的一概不管。
//
// ----------------------------------------------------------------------------
// 【一个 tick 的七段顺序 —— 这是规格，不是实现细节】
//
//   ① 王国层：判断/注入当前需求            → KingdomDemand
//   ② 群体层：需求翻译成命令（含 β）        → GroupOrder
//   ③ 个体感知：把世界冻结成只读事实         （不改任何东西）
//   ④ 个体决策：给每个候选打分、选状态       （只改自己，不改世界）
//   ⑤ 执行：走一步 / 砍一刀                 （到这里才允许改世界）
//   ⑥ 结算：内核落盘（木材入账）             ← 个体不自己记账
//   ⑦ 计时与指纹
//
// ⚠ **这个顺序本身就是规格的一部分。** 改了它（比如把结算挪到决策之前），
//    同一颗种子跑出来的历史就完全不同。所以它写在一个地方，谁都不许插队。
//
// ①②③④ 全是只读的，只有 ⑤⑥ 会改世界 —— 这就是"同步时钟"在软件里的样子：
// 所有人先看同一份冻结的世界、各自想清楚，然后才统一落盘。
// 这样"谁先被处理"就不会偷偷影响结果。
//
// ----------------------------------------------------------------------------
// 【玩家能做什么，不能做什么】
//   能：调需求（1/2 键）、变速（[ ]）、暂停（空格）、重开（R）、退出（Q）
//   不能：命令某个居民去砍树、凭空加资源、覆盖王国层的判断
// 因为乐趣就是"看它自己怎么应对"。手一旦伸进王国的脑子，就变成自己玩了。
// ============================================================================
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <utility>

#include "config.h"
#include "contract.h"
#include "decision.h"
#include "fingerprint.h"
#include "group.h"
#include "input.h"
#include "kingdom.h"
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
    int speed = 0;  // 0 = 用 config 的默认值
    bool plain = false;
    bool forceColor = false;
    bool turbo = false;
    bool showHelp = false;
};

void printHelp(const char* program) {
    std::cout
        << "TANK KINGDOM —— 终端鱼缸（C++17）\n"
           "\n"
           "玩家在缸外：调需求、变速、看王国自己应对。\n"
           "\n"
           "用法: "
        << program
        << " [选项]\n"
           "\n"
           "世界:\n"
           "  --seed N          固定随机种子（0 = 每次随机）\n"
           "  --width N         地图宽（默认 50）\n"
           "  --height N        地图高（默认 50）\n"
           "  --walls N         墙密度百分比（默认 10）\n"
           "  --trees N         树的数量（默认 12）\n"
           "  --view WxH        视口大小，例如 --view 40x15\n"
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
           "  " << program
        << " --seed 7 --script \"1111....2222....\" --frames 200 --turbo --plain | findstr 指纹\n";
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
            opt.config.resource.treeCount = value;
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

// 倍速档位。为什么要有变速：这是**观察**类游戏的刚需 ——
// 有些事几 tick 就过去了（砍树），有些事要几千 tick 才看得出来（资源耗尽）。
constexpr int kSpeedSteps[] = {1, 2, 5, 10, 30, 100, 500};
constexpr int kSpeedStepCount = static_cast<int>(sizeof(kSpeedSteps) / sizeof(kSpeedSteps[0]));

struct Game {
    // Rng 没有默认构造，所以 Game 也只能显式带着种子创建。
    // 这是故意的：不可能构造出"忘了给种子"的世界。
    explicit Game(std::uint32_t initialSeed) : rng(initialSeed), seed(initialSeed) {}

    // --- 世界本身 ---
    tk::GameMap map{50, 50};
    tk::ResourceField resources;
    tk::Resident resident;

    // --- 三层控制器 ---
    tk::Kingdom kingdom;
    tk::WoodcutterGroup group;

    // --- 本 tick 的层间数据（渲染面板要读）---
    tk::GroupOrder lastOrder;

    // --- 全局账本 ---
    // ⚠ 木材记在这里，不记在居民身上。
    //   "王国有多少木头"只能有一个权威副本；个体砍到了就**申报**上来。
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

// ---------------------------------------------------------------------------
// 开一局新的。
//
// ⚠ 随机数的消耗顺序在这里被固定下来：
//      地图 → 树 → （以后会更多）
//   这个顺序是复现性的一部分。以后要插新的随机调用，只能加在末尾，
//   或者接受"所有旧种子跑出来的世界都变了"。
// ---------------------------------------------------------------------------
Game startNewGame(const Options& opt, unsigned seed) {
    Game game(seed);
    const tk::GameConfig& cfg = opt.config;

    // 1) 地图
    game.map = tk::GameMap(cfg.map.width, cfg.map.height);
    game.map.generate(cfg.map, game.rng);

    // 2) 树
    game.resources.spawn(game.map, cfg.resource, game.rng);

    // 3) 居民：出生在地图正中心（generate 保证那一圈是空的）
    game.resident = tk::Resident(game.map.defaultSpawn(), cfg.resident);

    // 4) 两个控制器复位
    game.kingdom.reset();
    game.group.reset();
    game.lastOrder = game.group.buildOrder(game.kingdom.demand(), cfg.group);

    game.speedIndex = 0;
    if (opt.speed > 0) {
        // 把 --speed 夹到最接近的档位，而不是照单全收 ——
        // 否则 --speed 999999 会让这一帧跑一百万 tick，看起来像卡死。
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
    std::snprintf(buffer, sizeof(buffer), "seed=%u   地图 %dx%d   树 %zu 棵   按 1 催木材",
                  seed, game.map.width(), game.map.height(), game.resources.count());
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

    // --- ① 王国层：手动注入 ---
    // 注意 main 在这里做的是**翻译**：把"按键"翻译成"王国的接口调用"。
    // Kingdom 本身不认识 InputState —— 那样会把输入系统和王国绑死，
    // 将来王国要自己判断需求时，还得把输入这根线拔掉。
    if (in.demandWood) game.kingdom.setWoodPressure(cfg.kingdom.pressureMax, cfg.kingdom);
    if (in.demandStop) game.kingdom.setWoodPressure(0, cfg.kingdom);
    const tk::KingdomDemand& demand = game.kingdom.demand();

    // --- ② 群体层：需求 → 命令 ---
    game.lastOrder = game.group.buildOrder(demand, cfg.group);

    // --- ③④⑤ 个体层：感知 → 决策 → 执行 ---
    const tk::ActionResult result =
        game.resident.tick(game.map, game.resources, game.lastOrder, cfg.decision, cfg.resident);

    // --- ⑥ 结算：内核落盘 ---
    if (result.woodGained > 0) {
        game.wood += result.woodGained;
        char buffer[128];
        std::snprintf(buffer, sizeof(buffer), "砍倒一棵树  +%d 木材（共 %d）", result.woodGained,
                      game.wood);
        setMessage(game, buffer);
    }
}

// ===========================================================================
// 四、状态指纹
// ---------------------------------------------------------------------------
// 「同一颗种子 + 同一串输入 ⇒ 同一个指纹」—— 这条不成立，说明有隐藏状态。
//
// ⚠ 这里最容易犯的错是**漏字段**。所以规矩是：
//   谁拥有状态，谁负责把它折进指纹（Kingdom / ResourceField / Resident
//   各自有一个 mixInto()）。让外部去猜一个类有哪些成员，漏一个是迟早的事。
// ===========================================================================
std::uint64_t fingerprintOf(const Game& game) {
    tk::Fingerprint fp;
    fp.mix(game.tick);
    fp.mix(game.wood);
    fp.mix(game.kingdom.demand().woodPressure);
    game.resources.mixInto(fp);
    game.resident.mixInto(fp);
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
// 五、渲染适配
// ===========================================================================

tk::RenderState makeRenderState(const Game& game, bool plain) {
    tk::RenderState state;
    state.map = &game.map;
    state.resources = &game.resources;
    state.resident = &game.resident;
    state.demand = &game.kingdom.demand();
    state.order = &game.lastOrder;
    state.kingdomNote = game.kingdom.sourceLabel();
    state.groupNote = game.group.lastReason();

    state.focus = game.resident.position();
    state.tick = game.tick;
    state.speedMultiplier = game.speedMultiplier();
    state.wood = game.wood;
    state.paused = game.paused;
    state.fingerprint = shortFingerprint(fingerprintHex(game), 6);
    state.hint = "1 催木材   2 停工   [ ] 变速   SPACE 暂停   R 重开   Q 退出";

    if (state.message.empty()) {
        char buffer[160];
        std::snprintf(buffer, sizeof(buffer), "seed=%u   %s", game.seed,
                      plain ? "plain 模式" : "彩色模式");
        state.message = buffer;
    }
    return state;
}

void printSummary(const Game& game) {
    std::cout << "\n===== 这一局 =====\n";
    std::cout << "种子     : " << game.seed << "\n";
    std::cout << "地图     : " << game.map.width() << " x " << game.map.height() << "\n";
    std::cout << "经过 tick: " << game.tick << "\n";
    std::cout << "木材     : " << game.wood << "\n";
    std::cout << "剩余树   : " << game.resources.count() << "\n";
    std::cout << "居民     : " << tk::residentStateName(game.resident.state()) << " @ ("
              << game.resident.position().x << "," << game.resident.position().y << ")\n";
    std::cout << "决策次数 : " << game.resident.decisionCount() << "\n";
    std::cout << "手动注入 : " << game.kingdom.manualInjections() << " 次\n";
    std::cout << "随机抽样 : " << game.rng.draws() << " 次\n";

    // ⚠ 这一行是确定性自检的抓手（smoke_test 靠抓它比对两次跑的结果），
    //    格式不要随便改。
    std::cout << "状态指纹 : " << fingerprintHex(game) << "\n";
}

// ===========================================================================
// 六、主循环
// ===========================================================================

int runGame(const Options& opt) {
    const bool plain = opt.plain || (!opt.forceColor && !tk::terminal::isTty());

    // RAII：构造函数里开 VT / 切 UTF-8 / 藏光标，析构函数里全部恢复。
    // 不管从这个函数怎么出去（正常 return、提前 return、抛异常），都会恢复。
    tk::terminal::ConsoleSession session(!plain);

    tk::Renderer renderer(opt.config.view, !plain);
    renderer.setAppendMode(plain);

    tk::Input input;
    if (!opt.script.empty()) input.useScript(opt.script);

    unsigned seed = opt.config.map.seed;
    if (seed == 0) {
        std::random_device device;  // 整局游戏只在这里用一次系统熵源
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
        // --- 终端被拉伸时重新适配视口 ---
        const tk::terminal::Size nowSize = tk::terminal::size();
        if (nowSize.columns != termSize.columns || nowSize.rows != termSize.rows) {
            termSize = nowSize;
            renderer.resize(termSize.columns, termSize.rows);
            renderer.reset();
        }

        // 应用一条输入里的"元命令"。返回 false 表示"世界不该继续推进"。
        const auto restart = [&]() {
            seed = seed * 1664525u + 1013904223u;  // 换个种子，但保持可复现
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
            // -----------------------------------------------------------------
            // 脚本模式：输入是 **tick 级** 的 —— 一个 tick 消费一个字符。
            //
            // ⚠ 这一条是"倍速不改变世界"的前提。踩过一次：
            //   一开始输入是按**帧**消费的，于是把倍速从 1x 调到 10x，
            //   同一串脚本的注入时间点全变了 —— 同一个种子跑出完全不同的历史。
            //
            //   根子在于概念混淆：**帧是渲染概念，tick 才是逻辑概念。**
            //   只要输入按 tick 注入，"同种子同脚本 ⇒ 同历史"就与倍速无关，
            //   因为倍速改变的只是"一帧推进几个 tick"，不改变 tick 序列。
            //
            //   暂停时例外：退回一帧一个字符，否则世界不动而脚本狂跑，会瞬间跑完。
            // -----------------------------------------------------------------
            const int steps = game.paused ? 1 : game.speedMultiplier();
            for (int i = 0; i < steps && running; ++i) {
                const tk::InputState tickInput = input.poll();
                if (!applyMeta(tickInput)) break;
                if (!game.paused) tickWorld(game, tickInput, opt.config);
            }
        } else {
            // -----------------------------------------------------------------
            // 真实键盘：帧级。
            // 人按键盘的节奏本来就是现实时间，没必要假装它是 tick。
            // -----------------------------------------------------------------
            const tk::InputState in = input.poll();
            if (applyMeta(in) && !game.paused) {
                const int steps = game.speedMultiplier();
                for (int i = 0; i < steps; ++i) {
                    // 一次按键只作用于这一帧的第一个 tick，
                    // 否则按一下"催木材"会被执行 N 次。
                    tickWorld(game, i == 0 ? in : tk::InputState{}, opt.config);
                }
            }
        }

        // --- 画 ---
        renderer.draw(makeRenderState(game, plain));

        // --- 跟踪输出（只往 stderr，绝不污染画面）---
        if (opt.traceEveryTicks > 0 &&
            game.tick % static_cast<std::uint64_t>(opt.traceEveryTicks) == 0) {
            std::fprintf(stderr,
                         "# tick=%-6llu hash=%s wood=%-3d trees=%-3zu pressure=%-3d "
                         "resident=(%d,%d)/%s target=%s\n",
                         static_cast<unsigned long long>(game.tick), fingerprintHex(game).c_str(),
                         game.wood, game.resources.count(),
                         game.kingdom.demand().woodPressure, game.resident.position().x,
                         game.resident.position().y,
                         tk::residentStateName(game.resident.state()),
                         game.resident.hasTarget() ? "有" : "无");
        }

        ++frames;
        if (opt.maxFrames > 0 && frames >= opt.maxFrames) running = false;

        // --- 帧率控制：只影响观感，不影响逻辑 ---
        if (!opt.turbo) {
            nextFrame += std::chrono::milliseconds(std::max(1, opt.config.frameIntervalMs));
            std::this_thread::sleep_until(nextFrame);
            if (Clock::now() - nextFrame > std::chrono::milliseconds(250)) {
                nextFrame = Clock::now();  // 卡太久就别再追了
            }
        }
    }

    if (!plain) std::cout << "\x1b[2J\x1b[H";
    printSummary(game);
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
