// ============================================================================
// terminal.cpp —— 唯一允许出现 #ifdef _WIN32 的地方
// ============================================================================
#include "terminal.h"

#include <cstdint>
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
#include <conio.h>
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <sys/select.h>
#include <unistd.h>
#endif

namespace tk {
namespace terminal {
namespace {

// 拿不到真实终端尺寸时的兜底值（100 列 x 30 行）。
// 注意：默认严格全图需要 158 列 x 52 行；重定向时若读不到窗口尺寸会退回该兜底值。
constexpr int kDefaultColumns = 100;
constexpr int kDefaultRows = 30;

#ifdef _WIN32
HANDLE stdOutHandle() { return ::GetStdHandle(STD_OUTPUT_HANDLE); }
#endif

// ---------------------------------------------------------------------------
// 东亚宽度表（Unicode East Asian Width 属性里的 Wide / Fullwidth 部分）
//
// 只列了实用的区段，没有把整个 Unicode 表搬进来 ——
// 表越大越容易抄错，而抄错一个是静默的。够用就好。
//
// ⚠ 刻意**不**把 Ambiguous（歧义宽度）算成 2。像 → ← · β 这些字符，
//   在西文终端里占 1 列、在 CJK 语系的终端里可能占 2 列 ——
//   代码里没法两边都对。**唯一的稳妥做法是别让它们出现在需要对齐的区域。**
// ---------------------------------------------------------------------------
bool isWideCodePoint(std::uint32_t cp) {
    return (cp >= 0x1100 && cp <= 0x115F) ||    // 谚文字母
           (cp >= 0x2E80 && cp <= 0x303E) ||    // 康熙部首 / CJK 符号
           (cp >= 0x3041 && cp <= 0x33FF) ||    // 假名 / 注音 / 韩文兼容 / CJK 兼容
           (cp >= 0x3400 && cp <= 0x4DBF) ||    // CJK 扩展 A
           (cp >= 0x4E00 && cp <= 0x9FFF) ||    // CJK 基本区
           (cp >= 0xA000 && cp <= 0xA4CF) ||    // 彝文
           (cp >= 0xAC00 && cp <= 0xD7A3) ||    // 韩文音节
           (cp >= 0xF900 && cp <= 0xFAFF) ||    // CJK 兼容表意文字
           (cp >= 0xFE30 && cp <= 0xFE6F) ||    // CJK 兼容形式 / 小写变体
           (cp >= 0xFF00 && cp <= 0xFF60) ||    // 全角形式
           (cp >= 0xFFE0 && cp <= 0xFFE6) ||    // 全角符号
           (cp >= 0x20000 && cp <= 0x3FFFD);    // CJK 扩展 B 及以后
}

}  // namespace

// ---------------------------------------------------------------------------
// UTF-8 解码 + 数显示宽度
//
// 这里顺便示范一次**手写 UTF-8 解码**。规则其实只有四条：
//   0xxxxxxx                                    1 字节，码点就是它自己
//   110xxxxx 10xxxxxx                           2 字节，后面每个都长这样
//   1110xxxx 10xxxxxx 10xxxxxx                  3 字节（中文都在这）
//   11110xxx 10xxxxxx 10xxxxxx 10xxxxxx         4 字节（emoji、CJK 扩展）
// 第一个字节里的 x 是码点的高位，后续字节固定以 10 开头、各贡献 6 位。
// ---------------------------------------------------------------------------
int displayWidth(std::string_view text) {
    int width = 0;
    std::size_t i = 0;

    while (i < text.size()) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        std::uint32_t codePoint = lead;
        int extraBytes = 0;

        if (lead < 0x80) {
            extraBytes = 0;
        } else if ((lead & 0xE0) == 0xC0) {
            codePoint = lead & 0x1Fu;
            extraBytes = 1;
        } else if ((lead & 0xF0) == 0xE0) {
            codePoint = lead & 0x0Fu;
            extraBytes = 2;
        } else if ((lead & 0xF8) == 0xF0) {
            codePoint = lead & 0x07u;
            extraBytes = 3;
        } else {
            ++i;  // 非法起始字节（或续字节跑到了这里）：跳过，不计数
            continue;
        }

        // 被截断的序列：直接停，免得读到字符串外面去
        if (i + static_cast<std::size_t>(extraBytes) >= text.size()) break;

        for (int k = 1; k <= extraBytes; ++k) {
            codePoint = (codePoint << 6) |
                        (static_cast<unsigned char>(text[i + static_cast<std::size_t>(k)]) & 0x3Fu);
        }
        i += static_cast<std::size_t>(extraBytes) + 1;

        width += isWideCodePoint(codePoint) ? 2 : 1;
    }

    return width;
}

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

// ---------------------------------------------------------------------------
// 原始键盘输入（仅此处出现平台分支；Input 层只做按键映射）
// ---------------------------------------------------------------------------
bool keyAvailable() {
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

int readKey() {
#ifdef _WIN32
    return ::_getch();
#else
    return ::getchar();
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
