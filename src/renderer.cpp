// ============================================================================
// renderer.cpp —— 方案 1A：左侧严格全图 + 右侧三层观测面板（纯只读，v4 Stage 1）
// ============================================================================
#include "renderer.h"

#include <algorithm>
#include <cstdio>
#include <string_view>
#include <utility>
#include <vector>

#include "group.h"
#include "kingdom_base.h"
#include "map.h"
#include "resident.h"
#include "resource.h"
#include "terminal.h"

namespace tk {
namespace {

constexpr int kMinViewW = 10;
constexpr int kMinViewH = 6;
constexpr int kMaxViewDim = 400;
constexpr int kHintWidth = 64;   // 严格模式降级提示块的显示宽度
constexpr int kHintHeight = 7;   // 顶边框 + 5 行提示 + 底边框
constexpr int kRightInner = Renderer::kRightWidth - 2;  // 54 列

// ---------------------------------------------------------------------------
// 逐行拼装缓冲：同时跟踪可见列宽。
// visible_ 永远通过 terminal::displayWidth() 或已知 ASCII 宽度更新。
// ---------------------------------------------------------------------------
class FrameBuilder {
public:
    FrameBuilder(bool useColor, std::size_t reserve) : useColor_(useColor) {
        buf_.reserve(reserve);
    }

    void color(Color c) {
        if (!useColor_ || c == current_) return;
        buf_ += ansiFg(c);
        current_ = c;
    }

    void put(std::string_view text) {
        buf_ += text;
        visible_ += terminal::displayWidth(text);
    }

    void put(char c) {
        buf_ += c;
        ++visible_;  // 只用于 ASCII 边框/空格/单个 ASCII 符号
    }

    void putCell(char glyph) {
        buf_ += glyph;
        buf_ += ' ';
        visible_ += 2;
    }

    void putCell(std::string_view glyphs) {
        buf_ += glyphs;
        visible_ += terminal::displayWidth(glyphs);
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

// 取出一段 UTF-8 文本的首个码点长度（字节数）。非法起始/续字节按 1 字节跳过。
std::size_t utf8SequenceLength(std::string_view text, std::size_t i) {
    const unsigned char lead = static_cast<unsigned char>(text[i]);
    std::size_t len = 1;
    if ((lead & 0xE0) == 0xC0) {
        len = 2;
    } else if ((lead & 0xF0) == 0xE0) {
        len = 3;
    } else if ((lead & 0xF8) == 0xF0) {
        len = 4;
    }
    if (i + len > text.size()) len = 1;
    return len;
}

// 按**显示宽度**截断，绝不从 UTF-8 码点中间切断。
std::string clipToWidth(std::string_view text, int maxWidth) {
    if (maxWidth <= 0) return std::string();
    std::string out;
    out.reserve(text.size());
    int width = 0;
    std::size_t i = 0;
    while (i < text.size()) {
        const std::size_t len = utf8SequenceLength(text, i);
        const std::string_view cp = text.substr(i, len);
        const int w = terminal::displayWidth(cp);
        if (width + w > maxWidth) break;
        out.append(cp.data(), cp.size());
        width += w;
        i += len;
    }
    return out;
}

std::string padRight(std::string_view text, int width) {
    std::string out = clipToWidth(text, width);
    const int current = terminal::displayWidth(out);
    if (current < width) out.append(static_cast<std::size_t>(width - current), ' ');
    return out;
}

// 按显示宽度折行；保留显式换行。用于右栏消息/提示。
std::vector<std::string> wrapDisplay(std::string_view text, int width) {
    std::vector<std::string> lines;
    if (width <= 0) {
        lines.push_back(std::string());
        return lines;
    }
    std::size_t start = 0;
    for (;;) {
        const std::size_t nl = text.find('\n', start);
        const std::string_view paragraph =
            nl == std::string_view::npos ? text.substr(start) : text.substr(start, nl - start);
        std::string current;
        int used = 0;
        std::size_t i = 0;
        while (i < paragraph.size()) {
            const std::size_t len = utf8SequenceLength(paragraph, i);
            const std::string_view cp = paragraph.substr(i, len);
            const int w = terminal::displayWidth(cp);
            if (used > 0 && used + w > width) {
                lines.push_back(current);
                current.clear();
                used = 0;
            }
            if (w <= width) {
                current.append(cp.data(), cp.size());
                used += w;
            }
            i += len;
        }
        lines.push_back(current);
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    return lines;
}

std::vector<std::string> splitFrameLines(const std::string& frame) {
    std::vector<std::string> lines;
    std::string current;
    for (char c : frame) {
        if (c == '\n') {
            lines.push_back(current);
            current.clear();
        } else {
            current += c;
        }
    }
    if (!current.empty()) lines.push_back(current);
    return lines;
}

std::string formatScore(double value) {
    if (value == 0.0) value = 0.0;  // 清掉负零
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.3f", value);
    return std::string(buffer);
}

std::string formatBar(int value, int maxValue, int cells, char filledChar, char emptyChar) {
    if (maxValue <= 0) maxValue = 1;
    int filled = (value * cells + maxValue - 1) / maxValue;
    filled = std::max(0, std::min(cells, filled));
    return repeat(filledChar, filled) + repeat(emptyChar, cells - filled);
}

std::string toText(int value) { return std::to_string(value); }

// ---------------------------------------------------------------------------
// 单格绘制：居民 > 资源 > 据点标记 > 地形。每格恰好 2 列。
// ---------------------------------------------------------------------------
void appendCell(FrameBuilder& fb, const RenderState& state, const Vec2& p) {
    const GameMap& map = *state.map;

    if (!map.inBounds(p)) {
        fb.color(Color::Default);
        fb.put("  ");
        return;
    }

    if (state.residents != nullptr) {
        for (std::size_t i = 0; i < state.residentCount; ++i) {
            const Resident& r = state.residents[i];
            if (r.position() == p) {
                // v4：虚弱（satiety==0）居民在地图上统一用亮红警示，仍保留当前状态字形。
                fb.color(r.weakened() ? Color::BrightRed : residentStateColor(r.state()));
                fb.putCell(*residentStateGlyph(r.state()));
                return;
            }
        }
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

    const Tile t = map.at(p);
    if (state.base != nullptr && t == Tile::Floor && state.base->contains(p)) {
        if (p == state.base->center) {
            fb.color(Color::BrightCyan);
            fb.putCell('B');
        } else {
            fb.color(Color::Cyan);
            fb.putCell('.');
        }
        return;
    }

    switch (t) {
        case Tile::Floor:
            fb.color(Color::BrightBlack);
            fb.putCell(". ");
            break;
        case Tile::Wall:
            fb.color(Color::White);
            fb.putCell("##");
            break;
        case Tile::Water:
            fb.color(Color::BrightBlue);
            fb.putCell("~~");
            break;
        case Tile::Ore:
            fb.color(Color::BrightMagenta);
            fb.putCell("**");
            break;
    }
}

int pressureColorIndex(int pressure) {
    if (pressure >= 80) return 0;
    if (pressure >= 1) return 1;
    return 2;
}

// ---------------------------------------------------------------------------
// 右栏内容：纯文本行 + 颜色。调用方统一裁到 54 列并补边框，保证等宽。
// ---------------------------------------------------------------------------
struct PanelLine {
    std::string text;
    Color color = Color::Default;
};

void addLine(std::vector<PanelLine>& lines, std::string text, Color color) {
    lines.push_back(PanelLine{std::move(text), color});
}

std::string separatorText() { return repeat('-', kRightInner); }

std::string residentStateKey(ResidentState state) { return std::string(residentStateName(state)); }

std::string formatSpeed(double multiplier) {
    if (multiplier >= 1.0 && multiplier == static_cast<double>(static_cast<long long>(multiplier))) {
        return std::to_string(static_cast<long long>(multiplier));
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%g", multiplier);
    return std::string(buffer);
}

const char* roleLabel(ResidentRole role) {
    switch (role) {
        case ResidentRole::Woodcutter: return "伐木工";
        case ResidentRole::Hunter: return "猎人";
        case ResidentRole::Miner: return "矿工";
    }
    return "?";
}

const char* carryLabel(CarryResource resource) {
    switch (resource) {
        case CarryResource::None: return "-";
        case CarryResource::Wood: return "木";
        case CarryResource::Meat: return "肉";
        case CarryResource::Iron: return "铁";
    }
    return "?";
}

std::string speciesCell(const RenderState& state, int index) {
    const ResourceType type = static_cast<ResourceType>(index);
    const ResourceInfo& info = resourceInfo(type);
    const int natural = state.resources != nullptr ? state.resources->countNatural(type) : 0;
    const int cap = state.resourceConfig != nullptr ? state.resourceConfig->of(index).naturalCap : 0;
    return std::string(info.name) + "(" + std::string(1, info.glyph) + ") " + toText(natural) + "/" +
           toText(cap);
}

Color pressureColor(int pressure) {
    const int idx = pressureColorIndex(pressure);
    if (idx == 0) return Color::BrightRed;
    if (idx == 1) return Color::BrightYellow;
    return Color::BrightGreen;
}

std::string orderLine(const char* label, const GroupOrder* order) {
    if (order == nullptr) return std::string(label) + ": - | beta = -";
    const char* hint = "";
    switch (order->task) {
        case GroupTask::Standby: hint = "无缺口待命归巢"; break;
        case GroupTask::Harvest: hint = "有缺口派伐木"; break;
        case GroupTask::Hunt: hint = "有缺口派狩猎"; break;
        case GroupTask::Mine: hint = "有缺口派采矿"; break;
    }
    return std::string(label) + ": " + groupTaskName(order->task) + " beta=" +
           formatScore(order->weight) + " | " + hint;
}

std::vector<PanelLine> buildRightContent(const RenderState& state) {
    std::vector<PanelLine> lines;
    lines.reserve(50);

    const Color header = Color::BrightCyan;
    const Color section = Color::BrightBlue;
    const Color sepColor = Color::BrightBlack;

    // 1-3 标题 / Tick / 倍速 / 暂停 / 种子 / 指纹
    addLine(lines, "TANK KINGDOM | 王国观测台", header);
    {
        std::string line = "Tick " + std::to_string(static_cast<unsigned long long>(state.tick));
        line += " | 倍速 " + formatSpeed(state.speedMultiplier) + "x";
        line += state.paused ? " | 已暂停" : " | 运行中";
        if (state.gameOver) line += " | 已结束";
        addLine(lines, line, state.paused ? Color::BrightMagenta : Color::BrightGreen);
    }
    addLine(lines, "种子 " + std::to_string(state.seed) + " | 指纹 " +
                       (state.fingerprint.empty() ? std::string("-") : state.fingerprint),
            Color::BrightWhite);
    addLine(lines, separatorText(), sepColor);

    // 5-12 三资源库存/目标/缺口/压力条 + 10x10 据点
    addLine(lines, "[王国库存] 木/肉/铁", section);
    addLine(lines, "木材 库存 " + toText(state.wood) + " | 目标 " + toText(state.targetWood) +
                       " | 缺口 " + toText(state.woodDeficit), Color::BrightWhite);
    {
        const int p = state.demand != nullptr ? std::clamp(state.demand->woodPressure, 0, 100) : 0;
        addLine(lines, "木压力 [" + formatBar(p, 100, 10, '#', '-') + "] " + toText(p),
                pressureColor(p));
    }
    addLine(lines, "肉类 库存 " + toText(state.meat) + " | 目标 " + toText(state.targetMeat) +
                       " | 缺口 " + toText(state.meatDeficit), Color::BrightWhite);
    {
        const int p = state.demand != nullptr ? std::clamp(state.demand->meatPressure, 0, 100) : 0;
        addLine(lines, "肉压力 [" + formatBar(p, 100, 10, '#', '-') + "] " + toText(p),
                pressureColor(p));
    }
    addLine(lines, "铁矿 库存 " + toText(state.iron) + " | 目标 " + toText(state.targetIron) +
                       " | 缺口 " + toText(state.ironDeficit), Color::BrightWhite);
    {
        const int p = state.demand != nullptr ? std::clamp(state.demand->ironPressure, 0, 100) : 0;
        addLine(lines, "铁压力 [" + formatBar(p, 100, 10, '#', '-') + "] " + toText(p),
                pressureColor(p));
    }
    if (state.base != nullptr) {
        addLine(lines, "据点 中心(" + toText(state.base->center.x) + "," +
                           toText(state.base->center.y) + ") | 范围 " + toText(state.base->width) +
                           "x" + toText(state.base->height) + " | 等级 " +
                           toText(state.base->level),
                Color::BrightWhite);
    } else {
        addLine(lines, "据点 - | 范围 - | 等级 -", Color::BrightBlack);
    }
    addLine(lines, separatorText(), sepColor);

    // 14-17 世界生态 + 铁矿脉储量
    addLine(lines, "[世界生态] 自然数/自然上限 | 铁矿脉", Color::BrightGreen);
    addLine(lines, padRight(speciesCell(state, 0), 25) + " | " + speciesCell(state, 1), Color::Green);
    addLine(lines, padRight(speciesCell(state, 2), 25) + " | " + speciesCell(state, 3), Color::Green);
    if (state.map != nullptr) {
        addLine(lines, "铁矿脉 " + toText(state.map->oreTileCount()) + " 格 | 总储量 " +
                           toText(state.map->totalOreReserve()) + " | 每次 " +
                           toText(state.map->oreYieldPerMine()) + " 铁矿",
                Color::BrightMagenta);
    } else {
        addLine(lines, "铁矿脉 - 格 | 总储量 -", Color::BrightBlack);
    }
    addLine(lines, separatorText(), sepColor);

    // 19-23 第一层：王国 -> 群体
    addLine(lines, "[第一层 王国 -> 群体]", section);
    {
        const int wp = state.demand != nullptr ? state.demand->woodPressure : 0;
        const int mp = state.demand != nullptr ? state.demand->meatPressure : 0;
        const int ip = state.demand != nullptr ? state.demand->ironPressure : 0;
        addLine(lines, "木材: 压力 " + toText(wp) + " | 缺口 " + toText(state.woodDeficit) + "/" +
                           toText(state.woodBatchSize), Color::BrightYellow);
        // v4 第 21 行：肉压 = 手动一路 + 自主饥饿一路，直接叠加；这里拆开给观测台看。
        // 纯 ASCII 括号/加号，全部是窄字符；整行 <=54 列由 verify 断言守住。
        addLine(lines, "肉类: 压力 " + toText(mp) + " (手" + toText(state.manualMeatPressure) +
                           "+饿" + toText(state.hungerMeatPressure) + ") | 缺口 " +
                           toText(state.meatDeficit) + "/" + toText(state.meatBatchSize),
                Color::BrightYellow);
        addLine(lines, "铁矿: 压力 " + toText(ip) + " | 缺口 " + toText(state.ironDeficit) + "/" +
                           toText(state.ironBatchSize), Color::BrightYellow);
        addLine(lines, "压力=clamp(缺口*100/批次,0,100) | 交货才降压", Color::BrightBlack);
    }
    addLine(lines, separatorText(), sepColor);

    // 25-28 第二层：群体 -> 个体（三职业各自读取自己资源的压力）
    addLine(lines, "[第二层 群体 -> 个体]", section);
    addLine(lines, orderLine("木", state.order), Color::BrightCyan);
    addLine(lines, orderLine("肉", state.meatOrder), Color::BrightCyan);
    addLine(lines, orderLine("铁", state.ironOrder), Color::BrightCyan);
    addLine(lines, separatorText(), sepColor);

    // 30-38 第三层：4 名王国实体（每人两行：职业/状态/坐标/背负/同步 + 手持命令）
    addLine(lines, "[第三层 个体层] " + toText(static_cast<int>(state.residentCount)) +
                       " 名王国实体", section);
    for (std::size_t i = 0; i < 4; ++i) {
        if (state.residents != nullptr && i < state.residentCount) {
            const Resident& r = state.residents[i];
            const bool inside = state.base != nullptr && state.base->contains(r.position());
            // 空手时也显示该职业对应的背负种类（木/肉/铁 0/上限），便于读面板。
            CarryResource shownType = r.carryingType();
            if (shownType == CarryResource::None) {
                shownType = r.role() == ResidentRole::Woodcutter ? CarryResource::Wood
                            : r.role() == ResidentRole::Hunter ? CarryResource::Meat
                                                               : CarryResource::Iron;
            }
            std::string status = "#" + toText(static_cast<int>(i + 1)) + " " +
                                 roleLabel(r.role()) + " " + *residentStateGlyph(r.state()) + " " +
                                 residentStateKey(r.state()) + " (" + toText(r.position().x) + "," +
                                 toText(r.position().y) + ") 背负 " +
                                 carryLabel(shownType) + toText(r.carryingAmount()) + "/" +
                                 toText(r.carryCapacity()) + " ";
            status += inside ? "[据点内-已同步]" : "[野外-沿用旧令]";
            addLine(lines, status, r.weakened() ? Color::BrightRed : residentStateColor(r.state()));
            const GroupOrder& held = r.heldOrder();
            // v4：第二行在 手持...beta=... 之后追加 饱<sat> 血<hp>，虚弱时再附 [虚弱]。
            // 最长任务名 Standby [待命]/Harvest [伐木] 下整行恰好 54 列（verify 断言 <=54）。
            std::string heldLine = "    手持 " + std::string(groupTaskName(held.task)) +
                                   " beta=" + formatScore(held.weight) + " 饱" +
                                   toText(r.satiety()) + " 血" + toText(r.hp());
            if (r.weakened()) heldLine += " [虚弱]";
            addLine(lines, heldLine, Color::BrightWhite);
        } else {
            addLine(lines, "#" + toText(static_cast<int>(i + 1)) + " [空槽]", Color::BrightBlack);
            addLine(lines, "    手持 -", Color::BrightBlack);
        }
    }
    addLine(lines, separatorText(), sepColor);

    // 40-46 主观测 #1：四项分解 + Top3
    if (state.residents != nullptr && state.residentCount > 0 &&
        state.residents[0].lastDecision().has_value()) {
        const Resident& observed = state.residents[0];
        const DecisionRecord& rec = *observed.lastDecision();
        const Candidate* chosen = nullptr;
        for (const Candidate& c : observed.lastCandidates()) {
            if (c.state == rec.to) {
                chosen = &c;
                break;
            }
        }
        if (chosen == nullptr && !rec.top.empty()) chosen = &rec.top.front();

        const double total = chosen != nullptr ? chosen->total() : 0.0;
        addLine(lines, "主观测 #1: " + residentStateKey(rec.to) + " " + formatScore(total) +
                           (rec.switched ? " [换]" : " [保持]"),
                Color::BrightYellow);
        addLine(lines, std::string("理由: ") + (rec.reason != nullptr ? rec.reason : ""),
                Color::BrightBlack);
        if (chosen != nullptr) {
            const ScoreTerms& t = chosen->terms;
            addLine(lines, "四项 自身 " + formatScore(t.self) + " | 群体 " + formatScore(t.group) +
                               " | 环境 " + formatScore(t.env),
                    Color::BrightWhite);
            addLine(lines, "     代价 " + formatScore(t.cost) + " | 总分 " + formatScore(t.total()),
                    Color::BrightWhite);
        } else {
            addLine(lines, "四项 自身 - | 群体 - | 环境 - | 代价 -", Color::BrightBlack);
        }
        for (std::size_t k = 0; k < 3; ++k) {
            if (k >= rec.top.size()) break;
            const Candidate& c = rec.top[k];
            std::string line = "Top3 #" + toText(static_cast<int>(k + 1)) + " " +
                               residentStateKey(c.state) + " " + formatScore(c.total());
            if (c.state == rec.to) line += " [采纳]";
            if (!c.feasible) line += " [不可行]";
            addLine(lines, line, k == 0 ? Color::BrightWhite : Color::BrightBlack);
        }
        if (rec.top.empty()) addLine(lines, "Top3 [尚无候选]", Color::BrightBlack);
    } else {
        addLine(lines, "主观测 #1: [还没开始决策]", Color::BrightBlack);
        addLine(lines, "理由: -", Color::BrightBlack);
        addLine(lines, "四项 自身 - | 群体 - | 环境 - | 代价 -", Color::BrightBlack);
        addLine(lines, "Top3 [尚无候选]", Color::BrightBlack);
    }

    // 47-50 事件消息（2 行） + 按键提示（2 行）：前缀与正文同一行，严格收在 50 行内。
    {
        std::string message = state.message.empty() ? std::string("...") : state.message;
        std::replace(message.begin(), message.end(), '\n', ' ');
        const std::vector<std::string> wrapped = wrapDisplay("[事件消息] " + message, kRightInner);
        for (int i = 0; i < 2; ++i) {
            addLine(lines, i < static_cast<int>(wrapped.size())
                               ? wrapped[static_cast<std::size_t>(i)]
                               : std::string(),
                    Color::BrightWhite);
        }
    }
    {
        std::string hint = state.hint.empty()
                               ? std::string("1木材 2肉类 3铁矿 | 0/S停工 | [ ] 变速0.5x | SPACE 暂停 | R 重开 | Q 退出")
                               : state.hint;
        std::replace(hint.begin(), hint.end(), '\n', ' ');
        const std::vector<std::string> wrapped = wrapDisplay("[按键提示] " + hint, kRightInner);
        for (int i = 0; i < 2; ++i) {
            addLine(lines, i < static_cast<int>(wrapped.size())
                               ? wrapped[static_cast<std::size_t>(i)]
                               : std::string(),
                    Color::BrightBlack);
        }
    }
    return lines;
}

}  // namespace

// ---------------------------------------------------------------------------
// Renderer 公共接口
// ---------------------------------------------------------------------------
Renderer::Renderer(const ViewConfig& preferred, bool useColor, bool explicitViewport)
    : preferred_(preferred), useColor_(useColor), explicitViewport_(explicitViewport) {
    viewW_ = std::clamp(preferred_.width, kMinViewW, kMaxViewDim);
    viewH_ = std::clamp(preferred_.height, kMinViewH, kMaxViewDim);
}

void Renderer::resize(int termColumns, int termRows) {
    termCols_ = termColumns;
    termRows_ = termRows;

    if (explicitViewport_) {
        // --view WxH：按指定固定视口渲染，不受当前终端门控；仍不跟随 NPC。
        tooSmall_ = false;
        viewW_ = std::clamp(preferred_.width, kMinViewW, kMaxViewDim);
        viewH_ = std::clamp(preferred_.height, kMinViewH, kMaxViewDim);
        return;
    }

    // 严格全图：视口永远是完整地图尺寸，只判断终端装不装得下。
    viewW_ = std::clamp(preferred_.width, kMinViewW, kMaxViewDim);
    viewH_ = std::clamp(preferred_.height, kMinViewH, kMaxViewDim);
    tooSmall_ = termColumns < requiredWidth() || termRows < requiredHeight();
}

int Renderer::frameWidth() const { return tooSmall_ ? kHintWidth : requiredWidth(); }

int Renderer::frameHeight() const { return tooSmall_ ? kHintHeight : requiredHeight(); }

// 固定取景，不读取任何居民坐标：完整视口=地图；小视口=以地图中心固定取景。
Vec2 Renderer::computeOrigin(const RenderState& state) const {
    const int mapW = state.map != nullptr ? state.map->width() : viewW_;
    const int mapH = state.map != nullptr ? state.map->height() : viewH_;
    Vec2 origin{};
    if (viewW_ >= mapW) {
        origin.x = -(viewW_ - mapW) / 2;
    } else {
        origin.x = (mapW - viewW_) / 2;
    }
    if (viewH_ >= mapH) {
        origin.y = -(viewH_ - mapH) / 2;
    } else {
        origin.y = (mapH - viewH_) / 2;
    }
    return origin;
}

std::string Renderer::composeSmallTerminal() const {
    FrameBuilder fb(useColor_, 1024);
    auto border = [&]() {
        fb.color(Color::BrightBlack);
        fb.put('+');
        fb.put(repeat('-', kHintWidth - 2));
        fb.put('+');
        fb.newline();
    };
    auto row = [&](const std::string& text, Color color) {
        fb.color(Color::BrightBlack);
        fb.put('|');
        fb.color(color);
        fb.put(clipToWidth(text, kHintWidth - 2));
        fb.padTo(kHintWidth - 1);
        fb.color(Color::BrightBlack);
        fb.put('|');
        fb.newline();
    };

    border();
    row(" 终端窗口太小: 无法显示严格全图", Color::BrightRed);
    row(" 当前终端: " + toText(termCols_) + " 列 x " + toText(termRows_) + " 行", Color::BrightWhite);
    row(" 所需最小: " + toText(requiredWidth()) + " 列 x " + toText(requiredHeight()) + " 行",
        Color::BrightYellow);
    row(" 请拉大窗口或调小终端字号", Color::BrightWhite);
    row(" 调试可显式传 --view WxH 指定视口", Color::BrightBlack);
    border();
    return fb.take();
}

std::string Renderer::compose(const RenderState& state) const {
    if (tooSmall_) return composeSmallTerminal();
    if (state.map == nullptr) return std::string();

    // ======================= 左栏：完整地图 / 固定视口 =======================
    const int leftInner = viewW_ * kCellWidth;
    const int leftWidth = leftInner + 2;
    std::vector<std::string> leftLines;
    {
        FrameBuilder fb(useColor_, static_cast<std::size_t>(leftWidth * (viewH_ + 2) + 512));
        const std::string title =
            clipToWidth(state.title.empty() ? std::string_view("TANK KINGDOM") : std::string_view(state.title),
                        std::max(0, leftInner - 4));
        const int titleW = terminal::displayWidth(title);
        // "+- " (3) + title + " " (1) + '-'*n + "+" (1) = leftWidth
        const int dashes = std::max(0, leftWidth - 5 - titleW);
        fb.color(Color::BrightCyan);
        fb.put("+- ");
        fb.put(title);
        fb.put(' ');
        fb.color(Color::BrightBlack);
        fb.put(repeat('-', dashes));
        fb.color(Color::BrightCyan);
        fb.put('+');
        fb.newline();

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

        fb.color(Color::BrightBlack);
        fb.put('+');
        fb.put(repeat('-', leftInner));
        fb.put('+');
        fb.newline();
        leftLines = splitFrameLines(fb.take());
    }

    // ======================= 右栏：三层观测面板 =======================
    std::vector<std::string> rightLines;
    {
        FrameBuilder rb(useColor_, 8192);
        const std::string title = "王国观测台";
        const int titleW = terminal::displayWidth(title);
        rb.color(Color::BrightCyan);
        rb.put("+- ");
        rb.put(title);
        rb.put(' ');
        rb.color(Color::BrightBlack);
        rb.put(repeat('-', std::max(0, kRightWidth - 5 - titleW)));
        rb.color(Color::BrightCyan);
        rb.put('+');
        rb.newline();

        const std::vector<PanelLine> content = buildRightContent(state);
        for (int row = 0; row < viewH_; ++row) {
            rb.color(Color::BrightBlack);
            rb.put('|');
            if (row < static_cast<int>(content.size())) {
                const PanelLine& line = content[static_cast<std::size_t>(row)];
                rb.color(line.color);
                rb.put(clipToWidth(line.text, kRightInner));
            }
            rb.padTo(kRightInner + 1);
            rb.color(Color::BrightBlack);
            rb.put('|');
            rb.newline();
        }

        rb.color(Color::BrightBlack);
        rb.put('+');
        rb.put(repeat('-', kRightWidth - 2));
        rb.put('+');
        rb.newline();
        rightLines = splitFrameLines(rb.take());
    }

    // ======================= 紧贴拼接：左右等高 =======================
    const int frameH = std::max(static_cast<int>(leftLines.size()), static_cast<int>(rightLines.size()));
    const std::string blankLeft(static_cast<std::size_t>(leftWidth), ' ');
    const std::string blankRight(static_cast<std::size_t>(kRightWidth), ' ');
    std::string frame;
    frame.reserve(static_cast<std::size_t>((leftWidth + kRightWidth + 16) * frameH));
    for (int row = 0; row < frameH; ++row) {
        if (row < static_cast<int>(leftLines.size())) {
            frame += leftLines[static_cast<std::size_t>(row)];
        } else {
            frame += blankLeft;
        }
        if (row < static_cast<int>(rightLines.size())) {
            frame += rightLines[static_cast<std::size_t>(row)];
        } else {
            frame += blankRight;
        }
        frame += '\n';
    }
    return frame;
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

    std::string out;
    out.reserve(frame.size() + 8);
    out += "\x1b[H";
    out += frame;
    out += "\x1b[J";
    terminal::write(out);
}

}  // namespace tk
