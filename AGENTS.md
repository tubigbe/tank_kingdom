<!-- engineering-log hook | 请勿删改本段 -->
> **本项目受《工程日志规程》约束。**
> 工程文档在 `.dsh/logs/` 下（**只允许追加**，不得编辑、不得删除任何已有条目）。
> 凡涉及工程日志的读取、追加、备份，**必须先加载 skill：`engineering-log`**。

---

# AGENTS.md

## 项目

**TANK KINGDOM** —— C++17 终端小游戏，同时是 C++ 进阶练手项目。

来源与长期目标见 `.dsh/logs/design/项目来源与展望.md`。
它是另一个已冻结项目（`my_little_kingdom`）工程方法的落地点：
确定性三件套、无头驱动器、静默失效检查器、决策层迟滞三件套。

## 目录约定

| 路径 | 是什么 | 归谁 |
|---|---|---|
| `main.cpp` | **只做游戏编排**：主循环、输入→动作、拾取结算、接触伤害、胜负、重开 | 可改 |
| `include/` + `src/` | 游戏模块，一个模块一对 `.h`/`.cpp` | 可改 |
| `include/config.h` | 所有可调参数。**一个数只许出现一次** | 优先改这里 |
| `include/rng.h` | 唯一随机源（纯头文件） | **不要绕过它取随机数** |
| `include/terminal.h` + `src/terminal.cpp` | **唯一允许出现 `#ifdef _WIN32` 的文件** | 平台差异只加这里 |
| `tools/verify.cpp` | 自检器，69 项断言 | 加规则就加断言 |
| `tools/smoke_test.ps1` | 端到端回归 | 同上 |
| `.dsh/logs/` | 工程日志 + 设计文档（权威副本） | **只追加** |

## 几条硬纪律

1. **依赖单向**。下层不知道上层存在。`map.cpp` 里出现 `player.position()` 就算违规。
2. **只允许一个随机源**。所有随机数走 `Game::rng`（`tk::Rng`）。
   不要直接用 `std::mt19937` / `std::uniform_int_distribution` / `std::shuffle` ——
   标准不保证它们跨标准库输出一致，会破坏可复现性。
3. **逻辑不许读现实时间**。世界按固定 tick 推进；真实时间只用来决定「下一帧之前睡多久」。
   往 `updateGame()` 里加 `deltaMs` 参数等于把确定性拆掉。
4. **加状态就要加进指纹**。`fingerprintOf()` 漏字段 = 制造隐藏状态。
5. **改完必须跑**：`.\build.ps1` → `cmake --build build --target verify` → `.\tools\smoke_test.ps1`。
   全绿才算好。红了先修，别在上面加功能。
6. **改文件只用文件系统工具**，不要用 shell 管道重写源文件（中文注释会被 code page 破坏）。
   `.ps1` 文件必须带 UTF-8 BOM。

## 临时 / 调试代码清单

- `--no-npc`：调试用，不生成 NPC。不是游戏功能。
- `--turbo`：去掉帧间 sleep，世界与正常速度逐位一致。仅用于自动化。
- `--trace N`：往 stderr 打状态跟踪，不污染画面。
- `--color` / `--plain`：强制颜色开关，`--plain` 在输出被重定向时自动开启。
- `Npc::recentDecisions()`：只读的决策账本，用于调 AI。不是游戏机制。
