// ============================================================================
// player.h —— 玩家：只管自己的状态，以及"这一步能不能迈出去"
// ----------------------------------------------------------------------------
// 【职责边界】
// Player 不知道键盘、不知道 NPC、不知道输赢。它只回答：
//     "我现在在哪？" / "我还有多少血？" / "往那个方向能走吗？"
//
// 谁在按键、撞到 NPC 扣多少血、血空了算不算输 —— 都是 main.cpp 的规则，
// 不属于玩家这个"数据+能力"单元。这样拆的好处是 Player 可以脱离
// 输入系统和渲染系统单独测（tools/verify.cpp 里就测了 tryMove 撞墙）。
//
// 【C++ 知识点】
//   * 两个构造函数：默认构造 + 带参构造。默认构造是给
//     "Game 对象先建出来、稍后再赋值"这种场景用的（见 main.cpp 的 startNewGame）。
//   * 成员函数末尾的 const（hp()、alive()）：承诺不改对象。
//     这是编译器帮你抓"只读函数里手滑改状态"的第一道防线。
//   * 所有修改器（damage/heal/addScore）都把不变式维护在内部：
//     hp_ 永远落在 [0, maxHp_] 区间里，外部不可能把它弄成负数或超过上限。
//     这叫"把不变式写在能破坏它的地方旁边"。
// ============================================================================
#pragma once

#include "vec2.h"

namespace tk {

class GameMap;  // 前置声明，理由见 item.h

class Player {
public:
    Player() = default;  // 全零状态；真正的初始化在带参构造里

    Player(const Vec2& spawn, int maxHp);

    const Vec2& position() const { return position_; }

    // 直接落位，绕过"能不能走"的检查。
    // 存在的理由是击退：NPC 撞到玩家时，玩家会被推开一格，
    // 那是外力强加位移，不是玩家自己走过去的。
    // 这类"给特定规则开后门"的接口要显式命名（setPosition 而不是 move），
    // 免得被误用在普通移动路径上。
    void setPosition(const Vec2& p) { position_ = p; }

    // 尝试朝 dir 走一格。
    //   返回 true  = 走成功了（位置已更新，步数 +1）
    //   返回 false = 被墙挡住（位置不变）
    // 调用方靠返回值决定要不要给玩家一句"前面是墙"的提示 ——
    // 判断和提示分开，Player 不需要知道怎么显示消息。
    bool tryMove(const GameMap& map, Direction dir);

    int hp() const { return hp_; }
    int maxHp() const { return maxHp_; }
    bool alive() const { return hp_ > 0; }

    void heal(int amount);
    void damage(int amount);

    int score() const { return score_; }
    void addScore(int amount) { score_ += amount > 0 ? amount : 0; }  // 只增不减

    int steps() const { return steps_; }  // 走过的总格数，HUD 和结算用

private:
    Vec2 position_{};
    int maxHp_ = 100;
    int hp_ = 100;
    int score_ = 0;
    int steps_ = 0;
};

}  // namespace tk
