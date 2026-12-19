// ============================================================================
// renderer.h —— 鱼缸玻璃：左侧严格全图 + 右侧三层观测面板（v4 Stage 1）
// ----------------------------------------------------------------------------
// 严格全图模式（默认）：完整 map.width x map.height 地图 + 56 列右栏（内宽 54），
// 默认 50x50 -> 158 列 x 52 行。终端更小时只给等宽降级提示，不裁切。
// 显式 --view WxH 使用固定视口，仍不跟随任何实体。
//
// 右栏展示：标题/Tick/倍速(含 0.5x)/暂停/种子/指纹；三类资源库存/目标/缺口/压力条；
// 10x10 据点；四物种自然数/上限 + 铁矿脉格数/总储量；三层状态（含 4 名王国实体）；
// 主观测 #1 四项分解与 Top3；事件消息与按键提示。
// v4：第 21 行肉类压力显示两路分解 (手m+饿h)；第 31-38 行每人第二行追加 饱/血/[虚弱]；
// 虚弱居民在左栏地图与右栏状态行用 Color::BrightRed。
//
// 渲染器纯只读：RenderState 只含指针与值快照。所有宽度/补齐/截断只用
// tk::terminal::displayWidth()；对齐区禁止 Unicode 歧义宽度字符。
// ============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "color.h"
#include "config.h"
#include "contract.h"
#include "vec2.h"

namespace tk {

class GameMap;
class ResourceField;
class Resident;
struct KingdomBase;

// 渲染一帧所需要的全部信息（只读快照）。
struct RenderState {
    const GameMap* map = nullptr;
    const ResourceField* resources = nullptr;
    const Resident* residents = nullptr;  // 连续数组：2 伐木工 + 1 猎人 + 1 矿工
    std::size_t residentCount = 0;
    const KingdomBase* base = nullptr;
    const KingdomDemand* demand = nullptr;
    const GroupOrder* order = nullptr;      // 木材群体命令（Harvest/Standby）
    const GroupOrder* meatOrder = nullptr;  // 肉类群体命令（Hunt/Standby）
    const GroupOrder* ironOrder = nullptr;  // 铁矿群体命令（Mine/Standby）
    const ResourceConfig* resourceConfig = nullptr;

    const char* kingdomNote = "";
    const char* groupNote = "";

    std::string title = "TANK KINGDOM";
    std::string message;
    std::string hint;
    std::string fingerprint;

    std::uint32_t seed = 0;
    std::uint64_t tick = 0;
    double speedMultiplier = 1.0;  // 支持 0.5 -> 1 -> 2 -> 5 -> 10 -> 30 -> 100 -> 500

    int wood = 0;
    int targetWood = 0;
    int woodDeficit = 0;
    int woodBatchSize = 0;

    int meat = 0;
    int targetMeat = 0;
    int meatDeficit = 0;
    int meatBatchSize = 0;
    int manualMeatPressure = 0;   // v4：手动催单一路的肉压（0..pressureMax）
    int hungerMeatPressure = 0;   // v4：据点饥饿上报自主拉起的一路肉压（0..pressureMax）

    int iron = 0;
    int targetIron = 0;
    int ironDeficit = 0;
    int ironBatchSize = 0;

    bool paused = false;
    bool gameOver = false;
};

class Renderer {
public:
    static constexpr int kCellWidth = 2;
    static constexpr int kRightWidth = 56;

    Renderer(const ViewConfig& preferred, bool useColor, bool explicitViewport = false);

    void resize(int termColumns, int termRows);

    int viewWidth() const { return viewW_; }
    int viewHeight() const { return viewH_; }
    int requiredWidth() const { return viewW_ * kCellWidth + 2 + kRightWidth; }
    int requiredHeight() const { return viewH_ + 2; }

    int frameWidth() const;
    int frameHeight() const;

    void setAppendMode(bool on) { appendMode_ = on; }
    void reset();

    std::string compose(const RenderState& state) const;
    void draw(const RenderState& state);

private:
    Vec2 computeOrigin(const RenderState& state) const;
    std::string composeSmallTerminal() const;

    ViewConfig preferred_;
    bool useColor_ = true;
    bool appendMode_ = false;
    bool explicitViewport_ = false;
    bool tooSmall_ = false;
    int termCols_ = 0;
    int termRows_ = 0;
    int viewW_ = 50;
    int viewH_ = 50;
};

}  // namespace tk
