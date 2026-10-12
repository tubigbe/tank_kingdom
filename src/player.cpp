// ============================================================================
// player.cpp
// ============================================================================
#include "player.h"

#include <algorithm>

#include "map.h"

namespace tk {

Player::Player(const Vec2& spawn, int maxHp)
    : position_(spawn),
      // std::max(1, ...) 保证血量上限至少是 1：
      // 如果 maxHp 是 0，hp_ 也是 0，玩家一开局就死了，而且无处可查。
      // 这类"构造时就夹住非法输入"比在下游到处判要省事得多。
      maxHp_(std::max(1, maxHp)),
      hp_(std::max(1, maxHp)) {}

bool Player::tryMove(const GameMap& map, Direction dir) {
    if (dir == Direction::None) return false;  // 没有方向就什么都不做

    const Vec2 next = position_ + toOffset(dir);
    if (!map.isWalkable(next)) return false;  // 撞墙：位置不变，步数也不加

    position_ = next;
    ++steps_;
    return true;
}

void Player::heal(int amount) {
    if (amount <= 0) return;
    // 夹在上限内：std::min 保证不会超过 maxHp_
    hp_ = std::min(maxHp_, hp_ + amount);
}

void Player::damage(int amount) {
    if (amount <= 0) return;
    // 夹在下限 0：血量不能是负数（否则 alive() 还是对的，
    // 但 HUD 上会显示 -13/100 这种奇怪数字）
    hp_ = std::max(0, hp_ - amount);
}

}  // namespace tk
