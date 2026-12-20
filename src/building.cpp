// ============================================================================
// building.cpp —— 通用建筑底座实现（Round 2：3x3 农场）
// ----------------------------------------------------------------------------
// 纯确定性：不读 Rng、不读现实时间。所有修改都经显式方法；排序只用整数比较。
// ============================================================================
#include "building.h"

#include <algorithm>
#include <array>
#include <cstddef>

#include "map.h"
#include "kingdom_base.h"

namespace tk {
namespace {

constexpr std::array<BuildingInfo, kBuildingTypeCount> kBuildingInfo = {{
    {"Farm", "农场", 3, 3, 'P', 'h', '_', 'g', 'W'},
}};

static_assert(kBuildingInfo.size() == kBuildingTypeCount, "BuildingInfo 表必须覆盖每种 BuildingType");
static_assert(static_cast<int>(BuildingType::Farm) == 0, "kBuildingInfo 顺序：Farm");
static_assert(kFarmTileCount == 9, "农场硬约束 3x3：crops 固定 9 格");
static_assert(kBuildingInfo[0].width * kBuildingInfo[0].height == kFarmTileCount,
              "Farm 静态占地必须等于 3x3=9 格");

std::size_t typeIndex(BuildingType type) { return static_cast<std::size_t>(type); }

// 两块占地闭矩形是否重叠（半开区间判交）。
bool overlaps(const Building& a, const Building& b) {
    if (a.width <= 0 || a.height <= 0 || b.width <= 0 || b.height <= 0) return false;
    return a.origin.x < b.origin.x + b.width && b.origin.x < a.origin.x + a.width &&
           a.origin.y < b.origin.y + b.height && b.origin.y < a.origin.y + a.height;
}

}  // namespace

const BuildingInfo& buildingInfo(BuildingType type) {
    const std::size_t i = typeIndex(type);
    return kBuildingInfo[i < kBuildingInfo.size() ? i : 0];
}

const char* buildingStatusName(BuildingStatus status) {
    switch (status) {
        case BuildingStatus::Planned: return "Planned [规划]";
        case BuildingStatus::UnderConstruction: return "UnderConstruction [施工中]";
        case BuildingStatus::Completed: return "Completed [已完工]";
    }
    return "?";
}

const char* cropStageName(CropStage stage) {
    switch (stage) {
        case CropStage::Empty: return "Empty [空地]";
        case CropStage::Growing: return "Growing [生长中]";
        case CropStage::Mature: return "Mature [成熟]";
    }
    return "?";
}

// ---------------------------------------------------------------------------
// Building 只读查询
// ---------------------------------------------------------------------------
bool Building::contains(const Vec2& p) const {
    if (width <= 0 || height <= 0) return false;
    return p.x >= origin.x && p.x < origin.x + width && p.y >= origin.y &&
           p.y < origin.y + height;
}

int Building::tileIndex(const Vec2& p) const {
    if (!contains(p)) return -1;
    const int dx = p.x - origin.x;
    const int dy = p.y - origin.y;
    const int idx = dy * width + dx;
    if (idx < 0 || idx >= kFarmTileCount) return -1;
    return idx;
}

Vec2 Building::tilePos(int idx) const {
    const int safeWidth = std::max(1, width);
    const int safe = std::clamp(idx, 0, kFarmTileCount - 1);
    return Vec2{origin.x + safe % safeWidth, origin.y + safe / safeWidth};
}

int Building::countStage(CropStage stage) const {
    const int area = std::clamp(width * height, 0, kFarmTileCount);
    int count = 0;
    for (int i = 0; i < area; ++i) {
        if (crops[static_cast<std::size_t>(i)].stage == stage) ++count;
    }
    return count;
}

int Building::woodCost(const BuildingConfig& bcfg) const {
    switch (type) {
        case BuildingType::Farm: return std::max(0, bcfg.farmWoodCost);
    }
    return 0;
}

int Building::remainingBuildTicks() const { return std::max(0, buildNeeded - buildProgress); }

// ---------------------------------------------------------------------------
// BuildingField：选址 / 规划 / 施工 / 作物 / 绑定 / 统计 / 指纹
// ---------------------------------------------------------------------------
std::optional<Vec2> BuildingField::findSiteNearBase(const GameMap& map, const KingdomBase& base,
                                                    int w, int h) const {
    if (w <= 0 || h <= 0) return std::nullopt;
    if (w > map.width() || h > map.height()) return std::nullopt;

    struct Candidate {
        int distance = 0;
        Vec2 origin{};
    };
    std::vector<Candidate> candidates;
    for (int y = 0; y + h <= map.height(); ++y) {
        for (int x = 0; x + w <= map.width(); ++x) {
            const Vec2 origin{x, y};
            bool legal = true;
            for (int dy = 0; dy < h && legal; ++dy) {
                for (int dx = 0; dx < w; ++dx) {
                    const Vec2 p{x + dx, y + dy};
                    if (!map.inBounds(p) || map.at(p) != Tile::Floor || base.contains(p)) {
                        legal = false;
                        break;
                    }
                }
            }
            if (!legal) continue;
            // 已有建筑（任何状态）都不允许重叠。
            Building probe;
            probe.origin = origin;
            probe.width = w;
            probe.height = h;
            for (const Building& b : buildings_) {
                if (overlaps(probe, b)) {
                    legal = false;
                    break;
                }
            }
            if (!legal) continue;
            candidates.push_back(Candidate{manhattan(origin, base.center), origin});
        }
    }
    if (candidates.empty()) return std::nullopt;
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.distance != b.distance) return a.distance < b.distance;
        if (a.origin.y != b.origin.y) return a.origin.y < b.origin.y;
        return a.origin.x < b.origin.x;
    });
    return candidates.front().origin;
}

std::uint64_t BuildingField::planBuilding(BuildingType type, const Vec2& origin,
                                          const BuildingConfig& bcfg) {
    const BuildingInfo& info = buildingInfo(type);
    const std::uint64_t id = ++nextId_;  // 首座为 1；0 保留为“无建筑/未绑定”
    Building b;
    b.id = id;
    b.type = type;
    b.origin = origin;
    // 占地宽高以静态表为唯一权威（Farm 硬约束 3x3；bcfg.farmWidth/Height 也是 3，
    // 但不允许配置把 9 格 crops 撑破）。
    b.width = info.width;
    b.height = info.height;
    b.status = BuildingStatus::Planned;
    b.buildProgress = 0;
    switch (type) {
        case BuildingType::Farm: b.buildNeeded = std::max(1, bcfg.farmBuildTicks); break;
    }
    b.assignedWorkerId = 0;
    for (FarmTile& tile : b.crops) { tile.stage = CropStage::Empty; tile.growthTicks = 0; }
    buildings_.push_back(b);
    return id;
}

bool BuildingField::startConstruction(std::uint64_t id) {
    Building* b = findById(id);
    if (b == nullptr || b->status != BuildingStatus::Planned) return false;
    b->status = BuildingStatus::UnderConstruction;
    b->buildProgress = 0;
    return true;
}

bool BuildingField::advanceConstruction(std::uint64_t id, int delta) {
    Building* b = findById(id);
    if (b == nullptr || b->status != BuildingStatus::UnderConstruction) return false;
    if (delta <= 0) return false;
    const long long next = static_cast<long long>(b->buildProgress) + static_cast<long long>(delta);
    const int needed = std::max(1, b->buildNeeded);
    if (next < needed) {
        b->buildProgress = static_cast<int>(next);
        return false;
    }
    b->buildProgress = needed;
    b->status = BuildingStatus::Completed;
    for (FarmTile& tile : b->crops) { tile.stage = CropStage::Empty; tile.growthTicks = 0; }
    return true;
}

bool BuildingField::sowTile(std::uint64_t id, const Vec2& pos) {
    Building* b = findById(id);
    if (b == nullptr || b->status != BuildingStatus::Completed || b->type != BuildingType::Farm) {
        return false;
    }
    const int idx = b->tileIndex(pos);
    if (idx < 0) return false;
    FarmTile& tile = b->crops[static_cast<std::size_t>(idx)];
    if (tile.stage != CropStage::Empty) return false;
    tile.stage = CropStage::Growing;
    tile.growthTicks = 0;
    return true;
}

bool BuildingField::harvestTile(std::uint64_t id, const Vec2& pos) {
    Building* b = findById(id);
    if (b == nullptr || b->status != BuildingStatus::Completed || b->type != BuildingType::Farm) {
        return false;
    }
    const int idx = b->tileIndex(pos);
    if (idx < 0) return false;
    FarmTile& tile = b->crops[static_cast<std::size_t>(idx)];
    if (tile.stage != CropStage::Mature) return false;
    tile.stage = CropStage::Empty;
    tile.growthTicks = 0;
    return true;
}

void BuildingField::tickCrops(const BuildingConfig& bcfg) {
    const int growTicks = std::max(1, bcfg.wheatGrowTicks);
    for (Building& b : buildings_) {
        if (b.type != BuildingType::Farm || b.status != BuildingStatus::Completed) continue;
        for (FarmTile& tile : b.crops) {
            if (tile.stage != CropStage::Growing) continue;
            ++tile.growthTicks;
            if (tile.growthTicks >= growTicks) tile.stage = CropStage::Mature;
        }
    }
}

bool BuildingField::assignFarmer(std::uint64_t farmId, std::uint64_t residentId) {
    if (residentId == 0) return false;
    Building* farm = findById(farmId);
    if (farm == nullptr || farm->type != BuildingType::Farm ||
        farm->status != BuildingStatus::Completed) {
        return false;
    }
    if (farm->assignedWorkerId == residentId) return true;  // 幂等
    if (farm->assignedWorkerId != 0) return false;          // 农场已绑定其他农民
    for (const Building& b : buildings_) {
        if (b.id != farmId && b.assignedWorkerId == residentId) return false;  // 该农民已服务别的农场
    }
    farm->assignedWorkerId = residentId;
    return true;
}

bool BuildingField::unassignFarmer(std::uint64_t residentId) {
    if (residentId == 0) return false;
    bool cleared = false;
    for (Building& b : buildings_) {
        if (b.assignedWorkerId == residentId) {
            b.assignedWorkerId = 0;
            cleared = true;
        }
    }
    return cleared;
}

std::uint64_t BuildingField::findFarmByFarmer(std::uint64_t residentId) const {
    if (residentId == 0) return 0;
    for (const Building& b : buildings_) {
        if (b.type == BuildingType::Farm && b.status == BuildingStatus::Completed &&
            b.assignedWorkerId == residentId) {
            return b.id;
        }
    }
    return 0;
}

std::uint64_t BuildingField::findUnassignedCompletedFarm() const {
    for (const Building& b : buildings_) {
        if (b.type == BuildingType::Farm && b.status == BuildingStatus::Completed &&
            b.assignedWorkerId == 0) {
            return b.id;
        }
    }
    return 0;
}

int BuildingField::assignedFarmerCount() const {
    int count = 0;
    for (const Building& b : buildings_) {
        if (b.type == BuildingType::Farm && b.status == BuildingStatus::Completed &&
            b.assignedWorkerId != 0) {
            ++count;
        }
    }
    return count;
}

int BuildingField::plannedWoodRequired(const BuildingConfig& bcfg) const {
    long long total = 0;
    for (const Building& b : buildings_) {
        if (b.status == BuildingStatus::Planned) total += b.woodCost(bcfg);
    }
    if (total < 0) return 0;
    if (total > 2147483647LL) return 2147483647;
    return static_cast<int>(total);
}

bool BuildingField::hasUnderConstruction() const {
    for (const Building& b : buildings_) {
        if (b.status == BuildingStatus::UnderConstruction) return true;
    }
    return false;
}

int BuildingField::completedCount(BuildingType type) const {
    int count = 0;
    for (const Building& b : buildings_) {
        if (b.type == type && b.status == BuildingStatus::Completed) ++count;
    }
    return count;
}

int BuildingField::plannedCount(BuildingType type) const {
    int count = 0;
    for (const Building& b : buildings_) {
        if (b.type == type && b.status == BuildingStatus::Planned) ++count;
    }
    return count;
}

int BuildingField::underConstructionCount(BuildingType type) const {
    int count = 0;
    for (const Building& b : buildings_) {
        if (b.type == type && b.status == BuildingStatus::UnderConstruction) ++count;
    }
    return count;
}

bool BuildingField::hasFarmWork() const {
    for (const Building& b : buildings_) {
        if (b.type != BuildingType::Farm || b.status != BuildingStatus::Completed) continue;
        if (b.countStage(CropStage::Empty) > 0 || b.countStage(CropStage::Mature) > 0) return true;
    }
    return false;
}

bool BuildingField::hasGrowingCrops() const {
    for (const Building& b : buildings_) {
        if (b.type != BuildingType::Farm || b.status != BuildingStatus::Completed) continue;
        if (b.countStage(CropStage::Growing) > 0) return true;
    }
    return false;
}

const Building* BuildingField::findById(std::uint64_t id) const {
    if (id == 0) return nullptr;
    for (const Building& b : buildings_) {
        if (b.id == id) return &b;
    }
    return nullptr;
}

Building* BuildingField::findById(std::uint64_t id) {
    if (id == 0) return nullptr;
    for (Building& b : buildings_) {
        if (b.id == id) return &b;
    }
    return nullptr;
}

void BuildingField::mixInto(Fingerprint& fp) const {
    fp.mix(nextId_);
    fp.mix(static_cast<std::uint64_t>(buildings_.size()));
    for (const Building& b : buildings_) {
        fp.mix(b.id);
        fp.mix(static_cast<int>(b.type));
        fp.mix(b.origin.x);
        fp.mix(b.origin.y);
        fp.mix(b.width);
        fp.mix(b.height);
        fp.mix(static_cast<int>(b.status));
        fp.mix(b.buildProgress);
        fp.mix(b.buildNeeded);
        fp.mix(b.assignedWorkerId);
        for (const FarmTile& tile : b.crops) {
            fp.mix(static_cast<int>(tile.stage));
            fp.mix(tile.growthTicks);
        }
    }
}

}  // namespace tk
