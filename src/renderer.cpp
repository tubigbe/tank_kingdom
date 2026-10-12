// ============================================================================
// renderer.cpp —— 把世界和它的脑子画出来
// ============================================================================
#include "renderer.h"

#include <algorithm>
#include <cstdio>
#include <string_view>

#include "decision.h"
#include "group.h"
#include "kingdom.h"
#include "map.h"
#include "resident.h"
#include "resource.h"
#include "terminal.h"

namespace tk {
namespace {

constexpr int kCellWidth = 2;
constexpr int kMinViewW = 10;
constexpr int kMinViewH = 6;
constexpr int kMinColumns = 30;
constexpr int kMinRows = 18;

// ---------------------------------------------------------------------------
// 逐行拼装的缓冲
//
// 它同时维护两份长度：
//   buf_.size()  —— 真实字节数（含转义序列）
//   visible_     —— 观众实际看到的**列数**（不含转义序列，中文算 2 列）
//
// ⚠ 排版时永远用 visible_，而 visible_ 必须用 terminal::displayWidth() 算，
//   不能用 text.size()。这两个数在纯 ASCII 下相等，一有中文就分道扬镳 ——
//   而分道扬镳的后果是"右边框整排往左缩"，且**不报错**。
//   本项目真的踩过：三层面板一加中文，方框立刻变成梯形。
// ---------------------------------------------------------------------------
class FrameBuilder {
public:
    FrameBuilder(bool useColor, std::size_t reserve) : useColor_(useColor) {
        buf_.reserve(reserve);
    }

    // 切换颜色。相同颜色直接跳过（见文件头的说明）。
    void color(Color c) {
        if (!useColor_ || c == current_) return;
        buf_ += ansiFg(c);
        current_ = c;
    }

    void put(std::string_view text) {
        buf_ += text;
        visible_ += terminal::displayWidth(text);  // ← 不是 text.size()
    }

    void put(char c) {
        buf_ += c;
        ++visible_;
    }

    void putCell(char glyph) {
        buf_ += glyph;
        buf_ += ' ';
        visible_ += kCellWidth;
    }

    void putCell(std::string_view glyphs) {
        buf_ += glyphs;
        visible_ += static_cast<int>(glyphs.size());
    }

    void newline() {
        if (useColor_ && current_ != Color::Default) {
            buf_ += ansiReset();
            current_ = Color::Default;
        }
        buf_ += '\n';
        visible_ = 0;
    }

    void padTo(int width) {
        while (visible_ < width) {
            buf_ += ' ';
            ++visible_;
        }
    }

    int visible() const { return visible_; }
    std::string take() { return std::move(buf_); }

private:
    std::string buf_;
    bool useColor_ = true;
    Color current_ = Color::Default;
    int visible_ = 0;
};

std::string repeat(char c, int count) {
    return count > 0 ? std::string(static_cast<std::size_t>(count), c) : std::string();
}

// 一个 "标签 值" 的小片段
struct Segment {
    std::string_view label;
    std::string value;
    Color color;
};

// 把若干片段拼成一行，超出宽度就自动丢掉后面的
void appendSegments(FrameBuilder& fb, const std::vector<Segment>& segments, int limit) {
    for (const Segment& seg : segments) {
        const int need = terminal::displayWidth(seg.label) + terminal::displayWidth(seg.value) + 2;
        if (fb.visible() + need > limit) break;
        fb.color(Color::BrightBlack);
        fb.put(seg.label);
        fb.color(seg.color);
        fb.put(seg.value);
        fb.put("  ");
    }
}

// "0.800" 这种三位小数的分数
std::string formatScore(double value) {
    // 顺手清掉"负零"：0.0 * -0.0 得到的是 -0.0，printf 会打成 "-0.000"。
    // 而 -0.0 == 0.0 在 IEEE 754 里是 true，所以这一句能把它换成正零。
    // 面板上出现 -0.000 会让人以为哪儿算错了，浪费你十分钟。
    if (value == 0.0) value = 0.0;

    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.3f", value);
    return std::string(buffer);
}

// 进度条
std::string formatBar(int value, int maxValue, int cells, char filledChar, char emptyChar) {
    if (maxValue <= 0) maxValue = 1;
    int filled = (value * cells + maxValue - 1) / maxValue;
    filled = std::max(0, std::min(cells, filled));
    return repeat(filledChar, filled) + repeat(emptyChar, cells - filled);
}

// ---------------------------------------------------------------------------
// 画一格
//
// 优先级从高到低，**只写在这一处**：
//     居民 > 资源 > 地形
// 居民排最前是因为：树长在你身上的时候，你看不见自己会更糊涂。
// ---------------------------------------------------------------------------
void appendCell(FrameBuilder& fb, const RenderState& state, const Vec2& p) {
    const GameMap& map = *state.map;

    if (!map.inBounds(p)) {  // 视口比地图大时露出来的留白
        fb.color(Color::Default);
        fb.put("  ");
        return;
    }

    if (state.resident != nullptr && state.resident->position() == p) {
        fb.color(residentStateColor(state.resident->state()));
        fb.putCell(*residentStateGlyph(state.resident->state()));
        return;
    }

    if (state.resources != nullptr) {
        const Resource* r = state.resources->at(p);
        if (r != nullptr) {
            const ResourceInfo& info = resourceInfo(r->type);
            fb.color(info.color);
            fb.putCell(info.glyph);
            return;
        }
    }

    if (map.at(p) == Tile::Wall) {
        fb.color(Color::White);
        fb.putCell("##");
    } else {
        fb.color(Color::BrightBlack);
        fb.putCell(". ");
    }
}

int pressureColorIndex(int pressure) {
    if (pressure >= 80) return 0;
    if (pressure >= 40) return 1;
    return 2;
}

}  // namespace

Renderer::Renderer(const ViewConfig& preferred, bool useColor)
    : preferred_(preferred), useColor_(useColor) {
    viewW_ = std::max(kMinViewW, preferred_.width);
    viewH_ = std::max(kMinViewH, preferred_.height);
}

void Renderer::resize(int termColumns, int termRows) {
    tooSmall_ = termColumns < kMinColumns || termRows < kMinRows;
    if (tooSmall_) return;

    const int maxViewW = (termColumns - 3) / kCellWidth;
    const int maxViewH = termRows - 13;  // 框 12 行 + 余量 1 行

    viewW_ = std::clamp(std::min(preferred_.width, maxViewW), kMinViewW, 400);
    viewH_ = std::clamp(std::min(preferred_.height, maxViewH), kMinViewH, 400);
}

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
    FrameBuilder fb(useColor_, 160);
    fb.color(Color::BrightRed);
    fb.put("终端窗口太小，鱼缸放不下\n");
    fb.color(Color::BrightWhite);
    fb.put("请把窗口拉到至少 30 列 x 18 行\n");
    fb.color(Color::BrightBlack);
    fb.put("拉大后画面会自动恢复");
    return fb.take();
}

std::string Renderer::compose(const RenderState& state) const {
    if (tooSmall_) return composeSmallTerminal();

    const int inner = viewW_ * kCellWidth;
    const int frameWidth = inner + 2;

    FrameBuilder fb(useColor_, static_cast<std::size_t>(frameWidth * frameHeight() + 512));

    // ---------------- 顶部：标题 + tick + 倍速 ----------------
    {
        char head[96];
        std::snprintf(head, sizeof(head), " --- TICK %llu --- SPEED %dx",
                      static_cast<unsigned long long>(state.tick), state.speedMultiplier);
        std::string title = state.title + head;

        const std::size_t maxTitle = static_cast<std::size_t>(std::max(0, inner - 4));
        if (title.size() > maxTitle) title.resize(maxTitle);

        fb.color(Color::BrightCyan);
        fb.put("+- ");
        fb.put(title);
        fb.put(' ');
        fb.color(Color::BrightBlack);
        fb.put(repeat('-', std::max(0, inner - 3 - static_cast<int>(title.size()))));
        fb.color(Color::BrightCyan);
        fb.put('+');
        fb.newline();
    }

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
    auto separator = [&]() {
        fb.color(Color::BrightBlack);
        fb.put('+');
        fb.put(repeat('-', inner));
        fb.put('+');
        fb.newline();
    };
    separator();

    // ---------------- 状态行 ----------------
    {
        fb.color(Color::BrightBlack);
        fb.put('|');
        fb.color(Color::Default);

        std::vector<Segment> segments;
        segments.push_back({"木材 ", std::to_string(state.wood), Color::BrightGreen});

        if (state.demand != nullptr) {
            const int p = state.demand->woodPressure;
            const Color barColor = pressureColorIndex(p) == 0   ? Color::BrightRed
                                   : pressureColorIndex(p) == 1 ? Color::BrightYellow
                                                                : Color::BrightBlack;
            segments.push_back({"木头压力 [" + formatBar(p, 100, 10, '#', '-') + "] " +
                                    std::to_string(p),
                                "", barColor});
        }

        if (state.resident != nullptr) {
            segments.push_back({"树 ", std::to_string(state.resources != nullptr
                                                          ? state.resources->count()
                                                          : 0),
                                Color::BrightGreen});
            segments.push_back({"居民 ", residentStateName(state.resident->state()),
                                residentStateColor(state.resident->state())});
            if (state.resident->hasTarget()) {
                char tgt[48];
                std::snprintf(tgt, sizeof(tgt), "(%d,%d) %d/%d",
                              state.resident->target().x, state.resident->target().y,
                              state.resident->progress(), state.resident->neededTicks());
                segments.push_back({"目标 ", tgt, Color::BrightWhite});
            }
        }

        if (state.paused) segments.push_back({"", "-- 暂停 --", Color::BrightMagenta});
        if (!state.fingerprint.empty()) {
            segments.push_back({"HASH ", state.fingerprint, Color::BrightBlack});
        }

        appendSegments(fb, segments, inner + 1);
        fb.padTo(inner + 1);
        fb.color(Color::BrightBlack);
        fb.put('|');
        fb.newline();
    }

    separator();

    // ---------------- 三层决策面板（这个项目最值钱的一屏）----------------
    //
    // ⚠ 面板里的符号全部用 ASCII：
    //     用 "->" 不用 "→"，用 "beta" 不用 "β"，用 "|" 不用 "·"
    //   因为这些字符在 Unicode 里是 **Ambiguous（歧义宽度）** ——
    //   西文终端算 1 列、CJK 语系终端可能算 2 列，代码里没法两边都对。
    //   中文标签是 Wide（宽度确定 = 2），可以放心用；歧义的必须换掉。
    auto panelRow = [&](const std::string& text, Color color) {
        fb.color(Color::BrightBlack);
        fb.put('|');
        fb.color(color);
        fb.put(text);
        fb.padTo(inner + 1);
        fb.color(Color::BrightBlack);
        fb.put('|');
        fb.newline();
    };

    {
        // 第一层：王国
        std::string line = "王国 -> 群体  ";
        if (state.demand != nullptr) {
            line += "木头压力 = " + std::to_string(state.demand->woodPressure);
        }
        line += "     ";
        line += state.kingdomNote != nullptr ? state.kingdomNote : "";
        panelRow(line, Color::BrightBlue);
    }

    {
        // 第二层：群体
        std::string line = "群体 -> 个体  ";
        if (state.order != nullptr) {
            line += groupTaskName(state.order->task);
            line += "   beta = " + formatScore(state.order->weight);
        }
        line += "     ";
        line += state.groupNote != nullptr ? state.groupNote : "";
        panelRow(line, Color::BrightCyan);
    }

    if (state.resident != nullptr && state.resident->lastDecision().has_value()) {
        const DecisionRecord& rec = *state.resident->lastDecision();

        // 第三层：个体 —— 选了谁、为什么
        {
            std::string line = "个体决策      ";
            line += residentStateName(rec.to);
            if (!rec.top.empty()) {
                line += "  " + formatScore(rec.top.front().total());
                line += rec.switched ? "  [换]" : "  [保持]";
            }
            line += "     ";
            line += rec.reason;
            panelRow(line, Color::BrightYellow);
        }

        // 分数分解 —— 调参时你全靠这一行
        if (!rec.top.empty()) {
            const Candidate& chosen = rec.top.front();
            std::string line = "              自身 ";
            line += formatScore(chosen.terms.self);
            line += "  |  群体 " + formatScore(chosen.terms.group);
            line += "  |  环境 " + formatScore(chosen.terms.env);
            line += "  |  代价 " + formatScore(chosen.terms.cost);
            panelRow(line, Color::BrightBlack);
        }

        // 候选排行 —— 前三名各自的分数
        {
            std::string line = "候选排行      ";
            for (std::size_t i = 0; i < rec.top.size(); ++i) {
                const Candidate& c = rec.top[i];
                line += "#" + std::to_string(i + 1) + " ";
                line += residentStateName(c.state);
                line += " " + formatScore(c.total());
                if (!c.feasible) line += "[不可行]";
                line += "   ";
            }
            panelRow(line, Color::BrightBlack);
        }
    } else {
        panelRow("个体决策      [还没开始决策]", Color::BrightBlack);
        panelRow("", Color::BrightBlack);
        panelRow("", Color::BrightBlack);
    }

    separator();

    // ---------------- 底部：事件消息 + 操作提示 ----------------
    fb.color(state.message.empty() ? Color::BrightBlack : Color::BrightWhite);
    fb.put(state.message.empty() ? std::string_view("...") : std::string_view(state.message));
    fb.newline();

    fb.color(Color::BrightBlack);
    fb.put(state.hint);
    fb.newline();

    return fb.take();
}

void Renderer::reset() {
    if (appendMode_) {
        terminal::write("\n===== 新的一局 =====\n");
        return;
    }
    terminal::clearScreen();
}

void Renderer::draw(const RenderState& state) {
    std::string frame = compose(state);

    if (appendMode_) {
        terminal::write(frame);
        return;
    }

    // 光标回左上角覆盖上一帧，比"清屏再画"稳定得多 —— 清屏会闪。
    // 末尾的 \x1b[J 清掉本帧没覆盖到的残留（比如窗口从大变小之后）。
    std::string out;
    out.reserve(frame.size() + 8);
    out += "\x1b[H";
    out += frame;
    out += "\x1b[J";
    terminal::write(out);
}

}  // namespace tk
