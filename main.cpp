// ============================================================================
// main.cpp —— 只负责"游戏编排"
// ----------------------------------------------------------------------------
// 【这个文件里有什么、没有什么】
//
// 不做的事（都在别的模块里）：
//   * 地图怎么长出来、能不能走、两点怎么绕墙过去  → map.h / map.cpp
//   * 物品有哪几种、随机撒在哪                    → item.h / item.cpp
//   * NPC 什么时候巡逻、什么时候追、每一步怎么走  → npc.h / npc.cpp
//   * 玩家的血量/分数/一步能不能迈出去            → player.h / player.cpp
//   * 键盘、终端、画面                            → input / terminal / renderer
//
// 做的事（游戏规则 + 主循环）：
//   输入 → 动作、拾取结算、接触伤害、胜负判定、重开、把模块串成一条时间轴。
//
// 这样切的判据是："改这条规则，需要动几个文件？"
//   * 改难度（NPC 多快、多疼）        → config.h，一处
//   * 加一种物品                      → item.h + item.cpp，两处
//   * 改拾取规则（比如医疗包改成持续回血） → 本文件 resolvePickups，一处
// 如果一个改动总是要同时改三个文件，说明这条边界划错了。
//
// ----------------------------------------------------------------------------
// 【本文件示范的三条工程方法】（来自另一个项目的经验，见 README 的"来源与展望"）
//
//   ① 唯一的种子化随机源
//      整个游戏只有一个 tk::Rng，存在 Game 里。地图生成、物品选点、NPC 游荡
//      全从它取数。这样"复现一局"只需要记一个种子。
//      早先的版本开了两个源（地图一个、NPC 一个），复现时就得记两个 ——
//      迟早会漏掉一个，然后你会花一晚上查"为什么同种子跑出来不一样"。
//
//   ② 固定步长推进，与帧率解耦
//      逻辑世界每帧只前进固定的一个 tick（tickMs 毫秒），不看真实流逝时间。
//      机器卡顿时游戏变慢动作，而不是"多走一步"。
//      这是"同一串输入必得同一结果"的前提。真实时间只用来决定睡多久。
//
//   ③ 滚动状态指纹
//      每 tick 把世界状态折成一个 64 位数。同一颗种子 + 同一串按键，
//      跑完必须得到同一个指纹。对不上 = 有隐藏状态漏在外面。
//      有了它，"加完新规则重跑旧存档直接对比"从"看几百帧画面"变成"比 16 个字符"。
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
#include <vector>

#include "config.h"
#include "fingerprint.h"
#include "input.h"
#include "item.h"
#include "map.h"
#include "npc.h"
#include "player.h"
#include "renderer.h"
#include "rng.h"
#include "terminal.h"
#include "vec2.h"

namespace {

using Clock = std::chrono::steady_clock;

// ===========================================================================
// 一、命令行参数
// ===========================================================================

struct Options {
    tk::GameConfig config;
    std::string script;       // --script：用字符串模拟按键
    int maxFrames = 0;        // --frames：跑够 N 帧自动退出（0 = 不限制）
    int traceEveryTicks = 0;  // --trace：每 N tick 往 stderr 打一行状态
    bool plain = false;       // --plain：无颜色、无光标控制
    bool forceColor = false;  // --color：被重定向也保留颜色
    bool noNpc = false;       // --no-npc：调试用，不生成 NPC
    bool turbo = false;       // --turbo：不 sleep，全速跑（自动化用）
    bool showHelp = false;
};

void printHelp(const char* program) {
    std::cout
        << "TANK KINGDOM —— 终端小游戏（C++17）\n"
           "\n"
           "用法: "
        << program
        << " [选项]\n"
           "\n"
           "地图 / 内容:\n"
           "  --seed N          固定随机种子，便于复现同一张地图（0 = 每次都不一样）\n"
           "  --width N         地图宽（默认 50）\n"
           "  --height N        地图高（默认 50）\n"
           "  --items N         固定物品数量（默认随机 2~3 个）\n"
           "  --walls N         随机墙密度百分比（默认 14）\n"
           "  --view WxH        视口大小，例如 --view 40x19\n"
           "  --no-npc          调试用：不生成 NPC，专心跑图\n"
           "\n"
           "无头 / 自动化:\n"
           "  --script KEYS     用字符串模拟按键，例如 --script \"ddddq\"\n"
           "                    移动=wasd  重开=r  暂停=空格  退出=q  空帧=.\n"
           "  --frames N        跑够 N 帧后自动退出\n"
           "  --turbo           不 sleep，全速跑完（时间相关的表现会变）\n"
           "  --trace N         每 N tick 往 stderr 打一行状态（含状态指纹）\n"
           "\n"
           "显示:\n"
           "  --plain           关闭颜色与光标控制（输出被重定向时自动开启）\n"
           "  --color           即使输出被重定向也保留 ANSI 颜色\n"
           "  -h, --help        显示本帮助\n"
           "\n"
           "确定性自检示例（同一个种子跑两遍，比较最后一行指纹）:\n"
           "  " << program
        << " --seed 7 --script \"ddddssssqq\" --frames 40 --turbo | findstr 指纹\n";
}

bool parseTwoInts(const char* text, int& a, int& b) {
    // sscanf 返回成功匹配的项数；两种分隔符都试一遍（"40x19" 和 "40,19"）
    return std::sscanf(text, "%dx%d", &a, &b) == 2 || std::sscanf(text, "%d,%d", &a, &b) == 2;
}

// 取下一个参数并转成 int。参数缺失时返回 false，调用方会走到"未知参数"分支。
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
        } else if (arg == "--items" && nextInt(argc, argv, i, value)) {
            // 同时设上下限 = 固定数量
            opt.config.items.minCount = value;
            opt.config.items.maxCount = value;
        } else if (arg == "--frames" && nextInt(argc, argv, i, value)) {
            opt.maxFrames = value;
        } else if (arg == "--trace" && nextInt(argc, argv, i, value)) {
            opt.traceEveryTicks = value;
        } else if (arg == "--plain") {
            opt.plain = true;
        } else if (arg == "--color") {
            opt.forceColor = true;
        } else if (arg == "--no-npc") {
            opt.noNpc = true;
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
// 二、游戏状态
// ===========================================================================

// 时间相关的常量都用 tick 表示（1 tick = config.tickMs 毫秒）。
// 写死成"毫秒"的话，改 tickMs 时所有时长都会跟着变，而且不容易发现。
constexpr int kMessageTtlTicks = 100;       // 普通消息停留 ~3.3 秒
constexpr int kMessageShortTtlTicks = 55;   // 短消息（撞墙提示）~1.8 秒
constexpr int kMessageLongTtlTicks = 150;   // 开局提示 ~5 秒
constexpr int kHudFingerprintChars = 6;     // HUD 上只显示指纹的低 6 位

struct Game {
    // Rng 没有默认构造函数，所以 Game 也只能显式带着种子创建。
    // 这是故意的：不可能构造出"忘了给种子"的游戏对象。
    explicit Game(std::uint32_t initialSeed) : rng(initialSeed), seed(initialSeed) {}

    // --- 世界 ---
    tk::GameMap map{50, 50};
    tk::Player player;
    tk::Npc npc;
    std::vector<tk::Item> items;

    // --- 随机与身份 ---
    tk::Rng rng;       // 全游戏唯一的随机源（见文件头 ①）
    unsigned seed = 0; // 记下来，便于复现和打印

    // --- 计数与计时（全部用 tick，不用毫秒）---
    std::uint64_t tick = 0;
    int totalItems = 0;
    int hitInvulnTicks = 0;    // 还剩几 tick 无敌
    int moveCooldownTicks = 0; // 玩家还有几 tick 才能走下一步
    int messageTtlTicks = 0;

    // --- 表现层状态 ---
    std::string message;
    long long elapsedMs = 0;  // 只是给 HUD 看的，不参与逻辑

    bool hasNpc = true;
    bool paused = false;
    bool won = false;
    bool lost = false;

    // 这两个查询函数让调用点读起来像自然语言
    bool over() const { return won || lost; }
    bool active() const { return !over() && !paused; }
};

void setMessage(Game& game, std::string text, int ttlTicks = kMessageTtlTicks) {
    game.message = std::move(text);  // move：把字符串的缓冲区搬过来，不拷贝
    game.messageTtlTicks = ttlTicks;
}

// ---------------------------------------------------------------------------
// 开一局新游戏。
//
// 通过**返回值**交付而不是"传引用进去改"，好处是：
//   * 不存在"半个初始化好的 Game"被别的代码看到；
//   * 重开一局就是 game = startNewGame(...)，一行；
//   * 返回值会走移动构造（RVO），不会有拷贝开销。
//
// 注意随机数的消耗顺序在这里被**固定**下来了：
//   地图 → 物品数量 → 物品位置与种类 → NPC 出生点
// 这个顺序是复现性的一部分。以后要插新的随机调用，只能加在末尾，
// 或者接受"所有旧种子跑出来的地图都变了"。
// ---------------------------------------------------------------------------
Game startNewGame(const Options& opt, unsigned seed) {
    Game game(seed);
    const tk::GameConfig& cfg = opt.config;

    // 1) 地图。generate 内部会从 rng 抽 wallDensityPercent × 地图面积 次随机数。
    game.map = tk::GameMap(cfg.map.width, cfg.map.height);
    game.map.generate(cfg.map, game.rng);

    // 2) 玩家出生在地图正中心（generate 保证那一圈一定是空的）
    const tk::Vec2 playerSpawn = game.map.defaultSpawn();
    game.player = tk::Player(playerSpawn, cfg.playerMaxHp);

    // 3) 物品：数量在 [minCount, maxCount] 之间随机
    const int low = std::min(cfg.items.minCount, cfg.items.maxCount);
    const int high = std::max(cfg.items.minCount, cfg.items.maxCount);
    const int wanted = game.rng.range(low, high);

    tk::ItemSpawnRequest request;
    request.count = wanted;
    request.avoid = playerSpawn;
    request.minDistanceFromAvoid = cfg.items.minDistanceFromPlayer;
    game.items = tk::spawnItems(game.map, request, cfg.items, game.rng);
    game.totalItems = static_cast<int>(game.items.size());

    // 4) NPC：在地图上离玩家足够远的随机位置生成
    const tk::Vec2 npcSpawn =
        tk::pickNpcSpawn(game.map, game.rng, playerSpawn, cfg.npc.detectionRadius + 4);
    game.npc = tk::Npc(npcSpawn, cfg.npc);
    game.hasNpc = !opt.noNpc;

    // 其余状态归零（Game 是新构造的，本来就都是零，这里写出来是为了明确意图）
    game.paused = false;
    game.won = false;
    game.lost = false;
    game.tick = 0;

    char buffer[192];
    if (game.hasNpc) {
        std::snprintf(buffer, sizeof(buffer),
                      "seed=%u   地图 %dx%d   物品 %d 个   NPC 出生在 (%d,%d)", seed,
                      game.map.width(), game.map.height(), game.totalItems, npcSpawn.x,
                      npcSpawn.y);
    } else {
        std::snprintf(buffer, sizeof(buffer), "seed=%u   地图 %dx%d   物品 %d 个   （调试：无 NPC）",
                      seed, game.map.width(), game.map.height(), game.totalItems);
    }
    setMessage(game, buffer, kMessageLongTtlTicks);

    return game;
}

// ---------------------------------------------------------------------------
// 状态指纹：把这一刻世界的全部状态折成一个数。
//
// ⚠ 这里最容易犯的错是**漏字段**：漏掉的那个量就成了"隐藏状态"，
//   于是两次跑可能出现"画面一样但指纹不同"或反过来（更糟，指纹一样但行为不同）。
//   判断标准：如果这个量变了会导致后续行为不同，它就必须进来。
//
// 进指纹的：tick 数 / 玩家位置血量分数步数 / NPC 位置状态 /
//           物品剩余数量与逐个位置 / 随机源已抽样次数
// 不进指纹的：message、elapsedMs —— 它们只影响显示，不影响逻辑。
// ---------------------------------------------------------------------------
std::uint64_t fingerprintOf(const Game& game) {
    tk::Fingerprint fp;

    fp.mix(static_cast<std::uint64_t>(game.tick));
    fp.mix(game.player.position().x);
    fp.mix(game.player.position().y);
    fp.mix(game.player.hp());
    fp.mix(game.player.score());
    fp.mix(game.player.steps());
    fp.mix(game.npc.position().x);
    fp.mix(game.npc.position().y);
    fp.mix(static_cast<int>(game.npc.state()));

    // 物品：数量 + 每一个的位置/类型/数值。
    // 顺序也要稳定 —— items 是个 vector，捡走一个会 erase，剩下的保持相对顺序，
    // 所以只要生成顺序一致，遍历顺序就一致。
    fp.mix(static_cast<int>(game.items.size()));
    for (const tk::Item& item : game.items) {
        fp.mix(item.position.x);
        fp.mix(item.position.y);
        fp.mix(static_cast<int>(item.type));
        fp.mix(item.value);
    }

    // 抽样次数：这条能抓住"某处多抽/少抽了一个随机数"。
    // 这类 bug 往往要几百 tick 后才表现为行为分叉，靠肉眼是发现不了的。
    fp.mix(game.rng.draws());

    return fp.value();
}

// 把 64 位指纹转成 16 个十六进制字符
std::string fingerprintHex(const Game& game) {
    tk::Fingerprint fp;
    fp.mix(fingerprintOf(game));  // 借用 Fingerprint 的格式化能力
    return fp.hex();
}

// 取指纹的低若干位，给 HUD 用（HUD 一行放不下 16 个字符）
std::string shortFingerprint(const std::string& hex, int keep) {
    const std::size_t n = static_cast<std::size_t>(std::max(1, std::min(16, keep)));
    return hex.substr(hex.size() - n);
}

// ---------------------------------------------------------------------------
// 规则：玩家踩到物品 → 结算
// ---------------------------------------------------------------------------
void resolvePickups(Game& game) {
    // find_if：找到第一个满足条件的元素，返回迭代器。找不到返回 end()。
    const auto it = std::find_if(game.items.begin(), game.items.end(), [&](const tk::Item& item) {
        return item.position == game.player.position();
    });
    if (it == game.items.end()) return;

    const tk::ItemInfo& info = tk::itemInfo(it->type);
    char buffer[128];

    if (info.effect == tk::ItemEffect::Heal) {
        const int before = game.player.hp();
        game.player.heal(it->value);
        // 实际回了多少血要和"应该回多少"分开显示：满血时捡到医疗包会显示 +0，
        // 这不是 bug，是"有效治疗量"。显示 it->value 会让玩家以为掉了东西。
        std::snprintf(buffer, sizeof(buffer), "拾取 %s  +%d HP  (%d -> %d)", info.name,
                      game.player.hp() - before, before, game.player.hp());
    } else {
        game.player.addScore(it->value);
        std::snprintf(buffer, sizeof(buffer), "拾取 %s  +%d 分  (总分 %d)", info.name, it->value,
                      game.player.score());
    }

    // erase(迭代器) 删掉一个元素，后面的元素整体前移 ——
    // 这就是"物品顺序稳定"的依据，也是指纹里能直接遍历 items 的原因。
    game.items.erase(it);
    setMessage(game, buffer);

    if (game.items.empty()) {
        game.won = true;
        setMessage(game, "物资全部到手！", kMessageLongTtlTicks);
    }
}

// ---------------------------------------------------------------------------
// 规则：NPC 贴身 → 扣血 + 击退
//
// 两个细节值得注意：
//   * 无敌时间（hitInvulnTicks）是"游戏规则"，所以写在 main 里，
//     而不是塞进 Player —— Player 只该知道"我能扣血"，不该知道"多久扣一次"。
//   * 击退方向优先沿着"远离 NPC 的那个轴"，因为四方向移动没有对角线，
//     直接算 (player - npc) 的向量在斜向接触时不是合法的一步。
// ---------------------------------------------------------------------------
void resolveNpcContact(Game& game, const tk::GameConfig& cfg) {
    const int gap = tk::manhattan(game.npc.position(), game.player.position());
    if (gap > 1) return;              // 没贴上
    if (game.hitInvulnTicks > 0) return;  // 无敌中

    game.player.damage(cfg.npc.contactDamage);
    game.hitInvulnTicks = cfg.hitInvulnTicks;

    const tk::Vec2 away = game.player.position() - game.npc.position();
    const tk::Vec2 offsets[2] = {{away.x, 0}, {0, away.y}};  // 先试主轴，再试副轴
    for (const tk::Vec2& offset : offsets) {
        if (offset.x == 0 && offset.y == 0) continue;  // 同格时 away 是 (0,0)
        const tk::Vec2 target = game.player.position() + offset;
        if (game.map.isWalkable(target)) {
            game.player.setPosition(target);  // 强制位移，绕过 tryMove 的墙体检查
            break;
        }
    }

    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "被 NPC 撞到！-%d HP（剩余 %d）", cfg.npc.contactDamage,
                  game.player.hp());
    setMessage(game, buffer, kMessageShortTtlTicks);

    if (!game.player.alive()) {
        game.lost = true;
        setMessage(game, "你倒下了……", kMessageLongTtlTicks);
    }
}

// ---------------------------------------------------------------------------
// 每 tick 的推进。
//
// ⚠ 注意签名里**没有 deltaMs**。逻辑一律按 tick 计数走：
//   玩家 3 tick 一格、NPC 追击 4 tick 一格、无敌 21 tick。
// 一旦这里重新引入"真实流逝了多少毫秒"，确定性立刻没了。
// ---------------------------------------------------------------------------
void updateGame(Game& game, const tk::InputState& in, const tk::GameConfig& cfg) {
    ++game.tick;
    game.elapsedMs += cfg.tickMs;  // 纯显示用途，逻辑从不读它

    // --- 各种倒计时 ---
    if (game.hitInvulnTicks > 0) --game.hitInvulnTicks;
    if (game.moveCooldownTicks > 0) --game.moveCooldownTicks;
    if (game.messageTtlTicks > 0) {
        --game.messageTtlTicks;
        // 结算画面上的消息不要被自动清掉，否则赢的那一刻刚好看到 "..." 就尴尬了
        if (game.messageTtlTicks == 0 && !game.over()) game.message.clear();
    }

    if (game.over()) return;  // 局已经结束，世界冻结

    // --- 玩家移动 ---
    // 冷却机制的作用：把"按键速度"和"移动速度"解耦。
    // 没有它，按住方向键时会以操作系统的按键重复率移动（而且每个系统还不一样）。
    if (in.move != tk::Direction::None && game.moveCooldownTicks == 0) {
        const bool moved = game.player.tryMove(game.map, in.move);
        game.moveCooldownTicks = cfg.playerMoveIntervalTicks;
        if (!moved) setMessage(game, "前面是墙，绕一下。", kMessageShortTtlTicks);
    }

    // --- NPC 决策：就这一行，全部逻辑在 npc.cpp ---
    // 注意它用的是 game.rng，和地图生成、物品选点是同一个随机源（见文件头 ①）。
    if (game.hasNpc) {
        game.npc.update(game.map, game.player.position(), game.rng);
    }

    resolvePickups(game);
    if (game.hasNpc) resolveNpcContact(game, cfg);
}

// ===========================================================================
// 三、把 Game 翻译成渲染器要的只读快照
// ===========================================================================

tk::RenderState makeRenderState(const Game& game, bool plain) {
    tk::RenderState state;
    state.map = &game.map;
    state.player = &game.player;
    state.npc = game.hasNpc ? &game.npc : nullptr;
    state.items = &game.items;

    state.focus = game.player.position();
    state.title = "TANK KINGDOM";
    state.message = game.message;
    state.remainingItems = static_cast<int>(game.items.size());
    state.totalItems = game.totalItems;
    state.elapsedMs = game.elapsedMs;
    state.paused = game.paused;
    state.gameOver = game.over();
    state.won = game.won;
    state.hint = game.over() ? "R 重开一局    Q 退出"
                             : "WASD/方向键 移动    R 重开    SPACE 暂停    Q 退出";
    state.fingerprint = shortFingerprint(fingerprintHex(game), kHudFingerprintChars);

    // 没有事件消息时，显示一点环境信息，免得那一行空着
    if (state.message.empty()) {
        char buffer[160];
        if (game.hasNpc) {
            std::snprintf(buffer, sizeof(buffer), "seed=%u   NPC (%d,%d) 状态 %s   %s", game.seed,
                          game.npc.position().x, game.npc.position().y,
                          tk::npcStateName(game.npc.state()),
                          plain ? "plain 模式" : "彩色模式");
        } else {
            std::snprintf(buffer, sizeof(buffer), "seed=%u   调试模式（无 NPC）", game.seed);
        }
        state.message = buffer;
    }
    return state;
}

// ---------------------------------------------------------------------------
// 退出时打印的结算。格式尽量"人肉可读 + 机器可 grep"：
// 自检脚本就是靠抓 "状态指纹 : " 这一行来比对确定性的。
// ---------------------------------------------------------------------------
void printSummary(const Game& game) {
    std::cout << "\n";
    std::cout << "===== 本局结束 =====\n";
    std::cout << "结果     : "
              << (game.won ? "胜利（物资全部收集）"
                           : game.lost ? "失败（被 NPC 击倒）" : "中途退出")
              << "\n";
    std::cout << "种子     : " << game.seed << "\n";
    std::cout << "地图     : " << game.map.width() << " x " << game.map.height() << "\n";
    std::cout << "得分     : " << game.player.score() << "\n";
    std::cout << "剩余血量 : " << game.player.hp() << "/" << game.player.maxHp() << "\n";
    std::cout << "步数     : " << game.player.steps() << "\n";
    std::cout << "经过 tick: " << game.tick << "\n";
    std::cout << "随机抽样 : " << game.rng.draws() << " 次\n";
    std::cout << "物品     : " << (game.totalItems - static_cast<int>(game.items.size())) << "/"
              << game.totalItems << " 已收集\n";
    if (game.hasNpc) {
        std::cout << "NPC 状态 : " << tk::npcStateName(game.npc.state()) << " @ ("
                  << game.npc.position().x << "," << game.npc.position().y << ")\n";

        // 这套账本式的决策记录来自工程方法"每个决策点记下理由"：
        // 调 AI 时不用加 printf，直接看最后几次状态变化是怎么发生的。
        const std::vector<tk::NpcDecision> recent = game.npc.recentDecisions();
        if (!recent.empty()) {
            std::cout << "NPC 决策 :\n";
            for (const tk::NpcDecision& d : recent) {
                std::cout << "  [tick " << d.tick << "] " << tk::npcStateName(d.from) << " -> "
                          << tk::npcStateName(d.to) << "   (" << d.reason << ")\n";
            }
        }
    }

    // ⚠ 这一行是确定性自检的抓手（tools/smoke_test.ps1 靠抓它比对两次跑的结果），
    //    格式不要随便改。
    std::cout << "状态指纹 : " << fingerprintHex(game) << "\n";
}

// ===========================================================================
// 四、主循环
// ===========================================================================

int runGame(const Options& opt) {
    // 输出被重定向到文件时自动切成 plain，免得日志里全是转义序列。
    // --color 可以强制覆盖这个判断。
    const bool plain = opt.plain || (!opt.forceColor && !tk::terminal::isTty());

    // RAII：构造函数里开 VT / 切 UTF-8 / 藏光标，析构函数里全部恢复。
    // 不管从这个函数怎么出去（正常 return、提前 return、抛异常），都会恢复。
    tk::terminal::ConsoleSession session(!plain);

    tk::Renderer renderer(opt.config.view, !plain);
    renderer.setAppendMode(plain);

    tk::Input input;
    if (!opt.script.empty()) input.useScript(opt.script);

    // 种子：config.map.seed 为 0 表示"每次都不一样"
    unsigned seed = opt.config.map.seed;
    if (seed == 0) {
        std::random_device device;  // 系统熵源。整局游戏只在这里用一次。
        seed = (static_cast<unsigned>(device()) << 1) ^ static_cast<unsigned>(device());
        if (seed == 0) seed = 1;  // 0 是"随机"的哨兵值，不能真的用它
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
        // 这个查询必须每帧做（用户随时可能拉伸窗口），但实现里是系统调用，
        // 一次几微秒，30 FPS 下完全无感。
        const tk::terminal::Size nowSize = tk::terminal::size();
        if (nowSize.columns != termSize.columns || nowSize.rows != termSize.rows) {
            termSize = nowSize;
            renderer.resize(termSize.columns, termSize.rows);
            renderer.reset();  // 尺寸变了内容也全变了，直接重画
        }

        // --- 输入 ---
        const tk::InputState in = input.poll();
        if (in.quit) running = false;

        // 重开：换个种子但保持"可复现"（线性同余推进一步，不是随机数）。
        // 用随机数的话，重开之后就没法复现那一局了。
        const auto restart = [&]() {
            seed = seed * 1664525u + 1013904223u;
            if (seed == 0) seed = 1;
            game = startNewGame(opt, seed);
            renderer.reset();
        };

        if (in.restart) {
            restart();
        } else if (!game.over()) {
            if (in.togglePause) game.paused = !game.paused;
            if (!game.paused) updateGame(game, in, opt.config);  // ← 固定步长，无 dt
        }

        // --- 画 ---
        renderer.draw(makeRenderState(game, plain));

        // --- 跟踪输出（只往 stderr，绝不污染画面）---
        if (opt.traceEveryTicks > 0 &&
            game.tick % static_cast<std::uint64_t>(opt.traceEveryTicks) == 0) {
            std::fprintf(stderr,
                         "# tick=%-6llu hash=%s player=(%d,%d) hp=%-3d score=%-4d npc=(%d,%d)/%s items=%zu\n",
                         static_cast<unsigned long long>(game.tick), fingerprintHex(game).c_str(),
                         game.player.position().x, game.player.position().y, game.player.hp(),
                         game.player.score(), game.npc.position().x, game.npc.position().y,
                         tk::npcStateName(game.npc.state()), game.items.size());
        }

        ++frames;
        if (opt.maxFrames > 0 && frames >= opt.maxFrames) running = false;

        // --- 帧率控制：只影响观感，不影响逻辑 ---
        // 逻辑推进量恒等于 1 tick/帧，所以这里睡多久都不会改变世界。
        // 也正因为如此，--turbo 去掉 sleep 之后，跑出来的世界与正常速度完全一致。
        if (!opt.turbo) {
            nextFrame += std::chrono::milliseconds(std::max(1, opt.config.frameIntervalMs));
            std::this_thread::sleep_until(nextFrame);

            // 卡顿太久（比如窗口被拖动、断点停住）就别再追赶了，
            // 否则会连续快放好几帧，观感很怪。
            if (Clock::now() - nextFrame > std::chrono::milliseconds(250)) {
                nextFrame = Clock::now();
            }
        }
    }

    if (!plain) {
        // 结算信息要打在干净的地方：先清屏，光标回到左上角
        std::cout << "\x1b[2J\x1b[H";
    }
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
