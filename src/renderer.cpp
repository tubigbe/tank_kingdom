// ============================================================================
// renderer.cpp —— 帧的拼装
// ----------------------------------------------------------------------------
// 整个渲染只有一个性能上的讲究：**颜色转义序列只在颜色真的变化时才写**。
//
// 40×19 的视口 = 760 格。每格都写一遍 "\x1b[90m" + 内容 + "\x1b[0m"
// 是 760 × 约 11 字节 ≈ 8.4 KB/帧，30 FPS 就是 250 KB/s 往终端灌。
// 而实际上相邻格子颜色大量重复（一整行地面都是同一个颜色），
// 所以只记"当前颜色是什么"，变了才写。实测能省掉 80% 以上的输出量。
//
// 这个优化没让它变难读：全部封装在 FrameBuilder::color() 里，
// 调用方写起来还是"这一格要用什么颜色"。
// ============================================================================
#include "renderer.h"

#include <algorithm>
#include <cstdio>
#include <string_view>

#include "item.h"
#include "map.h"
#include "npc.h"
#include "player.h"
#include "terminal.h"

namespace tk {
namespace {

constexpr int kCellWidth = 2;  // 每格占几个字符列
constexpr int kMinViewW = 10;  // 视口下限，再小就没法玩了
constexpr int kMinViewH = 6;
constexpr int kMinColumns = 26;  // 终端比这还小就直接显示提示，不硬画
constexpr int kMinRows = 14;

// ---------------------------------------------------------------------------
// 逐行拼装的缓冲
//
// 它同时维护两份长度：
//   buf_.size()  —— 真实字节数（含转义序列）
//   visible_     —— 观众实际看到的字符数（不含转义序列）
// 排版时永远用 visible_：否则算出来的宽度会把 "\x1b[90m" 这 5 个字节也算进去。
// 这个区分是终端 UI 里最容易写错的地方之一。
// ---------------------------------------------------------------------------
class FrameBuilder {
public:
    FrameBuilder(bool useColor, std::size_t reserve) : useColor_(useColor) {
        buf_.reserve(reserve);  // 预留够大，避免边拼边扩容
    }

    // 切换颜色。相同颜色直接跳过（见文件头的说明）。
    void color(Color c) {
        if (!useColor_ || c == current_) return;
        buf_ += ansiFg(c);
        current_ = c;
    }

    // std::string_view：只借用字符串、不拷贝、不持有。
    // 传字符串字面量时零开销（不会构造 std::string）。
    void put(std::string_view text) {
        buf_ += text;
        visible_ += static_cast<int>(text.size());
    }

    void put(char c) {
        buf_ += c;
        ++visible_;
    }

    // 画一格：字符 + 一个空格，凑满两列
    void putCell(char glyph) {
        buf_ += glyph;
        buf_ += ' ';
        visible_ += kCellWidth;
    }

    // 有些格子本身就要占满两列（比如墙是 "##"）
    void putCell(std::string_view glyphs) {
        buf_ += glyphs;
        visible_ += static_cast<int>(glyphs.size());
    }

    void newline() {
        // 行尾补一个 reset：否则颜色会渗到下一行（尤其是消息行被截断时）
        if (useColor_ && current_ != Color::Default) {
            buf_ += ansiReset();
            current_ = Color::Default;
        }
        buf_ += '\n';
        visible_ = 0;  // 新的一行，重新计数
    }

    void padTo(int width) {
        while (visible_ < width) {
            buf_ += ' ';
            ++visible_;
        }
    }

    int visible() const { return visible_; }
    std::string take() { return std::move(buf_); }  // move 出去，不拷贝

private:
    std::string buf_;
    bool useColor_ = true;
    Color current_ = Color::Default;
    int visible_ = 0;
};

std::string repeat(char c, int count) {
    // std::string 的"填充构造函数"：n 个 c
    return count > 0 ? std::string(static_cast<std::size_t>(count), c) : std::string();
}

// 毫秒 → "12.3s" 或 "1m02s"
std::string formatDuration(long long ms) {
    if (ms < 0) ms = 0;
    const long long totalSeconds = ms / 1000;
    const long long minutes = totalSeconds / 60;
    const long long seconds = totalSeconds % 60;

    char buffer[32];  // snprintf 比 ostringstream 快得多，也不会带 locale 开销
    if (minutes > 0) {
        std::snprintf(buffer, sizeof(buffer), "%lldm%02llds", minutes, seconds);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%lld.%llds", totalSeconds, (ms % 1000) / 100);
    }
    return std::string(buffer);
}

// 血量条："########--"
std::string formatHpBar(int hp, int maxHp, int cells) {
    if (maxHp <= 0) maxHp = 1;
    // 向上取整：只要还有一滴血，就至少亮一格。
    // 用 (hp*cells + maxHp - 1) / maxHp 而不是整数除法 —— 后者会把 1/100 血显示成空格。
    int filled = (hp * cells + maxHp - 1) / maxHp;
    filled = std::max(0, std::min(cells, filled));
    return repeat('#', filled) + repeat('-', cells - filled);
}

Color hpColor(int hp, int maxHp) {
    if (maxHp <= 0) return Color::BrightRed;
    const int percent = hp * 100 / maxHp;
    if (percent > 60) return Color::BrightGreen;
    if (percent > 30) return Color::BrightYellow;
    return Color::BrightRed;
}

// ---------------------------------------------------------------------------
// 画一格。**优先级从高到低**，这就是"谁盖住谁"的规则，只写在这一处：
//     玩家 > NPC > 物品 > 地形
// 玩家排最前是因为：NPC 踩在你身上的时候，你看不见自己会更慌。
// ---------------------------------------------------------------------------
void appendCell(FrameBuilder& fb, const RenderState& state, const Vec2& p) {
    const GameMap& map = *state.map;

    // 视口比地图大时（小地图 + 大窗口），边缘会露出地图外，画成空白
    if (!map.inBounds(p)) {
        fb.color(Color::Default);
        fb.put("  ");
        return;
    }

    if (state.player != nullptr && state.player->position() == p) {
        fb.color(Color::BrightGreen);
        fb.putCell('@');
        return;
    }

    if (state.npc != nullptr && state.npc->position() == p) {
        fb.color(state.npc->color());   // 颜色 = 它的状态，红的就是在追你
        fb.putCell(state.npc->glyph()); // 字符 = 它的朝向
        return;
    }

    if (state.items != nullptr) {
        for (const Item& item : *state.items) {  // 物品最多两三个，线性找完全够
            if (item.position == p) {
                const ItemInfo& info = itemInfo(item.type);
                fb.color(info.color);
                fb.putCell(info.glyph);
                return;
            }
        }
    }

    if (map.at(p) == Tile::Wall) {
        fb.color(Color::White);
        fb.putCell("##");  // 墙占满两列，看起来才像墙
    } else {
        fb.color(Color::BrightBlack);
        fb.putCell(". ");  // 地面用暗点，不抢眼
    }
}

// HUD 里的一个片段：标签用青色，数值用指定颜色
struct HudSegment {
    std::string_view label;
    std::string value;
    Color valueColor;
};

}  // namespace

Renderer::Renderer(const ViewConfig& preferred, bool useColor)
    : preferred_(preferred), useColor_(useColor) {
    viewW_ = std::max(kMinViewW, preferred_.width);
    viewH_ = std::max(kMinViewH, preferred_.height);
}

void Renderer::resize(int termColumns, int termRows) {
    tooSmall_ = termColumns < kMinColumns || termRows < kMinRows;
    if (tooSmall_) return;  // 保持上一次的视口，先显示提示

    // 每格 2 列，左右各 1 个边框字符，右边再留 1 列 ——
    // 不留这一列的话，正好写到最后一列时很多终端会自动换行，整个版面就散了。
    const int maxViewW = (termColumns - 3) / kCellWidth;

    // 纵向：顶边框 1 + 视口 N + 分隔线 1 + HUD 1 + 底边框 1 + 消息 1 + 提示 1
    const int maxViewH = termRows - 7;

    // clamp 是"先取小、再夹到区间内"：std::min 保证不超过终端，
    // clamp 保证不低于可用下限。
    viewW_ = std::clamp(std::min(preferred_.width, maxViewW), kMinViewW, 400);
    viewH_ = std::clamp(std::min(preferred_.height, maxViewH), kMinViewH, 400);
}

// ---------------------------------------------------------------------------
// 视口左上角在地图里的坐标
//
// 两种情况：
//   * 地图比视口大：以 focus 为中心，但**贴边**（clamp 到 [0, mapW - viewW]）
//   * 地图比视口小：居中，origin 是负数，左右留白
// ---------------------------------------------------------------------------
Vec2 Renderer::computeOrigin(const RenderState& state) const {
    const int mapW = state.map != nullptr ? state.map->width() : viewW_;
    const int mapH = state.map != nullptr ? state.map->height() : viewH_;

    Vec2 origin{};
    if (viewW_ >= mapW) {
        origin.x = -(viewW_ - mapW) / 2;
    } else {
        origin.x = std::clamp(state.focus.x - viewW_ / 2, 0, mapW - viewW_);
    }
    if (viewH_ >= mapH) {
        origin.y = -(viewH_ - mapH) / 2;
    } else {
        origin.y = std::clamp(state.focus.y - viewH_ / 2, 0, mapH - viewH_);
    }
    return origin;
}

std::string Renderer::composeSmallTerminal() const {
    FrameBuilder fb(useColor_, 128);
    fb.color(Color::BrightRed);
    fb.put("终端窗口太小，画面放不下\n");
    fb.color(Color::BrightWhite);
    fb.put("请把窗口拉到至少 26 列 x 14 行\n");
    fb.color(Color::BrightBlack);
    fb.put("拉大后画面会自动恢复");
    return fb.take();
}

std::string Renderer::compose(const RenderState& state) const {
    if (tooSmall_) return composeSmallTerminal();

    const int inner = viewW_ * kCellWidth;  // 方框内部的字符宽度
    const int frameWidth = inner + 2;       // 加上左右边框

    FrameBuilder fb(useColor_, static_cast<std::size_t>(frameWidth * frameHeight() + 256));

    // ---------------- 顶部边框（兼标题栏）----------------
    std::string title = state.title;
    const std::size_t maxTitle = static_cast<std::size_t>(std::max(0, inner - 4));
    if (title.size() > maxTitle) title.resize(maxTitle);  // 太长就截断

    // 算下来这一行正好 frameWidth 个可见字符：
    //   "+- "(3) + title(T) + " "(1) + '-'×D + "+"(1) = inner + 2
    //   => D = inner - 3 - T
    const int titlePad = inner - 3 - static_cast<int>(title.size());

    fb.color(Color::BrightCyan);
    fb.put("+- ");
    fb.put(title);
    fb.put(' ');
    fb.color(Color::BrightBlack);
    fb.put(repeat('-', std::max(0, titlePad)));
    fb.color(Color::BrightCyan);
    fb.put("+");
    fb.newline();

    // ---------------- 地图视口 ----------------
    const Vec2 origin = computeOrigin(state);
    for (int vy = 0; vy < viewH_; ++vy) {
        fb.color(Color::BrightBlack);
        fb.put('|');
        const int my = origin.y + vy;
        for (int vx = 0; vx < viewW_; ++vx) {
            appendCell(fb, state, Vec2{origin.x + vx, my});
        }
        fb.color(Color::BrightBlack);
        fb.put('|');
        fb.newline();
    }

    // ---------------- 分隔线 ----------------
    fb.color(Color::BrightBlack);
    fb.put('+');
    fb.put(repeat('-', inner));
    fb.put('+');
    fb.newline();

    // ---------------- HUD ----------------
    // 片段按重要性排序。窗口窄的时候从后往前丢（见下面 break 那句），
    // 保证"血量"永远可见，"指纹"最先被牺牲。
    const int maxHp = state.player != nullptr ? state.player->maxHp() : 1;
    const int hp = state.player != nullptr ? state.player->hp() : 0;
    const int score = state.player != nullptr ? state.player->score() : 0;

    std::vector<HudSegment> segments;
    segments.push_back({"HP ", formatHpBar(hp, maxHp, 10) + " " + std::to_string(hp) + "/" +
                                 std::to_string(maxHp),
                        hpColor(hp, maxHp)});
    segments.push_back({"SCORE ", std::to_string(score), Color::BrightWhite});
    segments.push_back({"LOOT ", std::to_string(state.totalItems - state.remainingItems) + "/" +
                                     std::to_string(state.totalItems),
                        state.remainingItems == 0 ? Color::BrightGreen : Color::BrightYellow});
    segments.push_back({"TIME ", formatDuration(state.elapsedMs), Color::BrightWhite});
    if (state.npc != nullptr) {
        segments.push_back({"NPC ", state.npc->statusText(), state.npc->color()});
    }
    if (state.paused) {
        segments.push_back({"", "-- PAUSED --", Color::BrightMagenta});
    }
    if (!state.fingerprint.empty()) {
        // 状态指纹：调试用。同一个种子 + 同一串按键，这个值必须每次都一样。
        segments.push_back({"HASH ", state.fingerprint, Color::BrightBlack});
    }

    fb.color(Color::BrightBlack);
    fb.put('|');
    fb.color(Color::Default);
    for (const HudSegment& seg : segments) {
        const int need = static_cast<int>(seg.label.size() + seg.value.size() + 2);
        if (fb.visible() + need > inner - 1) break;  // 放不下就丢掉后面所有片段
        fb.color(Color::BrightCyan);
        fb.put(seg.label);
        fb.color(seg.valueColor);
        fb.put(seg.value);
        fb.put("  ");
    }
    // 左边框已经占了 1 列，所以内容要补到 inner 列，总共 inner + 1 列。
    //
    // ⚠ 这里踩过坑：写成 padTo(inner) 会导致整行少 1 个字符，
    // 右边框比别的行往左偏一格，画面看起来是斜的。
    // tools/verify.cpp 里有一条自检专门检查"方框所有行等宽"，就是为了防这个。
    fb.padTo(inner + 1);
    fb.color(Color::BrightBlack);
    fb.put('|');
    fb.newline();

    // ---------------- 底部边框 ----------------
    fb.color(Color::BrightBlack);
    fb.put('+');
    fb.put(repeat('-', inner));
    fb.put('+');
    fb.newline();

    // ---------------- 事件消息 ----------------
    if (state.gameOver) {
        const std::string banner =
            state.won ? "*** 你搜刮完了全部物资，WIN！按 R 再来一局，Q 退出 ***"
                      : "*** 你被 NPC 放倒了，GAME OVER。按 R 再来一局，Q 退出 ***";
        fb.color(state.won ? Color::BrightGreen : Color::BrightRed);
        fb.put(banner);
    } else {
        fb.color(state.paused ? Color::BrightMagenta : Color::BrightWhite);
        // 三目里两个分支类型必须一致，所以都显式写成 std::string_view
        fb.put(state.message.empty() ? std::string_view("...")
                                     : std::string_view(state.message));
    }
    fb.newline();

    // ---------------- 操作提示 ----------------
    fb.color(Color::BrightBlack);
    fb.put(state.hint);
    fb.newline();

    return fb.take();
}

void Renderer::reset() {
    if (appendMode_) {
        terminal::write("\n===== new game =====\n");
        return;
    }
    terminal::clearScreen();
}

void Renderer::draw(const RenderState& state) {
    std::string frame = compose(state);

    if (appendMode_) {
        terminal::write(frame);  // 顺序追加，方便重定向到文件
        return;
    }

    // 光标回左上角覆盖上一帧，比"清屏再画"稳定得多 ——
    // 清屏会产生一次全黑瞬间，30 FPS 下就是明显闪烁。
    // 末尾的 \x1b[J 清掉本帧没覆盖到的残留（比如窗口从大变小之后）。
    std::string out;
    out.reserve(frame.size() + 8);
    out += "\x1b[H";
    out += frame;
    out += "\x1b[J";
    terminal::write(out);
}

}  // namespace tk
