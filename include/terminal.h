// ============================================================================
// terminal.h —— 终端底层：VT 序列开关、光标、窗口尺寸、无缓冲输出
// ----------------------------------------------------------------------------
// 【这个文件存在的唯一理由：把平台差异关进一个笼子】
// 整个项目里只有这里出现 #ifdef _WIN32。想移植到 Linux / macOS，
// 只需要改这一个 .cpp，上面所有代码一行都不用动。
//
// 如果让 #ifdef 散到 renderer、input、main 里，移植就变成了"全项目搜 _WIN32"，
// 那是必然漏的。规矩：**平台相关的代码只允许出现在 platform 层**。
//
// 【ConsoleSession：一个 RAII 的例子】
// 进游戏时要改控制台状态（开 VT 序列、切 UTF-8 代码页、藏光标），
// 退出时必须改回去。手写"进的时候存、出的时候恢复"有三个坑：
//   * 中途 return / break 出去，恢复代码被跳过；
//   * 抛异常出去，同样被跳过；
//   * 以后加了第二个出口，忘了写恢复。
//
// RAII（Resource Acquisition Is Initialization）用构造函数拿资源、
// 析构函数还资源，靠的是"C++ 保证栈对象离开作用域一定析构"，
// 无论怎么离开都算数。这是 C++ 最核心的一个惯用法，比手写 try/finally 可靠。
//
// 【C++ 知识点】
//   * = delete 显式禁用拷贝：这类"持有全局资源"的对象绝不该被拷贝，
//     否则会析构两次（一次真的、一次假的），第二次把已经恢复好的状态又改回去。
//   * 析构函数不该抛异常（C++11 起默认 noexcept），否则在栈展开过程中
//     抛第二个异常会直接 std::terminate。
// ============================================================================
#pragma once

#include <string>
#include <string_view>

namespace tk {
namespace terminal {

struct Size {
    int columns = 80;  // 一行能放多少个字符
    int rows = 25;     // 一屏有几行
};

// Windows: 打开 ENABLE_VIRTUAL_TERMINAL_PROCESSING（让 conhost 认 ANSI 转义）
//          并把输出代码页设为 UTF-8（让中文提示不乱码）
void enableAnsi();

// 控制台输入/输出代码页的读取与恢复（非 Windows / 非控制台时返回 -1）
int outputCodePage();
void setOutputCodePage(int codePage);

void hideCursor();
void showCursor();
void clearScreen();

// 当前终端窗口大小。拿不到时（例如输出被重定向到文件）返回一个默认值。
// 注意取的是"窗口"大小而不是"缓冲区"大小 —— 后者在 Windows 上可能是 9999 行。
Size size();

// 输出是否连接着真正的终端。被重定向到文件时返回 false。
bool isTty();

// 原始键盘查询/读取：平台相关实现（conio / select / getchar）全部隔离在本层。
// 按键到 InputState 的映射仍由上层 input.cpp 负责。
bool keyAvailable();
int readKey();

// ---------------------------------------------------------------------------
// 一段 UTF-8 文本在终端里占几个**字符列**。
//
// ⚠ 这是终端 UI 里最容易写错的地方，而且写错了不报错：
//   **「长度」有两种。**
//     * 字节数   std::string::size() —— 一个中文是 3
//     * 字符数   解码之后有几个码点 —— 一个中文是 1
//     * 显示宽度 终端实际占几列   —— 一个中文是 **2**，ASCII 是 1
//
//   排版必须用**显示宽度**。用字节数的话，中文一多，"已用宽度"就被高估，
//   自动补空格会提前收手，右边框整排往左缩 —— 画面看起来是斜的，
//   但没有任何报错、没有任何断言失败（除非断言量的是宽度而不是字节数）。
//
//   本项目真的踩过这个坑：三层面板一加中文，方框立刻变成梯形。
// ---------------------------------------------------------------------------
int displayWidth(std::string_view text);

// 一次性把整帧写出去。
// 比逐段 std::cout << 快得多，而且明显更不容易闪 ——
// 分多次写时，终端会在两次写之间刷新，观众就看到半张画面。
void write(const std::string& text);

// ---------------------------------------------------------------------------
// 控制台会话（RAII）
//
//   { ConsoleSession session(interactive);  // 进：开 VT、切 UTF-8、藏光标
//     ... 玩游戏 ...
//   }                                       // 出：恢复代码页、显示光标
//
// 只要它离开作用域，状态一定被恢复 —— 提前 return 也照样。
// ---------------------------------------------------------------------------
class ConsoleSession {
public:
    explicit ConsoleSession(bool interactive);
    ~ConsoleSession();

    // 禁止拷贝：见文件头的说明
    ConsoleSession(const ConsoleSession&) = delete;
    ConsoleSession& operator=(const ConsoleSession&) = delete;

private:
    int savedCodePage_ = -1;
    bool cursorHidden_ = false;
};

}  // namespace terminal
}  // namespace tk
