// ============================================================================
// claim.h —— 通用群体资源独占认领表（TargetClaimTable / ClaimRegistry）
// ----------------------------------------------------------------------------
// 三类目标统一用一种键：
//   * WorldEntity：树/牛/羊/鸡等世界实体，按确定性唯一 EntityId 索引（动物移动不脱锁）
//   * OreTile    ：铁矿脉格，按 Vec2 坐标索引
//   * Building   ：建筑（Round 2：工匠独占认领 UnderConstruction 工地），按建筑 id 索引
//
// 严格独占不变量：
//   一个目标只要在表里被某 owner 认领，其他任何 owner 的 claim() 都失败，
//   查询者也必须用 ownerOf()/isClaimed() 先避开；没有"最后一棵可以共用"的例外。
//   同一 owner 重复认领同一目标幂等；owner 改认领其它目标时先释放自己的旧锁。
//   ownerId=0 保留为"无人认领"。
//
// 认领表是共享行为状态：变更发生在只读决策段（个体规划目标时），
// 释放发生在完成/离开 Work/目标失效时；全部条目按 key 有序进指纹。
// ============================================================================
#pragma once

#include <cstdint>
#include <map>

#include "vec2.h"

namespace tk {

class Fingerprint;

using EntityId = std::uint64_t;
using OwnerId = std::uint64_t;

enum class TargetKind { WorldEntity, OreTile, Building };

struct TargetKey {
    TargetKind kind = TargetKind::WorldEntity;
    EntityId entityId = 0;  // kind==WorldEntity 时为实体 id；kind==Building 时为建筑 id（buildingId）
    Vec2 tile{};            // kind==OreTile 时使用

    static TargetKey entity(EntityId id) {
        TargetKey key;
        key.kind = TargetKind::WorldEntity;
        key.entityId = id;
        return key;
    }
    static TargetKey ore(const Vec2& p) {
        TargetKey key;
        key.kind = TargetKind::OreTile;
        key.tile = p;
        return key;
    }
    static TargetKey building(EntityId buildingId) {
        TargetKey key;
        key.kind = TargetKind::Building;
        key.entityId = buildingId;
        return key;
    }

    bool operator==(const TargetKey& other) const {
        if (kind != other.kind) return false;
        // OreTile 只有 tile 有意义；WorldEntity 与 Building 都只用 entityId，tile 恒零。
        return entityId == other.entityId && tile == other.tile;
    }
    bool operator<(const TargetKey& other) const {
        if (kind != other.kind) return static_cast<int>(kind) < static_cast<int>(other.kind);
        if (kind != TargetKind::OreTile) return entityId < other.entityId;
        if (tile.y != other.tile.y) return tile.y < other.tile.y;
        return tile.x < other.tile.x;
    }
};

class TargetClaimTable {
public:
    bool isClaimed(const TargetKey& key) const;
    bool claim(const TargetKey& key, OwnerId owner);
    bool release(const TargetKey& key);
    bool releaseByOwner(OwnerId owner);
    OwnerId ownerOf(const TargetKey& key) const;  // 0 = 未认领
    void clear();
    std::size_t size() const { return claims_.size(); }
    const std::map<TargetKey, OwnerId>& entries() const { return claims_; }

    // 全部条目按 key 升序（std::map）混入 size/key/owner，确定性。
    void mixInto(Fingerprint& fp) const;

private:
    std::map<TargetKey, OwnerId> claims_;
};

// 别名：提示词里的两种叫法都可用。
using ClaimRegistry = TargetClaimTable;

}  // namespace tk
