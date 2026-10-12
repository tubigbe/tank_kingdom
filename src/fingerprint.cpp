// fingerprint.cpp
#include "fingerprint.h"

#include <cstdio>

namespace tk {

std::string Fingerprint::hex() const {
    // 手写十六进制而不是用 std::ostringstream：
    // 后者要构造流对象、可能有 locale 开销，这里是要每帧调的。
    static const char kDigits[] = "0123456789abcdef";

    std::string out(16, '0');
    for (int i = 0; i < 16; ++i) {
        // 从最高位那一组开始取：第 i 个字符对应从高到低第 (15 - i) 组 4 bit
        const int shift = (15 - i) * 4;
        out[static_cast<std::size_t>(i)] = kDigits[(hash_ >> shift) & 0xFull];
    }
    return out;
}

}  // namespace tk
