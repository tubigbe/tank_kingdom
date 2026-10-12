// ============================================================================
// terminal.cpp —— 唯一允许出现 #ifdef _WIN32 的地方
// ============================================================================
#include "terminal.h"

#include <cstdio>

#ifdef _WIN32
// 这两个宏必须在 <windows.h> **之前**定义：
//   WIN32_LEAN_AND_MEAN 不包含 winsock 等一堆用不到的头，编译快很多
//   NOMINMAX 阻止 windows.h 定义 min/max 宏 —— 否则 std::min/std::max 会被
//            宏替换掉，报出一堆看不懂的错（这是 Windows C++ 的经典坑）
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace tk {
namespace terminal {
namespace {

// 拿不到真实终端尺寸时的默认值。
// 特意挑成"比游戏默认视口大一点"，这样被重定向到文件时，
// 日志里看到的仍然是完整的 40x19 视口，而不是被截断的 80x25。
constexpr int kDefaultColumns = 100;
constexpr int kDefaultRows = 30;

#ifdef _WIN32
HANDLE stdOutHandle() { return ::GetStdHandle(STD_OUTPUT_HANDLE); }
#endif

}  // namespace

void enableAnsi() {
#ifdef _WIN32
    const HANDLE h = stdOutHandle();
    if (h != INVALID_HANDLE_VALUE && h != nullptr) {
        DWORD mode = 0;
        // GetConsoleMode 在输出被重定向时会失败 —— 这是正常的，不用报错。
        if (::GetConsoleMode(h, &mode)) {
            ::SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }
    }
    ::SetConsoleOutputCP(CP_UTF8);  // 否则中文提示会显示成乱码
#endif
}

int outputCodePage() {
#ifdef _WIN32
    return static_cast<int>(::GetConsoleOutputCP());
#else
    return -1;
#endif
}

void setOutputCodePage(int codePage) {
#ifdef _WIN32
    if (codePage > 0) ::SetConsoleOutputCP(static_cast<UINT>(codePage));
#else
    (void)codePage;  // 参数没用到又不想触发 -Wunused-parameter 警告的标准写法
#endif
}

// \x1b[?25l 是 DEC 私有序列，"隐藏光标"；?25h 是显示
void hideCursor() { write("\x1b[?25l"); }
void showCursor() { write("\x1b[?25h"); }

// 2J = 清整屏，H = 光标归位（1,1）
void clearScreen() { write("\x1b[2J\x1b[H"); }

Size size() {
    Size result{kDefaultColumns, kDefaultRows};

#ifdef _WIN32
    const HANDLE h = stdOutHandle();
    if (h == INVALID_HANDLE_VALUE || h == nullptr) return result;

    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!::GetConsoleScreenBufferInfo(h, &info)) return result;  // 被重定向了

    // 用 srWindow（当前可见窗口）而不是 dwSize（整个缓冲区）：
    // Windows 终端的缓冲区高度常常是 9001 行，用它算出来的视口毫无意义。
    const int cols = info.srWindow.Right - info.srWindow.Left + 1;
    const int rows = info.srWindow.Bottom - info.srWindow.Top + 1;
    if (cols > 0) result.columns = cols;
    if (rows > 0) result.rows = rows;
#else
    winsize ws{};
    if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0) {
        if (ws.ws_col > 0) result.columns = ws.ws_col;
        if (ws.ws_row > 0) result.rows = ws.ws_row;
    }
#endif
    return result;
}

bool isTty() {
#ifdef _WIN32
    // _isatty / _fileno 是 MSVC 系的名字（下划线前缀表示"微软扩展"）
    return ::_isatty(::_fileno(stdout)) != 0;
#else
    return ::isatty(STDOUT_FILENO) != 0;
#endif
}

void write(const std::string& text) {
    if (text.empty()) return;

    // 用 fwrite 而不是 std::cout：
    //   * 不受 cout 的格式化/同步开销影响；
    //   * 和 C 的 stdout 缓冲是同一个，行为可预期。
    // flush 是必须的 —— 否则终端可能攒够一整块才刷新，画面会一顿一顿。
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
}

// ---------------------------------------------------------------------------
// ConsoleSession
// ---------------------------------------------------------------------------
ConsoleSession::ConsoleSession(bool interactive) {
    // 先存旧的代码页，退出时要还回去。
    // 不还的话，用户这个终端窗口后续的命令输出会一直是 UTF-8 ——
    // 对本来用 GBK 的窗口来说就是"玩完游戏之后别的命令全乱码"。
    savedCodePage_ = outputCodePage();

    enableAnsi();

    if (interactive) {
        hideCursor();
        cursorHidden_ = true;
    }
}

ConsoleSession::~ConsoleSession() {
    // 析构顺序和构造相反：后拿的先还。
    if (cursorHidden_) showCursor();
    setOutputCodePage(savedCodePage_);
}

}  // namespace terminal
}  // namespace tk
