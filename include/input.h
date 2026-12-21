// ============================================================================
// input.h —— 键盘输入：玩家是缸外的手（v3）
// ----------------------------------------------------------------------------
// 1/W 催木材 | 2 催肉类 | 3 催铁矿 | 4 规划一座 3x3 农场 | 5 规划一座 2x3 树场 | 0/S 停止手动催单
// [ ] 变速（含 0.5x）| SPACE 暂停 | R 重开 | Q / ESC 退出
// 输入按 tick 注入：脚本模式一 tick 消耗一个字符，倍速只改变一帧跑几个 tick。
// ============================================================================
#pragma once

#include <cstddef>
#include <string>

namespace tk {

// 一帧 / 一 tick 的输入快照
struct InputState {
    bool quit = false;
    bool restart = false;
    bool togglePause = false;
    bool speedUp = false;
    bool speedDown = false;
    bool demandWood = false;   // 1 / w / W
    bool demandMeat = false;   // 2
    bool demandIron = false;   // 3
    bool demandFarm = false;   // 4：手动规划一座 3x3 农场（用于观测与 E2E）
    bool demandTreeFarm = false;  // 5：手动规划一座 2x3 树场（v6 Round 2：待建意向，20 木）
    bool demandStop = false;   // 0 / s / S：三项目标降为当前库存（停手动催单；自动木压/自动食物压/建筑农耕压力保留）
};

class Input {
public:
    void useScript(const std::string& script);
    bool scriptMode() const { return scriptMode_; }
    InputState poll();

private:
    bool scriptMode_ = false;
    std::string script_;
    std::size_t scriptCursor_ = 0;
};

}  // namespace tk
