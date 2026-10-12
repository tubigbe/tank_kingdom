// ============================================================================
// renderer.h —— 鱼缸玻璃
// ----------------------------------------------------------------------------
// 【这个项目的核心乐趣是"看"，所以渲染器不是附属功能，是主玩法。】
//
// 鱼缸里要看见两样东西：
//   1. **世界** —— 地图、树、居民（看它在动）
//   2. **它的脑子** —— 三层各自在想什么、个体为什么选了这个状态
//
// 第 2 样才是重点。一个只会画地图的渲染器，你会看三分钟就腻；
// 而把"王国 → 群体 → 个体"的判断链和分数的四项分解摊开，
// 你才能看懂它在干什么、以及**为什么**。
//
// 版面：
//   +- TANK KINGDOM --- TICK 412 --- SPEED 10x ----------+
//   |  (地图视口：墙 ## / 地面 . / 树 T / 居民 按状态变色) |
//   +----------------------------------------------------+
//   | 木材 7   木头压力 [##########] 100   居民 Work 2/6  |
//   +----------------------------------------------------+
//   | 王国 → 群体   木头压力 = 100       （手动注入）      |   ← 第一层
//   | 群体 → 个体   Harvest    β = 1.00  （压力高于阈值）  |   ← 第二层
//   | 个体决策      Work 0.800 ← 采纳                     |   ← 第三层
//   |               自身 0.000 · 群体 0.800 · 环境 0 · 代价 0 |
//   | 候选排行      #1 Work 0.800  #2 Idle 0.200  #3 Rest 0 |
//   +----------------------------------------------------+
//   1 催木材  2 停工  [ ] 变速  SPACE 暂停  R 重开  Q 退出
//
// 【渲染器是纯只读的】
// 所有指针都是 const。它没有能力改世界，所以"画面和逻辑不一致"这种 bug
// 在这里不可能发生 —— 它没有那个权限。
//
// 【一个性能上的讲究】
// 颜色转义序列只在颜色**真的变化**时才写。40×15 的视口 = 600 格，
// 每格都写一遍 "\x1b[32m" + 内容 + "\x1b[0m" 是 600 × 11 字节 ≈ 6.6 KB/帧，
// 30 FPS 就是 200 KB/s 往终端灌。而相邻格子颜色大量重复，能省掉 80% 以上。
// ============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "color.h"
#include "config.h"
#include "contract.h"
#include "vec2.h"

namespace tk {

class GameMap;
class ResourceField;
class Resident;

// 渲染一帧所需要的**全部**信息。
// 用指针 + 可选，而不是把 Game 传进来 —— 这样渲染器不知道 Game 的存在，
// 它可以渲染任何满足这个形状的东西（自检时就能随便造一个假场景）。
struct RenderState {
    const GameMap* map = nullptr;             // 必须有
    const ResourceField* resources = nullptr;  // 可以为空
    const Resident* resident = nullptr;        // 可以为空
    const KingdomDemand* demand = nullptr;     // 可以为空
    const GroupOrder* order = nullptr;         // 可以为空

    const char* kingdomNote = "";  // 王国层这次的说明文字
    const char* groupNote = "";    // 群体层这次的说明文字

    Vec2 focus{};              // 视口中心
    std::string title = "TANK KINGDOM";
    std::string message;       // 事件行
    std::string hint;          // 操作提示
    std::string fingerprint;   // 状态指纹的短形式（调试用）

    std::uint64_t tick = 0;
    int speedMultiplier = 1;   // 一帧跑几个 tick
    int wood = 0;              // 内核账上的木材（个体产出由内核落盘）
    bool paused = false;
    bool gameOver = false;
};

class Renderer {
public:
    Renderer(const ViewConfig& preferred, bool useColor);

    // 按终端实际大小收缩视口，保证整帧不会换行错位。
    // 每帧调一次（用户随时可能拉伸窗口）。
    void resize(int termColumns, int termRows);

    int viewWidth() const { return viewW_; }
    int viewHeight() const { return viewH_; }
    int frameWidth() const { return viewW_ * 2 + 2; }

    // 帧高 = 视口 + 12 行"框"：
    //   顶边框 1 + 视口 N + 分隔 1 + 状态 1 + 分隔 1 + 三层面板 5 + 分隔 1
    //   + 消息 1 + 提示 1
    // ⚠ 这个数必须和 compose() 里实际写出的行数严格一致 ——
    //   verify 有一条断言盯着它。不一致的后果是每帧会往下滚一行，
    //   几秒钟之后画面就跑没了。
    int frameHeight() const { return viewH_ + 12; }

    // 追加模式：不移动光标、不清屏，顺序打印每一帧。
    // 用于重定向到文件或自动化测试。
    void setAppendMode(bool on) { appendMode_ = on; }

    void reset();

    // 组帧（返回字符串，不输出）。拆出来是为了让自检能"只组帧、不输出"地检查版面。
    std::string compose(const RenderState& state) const;
    void draw(const RenderState& state);

private:
    Vec2 computeOrigin(const RenderState& state) const;
    std::string composeSmallTerminal() const;

    ViewConfig preferred_;
    bool useColor_ = true;
    bool appendMode_ = false;
    bool tooSmall_ = false;
    int viewW_ = 40;
    int viewH_ = 15;
};

}  // namespace tk
