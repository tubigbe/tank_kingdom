// ============================================================================
// building.h —— 通用建筑底座（Round 2：首个建筑 3x3 农场 Farm）
// ----------------------------------------------------------------------------
// 【依赖方向】本模块只认识地图/配置/据点几何/指纹：可以 #include map.h、config.h、
// kingdom_base.h、fingerprint.h；绝不 include resident.h / kingdom.h，也不知道
// ResidentRole 或任何控制器。王国/个体/渲染都单向依赖它。
//
// 【状态机】
//   Planned --(startConstruction，⑥-1b 原子扣木后)--> UnderConstruction
//   UnderConstruction --(工匠 arrive 后每 tick advanceConstruction(id,1))--> Completed
//   Completed Farm：9 格 FarmTile 从 Empty 起步；
//       农民 sowTile: Empty -> Growing(0)；
//       ⑥-5 tickCrops: Growing.growthTicks++，满 max(1,wheatGrowTicks) -> Mature；
//       农民 harvestTile: Mature -> Empty(0)。
//
// 【可扩展】加新建筑 = BuildingType 加枚举 + kBuildingInfo 表加一项（名称/中文标签/
// 占地宽高/绘制字形）+ BuildingConfig 加参数；BuildingField 的规划/施工/指纹是通用的。
// crops 固定 std::array<FarmTile, 9> 仅 Farm 使用（行优先 dy*width+dx），新建筑不用即可。
//
// 【唯一权威副本】工地进度、农民 1 对 1 绑定（assignedWorkerId）都存在这里；
// 个体只读/推进；全部字段由 BuildingField::mixInto 折进指纹。
// ============================================================================
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "config.h"
#include "fingerprint.h"
#include "vec2.h"

namespace tk {

class GameMap;
struct KingdomBase;

// ---------------------------------------------------------------------------
// 建筑类型与静态属性表
// ---------------------------------------------------------------------------
enum class BuildingType {
    Farm,   // 农场：3x3（据点外），消耗木材由工匠修建，完工后由 1 名农民专属种收小麦
    House,  // 住房：1x1（据点内普通 Floor），消耗木材+铁矿，完工后该格容量 1 -> 4（净增 +3）
};

constexpr int kBuildingTypeCount = 2;
constexpr int kFarmTileCount = 9;  // 3x3 硬约束：crops 固定 9 格

struct BuildingInfo {
    const char* name;      // 英文名（日志/自检）
    const char* labelZh;   // 中文标签（事件/面板）
    int width;             // 占地宽（格）
    int height;            // 占地高（格）
    char glyphPlanned;     // 左栏：仅规划未开工
    char glyphConstruction;// 左栏：施工中
    char glyphEmpty;       // 左栏农场完成格：空地待播
    char glyphGrowing;     // 左栏农场完成格：作物生长中
    char glyphMature;      // 左栏农场完成格：成熟待收
};

const BuildingInfo& buildingInfo(BuildingType type);

// ---------------------------------------------------------------------------
// 状态枚举
// ---------------------------------------------------------------------------
enum class BuildingStatus {
    Planned,          // 已规划、尚未开工（计入 plannedWoodRequired，催王国自动产木）
    UnderConstruction,// 已扣木开工，等待工匠施工（buildPressure 拉满）
    Completed,        // 已完工，可种收（Farm 的 9 格 Empty）
};

const char* buildingStatusName(BuildingStatus status);

enum class CropStage {
    Empty,    // 空地（可播种；刚收获后也回到 Empty(0)）
    Growing,  // 生长中（growthTicks 递增到 wheatGrowTicks 成熟）
    Mature,   // 成熟待收（可收获入背 Wheat）
};

const char* cropStageName(CropStage stage);

// 农场地块单格（仅 Farm 使用）。
struct FarmTile {
    CropStage stage = CropStage::Empty;
    int growthTicks = 0;
};

// ---------------------------------------------------------------------------
// 一座建筑的全部行为状态（全部进指纹）。
// ---------------------------------------------------------------------------
struct Building {
    std::uint64_t id = 0;
    BuildingType type = BuildingType::Farm;
    Vec2 origin{};                 // 左上角坐标
    int width = 3;                 // 实际占地宽（planBuilding 取 BuildingInfo）
    int height = 3;                // 实际占地高
    BuildingStatus status = BuildingStatus::Planned;
    int buildProgress = 0;         // 工匠已推进的施工 tick 数（0..buildNeeded）
    int buildNeeded = 20;          // 施工总 tick（planBuilding 取 BuildingConfig::farmBuildTicks）
    std::uint64_t assignedWorkerId = 0;  // 完工农场 1 对 1 绑定的农民 residentId；0=未绑定
    std::array<FarmTile, kFarmTileCount> crops{};  // 仅 Farm 使用，行优先 dy*width+dx

    // ---- 只读查询 ----
    // 坐标是否落在本建筑占地半开矩形 [origin.x, origin.x+width) x [origin.y, origin.y+height) 内。
    [[nodiscard]] bool contains(const Vec2& p) const;
    // 占地内格的行优先下标 dy*width+dx；不在占地内返回 -1。
    [[nodiscard]] int tileIndex(const Vec2& p) const;
    // 下标 -> 地图坐标（idx 越界时夹到 [0,9) 后按行优先换算，绝不越界访问 crops）。
    [[nodiscard]] Vec2 tilePos(int idx) const;
    // 统计本建筑 crops 中某一阶段的格数（只统计占地 width*height 内、最多 9 格）。
    [[nodiscard]] int countStage(CropStage stage) const;
    // 建这座建筑所需木材 / 铁矿（负数配置按 0）。
    [[nodiscard]] int woodCost(const BuildingConfig& bcfg) const;
    [[nodiscard]] int ironCost(const BuildingConfig& bcfg) const;
    // 距完工还差的施工 tick 数（>=0）。
    [[nodiscard]] int remainingBuildTicks() const;
};

// ---------------------------------------------------------------------------
// 建筑场地：内核 Game::buildings 持有。确定性（无随机、无时间）。
// ---------------------------------------------------------------------------
class BuildingField {
public:
    // 确定性在据点外围由近到远搜索首个合法 w x h 矩形（左上角为原点的候选）：
    //   合法 = 每格 inBounds && Tile::Floor && !base.contains(p) && 不与任何已有建筑重叠；
    //   排序 = 原点到据点中心的曼哈顿距离升序 -> origin.y 升序 -> origin.x 升序。
    // 无合法位置返回 std::nullopt。w/h <=0 无解。
    [[nodiscard]] std::optional<Vec2> findSiteNearBase(const GameMap& map, const KingdomBase& base,
                                                       int w, int h) const;

    // 确定性在据点内部搜索首个合法 1x1 住房地（仅 KingdomBase 内部 Tile::Floor 且不与已有建筑重叠）：
    //   排序 = 到据点中心曼哈顿距离降序（由外圈向内圈建，保障工匠始终有路可进，且完工住房先拓宽据点入口）
    //          -> y 升序 -> x 升序。无合法位置返回 std::nullopt。
    [[nodiscard]] std::optional<Vec2> findHouseSite(const GameMap& map,
                                                    const KingdomBase& base) const;

    // 当前总住房容量 = base.width * base.height + completedHouseCount * (houseTileCapacity - 1)。
    [[nodiscard]] int totalHousingCapacity(const KingdomBase& base,
                                           const BuildingConfig& bcfg) const;
    // 指定坐标的单格最大容纳人数：据点内已完工 House 格为 houseTileCapacity（默认 4），其余格为 1。
    [[nodiscard]] int tileCapacityAt(const Vec2& p, const KingdomBase& base,
                                     const BuildingConfig& bcfg) const;

    // 分配递增 id（首座为 1），在 origin 创建 Planned 建筑；占地宽高/施工总量取静态表与 bcfg。
    // 不做地形校验（调用方负责选合法 origin）；永远成功并返回新 id。
    std::uint64_t planBuilding(BuildingType type, const Vec2& origin, const BuildingConfig& bcfg);

    // ⑥-1b：仅 Planned -> UnderConstruction；其它状态/不存在返回 false。
    bool startConstruction(std::uint64_t id);
    // 工匠施工：仅 UnderConstruction；每 tick delta=1 推进进度；本次调用使进度达到
    // buildNeeded 时转 Completed（9 格此时仍为 Empty(0)）并返回 true；其它情况返回 false。
    bool advanceConstruction(std::uint64_t id, int delta = 1);

    // Completed Farm 的 Empty -> Growing(0)；其它返回 false。
    bool sowTile(std::uint64_t id, const Vec2& pos);
    // Completed Farm 的 Mature -> Empty(0)；其它返回 false。
    bool harvestTile(std::uint64_t id, const Vec2& pos);
    // ⑥-5：遍历所有 Completed 农场的 Growing 格：growthTicks++，满 max(1,bcfg.wheatGrowTicks)
    // 转 Mature；Empty/Mature 不动。
    void tickCrops(const BuildingConfig& bcfg);

    // 农民 1 对 1 绑定：farmId 必须是存在的 Completed Farm；residentId!=0；
    // 农场未绑定他人且该农民未绑定其它农场（重复绑同一对幂等成功）。
    bool assignFarmer(std::uint64_t farmId, std::uint64_t residentId);
    // 解除该农民与农场的 1 对 1 绑定（动态转职离开农民时调用）；未绑定返回 false。
    bool unassignFarmer(std::uint64_t residentId);
    // 该农民绑定的农场 id；未绑定返回 0。
    [[nodiscard]] std::uint64_t findFarmByFarmer(std::uint64_t residentId) const;
    // 编号最小的未分配 Completed Farm；没有返回 0。
    [[nodiscard]] std::uint64_t findUnassignedCompletedFarm() const;
    // 已绑定农民的完工农场数量。
    [[nodiscard]] int assignedFarmerCount() const;

    // 所有 Planned 建筑所需木材 / 铁矿之和（以及仅 Planned House 的木/铁细分需求；负数成本按 0）。
    [[nodiscard]] int plannedWoodRequired(const BuildingConfig& bcfg) const;
    [[nodiscard]] int plannedIronRequired(const BuildingConfig& bcfg) const;
    [[nodiscard]] int plannedHouseWoodNeeded(const BuildingConfig& bcfg) const;
    [[nodiscard]] int plannedHouseIronNeeded(const BuildingConfig& bcfg) const;
    [[nodiscard]] bool hasUnderConstruction() const;
    [[nodiscard]] int completedCount(BuildingType type) const;
    [[nodiscard]] int plannedCount(BuildingType type) const;
    [[nodiscard]] int underConstructionCount(BuildingType type) const;
    // 是否存在已完工农场且至少有 1 格 Empty 或 Mature（待播种/待收获）。
    [[nodiscard]] bool hasFarmWork() const;
    // 是否存在已完工农场且有 Growing 格（纯生长阶段，farmPressure 归 0 让农民回据点省粮）。
    [[nodiscard]] bool hasGrowingCrops() const;

    [[nodiscard]] const std::vector<Building>& all() const { return buildings_; }
    [[nodiscard]] const Building* findById(std::uint64_t id) const;
    [[nodiscard]] Building* findById(std::uint64_t id);
    [[nodiscard]] std::uint64_t nextId() const { return nextId_; }
    [[nodiscard]] std::size_t size() const { return buildings_.size(); }

    // 全部行为状态进指纹：nextId_、建筑数、每座建筑的每个字段与 9 格 stage/growthTicks。
    void mixInto(Fingerprint& fp) const;

private:
    std::vector<Building> buildings_;  // 按 id 递增（planBuilding 尾插），确定性遍历顺序
    std::uint64_t nextId_ = 0;
};

}  // namespace tk
