// ============================================================================
// renderer.cpp —— 方案 1A：左侧严格全图 + 右侧三层观测面板（纯只读，v4 Stage 1）
// ============================================================================
#include "renderer.h"

#include <algorithm>
#include <cstdio>
#include <string_view>
#include <utility>
#include <vector>

#include "building.h"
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

// 生理三态配色（左右两栏共用）：
//   Healthy  -> 沿用当前 ResidentState 的状态色；
//   Weakened -> BrightYellow（虚弱：不回血、不扣血、仍可工作/归巢）；
//   Starving -> BrightRed（饥饿：不回血、持续扣血、不可工作、野外冻结）。
// 与 Starving 的亮红明确区分；字形仍保持当前状态字形 o/@/R/z。
Color residentConditionColor(const Resident& r) {
    if (r.isStarving()) return Color::BrightRed;
    if (r.isWeakened()) return Color::BrightYellow;
    return residentStateColor(r.state());
}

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
                // v4 三态：Starving 亮红警示、Weakened 亮黄警示，Healthy 用状态色；仍保留状态字形。
                fb.color(residentConditionColor(r));
                fb.putCell(*residentStateGlyph(r.state()));
                return;
            }
        }
    }

    // Round 2：建筑/农场层在居民之下、资源之上。单格仍恰好 2 列（ASCII 字形 + 空格）。
    //   Planned 'P' / UnderConstruction 'h' / 完工农场按 9 格 CropStage: Empty '_'、Growing 'g'、Mature 'W'。
    if (state.buildings != nullptr) {
        for (const Building& b : state.buildings->all()) {
            if (!b.contains(p)) continue;
            const BuildingInfo& info = buildingInfo(b.type);
            if (b.status == BuildingStatus::Planned) {
                fb.color(Color::BrightBlack);
                fb.putCell(info.glyphPlanned);
                return;
            }
            if (b.status == BuildingStatus::UnderConstruction) {
                fb.color(Color::BrightYellow);
                fb.putCell(info.glyphConstruction);
                return;
            }
            const int idx = b.tileIndex(p);
            if (idx < 0) continue;
            switch (b.crops[static_cast<std::size_t>(idx)].stage) {
                case CropStage::Empty:
                    fb.color(Color::Yellow);
                    fb.putCell(info.glyphEmpty);
                    break;
                case CropStage::Growing:
                    fb.color(Color::Green);
                    fb.putCell(info.glyphGrowing);
                    break;
                case CropStage::Mature:
                    fb.color(Color::BrightYellow);
                    fb.putCell(info.glyphMature);
                    break;
            }
            return;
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

std::string formatSpeed(double multiplier) {
    if (multiplier >= 1.0 && multiplier == static_cast<double>(static_cast<long long>(multiplier))) {
        return std::to_string(static_cast<long long>(multiplier));
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%g", multiplier);
    return std::string(buffer);
}

const char* carryLabel(CarryResource resource) {
    switch (resource) {
        case CarryResource::None: return "-";
        case CarryResource::Wood: return "木";
        case CarryResource::Meat: return "肉";
        case CarryResource::Iron: return "铁";
        case CarryResource::Wheat: return "麦";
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
    if (pressure >= 80) return Color::BrightRed;
    if (pressure >= 1) return Color::BrightYellow;
    return Color::BrightGreen;
}

void addResourceLines(std::vector<PanelLine>& lines, const char* name, const char* shortName,
                      int stock, int target, int deficit, int rawPressure,
                      const std::string& stockSuffix = std::string()) {
    addLine(lines, std::string(name) + " 库存 " + toText(stock) + " | 目标 " + toText(target) +
                       " | 缺口 " + toText(deficit) + stockSuffix,
            Color::BrightWhite);
    const int p = std::clamp(rawPressure, 0, 100);
    addLine(lines, std::string(shortName) + "压力 [" + formatBar(p, 100, 10, '#', '-') + "] " +
                       toText(p),
            pressureColor(p));
}

void addWrappedSection(std::vector<PanelLine>& lines, const char* prefix, std::string text,
                       Color color) {
    std::replace(text.begin(), text.end(), '\n', ' ');
    const std::vector<std::string> wrapped = wrapDisplay(std::string(prefix) + text, kRightInner);
    for (int i = 0; i < 2; ++i) {
        addLine(lines, i < static_cast<int>(wrapped.size()) ? wrapped[static_cast<std::size_t>(i)]
                                                            : std::string(),
                color);
    }
}

std::string orderLine(const char* label, const GroupOrder* order) {
    if (order == nullptr) return std::string(label) + ": - | beta = -";
    const char* hint = "";
    switch (order->task) {
        case GroupTask::Standby: hint = "无缺口待命归巢"; break;
        case GroupTask::Harvest: hint = "有缺口派伐木"; break;
        case GroupTask::Hunt: hint = "有缺口派狩猎"; break;
        case GroupTask::Mine: hint = "有缺口派采矿"; break;
        case GroupTask::Build: hint = "有工地派工匠"; break;
        case GroupTask::Farm: hint = "有农活派农民"; break;
    }
    return std::string(label) + ": " + groupTaskName(order->task) + " beta=" +
           formatScore(order->weight) + " | " + hint;
}

// ---------------------------------------------------------------------------
// Round 2：农业/多居民紧凑右栏（居民 >4 或存在建筑/小麦时启用）
// 50 行 = 固定头部 32 行 + 动态区 8 行（居民单行摘要 + 农场状态/小麦累计）+ 固定底部 10 行。
// 动态区超限时安全截断：居民最多占 6 行（>6 人时前 5 人 + 1 行“另N名见摘要”），剩余行给农场；
// 农场明细超限只保留汇总（规/施/完/需木/麦 存交吃），绝不溢出 54 列内宽。
// ---------------------------------------------------------------------------
std::string compactOrderLine(const char* label, const GroupOrder* order) {
    if (order == nullptr) return std::string(label) + ": -";
    return std::string(label) + ": " + groupTaskName(order->task) + " beta=" + formatScore(order->weight);
}

const char* buildingStatusShort(BuildingStatus status) {
    switch (status) {
        case BuildingStatus::Planned: return "规划";
        case BuildingStatus::UnderConstruction: return "施工";
        case BuildingStatus::Completed: return "完工";
    }
    return "?";
}

std::string compactResidentLine(const Resident& r, std::size_t index) {
    const RoleStaticInfo& info = roleInfo(r.role());
    const CarryResource shown =
        r.carryingType() != CarryResource::None ? r.carryingType() : info.primaryCargo;
    char buffer[256];
    std::snprintf(buffer, sizeof(buffer), "#%d %s %s %s (%d,%d) 背 %s%d/%d 饱%d 血%d",
                  static_cast<int>(index + 1), info.labelZh, residentStateGlyph(r.state()),
                  residentStateName(r.state()), r.position().x, r.position().y, carryLabel(shown),
                  r.carryingAmount(), r.carryCapacity(), r.satiety(), r.hp());
    std::string line = buffer;
    if (r.isStarving()) line += " [饥饿]";
    else if (r.isWeakened()) line += " [虚弱]";
    return line;
}

std::string compactFarmLine(const Building& b) {
    char buffer[256];
    std::snprintf(buffer, sizeof(buffer),
                  "农场#%llu (%d,%d) %s 进%d/%d 农#%llu 空%d 长%d 熟%d",
                  static_cast<unsigned long long>(b.id), b.origin.x, b.origin.y,
                  buildingStatusShort(b.status), b.buildProgress, b.buildNeeded,
                  static_cast<unsigned long long>(b.assignedWorkerId),
                  b.countStage(CropStage::Empty), b.countStage(CropStage::Growing),
                  b.countStage(CropStage::Mature));
    return buffer;
}

// 自主演化经济 Top-3 短码（右栏 54 列内宽紧凑展示用）。
const char* economyActionShort(KingdomActionKind action) {
    switch (action) {
        case KingdomActionKind::Hold: return "H";
        case KingdomActionKind::PlanFarm: return "PF";
        case KingdomActionKind::AssignWoodcutter: return "AW";
        case KingdomActionKind::AssignBuilder: return "AB";
        case KingdomActionKind::AssignFarmer: return "AF";
        case KingdomActionKind::AssignMiner: return "AM";
    }
    return "?";
}

std::vector<PanelLine> buildCompactContent(const RenderState& state) {
    std::vector<PanelLine> lines;
    lines.reserve(50);
    const Color header = Color::BrightCyan;
    const Color section = Color::BrightBlue;
    const Color sepColor = Color::BrightBlack;
    const auto sep = [&]() { addLine(lines, separatorText(), sepColor); };
    const BuildingConfig fallbackBcfg{};
    const BuildingConfig& bcfg = state.buildingConfig != nullptr ? *state.buildingConfig : fallbackBcfg;
    const int wp = state.demand != nullptr ? state.demand->woodPressure : 0;
    const int mp = state.demand != nullptr ? state.demand->meatPressure : 0;
    const int ip = state.demand != nullptr ? state.demand->ironPressure : 0;
    const int bp = state.demand != nullptr ? state.demand->buildPressure : 0;
    const int fp = state.demand != nullptr ? state.demand->farmPressure : 0;

    // ---- 固定头部 32 行 ----
    addLine(lines, "TANK KINGDOM | 王国观测台", header);                                                    // 1
    {
        std::string line = "Tick " + std::to_string(static_cast<unsigned long long>(state.tick));
        line += " | 倍速 " + formatSpeed(state.speedMultiplier) + "x";
        line += state.paused ? " | 已暂停" : " | 运行中";
        addLine(lines, line, state.paused ? Color::BrightMagenta : Color::BrightGreen);                     // 2
    }
    addLine(lines, "种子 " + std::to_string(state.seed) + " | 指纹 " +
                       (state.fingerprint.empty() ? std::string("-") : state.fingerprint),
            Color::BrightWhite);                                                                           // 3
    sep();                                                                                                  // 4
    addLine(lines, "[王国库存] 木/肉/铁/麦/农场", section);                                                   // 5
    addLine(lines, "木材 库存 " + toText(state.wood) + " | 目标 " + toText(state.targetWood) + " | 缺口 " +
                       toText(state.woodDeficit),
            Color::BrightWhite);                                                                           // 6
    addLine(lines, "木压力 [" + formatBar(std::clamp(wp, 0, 100), 100, 10, '#', '-') + "] " + toText(wp) +
                       " (手" + toText(state.manualWoodPressure) + "+自" +
                       toText(state.autoWoodPressure) + ")",
            pressureColor(wp));                                                                            // 7
    addLine(lines, "肉类 库存 " + toText(state.meat) + " | 目标 " + toText(state.targetMeat) + " | 缺口 " +
                       toText(state.meatDeficit) + " | 小麦 " + toText(state.wheat),
            Color::BrightWhite);                                                                           // 8
    addLine(lines, "肉压力 [" + formatBar(std::clamp(mp, 0, 100), 100, 10, '#', '-') + "] " + toText(mp) +
                       " (手" + toText(state.manualMeatPressure) + "+饿" +
                       toText(state.hungerMeatPressure) + ")",
            pressureColor(mp));                                                                            // 9
    addLine(lines, "铁矿 库存 " + toText(state.iron) + " | 目标 " + toText(state.targetIron) + " | 缺口 " +
                       toText(state.ironDeficit),
            Color::BrightWhite);                                                                           // 10
    addLine(lines, "铁压力 [" + formatBar(std::clamp(ip, 0, 100), 100, 10, '#', '-') + "] " + toText(ip) +
                       " | 建造压力 " + toText(bp) + " | 农耕压力 " + toText(fp),
            pressureColor(std::max({ip, bp, fp})));                                                        // 11
    if (state.base != nullptr) {
        addLine(lines, "据点 中心(" + toText(state.base->center.x) + "," + toText(state.base->center.y) +
                           ") " + toText(state.base->width) + "x" + toText(state.base->height) + " Lv" +
                           toText(state.base->level) + " | 农场 规" +
                           toText(state.buildings != nullptr ? state.buildings->plannedCount(BuildingType::Farm) : 0) +
                           " 施" +
                           toText(state.buildings != nullptr ? state.buildings->underConstructionCount(BuildingType::Farm) : 0) +
                           " 完" +
                           toText(state.buildings != nullptr ? state.buildings->completedCount(BuildingType::Farm) : 0),
                Color::BrightWhite);                                                                       // 12
    } else {
        addLine(lines, "据点 - | 农场 规0 施0 完0", Color::BrightBlack);                                       // 12
    }
    sep();                                                                                                  // 13
    addLine(lines, "[世界生态] 自然数/自然上限 | 铁矿脉", Color::BrightGreen);                                // 14
    addLine(lines, padRight(speciesCell(state, 0), 25) + " | " + speciesCell(state, 1), Color::Green);       // 15
    addLine(lines, padRight(speciesCell(state, 2), 25) + " | " + speciesCell(state, 3), Color::Green);       // 16
    if (state.map != nullptr) {
        addLine(lines, "铁矿脉 " + toText(state.map->oreTileCount()) + " 格 | 总储量 " +
                           toText(state.map->totalOreReserve()) + " | 每次 " +
                           toText(state.map->oreYieldPerMine()) + " 铁矿",
                Color::BrightMagenta);                                                                     // 17
    } else {
        addLine(lines, "铁矿脉 - 格 | 总储量 -", Color::BrightBlack);                                      // 17
    }
    sep();                                                                                                  // 18
    addLine(lines, "[第一层 王国 -> 群体]", section);                                                       // 19
    addLine(lines, "木材: 压力 " + toText(wp) + " (手" + toText(state.manualWoodPressure) + "+自" +
                       toText(state.autoWoodPressure) + ") | 缺口 " + toText(state.woodDeficit) + "/" +
                       toText(state.woodBatchSize),
            Color::BrightYellow);                                                                          // 20
    addLine(lines, "肉类: 压力 " + toText(mp) + " (手" + toText(state.manualMeatPressure) + "+饿" +
                       toText(state.hungerMeatPressure) + ") | 缺口 " + toText(state.meatDeficit) + "/" +
                       toText(state.meatBatchSize),
            Color::BrightYellow);                                                                          // 21
    addLine(lines, "铁矿: 压力 " + toText(ip) + " | 缺口 " + toText(state.ironDeficit) + "/" +
                       toText(state.ironBatchSize),
            Color::BrightYellow);                                                                          // 22
    addLine(lines, "建造: 压力 " + toText(bp) + " | 农耕: 压力 " + toText(fp) + " | 麦库存 " +
                       toText(state.wheat),
            Color::BrightYellow);                                                                          // 23
    sep();                                                                                                  // 24
    addLine(lines, "[第二层 群体 -> 个体]", section);                                                       // 25
    addLine(lines, compactOrderLine("木", state.order), Color::BrightCyan);                                  // 26
    addLine(lines, compactOrderLine("肉", state.meatOrder), Color::BrightCyan);                              // 27
    addLine(lines, compactOrderLine("铁", state.ironOrder), Color::BrightCyan);                              // 28
    addLine(lines, compactOrderLine("建", state.buildOrder), Color::BrightCyan);                             // 29
    addLine(lines, compactOrderLine("农", state.farmOrder), Color::BrightCyan);                              // 30
    sep();                                                                                                  // 31
    addLine(lines, "[第三层 个体层] " + toText(static_cast<int>(state.residentCount)) + " 名王国实体",
            section);                                                                                      // 32

    // ---- 动态区 8 行：居民单行摘要（<=6 行）+ 农场/小麦状态 ----
    std::vector<PanelLine> dynamic;
    if (state.residents != nullptr && state.residentCount > 0) {
        const std::size_t maxRows = 6;
        const std::size_t shown = state.residentCount <= maxRows ? state.residentCount : maxRows - 1;
        for (std::size_t i = 0; i < shown; ++i) {
            const Resident& r = state.residents[i];
            dynamic.push_back(PanelLine{compactResidentLine(r, i), residentConditionColor(r)});
        }
        if (state.residentCount > maxRows) {
            dynamic.push_back(PanelLine{"... 另" + toText(static_cast<int>(state.residentCount - shown)) +
                                              "名见摘要(安全截断)",
                                         Color::BrightBlack});
        }
    }
    std::vector<PanelLine> farmLines;
    {
        int planned = 0, building = 0, done = 0;
        if (state.buildings != nullptr) {
            planned = state.buildings->plannedCount(BuildingType::Farm);
            building = state.buildings->underConstructionCount(BuildingType::Farm);
            done = state.buildings->completedCount(BuildingType::Farm);
        }
        const int needWood = state.buildings != nullptr ? state.buildings->plannedWoodRequired(bcfg) : 0;
        farmLines.push_back(PanelLine{"[农场] 规" + toText(planned) + " 施" + toText(building) + " 完" +
                                           toText(done) + " 需木" + toText(needWood) + " | 麦 存" +
                                           toText(state.wheat) + " 交" + toText(state.wheatDeliveredTotal) +
                                           " 吃" + toText(state.wheatEatenTotal),
                                     Color::BrightGreen});
        if (state.buildings != nullptr) {
            for (const Building& b : state.buildings->all()) {
                if (b.type != BuildingType::Farm) continue;
                const Color c = b.status == BuildingStatus::Completed ? Color::BrightGreen
                                : b.status == BuildingStatus::UnderConstruction ? Color::BrightYellow
                                                                              : Color::BrightBlack;
                farmLines.push_back(PanelLine{compactFarmLine(b), c});
            }
        }
    }
    // 先保农场汇总（至少 1 行），再把剩余动态行给农场明细；居民已占的行数优先保证居民可见。
    {
        const std::size_t used = dynamic.size();
        const std::size_t room = used < 8 ? 8 - used : 0;
        for (std::size_t i = 0; i < farmLines.size() && i < room; ++i) dynamic.push_back(farmLines[i]);
        while (dynamic.size() < 8) dynamic.push_back(PanelLine{std::string(), Color::Default});
        if (dynamic.size() > 8) dynamic.resize(8);
        for (const PanelLine& p : dynamic) lines.push_back(p);
    }

    // ---- 固定底部 10 行（右栏第 41..50 行）----
    sep();                                                                                                  // 41
    if (state.autonomousEconomy) {
        // Round 3：开启自主经济时，用底部 5 行展示 R_kingdom、边界可达 R_tank/R_map 与最新决策；
        // 右侧面板仍严格 50 行 x 54 列内宽（全部宽度由 terminal::displayWidth 统一裁剪）。
        char rewardBuf[32];
        std::snprintf(rewardBuf, sizeof(rewardBuf), "%.3f", state.kingdomReward);
        addLine(lines, std::string("[自主经济] R_kingdom=") + rewardBuf + " | 增口" +
                           toText(state.populationGrowthCountdown) + "t | 冷却" +
                           toText(state.economyCooldown),
                Color::BrightMagenta);                                                                  // 42
        addLine(lines, "边界可达 R_tank/R_map=" + toText(state.boundaryTankRadius) + "/" +
                           toText(state.boundaryMapRadius) + " | 边界饱食" +
                           toText(state.boundarySatietyRequired),
                Color::BrightYellow);                                                                   // 43
        if (state.hasEconomyDecision) {
            addLine(lines, std::string("最新决策: ") + kingdomActionName(state.economyAction),
                    Color::BrightCyan);                                                                 // 44
            std::string topLine = "Top3";
            for (const KingdomCandidate& c : state.economyTop) {
                topLine += " ";
                topLine += economyActionShort(c.action);
                topLine += formatScore(c.total());
            }
            if (state.economyTop.empty()) topLine += " [尚无候选]";
            addLine(lines, topLine, Color::BrightWhite);                                                // 45
            addLine(lines, std::string("理由: ") +
                               (state.economyReason.empty() ? std::string("-") : state.economyReason),
                    Color::BrightBlack);                                                                // 46
        } else {
            addLine(lines, "最新决策: [尚无自主决策]", Color::BrightBlack);                            // 44
            addLine(lines, "Top3 [尚无候选]", Color::BrightBlack);                                     // 45
            addLine(lines, "理由: -", Color::BrightBlack);                                             // 46
        }
    } else if (state.residents != nullptr && state.residentCount > 0 &&
        state.residents[0].lastDecision().has_value()) {
        const Resident& observed = state.residents[0];
        const DecisionRecord& rec = *observed.lastDecision();
        const Candidate* chosen = nullptr;
        for (const Candidate& c : observed.lastCandidates()) {
            if (c.state == rec.to) { chosen = &c; break; }
        }
        if (chosen == nullptr && !rec.top.empty()) chosen = &rec.top.front();
        const double total = chosen != nullptr ? chosen->total() : 0.0;
        addLine(lines, std::string("主观测 #1: ") + residentStateName(rec.to) + " " + formatScore(total) +
                           (rec.switched ? " [换]" : " [保持]"),
                Color::BrightYellow);                                                                      // 42
        addLine(lines, std::string("理由: ") + (rec.reason != nullptr ? rec.reason : ""),
                Color::BrightBlack);                                                                       // 43
        if (chosen != nullptr) {
            const ScoreTerms& t = chosen->terms;
            addLine(lines, "四项 自身 " + formatScore(t.self) + " | 群体 " + formatScore(t.group) +
                               " | 环境 " + formatScore(t.env),
                    Color::BrightWhite);                                                               // 44
            addLine(lines, "     代价 " + formatScore(t.cost) + " | 总分 " + formatScore(t.total()),
                    Color::BrightWhite);                                                               // 45
        } else {
            addLine(lines, "四项 自身 - | 群体 - | 环境 - | 代价 -", Color::BrightBlack);                   // 44
            addLine(lines, "     代价 - | 总分 -", Color::BrightBlack);                                    // 45
        }
        std::string topLine = "Top3";
        for (std::size_t k = 0; k < rec.top.size() && k < 3; ++k) {
            const Candidate& c = rec.top[k];
            topLine += " #" + toText(static_cast<int>(k + 1)) + " " + residentStateName(c.state) + " " +
                       formatScore(c.total());
            if (c.state == rec.to) topLine += "[采纳]";
            if (!c.feasible) topLine += "[不可行]";
        }
        if (rec.top.empty()) topLine += " [尚无候选]";
        addLine(lines, topLine, Color::BrightWhite);                                                       // 46
    } else {
        addLine(lines, "主观测 #1: [还没开始决策]", Color::BrightBlack);                                  // 42
        addLine(lines, "理由: -", Color::BrightBlack);                                                   // 43
        addLine(lines, "四项 自身 - | 群体 - | 环境 - | 代价 -", Color::BrightBlack);                       // 44
        addLine(lines, "     代价 - | 总分 - | Top3 [尚无候选]", Color::BrightBlack);                       // 45
        addLine(lines, "Top3 [尚无候选]", Color::BrightBlack);                                            // 46
    }
    addWrappedSection(lines, "[事件消息] ",
                      state.message.empty() ? std::string("...") : state.message,
                      Color::BrightWhite);                                                                 // 47-48
    addWrappedSection(
        lines, "[按键提示] ",
        state.hint.empty()
            ? std::string("1木材 2肉类 3铁矿 | 0/S停工 | [ ] 变速0.5x | SPACE 暂停 | R 重开 | Q 退出")
            : state.hint,
        Color::BrightBlack);                                                                               // 49-50
    return lines;
}

std::vector<PanelLine> buildRightContent(const RenderState& state) {
    // Round 2：居民 >4 或存在建筑/小麦时切紧凑摘要右栏；旧四职业无农业场景保持下方旧版 50 行布局。
    // （旧版仅在肉类库存行尾追加 “ | 小麦 0”、据点行尾追加 “ | 农场 0”，所有旧子串断言不变。）
    const bool hasAgriculture =
        state.buildings != nullptr &&
        (!state.buildings->all().empty() || state.wheat != 0 || state.wheatDeliveredTotal != 0 ||
         state.wheatEatenTotal != 0);
    if (state.residentCount > 4 || hasAgriculture || state.autonomousEconomy) return buildCompactContent(state);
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
        addLine(lines, line, state.paused ? Color::BrightMagenta : Color::BrightGreen);
    }
    addLine(lines, "种子 " + std::to_string(state.seed) + " | 指纹 " +
                       (state.fingerprint.empty() ? std::string("-") : state.fingerprint),
            Color::BrightWhite);
    addLine(lines, separatorText(), sepColor);

    // 5-12 三资源库存/目标/缺口/压力条 + 10x10 据点
    addLine(lines, "[王国库存] 木/肉/铁", section);
    addResourceLines(lines, "木材", "木", state.wood, state.targetWood, state.woodDeficit,
                     state.demand != nullptr ? state.demand->woodPressure : 0);
    addResourceLines(lines, "肉类", "肉", state.meat, state.targetMeat, state.meatDeficit,
                     state.demand != nullptr ? state.demand->meatPressure : 0,
                     " | 小麦 " + toText(state.wheat));
    addResourceLines(lines, "铁矿", "铁", state.iron, state.targetIron, state.ironDeficit,
                     state.demand != nullptr ? state.demand->ironPressure : 0);
    if (state.base != nullptr) {
        addLine(lines, "据点 中心(" + toText(state.base->center.x) + "," +
                           toText(state.base->center.y) + ") | 范围 " + toText(state.base->width) +
                           "x" + toText(state.base->height) + " | 等级 " +
                           toText(state.base->level) + " | 农场 0",
                Color::BrightWhite);
    } else {
        addLine(lines, "据点 - | 范围 - | 等级 - | 农场 0", Color::BrightBlack);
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
            const RoleStaticInfo& info = roleInfo(r.role());
            const CarryResource shownType =
                r.carryingType() != CarryResource::None ? r.carryingType() : info.primaryCargo;
            std::string status = "#" + toText(static_cast<int>(i + 1)) + " " +
                                 info.labelZh + " " + *residentStateGlyph(r.state()) + " " +
                                 residentStateName(r.state()) + " (" + toText(r.position().x) + "," +
                                 toText(r.position().y) + ") 背负 " +
                                 carryLabel(shownType) + toText(r.carryingAmount()) + "/" +
                                 toText(r.carryCapacity()) + " ";
            status += inside ? "[据点内-已同步]" : "[野外-沿用旧令]";
            const Color conditionColor = residentConditionColor(r);
            addLine(lines, status, conditionColor);
            const GroupOrder& held = r.heldOrder();
            // v4 三态：第二行在 手持...beta=... 之后追加 饱<sat> 血<hp>；
            // Starving 附 [饥饿]、Weakened 附 [虚弱]，并用对应生理色；Healthy 保持 BrightWhite。
            // 最长任务名 Standby [待命]/Harvest [伐木] 下整行恰好 54 列（verify 断言 <=54）。
            std::string heldLine = "    手持 " + std::string(groupTaskName(held.task)) +
                                   " beta=" + formatScore(held.weight) + " 饱" +
                                   toText(r.satiety()) + " 血" + toText(r.hp());
            Color heldColor = Color::BrightWhite;
            if (r.isStarving()) {
                heldLine += " [饥饿]";
                heldColor = Color::BrightRed;
            } else if (r.isWeakened()) {
                heldLine += " [虚弱]";
                heldColor = Color::BrightYellow;
            }
            addLine(lines, heldLine, heldColor);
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
        addLine(lines, std::string("主观测 #1: ") + residentStateName(rec.to) + " " +
                           formatScore(total) + (rec.switched ? " [换]" : " [保持]"),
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
                               residentStateName(c.state) + " " + formatScore(c.total());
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
    addWrappedSection(lines, "[事件消息] ",
                      state.message.empty() ? std::string("...") : state.message,
                      Color::BrightWhite);
    addWrappedSection(
        lines, "[按键提示] ",
        state.hint.empty()
            ? std::string("1木材 2肉类 3铁矿 | 0/S停工 | [ ] 变速0.5x | SPACE 暂停 | R 重开 | Q 退出")
            : state.hint,
        Color::BrightBlack);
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
