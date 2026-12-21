// ============================================================================
// renderer.cpp —— 左侧严格全图 + 右侧统一观测台（50 行 x 内宽 54，纯只读）
// ----------------------------------------------------------------------------
// 右栏只有一套布局：王国层三压力来源 / 群体层命令与据点上报 / 王国规划与决策分数。
// 左栏地图绘制、单格优先级、总尺寸与小终端降级规则保持不变；所有排版宽度统一走
// tk::terminal::displayWidth()，不使用 Unicode 歧义宽度字符（对齐区只用 ASCII 符号）。
// v6 Round 5：右栏第 17 行生态行末追加 怪M（存活怪物数）；第 28 行死亡行区分 饿/无房/战；
// 存在战损（累计阵亡/毁建/杀怪或防御压力）时在受损造物行后插入 战损 行，留白相应减少，总高恒 50 行。
// ============================================================================
#include "renderer.h"

#include <algorithm>
#include <cstdio>
#include <string_view>
#include <utility>
#include <vector>

#include "building.h"
#include "kingdom_base.h"
#include "map.h"
#include "monster.h"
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
    int filled = (value * cells) / maxValue;  // 与样稿一致：按 10% 档向下取整（33 -> 3 格）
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
// 单格绘制优先级：怪物 > 居民 > 建筑/农场 > 资源 > 据点标记 > 地形。每格恰好 2 列。
// v6 Round 4：存活怪物以 BrightRed 'M' 渲染（非歧义 ASCII 单列 + 空格补足 2 列）。
// ---------------------------------------------------------------------------
void appendCell(FrameBuilder& fb, const RenderState& state, const Vec2& p) {
    const GameMap& map = *state.map;

    if (!map.inBounds(p)) {
        fb.color(Color::Default);
        fb.put("  ");
        return;
    }

    // v6 Round 4：怪物层最高优先（敌对目标始终可见）。'M' 为 1 列 ASCII，putCell 自动补空格到 2 列。
    if (state.monsters != nullptr) {
        for (const Monster& m : state.monsters->all()) {
            if (m.position == p) {
                fb.color(Color::BrightRed);
                fb.putCell('M');
                return;
            }
        }
    }

    if (state.residents != nullptr) {
        for (std::size_t i = 0; i < state.residentCount; ++i) {
            const Resident& r = state.residents[i];
            if (r.position() == p) {
                // v6 Round 6：士兵使用独立单列 ASCII 字形 'D'（避开怪物 'M'、羊 'S'、树 'T'、
                // 牛 'C'、居民状态 o/@/R/z）。健康亮青；Starving/Weakened 沿用警示色。
                if (r.role() == ResidentRole::Soldier) {
                    if (r.isStarving()) {
                        fb.color(Color::BrightRed);
                    } else if (r.isWeakened()) {
                        fb.color(Color::BrightYellow);
                    } else {
                        fb.color(Color::BrightCyan);
                    }
                    fb.putCell('D');
                    return;
                }
                // v4 三态：Starving 亮红警示、Weakened 亮黄警示，Healthy 用状态色；仍保留状态字形。
                fb.color(residentConditionColor(r));
                fb.putCell(*residentStateGlyph(r.state()));
                return;
            }
        }
    }

    // 建筑层（据点外 3x3 农场 / 2x3 树场 / 据点内 1x1 住房）在居民之下、资源之上。单格仍恰好 2 列。
    //   Farm : Planned 'P' / UnderConstruction 'h' / Completed Empty '_' Growing 'g' Mature 'W'
    //   TreeFarm: Planned 'p' / UnderConstruction 'h' / Completed Empty '.' Growing 't' Mature 'Y'
    //             （字形全部避开自然树 'T'；空地黄、生长绿、成熟亮黄，施工亮黄、计划暗色）
    //   House: Planned '+' / UnderConstruction 'h' / Completed 'H'
    if (state.buildings != nullptr) {
        for (const Building& b : state.buildings->all()) {
            if (!b.contains(p)) continue;
            const BuildingInfo& info = buildingInfo(b.type);
            if (b.status == BuildingStatus::Planned) {
                fb.color(b.type == BuildingType::House ? Color::Cyan : Color::BrightBlack);
                fb.putCell(info.glyphPlanned);
                return;
            }
            if (b.status == BuildingStatus::UnderConstruction) {
                fb.color(Color::BrightYellow);
                fb.putCell(info.glyphConstruction);
                return;
            }
            if (b.type == BuildingType::House) {
                fb.color(Color::BrightGreen);
                fb.putCell(info.glyphEmpty);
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
// 右栏内容：纯文本行 + 颜色。所有文本先按显示宽度裁到 54 列，compose 再补齐边框。
// ---------------------------------------------------------------------------
struct PanelLine {
    std::string text;
    Color color = Color::Default;
};

void addLine(std::vector<PanelLine>& lines, std::string text, Color color) {
    lines.push_back(PanelLine{clipToWidth(text, kRightInner), color});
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

Color pressureColor(int pressure) {
    if (pressure >= 80) return Color::BrightRed;
    if (pressure >= 1) return Color::BrightYellow;
    return Color::BrightGreen;
}

// 10 格压力条 + 总压；压力先夹到 0..100 再决定颜色，条格数由 formatBar 向下取整。
std::string pressureBarLine(const char* label, int rawPressure) {
    const int pressure = std::clamp(rawPressure, 0, 100);
    return std::string(label) + " [" + formatBar(pressure, 100, 10, '#', '-') + "] " +
           toText(pressure);
}

// 把 wraps 后的两行事件消息 / 按键提示收进固定两行；空文本也保留整行排版。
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

// 五条群体命令：完整 task 名 + beta（%.3f）；指针缺失时按待命 1.000 占位。
std::string groupOrderLine(const char* label, const GroupOrder* order) {
    const GroupTask task = order != nullptr ? order->task : GroupTask::Standby;
    const double weight = order != nullptr ? order->weight : 1.0;
    return std::string(label) + " " + groupTaskName(task) + " beta=" + formatScore(weight);
}

const char* speciesShortName(ResourceType type) {
    switch (type) {
        case ResourceType::Tree: return "树";
        case ResourceType::Cow: return "牛";
        case ResourceType::Sheep: return "羊";
        case ResourceType::Chicken: return "鸡";
    }
    return "?";
}

// 第 17 行：四物种自然数/自然上限 + 存活怪物数压成一行。
// v6 Round 5：保留既有四物种文本，行尾追加 " 怪M"（M = state.monsters->size()，指针缺失记 0）。
std::string ecologyLine(const RenderState& state) {
    static constexpr ResourceType kOrder[kResourceTypeCount] = {
        ResourceType::Tree, ResourceType::Cow, ResourceType::Sheep, ResourceType::Chicken};
    const int monsterCount = state.monsters != nullptr ? static_cast<int>(state.monsters->size()) : 0;
    const std::string monsterPart = " 怪" + toText(monsterCount);
    std::string line = "[生态]";
    std::string compact = "[生态]";
    for (int i = 0; i < kResourceTypeCount; ++i) {
        const ResourceType type = kOrder[i];
        const int natural = state.resources != nullptr ? state.resources->countNatural(type) : 0;
        const int cap = state.resourceConfig != nullptr ? state.resourceConfig->of(i).naturalCap : 0;
        line += ' ';
        line += speciesShortName(type);
        line += toText(natural);
        line += '/';
        line += toText(cap);
        compact += speciesShortName(type);
        compact += toText(natural);
        compact += ' ';
    }
    line += monsterPart;
    if (terminal::displayWidth(line) <= kRightInner) return line;
    // 内宽 54 兜底：极端配置/大数值下改成不带上限与空格的紧凑串，怪物数仍保留在行尾。
    compact += "怪" + toText(monsterCount);
    return compact;
}

// 第 18 行：矿脉格数 / 剩余储量与当前格容量 / 每趟产量。
std::string oreLine(const RenderState& state) {
    if (state.map == nullptr) return "铁矿脉 -";
    const int tiles = state.map->oreTileCount();
    const long long cap = static_cast<long long>(std::max(0, tiles)) *
                          std::max(0, state.oreReservePerTile);
    return "铁矿脉 " + toText(tiles) + "格 储" + toText(state.map->totalOreReserve()) + "/" +
           std::to_string(cap) + " 每次" + toText(state.map->oreYieldPerMine());
}

std::string baseLine(const RenderState& state) {
    if (state.base == nullptr) return "据点 - | 住房容量" + toText(state.housingCapacity);
    return "据点 中心(" + toText(state.base->center.x) + "," + toText(state.base->center.y) + ") " +
           toText(state.base->width) + "x" + toText(state.base->height) + " Lv" +
           toText(state.base->level) + " | 住房容量" + toText(state.housingCapacity);
}

std::string avgSatietyText(const GroupSummary& summary) {
    if (summary.headcount <= 0) return "--";  // 空群体不假报 100%
    return toText(summary.avgSatietyPct) + "%";
}

std::string groupHeadcountPart(const char* label, const GroupSummary& summary, bool known) {
    if (!known) return std::string(label) + "-- 均饱--";
    return std::string(label) + toText(summary.headcount) + "人 均饱" + avgSatietyText(summary);
}

// 第 28 行：士兵摘要 + 累计死亡按死因拆分（v6 Round 5）：
// 死亡N (饿X 无房Y 战Z)，N = 饿 + 无房 + 战（累计口径，取 state.total*Deaths）。
// 满宽基线为 11 空格缩进 + 士兵摘要 + " | 死亡..."（共 49 列）；多位数撑宽时逐级去缩进/空格/
// 均饱摘要，但 饿/无房/战 三项拆分与右括号永远保留，绝不靠 addLine 把收尾的 战Z) 裁掉。
std::string soldierDeathLine(const RenderState& state, const GroupSummary& soldiers, bool hasSummaries) {
    const std::string head = groupHeadcountPart("士兵", soldiers, hasSummaries);
    const long long totalDeaths = static_cast<long long>(state.totalStarveDeaths) +
                                  static_cast<long long>(state.totalHomelessDeaths) +
                                  static_cast<long long>(state.totalCombatDeaths);
    const std::string totalText = std::to_string(totalDeaths);
    const std::string starve = "饿" + toText(state.totalStarveDeaths);
    const std::string homeless = "无房" + toText(state.totalHomelessDeaths);
    const std::string combat = "战" + toText(state.totalCombatDeaths);
    const std::string breakdown = "(" + starve + " " + homeless + " " + combat + ")";
    const std::string compactHead =
        "士兵" + (hasSummaries ? toText(soldiers.headcount) : std::string("--"));
    const std::vector<std::string> variants = {
        repeat(' ', 11) + head + " | 死亡" + totalText + " " + breakdown,
        head + " | 死亡" + totalText + " " + breakdown,
        head + " | 死亡" + totalText + breakdown,
        head + "|死亡" + totalText + breakdown,
        compactHead + "人|死亡" + totalText + " " + breakdown,
        compactHead + "人|死亡" + totalText + breakdown,
        "死亡" + totalText + breakdown,
        "死亡" + totalText + "(" + starve + homeless + combat + ")",
    };
    // v6 Round 6：仅当士兵人数 > 0 时在行尾追加 战X 补Y（O(1) 士兵摘要计数）。
    // 零士兵基线逐字不变（不出现战/补标记）；超宽时先尝试紧凑连接，仍放不下退回合法原行。
    const bool showTag = hasSummaries && soldiers.headcount > 0;
    const std::string tag = showTag
                                ? "战" + toText(std::max(0, state.groupSummaries.soldiers.combatCount)) +
                                      " 补" +
                                      toText(std::max(0, state.groupSummaries.soldiers.resupplyCount))
                                : std::string();
    for (const std::string& line : variants) {
        if (showTag) {
            const std::string spaced = line + " | " + tag;
            if (terminal::displayWidth(spaced) <= kRightInner) return spaced;
            const std::string tight = line + " " + tag;
            if (terminal::displayWidth(tight) <= kRightInner) return tight;
        } else if (terminal::displayWidth(line) <= kRightInner) {
            return line;
        }
    }
    if (showTag) {
        for (const std::string& line : variants) {
            if (terminal::displayWidth(line) <= kRightInner) return line;
        }
    }
    return variants.back();  // 仅 int 级极端值兜底：去掉组内空格后仍保留 饿/无房/战 与右括号
}

std::string rolesLine(const RenderState& state) {
    if (!state.hasGroupSummaries) return "工种 伐木工-- 猎人-- 矿工-- 工匠-- 农民--";
    const auto& counts = state.groupSummaries.workers.roleCounts;
    return "工种 伐木工" + toText(counts[0]) + " 猎人" + toText(counts[1]) + " 矿工" +
           toText(counts[2]) + " 工匠" + toText(counts[3]) + " 农民" + toText(counts[4]);
}

struct AlertCounts {
    int hungry = 0;
    int weakened = 0;
    int starving = 0;
    int homeless = 0;
    int dying = 0;
};

AlertCounts sumAlerts(const ThreeGroupSummaries& summaries) {
    AlertCounts out;
    const GroupSummary* groups[3] = {&summaries.civilians.base, &summaries.workers.base,
                                      &summaries.soldiers.base};
    for (const GroupSummary* g : groups) {
        out.hungry += g->hungryCount;
        out.weakened += g->weakenedCount;
        out.starving += g->starvingCount;
        out.homeless += g->homelessCount;
        out.dying += g->dyingCount;
    }
    return out;
}

std::string alertLine(const AlertCounts& alerts) {
    return "警讯 饥饿上报" + toText(alerts.hungry) + " 虚弱" + toText(alerts.weakened) +
           " 饥饿态" + toText(alerts.starving) + " 无房" + toText(alerts.homeless) + " 危重" +
           toText(alerts.dying);
}

Color alertColor(const AlertCounts& alerts) {
    if (alerts.starving > 0 || alerts.homeless > 0 || alerts.dying > 0) return Color::BrightRed;
    if (alerts.hungry > 0 || alerts.weakened > 0) return Color::BrightYellow;
    return Color::BrightBlack;  // 全 0 时暗色，不制造警报感
}

struct ActionLabel {
    const char* zh;
    const char* en;
};

ActionLabel economyActionLabel(KingdomActionKind action) {
    switch (action) {
        case KingdomActionKind::Hold: return {"维持现状", "Hold"};
        case KingdomActionKind::PlanFarm: return {"规划农场", "PlanFarm"};
        case KingdomActionKind::PlanHouse: return {"规划住房", "PlanHouse"};
        case KingdomActionKind::AssignWoodcutter: return {"配装伐木工", "AssignWoodcutter"};
        case KingdomActionKind::AssignMiner: return {"配装矿工", "AssignMiner"};
        case KingdomActionKind::AssignBuilder: return {"配装工匠", "AssignBuilder"};
        case KingdomActionKind::AssignFarmer: return {"配装农民", "AssignFarmer"};
        case KingdomActionKind::AssignSoldier: return {"配装士兵", "AssignSoldier"};
        case KingdomActionKind::DismissToCivilian: return {"撤回居民", "DismissToCivilian"};
    }
    return {"未知动作", "?"};
}

// 候选分第二行若遇到最长动作名 + 双 [不可行] 等极端组合，才退到四字简称。
const char* compactActionZh(KingdomActionKind action) {
    if (action == KingdomActionKind::AssignWoodcutter) return "转伐木工";
    return economyActionLabel(action).zh;
}

// 待建农场/树场意向摘要：分别显示各自数量与总需求（农场=每座 farmWoodCost 木 + farmIronCost 铁，
// 树场=每座 treeFarmWoodCost 木；负数配置按 0，合计用 long long）。无树场意向时逐字保持旧串；
// 仅有树场时给出“树场意向N(需木X)”；两者都有时优先完整，超宽再压成紧凑串，宽度由
// constructionAndPendingLine 按 terminal::displayWidth() 与 kRightInner=54 校验。
std::string pendingFarmText(const RenderState& state) {
    const BuildingConfig fallback{};
    const BuildingConfig& bcfg = state.buildingConfig != nullptr ? *state.buildingConfig : fallback;
    const int farmPlans = std::max(0, state.pendingFarmPlans);
    const int treePlans = std::max(0, state.pendingTreeFarmPlans);
    if (farmPlans <= 0 && treePlans <= 0) return "待建 无";

    const int perFarmWood = std::max(0, bcfg.farmWoodCost);
    const int perFarmIron = std::max(0, bcfg.farmIronCost);
    const int perTreeWood = std::max(0, bcfg.treeFarmWoodCost);
    const long long farmWood = static_cast<long long>(farmPlans) * perFarmWood;
    const long long farmIron = static_cast<long long>(farmPlans) * perFarmIron;
    const long long treeWood = static_cast<long long>(treePlans) * perTreeWood;
    const std::string tree = "树场意向" + toText(treePlans) + "(需木" + std::to_string(treeWood) + ")";
    if (farmPlans <= 0) return "待建 " + tree;
    const std::string farm = "农场意向" + toText(farmPlans) + "(需木" + std::to_string(farmWood) +
                             " 需铁" + std::to_string(farmIron) + ")";
    if (treePlans <= 0) return "待建 " + farm;
    const std::string full = "待建 " + farm + " + " + tree;
    if (terminal::displayWidth(full) <= kRightInner) return full;
    // 极端/混合长途：压缩措辞但保留两类数量与树场需木。
    return "待建 农意向" + toText(farmPlans) + "(木" + std::to_string(farmWood) + " 铁" +
           std::to_string(farmIron) + ")+树意向" + toText(treePlans) + "(木" +
           std::to_string(treeWood) + ")";
}

// 树场状态行（仅当存在树场实体或待建树场意向时插入，避免影响无树场基线）：
// 显示规/施/完数量与该类待建意向数、总需木。
std::string treeFarmStatusLine(const RenderState& state) {
    const BuildingField* buildings = state.buildings;
    const int planned = buildings != nullptr ? buildings->plannedCount(BuildingType::TreeFarm) : 0;
    const int building =
        buildings != nullptr ? buildings->underConstructionCount(BuildingType::TreeFarm) : 0;
    const int completed = buildings != nullptr ? buildings->completedCount(BuildingType::TreeFarm) : 0;
    const BuildingConfig fallback{};
    const BuildingConfig& bcfg = state.buildingConfig != nullptr ? *state.buildingConfig : fallback;
    const int pending = std::max(0, state.pendingTreeFarmPlans);
    const long long needWood = static_cast<long long>(pending) * std::max(0, bcfg.treeFarmWoodCost);
    return "树场 规" + toText(planned) + " 施" + toText(building) + " 完" + toText(completed) +
           " | 待建意向" + toText(pending) + " 需木" + std::to_string(needWood);
}

// v6 Round 3 受损造物状态行（仅当存在受损造物时插入；无受损时不出现，保持既有基线逐字不变）：
// 受损座数、修满所需总木/总铁、最高受损百分比（仅供观测，不参与任何决策/指纹）。
std::string damagedStatusLine(const RenderState& state) {
    const BuildingField* buildings = state.buildings;
    if (buildings == nullptr) return "";
    const BuildingConfig fallback{};
    const BuildingConfig& bcfg = state.buildingConfig != nullptr ? *state.buildingConfig : fallback;
    const int damaged = buildings->damagedBuildingCount();
    const int pct = static_cast<int>(buildings->maxBuildingDamageRatio() * 100.0 + 0.5);
    return "受损造物" + toText(damaged) + " | 待修木" +
           toText(buildings->repairWoodRequired(bcfg)) + " 铁" +
           toText(buildings->repairIronRequired(bcfg)) + " | 最高受损" + toText(pct) + "%";
}

// v6 Round 5 战损行（仅当存在累计战损或防御压力时插入；和平基线完全不出现）：
// 累计阵亡/毁建/杀怪与当前防御压力。满宽基线 30 列；多位数撑宽时逐级去空格/前缀，
// 始终保留四项数值与可辨识标签，绝不把末尾的 防压W 交给 addLine 裁掉。
std::string combatLossLine(const RenderState& state, int defensePressure) {
    const std::string x = toText(state.totalCombatDeaths);
    const std::string y = toText(state.buildingsDestroyedByMonsters);
    const std::string z = toText(state.monstersKilledTotal);
    const std::string w = toText(defensePressure);
    const std::string deaths = "阵亡" + x;
    const std::string destroyed = "毁建" + y;
    const std::string killed = "杀怪" + z;
    const std::string pressure = "防压" + w;
    const std::vector<std::string> variants = {
        "战损 " + deaths + " " + destroyed + " " + killed + " | " + pressure,
        "战损 " + deaths + " " + destroyed + " " + killed + "|" + pressure,
        deaths + " " + destroyed + " " + killed + " " + pressure,
        deaths + "/" + destroyed + "/" + killed + "/" + pressure,
        "亡" + x + " 毁" + y + " 杀" + z + " 防" + w,
    };
    for (const std::string& line : variants) {
        if (terminal::displayWidth(line) <= kRightInner) return line;
    }
    return variants.back();  // 仅 int 级极端值兜底：单字标签 + 空格分隔，四个数值全部保留
}

// 第 35 行：首座 UnderConstruction + 待建农场意向（总需木与总需铁）；多座在途时只列首座。
std::string constructionAndPendingLine(const RenderState& state) {
    std::string fullUnder;
    std::string compactUnder;
    if (state.buildings != nullptr) {
        for (const Building& b : state.buildings->all()) {
            if (b.status != BuildingStatus::UnderConstruction) continue;
            const char* typeLabel = buildingInfo(b.type).labelZh;
            const std::string id = std::to_string(static_cast<unsigned long long>(b.id));
            const int cx = b.origin.x + b.width / 2;
            const int cy = b.origin.y + b.height / 2;
            fullUnder = "在建 " + std::string(typeLabel) + "#" + id + " 进度" +
                        toText(b.buildProgress) + "/" + toText(b.buildNeeded) + " (" +
                        toText(cx) + "," + toText(cy) + ")";
            compactUnder = "在建 " + std::string(typeLabel) + "#" + id + " " +
                           toText(b.buildProgress) + "/" + toText(b.buildNeeded) + "(" +
                           toText(cx) + "," + toText(cy) + ")";
            break;
        }
    }
    const std::string pending = pendingFarmText(state);
    const bool noBuildings =
        state.buildings == nullptr || state.buildings->all().empty();
    const std::string under = fullUnder.empty() ? std::string("在建 无") : fullUnder;
    std::string line = under + " | " + pending;
    if (fullUnder.empty() && noBuildings && state.pendingFarmPlans <= 0 &&
        state.pendingTreeFarmPlans <= 0) {
        line += " | 开局耕地为0";  // 样稿开局提示：意向不是农场实体，规/施/完仍为 0
    }
    // 右栏内宽 54：先试完整在建 + 完整待建（需木与需铁都保留）；
    // 超宽时依次退到紧凑在建、再按剩余列数截短在建摘要，优先保留待建意向全文（两路总需求）；
    // 仅当待建摘要自身就超过 54 列（实际对局不可达的超大数值）时，由 addLine 按显示宽度兜底裁剪。
    if (terminal::displayWidth(line) <= kRightInner) return line;
    if (!fullUnder.empty()) {
        const std::string compact = compactUnder + " | " + pending;
        if (terminal::displayWidth(compact) <= kRightInner) return compact;
        // 万一座标/编号把整行撑爆：优先保留待建意向全文（两路总需求），只把在建摘要按剩余列数截短。
        const std::string joiner = " | ";
        const int room = kRightInner - terminal::displayWidth(joiner) - terminal::displayWidth(pending);
        if (room > 0) return clipToWidth(compactUnder, room) + joiner + pending;
    }
    return line;  // addLine 最后再按 54 列裁一次，保证不溢出边框
}

std::string rewardLine(const RenderState& state) {
    if (!state.autonomousEconomy) return "奖励分 R=-- | 决策冷却--";
    return "奖励分 R=" + formatScore(state.kingdomReward) + " (" +
           toText(static_cast<int>(state.residentCount)) + "/" + toText(state.maxPopulationCap) +
           ") | 决策冷却" + toText(state.economyCooldown) + "t";
}

std::string decisionLine(const RenderState& state) {
    const ActionLabel label = economyActionLabel(state.economyAction);
    return std::string("[当前决策] ") + label.zh + " " + label.en + " " +
           formatScore(state.economyChosenScore) + " @Tick" +
           std::to_string(static_cast<unsigned long long>(state.economyDecisionTick));
}

std::string reasonText(const std::string& reason) {
    if (reason.empty()) return "--";
    std::string out = reason;
    for (char& ch : out) {
        if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
    }
    return out;
}

std::string candidateText(const RenderState& state, const KingdomCandidate& candidate, int rank,
                          bool compactMarker, bool shortName) {
    const char* actionZh =
        shortName ? compactActionZh(candidate.action) : economyActionLabel(candidate.action).zh;
    std::string text = "#" + toText(rank) + " " + actionZh + " " + formatScore(candidate.total());
    if (candidate.action == state.economyAction) {
        text += compactMarker ? "[采纳]" : " [采纳]";
    }
    if (!candidate.feasible) {
        text += compactMarker ? "[不可行]" : " [不可行]";
    }
    return text;
}

// 候选分固定占两行：首行 #1，次行 #2 | #3；只有极宽组合才逐级压缩间距/简称。
std::pair<std::string, std::string> candidateLines(const RenderState& state) {
    constexpr int kIndent = 7;
    const std::string emptyFirst = "候选分 --";
    const std::string emptySecond = repeat(' ', kIndent) + "--";
    if (state.economyTop.empty()) return {emptyFirst, emptySecond};

    std::string first = "候选分 " + candidateText(state, state.economyTop[0], 1, false, false);
    if (terminal::displayWidth(first) > kRightInner) {
        first = "候选分 " + candidateText(state, state.economyTop[0], 1, true, false);
    }
    if (terminal::displayWidth(first) > kRightInner) {
        first = "候选分 " + candidateText(state, state.economyTop[0], 1, true, true);
    }
    if (state.economyTop.size() < 2) return {first, emptySecond};

    const auto secondOf = [&](bool compactMarker, bool shortName) {
        return candidateText(state, state.economyTop[1], 2, compactMarker, shortName);
    };
    if (state.economyTop.size() < 3) {
        std::string second = repeat(' ', kIndent) + secondOf(false, false);
        if (terminal::displayWidth(second) > kRightInner) second = secondOf(false, false);
        if (terminal::displayWidth(second) > kRightInner) second = secondOf(true, false);
        if (terminal::displayWidth(second) > kRightInner) second = secondOf(true, true);
        return {first, second};
    }

    const auto thirdOf = [&](bool compactMarker, bool shortName) {
        return candidateText(state, state.economyTop[2], 3, compactMarker, shortName);
    };
    const std::vector<std::string> variants = {
        repeat(' ', kIndent) + secondOf(false, false) + " | " + thirdOf(false, false),
        secondOf(false, false) + " | " + thirdOf(false, false),
        secondOf(true, false) + " | " + thirdOf(true, false),
        secondOf(true, false) + "|" + thirdOf(true, false),
        secondOf(true, true) + "|" + thirdOf(true, true),
    };
    for (const std::string& line : variants) {
        if (terminal::displayWidth(line) <= kRightInner) return {first, line};
    }
    return {first, variants.back()};  // 极端超长浮点由 addLine 按显示宽度兜底裁剪
}

void addHeaderLines(std::vector<PanelLine>& lines, const RenderState& state) {
    addLine(lines, "TANK KINGDOM | 王国观测台", Color::BrightCyan);
    std::string line = "Tick " + std::to_string(static_cast<unsigned long long>(state.tick));
    line += " | 倍速 " + formatSpeed(state.speedMultiplier) + "x";
    line += state.paused ? " | 已暂停" : " | 运行中";
    addLine(lines, line, state.paused ? Color::BrightMagenta : Color::BrightGreen);
    addLine(lines, "种子 " + std::to_string(state.seed) + " | 指纹 " +
                       (state.fingerprint.empty() ? std::string("-") : state.fingerprint),
            Color::BrightWhite);
    addLine(lines, separatorText(), Color::BrightBlack);
}

void addMessageAndHintLines(std::vector<PanelLine>& lines, const RenderState& state) {
    addWrappedSection(lines, "[事件消息] ",
                      state.message.empty() ? std::string("...") : state.message,
                      Color::BrightWhite);
    addWrappedSection(
        lines, "[按键提示] ",
        state.hint.empty()
            ? std::string("1木材 2肉类 3铁矿 | 0/S停工 | [ ] 变速0.5x | SPACE 暂停 | R 重开 | Q 退出")
            : state.hint,
        Color::BrightBlack);
}

// 边框/标题栏只依赖 FrameBuilder 的显示宽度账本，左栏、右栏与小终端降级共用。
void putHorizontalBorder(FrameBuilder& fb, int innerWidth) {
    fb.color(Color::BrightBlack);
    fb.put('+');
    fb.put(repeat('-', innerWidth));
    fb.put('+');
    fb.newline();
}

void putPanelTitle(FrameBuilder& fb, std::string_view title, int totalWidth) {
    const int titleW = terminal::displayWidth(title);
    // "+- " (3) + title + " " (1) + '-'*n + "+" (1) = totalWidth
    fb.color(Color::BrightCyan);
    fb.put("+- ");
    fb.put(title);
    fb.put(' ');
    fb.color(Color::BrightBlack);
    fb.put(repeat('-', std::max(0, totalWidth - 5 - titleW)));
    fb.color(Color::BrightCyan);
    fb.put('+');
    fb.newline();
}

std::vector<PanelLine> buildRightContent(const RenderState& state) {
    constexpr int kRightRows = 50;
    std::vector<PanelLine> lines;
    lines.reserve(kRightRows);
    const Color section = Color::BrightBlue;
    const Color sepColor = Color::BrightBlack;
    const auto sep = [&]() { addLine(lines, separatorText(), sepColor); };

    const int woodPressure = state.directive != nullptr ? state.directive->woodPressure : 0;
    const int foodPressure = state.directive != nullptr ? state.directive->foodPressure : 0;
    const int ironPressure = state.directive != nullptr ? state.directive->ironPressure : 0;
    const int buildPressure = state.directive != nullptr ? state.directive->buildPressure : 0;
    const int farmPressure = state.directive != nullptr ? state.directive->farmPressure : 0;
    const int defensePressure = state.directive != nullptr ? state.directive->defensePressure : 0;
    const PressureSources& src = state.pressureSources;

    // 1-4 标题 / Tick / 倍速 / 暂停 / 种子 / 指纹 / 分隔线
    addHeaderLines(lines, state);
    // 5-15 王国层：一组资源 = 库存目标缺口 -> 压力条 -> 来源拆分；来源直接取快照。
    addLine(lines, "[王国层] 库存 / 三压力来源", section);                                            // 5
    addLine(lines, "木材 库存" + toText(state.wood) + " | 目标" + toText(state.targetWood) +
                       " | 缺口" + toText(state.woodDeficit),
            Color::BrightWhite);                                                                    // 6
    addLine(lines, pressureBarLine("木压力", woodPressure),
            pressureColor(std::clamp(woodPressure, 0, 100)));                                      // 7
    addLine(lines, "  来源 建造" + toText(src.wood.construction) + " + 职业" +
                       toText(src.wood.profession) + " + 手动" + toText(src.wood.manual),
            Color::BrightWhite);                                                                    // 8
    addLine(lines, "食物 肉" + toText(state.meat) + " 麦" + toText(state.wheat) + " | 肉目标" +
                       toText(state.targetMeat) + " 缺口" + toText(state.meatDeficit),
            Color::BrightWhite);                                                                    // 9
    addLine(lines, pressureBarLine("食物压力", foodPressure),
            pressureColor(std::clamp(foodPressure, 0, 100)));                                      // 10
    addLine(lines, "  来源 饥饿" + toText(src.food.hunger) + " + 周转" +
                       toText(src.food.turnover) + " + 手动" + toText(src.food.manual),
            Color::BrightWhite);                                                                    // 11
    addLine(lines, "铁矿 库存" + toText(state.iron) + " | 目标" + toText(state.targetIron) +
                       " | 缺口" + toText(state.ironDeficit),
            Color::BrightWhite);                                                                    // 12
    addLine(lines, pressureBarLine("铁压力", ironPressure),
            pressureColor(std::clamp(ironPressure, 0, 100)));                                      // 13
    addLine(lines, "  来源 建造" + toText(src.iron.construction) + " + 职业" +
                       toText(src.iron.profession) + " + 手动" + toText(src.iron.manual),
            Color::BrightWhite);                                                                    // 14
    addLine(lines, "辅压 建造" + toText(buildPressure) + " | 农耕" + toText(farmPressure) +
                       " | 防御" + toText(defensePressure),
            Color::BrightYellow);                                                                   // 15
    sep();                                                                                          // 16

    // 17-19 生态 / 矿脉 / 据点与住房容量
    addLine(lines, ecologyLine(state), Color::BrightGreen);                                        // 17
    addLine(lines, oreLine(state), Color::BrightGreen);                                             // 18
    addLine(lines, baseLine(state), Color::BrightWhite);                                           // 19
    sep();                                                                                          // 20

    // 21-30 群体层：五条命令、三群体据点口径摘要、工种人数、五项警讯合计
    addLine(lines, "[第二层 群体层] 命令 / 上报(据点口径)", section);                               // 21
    addLine(lines, groupOrderLine("木", state.order), Color::BrightCyan);                           // 22
    addLine(lines, groupOrderLine("食", state.meatOrder), Color::BrightCyan);                       // 23
    addLine(lines, groupOrderLine("铁", state.ironOrder), Color::BrightCyan);                       // 24
    addLine(lines, groupOrderLine("建", state.buildOrder), Color::BrightCyan);                      // 25
    addLine(lines, groupOrderLine("农", state.farmOrder), Color::BrightCyan);                       // 26

    const bool hasSummaries = state.hasGroupSummaries;
    const GroupSummary emptySummary{};
    const GroupSummary& civilians = hasSummaries ? state.groupSummaries.civilians.base : emptySummary;
    const GroupSummary& workers = hasSummaries ? state.groupSummaries.workers.base : emptySummary;
    const GroupSummary& soldiers = hasSummaries ? state.groupSummaries.soldiers.base : emptySummary;
    addLine(lines, "[上行摘要] " + groupHeadcountPart("平民", civilians, hasSummaries) + " | " +
                       groupHeadcountPart("工人", workers, hasSummaries),
            Color::BrightGreen);                                                                   // 27
    // v6 Round 5：死亡行区分死因 死亡N (饿X 无房Y 战Z)；多位数超宽时由 soldierDeathLine 逐级压缩。
    addLine(lines, soldierDeathLine(state, soldiers, hasSummaries), Color::BrightGreen);           // 28
    addLine(lines, rolesLine(state), Color::BrightGreen);                                          // 29
    if (hasSummaries) {
        const AlertCounts alerts = sumAlerts(state.groupSummaries);
        addLine(lines, alertLine(alerts), alertColor(alerts));                                     // 30
    } else {
        addLine(lines, "警讯 饥饿上报-- 虚弱-- 饥饿态-- 无房-- 危重--", Color::BrightBlack);       // 30
    }
    sep();                                                                                          // 31

    // 32-41 王国规划 / 当前决策 / 分数
    const BuildingField* buildings = state.buildings;
    const auto planned = [&](BuildingType type) {
        return buildings != nullptr ? buildings->plannedCount(type) : 0;
    };
    const auto building = [&](BuildingType type) {
        return buildings != nullptr ? buildings->underConstructionCount(type) : 0;
    };
    const auto completed = [&](BuildingType type) {
        return buildings != nullptr ? buildings->completedCount(type) : 0;
    };
    addLine(lines, "[王国规划] 农场 规" + toText(planned(BuildingType::Farm)) + " 施" +
                       toText(building(BuildingType::Farm)) + " 完" +
                       toText(completed(BuildingType::Farm)) + " | 住房 规" +
                       toText(planned(BuildingType::House)) + " 施" +
                       toText(building(BuildingType::House)) + " 完" +
                       toText(completed(BuildingType::House)),
            Color::BrightWhite);                                                                   // 32
    addLine(lines, "人口" + toText(static_cast<int>(state.residentCount)) + "/" +
                       toText(state.maxPopulationCap) + " | 住房容量" + toText(state.housingCapacity) +
                       " | 增口" + toText(state.populationGrowthCountdown) + "t | 无房" +
                       toText(state.homelessCount),
            state.homelessCount > 0 ? Color::BrightRed : Color::BrightWhite);                      // 33
    addLine(lines, "小麦 库存" + toText(state.wheat) + " | 累计交" +
                       toText(state.wheatDeliveredTotal) + " | 累计吃" +
                       toText(state.wheatEatenTotal),
            Color::BrightGreen);                                                                   // 34
    addLine(lines, constructionAndPendingLine(state), Color::BrightWhite);                         // 35
    // v6 Round 2：仅当存在树场实体/意向时插入树场状态行（规/施/完 + 待建意向/需木）；
    // 无树场时完全不插入，随后留白仍为 4 行，既有基线行与 50 行总高逐字不变。
    const bool hasTreeFarmInfo =
        state.pendingTreeFarmPlans > 0 || planned(BuildingType::TreeFarm) > 0 ||
        building(BuildingType::TreeFarm) > 0 || completed(BuildingType::TreeFarm) > 0;
    if (hasTreeFarmInfo) {
        addLine(lines, treeFarmStatusLine(state), Color::BrightGreen);
    }
    // v6 Round 3：仅当存在受损造物时插入受损状态行；无受损时不插入，既有基线与 50 行总高逐字不变。
    const bool hasDamagedInfo =
        state.buildings != nullptr && state.buildings->damagedBuildingCount() > 0;
    if (hasDamagedInfo) {
        addLine(lines, damagedStatusLine(state), Color::BrightYellow);
    }
    // v6 Round 5：仅当存在累计战损（阵亡/毁建/杀怪）或防御压力 > 0 时插入战损行；
    // 和平基线完全不插入，随后留白仍为 4 行，既有基线行与 50 行总高逐字不变。
    // 有阵亡或毁建用亮红警示；仅有杀怪或防御压力用亮黄。
    const bool hasCombatInfo = state.totalCombatDeaths > 0 || state.buildingsDestroyedByMonsters > 0 ||
                               state.monstersKilledTotal > 0 || defensePressure > 0;
    if (hasCombatInfo) {
        const bool hasCasualtiesOrLoss =
            state.totalCombatDeaths > 0 || state.buildingsDestroyedByMonsters > 0;
        addLine(lines, combatLossLine(state, defensePressure),
                hasCasualtiesOrLoss ? Color::BrightRed : Color::BrightYellow);
    }
    addLine(lines, rewardLine(state),
            state.autonomousEconomy ? Color::BrightMagenta : Color::BrightBlack);                  // 36

    const bool showDecision = state.autonomousEconomy && state.hasEconomyDecision;
    if (showDecision) {
        addLine(lines, decisionLine(state), Color::BrightCyan);                                    // 37
        addLine(lines, "理由 " + reasonText(state.economyReason), Color::BrightWhite);             // 38
        const std::pair<std::string, std::string> candidates = candidateLines(state);
        const bool hasFirst = !state.economyTop.empty();
        const bool firstAdopted = hasFirst && state.economyTop[0].action == state.economyAction;
        addLine(lines, candidates.first,
                hasFirst ? (firstAdopted ? Color::BrightGreen : Color::BrightWhite)
                         : Color::BrightBlack);                                                    // 39
        addLine(lines, candidates.second,
                state.economyTop.size() >= 2 ? Color::BrightWhite : Color::BrightBlack);           // 40
    } else {
        addLine(lines, "[当前决策] 尚无 (等待首次评估)", Color::BrightBlack);                      // 37
        addLine(lines, "理由 --", Color::BrightBlack);                                             // 38
        addLine(lines, "候选分 --", Color::BrightBlack);                                           // 39
        addLine(lines, repeat(' ', 7) + "--", Color::BrightBlack);                                 // 40
    }
    addLine(lines, "注 来源分为压力点拆分，合计等于总压", Color::BrightBlack);                     // 41
    sep();                                                                                          // 42
    const int extraInfoRows =
        (hasTreeFarmInfo ? 1 : 0) + (hasDamagedInfo ? 1 : 0) + (hasCombatInfo ? 1 : 0);
    const int blankRows = std::max(0, 4 - extraInfoRows);
    for (int i = 0; i < blankRows; ++i) addLine(lines, "", Color::Default);                        // 43-46
    addMessageAndHintLines(lines, state);                                                          // 47-50

    while (static_cast<int>(lines.size()) < kRightRows) addLine(lines, "", Color::Default);
    if (static_cast<int>(lines.size()) > kRightRows) lines.resize(static_cast<std::size_t>(kRightRows));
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

    // --view 固定视口与严格全图都把配置视口夹到合法范围；显式视口不受终端尺寸门控。
    viewW_ = std::clamp(preferred_.width, kMinViewW, kMaxViewDim);
    viewH_ = std::clamp(preferred_.height, kMinViewH, kMaxViewDim);
    if (explicitViewport_) {
        // --view WxH：按指定固定视口渲染，不受当前终端门控；仍不跟随 NPC。
        tooSmall_ = false;
        return;
    }

    // 严格全图：视口永远是完整地图尺寸，只判断终端装不装得下。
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

    putHorizontalBorder(fb, kHintWidth - 2);
    row(" 终端窗口太小: 无法显示严格全图", Color::BrightRed);
    row(" 当前终端: " + toText(termCols_) + " 列 x " + toText(termRows_) + " 行", Color::BrightWhite);
    row(" 所需最小: " + toText(requiredWidth()) + " 列 x " + toText(requiredHeight()) + " 行",
        Color::BrightYellow);
    row(" 请拉大窗口或调小终端字号", Color::BrightWhite);
    row(" 调试可显式传 --view WxH 指定视口", Color::BrightBlack);
    putHorizontalBorder(fb, kHintWidth - 2);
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
        putPanelTitle(fb, state.title.empty() ? std::string_view("TANK KINGDOM") : std::string_view(state.title), leftWidth);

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

        putHorizontalBorder(fb, leftInner);
        leftLines = splitFrameLines(fb.take());
    }

    // ======================= 右栏：三层观测面板 =======================
    std::vector<std::string> rightLines;
    {
        FrameBuilder rb(useColor_, 8192);
        putPanelTitle(rb, "王国观测台", kRightWidth);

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

        putHorizontalBorder(rb, kRightWidth - 2);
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
