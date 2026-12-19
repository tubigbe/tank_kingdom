// ============================================================================
// rng.h —— 全游戏唯一的随机源
// ----------------------------------------------------------------------------
// 【为什么要有这个文件】
// 这一个类是我们自己包的一层，不直接用 std::mt19937，理由有三条：
//
//   1. 确定性要求「整个程序只有一个种子化随机源」。
//      随机源一多，复现一局游戏就需要把每个源的种子都记下来，迟早会漏。
//      包装成 Rng 之后，想拿随机数就必须持有唯一的那个对象，写错编译不过。
//
//   2. 标准库的 std::uniform_int_distribution / std::shuffle **具体输出值
//      是实现自定的**（标准只保证分布正确，不保证同一个种子在不同标准库上
//      吐同一串数）。做可复现仿真时这是坑：换台机器、换个编译器，同一存档
//      就漂了。所以下面 range() 和 shuffle() 都是自己写的，
//      只用 std::mt19937 本身 —— 而 mt19937 的算法是标准逐位钉死的。
//      这样整局游戏可以做到跨编译器逐位一致。
//
//   3. 顺手记下「一共抽了多少次随机数」。这个计数会进状态指纹：
//      两次跑如果世界状态一样但抽样次数不同，说明某处多抽/少抽了，
//      而这类 bug 往往要几百 tick 之后才表现为行为分叉。
//
// 【C++ 知识点】
//   * explicit 构造函数：阻止 int 隐式转换成 Rng，避免 fn(42) 这种手滑。
//   * 成员初始化列表 + 类内默认成员初始化器（draws_ = 0）。
//   * 模板成员函数写在头文件里（shuffle）—— 模板定义必须对使用点可见。
// ============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <random>
#include <utility>
#include <vector>

namespace tk {

class Rng {
public:
    // explicit：不接受 Rng r = 42; 这种隐式转换
    explicit Rng(std::uint32_t seed) : engine_(seed), seed_(seed) {}

    // 闭区间 [lo, hi] 上的均匀整数。
    // 用「拒绝采样」消掉取模偏差：如果直接写 lo + engine() % span，
    // 当 span 不能整除 2^32 时，靠前的几个值被抽中的概率会略高一点点。
    // 偏差极小，但仿真里任何非均匀都可能被后续逻辑放大。
    int range(int lo, int hi) {
        if (hi <= lo) return lo;
        const std::uint32_t span = static_cast<std::uint32_t>(hi - lo) + 1u;

        // bucket * span 是 2^32 以内最大的 span 的整数倍；
        // 落在 [bucket*span, 2^32) 这段「尾巴」上的样本丢弃重抽，保证无偏。
        const std::uint32_t bucket = 0xFFFFFFFFu / span;
        const std::uint32_t limit = bucket * span;

        std::uint32_t raw = nextRaw();
        while (raw >= limit) raw = nextRaw();

        return lo + static_cast<int>(raw / bucket);
    }

    // 从 [0, count) 里均匀取一个下标。count 为 0 时返回 0（调用方要自己保证非空）。
    std::size_t pick(std::size_t count) {
        if (count <= 1) return 0;
        return static_cast<std::size_t>(range(0, static_cast<int>(count) - 1));
    }

    // 原地洗牌：Fisher-Yates。
    // 不用 std::shuffle 的理由见文件头第 2 条（输出值实现自定）。
    // 这是模板成员函数，所以定义必须放在头文件里，不能挪到 .cpp。
    template <typename T>
    void shuffle(std::vector<T>& items) {
        if (items.size() < 2) return;
        for (std::size_t i = items.size() - 1; i > 0; --i) {
            const std::size_t j = pick(i + 1);  // j ∈ [0, i]
            std::swap(items[i], items[j]);      // std::swap 在 <utility>
        }
    }

    // 一共从底层引擎取了多少个数。用于确定性自检，不参与游戏逻辑。
    std::uint64_t draws() const { return draws_; }

    // 复现一局时把种子打出来用
    std::uint32_t seed() const { return seed_; }

private:
    // 每取一个原始 32 位数就 +1，这样「抽样次数」是精确的
    std::uint32_t nextRaw() {
        ++draws_;
        return engine_();
    }

    std::mt19937 engine_;        // 标准钉死的算法，跨平台一致
    std::uint32_t seed_ = 0;     // 留一份种子，方便直接打印/存档
    std::uint64_t draws_ = 0;    // 累计抽样次数 → 进状态指纹
};

}  // namespace tk
