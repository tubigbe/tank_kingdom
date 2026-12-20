// ============================================================================
// claim.cpp —— 通用群体资源独占认领表实现（确定性 std::map）
// ============================================================================
#include "claim.h"

#include "fingerprint.h"

namespace tk {

bool TargetClaimTable::isClaimed(const TargetKey& key) const {
    return ownerOf(key) != 0;  // 表内值恒非 0（claim 拒绝 owner=0）
}

bool TargetClaimTable::claim(const TargetKey& key, OwnerId owner) {
    if (owner == 0) return false;
    const auto existing = claims_.find(key);
    if (existing != claims_.end()) {
        // 已被认领：同一 owner 幂等成功；其他任何 owner 一律拒绝（严格独占）。
        return existing->second == owner;
    }
    // 一个所有者同时只持有一个目标：先释放它自己的旧锁。
    releaseByOwner(owner);
    claims_.emplace(key, owner);
    return true;
}

bool TargetClaimTable::release(const TargetKey& key) {
    return claims_.erase(key) > 0;
}

bool TargetClaimTable::releaseByOwner(OwnerId owner) {
    if (owner == 0) return false;
    bool released = false;
    for (auto it = claims_.begin(); it != claims_.end();) {
        if (it->second == owner) {
            it = claims_.erase(it);
            released = true;
        } else {
            ++it;
        }
    }
    return released;
}

OwnerId TargetClaimTable::ownerOf(const TargetKey& key) const {
    const auto it = claims_.find(key);
    return it == claims_.end() ? 0 : it->second;
}

void TargetClaimTable::clear() { claims_.clear(); }

void TargetClaimTable::mixInto(Fingerprint& fp) const {
    fp.mix(static_cast<std::uint64_t>(claims_.size()));
    for (const auto& entry : claims_) {
        fp.mix(static_cast<int>(entry.first.kind));
        fp.mix(entry.first.entityId);
        fp.mix(entry.first.tile.x);
        fp.mix(entry.first.tile.y);
        fp.mix(entry.second);
    }
}

}  // namespace tk
