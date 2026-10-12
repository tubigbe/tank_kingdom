// ============================================================================
// color.h —— 终端 16 色（ANSI SGR 转义序列）
// ----------------------------------------------------------------------------
// 【为什么只用 16 色，不用 256 色 / RGB】
// 兼容性。256 色序列 \x1b[38;5;196m 在 Windows Terminal / VS Code 里没问题，
// 但老 conhost、某些 SSH 客户端、以及被重定向到文件后的日志阅读器上不一定认。
// 16 色是 1981 年就定下来的东西，哪都认。
//
// 想更精细的颜色，改 ansiFg 一个函数即可，调用方一行都不用动 ——
// 这就是"把平台细节关在一个文件里"的好处。
//
// 【C++ 知识点】
//   * constexpr：编译期就能算出来的常量，可以放进数组大小、模板参数里。
//   * 返回 const char* 而不是 std::string：这些是字符串字面量，
//     存在静态存储区、生命周期是整个程序，返回指针零开销、零分配。
//     如果返回 std::string，每个格子渲染都要构造/析构一次字符串。
//   * switch 里每个 case 都 return，末尾再兜一个 return ——
//     否则编译器会警告"并非所有控制路径都有返回值"。
// ============================================================================
#pragma once

namespace tk {

enum class Color {
    Default = 0,  // 用终端自己的默认前景色
    Black,
    Red,
    Green,
    Yellow,
    Blue,
    Magenta,
    Cyan,
    White,
    BrightBlack,  // 这 8 个是"亮色"，本项目用它们代替粗体
    BrightRed,
    BrightGreen,
    BrightYellow,
    BrightBlue,
    BrightMagenta,
    BrightCyan,
    BrightWhite,
};

// 返回该颜色的 ANSI 转义序列字面量。
//
// 宏只在这个函数体里有效（#undef 收尾）。用宏是为了让 16 行 switch
// 保持一行一个、肉眼可扫；手写 16 遍 "\x1b[3Xm" 太容易写错一个数字。
inline const char* ansiFg(Color c) {
#define TK_CASE(name, code) case Color::name: return "\x1b[" #code "m"
    switch (c) {
        TK_CASE(Black, 30);
        TK_CASE(Red, 31);
        TK_CASE(Green, 32);
        TK_CASE(Yellow, 33);
        TK_CASE(Blue, 34);
        TK_CASE(Magenta, 35);
        TK_CASE(Cyan, 36);
        TK_CASE(White, 37);
        TK_CASE(BrightBlack, 90);
        TK_CASE(BrightRed, 91);
        TK_CASE(BrightGreen, 92);
        TK_CASE(BrightYellow, 93);
        TK_CASE(BrightBlue, 94);
        TK_CASE(BrightMagenta, 95);
        TK_CASE(BrightCyan, 96);
        TK_CASE(BrightWhite, 97);
        case Color::Default: break;
    }
#undef TK_CASE
    return "\x1b[39m";  // 39 = 恢复默认前景色
}

// 恢复默认：颜色、背景、粗体等下划线全部清掉。
// 注意它和 ansiFg(Default) 不是一回事：
//   39m 只改前景色；0m 是全部重置。
inline const char* ansiReset() { return "\x1b[0m"; }

}  // namespace tk
