# TANK KINGDOM

> **当前已落地口径：v5.1 观测台改版与农场施工（2026-12-20，已在 `master` 基线 `48816d1` 工作区实现并实测通过）**
> - 开局不预置农场、不免费送耕地；`--auto-economy` 与按键 `4` 只先登记**待建农场意向**（每个占额、预留独立 3×3 选址并计入建造木压），攒够木料后在 ⑥-1b **真正扣 6 木的同刻**才生成在建农场并开工。
> - 工匠修农场必须到 3×3 中心 `origin+(1,1)`，走到才读条；农场工期 `20 -> 8 tick`，与住房同源默认基准；**住房站位行为未改**。
> - 右栏统一 50 行 × 内宽 54 王国观测台：木/食物/铁三压力的真实来源拆分（压力点最大余数拆账，合计恒等总压）；三群体人数+均饱食度与五工种动态人数；末尾王国规划、当前决策/理由/候选、奖励分 R、Top3 总分与 `[采纳]/[不可行]`；不再显示个体清单/主观测/肉压力旧词。
> - 实测与口径详见 [v5.1 实施结果与验收快照](.dsh/logs/design/v5.1-observation-panel-and-farm-result.md)。下方为历史轮次说明，v5.1 以结果文档与程序 `--help` 为准。

C++17 终端**鱼缸**。

> 玩家不操控任何角色。玩家在缸外面：调需求、变速、暂停，然后**看王国在它自己的控制程序驱动下怎么应对、怎么发展**。

当前轮次是 **生理三态拆分（Healthy / Weakened / Starving）**，承接 **v4 Stage 2 Round 1** 的决策底座（动态注意力 B2 + 精确物理往返饱食门控 + 无承诺期 + 猎人特质 + `Rest` 回血）：默认完整的 50×50 世界——聚团山体、可涉水河流、山脚有限储量的铁矿脉、会游荡也会被猎杀的动物。王国有 **10×10 据点**与 **4 名居民：2 伐木工 + 1 猎人 + 1 矿工**；可分别手动催**木材 / 肉类 / 铁矿**，也可停工。界面仍是**左右分栏的严格全图**。

**当前轮次（生理三态拆分）新在哪**：把旧二态 `{Healthy, Weakened}` 与布尔 `weakened_` 彻底拆成 `ResidentCondition { Healthy=0, Weakened=1, Starving=2 }`。① **免疫饥饿扣血职业（默认猎人，`hunterImmuneToHungerWeakening==true`）饿到 0 进 `Weakened`（虚弱）**：不回血、**绝不扣血**、不打断 Work/Return，仍能正常打猎与背肉归巢（默认吃生肉 2×=+10 继续生效），吃生肉使 `satiety_>0` 时立刻恢复 Healthy；旧“猎人永不虚弱”不再成立。② **非免疫职业（伐木工/矿工）饿到 0 进 `Starving`（饥饿）**：不回血、按 10 tick 间隔扣 1 血至最低 1（绝不死亡）、不可 Work（Work 中首次进入当刻释锁转 Idle）、据点外冻结原地待命；吃生肉使 `satiety_>0` 时立刻恢复 Healthy。③ **只有 `Healthy && satiety_>0 && hp_<maxHp` 在据点 `Rest` 回血**（每 10 tick +2，饱食≥90 且满血退出）；`Weakened` 与 `Starving` 均不回血，但 `Rest` 的进食分支仍不限三态。④ 王国上报由 bool 改带 `condition`：`refreshMeatPressure` 对任一上报 `isWeakened()` 或 `isStarving()` 且肉库存≤0 应急拉满；`reportedWeakenedCount()` 仅计 Weakened，新增 `reportedStarvingCount()` 仅计 Starving；摘要新增 `上报饥饿态`，每居民行尾新增 `生理=<...>`，`--trace` 新增 `starving=` 字段。⑤ 渲染三态配色：Healthy 用状态色、Weakened 亮黄、Starving 亮红；右栏手持行按三态追加 ` [虚弱]`/` [饥饿]`；⑥-4 事件与指纹同步三态。决策底座继续沿用 Round 1：彻底删除承诺期（`commitTicks` 与完成/已选标记全部移除，当前不可行当 tick 立即切换并释锁）、非免疫职业精确加权寻路往返饱食门控（去程带占位加权 Dijkstra + 回程多源反向 Dijkstra + 精确剩余读条/冷却，零人为缓冲，含 `satietyDrainAccum_` 余数；猎人完全豁免门控）、动态注意力 B2（`alpha=1.5`、`alphaGroupSuppression=0.60`、线性 `normalizeInverse`、`healFloor=0.25`）。

> 一页纸架构规格：[`.dsh/logs/design/架构.md`](.dsh/logs/design/架构.md) ← **先看这个**
> 来源与路线图：[`.dsh/logs/design/项目来源与展望.md`](.dsh/logs/design/项目来源与展望.md) · 工程日志：[`.dsh/logs/工程日志.md`](.dsh/logs/工程日志.md)（只追加） · 改动须知：[`AGENTS.md`](AGENTS.md)

---

## 1. 编译 & 运行

```powershell
.\build.ps1          # 一键编译 tank_kingdom.exe
.\build.ps1 -Run     # 编译完直接开一局
.\build\bin\tank_kingdom.exe
```

默认**严格全图**：左栏 102 列 + 右栏 56 列 = **158 列**，高 **52 行**。终端小于所需尺寸时不裁切地图，只显示 64×7 等宽提示块（当前终端宽高、所需最小宽高、拉大窗口/调小字号的建议、`--view` 提示）。

显式 `--view 40x15` 启用**固定视口**：仍不跟随任何居民，居中取景（适合观察据点附近）；`--view 50x50` 即完整分栏帧。显式视口不受终端大小门控，可用于无头/自动化。只有 g++ 也能编：

```powershell
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude main.cpp src/*.cpp -o tank_kingdom.exe
```

---

## 2. 操作

| 键 | 作用 |
| --- | --- |
| `1` / `W`（也接受 `w`） | **催木材**：木材手工目标 = `max(旧目标, 当前木材库存) + 5`，重算木材压力；不动肉/铁 |
| `2` | **催肉类**：肉类手工目标 = `max(旧目标, 当前肉类库存) + 6`，重算**手动**肉压并与已存饥饿肉压直接叠加；不动木/铁，不清上报/饥饿肉压 |
| `3` | **催铁矿**：铁矿目标 = `max(旧目标, 当前铁矿库存) + 9`，重算铁矿压力；不动木/肉 |
| `0` / `S`（也接受 `s`） | **停工（只停手动催单）**：三项目标降为各自当前库存，**当刻**手动肉压清0、木/铁压力归0；**保留上报与饥饿肉压，综合肉压不一定为0**；之后每 tick 仍按公式重算手动肉压，吃肉使库存低于冻结目标时手动缺口会重新出现（详见 3.7） |
| `[` `]` | 减速 / 加速：`0.5x → 1x → 2x → 5x → 10x → 30x → 100x → 500x`（到两端即停；`[` 从 1x 可降到 0.5x） |
| `空格` | 暂停 / 继续 |
| `R` | 换种子重开 |
| `Q` / `ESC` | 退出并打印本局摘要 |

> **v2 的"按 `2` 停工"已废弃**：v3 起 `2` 是催肉类；停工是 `0` 或 `S`。

玩家只能伸向世界/需求：不能直接指定某个居民去砍哪棵树/猎哪只/挖哪格，不能凭空加库存，不能远程改野外个体的令，也不能直接喂食/改饱食或血量。

- **按 `1`**：王国记下一批木材缺口 → 群体只读木压力，下 `Harvest` + 动态 `beta` → 两名伐木工**严格独占**分头找树（不抢同一棵）→ 砍倒只入各自背负（每棵 1 木）→ 回 10×10 据点踏入可用空格才**交货入库** → ⑥ 按剩余缺口降压、降 `beta`。
- **按 `2`**：为肉类记下一批**手动**目标 → 手动肉压按手动缺口重算，并与据点上报自主算出的**饥饿肉压**直接叠加 → 群体按综合肉压下 `Hunt` + 动态 `beta` → 猎人追到猎物同格或四邻，每 4 tick 挥一刀（10 伤害）；牛 30hp 三刀掉 3 肉、羊 20hp 两刀掉 2 肉、鸡 10hp 一刀掉 1 肉 → 整只记入背负并立即转 `Return` → 回据点交货，⑥ 才加肉库存。**不按 `2` 也可能有肉压与打猎**：据点内居民饿到上报线，王国会自主拉高饥饿肉压驱动同一套猎肉流程（见下）。
- **按 `3`**：矿工接 `Mine` → 走到矿脉四邻可通行格，读条 10 tick 挖一趟，每次 3 铁矿入背 → 回据点交货，⑥ 才加铁库存并降压。每格矿 30 储量，**恰好 10 趟枯竭变成平地**。
- **按 `0`/`S`（v4 语义）**：只停**手动催单**——三项目标降为各自当前库存，**当刻**木/铁压力归零、手动肉压清0，但**不清据点上报，也不清饥饿肉压**；综合肉压仍可能 >0，猎人可能继续响应饥饿令。每 tick 的 ⑥-3 仍会用冻结的手动目标与最新库存重算手动肉压：木/铁库存不会被消耗，故其压力在停工后保持0；**肉会被据点内居民吃掉**，当肉库存被吃到低于停工时的目标，手动肉压会按同一公式重新出现（实测见 3.7）。野外的旧令不会瞬间同步：野外者沿用出门前旧令（旧任务、旧权重）做完这趟，回据点才同步最新令；晚到的木/肉/铁仍正常入账。

### v4 自动行为：饿 → 三态分流（Weakened / Starving）→ 上报 → 自主催猎 → 吃生肉（都不需要按键）

- **饱食消耗**：开局饱食 100、血量 100。每 tick 结算一次：只有**据点内且当前状态 Idle** 累加 1 消耗点（1×），每满 15 点扣 1 点饱食 → **15 tick 扣 1 点**；其余所有状态与位置（据点内 Work/Return/Rest、任何据点外包括野外 Idle）累加 3 消耗点（3×）→ **5 tick 扣 1 点**。余数通常保留到下次；`satiety_<=0` 后不再累加：`Starving` 保留 `satietyDrainAccum_` 余数（吃生肉也不清），仅免疫分支在 `Weakened` 时把余数清 0。
- **饿到 0 → 三态分流（旧“非免疫进虚弱 / 猎人免疫不虚弱”已作废）**：`satiety_` 首次跌到 0 的那个 tick 按职业特质进入对应状态，**当 tick 都不扣血**，`enteredWeakened` 与 `enteredStarving` 互斥。**免疫职业（默认猎人）→ `Weakened`（虚弱）**：`enteredWeakened=true`、`starveDamageCooldown_=0`、`satietyDrainAccum_=0`；**绝不扣血**（`tookStarveDamage` 恒假）、不回血，不释锁不清目标，不打断 Work/Return，仍可正常打猎、采矿或归巢交货，保证供肉链。**非免疫职业（伐木工/矿工）→ `Starving`（饥饿）**：`enteredStarving=true`、`enteredWeakened=false`、装填 `starveDamageCooldown_=max(1,10)`；若当时在 Work 立即释放认领、清目标并转 `Idle`。**进入当 tick 不扣血也不递减**；之后每 tick 递减 cd，到 0 才扣 `starveDamageAmount=1` 血（保底 `minHpFloor=1`），仅 `hp_` 实际下降置 `tookStarveDamage=true` 并重装 10；到 1 血后仍 Starving 但不再置 `tookStarveDamage`。绝不死亡、绝不删实体。吃回 Healthy 后再次饿到 0 才算新一轮进入事件。
- **三态行为限制与冻结**：**只有 `Starving` 不能工作**（`Work` 不可行，note 精确为“处于饥饿状态，无法工作”；Work 中饿到 0 已当刻释锁转 Idle）；`Weakened` 猎人仍可正常 `Work`、可 `Return` 归巢交货。**只有 `Starving` 且在据点外**被冻结：无论状态是 Work/Return/Idle/Rest、无论是否背货，都不移动、不工作、不归巢、不交货，只原地继续扣血；`Weakened` 从不冻结，空手是否归巢由群体项与自身 `hurt`（免疫职业野外只取受伤）等常规打分决定，背货照常回据点交货。据点内 `Starving` 不冻结：Idle/Rest 待命，背货且 Return 可行时仍可交货，可申请吃生肉。三态不改四态字形；左栏/右栏状态行颜色：Healthy 用状态色、Weakened **亮黄**、Starving **亮红**。
- **吃生肉与 Rest 回血**：仅当居民**在据点内、状态是 Idle 或 Rest、吃生肉冷却为0、饱食 ≤95** 时在 ⑤ 末尾申报请求（**不限 condition**）；⑥ 内核按 #1→#4 顺序审批，库存 ≥1 才扣 1 块并回调进食——基础职业饱食 **+5**，**猎人 2×=+10**（封顶 100），只要 `satiety_>0`，从 `Weakened` 或 `Starving` 都**立刻恢复 `Healthy`** 并清饥饿扣血倒计时，吃冷却置 **4**；吃生肉只加饱食、不回血、不清 `satietyDrainAccum_`。**只有 `Healthy && satiety_>0 && hp_<maxHp` 能在据点 `Rest` 回血**：每 **10 tick 回 +2 血**（封顶 `maxHp`，仅实际回血置 `healedInRest=true`）；`Weakened` 与 `Starving` 一律不回血并清 `restHealAccum_`。`Rest` 的进食分支仍不限三态：据点内、`baseHasMeat`、`satiety<90` 即可为吃而 Rest（默认猎人 sat0 为 Weakened，若据点有肉且冷却结束可 Rest 申请吃，吃到 >0 变 Healthy 后下一 tick 起才可回血）；Healthy 满足 `satiety>=90 && hp>=maxHp` 后下一 tick Rest 不可行自动退出。
- **动态注意力 B2 与自主回流**：`groupUrgency = (heldOrder_.task == Standby) ? 0 : clamp01(heldOrder_.weight)`，`effectiveAlpha = alpha * clamp01(1 - clamp01(alphaGroupSuppression) * groupUrgency)`，默认 `alpha=1.5`、`alphaGroupSuppression=0.60`；群体催单越急，个体分给自己的有效权重越低（满压 0.60，待命仍 1.50），群体项仍为 `beta * heldOrder_.weight`。自身饥饱 `hungry=normalizeInverse(satiety,0,maxSatiety)` 与受伤 `hurt=normalizeInverse(hp,0,maxHp)` 线性归一化，`selfUrgency=max(hungry,hurt)`；野外空手非免疫职业 `Return` 参与竞争（群体契合度归 0），猎人野外 `Return` 只看 `hurt`、不因饥饿空手折返（但 sat0 已属 Weakened，仍可正常 Work/Return，不被冻结）。**非免疫职业的 `Work` 还须通过精确物理往返饱食门控**（§3.3/§3.8）；猎人完全豁免门控。`Rest` 回血中且未满血时 `healFloor=0.25`（打分公式未改；实际回血资格仅 Healthy）：待命期 `0.40 + 1.5*0.25 = 0.775 > Idle 0.700`，满压期 `0.60*0.25 = 0.150 << Work 0.850`。
- **据点内上报**：每个 tick 的 ⑥-3，仅此刻在据点内的居民把 `{residentId, satiety, maxSatiety, hp, maxHp, condition, meatSatietyRestore}` 报给王国；旧 bool `weakened` 已删除，`condition` 是三态枚举（默认 Healthy），`isWeakened()` 仅认 Weakened、`isStarving()` 仅认 Starving。王国按居民 id 覆盖保存最后一份，野外状态不上报、王国不心灵感应。王国已知的“上报饥饿/上报虚弱/上报饥饿态”都是这份最后报告的口径，可能滞后于活体。
- **两路肉压**：`手动肉压` 来自玩家的手动肉目标缺口；`饥饿肉压` 来自最后上报与当前肉库存（饱食 ≤80 视为上报饥饿，每人按 `ceil((90 - 饱食)/report.meatSatietyRestore)` 块估算——猎人按 10、其余按 5，汇总减去现有肉库存得块缺口，再按肉批次 6 换算为 0..100；**若任一报告 `isWeakened()` 或 `isStarving()` 且当前肉库存 ≤0，直接应急拉满 100**）。最终 `肉压力 = clamp(手动 + 饥饿, 0, 100)`，直接相加不互相覆盖。王国每 tick 都重算，完整公式、`stopAll` 语义与实测见 **3.7**。

### 图例（左栏）

> 当前轮次三态配色：颜色列是 **Healthy** 时的状态色；`Weakened`（虚弱）时字形仍是当前状态字形但整格颜色改为 **亮黄 BrightYellow**；`Starving`（饥饿）时改为 **亮红 BrightRed**。右栏状态行同规则，手持行另带 ` [虚弱]`（亮黄）/` [饥饿]`（亮红）标签；详见 §7。旧“虚弱一律亮红”已作废。

| 符号 | 颜色 | 含义 |
| --- | --- | --- |
| `o` | 暗灰 | 居民 `Idle`：待命 |
| `@` | 亮黄 | 居民 `Work`：按职业工作（伐木工/猎人/矿工都可能是 `@`；河里半速） |
| `R` | 亮绿 | 居民 `Return`：回据点 / 踏入即交货 |
| `z` | 亮青 | 居民 `Rest`：据点内进食/休养（进食分支不限三态；仅 Healthy 每 10 tick 回 +2 血，饱食 ≥90 且满血退出；Weakened/Starving 只可等候进食、不回血） |
| `B` | 亮青 | 据点中心（默认 (25,25)） |
| `.` | 青色 | 据点 10×10 内其余空平地（默认 x,y∈[20..29]） |
| `T` / `C` / `S` / `k` | 绿 / 黄 / 亮白 / 亮黄 | Tree 树 / Cow 牛 / Sheep 羊 / Chicken 鸡 |
| `##` / `~~` / `**` | 白 / 亮蓝 / 亮紫 | 山体 Wall（不可走、挡视线）/ 河流 Water（可走、不挡视线、任何职业半速）/ 矿脉 Ore（不可走、挡视线、有限储量，挖空当刻变平地） |
| `.` | 暗灰 | 普通平地 Floor：可走，自然生态生成/刷新与游荡唯一落点 |

一格只画一个对象，优先级 **居民 > 资源 > 据点标记 > 地形**：居民与世界实体可同格（跨层重叠允许），同格只显示居民；据点标记只覆盖普通平地（矿挖空成平地且位于据点内就显示青色 `.`）。字形是**状态**不是职业；右栏第三层 `#1 #2` 是伐木工、`#3` 猎人、`#4` 矿工。**三态是叠加颜色不是新字形**：三态都不改变四态字形 `o/@/R/z`；Healthy 保持上表状态色（Idle 暗灰/Work 亮黄/Return 亮绿/Rest 亮青），Weakened 一律覆盖为**亮黄**，Starving 一律覆盖为**亮红**。注意 Healthy 的 `Work` 本来就是亮黄，左栏单看亮黄无法区分 Healthy Work 与 Weakened；右栏手持行/摘要 `生理=` 可区分。

---

## 3. 三层架构与当前轮次机制（生理三态拆分 Healthy / Weakened / Starving；决策底座 v4 Stage 2 Round 1）

```
王国层 Kingdom ──KingdomDemand{木压力, 肉压力=手动+饥饿, 铁压力}──▶ 群体层 KingdomGroup
  ▲   ResidentStatusReport{饱食,血量,condition 三态,meatSatietyRestore} 仅据点内上报（上行） │ 三条 GroupOrder：木 Harvest / 肉 Hunt / 铁 Mine（各带动态 beta 与契合度）
  │                                                                  ▼
  └──── ActionResult{交货类型/数量 + 收获事件 + requestEatFood/enteredWeakened/enteredStarving/tookStarveDamage/healedInRest} ◀────
        个体层 Resident ×4（2 伐木工 + 1 猎人 + 1 矿工；Idle/Work/Return/Rest × Healthy/Weakened/Starving 三态正交生理）
```

**只读快照进，申报出来；双向禁止心灵感应。** 通过 `include/contract.h` 通信；`main.cpp` 只编排。v4 上行：居民只在据点内上报自己的饱食/血量/生理三态 `condition`，王国据此自主产生饥饿肉压；个体不能直接改库存或饱食，吃生肉必须经内核 ⑥-2 批准。当前轮次 `condition` 取 `Healthy/Weakened/Starving`，不再有 bool `weakened`。

| 层 | 现在做什么 |
| --- | --- |
| **王国层** `Kingdom` | 木/肉/铁各一套**手动** `{target, batchSize}`（默认 5 / 6 / 9）；木/铁压力 = `clamp(floor(缺口 * 100 / 批次), 0, 100)`。v4 肉压分两路：`manualMeatPressure_`（手动目标缺口）+ `hungerMeatPressure_`（据点上报估算的饥饿缺口，默认阈值80/目标90），最终 `demand.meatPressure=clamp(手动+饥饿,0,压力上限)`；⑥-3 每 tick 都按 `lastReports_` 与当前肉库存重算饥饿路、并按冻结的手动目标与当前肉库存重算手动路。持有 `KingdomBase`：默认 `center=(25,25), level=1, width=10, height=10` → `[20..29]²` 共100格 |
| **群体层** `KingdomGroup` | 完全无状态纯函数：每职业只读自己那份压力；`p>0 且 p>=阈值(默认1)` → `Harvest/Hunt/Mine`、`weight=clamp01(p/100)`；否则 `Standby`、`weight=1.0`。狩猎读的是叠加后的 `demand.meatPressure`，不区分手动/饥饿来源 |
| **个体层** `Resident` ×4 | ③④ 只读：据点内同步本职业最新命令 → 精确往返门控探测目标（非免疫按买得起集合的 `T_trip` 择优）→ 四候选按动态 B2 权重打分**无承诺期即时选态**（仅 `Starving` 使 `Work`/野外 `Return` 不可行；`Weakened` 仍可 Work/Return）→ `Work` 时独占认领/校验旧锁；⑤ 固定顺序执行：冷却递减 → 生理结算（饱食消耗 → `satiety<=0` 按免疫/非免疫分流进 `Weakened`/`Starving`；仅 `Starving` 按 cd 扣血；`Weakened` 不打断 Work/Return）→ 仅 `Starving` 在野外被冻结，否则走/砍/攻击/采矿/归巢交货/Healthy Rest 回血 → 末尾申报吃生肉请求（不限 condition）；⑥ 经内核落账/审批进食/上报刷新肉压 |

### 3.1 三类资源的账与压力

```
缺口 deficit = max(0, target - max(0, 当前库存))
木/铁压力   = clamp(floor(deficit * 100 / max(1, batchSize)), 0, pressureMax)        // 默认上限 100
手动肉压 manualMeatPressure_ = clamp(floor(手动肉目标缺口 * 100 / max(1, 肉批次)), 0, pressureMax)
最终肉压 demand.meatPressure = clamp(manualMeatPressure_ + hungerMeatPressure_, 0, pressureMax)
```

| 资源（手动一路） | 默认一批/目标 | 默认交货节奏 → 库存 → 手动压力（向下取整） |
| --- | --- | --- |
| 木材 Wood | 5 | 每次交 1：库存 0→100%；1→80%；2→60%；3→40%；4→20%；5→0% |
| 肉类 Meat（仅手动一路；饥饿=0 且不吃肉时） | 6 | 每次交 3（一头牛）：库存 3→`300/6=50`；6→0% |
| 铁矿 Iron | 9 | 每次交 3（一趟）：库存 3→`600/9=66`；6→`300/9=33`；9→0% |

- **木/铁只有交货入库才降压**：砍树/击杀/挖矿只增加个体背负，库存/缺口/压力/群体 `beta` 都不动；⑥-1 才 `game.wood/meat/iron += deliveredAmount` 并重算该项压力。肉则还有自主饥饿一路，且吃生肉会扣减 `game.meat`，所以最终肉压不是“只看交货”——详见 §3.7。
- **库存唯一权威**：只在 `main.cpp` 的 `Game::wood/meat/iron`；`Kingdom` 不存库存，个体背负不是库存。⑥ 是唯一改库存的段落：⑥-1 交货增加木/肉/铁，⑥-2 审批吃生肉减少 `game.meat`。
- **再次催货（手动目标）**：目标 = `max(旧目标, 当前库存) + 一批`。例：木材目标5库存2时再按 `1` → 目标10、缺口8 → 压力 `min(160,100)=100`；库存已7、旧目标5时再按 `1` → 目标12、缺口5 → 100。超额入库库存照记、缺口夹0。三项手动请求互不影响；按 `2` 只改手动肉目标/手动肉压，最终肉压还要加当前饥饿肉压。**`0/S` 停工**：木/铁目标冻结为当时库存、压力归0且不会因消费反弹；肉目标也冻结为当时库存并清手动肉压，但保留上报/饥饿肉压，而且每 tick 重算手动肉压时，吃肉使库存低于冻结目标会让手动缺口重新出现（§3.7）。
- **`ActionResult`**：`deliveredType/Amount` 只在 `Return` 踏入据点时非零（单一资源）；`treeFell`（本tick砍倒，Wood+1已入背）、`preyKilled`（本tick击杀，整只肉3/2/1已入背）、`oreMined`（本tick挖出`actual=min(储量,3)`已入背）、`oreDepleted`（本次挖后该格归零并变`Floor`）。事件本身不入库，只供消息/自检。**当前三态口径**：`requestEatFood`（据点内 Idle/Rest、吃冷却0、饱食≤95 时申报吃1块生肉；不限三态，内核批准扣库存后才生效）、`enteredWeakened`（仅免疫职业本 tick 首次进 `Weakened`，不扣血）、`enteredStarving`（仅非免疫职业本 tick 首次进 `Starving`，当 tick 不扣血）、`tookStarveDamage`（仅 `Starving` 且 `hp_` 实际下降；到最低血后不置真，Weakened 恒假）、`healedInRest`（仅 `Healthy && satiety>0` 在据点 Rest 实际回血）。

### 3.2 三职业、四居民

| 职业 | 默认人数/序号 | 攻击 | 负重上限 | 工作参数 | 产出（先入背） |
| --- | --- | ---: | ---: | --- | --- |
| 伐木工 `Woodcutter` | 2 名 #1 #2 | 0 | 1 木材 | 站上树格读条 6 tick | 每棵 1 木材 |
| 猎人 `Hunter` | 1 名 #3 | 10（唯一有攻击力） | 3 肉 | 同格或四邻（不含斜）挥刀，每 4 tick 一刀 | 牛 3 肉（30hp/3刀）/ 羊 2 肉（20hp/2刀）/ 鸡 1 肉（10hp/1刀） |
| 矿工 `Miner` | 1 名 #4 | 0 | 3 铁矿 | 站到矿脉四邻可通行格读条 10 tick | 每趟 `min(该格剩余储量, 3)` 铁矿；默认每格 30 储量→10 趟挖空变 `Floor` |

- 开局按"伐木工→猎人→矿工"创建，id 1..N；默认出生格 `(24,25)`、`(26,25)`、`(25,24)`、`(25,26)`（据点内可用平地）。人数可配 `KingdomConfig::woodcutterCount/hunterCount/minerCount`。
- 三职业共用四状态骨架；`Work` 按职业分派。地形移动代价共用：Floor 1、Water 2，移动冷却 `max(1,移动间隔2)*cost` → 平地每 2 tick 一格、水里每 4 tick 一格（任何职业都半速）。
- **完成后立即转 `Return`**：砍倒/击杀/挖出矿的那一 tick 在 ⑤ 里直接置 `Return`，下一 tick 才按归巢规则走回，不要求先回中心。前提是未处于 `Starving`：若 ⑤ 开头生理结算时非免疫职业首次饿到 0，则当 tick 立即从 Work 释锁转 Idle、不再工作（§3.6）；`Weakened` 猎人不会被中断，饿到 0 的同一 tick 仍照常挥刀/采矿/归巢交货。
- **当前轮次三态初值与职业特质**：每人 `satiety=maxSatiety=100`、`hp=maxHp=100`、`armor=maxArmor=0`（armor 仍恒0不参与）；`condition` 默认 `Healthy`。构造时若配置使初始 `satiety<=0`：免疫职业（默认猎人 `hunterImmuneToHungerWeakening=true`）直接 `Weakened`，非免疫（伐木工/矿工）直接 `Starving`。`Weakened` 仍可打猎与归巢、不扣血不回血；`Starving` 不可 Work、野外冻结、每 10 tick 扣 1 至 1 血、不回血。吃生肉猎人 +10（2×）/其余 +5，只要 `satiety>0` 从 Weakened 或 Starving 都立刻恢复 Healthy。详见 §3.6。

### 3.3 打分公式、可行性与迟滞

```
行为分 = effectiveAlpha·selfFit + (beta · heldOrder_.weight)·groupFeature + gamma·envFeature + delta·costFeature
groupUrgency = (heldOrder_.task == Standby) ? 0.0 : clamp01(heldOrder_.weight)
effectiveAlpha = alpha * clamp01(1.0 - clamp01(alphaGroupSuppression) * groupUrgency)
默认 alpha=1.5, alphaGroupSuppression=0.60, beta=1.0, gamma=0.0, delta=0.0；四项特征先归一化；Candidate.total()=可行?总分:0
```

木材压力 100 时 `beta=1.000`、`groupUrgency=1.0`，有效 α=`1.5×(1−0.6)=0.60`，Work 群体项 `1.0×1.0×0.85=0.850`；交货后压力 80，据点内个体下一 tick 同步新令后 Work 项 `1.0×0.8×0.85=0.680`。压力 20 时有效 α=`1.5×(1−0.6×0.2)=1.32`，Work 项 `1.0×0.2×0.85=0.170`；据点内有肉且 sat=80 时 Rest 自身项 `1.32×0.20=0.264`、Idle `0.2×0.2=0.04`，所以低压先 `Rest` 补给。压力 50/100 时有效 α=1.05/0.60，同条件下 Rest 自身项仅 0.210/0.120，均低于 Work 0.425/0.850。自身项用线性 `normalizeInverse`（旧三次方 `urgency()` 仅作为共享机制保留，Resident 不再调用）：`hungry=normalizeInverse(satiety,0,maxSatiety)`、`hurt=normalizeInverse(hp,0,maxHp)`。右栏 `四项` 与 `Top3` 显示同一份 `ScoreTerms`。

| 群体任务 | Idle | Work | Return | Rest | beta（weight） |
| --- | ---: | ---: | ---: | ---: | --- |
| `Standby` 待命 | 0.70 | 0.00 | 1.00 | 0.40 | 固定 1.000 |
| `Harvest` 伐木 | 0.20 | 0.85 | 1.00 | 0.00 | `clamp01(woodPressure/100)` |
| `Hunt` 狩猎 | 0.20 | 0.85 | 1.00 | 0.00 | `clamp01(meatPressure/100)` |
| `Mine` 采矿 | 0.20 | 0.85 | 1.00 | 0.00 | `clamp01(ironPressure/100)` |

- **`selfFit`（Round 1 线性 B2，公式未改）**：`Idle=0.0`、`Work=0.0`；`Return` 在据点内为 0，据点外非免疫职业取 `selfUrgency=max(hungry,hurt)`，免疫猎人只取 `hurt`（不因饥饿空手折返；但 sat0 已属 Weakened，仍可照常 Work/Return，不冻结）；`Rest=max(selfUrgency,healFloor)`，其中 `healFloor=(state_==Rest && hp_<maxHp)?0.25:0.0`。待命期休养总分 `0.375+0.400=0.775 > Standby Idle 0.700`，不会被提前打断；满压期 `0.60*0.25=0.150 << Work 0.850`，不阻碍调度。`healFloor` 只是打分项，**实际回血资格仅 `Healthy && satiety>0 && hp<maxHp`**，Weakened/Starving 不回血。
- **`Work` 可行（当前三态）** = **不处于 `Starving`**（`!isStarving()`；`Weakened` 仍可工作、不阻断 Work）**且**未满载（`carryingAmount_ < carryCapacity_`）**且**探测到可用目标；若 `isStarving()`，Work 不可行、note 精确为 **`处于饥饿状态，无法工作`**（优先于满载/探测理由）。对非免疫职业，目标还须通过**精确物理往返饱食门控**：`satiety_ >= satietyRequired`（§3.8），否则跳过并令 `probe.found=false`、`Work.note="饱食不足以完成往返"`。默认猎人免疫扣血且豁免门控，饿到 0 为 `Weakened` 仍可正常打猎；若配置关闭猎人免疫，则进 `Starving` 并受同一门控。`Top3` 仍列出不可行候选并标 `[不可行]`、分数0，但永远不会被选中。
- **`Return` 可行（当前三态）** = **不是“`Starving` 且在据点外”**（`!(isStarving() && outside)`）；若 `Starving` 且野外则不可行、note 精确为 **`野外饥饿，原地待命`** 并被冻结。除此之外满足（背上有货，或野外待命/无活可干，**或**（在据点外且（非免疫职业 `satiety <= 50` 或 任意职业 `hp < maxHp`）））。`Weakened` 从不冻结，可照常 Return 归巢交货：例如背货的 Weakened 猎人照常回据点交肉；空手且 HP 满的免疫猎人仍不因 `sat=0` 自动折返，继续按群体项与 `hurt` 决策。野外仅因自身需求触发的空手 `Return` 其群体契合度记为 `0.0`，与 `effectiveAlpha·selfUrgency` 和群体 `Work` 竞争：半压 50% 下 sat=35 时有效 α=1.05、Return 自身分 `1.05×0.65=0.6825` 压过 Half Work `0.50×0.85=0.425`（门槛 0.48875）会主动回巢；满压 100% 下有效 α=0.60，sat=18 时 Return 仅 `0.60×0.82=0.492 < Work 0.850`，健康区间听令工作，真正买不起 / 途中被挡到预算不够时由精确门控把 Work 标为不可行并立即切 Return。
- **`Rest` 可行（当前三态）** = `inside && ((baseHasMeat && satiety < 90) || (condition==Healthy && satiety > 0 && hp < maxHp))`。**进食分支 `baseHasMeat && satiety<90` 不限三态**；**回血分支仅 Healthy 且 sat>0 且 hp<maxHp**。要点：① 野外恒不可行（`需先回据点才能进食休息`）；② 据点内满饱食满血不可行；③ 据点内饱食≥90/满血且空仓不可行（空仓满血时 note `据点内无肉可吃`，防空仓躺平死锁）；④ 据点内受伤的 `Healthy` 且 `satiety>0` 时即使无肉也可 Rest 回血；`Weakened`/`Starving` 即使受伤也不回血，只有仓库有肉且 `satiety<90` 时才可为进食而 Rest（空仓或饱食≥90 的受伤非 Healthy 不可 Rest）；⑤ `satiety==0` 或任何非 Healthy 状态都不空腹回血，无肉时不可 Rest；有肉且 sat<90 时三态都可 Rest 等吃，吃到 sat>0 的 Weakened/Starving 立即变 Healthy，之后才进入回血资格。
- **无承诺期即时切换**：`DecisionConfig::switchMargin=1.15`，已删除 `commitTicks` 及任何完成/已选标记。`choose()` 规则固定：① `best->state == state_` → 保持（`已是最优`）；② `!currentFeasible` → 立即切换（`当前状态已不可行`）；③ `!shouldSwitch(currentScore,best->total(),switchMargin)` → 保持（`优势不足切换余量`）；④ 否则立即切换并 `clearTarget()`（`分数更高`）。挑战者须超过当前分×1.15（当前分<=0 时 >0 即可）；切离 Work / 停工在当 tick 末尾释放自己的锁。
- **归巢**：若已在 10×10 据点内立即交货（有背货则整份申报并清空背负；空手也完成归巢，申报 None/0）。在外则每次走一步前收集据点矩形内**在界内、可通行（Floor/Water）、未被其他王国实体占用**的格，按到当前位置的曼哈顿距离升序（平局 y 小、再 x 小），依次尝试加权最短路，第一个有路的走一步；踏入矩形任意合法格的当 tick 立即交货。

### 3.4 禁止心灵感应：按职业同步

- 每个居民私有 `heldOrder_`（任务+权重）。每次 `decide()` 开头**仅当 `base.contains(position_)`** 才同步本职业最新命令：伐木工读木令（Harvest/Standby）、猎人读肉令（Hunt/Standby）、矿工读铁令（Mine/Standby）。
- 野外者探测、可行性、契合度、weight 全用旧 `heldOrder_`：催别的资源、按 `0/S`、队友交货导致压力下降，都不会立刻改变其任务或权重；必须等某 tick 在据点内由 decide 开头刷新。据点内同步后本 tick 立即生效；若在 ⑤ 刚踏入并交货，手持令下一 tick decide 才刷新。
- `heldOrder_.task` 与 `weight` 的精确 double 位模式都进指纹。右栏 `[据点内-已同步]`/`[野外-沿用旧令]` 按当前位置是否在据点内显示。
- **上行同样没有心灵感应（v4；当前带三态 `condition`）**：个体只在 ⑥-3 且此刻在据点内时把 `{residentId, satiety, maxSatiety, hp, maxHp, condition, meatSatietyRestore}` 上报给王国；`condition` 为 `Healthy/Weakened/Starving` 之一，旧 bool `weakened` 已删除，报告的内联 `isWeakened()`/`isStarving()` 只是枚举派生。王国只保存每人最后一次据点内上报（按 `residentId` 覆盖），不读野外活体状态，也不因压力变化远程给野外个体改令/投喂。野外进入 `Weakened` 或 `Starving` 的居民不会自动获得王国帮助：`Weakened` 猎人仍照常工作/归巢，但三态不上报；`Starving` 野外冻结且不上报，王国只看到旧快照。

### 3.5 严格独占认领与分层碰撞

**`TargetClaimTable`（别名 `ClaimRegistry`，`include/claim.h`）**是全体居民共享的行为状态：

- 两类键：`TargetKey::entity(EntityId)` 用于树/牛/羊/鸡（按确定性唯一 id，**动物游荡不脱锁**）；`TargetKey::ore(Vec2)` 用于矿脉格（按坐标）。
- **严格独占**：一个目标只要被某 owner 认领，其他任何 owner 的 `claim()` 都失败且不改锁；查询者必须先避开他人已认领的目标。旧版"只剩最后一棵允许共用"已删除：最后一棵先规划者锁定，后规划者 `Work` 不可行（"所有…已被队友锁定"），只能归巢待命或等锁释放。
- 同一 owner 重复认领幂等；一个 owner 同时只持一个目标，认领新目标先释放自己的旧锁；`ownerId=0` 保留为无人认领；`release(key)`、`releaseByOwner(owner)`、`clear()` 供释放/重开。全部条目按 key 顺序进指纹。
- **规划时锁定**：认领/换锁在只读 `decide()` 末尾（仅最终状态 Work），四人按 #1→#4 规划，先规划者新锁对后规划者立即可见。
- **释放时机**：切离 Work/没选上 Work → 立即释放；砍倒树、击杀猎物、挖出矿（或目标/站位失效、放弃本次锁定）→ ⑤ 释放；未击杀的挥刀保留锁；猎人按 id 跟踪移动中的猎物不脱锁不重选；`Return` 踏入据点交货释放；新开一局清空。**当前三态释放点**：`Work` 中在 ⑤ 开头 `settlePhysiology` 首次进入 **`Starving`（非免疫职业）**时，当刻立即释放认领、清目标并转 `Idle`（据点内/外都一样）；`Weakened`（默认猎人）进入时不释锁、不清目标、不改 `state_`，当 tick 继续打猎/工作；纯待命时本无锁。

**碰撞分两层，层内严格互斥，跨层允许重叠**：

| 层 | 层内规则 | 跨层 |
| --- | --- | --- |
| 王国实体层（4 居民） | 寻路回调把其他王国实体当前占位代价记为 `0`（不可走）；`stepToward` 真正移动前再做执行层硬校验，绝不踏入他人所在格 | 可与树/动物同格；Wall/Ore 不可走 |
| 世界实体层（树/动物） | 任意两个世界实体不同格；生成/刷新只落无世界实体的 Floor，游荡只选原地或世界层无占用的四邻 Floor | 可进据点、可在居民出生格上、可与居民同格；游荡不看据点/居民 |

- ⑤ 的占位**实时**：`main.cpp` 维护 `occupiedByKingdom`，第 i 人执行完立刻更新为新位置，后面的人看到最新占位；③④ 探测用 tick 起始静态快照，目标冲突靠认领表。
- 世界生态生成/刷新/游荡与据点完全解耦：没有"避开据点"或"离出生点多远"规则（旧 `minDistanceFromSpawn` 已删除）；开局在据点里甚至居民出生格上看到树/动物都合法。

### 3.6 v4 个体生理三态：饱食消耗、Weakened / Starving、Starving 扣血、Healthy Rest 回血与吃生肉

**状态与初值（当前轮次）**：每名居民出生时 `satiety_=maxSatiety=100`、`hp_=maxHp=100`、`armor_=maxArmor=0`、`condition_=ResidentCondition::Healthy`，累计/冷却初值 0。`ResidentCondition { Healthy=0, Weakened=1, Starving=2 }` 与四态 `Idle/Work/Return/Rest` 正交；只读 `condition()/isWeakened()/isStarving()` 严格按枚举判断，旧 `weakened_/weakened()` 删除。构造时若配置使初始 `satiety_<=0`：免疫职业直接 `Weakened`，非免疫直接 `Starving`（默认满饱食均为 Healthy）。`residentConditionName` 精确返回 `Healthy [健康]` / `Weakened [虚弱]` / `Starving [饥饿]`；`ResidentStatusReport` 用 `condition` 默认 Healthy + 内联 `isWeakened()/isStarving()`。Round 1 决策底座（α 动态 B2、精确门控、无承诺期）不变；`armor_` 恒 0，`gamma=delta=0`。

**每个 tick 的 ⑤ `execute` 顺序**：

```
① 冷却递减：moveCooldown_ / attackCooldown_ / eatCooldown_ 若>0 各减1
② settlePhysiology(rcfg, base, claims, result)    // 结算用当前位置与当前 state_，三态分流
③ 若 !(isStarving() && 在据点外) → 执行当前状态动作（走/砍/攻击/采矿/归巢交货/Idle/Healthy Rest回血）
   —— 仅“Starving 且在据点外”整段跳过（原地冻结）；Weakened 无论内外都照常执行
④ 末尾：据点内 && state∈{Idle,Rest} && eatCooldown_==0 && satiety_<=95 → result.requestEatFood=true（不限 condition）
```

**A. 饱食消耗（`settlePhysiology` 前半，规则不变）**

- 仅当 `satiety_ > 0` 时累加：`drain = (base.contains(pos) && state_==Idle) ? satietyDrainIdle(1) : satietyDrainWork(3)`；`satietyDrainAccum_ += drain`；若 `satietyCostPerPoint>0`，`while (satiety_>0 && satietyDrainAccum_>=15) { satietyDrainAccum_ -= 15; --satiety_; }`（实现 `cost=max(1,..)`）。
- **只有“据点内 + Idle”是 1×**：每 15 tick 扣 1 点饱食。**其余全部 3×**：据点内 Work/Return/Rest、据点外的一切状态（含野外 Idle）、以及刚在结算中从 Work 转 Idle 的那个 tick 仍按进入前的 Work 记 3。默认每 5 tick 扣 1 点。`satiety_` 下限 0；**`Starving` 期间余数保留不动**（进入 Starving 不清、吃生肉不清、恢复 Healthy 后继续使用），仅免疫分支进入/停留 `Weakened` 时把 `satietyDrainAccum_` 清 0。

**B. `satiety_ <= 0` 三态分流（免疫 → Weakened；非免疫 → Starving）**

- **免疫职业（`traits.immuneToHungerWeakening==true`，默认猎人）→ `Weakened`（虚弱）**：首次进入置 `condition_=Weakened`、`enteredWeakened=true`；随后 `starveDamageCooldown_=0; satietyDrainAccum_=0; return`。**绝不扣血**（`tookStarveDamage` 恒假）；**不释放认领、不清目标、不改 `state_`**，当 tick 仍执行原有 Work 打猎/工作或 Return 归巢交货；不回血。恢复 Healthy 后再次饿到 0 才算新一轮 `enteredWeakened`。
- **非免疫职业（默认伐木工/矿工；猎人配置关闭免疫时亦然）→ `Starving`（饥饿）**：
  - **首次进入**（`satiety_<=0 && condition_ != Starving`）：置 `condition_=Starving`、`enteredStarving=true`（此时 `enteredWeakened` 为 false）、`starveDamageCooldown_=max(1,starveDamageIntervalTicks=10)`；若当时 `state_==Work`，立即释放认领、清目标、转 `Idle`。**进入当 tick 不扣血、不递减倒计时**；`satietyDrainAccum_` 余数保留。
  - **已处于 Starving**：停止累加/消耗饱食，每 tick 若 `starveDamageCooldown_>0` 则减 1；减到 `<=0` 时：`before=hp_`；`hp_=max(minHpFloor=1, hp_-max(0,starveDamageAmount=1))`；**仅当 `hp_<before` 置 `tookStarveDamage=true`**；随后重装 `max(1,starveDamageIntervalTicks)=10`。到 1 血后仍保持 Starving、倒计时继续循环重装，但血量不再下降且 `tookStarveDamage` 不再置真。
- **默认节奏**：tick T 首次跌到 0 进入对应状态（Starving 装填 10）→ 当 tick 不扣不递减 → T+1..T+9 倒计时 9..1 → **T+10 首次扣 1 血**并重装 10 → 以后每 10 tick 扣 1 血。Weakened 不参与此节奏，cd 恒 0。**绝不扣到 0、绝不死亡/删除实体；无自然回血**。

| 维度 | Healthy | Weakened（虚弱） | Starving（饥饿） |
| --- | --- | --- | --- |
| 对象/触发 | `satiety_>0` | 免疫职业（默认猎人）`satiety_<=0` | 非免疫职业（伐木工/矿工）`satiety_<=0` |
| 进入标记 | — | `enteredWeakened=true`（仅首次） | `enteredStarving=true`（仅首次） |
| 饥饿扣血 | 无 | **绝不扣血**，`tookStarveDamage` 恒假、cd=0 | 每 10 tick 扣 1 至 1 血；实际下降才 `tookStarveDamage=true` |
| `satietyDrainAccum_` | 累计/扣点并保留余数 | 清 0 | 保留余数、不再累加（吃生肉也不清） |
| Work | 按门控/探测可行 | **仍可工作**（猎人照常打猎，不释锁不中断） | **不可行**：note `处于饥饿状态，无法工作`；Work 中进入当刻释锁清目标转 Idle |
| Return/冻结 | 常规 | **从不冻结**，可正常 Return 归巢交货 | 据点外 Return 不可行（note `野外饥饿，原地待命`）且动作全冻结；据点内不冻结但不可 Work |
| Rest 回血 | `satiety_>0 && hp<maxHp` 时每 10 tick +2 | **不回血**，清 `restHealAccum_`；有肉且 sat<90 可 Rest 进食 | **不回血**，清 `restHealAccum_`；有肉且 sat<90 可 Rest 进食 |
| 吃生肉 | 继续 Healthy、加饱食 | 使 `satiety_>0` 即立刻 Healthy、清 cd | 使 `satiety_>0` 即立刻 Healthy、清 cd |
| 左栏/右栏状态行颜色 | 状态色 | **BrightYellow 亮黄** | **BrightRed 亮红** |

**C. 冻结规则（`execute` 中段；只看 Starving + 据点外）**

- **据点外 `Starving`**：无论当前 `state_` 是 Work/Return/Idle/Rest、无论是否背货，⑤ 跳过全部状态动作——不移动、不工作、不归巢、不交货，只原地生理结算（继续每 10 tick 扣血）。没有吃生肉申请（仅据点内可申请），所以不会自行恢复或回据点。
- **据点内 `Starving`**：不冻结。可 Idle/Rest 待命；若背货且状态 Return 满足 `groupWantsReturn` 等条件仍正常归巢/交货；Work 已在 ③④ 不可行，刚从 Work 跌到 0 的当 tick 已转 Idle 不工作；在 Idle/Rest 可申请吃生肉，⑥-2 吃到肉后立刻恢复 Healthy。
- **`Weakened`（默认猎人）**：据点内外都不冻结。可照常 Work 打猎、背肉 Return 归巢交货、在据点内申请吃生肉；空手是否回巢不由饥饿强迫（免疫职业 `selfUrgency` 只含 `hurt`，且 Return 门槛/群体项照旧），但背货或待命/无活可干等仍照常 Return。`Weakened` 期间不回血。
- 冻结不改 `state_`（唯一强转是首次进入 `Starving` 时 Work→Idle）、不清背包、不清 `heldOrder_`。

**D. 吃生肉与 Rest 回血：申请（个体）→ 审批（内核 ⑥-2）→ `applyMeal`；回血仅 Healthy**

- **谁在何时申请**：⑤ 末尾，仅 `base.contains(pos) && (state_==Idle || state_==Rest) && eatCooldown_==0 && satiety_<=eatTriggerSatiety(95)` 时置 `requestEatFood`。**不要求已处于非 Healthy**，也不检查库存：据点内 Idle/Rest 的 Healthy 普通饥饿者（饱食 80/95 等）、`Weakened` 与 `Starving`（饱食0，含当 tick 刚从 Work 转 Idle 的据点内居民）都可持续申请；Work/Return 当 tick 不申请（Return 交货后 state 仍 Return，下一 tick decide 后才可能变）。只是请求，不扣库存、不恢复、不置冷却、不改三态。
- **内核 ⑥-2 审批**：在 ⑥-1 交货入账之后，按 #1→#4 处理每个请求；只有 `game.meat >= 1` 才 `--game.meat` 并调用 `applyMeal(cfg.resident)`，同时计入本 tick `eatenMeat` 与累计 `meatEatenTotal`。无肉时跳过：**不扣负、不加饱食、不置冷却**，下一 tick 仍可申请。同 tick 刚交的肉可在当 tick 被吃；多个申请者按序号先到先得，每人每 tick 至多一块。
- **`applyMeal`**：`satiety_=min(maxSatiety, satiety_+meatSatietyRestore)`（猎人 +10 / 其余 +5）；若 `satiety_>0` 则 `condition_=Healthy; starveDamageCooldown_=0`——**从 Weakened 或 Starving 都立刻恢复 Healthy**；然后无论此前状态都 `eatCooldown_=eatCooldownTicks(4)`。默认从任一非 Healthy 的饱食 0 吃一块：0→5（猎人 0→10），立刻 Healthy；普通饥饿 80→85；接近满值只补到上限。**只改饱食/三态/扣血倒计时/吃冷却**，不改 hp、armor、state、令、目标、背负，也不清 `satietyDrainAccum_`；不回血。
- **Rest 回血仅 Healthy**：`needsHealInRest` 与 `actRest` 都要求据点内 `condition_==Healthy && satiety_>0 && hp_<maxHp`；每 tick `++restHealAccum_`，满 `restHealIntervalTicks(10)` 回 `restHealAmount(2)` 血（封顶 maxHp），仅 `hp_` 实际上升置 `healedInRest=true`。`Weakened`/`Starving` 在 `actRest` 清零 `restHealAccum_`，绝不回血；非 Rest 态在 execute 开头清零。`Rest` 的进食仍被允许：据点内、`baseHasMeat`、`satiety<90` 时三态都可因吃而 Rest（若为非 Healthy，先在该态等吃；获批后立刻 Healthy，下一 tick 若仍在 Rest 且 hp<max 才按 Healthy 回血）。Healthy 满足 `satiety>=90 && hp>=maxHp` 后下一 tick decide 认定 Rest 不可行，按无承诺期即时退出到最优状态（通常 Idle/Work）。
- **吃生肉冷却**：`eatCooldown_` 每 tick 在 `execute` 开头递减。tick T 成功吃后置4；T+1/T+2/T+3 为3/2/1均不能再申请；T+4 开头降到0，当 tick 末尾满足其他条件即可再申请（约每4 tick 一块）。被拒（无肉）不调用 `applyMeal`，冷却不变。
- **实测锚点**：tick302 居民 #1 吃首块肉 80→85、`eatCd=4`；tick347 #1/#2/#4 同 tick 各吃一块，随后上报/肉压回落（Round 1 历史节奏，见 §3.7）。三态的新旧差异：旧 `enteredWeakened` 曾表示非免疫饿到 0，现仅表示免疫职业进 Weakened；非免疫首次饿到 0 是 `enteredStarving` 且当 tick 即停止 Work；`Weakened` 不再一律 BrightRed。

### 3.7 v4 王国上行上报、两路肉压与反馈闭环（三态 `condition` 上报）

**王国知道什么**：`Kingdom` 持有 `std::map<residentId, ResidentStatusReport> lastReports_`、`manualMeatPressure_`、`hungerMeatPressure_`，以及综合 `demand_.meatPressure`。

- **上报**：`receiveReport(report)` 按 `residentId` 覆盖该居民最后报告。字段：`residentId, satiety, maxSatiety, hp, maxHp, condition, meatSatietyRestore`（`max*` 取自配置）。当前轮次删除旧 bool `weakened`，改 `ResidentCondition condition = Healthy`，另有内联 `isWeakened()`（仅 `condition==Weakened`）/`isStarving()`（仅 `condition==Starving`）派生 helper，不另存布尔副本；旧报告的三态语义不再用 `weakened=true` 表示非 Healthy。新局 `reset` 清空 `lastReports_`；开局四名出生后立刻在据点内上报（满值/Healthy）并刷新 → 两路皆0。
- **每 tick 上报与刷新（⑥-3）**：仅此刻 `base.contains(position)` 的居民调用 `makeStatusReport` 上报（带当前 `condition`）；随后**每 tick 无条件**调用 `refreshMeatPressure(game.meat, cfg.kingdom, cfg.resident)`。野外者不更新报告，其旧报告会一直保留到下次回据点覆盖或新开一局；因此“上报饥饿/上报虚弱/上报饥饿态”都是王国账本口径，可能滞后于活体：`上报虚弱` 仅统计上报 `Weakened`，`上报饥饿态` 仅统计上报 `Starving`，`上报饥饿` 仍按最后报告 `satiety<=阈值`（不看 condition）。⑥-2 吃生肉先发生，故 ⑥-3 上报的是吃后/扣血后的饱食血量与三态、扣后的肉库存；吃到 `satiety_>0` 的 Weakened/Starving 在 ⑥-2 已恢复 Healthy，故上报 Healthy。
- **饥饿肉压（`hungerMeatPressure_`）公式（三态版）**（默认 `hungerReportThreshold=80, hungerTargetSatiety=90`，基础 `meatSatietyRestore=5`、猎人通过 `report.meatSatietyRestore` 上报 `10`）：

```
defaultRestore = max(1, meatSatietyRestore)                           // 默认 5（回退值）
need = 0; anyCrisis = false
对 lastReports_ 中每条报告（按 residentId 升序）:
    if report.satiety <= hungerReportThreshold:                       // 默认 <=80 算上报饥饿
        restore = report.meatSatietyRestore > 0 ? report.meatSatietyRestore : defaultRestore
        gap = max(1, hungerTargetSatiety - report.satiety)            // 默认 90 - satiety，至少1
        need += ceil(gap / restore) = (gap + restore - 1) / restore  // 猎人 80->90 需 1 块，其余需 2 块
    anyCrisis = anyCrisis || report.isWeakened() || report.isStarving() // 不看是否过饥饿阈值；仅认 Weakened/Starving

autoDeficit = max(0, need - max(0, 当前肉库存 game.meat))             // 还差几块
肉批次 batch = max(1, 刷新后的 meatBatchSize)                         // 默认 6
hunger = clamp(floor(autoDeficit * 100 / batch), 0, max(0, pressureMax))
if anyCrisis && 当前肉库存 <= 0: hunger = max(0, pressureMax)         // 任一上报 Weakened 或 Starving 且一块肉都没有：应急拉满
```

  例：非猎人饱食80 → `ceil(10/5)=2` 块；猎人饱食80 → `ceil(10/10)=1` 块；四名（3非猎人+1猎人）都报80、库存0 → `need=7` → `floor(7*100/6)=116` 夹到100；tick302 #1 吃掉首块肉后 `need=5 → floor(5*100/6)=83`，即刻回落。**三态应急保底只看报告中 `report.isWeakened() || report.isStarving()` 与当前肉库存是否 ≤0**：`Weakened`（仅虚弱）或 `Starving`（仅饥饿）任一为真且库存0即拉满到 `max(0,pressureMax)`；不是只看旧 `weakened` 布尔，也不把两者混为同一计数。块数估算本身仍只看 `satiety<=阈值` 与每块恢复量，不按 condition 加权。
- **手动肉压（`manualMeatPressure_`）公式**：`manual = clamp(floor(max(0, targetMeat - max(0, game.meat)) * 100 / max(1, 肉批次)), 0, pressureMax)`。它只由手动目标与当前库存决定；`requestMeatBatch`、`stopAll`、`onDelivered(Meat)` 以及每 tick 的 `refreshMeatPressure` 都会按此式重算它（`refresh` 还会先按配置刷新批次）。
- **直接叠加**：`demand_.meatPressure = clamp(manualMeatPressure_ + hungerMeatPressure_, 0, pressureMax)`。两路各自先夹到上限再相加再夹一次，不互相覆盖；例如 `manual=50, hunger=50 → 100`；两路都100时最终仍100。群体层只读最终 `demand_.meatPressure`：p=100 → `Hunt weight=1.000`；p=66 → `weight=0.660`。
- **这是每 tick 重算的响应式反馈**：⑥-3 必刷新，所以交货抬高库存、吃肉降低库存并改善上报、饱食继续下降使上报跨线，都会改变下一轮 manual/hunger/composite。压力不是“一次交货永久归零”的闩锁：库存被吃空后饥饿需求仍在就会回到高位；反过来也可能回落后再升。实测种子7中 manual 全程0，仅靠 hunger 就驱动了完整打猎—交货—吃肉循环。
- **只读访问器**：`Kingdom::manualMeatPressure()`、`hungerMeatPressure()`、`reportedHungryCount(kcfg)`（最后报告中 `satiety<=threshold` 条数，不看 condition）、`reportedWeakenedCount()`（**仅最后报告中 `condition==Weakened` 的条数**）、**`reportedStarvingCount()`（新增，仅最后报告中 `condition==Starving` 的条数）**、`lastReportOf(id)`（指针或 `nullptr`）、`reportCount()`、`demand()`。摘要/`--trace` 读取口径见 §7/§9/§10；三者数的是王国收到的最后报告，不等于此刻活体数量。

#### 实测：seed 7 自主闭环与三态观测（当前轮次，lead 提供的本轮构建实测）

以下为当前三态构建在同一默认配置下的实测观测（指纹只对该配置成立，不是常量；文档侧未重跑构建/测试）：

| 场景 | 当前指纹 | 王国摘要（最后上报口径） | 活体终态（实测） |
| --- | --- | --- | --- |
| 无按键 600 tick | **`c1ad3b3e3576c953`**（与 Round 1 同值） | 上报饥饿 3 / 上报虚弱 0 / 上报饥饿态 0；累计交肉 13 = 累计吃肉 13、肉库存 0 | 4 人全部 **Healthy**、全员 hp100；终态饱食 `#1/#2/#3/#4=95/80/20/70`（#3 猎人 sat20 仍 Healthy，尚未饿到 0） |
| 无按键 1000 tick | **`d99ee5bacbcf3bd8`**（旧 Round 1 `35a17a30d91dcc55` 已被取代） | 上报饥饿 2 / 上报虚弱 1 / 上报饥饿态 0；累计交肉 29 = 累计吃肉 29、肉库存 0 | `#1` 伐木工 `Idle` sat99 hp100 Healthy；`#2` sat89 hp100 Healthy；`#3` 猎人 `(20,20)` `Return` 空手、据点内 sat0 hp100 **Weakened [虚弱]**；`#4` 矿工 sat59 hp100 Healthy |
| 连续催木 600 tick（`111111` + 594 `.`） | **`6893b382e8211b53`**（旧 Round 1 `8746415607a830ea` 已被取代） | 上报饥饿 3 / 上报虚弱 0 / 上报饥饿态 0；木材 12（目标 30、缺口 18）、剩余树 3、肉库存 0、累计交肉 19 = 累计吃肉 19 | `#1` 伐木工 `(29,23)` `Idle` 据点内 sat22 hp100 Healthy；`#2` 伐木工 `(29,11)` `Return` 背木1/1 野外 sat10 hp100 Healthy；`#3` 猎人 `(20,38)` `Return` 背肉1/3 野外 sat0 hp100 **Weakened [虚弱]**；`#4` 矿工 `(25,26)` `Idle` sat95 hp100 Healthy |
| 无按键 3000 tick（`--trace 10`，300 个采样行；最终门控 smoke trace E2E） | **`026894d6828b00e6`**（本轮新增长程指纹） | trace 终态累计交肉 87 = 累计吃肉 87（该行来自 trace 口径；摘要/trace 详情见 §8.2） | 矿工 `#4` tick2320 首次采样 Starving（hp100，进入当 tick 不扣血），tick2330 hp99，tick2530 吃肉恢复 Healthy（sat4 hp79）后再度饥饿，tick3000 sat0 hp53、weak=0/starving=1；猎人全程 hp100、Weakened 采样 231 次、活体 starving 恒 0；终局 `--plain` `[虚弱]` 恰 1 处、`[饥饿]` 恰 1 处 |

- **无按键 600 tick 解读**：Round 1 历史记录中 tick300 首次自主上报饥饿（四名 Idle 100→80，3 非猎人各 2 块 + 猎人 1 块 → `need=7` → `hunger=100`）、tick302 首块肉入库并被 #1 吃/肉压 100→83 的节奏仍是该闭环的历史基线；本轮 600 tick 摘要、四人 Healthy 与指纹确认该节奏保持。13=13 且库存 0。
- **无按键 1000 tick 解读（本轮关键变化）**：旧 Round 1 在同一场景得到“全员 hp100、0 虚弱、猎人 sat0 仍免疫”，**当前“全员 0 虚弱”不再成立**。现在猎人 `#3` 在 `(20,20)` 回到据点内、状态 `Return` 空手、`sat=0 hp=100`，生理为 **`Weakened [虚弱]`**——它进了 Weakened 而不是 Starving，所以不扣血、仍能持续供肉；其 `hp` 仍为 100。又因它在据点内，⑥-3 把 `condition=Weakened` 上报给王国，故摘要 `上报虚弱 1`、`上报饥饿 2`（按饱食≤80计）、`上报饥饿态 0`（无人 Starving）。终态肉库存 0、29=29。
- **连续催木 600 tick 解读**：两名非免疫伐木工 `#1/#2` 在精确门控保护下均为 Healthy（sat22/10、hp100，没有 Starving/扣血）；`#4` 矿工 Healthy。`#3` 猎人 sat0 为 **Weakened**（不再是旧口径“仍免疫不虚弱”）：它正野外 `Return` 背肉 1/3，仍可正常归巢交货；因它在野外，其 Weakened **不上报**，所以摘要 `上报虚弱 0`、`上报饥饿态 0` 并不与活体 Weakened 矛盾。渲染层按活体三态把该猎人显示为亮黄 `[虚弱]`（手持行亮黄+` [虚弱]`）；旧 Round 1 文档里“右栏无任何 `[虚弱]`、全员未虚弱”的结论已作废。`上报饥饿 3` 仍是 `satiety<=80` 人数口径。
- **最终 smoke 长程 E2E 补充（seed 7，详见 §8.2）**：1000 tick trace 中猎人 `#3` 在 tick700 首次被采样为 `Weakened`（hp100、weak=1、starving=0），tick700..1000 共 31 个采样点恒为 Weakened、全程 hp100/活体 starving=0，弱化后仍有 17 个采样点为 `Work`；首次采样到弱化时累计交肉 20，此后仍供肉 9 块至终态 29。3000 tick（`--trace 10`，300 行）中非免疫矿工 `#4` 于 tick2320 首次被采样为 `Starving`（hp100，当 tick 不扣血）、tick2330 hp99、tick2530 吃肉恢复 `Healthy`（sat4 hp79）后再次饿到 Starving，终态 tick3000 sat0/hp53/weak=0/starving=1；矿工全程 Starving 采样 61 次、Weakened 恒 0，猎人全程 hp100、活体 starving 恒 0、Weakened 采样 231 次；终态交肉 87 = 吃肉 87。`--plain` 最终帧 3000 tick 为 `[虚弱]` 1 处 + `[饥饿]` 1 处；`--color` 实测 Weakened 相关（地图格 `R` 或 `@`/状态行/手持行/标记）为 ANSI 93 亮黄、Starving 相关（地图格 `o`/状态行/手持行/标记）为 ANSI 91 亮红。
- **旧指纹作废声明**：Round 1 旧二态构建的无按键 1000 tick `35a17a30d91dcc55` 与催木 600 tick `8746415607a830ea` 只是历史值，均已被当前新指纹 `d99ee5bacbcf3bd8` / `6893b382e8211b53` 取代；600 tick `c1ad3b3e3576c953` 在本轮仍复现；**新增 3000 tick 长跑当前指纹 `026894d6828b00e6`**（最终门控 smoke trace）。旧 Stage 2 的“#2 sat15 抗命 / #1 白饿弱 sat0 hp98”早已被精确门控 + B2 取代。

#### 实测：停工 `0/S` 后手动肉压可以重新出现（v4 重要推论）

- v3 里三项库存只增不减：停工把目标冻结为当时库存后缺口恒0，所以“停工后压力保持0”对木/铁仍成立。**v4 肉库存会被吃**：⑥-3 每 tick 仍调用 `refreshMeatPressure`，用冻结的手动目标减最新库存重算 manual；一旦 `game.meat` 被吃到低于停工目标，`max(0, targetMeat - meat)` 重新为正，手动肉压按同一公式重新出现，并与仍然保留的饥饿肉压相加。`stopAll` 清掉的只是当刻手动目标对应的 manual 值（置0后重算），不是永久免于手动缺口。
- `stopAll` 也不清 `lastReports_` 和 `hungerMeatPressure_`，所以按 `0/S` 当刻及之后综合肉压仍可能 >0，猎人可能继续出猎。
- Round 1 旧二态构建的脚本历史实测（`tools/smoke_test.ps1`，仅作历史基线）：按 `0` 的脚本后段观察到 `manualMeatPressure=16`、`combined=16`；按 `S`（tick160，脚本 `123`+156空+S+40空）实测停时冻结目标为木4/肉3/铁3，t160 同 tick 吃肉使库存3→2，⑥-3 即回升 `manual=16`、`hunger=33`、`combined=49`；t179 吃空库存后 `manual=50`、`hunger=100`、综合 `combined=100`；t200 终态维持 `manual=50/hunger=100/combined=100`、累计交11=吃11、上报饥饿2。以上为旧构建数值，仅作历史基线；本轮最终 smoke 计数见 §8/§11，本段不把旧数值当作本轮实测。停工时序与公式逻辑仍成立。
- 木/铁库存不会被消耗，停工后不会因消费反弹；晚到的肉仍入账抬高库存，之后被吃又可能压低——手动与饥饿两路都随公式动态变化。

### 3.8 精确物理往返饱食门控（Round 1，仅非免疫职业，零人为缓冲）

实现全部在 `src/resident.cpp` 内部（`buildTravelTables` / `quoteTrip` / `probeWork` / `ensureWorkTarget`），`map.h` 只保留原寻路接口，零侵入。方向固定 `kCardinalDirs`（Up,Down,Left,Right），确定性最小堆键 `(sumCost,rowMajorIndex)`，地形代价统一 `Resident::terrainMoveCost(Tile)`（Floor=1、Water=2、Wall/Ore=0），移动基础间隔 `I=max(1,rcfg.moveIntervalTicks)`。

- **前向单源加权 Dijkstra（去程）**：从 `position_` 出发，`occupiedByOthers` 视为不可走（与 `findPathAvoiding` 一致），`sumGo[position_]=0`；从 `u` 扩展到可走且未占的邻居 `v`，边权 `edge=(u==position_)?0:I*terrainMoveCost(map.at(u))`。抵达站位 `s`：若 `s==position_` 则 `T_go=0, cdArrive=moveCooldown_`；否则 `T_go=max(1,moveCooldown_)+sumGo[s]`、`cdArrive=I*terrainMoveCost(map.at(s))`。
- **反向多源加权 Dijkstra（回程）**：种子为 `base` 矩形内全部 `inBounds && isWalkable` 格，`sumBack[b]=0`；反向 `v -> u` 要求 `u` 可走且 `!base.contains(u)`，边权 `edge=base.contains(v)?0:I*terrainMoveCost(map.at(v))`（对应正向从据点外 `u` 踏入 `v`）。若 `base.contains(s)` 则 `T_back=1`（下一 tick 在据点内直接交货）；否则 `T_back=max(1,c_ret)+sumBack[s]`，`sumBack[s]` 不可达则跳过该站位。
- **作业读条与回程起始冷却**：`c_ret=max(0,cdArrive-T_work)`。伐木工 `needed=max(1,resourceInfo(Tree).harvestTicks)`（默认 6）：若 `hasTarget_ && claimedEntityId_==tree.id && position_==tree.position` 则 `T_work=max(1,neededTicks_-progress_)`，否则 `T_work=needed`。矿工 `needed=max(1,rcfg.minerMineTicks)`（默认 10）：若 `hasTarget_ && hasOreClaim_ && claimedOrePos_==orePos && position_==stand` 则 `T_work=max(1,neededTicks_-progress_)`，否则 `T_work=needed`。猎人默认免疫不进入此门控（若配置关闭免疫特质，其 `T_work=0`，仅按同一加权去回程框架计）。
- **精确饱食门槛**：`T_trip=T_go+T_work+T_back`。当 `rcfg.satietyCostPerPoint>0 && rcfg.satietyDrainWork>0` 时，`deltaS=(satietyDrainAccum_+T_trip*satietyDrainWork)/satietyCostPerPoint`（整数向下取整，余数计入），`satietyRequired=deltaS+1`，保证终态 `satiety>=1`、不跌入 `Starving`（饥饿）；否则 `satietyRequired=0`。非免疫职业必须 `satiety_ >= satietyRequired` 才买得起，否则跳过该候选并置 `sawUnaffordable=true`。无任何人为 buffer、余量系数或估算折扣。
- **目标择优**：`probeWork` 只对 `roleTraits(role_,rcfg).immuneToHungerWeakening==false` 的职业启用。非免疫职业在所有买得起的候选目标/矿工站位中按 `T_trip` **严格更小**择优（平局保留先出现者）；矿工对同一矿格先选买得起且 `T_trip` 最小的合法站位，再在矿格间比较。`T_trip` 优先于曼哈顿距离（例：矿格 (30,25) 的西邻据点内站位 `T_trip=18`，北/南邻 22，东邻绕矿 30）。若存在可达但全部买不起的候选，`probe.found=false`、`probe.unavailableReason="饱食不足以完成往返"`，`Work` 不可行且 total=0 仍显示在候选表；据点内有肉时可选 `Rest` 留巢补给，无肉则 `Idle` 待命。
- **旧锁实时校验**：`ensureWorkTarget` 保留旧锁前会用本次精确账本复算旧目标/旧站位是否仍买得起。仍买得起则保留旧锁与进度（即使新目标 `T_trip` 更短也不无故换锁）；被队友挡路/绕行变长导致 `satiety_ < satietyRequired` 或不可达时，立即释放旧锁；若 `probe.found` 有别的买得起近目标则改认领它，否则 `Work` 不可行并在 `choose` 当 tick 自动切 `Return` 并清锁；`Return` 路径每 tick 避开实时占位重算，安全折返。
- **实测锚点（`verify` §24 / `smoke` §3、§9）**：默认配置、全平地据点 `[15..24]²`：相邻据点内树 `T_go=1,T_work=6,T_back=1,T_trip=8`，`accum=0` 时 `S_req=2`（多1点余数则 `S_req=3`）；平地/水走廊对照 `T_trip=14/20`、`S_req=3/5`（中间三格 Water 各 4 tick，实际涉水 tick20 交货时恰好剩 sat1）；据点内到外树 (35,20) `T_trip=56,S_req=12`；被挡路前 `T_trip=48,S_req=10` 恰好买得起，堵住下一格后 `T_trip=51,S_req=11 > sat10`，当 tick `Work` 不可行→`Return` 释锁，32 个 `execute` 后活着回据点（sat4/accum9/hp100、仍 Healthy、未进入 Starving）。

---

## 4. 一个 tick 的七段同步钟

```
① 王国层   消费本 tick 输入（无输入沿用旧值）：1->木目标=max(旧目标,库存)+5；2->肉目标=+6；3->铁目标=+9；
           0/S->三目标=各自当前库存；对应压力重算：木/铁按缺口公式；肉先把手动一路按缺口重算，再与
           已存饥饿肉压直接相加；无输入也沿用上一 tick ⑥-3 写入的综合压力                -> KingdomDemand【只读世界】
② 群体层   木/肉/铁三压力分别 -> Harvest/Hunt/Mine/Standby + 动态 beta -> 三条 GroupOrder   【只读世界】
③④ 个体层 4 人全部 decide()：据点内同步本职业令 -> 探测(非免疫精确门控) -> 四候选打分选态 -> Work 时独占认领/否则释放；
           仅 Starving 使 Work 不可行、野外 Starving 使 Return 不可行；Weakened 不阻断 Work/Return。全完成后才进⑤。
           只改自身决策与共享认领表                                                        【只读世界】
────────────────────────────────────────────────────────────────────────────────────────────────────────
⑤ 执行     固定顺序 #1->#2->#3->#4 execute()；实时维护 occupiedByKingdom。每人：
           开头递减 moveCooldown_/attackCooldown_/eatCooldown_ -> settlePhysiology 三态结算：
             饱食消耗（据点内 Idle 1× / 其余 3×，累计满15扣1）；satiety_<=0 分流：
             · 免疫职业（默认猎人）首次进 Weakened：enteredWeakened=true、cd=0、satietyDrainAccum_=0；
               绝不扣血、不回血、不释锁、不清目标、不改 state；当 tick 继续 Work/Return；
             · 非免疫职业首次进 Starving：enteredStarving=true、enteredWeakened=false、cd=max(1,10)；
               Work 中当刻 releaseClaim+clearTarget+state=Idle；进入当 tick 不扣血、不递减、保留余数；
             · 已 Starving：cd>0 则 --cd；cd<=0 扣 max(0,1) 血至 minHpFloor=1，仅 hp_ 实际下降置 tookStarveDamage=true，
               随后重装 cd=10；hp=1 后仍 Starving 但不再置 tookStarveDamage；余数保留；
           仅当 isStarving() && 在据点外：跳过全部状态动作（不移动/不工作/不归巢/不交货），只原地结算生理；
           Weakened 不冻结。否则执行当前状态动作：走一格/砍树/挥刀/采矿/归巢交货/Idle；
             Rest 回血仅 Healthy && satiety_>0 && hp_<maxHp：每 tick ++restHealAccum_，满10回+2血（封顶maxHp，实际回血置healedInRest）；
             Weakened/Starving 不回血并清 restHealAccum_；非 Rest 态也在 execute 开头清 restHealAccum_；
           末尾：据点内 Idle/Rest 且吃冷却0且饱食<=95 -> 只置 requestEatFood（不限 condition、不扣库存）。
           可改 map/资源场/认领表/个体生理与背负                                         【改世界】
⑥ 结算     1. 汇总 ActionResult：仅 delivered 按资源入账 game.wood/meat/iron；对应调 onDelivered 重算
             （肉只重算手动一路并与已存 hunger 叠加）；统计砍猎挖枯竭/enteredWeakened/enteredStarving/tookStarveDamage/吃生肉申请
           2. 按 #1..#4 审批吃生肉：仅 game.meat>=1 才 --game.meat 并 applyMeal；无肉不扣不恢复不置冷却
           3. 仅此刻据点内居民 receiveReport(makeStatusReport)（带三态 condition）；随后无条件 refreshMeatPressure(game.meat,...)：
              逐条读 report.condition：任一 isWeakened() 或 isStarving() 为真且当前肉库存<=0 -> hunger=max(0,pressureMax) 应急拉满；
              再按最后上报与扣完口粮后的肉库存重算 hunger 与 manual，并直接叠加写 demand.meatPressure
           4. 动态事件消息：交货/吃生肉/进入虚弱(enteredWeakened)/进入饥饿(enteredStarving)/饥饿扣血(tookStarveDamage)/
              砍倒树/击杀/采出铁矿/矿脉枯竭（正文<=90列，按详细→紧凑→兜底压缩，交货优先）
           5. tickWander(动物游荡) -> tickRespawn(自然刷新)                              【改世界】
⑦ 计时指纹 tick 已在开头+1；fingerprintOf 在渲染/--trace/摘要时现算（含王国两路肉压/带 condition 的上报、居民三态 condition_ 与全部生理字段）【观测】
```

- **①②③④ 都在任何世界改动之前完成**：四名个体全部决策完，⑤ 才开始执行；地图/资源/账本/生理/认领只在 ⑤⑥ 修改，③④ 只改自身决策状态与认领表（认领是只读 decide 末尾的共享写入，供后规划者立即看到），①② 只改控制器。
- **⑤ 的占位实时更新且先生理后动作**：第 i 人执行完立刻用其新位置更新，后面的人看到最新占位；序号大者可踏入序号小者刚腾出的旧格，反向不行，同 tick 换位不可能。生理结算使用当前位置与当 tick 选定状态；若跌到 0 则当 tick 起按新三态处理：免疫职业即时进 `Weakened`（不中断 Work/Return）、非免疫职业即时进 `Starving`（Work 中被释锁转 Idle，野外冻结），进入当 tick 均不扣血。
- **⑥ 的 v4 顺序是规格**：⑥-1 交货入账 → ⑥-2 吃肉扣库存并回调 `applyMeal` → ⑥-3 据点内上报并重算两路肉压 → ⑥-4 动态消息 → ⑥-5 先 `tickWander` 后 `tickRespawn`。因此同 tick 刚交的肉可当 tick 被吃；⑥-2 `applyMeal` 使 `satiety_>0` 时 Weakened/Starving 立刻恢复 Healthy；⑥-3 看到的是吃后饱食、三态 `condition` 与扣后库存，对任一 `isWeakened()`/`isStarving()` 上报做零库存应急拉满；消息中的压力是刷新后的值；到期动物先从原地+四邻合法 `Floor` 空位中随机选一个（含原地不动），随后刷新补缺口的自然个体；新刷出的本 tick 不游荡，⑤ 已击杀的不参与。
- **0.5x 不进入逻辑**：`tickWorld` 没有时间/deltaMs 参数，冷却/消耗/读条/游荡/刷新全整数 tick。

### 状态指纹包含什么（v4 扩展；当前三态口径）

`fingerprintOf(game)` 固定顺序汇总，64 位 FNV-1a → 16 位小写十六进制；右栏显示完整值的末 6 位：

- `tick`；`GameMap::mixInto`：宽高/矿参数/**每格地形+剩余矿储量**；`ResourceField::mixInto`：四刷新计时器、`nextId_`、每实例 `id/position/type/origin/hp/moveCooldown`；
- `TargetClaimTable::mixInto`：条目数 + 按 key 有序的每条 `kind/entityId/tile.x/tile.y/owner`；
- **`Kingdom::mixInto`（v4 Stage 2；当前三态）**：据点 `base_`（`center/level/width/height`）→ 三套 `target,batchSize` → 三压力 `demand_.woodPressure, meatPressure, ironPressure`（肉为叠加后综合值）→ `manualMeatPressure_` → `hungerMeatPressure_` → `lastReports_.size()` → 按 `residentId` 升序每条报告 `residentId, satiety, maxSatiety, hp, maxHp, static_cast<int>(report.condition), meatSatietyRestore`。本轮 `condition` 以三态整型 `int(condition)`（Healthy=0/Weakened=1/Starving=2）入指纹，**替代旧 `weakened?1:0`**；随后内核账本 `wood,meat,iron`；
- 居民数组长度 + 每个 `Resident::mixInto`：id、职业、攻击/攻击冷却、位置/状态、目标/进度/所需tick、`hp,satiety,armor` → `satietyDrainAccum_, starveDamageCooldown_, eatCooldown_, restHealAccum_, static_cast<int>(condition_)`（**替代旧 `weakened_?1:0`**）→ 移动冷却、**`heldOrder_.task` + `weight` 的 double 位模式**、背负类型/数量/容量、实体锁/矿格锁/站位（已移除未复用的路径缓存字段与全部承诺期字段 `committedTicks_/stateWasChosen_/stateComplete_`）；最后 `Rng::draws()`。精确门控的 `TravelTables/TripQuote/S_req/T_trip` 是每次 `decide` 现算的只读瞬时量，不存储、不进指纹；`DecisionConfig::alpha/alphaGroupSuppression` 是策略参数同理。`condition_` 是行为状态（决定能否 Work/Return/回血与扣血），必须进指纹；摘要/trace 的 `生理=`、`starving=` 等只是读取它。

**不进指纹**：观测字段——`injections_`、`lastDecision_/lastCandidates_/decisionCount_`、消息与 TTL、倍速、暂停、渲染状态；v4 的 `Game::meatDeliveredTotal` / `meatEatenTotal` 累计观测只供摘要/`--trace`/验收，不参与决策也不进指纹。`lastReports_`、两路肉压与居民生理字段都是行为状态，均已进指纹；任何一项改变都会改变后续历史/指纹。

---

## 5. 世界生成、有限矿脉与寻路

```
carveBorders   四边封闭山体（永不覆写边框）
  -> growMountains  按 wallDensityPercent(夹0..60) 行优先撒初始墙，再做 wallSmoothingIterations(夹0..10，默认3) 轮同步元胞自动机聚团
  -> carveRiver     惯性整数随机游走 + 河宽1..3微变；避开 10x10 据点矩形与出生保护带，不碰外边框
  -> clearRect      整个 baseWidth x baseHeight 据点矩形强制 Floor（main 先把 MapConfig 的宽高对齐为 KingdomConfig 的值）
  -> clearArea      叠旧半径保护带：中心周围 max(1,spawnClearRadius)（默认3）内部置 Floor
  -> replaceOre     从"贴可达可通行格的内部山体边缘"选矿脉簇，不足时只用剩余合格边缘格补齐到 min(合格数, 簇数x每簇格数)
  -> pruneUnreachable 从出生点对 Floor/Water 洪水填充；不可达可通行格填回 Wall，并清掉孤立残岩
```

- **聚团山体**：八邻域墙数（出界按墙）——已是墙 ≥2 存活，平地 ≥4 生长为墙；每轮从上一轮快照同步计算。默认 10% 撒点经 3 轮成连续山包；`--walls 0` 完全不长山、不耗山体随机数。
- **河流**：横向或纵向随机；侧向为惯性整数随机游走：初始 `drift∈{-1,0,1}`，约 60% 保持当前 drift，否则重掷；撞走廊边界反向。河宽初始 1..3，每步 25% 概率 ±1 微调并夹在 1..3。
- **避让 10×10**：侧向走廊同时避开旧出生保护带 `lane ± (clearR+2)` 与据点矩形：`lowMax=min(maxLateral,min(lane-clearR-2,baseMinAcross-2))`，`highMin=max(minLateral,max(lane+clearR+2,baseMaxAcross+2))`。默认 50×50、10×10、`clearR=3` → 横向河的 y（或纵向河的 x）只落低侧 **`[2..18]`** 或高侧 **`[31..47]`**；整条河宽 1..3 都在走廊内，不会碰外边框/据点/出生保护带。两侧都可选时随机选一侧。
- **出生区与据点**：默认 `clearRect` 把整个 `[20..29]²` 置 Floor，所以河/山/矿都不落在 10×10 据点内；`spawnClearRadius=3` 的保护带 `[22..28]²` 只是保留的旧配置兼容项，不是据点范围。`main` 生成前同步 `MapConfig.baseWidth/Height=KingdomConfig` 同名字段，保证地图与 `KingdomBase` 是同一矩形。
- **矿脉**：默认 `oreClusters=3` × `orePerCluster=2` = 目标 6 格。候选只取内部 `Wall` 且四邻至少一格属于从出生点可达的 `Floor/Water`；成簇用 `Game::rng` 选种子并在八邻接（允许对角）的合格未用边缘格中随机扩展，极端种子不足时从剩余合格边缘格补齐到 `min(候选数,6)`，绝不埋进实心山体。`Ore` 只替换 `Wall`，不改变可通行区域，所有矿格四邻贴可达可通行格。`--walls 0` 无山无矿。
- **有限储量**：每格 `Ore` 生成写入 `oreReservePerTile=30`；每次成功挖掘 `actual=min(剩余储量, oreYieldPerMine=3)` → 每格恰 10 趟、共 30 铁矿；第 10 趟归零当刻 `mineOreAt` 把该格变 `Tile::Floor`（可通行，之后可为寻路/游荡/刷新所用，但不再是有储量的矿）。`GameMap::mixInto` 折入全部地形与每格储量，挖矿立即改指纹。右栏显示矿脉格数/总储量/每次产量。
- **连通性**：最终所有 `Floor/Water` 从出生点可达且唯一连通；外边框封闭；全部随机只来自 `Game::rng`。默认地图 50×50，尺寸下限 5×5。

| Tile | 可通行 | 挡视线 | 说明 |
| --- | :---: | :---: | --- |
| `Floor` | 是 | 否 | 平地；自然生态/游荡唯一落点；矿枯竭后变它 |
| `Water` | 是 | 否 | 河流；所有居民经过半速（每格4 tick 而非2 tick） |
| `Wall` | 否 | 是 | 山体/外边框；地图外也当墙 |
| `Ore` | 否 | 是 | 矿脉；不可通行；有限储量，挖空当刻变 `Floor` |

### NPC 专属加权寻路 + 单一移动代价函数

`GameMap` 只掌握客观地形与矿储量，不知道 NPC 类型/速度/据点/生态。找路代价由调用方传入：

```cpp
std::vector<Vec2> findPath(const Vec2& from, const Vec2& to,
                           const TileCostFn& tileCostFn) const; // 回调返回 <=0 视作不可走
```

- 唯一寻路入口 `findPath(from, to, tileCostFn)` 按固定 **kCardinalDirs（Up,Down,Left,Right）** 松弛，最小堆键 `(累计代价, 行优先格下标)` 稳定破平，只在严格更小时更新前驱。返回不含起点、含终点的最短路；起终点任一不可走/相同/空回调/不可达返回空（历史无用的二参等权重载与 `hasLineOfSight` 已清理）。
- 唯一地形代价 `Resident::terrainMoveCost(Tile)`：Floor→1、Water→2、Wall/Ore→0。居民每步重算最短路，回调为 `其他王国实体当前占位 ? 0 : terrainMoveCost(map.at(p))`；移动前再执行层校验一次。
- 寻路与移动冷却共用代价：`moveCooldown_ = max(1, moveIntervalTicks=2) * terrainMoveCost(next)` → 进入平地后每 2 tick 一格、水格每 4 tick 一格，**河中严格半速**；走水路还是绕陆路由同一代价决定，寻路代价与真实到达时间不漂移。

---

## 6. 世界生态：`ResourceField`（v3 原地扩展）

| 物种 | 符号/颜色 | 开局 `maxHp` | 产出 `yieldAmount` | `harvestTicks` | 游荡间隔 tick | 初始/自然上限 | 刷新间隔 tick | `minSpacing` |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `Tree` 树 | `T` Green | 0（不可攻击） | 1 木材 | 6 | 0（静止） | 12 / 12 | 120 | 3 |
| `Cow` 牛 | `C` Yellow | 30 | 3 肉 | 0 | 16 | 3 / 3 | 240 | 4 |
| `Sheep` 羊 | `S` BrightWhite | 20 | 2 肉 | 0 | 12 | 4 / 4 | 180 | 3 |
| `Chicken` 鸡 | `k` BrightYellow | 10 | 1 肉 | 0 | 8 | 5 / 5 | 150 | 2 |

- **实例**：`Resource{type, position, origin∈{Natural,Kingdom}, id, hp, moveCooldown}`。`makeResource` 是唯一造物入口：`id=++nextId_`、`hp=maxHp`、`moveCooldown=moveIntervalTicks`。`spawn` 开局清空并令 `nextId_=0`，id 从1按生成顺序递增、永不复用；`nextId_`、hp、冷却、位置、计时器都进指纹。
- **受伤/击杀 `damageById(id, damage, outYield)`**：先置 `outYield=0`。id0/找不到→false。非动物（含 Tree）、maxHp<=0 或 hp<=0→false 不改状态。否则 `dealt=max(0,damage)`，`hp=max(0,hp-dealt)`；若 hp<=0→`outYield=yieldAmount`（Cow3/Sheep2/Chicken1）并**立即移除**该动物；未死 `outYield=0`。返回 true 只表示合法命中存活动物，**`outYield>0` 才代表击杀**；0伤害命中 true 不掉血；负伤害按0；无治疗。猎人每刀10、间隔4 tick → 牛3刀、羊2刀、鸡1刀，致命一刀才掉肉。
- **动物游荡 `tickWander`（⑥ 先，无 base 参数）**：按 `resources_` 顺序原地更新。对动物且间隔>0：先 `moveCooldown` 减1，未到0不动；到0时重置为间隔并构造选项：**原地不动（永远有）** + 四邻 Up,Down,Left,Right 中 `Floor` 且当前无其他世界实体的格（不含对角，不进 Water/Wall/Ore/越界）；`rng.pick` 等概率选一个。初始冷却=间隔 → 开局后第 interval 个 ⑥ 首次尝试（Cow16/Sheep12/Chicken8 tick）。**没有逃跑 AI**、不因受伤改变路线、不避开据点或居民；合法邻格为空时原地且不耗随机数。
- **自然刷新 `tickRespawn(map,cfg,rng)`（⑥ 后，无 base 参数）**：每物种独立整数计时器。仅当 `countNatural(type) < max(0,naturalCap)` 且 `respawnIntervalTicks>0` 时逐 tick +1；满间隔尝试补 1 个 `Natural`：候选为 `Floor` 且无世界实体的格，洗牌后优先满足 `minSpacing`（与任意世界实体曼哈顿≥间距），都太密则退回候选首格保证数量；成功清零计时器，失败（无可用 Floor 空格）保持到期值下 tick 重试。满额/上限0/间隔≤0 → 计时器清零且**不消耗随机数**。刷新在游荡后，新个体本 tick 不游荡。
- **开局 `spawn(map,cfg,rng)`**：按 Tree→Cow→Sheep→Chicken，`want=min(max(0,initialCount),max(0,naturalCap))`；候选=所有 Floor 且无世界实体的格，洗牌后第一轮按 `minSpacing` 贪心，第二轮放宽间距补足 want。**数量是约束，间距是偏好**。全部 `origin=Natural`。
- **来源 `SpawnOrigin`**：`Natural` 计入自然数/自然上限，会被自然刷新补充；`Kingdom` 不占自然上限、不计入自然数，仅由 `add(type,pos,Kingdom)` 放入（预留给未来王国培育）。`add` 是直接放置接口：只检查类型合法、坐标非负、该格无世界实体；不检查地形/自然上限/据点（调用方负责合法地形）；成功即分配新 id、满血、满冷却。
- **与据点解耦**：`spawn(map,cfg,rng)`、`tickWander(map,rng)`、`tickRespawn(map,cfg,rng)` 均不接 `KingdomBase`（历史兼容重载已清理）。自然生成/刷新/游荡只认 `Floor` + 世界实体层内部互斥，不避开 10×10 据点、不看居民、不再有 `minDistanceFromSpawn`。世界实体可落在据点内/出生格上/与居民同格（跨层允许）；但任意两个世界实体永不同格。

---

## 7. 界面：方案 1A 左右分栏 + 严格全图（v4 Stage 2 观测台；当前三态生理着色与事件文案）

- **总尺寸**：左栏 102 列（50×2 内容+2 边框）+ 右栏 56 列（内宽54+2 边框）= **158 列**；高度 50 行地图 + 上下边框 = **52 行**。`frameWidth()/frameHeight()` 恒等于实际 `compose()` 输出。
- **固定取景**：`RenderState` 无 focus，`computeOrigin` 不读任何居民/资源坐标；完整视口 origin=(0,0)，显式小视口固定居中，越界格留空。
- **严格降级**：未传 `--view` 且终端 `< 所需宽 || < 所需高` → 只输出 64×7 等宽提示块（当前终端宽高、所需最小宽高、拉大窗口/调小字号、`--view` 调试提示），不画裁切帧；差 1 列/行也降级，窗口够大自动恢复。显式 `--view WxH` 绕过门控，宽夹 `10..400`、高夹 `6..400`，固定输出 `viewW×2+2+56` 列、`viewH+2` 行，右栏只显示内容前 `viewH` 行。
- **左栏颜色/字形**（每格2列，优先级 居民>资源>据点>地形）：居民格字形始终是当前状态字形，三态不新增字形：`Healthy` 用状态色 `o` 暗灰（Idle）/`@` 亮黄（Work）/`R` 亮绿（Return）/`z` 亮青（Rest）；**`Weakened`（虚弱）保持当前状态字形但整格颜色改为亮黄 `BrightYellow`**；**`Starving`（饥饿）整格颜色改为亮红 `BrightRed`**。实现 helper `residentConditionColor`：`isStarving()` 优先返回亮红，其次 `isWeakened()` 返回亮黄，否则返回 `residentStateColor(state)`。旧“`weakened()` 真一律 BrightRed”作废：亮红只表示 Starving，Weakened 是亮黄；由于 Healthy 的 Work 本来就是亮黄，左栏亮黄本身不能区分 Healthy Work 与 Weakened，需结合右栏 `[虚弱]`/手持行或摘要 `生理=`。资源 `T` 绿 / `C` 黄 / `S` 亮白 / `k` 亮黄；据点中心 `B` 亮青、其余据点内 Floor `.` 青色；普通 Floor `.` 暗灰、Wall `##` 白、Water `~~` 亮蓝、Ore `**` 亮紫。据点标记只覆盖 Floor。
- **右栏内容（正常游戏恰 50 行；`viewH=50` 全显示）**：

| 内容行 | 显示 | 颜色 |
| ---: | --- | --- |
| 1–3 | `TANK KINGDOM \| 王国观测台`；`Tick N \| 倍速 <0.5x/1x/...> \| 运行中/已暂停`；`种子 S \| 指纹 xxxxxx` | 标题亮青；运行行暂停亮紫/运行亮绿；种子指纹白 |
| 4–13 | 分隔线；`[王国库存] 木/肉/铁`；三组各两行：`木材/肉类/铁矿 库存 x \| 目标 y \| 缺口 z`（实际如 `木材 库存 0 \| 目标 0 \| 缺口 0`）+ `木/肉/铁压力 [10格条] p`（填充 `ceil(p*10/100)` 个 `#`；**第9行肉压力条显示的是手动+饥饿综合后的 `demand.meatPressure`**）；`据点 中心(25,25) \| 范围 10x10 \| 等级 1` | 小节亮蓝；数据白；压力 p≥80 亮红、1..79 亮黄、0 亮绿 |
| 14–18 | `[世界生态] 自然数/自然上限 \| 铁矿脉`；`Tree(T) 12/12 \| Cow(C) 3/3`；`Sheep(S) 4/4 \| Chicken(k) 5/5`；`铁矿脉 6 格 \| 总储量 180 \| 每次 3 铁矿`（数字随局面变） | 物种行绿；铁矿脉行亮紫 |
| 19–24 | `[第一层 王国 -> 群体]`：第20行 `木材: 压力 <wp> \| 缺口 <wd>/<wb>`；**第21行（v4 新格式）`肉类: 压力 <mp> (手<m>+饿<h>) \| 缺口 <md>/<mb>`**，其中 `mp` 是叠加后的综合肉压、`m=manualMeatPressure_`、`h=hungerMeatPressure_`、`md/mb` 为手动肉目标缺口/肉批次；第22行 `铁矿: 压力 <ip> \| 缺口 <id>/<ib>`；第23行静态提示 `压力=clamp(缺口*100/批次,0,100) \| 交货才降压`（v3 沿用文案，v4 肉压还每 tick ⑥-3 重算，实际口径以第21行为准） | 数据亮黄；公式暗灰 |
| 25–29 | `[第二层 群体 -> 个体]`：`木: <task> beta=0.xxx \| 提示>`、`肉: ...`、`铁: ...`；Standby 提示"无缺口待命归巢"，Harvest/Hunt/Mine 分别"有缺口派伐木/狩猎/采矿" | 亮青 |
| 30–38 | `[第三层 个体层] 4 名王国实体`：每槽两行。**状态行（文本格式不变）**如 `#1 伐木工 @ Work (24,25) 背负 木1/1 [据点内-已同步]`（`#3` 猎人、`#4` 矿工；野外标记 `[野外-沿用旧令]`；空手时也按职业显示对应 `木/肉/铁 0/容量`）。**v4 三态第二行**在手持令后追加饱食/血量：`    手持 <groupTaskName> beta=<%.3f> 饱<sat> 血<hp>`，然后 **Healthy** 无标记、整行 **BrightWhite**；**Weakened** 追加 ` [虚弱]`、整行 **BrightYellow**；**Starving** 追加 ` [饥饿]`、整行 **BrightRed**。例（Healthy）`    手持 Hunt [狩猎] beta=1.000 饱85 血100`；Weakened 猎人 `    手持 Standby [待命] beta=1.000 饱0 血100 [虚弱]`（整行亮黄）；Starving 矿工 `    手持 Standby [待命] beta=1.000 饱0 血93 [饥饿]`（整行亮红）。宽度仍只走 `displayWidth`，最坏行宽 **53 列 ≤ 内宽54**（最长任务名下含三态标签仍≤54，verify 守门；渲染统一裁到内宽54）。空槽 `#n [空槽]`+`    手持 -` | 状态行：`residentConditionColor(r)`（Healthy → 状态色 Idle暗灰/Work亮黄/Return亮绿/Rest亮青；**Weakened → BrightYellow**；**Starving → BrightRed**）。第二行：Healthy 含饱/血 **BrightWhite**；Weakened 整行 **BrightYellow**；Starving 整行 **BrightRed**；空槽暗灰 |
| 39–46 | 分隔线；`主观测 #1: <状态> <总分> [换]/[保持]`（亮黄）；`理由: ...`；`四项 自身 .. \| 群体 .. \| 环境 ..`、`     代价 .. \| 总分 ..`（白）；`Top3 #1/#2/#3 <状态> <分>`，选中追加 `[采纳]`、不可行追加 `[不可行]`（#1白，其余暗灰）。固定观察 `residents[0]`（默认 #1） | 见左 |
| 47–50 | `[事件消息]` 两行（白；v4 实时消息含交货/吃生肉/进入 Weakened（进入虚弱）/进入 Starving（进入饥饿）/饥饿扣血/砍倒/击杀/采出铁矿/矿脉枯竭；`message` 为空时由 main 填 `seed=.. 地图 WxH plain/彩色模式`，渲染器兜底 `...`；正文见下）；`[按键提示]` 两行（暗灰；main 实传 `1木材 2肉类 3铁矿 \| 0/S停工 \| [ ] 变速0.5x \| SPACE 暂停 \| R 重开 \| Q 退出`） | 白 / 暗灰 |

- **v4 动态事件消息（`main.cpp` ⑥-4，当前三态文案）**：每 tick 检查六类：`anyDelivery`（任一木/肉/铁交货>0）、`anyMeal`（吃生肉块数>0）、`anyWeakened`（`enteredWeakened>0`，仅免疫职业进 Weakened）、`anyStarving`（`enteredStarving>0`，非免疫职业进 Starving）、`anyDamage`（`tookStarveDamage>0`，仅 Starving 实际扣血）、`anyHarvest`（砍倒/击杀/采出/枯竭任一>0）。正文显示宽上限 **90 列**，发生时按详细→紧凑→兜底三层压缩，再经 `[事件消息] ` 前缀按 54 列折成前两行（TTL 90 tick，新局初始提示 TTL 200；六类皆无则本 tick 不覆盖旧消息）。居民代号按序号生成 `(居民#1,#2)` 形式。
  - **详细层**（直接拼发生段，总宽≤90 即用）：
    - 交货：`交货入库 木+<w> 肉+<m> 铁+<i> | 库存 木<W> 肉<M> 铁<I> | 压力 木<wp> 肉<mp> 铁<ip>`（压力为 ⑥-3 刷新后的值）。
    - 吃生肉：实际格式 `吃生肉%d块(居民%s) 饱食+%d 肉库存%d`，按每位进食者实际恢复量汇总（猎人 +10/其余 +5），库存为扣后值；旧文档的“每块饱食+5 / 共恢复饱食+…”不再精确。
    - 进入 Weakened（虚弱）：实际格式 `进入虚弱%d人(居民%s) 饱食0 不扣血仍可工作`，计数来自 `enteredWeakened`（默认猎人）。
    - 进入 Starving（饥饿）：实际格式 `进入饥饿%d人(居民%s) 饱食0 无法工作`，计数来自 `enteredStarving`（非免疫）。
    - 饥饿扣血：实际格式 `饥饿扣血%d人(居民%s)`，来自 `tookStarveDamage`（仅 Starving 且 hp 实际下降）。
    - 收获事件段（按发生项以 ` | ` 拼接）：`砍倒树: 木材记入背负, 回据点交货才入库降压` / `击杀猎物: 肉记入背负, 回据点交货才入库降压` / `开采铁矿: 铁矿记入背负, 回据点交货才入库降压` / `矿脉枯竭: 该格变为平地`。
  - **紧凑层**（详细正文 >90）：
    - **有交货时交货优先**：保留前缀 `交货入库 木+<w> 肉+<m> 铁+<i> | 库存 木<W> 肉<M> 铁<I>`，后接 ` | 吃生肉<eaten>块 入虚弱<enteredWeakened> 入饥饿<enteredStarving> 扣血<tookStarveDamage> 砍倒<felled> 击杀<killed> 采出<mined>`；若 `depleted>0` 再追加 ` 枯竭<depleted>`。这里“入虚弱”只计 `enteredWeakened`、“入饥饿”只计 `enteredStarving`；旧紧凑格式没有“入饥饿”。
    - **无交货**：按发生项依次拼 `吃生肉<k>块 余肉<M>`、`入虚弱<n>人`（仅 Weakened）、`入饥饿<n>人`（仅 Starving）、`饥饿扣血<n>人`、`砍倒树<f> 击杀猎物<k> 采出铁矿<m> 枯竭矿脉<d>`（anyHarvest 时四项全列），各段以 ` | ` 连接；只有吃到肉而没别的就只发第一段。仅砍/猎/挖/枯竭（无吃/进入/扣血）且仍超宽时退回旧紧凑提示 `事件: 砍倒树<f> 击杀猎物<k> 采出铁矿<m> 枯竭矿脉<d> | 回据点交货才入库降压`。
  - **兜底层**（紧凑后仍>90）：实际格式 `事件: 交木+%d 肉+%d 铁+%d 吃%d 弱%d 饥%d 血%d 伐%d 猎%d 矿%d | 肉%d 压%d/%d/%d`。其中 `弱`=`enteredWeakened` 人数、`饥`=`enteredStarving` 人数、`血`=`tookStarveDamage` 人数（三列独立）；`压` 顺序仍木/综合肉/铁。
  - 交货/吃生肉/进入 Weakened/进入 Starving/饥饿扣血是独立观测面；`enteredWeakened`、`enteredStarving`、`tookStarveDamage`、`healedInRest` 也进自检事件断言；摘要/trace 与事件文案的新口径见 §9/§10。
- **排版铁律**：所有行宽、补齐、折行、截断只用 `tk::terminal::displayWidth()`（中文/全角占2列），不按字节；对齐区禁用 Unicode 歧义宽度字符 `→ ← · β × （）`，统一 ASCII `-> <- | beta x ()`。16 色 ANSI 仅在颜色变化时写前景色；`--plain` 无转义（重定向自动启用，`--color` 强制彩色）。
- 渲染器**纯只读**：`RenderState` 只含只读指针/值快照，不修改世界、不调 Rng、不读现实时间。右栏仅正常运行时为 50 行；若外部构造的 `RenderState` 尚无决策或 Top3 不足 3 条，内容会少行，但右栏仍固定 50 行高、余下留空，帧尺寸不变。

---

## 8. 怎么验证它现在是好的

```powershell
.\build.ps1                              # 配置+编译 tank_kingdom.exe（零编译警告目标）
cmake --build build --target verify       # 编译自检器并复制到 build\verify.exe（同时保留 build\bin\verify.exe）
.\build\verify.exe                       # 当前精确验证入口：退出码 0、失败 0、输出“全部通过”
.\tools\smoke_test.ps1                   # 端到端回归：退出码 0、全部 [PASS]
```

全部零编译警告、全绿才算完成。**测试口径（实测）**：历史基线为 v2（`351 / 57`）、v3（`453 / 113`）、v4 Stage 1（`842 / 215`）、v4 Stage 2 旧提交 `95be6fb`（verify `863 / 863`、smoke `222 / 222`）；上一轮 v4 Stage 2 Round 1（旧二态构建）最终干净门控实测 verify `925 / 925`、smoke `223 / 223`，**仅作历史基线，不代表当前三态构建**。**本轮（生理三态拆分）最终门控实测**：verify 已实测 **1027 / 1027 通过、失败 0、退出码 0，5 个 GATE 全部 ok**；`tools/smoke_test.ps1` 实测 **277 / 277 通过、失败 0、退出码 0，全部通过**（总项数由上一轮 223 增至 277；新增 §9/§10 真三态端到端用例），其中 §1 对 verify 的核对为 `total=1027, fail=0, exit=0`、关键词 **27 / 27**。脚本保持 UTF-8 BOM=`EF BB BF`、CRLF=1082、无裸 LF，PowerShell 5.1 语法解析 0 错误。**最终干净构建**：GNU g++（MinGW-w64），编译选项 `-Wall -Wextra -Wpedantic -O3`；`.\build.ps1` 与 `cmake --build build --target verify` 均零警告零错误（`g++ --version` 实测：GNU g++ (MinGW-W64 i686-ucrt-posix-dwarf, built by Brecht Sanders, r6) 15.2.0）。smoke 的三态 trace/渲染/事件实测要点见 §8.2；本轮门控全部实测通过，旧计数仅作历史基线。CMake `verify` 链接后 POST_BUILD 复制到 `build\verify.exe`，同时保留 `build\bin\verify.exe`；精确验证可运行 `.\build\verify.exe`。

### 8.1 `verify.exe`（C++ 可执行规格）

`tools/verify.cpp` 已随当前生理三态规格同步更新，逐节输出 `[标题]` 与 `ok/FAIL`，末尾 `检查项 N 个，失败 M 个`，退出码 0 表示全过。**本轮最终实测（verify）**：检查项 **1027 / 1027 通过、失败 0、退出码 0，5 个 GATE 全部 ok**；最终构建使用 GNU g++（MinGW-w64）与 `-Wall -Wextra -Wpedantic -O3`，`.\build.ps1`、`cmake --build build --target verify` 均零警告零错误（`g++ --version` 实测：GNU g++ (MinGW-W64 i686-ucrt-posix-dwarf, built by Brecht Sanders, r6) 15.2.0）。`tools/smoke_test.ps1` §1 对 verify 的核对为 `total=1027, fail=0, exit=0`、关键词 **27 / 27**；新增三态断言随 5 个 GATE 全部通过，§9/§10 真三态 E2E 见 §8.2，本文不另列逐节断言摘要。历史 Round 1 旧二态构建的 verify `925 / 925` 及当时 §24 精确门控/B2 断言仅作基线追溯，不代表当前最终用例数；其精确门控锚点（`T_trip`/`S_req`、B2 压力梯度、Rest self 分值等）仍有效并保留在 §3.3/§3.8；旧“非免疫进虚弱 / 猎人 sat0 仍完全豁免且不虚弱”的断言口径已作废——当前猎人 sat0 进 `Weakened` 但仍可 Work/Return，只有 `Starving` 阻止工作。

### 8.2 `tools\smoke_test.ps1`（黑盒进程级）

驱动真实 `build/bin/tank_kingdom.exe`（`--script/--frames/--trace/--turbo/--plain/--view/--speed`），核对退出码、stdout 摘要/帧、stderr trace。**本轮最终门控实测（全部通过）**：`tools/smoke_test.ps1` **通过 277 / 总项数 277、失败 0、退出码 0**；总项数由上一轮的 223 增至 **277**（新增 §9/§10 真三态端到端用例）。脚本保持 **UTF-8 BOM=`EF BB BF`、CRLF=1082、无裸 LF**，Windows PowerShell 5.1 语法解析 0 错误。smoke §1 对 verify 的核对：`total=1027, fail=0, exit=0`，关键词 **27 / 27**。

- **seed 7 无按键 1000 tick trace（活体三态）**：猎人 `#3` 首次被采样为 `Weakened` 在 **tick700**（`hp=100, weak=1, starving=0`）；tick700..1000 共 **31 个采样点恒为 Weakened**，全程 `hp=100`、活体 `starving=0`；弱化后仍有 **17 个采样点为 Work**（Weakened 不阻断打猎），首次采样到弱化时累计交肉 20，此后仍供肉 9 块，终态累计交肉 **29**，位置 `(20,20)` 据点内 `Return` 空手；终态指纹 `d99ee5bacbcf3bd8`。
- **seed 7 无按键 3000 tick 长跑（`--trace 10`，300 个采样行；当前指纹 `026894d6828b00e6`）**：非免疫矿工 `#4` 在 **tick2320** 首次被采样为 `Starving`（`hp=100`，进入当 tick 不扣血）→ **tick2330 `hp=99`**（满 10 tick 首次扣 1）→ **tick2530 吃肉恢复 `Healthy`（`sat=4, hp=79`）**，之后再次饿到 `Starving` → 终态 tick3000 `sat=0, hp=53, weak=0, starving=1`。矿工 `#4` 全程 Starving 采样 61 次、Weakened 恒 0；猎人全程 `hp=100`、活体 `starving` 恒 0、Weakened 采样 231 次（仍持续供肉）；终态累计交肉 **87** = 累计吃肉 **87**。
- **三态渲染 E2E**：1000 tick `--plain` 最终帧恰 **1 处 `[虚弱]`、0 处 `[饥饿]`**；`--color` 中该猎人的地图格 `R`/状态行/手持行/标记均为 ANSI **93（亮黄）**，Healthy 的第二行（手持行）为 **97（亮白）**。3000 tick `--plain` 最终帧 `[虚弱]` 恰 **1 处**、`[饥饿]` 恰 **1 处**；`--color` 中猎人 `#3`（Weakened、仍在 Work）地图格 `@`/状态行/手持行/标记均 **93**，矿工 `#4`（Starving）地图格 `o`/状态行/手持行/标记均 **91（亮红）**——证明字形仍是四态字形、亮黄/亮红只由三态覆盖。
- **三态事件 E2E**：真实进程的详细层输出观测到 `进入虚弱1人(居民#3) 饱食0 不扣血仍可工作`、`进入饥饿1人(居民#4) 饱食0 无法工作`、`饥饿扣血1人(居民#4)`；兜底路径也被触发并输出三态独立计数（`吃3 弱0 饥0 血1` 等，`弱`只进 Weakened、`饥`只进 Starving、`血`只计实际扣血）。
- **历史口径对照**：Round 1 旧二态构建的 smoke `223 / 223` 与当时关键词（例如把“上报虚弱 0”或“右栏无 `[虚弱]`”当作全员不虚弱的证据）仅作历史基线，不能充当当前三态验收结论。当前正确口径见 §3.7/§11：无按键 600 tick 四人 Healthy、`上报饥饿3/上报虚弱0/上报饥饿态0`；1000 tick 猎人 sat0 在据点内上报 Weakened，故 `上报虚弱1/上报饥饿态0`；催木 600 tick 猎人野外 Weakened 未上报，故 `上报虚弱0/上报饥饿态0`，活体仍为 `Weakened [虚弱]`，两名伐木工保持 Healthy。

> ⚠ 版面断言量**显示宽度 `displayWidth`**，不是字节数。项目曾因按字节补齐导致面板变梯形，而按字节量的断言却通过了——错误断言比没有断言更危险。

---

## 9. 调试 / 自动化参数

```
世界
  --seed N          固定种子（0 = 随机；随机只用于选初始种子，不参与世界逻辑）
  --width N --height N --walls N --trees N  地图尺寸/初始墙密度%(生成夹0..60，0=空地无山无矿)/树初始数=自然上限(默认12)
  --view WxH        显式固定视口（也接受 W,H；例如 50x50、40x15）；不传=严格全图；W 夹10..400 H 夹6..400
观看
  --speed N         初始倍速：0.5/1/2/5/10/30/100/500 中取最近档（小数严格解析，平局取低档；无效则忽略保持1x）
                   0.5x：每帧仍 1 tick，仅帧后睡眠 33ms*2=66ms；不引入 deltaMs
无头 / 自动化
  --script KEYS     按 tick 注入：1/w 催木材  2 催肉类  3 催铁矿  0/S 全部停工  [ ] 变速(含0.5x)  SPACE 暂停  R 重开  Q 退出  . 空操作
                   一 tick 消费一个字符；未知字符当空操作；脚本耗尽自动退出；倍速只改一帧跑几个 tick/帧后睡眠
  --frames N        跑够 N 帧自动退出（一帧可能跑多个 tick；暂停或0.5x时每帧1 tick）
  --turbo           不 sleep，全速跑完（同一 tick 级输入下世界与正常速度逐位一致）
  --trace N         tick 数能被 N 整除的帧后往 stderr 打一行（含 tick=0 初始帧）；原有字段：16位指纹、木/肉/铁库存、三压力、树数、矿格数、居民数及每人角色/状态/坐标/背负；v4 行尾追加两路肉压/上报统计/累计交吃肉/每人饱食血量与活体 weak/starving 位及冷却（见下）；不污染 stdout
显示
  --plain / --color  关闭/强制 ANSI 颜色与光标控制；-h / --help 显示帮助（含 v4 Stage 2 Round 1 简介：alpha=1.5, alphaGroupSuppression=0.60, beta=1.0, 无承诺期, 精确加权往返饱食门控）
```

**v4 可观测输出（只读、不进指纹）**：

- **右上角指纹**仍是完整16位 FNV-1a 小写 hex 的末6位；完整16位在 `--trace` 与退出摘要里。
- **摘要（当前三态）**：在综合 `肉类压力` 之后依次新增 7 行：`手动肉压 : <manualMeatPressure>`、`饥饿肉压 : <hungerMeatPressure>`、`上报饥饿 : <reportedHungryCount>`、`上报虚弱 : <reportedWeakenedCount>`、**`上报饥饿态 : <reportedStarvingCount>`（本轮新增）**、`累计交肉 : <meatDeliveredTotal>`、`累计吃肉 : <meatEatenTotal>`；原有 `肉类压力` 为两路叠加后的综合值。口径：`上报饥饿` 仍是最后报告中 `satiety<=阈值` 条数（不看 condition）；**`上报虚弱` 含义收窄为只计上报 `Weakened`**；**`上报饥饿态` 只计上报 `Starving`**。居民摘要行尾追加 `饱食=<satiety>/<maxSatiety> 血量=<hp>/<maxHp> 虚弱=<是/否> 生理=<residentConditionName>`：其中 `虚弱=` **严格取 `r.isWeakened()`**（只有 Weakened 为“是”，Starving 也为“否”）；`生理=` 精确输出 `Healthy [健康]` / `Weakened [虚弱]` / `Starving [饥饿]`。累计交肉/吃肉仅观测（每局清零），不进指纹；上报三项来自 `lastReports_`，可能滞后于活体。
- **`--trace N` 行尾追加（当前三态）**：先全局一次 ` | manualMeat=<m> hungerMeat=<h> hungry=<上报饥饿人数> weak=<上报虚弱人数> meatIn=<累计交肉> meatOut=<累计吃肉> starving=<上报饥饿态人数>`——`hungry` 仍按上报 satiety≤阈值；`weak` **语义收窄为仅 `reportedWeakenedCount()`（上报 condition==Weakened）**；**末尾新增 `starving=<reportedStarvingCount()>`（上报 condition==Starving）**。随后每名居民一次 ` | #<i> sat=<satiety> hp=<hp> weak=<0/1 活体仅 Weakened> eatCd=<eatCooldown> starveCd=<starveDamageCooldown> starving=<0/1 活体仅 Starving>`——居民行 `weak`/`starving` 才是实时个体三态位，二者互斥（默认猎人 sat0 为 weak=1/starving=0；非免疫 sat0 为 weak=0/starving=1）。全局 `weak/starving` 是王国最后上报口径、可能滞后于活体；既有字段/正则不受影响（全部追加在行尾）。

---

## 10. 配置与"想改什么，改哪里"

`include/config.h` 是唯一数字源。**沿用关键默认**：据点宽高10（`kDefaultBaseWidth/Height`，MapConfig/KingdomConfig共用）、三批 **5/6/9**、pressureMax100、初始人数 **2/1/1**；矿 **每格储量30/每趟产量3**、oreClusters3/orePerCluster2、wallDensityPercent10/wallSmoothingIterations3/generateRiver=true/spawnClearRadius3；`ResourceConfig::species` 见第6节；`ResidentConfig` moveIntervalTicks2/carryCapacity1/hunterAttack10/hunterAttackIntervalTicks4/hunterCarryCapacity3/minerMineTicks10/minerCarryCapacity3；`DecisionConfig` alpha1.5/alphaGroupSuppression0.60/beta1.0/gamma0.0/delta0.0/switchMargin1.15（已删除 `commitTicks`）；`GroupConfig::harvestPressureThreshold1`；`GameConfig::frameIntervalMs=33`（已移除无读取点的 `tickMs`/`defaultSpeedMultiplier`）。

**当前生效参数（全部在 `include/config.h`；决策底座 v4 Stage 2 Round 1 + 生理三态）**：

| 参数 | 默认 | 含义 / 生效情况 |
| --- | ---: | --- |
| `ResidentConfig::satietyCostPerPoint` | 15 | 累计多少消耗点扣1点饱食 |
| `ResidentConfig::satietyDrainIdle` | 1 | 仅“据点内 + Idle”每tick累加的消耗点（1× → 15 tick/点） |
| `ResidentConfig::satietyDrainWork` | 3 | 其余所有状态/位置（含野外 Idle、Rest）每tick累加（3× → 5 tick/点） |
| `ResidentConfig::minHpFloor` | 1 | 饥饿扣血最低血量；仅 `Starving` 会扣血，`Weakened` 绝不扣血；绝不降到更低/删实体 |
| `ResidentConfig::starveDamageIntervalTicks` | 10 | **仅 `Starving`** 的饥饿扣血间隔：首次进入装填、当 tick 不扣不递减，之后 cd 递减至 ≤0 扣血并重装（下限按 `max(1,..)`）；`Weakened` 的 cd 恒 0 |
| `ResidentConfig::starveDamageAmount` | 1 | **仅 `Starving`** 每次饥饿扣血（`max(0,..)` 参与，只有 `hp_` 实际下降才置 `tookStarveDamage`；到 `minHpFloor` 后不再置真；Weakened 恒假） |
| `ResidentConfig::meatSatietyRestore` | 5 | 基础职业每块生肉恢复饱食（封顶 maxSatiety；不直接回血；恢复后只要 `satiety_>0` 即使 Weakened/Starving 立刻变 Healthy 并清扣血 cd） |
| `ResidentConfig::hunterMeatSatietyMultiplier` | 2 | **Stage 2 新增**：猎人吃生肉恢复倍率（`5 * 2 = +10`，并经上报透传给王国） |
| `ResidentConfig::hunterImmuneToHungerWeakening` | `true` | **Stage 2 新增，当前三态语义**：免疫饥饿扣血开关。true（默认猎人）饿到 0 进 **Weakened**（不扣血、不回血、仍可 Work/Return、豁免精确门控）；false 则按非免疫进 **Starving** 并受门控。名字沿用，不表示“不会虚弱” |
| `ResidentConfig::eatTriggerSatiety` | 95 | 据点内 Idle/Rest 可申请吃生肉的饱食上限（`satiety <= 95`，含等号） |
| `ResidentConfig::eatCooldownTicks` | 4 | 成功吃一块后置的吃冷却 |
| `ResidentConfig::restHealIntervalTicks` | 10 | **仅 `Healthy && satiety>0 && hp<maxHp`** 的据点内 `Rest` 每隔多少 tick 回一次血；Weakened/Starving 不回血并清 `restHealAccum_` |
| `ResidentConfig::restHealAmount` | 2 | **仅 Healthy 符合条件时**据点内 `Rest` 每次回血量（封顶 `maxHp`；仅实际回血置 `healedInRest=true`） |
| `ResidentConfig::restExitSatiety` | 90 | Rest 进食与退出饱食线：进食分支 `baseHasMeat && satiety<90` 不限三态；Healthy 满足 `satiety>=90 && hp>=maxHp` 后下一 tick decide Rest 不可行自动退出。Weakened/Starving 即使有 hp 缺口也不靠 Rest 回血 |
| `ResidentConfig::hungryReturnThreshold` | 50 | 非免疫职业野外空手 `satiety <= 50` 允许 `Return` 参与 `effectiveAlpha·selfUrgency` vs 群体 `Work` 博弈（Round 1 下满压倾向于先靠门控预防，半压/低压可自主回巢） |
| `KingdomConfig::hungerReportThreshold` | 80 | 上报 `satiety <= 80` 计入 `reportedHungryCount` 并参与补肉块数估算（不看 condition）；与仅计 Weakened 的 `reportedWeakenedCount`、仅计 Starving 的 `reportedStarvingCount` 是不同口径 |
| `KingdomConfig::hungerTargetSatiety` | 90 | 每位上报饥饿居民供王国估算补到的目标饱食线（块数向上取整） |
| `DecisionConfig::alpha` | **1.5** | **Round 1 动态注意力 B2 基础权重**；实际有效权重乘 `clamp01(1 - alphaGroupSuppression*groupUrgency)` |
| `DecisionConfig::alphaGroupSuppression` | **0.60** | **Round 1 新增 λ**：群体催单紧迫度对自身注意力的压制系数；满压 effectiveAlpha=`1.5*(1-0.6)=0.60`，Standby 不压制 |
| `DecisionConfig::beta` | 1.0 | 群体任务基准权重；实际系数 `beta * heldOrder_.weight` |
| `DecisionConfig::gamma` / `delta` | 0.0 / 0.0 | 环境/代价项仍关闭 |
| `DecisionConfig::switchMargin` | 1.15 | 唯一迟滞余量；无承诺期，当前不可行立即切换 |

| 想做的事 | 改哪里 |
| --- | --- |
| 地图尺寸/山密度/CA轮数/河开关/矿簇/矿储量与产量/据点保护宽高 | `config.h` 的 `MapConfig` + `src/map.cpp` 对应步骤；默认值同步 `ResourceField`/`KingdomConfig` 相关字段 |
| 生态数量/上限/刷新/间距、物种数值表（血量/产出/耗时/游荡间隔） | `ResourceConfig::species`；`src/resource.cpp` 的 `kResourceTable` + `include/resource.h` |
| 职业攻击/攻速/负重/移动间隔/矿工读条、动态 B2 权重、无承诺期与精确门控 | `ResidentConfig` / `DecisionConfig`（alpha/alphaGroupSuppression/beta/gamma/delta/switchMargin）；行为在 `src/resident.cpp` 的 `selfFit/buildAndScore/choose/buildTravelTables/quoteTrip/probeWork/ensureWorkTarget`；地形代价与 `map.h` 无需改动 |
| 饱食消耗/三态分流/仅 Starving 扣血/吃生肉恢复 Healthy/仅 Healthy Rest 回血 | `ResidentConfig` 的 `satiety*` / `minHpFloor` / `starve*` / `meatSatietyRestore` / `eat*` / `restHeal*` / `restExitSatiety`；`src/resident.cpp` 的 `settlePhysiology`（Healthy→Weakened/Starving 分流、仅 Starving 扣血）、`applyMeal`（任意非 Healthy 吃到 >0 立刻 Healthy）、`actRest`（回血仅 Healthy）、`execute`（仅野外 Starving 冻结）；审批在 `main.cpp` ⑥-2，事件计数 ⑥-4 |
| 上行上报阈值/目标线、两路肉压叠加、停工后公式行为 | `KingdomConfig::hungerReportThreshold / hungerTargetSatiety`、`pressureMax / meatBatchSize`；`src/kingdom.cpp` 的 `refreshMeatPressure` / `recalcPressure` / `stopAll`；⑥-3 在 `main.cpp` |
| Rest 回血资格与退出（仅 Healthy && sat>0 && hp<max）、healFloor=0.25、猎人豁免与特质（饿到0进 Weakened 不扣血、仍可工作、吃肉2×） | `ResidentConfig::restHealIntervalTicks / restHealAmount / restExitSatiety / hungryReturnThreshold / hunterImmuneToHungerWeakening / hunterMeatSatietyMultiplier`；`src/resident.cpp` 的 `actRest / selfFit / selfUrgency / settlePhysiology`；`RoleTraits` 仍是职业特质单一事实源 |
| 群体阈值/契合度表 | `GroupConfig` + `src/group.cpp` 的 `kFitTable` |
| 王国批次/压力上限/据点宽高/初始人数、据点几何与扩展口 | `KingdomConfig` + `src/kingdom.cpp`；`include/kingdom_base.h`（level 恒1，尚无自动扩张） |
| 认领/探测/碰撞/归巢空位排序/按职业同步 | `include/claim.h` + `src/claim.cpp`；`src/resident.cpp` |
| 铁矿石/生态游荡刷新/矿脉接口 | `src/map.cpp`、`src/resource.cpp`；指纹字段在各 `mixInto` |
| 终端版式/右栏内容/配色 | `src/renderer.cpp`；改完同步 `verify` 渲染节与 `smoke` 版式节 |

---

## 11. 已知边界（诚实清单）

- **决策底座（沿用 Round 1）已开启**：动态注意力 B2（`alpha=1.5, alphaGroupSuppression=0.60`）、线性饱食/血量、`healFloor=0.25`、无承诺期与精确往返饱食门控。`gamma = 0.0, delta = 0.0`（环境项与距离代价项）仍关闭。门控按每个 tick 的实时占位/位置/余数现算，不给 `Resident` 增加门控状态字段也不改 `map.h`。当前三态下 `Rest` 实际回血仅限 `Healthy && satiety>0 && hp<maxHp`；`Weakened`/`Starving` 不回血。
- **居民生理三态与职业特质边界（当前轮次）**：`satiety/hp` 动态，`armor` 仍恒0不参与。`satiety<=0` 时：**免疫职业（默认猎人）进 `Weakened`（虚弱）**——不回血、**绝不扣血**、不冻结、不打断 Work/Return，仍正常打猎、背肉归巢交货；**非免疫职业（伐木工/矿工）进 `Starving`（饥饿）**——不回血、每 10 tick 扣 1 血至 `minHpFloor=1`（绝不死亡/删实体）、不可 Work、据点外冻结。首次进入当 tick 均不扣血，仅 Starving 实际扣血才置 `tookStarveDamage`；Weakened 的 `tookStarveDamage` 恒假、`starveDamageCooldown_=0`。吃生肉只回饱食并（`satiety_>0` 时）使 Weakened/Starving 立刻恢复 Healthy、清扣血 cd，不直接回血、不清累加余数；回血仅据点 `Rest` 且 `Healthy && satiety>0 && hp<maxHp`（每10 tick +2，饱食≥90且满血退出），Weakened/Starving 不回血（但 Rest 进食分支不限三态）。猎人 `immuneToHungerWeakening==true` 豁免门控、吃生肉恢复 2×（+10）、野外不因饥饿空手折返（仅受伤折返；背货/待命等仍可归巢）。正常决策下精确门控使非免疫不接买不起的往返单，催木 600 tick 当前实测两名伐木工 Healthy/hp100。**旧“全员 0 虚弱 / 猎人永不虚弱 / 非免疫进虚弱”全部作废**：1000 tick 终局猎人在据点内 sat0 为 Weakened（上报虚弱1），催木 600 tick 猎人野外 sat0 为 Weakened（未上报故上报虚弱0），均不是 Starving。
- **王国知识与压力边界（当前三态）**：王国只认每名居民最后一次**据点内**上报（按 id 覆盖，含三态 `condition` 与 `meatSatietyRestore`）；旧 bool `weakened` 已删除，`isWeakened()` 仅认 Weakened、`isStarving()` 仅认 Starving、`reportedStarvingCount()` 只计 Starving。野外进入 Weakened 或 Starving 均不上报，王国只保留旧快照；所以摘要 `上报虚弱` 只数上报 Weakened（含义较旧布尔收窄）、新增 `上报饥饿态` 只数上报 Starving、`上报饥饿` 仍按上报饱食≤阈值，三者可能不同。`refreshMeatPressure` 每 tick 在 ⑥-3 重算：任一上报 `isWeakened()` 或 `isStarving()` 且当前肉库存≤0 → `hunger=max(0,pressureMax)` 应急拉满；公式与两路叠加不变。`stopAll` 冻结三项目标并保留上报与饥饿肉压，吃肉消耗库存低于冻结目标时手动肉压按公式重新出现。Round 1 旧二态构建的 `0/S` 脚本历史实测（`0` 后段 manual=16/combined=16；`S` 在 tick160 冻结肉目标3，同 tick 吃肉后库存2使 manual=16、hunger=33、combined=49，t179 库存0后 manual=50、hunger=100、combined=100，终态维持）仅作历史基线；本轮最终 smoke 计数见 §8/§11，本段不将旧脚本数值当作本轮实测。木/铁不被消耗，停工后仍保持0不反弹。
- **动物会动也可被猎杀，但没有逃跑/反击 AI、不繁殖**；只有 Cow/Sheep/Chicken 三种动物与 Tree，产出只分 Wood/Meat，没有皮革/羽毛等副产物。
- **矿脉可采且会枯竭，但铁矿只作库存与需求目标**；没有冶炼、工具、装备或建造消耗；`add(..., Kingdom)` 是预留接口（不占自然上限），当前没有生产建造系统。
- **据点 `level` 恒 1**：`width/height` 可配、已进指纹，但没有升级曲线或自动扩张逻辑；玩家仍不能直接指挥个体或凭空加库存，也不能直接喂食/改饱食血量。
- **没有怪物、难度曲线、存档/读档、胜负结束**；指纹只验证确定性，不能保存状态。
- **默认严格全图要求终端至少 158×52**；小终端请拉大/调小字号或用 `--view WxH` 固定视口调试（右栏会被视口高度截取）。
- **测试状态（实测）**：历史基线为 v2（351/57）、v3（453/113）、v4 Stage 1（842/215）、v4 Stage 2 旧提交（863/222）；上一轮 v4 Stage 2 Round 1（旧二态构建）最终干净构建实测 `verify.exe` **925 / 925 通过**、`tools/smoke_test.ps1` **223 / 223 通过**（其历史产物路径为 `.agy-dsh-loop/tk-v4-exact-gate-dyn-alpha/rounds/r001/artifacts/`），仅作历史基线，不代表本轮三态构建。**本轮（生理三态拆分）最终门控实测**：verify 已实测 **1027 / 1027 通过、失败 0、退出码 0，5 个 GATE 全部 ok**；`tools/smoke_test.ps1` 实测 **277 / 277 通过、失败 0、退出码 0，全部通过**（总项数由上一轮 223 增至 277，新增 §9/§10 真三态 E2E）；脚本 UTF-8 BOM=`EF BB BF`、CRLF=1082、无裸 LF，PowerShell 5.1 语法解析 0 错误。最终构建使用 GNU g++（MinGW-w64）与 `-Wall -Wextra -Wpedantic -O3`，`.\build.ps1`、`cmake --build build --target verify` 均零警告零错误（`g++ --version` 实测：GNU g++ (MinGW-W64 i686-ucrt-posix-dwarf, built by Brecht Sanders, r6) 15.2.0）。smoke 三态关键实测摘要：1000 tick 猎人 tick700 起被采样为 Weakened、31 个采样点恒 Weakened 且全程 hp100/活体 starving=0，弱化后仍有 17 个 Work 采样点、终态交肉29；3000 tick（指纹 `026894d6828b00e6`）矿工 tick2320 首次采样 Starving（当 tick hp100 不扣血）、tick2330 hp99、tick2530 吃肉恢复 Healthy（sat4 hp79）后再度饥饿、终态 sat0/hp53/starving1，猎人全程 hp100 且 Weakened 采样231次，终态交87=吃87；--plain 最终帧分别出现 1 处 `[虚弱]`/1 处 `[饥饿]`，--color Weakened 亮黄 93（地图格 `R` 或 `@`/状态行/手持行/标记）与 Starving 亮红 91（地图格 `o`/状态行/手持行/标记）均实测（详见 §8.2）。当前精确验证入口为 `.\build\verify.exe`（CMake POST_BUILD 复制，同时保留 `build\bin\verify.exe`）。
- `build.ps1` / `tools/smoke_test.ps1` 带 UTF-8 BOM；Windows PowerShell 5.1 读无 BOM 的 UTF-8 脚本会按 ANSI 解码，改 `.ps1` 请保留 BOM 与 CRLF。
