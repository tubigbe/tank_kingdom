// ============================================================================
// renderer.h —— 把游戏状态画成终端里的一帧
// ----------------------------------------------------------------------------
// 【渲染器是纯函数式的】
// 它**只读状态、绝不改状态**。不给它任何写权限（指针全是 const），
// 所以"画面和逻辑不一致"这种 bug 在这里不可能发生 —— 它没有能力制造。
//
// 数据流是单向的：
//     Game（真状态） ──makeRenderState()──> RenderState（只读快照） ──> 字符串
// 单向的好处：想录屏、想写回放、想同时输出到两个地方，都只是多接一根管子，
// 不用碰渲染逻辑本身。
//
// 【视口：为什么需要它】
// 地图是 50×50，终端一屏放不下（放得下也看不清）。所以只画玩家周围一块，
// 这块窗口叫视口。视口跟着玩家走，并且会**贴住地图边缘**而不是露出地图外的
// 空白 —— 否则你沿着边界走的时候，半屏都是空的。
//
// 【版面】
// 每格占 2 个字符宽。为什么不是 1 个：终端字符是 1:2 的高瘦形状，
// 一格画 1 个字符会让地图看起来被竖向拉长一倍。2 个字符正好接近正方形。
//
//   +- TANK KINGDOM ---------------------------------+
//   |. . . . . @ . . ##. . . . . . . . . . . . . . . |   ← 视口 19 行
//   |. . . ##. . . . . . . . . . . . . . . . . . . . |
//   +-------------------------------------------------+
//   |HP [####----] 40/100  SCORE 30  LOOT 2/3  TIME 4s|   ← HUD
//   +-------------------------------------------------+
//   * 拾取 Coin +12                                      ← 事件消息
//     WASD 移动  R 重开  SPACE 暂停  Q 退出              ← 操作提示
//
// 前 23 行（方框）必须**严格等宽**。tools/verify.cpp 里有一条自检专门盯这个：
// 有一版 HUD 行少补了一个空格，右边框就偏了一格，整个画面看起来是斜的。
// ============================================================================
#pragma once

#include <string>
#include <vector>

#include "color.h"
#include "config.h"
#include "vec2.h"

namespace tk {

class GameMap;
class Player;
class Npc;
struct Item;

// 渲染一帧所需要的**全部**信息。
// 用"指针 + 可选"而不是直接把 Game 传进来，是为了让渲染器不知道 Game 的存在：
// 它可以渲染任何满足这个形状的东西（测试时就能随便造一个假场景）。
struct RenderState {
    const GameMap* map = nullptr;              // 必须有
    const Player* player = nullptr;            // 可以为空（自检时只画地图）
    const Npc* npc = nullptr;                  // 可以为空（--no-npc 时）
    const std::vector<Item>* items = nullptr;  // 可以为空

    Vec2 focus{};                  // 视口中心，一般传玩家位置
    std::string title = "TANK KINGDOM";
    std::string message;           // 事件行："拾取 Coin +12"
    std::string hint;              // 操作提示行
    std::string fingerprint;       // 状态指纹的短形式，调试用

    int remainingItems = 0;
    int totalItems = 0;
    long long elapsedMs = 0;
    bool paused = false;
    bool gameOver = false;
    bool won = false;
};

class Renderer {
public:
    // explicit：单个参数的构造函数默认会允许隐式转换（Renderer r = cfg;），
    // 加上 explicit 就只允许显式构造（Renderer r(cfg, true);），避免手滑。
    Renderer(const ViewConfig& preferred, bool useColor);

    // 按终端实际大小收缩视口，保证整帧不会换行错位。
    // 每帧调一次（用户随时可能拉伸窗口），尺寸没变时几乎零开销。
    void resize(int termColumns, int termRows);

    int viewWidth() const { return viewW_; }
    int viewHeight() const { return viewH_; }
    int frameWidth() const { return viewW_ * 2 + 2; }  // 含左右边框
    int frameHeight() const { return viewH_ + 6; }     // 含边框/HUD/消息/提示

    // 追加模式：不移动光标、不清屏，顺序打印每一帧。
    // 用于重定向到文件或自动化测试（否则日志里只有最后一帧）。
    void setAppendMode(bool on) { appendMode_ = on; }

    void reset();  // 清屏（或追加模式下的分隔线）

    // 组帧。返回完整一帧的字符串，不输出。
    // 拆出来是为了让自检可以"只组帧、不输出"地检查版面。
    std::string compose(const RenderState& state) const;

    // 组帧并输出（内部只调一次 terminal::write，减少闪烁）
    void draw(const RenderState& state);

private:
    Vec2 computeOrigin(const RenderState& state) const;
    std::string composeSmallTerminal() const;  // 窗口太小放不下时的降级画面

    ViewConfig preferred_;   // 用户期望的视口大小（可能被终端挤小）
    bool useColor_ = true;
    bool appendMode_ = false;
    bool tooSmall_ = false;  // 终端小到连降级画面都放不下
    int viewW_ = 40;         // 当前实际视口宽（格）
    int viewH_ = 19;         // 当前实际视口高（格）
};

}  // namespace tk
