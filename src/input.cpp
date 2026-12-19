// ============================================================================
// input.cpp
// ----------------------------------------------------------------------------
// 脚本字符约定（同时也是 --script 的语法）：
//   1 / w     王国注入"缺木材"（木材目标 + 一批）
//   2         王国注入"缺肉"（肉类目标 + 一批）
//   3         王国注入"缺铁矿"（铁矿目标 + 一批）
//   0 / S / s 全部停工（三项目标=当前库存，三压力归零）
//   [ / ]     减速 / 加速（[ 从 1x 可降到 0.5x）
//   空格      暂停 / 继续
//   r         重开
//   q         退出
//   .         空等一帧
//
// 为什么 'w' 也能当命令：脚本可读性。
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

// Windows 方向键是"两字节序列"：先读到 0 或 224，再读到的才是真正的键码。
// 这一版不用方向键了，但**要把它认出来并丢掉** ——
// 否则用户手贱按一下方向键，会往输入流里塞进一个值 0，被当成未知字符。
// 这类"没用的输入也要显式处理"的习惯，能省掉很多莫名其妙的 bug。
constexpr int kExtPrefix1 = 0;
constexpr int kExtPrefix2 = 224;

}  // namespace

void Input::useScript(const std::string& script) {
    scriptMode_ = true;
    script_ = script;
    scriptCursor_ = 0;
}

bool Input::keyAvailable() const {
#ifdef _WIN32
    return ::_kbhit() != 0;
#else
    fd_set set;
    FD_ZERO(&set);
    FD_SET(STDIN_FILENO, &set);
    timeval tv{0, 0};
    return ::select(STDIN_FILENO + 1, &set, nullptr, nullptr, &tv) > 0;
#endif
}

int Input::readKey() const {
#ifdef _WIN32
    return ::_getch();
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
            case '1': case 'w': case 'W': state.demandWood = true; break;
            case '2': state.demandMeat = true; break;
            case '3': state.demandIron = true; break;
            case '0': case 's': case 'S': state.demandStop = true; break;
            case '[': case '{': state.speedDown = true; break;
            case ']': case '}': state.speedUp = true; break;
            case ' ': state.togglePause = true; break;
            case 'r': case 'R': state.restart = true; break;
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
    // 没有上限就是死循环。和外设打交道的地方都要有次数上限。
    // -----------------------------------------------------------------------
    int guard = 0;
    while (keyAvailable() && guard++ < 64) {
        const int ch = readKey();
        state.any = true;

        // 扩展键（方向键、F1..F12）：读掉第二个字节，整对丢掉。
        if (ch == kExtPrefix1 || ch == kExtPrefix2) {
            if (keyAvailable()) readKey();
            continue;
        }

        // ESC 开头的序列：可能是方向键，也可能是单独一个 ESC（= 退出）
        if (ch == 27) {
            std::vector<int> tail;
            while (keyAvailable() && tail.size() < 3) tail.push_back(readKey());
            if (tail.empty()) state.quit = true;  // 后面没跟着东西，那就是单独按了 ESC
            continue;                             // 是序列就整段丢掉
        }

        switch (ch) {
            case '1': case 'w': case 'W': state.demandWood = true; break;
            case '2': state.demandMeat = true; break;
            case '3': state.demandIron = true; break;
            case '0': case 's': case 'S': state.demandStop = true; break;
            case '[': case '{': state.speedDown = true; break;
            case ']': case '}': state.speedUp = true; break;
            case ' ': state.togglePause = true; break;
            case 'r': case 'R': state.restart = true; break;
            case 'q': case 'Q': state.quit = true; break;
            default: break;
        }
    }
    return state;
}

}  // namespace tk
