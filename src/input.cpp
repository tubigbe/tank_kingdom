// ============================================================================
// input.cpp
// ----------------------------------------------------------------------------
// 脚本字符约定（同时也是 --script 的语法）：
//   w a s d / W A S D   上左下右
//   r                   重开一局
//   空格                暂停/继续
//   q / Q               退出
//   .                   空等一帧（用来给移动冷却留时间）
//   其它字符            当作空帧，方便写 "--script .w..." 这种
// ============================================================================
#include "input.h"

#include <vector>

#ifdef _WIN32
#include <conio.h>
#else
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace tk {
namespace {

// Windows 方向键是"两字节序列"：先读到一个 0 或 224，再读到的才是真正的键码。
// 这几个是方向键第二字节的取值。
constexpr int kExtUp = 72;
constexpr int kExtDown = 80;
constexpr int kExtLeft = 75;
constexpr int kExtRight = 77;

}  // namespace

void Input::useScript(const std::string& script) {
    scriptMode_ = true;
    script_ = script;
    scriptCursor_ = 0;
}

bool Input::keyAvailable() const {
#ifdef _WIN32
    return ::_kbhit() != 0;  // 非阻塞：有按键返回非 0，没有立刻返回 0
#else
    // POSIX 侧没有等价的 _kbhit，用 select 做零超时探测
    fd_set set;
    FD_ZERO(&set);
    FD_SET(STDIN_FILENO, &set);
    timeval tv{0, 0};
    return ::select(STDIN_FILENO + 1, &set, nullptr, nullptr, &tv) > 0;
#endif
}

int Input::readKey() const {
#ifdef _WIN32
    return ::_getch();  // 无缓冲、不回显
#else
    return ::getchar();
#endif
}

InputState Input::poll() {
    InputState state;

    // -----------------------------------------------------------------------
    // 脚本模式：一帧消费一个字符
    // -----------------------------------------------------------------------
    if (scriptMode_) {
        if (scriptCursor_ >= script_.size()) {
            state.quit = true;  // 脚本跑完 = 自动退出
            return state;
        }

        const char ch = script_[scriptCursor_++];
        state.any = true;
        switch (ch) {
            case 'w': case 'W': case 'k': state.move = Direction::Up; break;
            case 's': case 'S': case 'j': state.move = Direction::Down; break;
            case 'a': case 'A': case 'h': state.move = Direction::Left; break;
            case 'd': case 'D': case 'l': state.move = Direction::Right; break;
            case 'r': case 'R': state.restart = true; break;
            case ' ': state.togglePause = true; break;
            case '.': state.any = false; break;  // 显式空帧
            case 'q': case 'Q': state.quit = true; break;
            default: state.any = false; break;   // 未知字符也当空帧
        }
        return state;
    }

    // -----------------------------------------------------------------------
    // 真实键盘：排空缓冲区
    //
    // guard 是防御性的：万一某个终端一直报"有按键"却读不出东西，
    // 没有上限就是死循环。这类"和外设打交道的地方都要有次数上限"。
    // -----------------------------------------------------------------------
    int guard = 0;
    while (keyAvailable() && guard++ < 64) {
        int ch = readKey();
        state.any = true;

        // --- 方向键（conio 的两字节形式）---
        if (ch == 0 || ch == 224) {
            if (!keyAvailable()) break;  // 序列被截断了，忽略
            const int ext = readKey();
            if (state.move == Direction::None) {
                switch (ext) {
                    case kExtUp:    state.move = Direction::Up; break;
                    case kExtDown:  state.move = Direction::Down; break;
                    case kExtLeft:  state.move = Direction::Left; break;
                    case kExtRight: state.move = Direction::Right; break;
                    default: break;
                }
            }
            continue;
        }

        // --- 方向键（VT 形式：ESC [ A/B/C/D）---
        // 有些终端（或开了 VT 输入模式时）方向键是这种发法，一并兼容。
        if (ch == 27) {
            std::vector<int> tail;
            while (keyAvailable() && tail.size() < 3) tail.push_back(readKey());

            if (tail.size() >= 2 && (tail[0] == '[' || tail[0] == 'O')) {
                if (state.move == Direction::None) {
                    switch (tail[1]) {
                        case 'A': state.move = Direction::Up; break;
                        case 'B': state.move = Direction::Down; break;
                        case 'C': state.move = Direction::Right; break;
                        case 'D': state.move = Direction::Left; break;
                        default: break;
                    }
                }
                continue;
            }
            state.quit = true;  // 后面没跟着东西，那就是单独按了 ESC → 退出
            continue;
        }

        // --- 普通字符键 ---
        // 注意每个方向都判了 "if (state.move == Direction::None)"：
        // 一帧内同时按下两个方向时，以先按下的为准，
        // 否则会出现"按着 A 再按 D，角色左右横跳"。
        switch (ch) {
            case 'w': case 'W': if (state.move == Direction::None) state.move = Direction::Up; break;
            case 's': case 'S': if (state.move == Direction::None) state.move = Direction::Down; break;
            case 'a': case 'A': if (state.move == Direction::None) state.move = Direction::Left; break;
            case 'd': case 'D': if (state.move == Direction::None) state.move = Direction::Right; break;
            case 'r': case 'R': state.restart = true; break;
            case ' ': state.togglePause = true; break;
            case 'q': case 'Q': state.quit = true; break;
            default: break;
        }
    }
    return state;
}

}  // namespace tk
