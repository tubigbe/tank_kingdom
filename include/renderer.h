// ============================================================================
// renderer.h —— 鱼缸玻璃：左侧严格全图 + 右侧三层观测面板（方案 1A）
// ----------------------------------------------------------------------------
// 默认是严格全图模式：左栏始终显示完整地图（50x50 -> 102 列 x 52 行），
// 视口不再追踪任何居民。右栏紧贴左栏右侧、与左栏等高，宽 56 列，依次展示：
//   标题 / Tick / 倍速 / 暂停 / 种子 / 指纹
//   王国库存（木材、目标、缺口、压力条、据点坐标/范围/等级）
//   世界生态 Tree/Cow/Sheep/Chicken 的自然数 / 自然上限
//   第一层 王国 -> 群体、第二层 群体 -> 个体
//   第三层 个体层（#1/#2 的状态、坐标、背负、命令同步与手持命令；#1 四分数与 Top3）
//   事件消息与按键提示
//
// 渲染器是纯只读的：RenderState 里全是指针与值快照，没有任何写入口。
//
// 两种视口模式：
//   * StrictFullMap（默认）：按地图实际宽高完整显示；终端不够大时 compose()
//     返回清晰提示（列出当前终端宽高与所需最小宽高），绝不偷偷裁切或滚动。
//   * Explicit（main 在传入 --view WxH 时启用）：按指定 W x H 固定视口渲染。
//     视口仍不跟随 NPC，固定居中取景；用于自动化与小窗口调试。
// ============================================================================
#pragma once

#include <cstddef>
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
struct KingdomBase;

// 渲染一帧所需要的全部信息（只读快照）。
struct RenderState {
    const GameMap* map = nullptr;
    const ResourceField* resources = nullptr;
    const Resident* residents = nullptr;  // 连续数组，residentCount 个（#1=下标0）
    std::size_t residentCount = 0;
    const KingdomBase* base = nullptr;
    const KingdomDemand* demand = nullptr;
    const GroupOrder* order = nullptr;
    const ResourceConfig* resourceConfig = nullptr;

    const char* kingdomNote = "";  // 王国层说明
    const char* groupNote = "";    // 群体层最新理由

    std::string title = "TANK KINGDOM";
    std::string message;       // 事件消息区
    std::string hint;          // 按键提示区（可含换行，右栏按显示宽度折行）
    std::string fingerprint;   // 状态指纹短形式

    std::uint32_t seed = 0;
    std::uint64_t tick = 0;
    int speedMultiplier = 1;
    int wood = 0;            // 内核账上的木材
    int targetWood = 0;      // 王国目标库存
    int woodDeficit = 0;     // 当前缺口
    int orderBatchSize = 0;  // 本批参考缺口
    bool paused = false;
    bool gameOver = false;
};

class Renderer {
public:
    static constexpr int kCellWidth = 2;    // 每格 2 列
    static constexpr int kRightWidth = 56;  // 右栏总宽（含两侧边框），52~58 范围内

    Renderer(const ViewConfig& preferred, bool useColor, bool explicitViewport = false);

    // 每帧或终端尺寸变化时调用。严格模式只检查够不够；显式模式按 preferred 夹取。
    void resize(int termColumns, int termRows);

    int viewWidth() const { return viewW_; }
    int viewHeight() const { return viewH_; }

    // 完整渲染所需的最小终端尺寸（严格模式下用于提示与门控）。
    int requiredWidth() const { return viewW_ * kCellWidth + 2 + kRightWidth; }
    int requiredHeight() const { return viewH_ + 2; }

    // ★ 与实际 compose() 输出严格一致：
    //   正常帧 = 完整左右分栏（宽 requiredWidth，高 requiredHeight）；
    //   严格模式窗口过小 = 等宽的降级提示块。
    int frameWidth() const;
    int frameHeight() const;

    // 追加模式（重定向/自动化）：不清屏、不移动光标，顺序输出每帧。
    void setAppendMode(bool on) { appendMode_ = on; }

    void reset();

    // 组帧（只返回字符串，不输出）；draw() 负责写给终端。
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
