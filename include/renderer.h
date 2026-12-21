// ============================================================================
// renderer.h —— 鱼缸玻璃：左侧严格全图（含建筑/农场作物）+ 右侧统一观测台（观测台改版）
// ----------------------------------------------------------------------------
// 严格全图模式（默认）：完整 map.width x map.height 地图 + 56 列右栏（内宽 54），
// 默认 50x50 -> 158 列 x 52 行。终端更小时只给等宽降级提示，不裁切。
// 显式 --view WxH 使用固定视口，仍不跟随任何实体。
//
// 右栏固定 50 行 x 内宽 54，单一布局（不再区分旧版/紧凑版，不再逐人上屏，也没有
// 主观测 #1 的个体四项/Top3）：
//   1-15  标题/Tick/种子/指纹 + 木/食物/铁三组库存、压力条、来源拆分 + 辅压；
//   17-19 生态四物种一行、铁矿脉、据点与住房容量；
//   21-30 五条 GroupOrder + 三群体据点上报摘要、五工种人数、五项警讯；
//   32-41 王国规划、人口/住房/小麦流水、在建与待建农场意向、奖励分、当前决策与候选分；
//   43-46 留白，47-48 事件消息，49-50 按键提示。
//   v6 Round 2：存在树场或待建树场意向时，在第 35 行后插入一行树场规/施/完与待建需木，
//   留白由 4 行减为 3 行，总行数/事件与提示位置保持 50 行不变；无树场时逐字保持旧基线。
//   v6 Round 3：存在受损造物时再插入一行 受损造物N | 待修木X 铁Y | 最高受损Z%（留白相应减少），
//   总行数仍 50；无受损时完全不插入，逐字保持既有基线。
//
// v6 Round 4 左栏单格优先级：怪物 > 居民 > 建筑/农场 > 资源 > 据点 > 地形。
// 存活怪物以醒目 ASCII 'M'（BrightRed）画在左栏；同格时怪物在最上层
// （敌对目标永不被居民/造物/地形遮住），右栏 50 行 x 54 内宽布局本轮完全不变。
//   v6 Round 5：战损观测进右栏——第 17 行生态行末追加 怪M（存活怪物数）；第 28 行死亡行区分
//   死因 死亡N (饿X 无房Y 战Z)（N=饿+无房+战）；仅当累计阵亡/毁建/杀怪任一 >0 或防御压力 >0 时，
//   在受损造物行后插入一行 战损 阵亡X 毁建Y 杀怪Z | 防压W（亮红/亮黄，按 54 内宽逐级压缩），
//   留白按 blankRows = max(0, 4 - 可选行数) 扣减：三项可选全开时仍留 1 行空白，总高 50 行、
//   事件消息 47-48 与按键提示 49-50 不变；无战损时不插入，和平基线仍为 50 行。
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
#include "pressure.h"
#include "vec2.h"

namespace tk {

class GameMap;
class ResourceField;
class BuildingField;
class Resident;
class MonsterField;
struct KingdomBase;

// 渲染一帧所需要的全部信息（只读快照）。
struct RenderState {
    const GameMap* map = nullptr;
    const ResourceField* resources = nullptr;
    const Resident* residents = nullptr;  // 连续数组：初始 4 元老（伐木工/工匠/猎人/矿工，锁职）+ 自然新增人口
    std::size_t residentCount = 0;
    // Round 2：建筑场地只读快照（左栏画建筑/农场 9 格；右栏画小麦库存与农场状态）。
    const BuildingField* buildings = nullptr;
    // v6 Round 4：存活怪物只读快照（左栏画 BrightRed 'M'；v6 Round 5 起右栏生态行/战损行只读引用）。
    const MonsterField* monsters = nullptr;
    const BuildingConfig* buildingConfig = nullptr;  // 建筑只读配置（plannedWoodRequired 用）
    const KingdomBase* base = nullptr;
    const KingdomDirective* directive = nullptr;     // 6 路压力指令（替代原 KingdomDemand）
    const GroupOrder* order = nullptr;               // 木材群体命令（Harvest/Standby）
    const GroupOrder* meatOrder = nullptr;           // 肉类群体命令（Hunt/Standby）
    const GroupOrder* ironOrder = nullptr;           // 铁矿群体命令（Mine/Standby）
    const GroupOrder* buildOrder = nullptr;          // 建造群体命令（Build/Standby）
    const GroupOrder* farmOrder = nullptr;           // 农耕群体命令（Farm/Standby）
    const ResourceConfig* resourceConfig = nullptr;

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
    // 旧字段名保留兼容；新右栏不直接展示它们，统一读 pressureSources（手动/饥饿/周转拆分）。
    int manualMeatPressure = 0;   // 旧口径：手动催肉一路压力（对应食物压力.manual）
    int hungerMeatPressure = 0;   // 旧口径：自动食物压合计（饥饿+周转，对应 foodPressure - manual）

    int iron = 0;
    int targetIron = 0;
    int ironDeficit = 0;
    int ironBatchSize = 0;
    int manualIronPressure = 0;
    int autoIronPressure = 0;

    // ---- Round 2/v5：小麦库存 + 木材两路压力 + 三群体定长摘要与死亡计数 ----
    int wheat = 0;                // 内核小麦库存（唯一权威副本在 Game::wheat）
    int manualWoodPressure = 0;   // 手动催木一路
    int autoWoodPressure = 0;     // 计划建筑/配装缺木自动催木一路
    int wheatDeliveredTotal = 0;  // 观测：累计入库小麦
    int wheatEatenTotal = 0;      // 观测：累计吃掉小麦
    bool hasGroupSummaries = false;
    ThreeGroupSummaries groupSummaries{};
    int totalStarveDeaths = 0;
    int totalHomelessDeaths = 0;
    // ---- v6 Round 5：战损只读观测（累计值取内核计数；近期值取群体摘要/王国窗口；均不进决策/指纹）----
    int totalCombatDeaths = 0;             // 累计被怪物击杀的居民数（不含饿死/无房死）
    int totalSoldierDeaths = 0;            // 累计士兵阵亡数
    int buildingsDestroyedByMonsters = 0;  // 累计被怪物摧毁的造物数
    int monstersKilledTotal = 0;           // 累计被居民击杀的怪物数
    int recentCombatDeaths = 0;            // 近期窗口战斗阵亡（三群体 recentCombatDeaths 之和）
    int recentBuildingsDestroyed = 0;      // 近期窗口被怪物摧毁的造物数

    // ---- v5 自主经济与住房观测（仅 autonomousEconomy=true 时由渲染器展示）----
    bool autonomousEconomy = false;
    double kingdomReward = 0.0;         // 宏观状态奖励 R = clamp01((N - N_dying) / N_max)
    int housingCapacity = 100;          // 当前总住房床位（100 + 3 * completedHouses）
    int maxPopulationCap = 400;         // Lv1 理论满房上限（400）
    int homelessCount = 0;              // 当前无家可归人数
    bool victory = false;               // 是否已达成 400 存活人口胜利
    int economyCooldown = 0;            // 王国决策冷却剩余 tick
    int populationGrowthCountdown = 0;  // 距离下次固定周期自然增口的剩余 tick
    bool hasEconomyDecision = false;    // 是否已有完整王国决策账本
    KingdomActionKind economyAction = KingdomActionKind::Hold;
    std::string economyReason;
    std::vector<KingdomCandidate> economyTop;  // 最新决策 Top-3 候选
    double economyChosenScore = 0.0;    // 自治经济最新选中动作总分（仅记录存在时有效）
    std::uint64_t economyDecisionTick = 0;  // 自治经济最新决策发生的 tick

    // ---- 观测台改版只读快照 ----
    PressureSources pressureSources{};  // 三资源压力来源拆分（直接取 Kingdom::pressureSources()，合计=总压）
    int pendingFarmPlans = 0;           // 待建农场意向数（只计意向，不进农场规/施/完）
    int pendingTreeFarmPlans = 0;       // 待建树场意向数（v6 Round 2；只计意向，不进树场规/施/完）
    int oreReservePerTile = MapConfig{}.oreReservePerTile;  // 仅用于「储剩余/满格容量」的每格上限

    bool paused = false;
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
