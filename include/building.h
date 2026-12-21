// ============================================================================
// building.h —— 通用建筑底座（Round 2：3x3 农场 Farm；v6 Round 2：2x3 树场 TreeFarm + 1x1 住房 House）
// ----------------------------------------------------------------------------
// 【依赖方向】本模块只认识地图/配置/据点几何/指纹：可以 #include map.h、config.h、
// kingdom_base.h、fingerprint.h；绝不 include resident.h / kingdom.h，也不知道
// ResidentRole 或任何控制器。王国/个体/渲染都单向依赖它。
//
// 【状态机】
//   Planned --(startConstruction，⑥-1b 原子扣木+铁后)--> UnderConstruction
//   UnderConstruction --(工匠 arrive 后每 tick advanceConstruction(id,1))--> Completed
//   Completed 工作造物（Farm 3x3 / TreeFarm 2x3）：crops 数组从 Empty 起步（TreeFarm 只用前 6 格）；
//       农民 sowTile: Empty -> Growing(0)；
//       ⑥-5 tickCrops: Growing.growthTicks++，按建筑类型满各自周期
//       （Farm=max(1,wheatGrowTicks)=55 / TreeFarm=max(1,treeFarmGrowTicks)=120）-> Mature；
//       农民 harvestTile: Mature -> Empty(0)。
//   Any --(damageBuilding 扣到 hp<=0 或 removeBuilding)--> 直接 erase 移除（不留废墟）。
//
// 【v6 Round 1 生命值】BuildingInfo::category 区分工作造物 / 居民造物；planBuilding 创建时
// 按分类从 BuildingConfig 取 maxHp（负数钳制为 1）并直接 hp=maxHp。Planned /
// UnderConstruction / Completed 均拥有满血，供后续怪物攻击与工匠修复使用；本轮尚无怪物触发。
//
// 【可扩展】加新建筑 = BuildingType 加枚举 + kBuildingInfo 表加一项（名称/中文标签/
// 占地宽高/绘制字形）+ BuildingConfig 加参数；BuildingField 的规划/施工/指纹是通用的。
// crops 固定 std::array<FarmTile, 9> 由工作造物使用（行优先 dy*width+dx）；
// TreeFarm 2x3=6 <= 9 直接复用，不占自然树木上限、不写 ResourceField。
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
    TreeFarm,  // 树场：2x3（据点外），20 木，完工后由 1 名农民专属种树/砍树/背 1 木回据点
};

constexpr int kBuildingTypeCount = 3;
constexpr int kFarmTileCount = 9;  // 3x3 硬约束：crops 固定 9 格

// 王国造物两大类：工作造物（Farm / TreeFarm）与居民造物（House）。
enum class BuildingCategory {
    Work,         // 工作造物：默认最大生命值取 BuildingConfig::workBuildingMaxHp（200）
    Residential,  // 居民造物：默认最大生命值取 BuildingConfig::houseMaxHp（100）
};

const char* buildingCategoryName(BuildingCategory category);

struct BuildingInfo {
    const char* name;      // 英文名（日志/自检）
    const char* labelZh;   // 中文标签（事件/面板）
    BuildingCategory category;  // 造物分类（决定 planBuilding 取哪条 maxHp 配置）
    int width;             // 占地宽（格）
    int height;            // 占地高（格）
    char glyphPlanned;     // 左栏：仅规划未开工
    char glyphConstruction;// 左栏：施工中
    char glyphEmpty;       // 左栏完成格：空地待播（TreeFarm 用 '.' 与真实树 'T' 区分）
    char glyphGrowing;     // 左栏完成格：作物/树苗生长中（TreeFarm 用 't'）
    char glyphMature;      // 左栏完成格：成熟待收（TreeFarm 用 'Y'，避免与自然树 'T' 混淆）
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

// 待建意向预留矩形（独立宽高）：2x3 树场意向与 3x3 农场意向互查重叠时，
// 不能再用“所有预留矩形都与当前请求同宽高”的旧假设。
struct ReservedRect {
    Vec2 origin{};
    int width = 0;
    int height = 0;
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
    int buildNeeded = kDefaultBuildingBuildTicks;  // 施工总 tick（planBuilding 按类型取 farm/houseBuildTicks，默认 8）
    int hp = 0;                    // 当前生命值：planBuilding 创建即 hp=maxHp；<=0 时由 BuildingField 直接摧毁移除
    int maxHp = 0;                 // 创建时按分类固化的最大生命值（>=1；不随配置热更新）
    std::uint64_t assignedWorkerId = 0;  // 完工农场 1 对 1 绑定的农民 residentId；0=未绑定
    std::array<FarmTile, kFarmTileCount> crops{};  // 仅 Farm 使用，行优先 dy*width+dx

    // ---- 只读查询 ----
    [[nodiscard]] bool isAlive() const { return hp > 0; }
    [[nodiscard]] bool isDamaged() const { return hp < maxHp; }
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

// damageBuilding / removeBuilding 的确定性结果快照。
//   existed=false：id 不存在（未改任何状态）；amount<=0：existed=true/destroyed=false/damageDealt=0。
//   destroyed=true：该建筑已从 BuildingField 直接 erase（不留废墟，剩余元素保持 id 升序）。
//   damageDealt 为实际扣除的生命值（min(amount, 扣血前 hp)）；remainingHp 为本次调用后剩余血量。
//   assignedWorkerId 是移除前记录的绑定农民 id：移除后 findFarmByFarmer(workerId) 自然返回 0。
// 调用侧衔接责任（本类不反向依赖认领/居民/王国层）：
//   * 若该建筑可能被工匠/其它系统在 TargetClaimTable 认领，调用方须 release(TargetKey::building(id))；
//   * House 被毁后总住房容量立即下降，调用方须调用 refreshHomelessStatus() 让超容居民转 homeless；
//   * Farm 被毁后绑定自然解除，调用方无需再调用 unassignFarmer（也不会残留废墟实体）。
struct BuildingDestroyResult {
    bool existed = false;
    bool destroyed = false;
    int damageDealt = 0;
    int remainingHp = 0;
    BuildingType type = BuildingType::Farm;
    BuildingCategory category = BuildingCategory::Work;
    std::uint64_t assignedWorkerId = 0;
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
    // 旧接口保留兼容：把每个预留 origin 视作与本次请求相同的 w x h 矩形并避让。
    [[nodiscard]] std::optional<Vec2> findSiteNearBase(const GameMap& map, const KingdomBase& base,
                                                       int w, int h,
                                                       const std::vector<Vec2>& reservedOrigins) const;
    // 新接口：按各预留矩形自己的宽高避让（Farm 3x3、TreeFarm 2x3 可混合传入），
    // 防止不同尺寸的待建意向互相重叠；意向只是保留选址，不产生建筑实体。
    [[nodiscard]] std::optional<Vec2> findSiteNearBase(const GameMap& map, const KingdomBase& base,
                                                       int w, int h,
                                                       const std::vector<ReservedRect>& reservedRects) const;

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

    // v6 Round 1：确定性扣血接口（后续怪物攻击入口）。amount<=0 或 id 不存在时不改状态并返回未摧毁；
    // 否则 hp=max(0, hp-amount)，hp<=0 时直接 erase 移除并置 destroyed=true。bcfg 保留用于与造价接口
    // 对称传参；生命上限在 planBuilding 时已固化到 Building::maxHp，不从配置热重读。
    [[nodiscard]] BuildingDestroyResult damageBuilding(std::uint64_t id, int amount,
                                                       const BuildingConfig& bcfg);
    // 直接摧毁移除（不留废墟）；id 不存在返回 false。剩余元素保持 id 升序。
    [[nodiscard]] bool removeBuilding(std::uint64_t id);

    // ---- v6 Round 3：工匠修复底座（全部确定性、无随机/无现实时间；供个体探测与内核 ⑥ 共用）----
    // 单 tick 修复报价：唯一权威口径（农场必须木铁成对；树场满档 2 木修 20 / 半档 1 木修 10；
    // 住房固定 1 木修 20 无论受损多少；缺料则 0 HP / 0 料）。负数 avail/missing 按 0 处理。
    struct RepairTickQuote {
        int woodCost = 0;
        int ironCost = 0;
        int hpGain = 0;
        [[nodiscard]] bool canRepair() const { return hpGain > 0; }
    };
    [[nodiscard]] static RepairTickQuote quoteRepairTick(BuildingType type, int missingHp,
                                                         int availWood, int availIron,
                                                         const BuildingConfig& bcfg);

    // 工匠修复落盘：仅对 status != Planned && hp > 0 && hp < maxHp 的造物生效；
    // hp = min(maxHp, hp + max(0, hpDelta))，返回实际增加的 HP（不存在/未受损/未开工返回 0）。
    // 本接口不扣料：材料由内核 ⑥ 先按 quoteRepairTick 权威扣除后再调用。
    int repairBuilding(std::uint64_t id, int hpDelta);

    // 受损度只读信号（无硬阈值）：受损 = status != Planned && hp > 0 && hp < maxHp。
    // 任何 0 < hp < maxHp 都计入；无受损严格返回 0。
    [[nodiscard]] int damagedBuildingCount() const;
    // 所有受损造物中 max((maxHp - hp) / max(1, maxHp))，范围 [0, 1]；无受损返回 0.0。
    [[nodiscard]] double maxBuildingDamageRatio() const;
    // 所有受损造物修至满血所需的总木 / 总铁（精确整数口径，与 quoteRepairTick 一致；无受损严格为 0）。
    [[nodiscard]] int repairWoodRequired(const BuildingConfig& bcfg) const;
    [[nodiscard]] int repairIronRequired(const BuildingConfig& bcfg) const;

    // 已完工工作造物（Farm / TreeFarm）的 Empty -> Growing(0)；其它返回 false。
    bool sowTile(std::uint64_t id, const Vec2& pos);
    // 已完工工作造物（Farm / TreeFarm）的 Mature -> Empty(0)；其它返回 false。
    bool harvestTile(std::uint64_t id, const Vec2& pos);
    // ⑥-5：遍历所有已完成工作造物（Farm / TreeFarm）的 Growing 格：growthTicks++，
    // 按建筑类型满各自周期（Farm: max(1,wheatGrowTicks)；TreeFarm: max(1,treeFarmGrowTicks)）
    // 转 Mature；Empty/Mature 不动。TreeFarm 不触碰 ResourceField。
    void tickCrops(const BuildingConfig& bcfg);

    // 农民 1 对 1 绑定（工作造物通用：Farm / TreeFarm）：farmId 必须是存在的 Completed
    // 工作造物；residentId!=0；该造物未绑定他人且该农民未绑定其它工作造物（同一对幂等）。
    bool assignFarmer(std::uint64_t farmId, std::uint64_t residentId);
    // 解除该农民与工作造物的 1 对 1 绑定（动态转职/造物被毁时）；未绑定返回 false。
    bool unassignFarmer(std::uint64_t residentId);
    // 该农民绑定的工作造物 id（Farm 或 TreeFarm）；未绑定返回 0。
    [[nodiscard]] std::uint64_t findFarmByFarmer(std::uint64_t residentId) const;
    // 编号最小的未分配 Completed 工作造物（Farm / TreeFarm）；没有返回 0。
    [[nodiscard]] std::uint64_t findUnassignedCompletedFarm() const;
    // 已绑定农民且已完工的工作造物数量。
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
    // 是否存在已完工工作造物且有 1 格 Empty 或 Mature（待播种/待砍伐）。
    [[nodiscard]] bool hasFarmWork() const;
    // 是否存在已完工工作造物且有 Growing 格（纯生长阶段，farmPressure 归 0 让农民回据点省粮）。
    [[nodiscard]] bool hasGrowingCrops() const;

    [[nodiscard]] const std::vector<Building>& all() const { return buildings_; }
    [[nodiscard]] const Building* findById(std::uint64_t id) const;
    [[nodiscard]] Building* findById(std::uint64_t id);
    [[nodiscard]] std::uint64_t nextId() const { return nextId_; }
    [[nodiscard]] std::size_t size() const { return buildings_.size(); }

    // 全部行为状态进指纹：nextId_、建筑数、每座建筑的每个字段（含 hp/maxHp）与 9 格 stage/growthTicks。
    void mixInto(Fingerprint& fp) const;

private:
    std::vector<Building> buildings_;  // 按 id 递增（planBuilding 尾插），确定性遍历顺序
    std::uint64_t nextId_ = 0;
};

}  // namespace tk
