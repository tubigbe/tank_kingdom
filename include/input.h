// ============================================================================
// input.h —— 键盘输入：玩家是**缸外的手**，不是地图上的角色
// ----------------------------------------------------------------------------
// 【和上一版的区别】
// 上一版读的是方向键 —— 玩家操控一个角色走来走去。
// 这一版读的是"神谕命令"：调难度、催生产、变速、暂停。
//
// 玩家**不能**直接命令某个居民去砍树、不能凭空给它加资源。
// 因为这款游戏的全部乐趣就是"看它自己怎么应对" ——
// 一旦手能伸进王国的脑子里，"观察自治系统"就变成"我自己在玩"了。
//
// 【两种输入源，同一个接口】
//   1. 真实键盘：Windows 用 <conio.h>，无缓冲、无需回车
//   2. 脚本输入：一串字符，一次 poll 消耗一个
//
// 第二种不是测试专用 hack，它是**无头驱动器**：
// 让整个世界在没有终端、没有人按键的情况下被一帧一帧推着跑。
// 有了它才能"跑 200 tick，断言伐木工确实砍倒了一棵树并上交了木材"。
// 这类断言不写，你每次改代码就得手动验一遍 —— 第三天就不想验了。
// ============================================================================
#pragma once

#include <cstddef>
#include <string>

namespace tk {

// 一帧的输入快照
struct InputState {
    bool quit = false;         // Q / ESC
    bool restart = false;      // R
    bool togglePause = false;  // 空格
    bool speedUp = false;      // ]
    bool speedDown = false;    // [
    bool demandWood = false;   // 1 / W —— 王国层注入"缺木头"
    bool demandStop = false;   // 2 / S —— 王国层注入"不缺了"
    bool any = false;          // 本帧是否按过键
};

class Input {
public:
    // 切换到脚本模式。脚本用完后 poll() 会一直返回 quit=true ——
    // 这样自动化跑完能自己退出，不需要外部再补一个超时。
    void useScript(const std::string& script);
    bool scriptMode() const { return scriptMode_; }

    // 读走本帧所有待处理按键，返回一个快照。
    // 是"排空式"的：一次把缓冲里的键全读掉，只保留每种意图的第一次出现。
    // 否则按住不放时，操作系统的按键重复会让命令被执行很多次。
    InputState poll();

private:
    bool keyAvailable() const;
    int readKey() const;

    bool scriptMode_ = false;
    std::string script_;
    std::size_t scriptCursor_ = 0;
};

}  // namespace tk
