// ============================================================================
// input.h —— 键盘输入
// ----------------------------------------------------------------------------
// 【两种输入源，同一个接口】
//   1. 真实键盘：Windows 用 <conio.h> 的 _kbhit / _getch（无缓冲、无需回车）
//   2. 脚本输入：一串字符，一次 poll 消耗一个
//
// 脚本输入不是"测试专用 hack"，它是**无头驱动器**：让整个游戏可以在没有
// 终端、没有人按键的情况下被一帧一帧推着跑。有了它，才能：
//   * 自动化跑完整局，验证通关路径；
//   * 同一个种子 + 同一串按键跑两遍，比对状态指纹是否一致（确定性自检）。
//
// 这是从另一个项目学来的最重要的一条工程方法：**给程序留一个"能被程序驱动"
// 的入口**，否则所有验证都只能靠人眼看，而人眼看不了几百帧。
//
// 【设计要点：为什么 poll() 是"排空式"而不是"读一个键"】
// 真实键盘按住不放时，操作系统会以每秒几十次的速度重复产生按键事件。
// 如果每帧只读一个键，输入会积压，松开按键后角色还会继续走好几格。
// 所以 poll() 一次把缓冲里的按键全部读掉，只保留第一个方向 ——
// 移动节奏完全由游戏自己的 moveCooldown 控制，不受系统按键重复率影响。
// ============================================================================
#pragma once

#include <cstddef>
#include <string>

#include "vec2.h"

namespace tk {

// 一帧的输入快照。用结构体而不是多个返回值，
// 以后加键（比如"放下物品"）不用改所有调用点。
struct InputState {
    Direction move = Direction::None;  // 本帧想走的方向（没有就是 None）
    bool quit = false;                 // Q / ESC
    bool restart = false;              // R
    bool togglePause = false;          // 空格
    bool any = false;                  // 本帧是否按过键（用于"按任意键继续"）
};

class Input {
public:
    // 切换到脚本模式。脚本里的字符含义见 input.cpp 的 poll()。
    // 脚本用完后 poll() 会一直返回 quit=true —— 这样自动化跑完能自己退出，
    // 不需要外部再补一个超时。
    void useScript(const std::string& script);
    bool scriptMode() const { return scriptMode_; }

    // 读走本帧所有待处理按键，返回一个输入快照。
    InputState poll();

private:
    bool keyAvailable() const;
    int readKey() const;

    bool scriptMode_ = false;
    std::string script_;
    std::size_t scriptCursor_ = 0;
};

}  // namespace tk
