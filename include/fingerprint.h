// ============================================================================
// fingerprint.h —— 滚动状态指纹
// ----------------------------------------------------------------------------
// 【它是干什么的】
// 把「这一刻世界的全部状态」压成一个 64 位数。同一颗种子 + 同一串输入，
// 从头跑到尾必须得到同一个指纹；对不上，就说明有隐藏状态漏在外面
// （比如某个没进指纹的计数器、或者某处读了系统时间）。
//
// 这是「加完新规则重跑旧存档、直接对比新规则改变了什么」的前提条件：
// 有了指纹，你不用盯着几百帧画面看，只要比 16 个十六进制字符。
//
// 【为什么用 FNV-1a 这种土办法】
// 故意的。它不是密码学哈希，但：
//   * 极短，能手写进注释里给对面的人看；
//   * 顺序敏感、字节敏感 —— 状态里任何一个 int 变了，结果就完全不同；
//   * 没有随机化种子，同一个输入永远同一个输出（std::hash 不保证这点！）。
//
// 【C++ 知识点】
//   * unsigned long long 字面量后缀 ull；
//   * 无符号整数溢出是**定义良好**的回绕（有符号溢出才是 UB）——
//     这是哈希函数必须用无符号类型的原因；
//   * inline 函数放在头文件里，多个 .cpp 包含也不会重复定义符号。
// ============================================================================
#pragma once

#include <cstdint>
#include <string>

namespace tk {

class Fingerprint {
public:
    // FNV-1a 的 64 位偏移基数与质数
    static constexpr std::uint64_t kOffsetBasis = 0xcbf29ce484222325ull;
    static constexpr std::uint64_t kPrime = 0x100000001b3ull;

    // 重启一个新的指纹（换一局游戏时用）
    void reset() { hash_ = kOffsetBasis; }

    // 把一个 64 位数折进去。
    // 逐字节异或再乘质数 —— 不能直接 hash_ ^= value，那样会丢掉字节顺序，
    // 比如 (x=1,y=0) 和 (x=0,y=1) 打平成一个数就撞了。
    void mix(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            hash_ ^= (value >> (i * 8)) & 0xFFull;
            hash_ *= kPrime;
        }
    }

    // 重载 int 版本：负数要先转成有符号再转无符号，
    // 直接 static_cast<uint64_t>(-1) 会得到 0xFFFF...，虽然也唯一但不好读。
    void mix(int value) { mix(static_cast<std::uint64_t>(static_cast<std::int64_t>(value))); }

    std::uint64_t value() const { return hash_; }

    // 16 个十六进制字符，方便打日志和肉眼比对
    std::string hex() const;

private:
    std::uint64_t hash_ = kOffsetBasis;
};

}  // namespace tk
