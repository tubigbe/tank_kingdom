# TANK KINGDOM

C++17 终端**鱼缸**。

> 玩家不操控任何角色。玩家在缸外面：调需求、变速、暂停，然后**看王国在它自己的控制程序驱动下怎么应对、怎么发展**。

当前是 **v4 Stage 2 Round 1（动态注意力 B2 + 精确物理往返饱食门控 + 猎人特质 + Rest 回血）**：默认完整的 50×50 世界——聚团山体、可涉水河流、山脚有限储量的铁矿脉、会游荡也会被猎杀的动物。王国有 **10×10 据点**与 **4 名居民：2 伐木工 + 1 猎人 + 1 矿工**；可分别手动催**木材 / 肉类 / 铁矿**，也可停工。界面仍是**左右分栏的严格全图**。

**v4 Stage 2 Round 1 新在哪**：在 Stage 2 已落地的饱食消耗、据点内上报、王国自主饥饿肉压、猎人特质与 `Rest` 休养回血之上，本轮完成个体决策三大升级：① **彻底删除承诺期**（`commitTicks` 与完成/已选标记全部移除，当前不可行当 tick 立即切换并释锁）；② **非免疫职业精确加权寻路往返饱食门控**（去程带占位加权 Dijkstra + 回程多源反向 Dijkstra + 精确剩余读条/冷却，零人为缓冲，含 `satietyDrainAccum_` 余数，买不起的目标根本不可行；猎人 `immuneToHungerWeakening==true` 完全豁免）；③ **动态注意力 B2**：`alpha=1.5`、`alphaGroupSuppression=0.60`，自身饥饿/血量用线性 `normalizeInverse`，`Rest` 回血底分 `healFloor=0.25`。旧 Stage 2 的猎人免疫虚弱/生肉 2×(+10)、`Rest` 每 10 tick +2 血（饱食 ≥90 且满血自动退出）继续生效。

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

### v4 自动行为：饿 → 虚弱 → 上报 → 自主催猎 → 吃生肉（都不需要按键）

- **饱食消耗**：开局饱食 100、血量 100。每 tick 结算一次：只有**据点内且当前状态 Idle** 累加 1 消耗点（1×），每满 15 点扣 1 点饱食 → **15 tick 扣 1 点**；其余所有状态与位置（据点内 Work/Return/Rest、任何据点外包括野外 Idle）累加 3 消耗点（3×）→ **5 tick 扣 1 点**。余数保留到下次；虚弱期间停止累加。
- **饿到 0 → 虚弱（猎人免疫）**：非免疫职业（伐木工/矿工）饱食首次跌到 0 的那个 tick 进入虚弱（`Weakened`），**当 tick 不扣血**，装填 10 tick 倒计时；之后每 10 tick 扣 1 血，最低到 **1 血**，绝不死亡、绝不删实体。**猎人特质**：免疫饥饿虚弱（饱食 0 也不进虚弱、不扣血、不打断打猎与归巢），保证食物链不断裂。
- **虚弱限制**：虚弱时不能工作（`Work` 不可行，note“虚弱饥饿，无法工作”；若正在 Work 中饿到 0，当 tick 立即释放目标转 Idle）。据点外虚弱者被冻结：即使背着货、状态是 Return，也不移动、不归巢、不交货，只能原地继续扣血；据点内虚弱者可待命、可正常回巢交货，也可以申请吃生肉。虚弱不改字形，但左栏地图与右栏状态行都把它染成**亮红**。
- **吃生肉与 Rest 回血**：仅当居民**在据点内、状态是 Idle 或 Rest、吃生肉冷却为0、饱食 ≤95** 时在 ⑤ 末尾申报请求；⑥ 内核按 #1→#4 顺序审批，库存 ≥1 才扣 1 块并回调进食——基础职业饱食 **+5**，**猎人 2×=+10**（封顶 100），若饱食变为 >0 则解除虚弱并清饥饿扣血倒计时，吃冷却置 **4**。吃生肉只回饱食不直接回血；**Stage 2 启用 `Rest` 回血**：据点内进入 `Rest` 且 `satiety > 0 && hp < maxHp` 时每 **10 tick 回 +2 血**，直到 `satiety >= 90 && hp >= maxHp` 自动退出。
- **动态注意力 B2 与自主回流**：`groupUrgency = (heldOrder_.task == Standby) ? 0 : clamp01(heldOrder_.weight)`，`effectiveAlpha = alpha * clamp01(1 - clamp01(alphaGroupSuppression) * groupUrgency)`，默认 `alpha=1.5`、`alphaGroupSuppression=0.60`；群体催单越急，个体分给自己的有效权重越低（满压 0.60，待命仍 1.50），群体项仍为 `beta * heldOrder_.weight`。自身饥饱 `hungry=normalizeInverse(satiety,0,maxSatiety)` 与受伤 `hurt=normalizeInverse(hp,0,maxHp)` 线性归一化，`selfUrgency=max(hungry,hurt)`；野外空手非免疫职业 `Return` 参与竞争（群体契合度归 0），猎人野外 `Return` 只看 `hurt`、不因饥饿空手折返。**非免疫职业的 `Work` 还须通过精确物理往返饱食门控**（§3.3/§3.8）；猎人完全豁免门控。`Rest` 回血中且未满血时 `healFloor=0.25`：待命期 `0.40 + 1.5*0.25 = 0.775 > Idle 0.700`，满压期 `0.60*0.25 = 0.150 << Work 0.850`。
- **据点内上报**：每个 tick 的 ⑥-3，仅此刻在据点内的居民把 `{satiety, hp, weakened, meatSatietyRestore}` 报给王国；王国按居民 id 覆盖保存最后一份，野外状态不上报、王国不心灵感应。王国已知的“上报饥饿/上报虚弱”都是这份最后报告的口径，可能滞后于活体。
- **两路肉压**：`手动肉压` 来自玩家的手动肉目标缺口；`饥饿肉压` 来自最后上报与当前肉库存（饱食 ≤80 视为上报饥饿，每人按 `ceil((90 - 饱食)/report.meatSatietyRestore)` 块估算——猎人按 10、其余按 5，汇总减去现有肉库存得块缺口，再按肉批次 6 换算为 0..100；若已知有上报虚弱且肉库存 ≤0 直接拉满 100）。最终 `肉压力 = clamp(手动 + 饥饿, 0, 100)`，直接相加不互相覆盖。王国每 tick 都重算，完整公式、`stopAll` 语义与实测见 **3.7**。

### 图例（左栏）

> v4：颜色列为**健康（Healthy）时**的状态色；任一居民虚弱（Weakened）时字形仍是它当前的状态字形，但颜色一律改为**亮红 BrightRed**（右栏状态行同理；详情见 §7）。

| 符号 | 颜色 | 含义 |
| --- | --- | --- |
| `o` | 暗灰 | 居民 `Idle`：待命 |
| `@` | 亮黄 | 居民 `Work`：按职业工作（伐木工/猎人/矿工都可能是 `@`；河里半速） |
| `R` | 亮绿 | 居民 `Return`：回据点 / 踏入即交货 |
| `z` | 亮青 | 居民 `Rest`：据点内进食/回血休养（每 10 tick +2 血；饱食 ≥90 且满血退出） |
| `B` | 亮青 | 据点中心（默认 (25,25)） |
| `.` | 青色 | 据点 10×10 内其余空平地（默认 x,y∈[20..29]） |
| `T` / `C` / `S` / `k` | 绿 / 黄 / 亮白 / 亮黄 | Tree 树 / Cow 牛 / Sheep 羊 / Chicken 鸡 |
| `##` / `~~` / `**` | 白 / 亮蓝 / 亮紫 | 山体 Wall（不可走、挡视线）/ 河流 Water（可走、不挡视线、任何职业半速）/ 矿脉 Ore（不可走、挡视线、有限储量，挖空当刻变平地） |
| `.` | 暗灰 | 普通平地 Floor：可走，自然生态生成/刷新与游荡唯一落点 |

一格只画一个对象，优先级 **居民 > 资源 > 据点标记 > 地形**：居民与世界实体可同格（跨层重叠允许），同格只显示居民；据点标记只覆盖普通平地（矿挖空成平地且位于据点内就显示青色 `.`）。字形是**状态**不是职业；右栏第三层 `#1 #2` 是伐木工、`#3` 猎人、`#4` 矿工。**v4 虚弱是叠加颜色不是新字形**：例如虚弱待命仍是 `o`，但颜色从暗灰变亮红。

---

## 3. 三层架构与 v4 Stage 2 Round 1 机制（动态注意力 B2 + 精确往返饱食门控 + 猎人特质 + Rest 回血）

```
王国层 Kingdom ──KingdomDemand{木压力, 肉压力=手动+饥饿, 铁压力}──▶ 群体层 KingdomGroup
  ▲   ResidentStatusReport{饱食,血量,虚弱} 仅据点内上报（上行）      │ 三条 GroupOrder：木 Harvest / 肉 Hunt / 铁 Mine（各带动态 beta 与契合度）
  │                                                                  ▼
  └──── ActionResult{交货类型/数量 + 事件标记 + requestEatMeat/enteredWeakened/tookStarveDamage} ◀────
        个体层 Resident ×4（2 伐木工 + 1 猎人 + 1 矿工；Idle/Work/Return/Rest × Healthy/Weakened 正交生理）
```

**只读快照进，申报出来；双向禁止心灵感应。** 通过 `include/contract.h` 通信；`main.cpp` 只编排。v4 新增一条上行：居民只在据点内上报自己的饱食/血量/虚弱，王国据此自主产生饥饿肉压；个体不能直接改库存或饱食，吃生肉必须经内核 ⑥-2 批准。

| 层 | 现在做什么 |
| --- | --- |
| **王国层** `Kingdom` | 木/肉/铁各一套**手动** `{target, batchSize}`（默认 5 / 6 / 9）；木/铁压力 = `clamp(floor(缺口 * 100 / 批次), 0, 100)`。v4 肉压分两路：`manualMeatPressure_`（手动目标缺口）+ `hungerMeatPressure_`（据点上报估算的饥饿缺口，默认阈值80/目标90），最终 `demand.meatPressure=clamp(手动+饥饿,0,压力上限)`；⑥-3 每 tick 都按 `lastReports_` 与当前肉库存重算饥饿路、并按冻结的手动目标与当前肉库存重算手动路。持有 `KingdomBase`：默认 `center=(25,25), level=1, width=10, height=10` → `[20..29]²` 共100格 |
| **群体层** `KingdomGroup` | 完全无状态纯函数：每职业只读自己那份压力；`p>0 且 p>=阈值(默认1)` → `Harvest/Hunt/Mine`、`weight=clamp01(p/100)`；否则 `Standby`、`weight=1.0`。狩猎读的是叠加后的 `demand.meatPressure`，不区分手动/饥饿来源 |
| **个体层** `Resident` ×4 | ③④ 只读：据点内同步本职业最新命令 → 精确往返门控探测目标（非免疫按买得起集合的 `T_trip` 择优）→ 四候选按动态 B2 权重打分**无承诺期即时选态**（虚弱使 `Work`/野外 `Return` 不可行）→ `Work` 时独占认领/校验旧锁；⑤ 固定顺序执行：冷却递减 → 生理结算（饱食消耗/虚弱/饥饿扣血）→ 未被冻结时走/砍/攻击/采矿/归巢交货 → 末尾申报吃生肉请求；⑥ 经内核落账/审批进食/上报刷新肉压 |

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
- **`ActionResult`**：`deliveredType/Amount` 只在 `Return` 踏入据点时非零（单一资源）；`treeFell`（本tick砍倒，Wood+1已入背）、`preyKilled`（本tick击杀，整只肉3/2/1已入背）、`oreMined`（本tick挖出`actual=min(储量,3)`已入背）、`oreDepleted`（本次挖后该格归零并变`Floor`）。事件本身不入库，只供消息/自检。**v4 新增**：`requestEatMeat`（据点内 Idle/Rest、冷却结束、饱食≤95 时申报吃1块生肉；内核批准扣库存后才生效）、`enteredWeakened`（本tick首次饿到0进虚弱）、`tookStarveDamage`（本tick虚弱扣血确实降低血量）。

### 3.2 三职业、四居民

| 职业 | 默认人数/序号 | 攻击 | 负重上限 | 工作参数 | 产出（先入背） |
| --- | --- | ---: | ---: | --- | --- |
| 伐木工 `Woodcutter` | 2 名 #1 #2 | 0 | 1 木材 | 站上树格读条 6 tick | 每棵 1 木材 |
| 猎人 `Hunter` | 1 名 #3 | 10（唯一有攻击力） | 3 肉 | 同格或四邻（不含斜）挥刀，每 4 tick 一刀 | 牛 3 肉（30hp/3刀）/ 羊 2 肉（20hp/2刀）/ 鸡 1 肉（10hp/1刀） |
| 矿工 `Miner` | 1 名 #4 | 0 | 3 铁矿 | 站到矿脉四邻可通行格读条 10 tick | 每趟 `min(该格剩余储量, 3)` 铁矿；默认每格 30 储量→10 趟挖空变 `Floor` |

- 开局按"伐木工→猎人→矿工"创建，id 1..N；默认出生格 `(24,25)`、`(26,25)`、`(25,24)`、`(25,26)`（据点内可用平地）。人数可配 `KingdomConfig::woodcutterCount/hunterCount/minerCount`。
- 三职业共用四状态骨架；`Work` 按职业分派。地形移动代价共用：Floor 1、Water 2，移动冷却 `max(1,移动间隔2)*cost` → 平地每 2 tick 一格、水里每 4 tick 一格（任何职业都半速）。
- **完成后立即转 `Return`**：砍倒/击杀/挖出矿的那一 tick 在 ⑤ 里直接置 `Return`，下一 tick 才按归巢规则走回，不要求先回中心（前提是健康；若 ⑤ 开头生理结算时饿到 0，见 §3.6：正在 Work 的行动被打断、转 Idle）。
- **v4 初值与正交生理**：每人 `satiety=maxSatiety=100`、`hp=maxHp=100`、`armor=maxArmor=0`（armor 仍恒0不参与）；另有独立的 `ResidentCondition::Healthy/Weakened`，可与任意状态组合。饱食/血量/虚弱详见 §3.6，吃生肉详见 §3.6 与 §3.7。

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

- **`selfFit`（Round 1 线性 B2）**：`Idle=0.0`、`Work=0.0`；`Return` 在据点内为 0，据点外非免疫职业取 `selfUrgency=max(hungry,hurt)`，免疫猎人只取 `hurt`（不因饥饿空手折返）；`Rest=max(selfUrgency,healFloor)`，其中 `healFloor=(state_==Rest && hp_<maxHp)?0.25:0.0`。待命期休养总分 `0.375+0.400=0.775 > Standby Idle 0.700`，不会被提前打断；满压期 `0.60*0.25=0.150 << Work 0.850`，不阻碍调度。
- **`Work` 可行（v4 Stage 2 Round 1）** = **不虚弱**（`!weakened_`，猎人免疫饥饿虚弱）**且**未满载（`carryingAmount_ < carryCapacity_`）**且**探测到可用目标；对非免疫职业，目标还须通过**精确物理往返饱食门控**：`satiety_ >= satietyRequired`（§3.8），否则跳过并令 `probe.found=false`、`Work.note="饱食不足以完成往返"`。`Top3` 仍列出不可行候选并标 `[不可行]`、分数0，但永远不会被选中。
- **`Return` 可行（v4 Stage 2）** = **不是“虚弱且在据点外”**，并且（背上有货，或野外待命/无活可干，**或**（在据点外且（非免疫职业 `satiety <= 50` 或 任意职业 `hp < maxHp`）））。野外仅因自身需求触发的空手 `Return` 其群体契合度记为 `0.0`，与 `effectiveAlpha·selfUrgency` 和群体 `Work` 竞争：半压 50% 下 sat=35 时有效 α=1.05、Return 自身分 `1.05×0.65=0.6825` 压过 Half Work `0.50×0.85=0.425`（门槛 0.48875）会主动回巢；满压 100% 下有效 α=0.60，sat=18 时 Return 仅 `0.60×0.82=0.492 < Work 0.850`，健康区间听令工作，真正买不起 / 途中被挡到预算不够时由精确门控把 Work 标为不可行并立即切 Return。猎人不因饥饿空手折返。
- **`Rest` 可行（v4 Stage 2）** = 在据点内，且（（仓库有肉 `baseHasMeat` 且 `satiety < 90`）或（`hp < maxHp` 且 `satiety > 0`））。野外、满状态、空仓满血、空腹无肉时均不可行（杜绝空仓躺平死锁）。
- **无承诺期即时切换**：`DecisionConfig::switchMargin=1.15`，已删除 `commitTicks` 及任何完成/已选标记。`choose()` 规则固定：① `best->state == state_` → 保持（`已是最优`）；② `!currentFeasible` → 立即切换（`当前状态已不可行`）；③ `!shouldSwitch(currentScore,best->total(),switchMargin)` → 保持（`优势不足切换余量`）；④ 否则立即切换并 `clearTarget()`（`分数更高`）。挑战者须超过当前分×1.15（当前分<=0 时 >0 即可）；切离 Work / 停工在当 tick 末尾释放自己的锁。
- **归巢**：若已在 10×10 据点内立即交货（有背货则整份申报并清空背负；空手也完成归巢，申报 None/0）。在外则每次走一步前收集据点矩形内**在界内、可通行（Floor/Water）、未被其他王国实体占用**的格，按到当前位置的曼哈顿距离升序（平局 y 小、再 x 小），依次尝试加权最短路，第一个有路的走一步；踏入矩形任意合法格的当 tick 立即交货。

### 3.4 禁止心灵感应：按职业同步

- 每个居民私有 `heldOrder_`（任务+权重）。每次 `decide()` 开头**仅当 `base.contains(position_)`** 才同步本职业最新命令：伐木工读木令（Harvest/Standby）、猎人读肉令（Hunt/Standby）、矿工读铁令（Mine/Standby）。
- 野外者探测、可行性、契合度、weight 全用旧 `heldOrder_`：催别的资源、按 `0/S`、队友交货导致压力下降，都不会立刻改变其任务或权重；必须等某 tick 在据点内由 decide 开头刷新。据点内同步后本 tick 立即生效；若在 ⑤ 刚踏入并交货，手持令下一 tick decide 才刷新。
- `heldOrder_.task` 与 `weight` 的精确 double 位模式都进指纹。右栏 `[据点内-已同步]`/`[野外-沿用旧令]` 按当前位置是否在据点内显示。
- **上行同样没有心灵感应（v4）**：个体只在 ⑥-3 且此刻在据点内时把 `{satiety, maxSatiety, hp, maxHp, weakened}` 上报给王国；王国只保存每人最后一次据点内上报（按 `residentId` 覆盖），不读野外活体状态，也不因压力变化远程给野外个体改令/投喂。野外虚弱者不会自动获得帮助。

### 3.5 严格独占认领与分层碰撞

**`TargetClaimTable`（别名 `ClaimRegistry`，`include/claim.h`）**是全体居民共享的行为状态：

- 两类键：`TargetKey::entity(EntityId)` 用于树/牛/羊/鸡（按确定性唯一 id，**动物游荡不脱锁**）；`TargetKey::ore(Vec2)` 用于矿脉格（按坐标）。
- **严格独占**：一个目标只要被某 owner 认领，其他任何 owner 的 `claim()` 都失败且不改锁；查询者必须先避开他人已认领的目标。旧版"只剩最后一棵允许共用"已删除：最后一棵先规划者锁定，后规划者 `Work` 不可行（"所有…已被队友锁定"），只能归巢待命或等锁释放。
- 同一 owner 重复认领幂等；一个 owner 同时只持一个目标，认领新目标先释放自己的旧锁；`ownerId=0` 保留为无人认领；`release(key)`、`releaseByOwner(owner)`、`clear()` 供释放/重开。全部条目按 key 顺序进指纹。
- **规划时锁定**：认领/换锁在只读 `decide()` 末尾（仅最终状态 Work），四人按 #1→#4 规划，先规划者新锁对后规划者立即可见。
- **释放时机**：切离 Work/没选上 Work → 立即释放；砍倒树、击杀猎物、挖出矿（或目标/站位失效、放弃本次锁定）→ ⑤ 释放；未击杀的挥刀保留锁；猎人按 id 跟踪移动中的猎物不脱锁不重选；`Return` 踏入据点交货释放；新开一局清空。**v4 新增释放点**：`Work` 中在 ⑤ 开头 `settlePhysiology` 首次饿到 0 时，当刻立即释放认领、清目标并转 `Idle`（据点内/外都一样）；纯待命时本无锁。

**碰撞分两层，层内严格互斥，跨层允许重叠**：

| 层 | 层内规则 | 跨层 |
| --- | --- | --- |
| 王国实体层（4 居民） | 寻路回调把其他王国实体当前占位代价记为 `0`（不可走）；`stepToward` 真正移动前再做执行层硬校验，绝不踏入他人所在格 | 可与树/动物同格；Wall/Ore 不可走 |
| 世界实体层（树/动物） | 任意两个世界实体不同格；生成/刷新只落无世界实体的 Floor，游荡只选原地或世界层无占用的四邻 Floor | 可进据点、可在居民出生格上、可与居民同格；游荡不看据点/居民 |

- ⑤ 的占位**实时**：`main.cpp` 维护 `occupiedByKingdom`，第 i 人执行完立刻更新为新位置，后面的人看到最新占位；③④ 探测用 tick 起始静态快照，目标冲突靠认领表。
- 世界生态生成/刷新/游荡与据点完全解耦：没有"避开据点"或"离出生点多远"规则（旧 `minDistanceFromSpawn` 已删除）；开局在据点里甚至居民出生格上看到树/动物都合法。

### 3.6 v4 个体生理：饱食消耗、虚弱、饥饿扣血与吃生肉

**状态与初值**：每名居民出生时 `satiety_=maxSatiety=100`、`hp_=maxHp=100`、`armor_=maxArmor=0`、`weakened_=(satiety_<=0)=false`，累计/冷却初值0。`ResidentCondition {Healthy, Weakened}` 与四态正交。Round 1 中 α 已动态生效（B2），线性饱食/血量直接进入 `selfFit` 与可取性竞争；同时生理仍决定可行性：非免疫职业饱食降到 0 触发虚弱、禁止 `Work`，猎人免疫。`armor_` 仍恒 0 不参与；`gamma=delta=0`。

**每个 tick 的 ⑤ `execute` 顺序**：

```
① 冷却递减：moveCooldown_ / attackCooldown_ / eatCooldown_ 若>0 各减1
② settlePhysiology(rcfg, base, claims, result)    // 结算用当前位置与当前 state_
③ 若 !(weakened_ && 在据点外) → 执行当前状态动作（走/砍/攻击/采矿/归巢交货/待命）
   —— 据点外虚弱：整段跳过（原地冻结）
④ 末尾：据点内 && state∈{Idle,Rest} && eatCooldown_==0 && satiety_<=95 → result.requestEatMeat=true
```

**A. 饱食消耗（`settlePhysiology` 前半）**

- 仅当 `satiety_ > 0` 时：`drain = (base.contains(pos) && state_==Idle) ? satietyDrainIdle(1) : satietyDrainWork(3)`；`satietyDrainAccum_ += drain`；若 `satietyCostPerPoint>0`，`while (satiety_>0 && satietyDrainAccum_>=15) { satietyDrainAccum_ -= 15; --satiety_; }`。
- **只有“据点内 + Idle”是 1×**：每 15 tick 扣 1 点饱食。**其余全部 3×**：据点内 Work/Return/Rest、据点外的一切状态（含野外 Idle）、以及刚在结算中从 Work 转 Idle 的那个 tick 仍按进入前的 Work 记 3。默认每 5 tick 扣 1 点。`satiety_` 下限 0；累计余数保留。实测：开局到 tick300 四名居民均在据点内 Idle，tick300 恰好 100→80（20 点 × 15 tick）。

**B. 饿到 0 → 虚弱；虚弱 → 饥饿扣血**

- 当 `satiety_ <= 0` 且此前不虚弱：置 `weakened_=true`、`enteredWeakened=true`、`starveDamageCooldown_=max(1,starveDamageIntervalTicks=10)`。**进虚弱当 tick 不扣血，也不递减倒计时**。若当时是 `Work`：当刻释放认领、清目标、转 `Idle`（动作阶段不再工作）。
- 已虚弱（`satiety_<=0` 且已 weak）：**停止累加/消耗饱食**（`satietyDrainAccum_` 保留余数，吃生肉不清零）。每 tick 若 `starveDamageCooldown_>0` 则减1；减到 `<=0` 时：`before=hp_`；`hp_=max(minHpFloor=1, hp_-max(0,starveDamageAmount=1))`；仅当 `hp_<before` 置 `tookStarveDamage=true`；随后重装 `max(1,starveDamageIntervalTicks)=10`。
- 默认节奏：tick T 进虚弱装填10 → T+1..T+9 倒计时9..1 → **T+10 首次扣1血**并重装 → 以后每10 tick 扣1血。掉到1血后仍是虚弱且继续每10 tick 尝试，但血量不再下降、`tookStarveDamage` 不再置真。**绝不扣到0、绝不死亡/删除实体、无自然回血**；吃生肉也不回血。恢复后再次饿到0会作为新一轮 `enteredWeakened` 重新装填10。
- **虚弱限制**：`Work` 不可行（note `虚弱饥饿，无法工作`）；`Return` 在据点外不可行（note `野外虚弱，原地待命`）；`Idle/Rest` 恒可行。若在 Work 中跌到0，即使仍在据点内也当 tick 转 Idle 不继续砍/猎/挖。

**C. 虚弱冻结规则（`execute` 中段）**

- **据点外虚弱**：无论当前 `state_` 是 Work/Return/Idle/Rest、无论是否背货，⑤ 都跳过全部状态动作——不移动、不工作、不归巢、不交货，只做生理结算（继续每10 tick 扣血）。也没有吃生肉申请（仅据点内可申请），所以不会自行恢复或回据点。
- **据点内虚弱**：不冻结。可 Idle/Rest 待命；背着货且状态 Return 时正常归巢/结算交货；空手且仍有旧工作可做时 Return 不可行（据点内空手），仍可 Idle。它们可在 `Idle/Rest` 时申报吃生肉，恢复后再工作。
- 冻结不改 `state_`（唯一强转是进入虚弱时 Work→Idle）、不清背包、不清 `heldOrder_`。

**D. 吃生肉：申请（个体）→ 审批（内核 ⑥-2）→ `applyMeal`**

- **谁在何时申请**：⑤ 末尾，仅 `base.contains(pos) && (state_==Idle || state_==Rest) && eatCooldown_==0 && satiety_<=eatTriggerSatiety(95)` 时置 `requestEatMeat`。**不要求已经虚弱**，也不检查库存：据点内 Idle/Rest 的普通饥饿者（饱食 ≤95，尤其到80）与虚弱者（饱食0）都可能持续申请；Work/Return 当 tick 不申请（Return 交货后 state 仍 Return，下一 tick decide 后才可能变 Idle）。这只是请求，不扣库存、不恢复、不置冷却。
- **内核 ⑥-2 审批**：在 ⑥-1 交货入账之后，按 #1→#4 处理每个请求；只有 `game.meat >= 1` 才 `--game.meat` 并调用该居民的 `applyMeal(cfg.resident)`，同时计入本 tick `eatenMeat` 与累计 `meatEatenTotal`。无肉时跳过：**不扣负、不加饱食、不置冷却**，下一 tick 仍可申请。同 tick 刚交的肉可在当 tick 被吃；多个申请者按序号先到先得，每人每 tick 至多一块。
- **`applyMeal`**：`satiety_=min(maxSatiety, satiety_+meatSatietyRestore(5))`；若 `satiety_>0` 则 `weakened_=false; starveDamageCooldown_=0`（解除虚弱并清扣血倒计时）；然后无论是否解除，`eatCooldown_=eatCooldownTicks(4)`。默认从0吃一块：0→5、立刻 Healthy；普通饥饿 80→85；接近满值只补到上限。**只改饱食/虚弱/扣血倒计时/吃冷却**，不改 hp、armor、状态、令、目标、背负，也不清饱食累计余数。
- **吃冷却**：`eatCooldown_` 每 tick 在 `execute` 开头递减。tick T 成功吃后置4；T+1/T+2/T+3 为3/2/1均不能再申请；T+4 开头降到0，当 tick 末尾满足其他条件即可再申请（约每4 tick 一块）。被拒（无肉）不调用 `applyMeal`，冷却不变。
- 实测：tick302 居民 #1 吃到首块肉，饱食 80→85、`eatCd=4`；tick347 #1/#2/#4 同 tick 各吃一块，随后上报/肉压回落（见 §3.7）。

### 3.7 v4 王国上行上报、两路肉压与反馈闭环

**王国知道什么**：`Kingdom` 持有 `std::map<residentId, ResidentStatusReport> lastReports_`、`manualMeatPressure_`、`hungerMeatPressure_`，以及综合 `demand_.meatPressure`。

- **上报**：`receiveReport(report)` 按 `residentId` 覆盖该居民最后报告。字段：`residentId, satiety, maxSatiety, hp, maxHp, weakened`（`max*` 取自配置）。新局 `reset` 清空；开局四名出生后立刻在据点内上报（满值/Healthy）并刷新 → 两路皆0。
- **每 tick 上报与刷新（⑥-3）**：仅此刻 `base.contains(position)` 的居民调用 `makeStatusReport` 上报；随后**每 tick 无条件**调用 `refreshMeatPressure(game.meat, cfg.kingdom, cfg.resident)`。野外者不更新报告，其旧报告会一直保留到下次回据点覆盖或新开一局；因此“上报饥饿/上报虚弱”是王国账本口径，可能滞后于活体。⑥-2 吃生肉先发生，故 ⑥-3 上报的是吃后/扣血后的饱食血量与扣后的肉库存。
- **饥饿肉压（`hungerMeatPressure_`）公式**（默认 `hungerReportThreshold=80, hungerTargetSatiety=90`，基础 `meatSatietyRestore=5`、猎人通过 `report.meatSatietyRestore` 上报 `10`）：

```
defaultRestore = max(1, meatSatietyRestore)                           // 默认 5（回退值）
need = 0; anyWeakened = false
对 lastReports_ 中每条报告（按 residentId 升序）:
    if report.satiety <= hungerReportThreshold:                       // 默认 <=80 算上报饥饿
        restore = report.meatSatietyRestore > 0 ? report.meatSatietyRestore : defaultRestore
        gap = max(1, hungerTargetSatiety - report.satiety)            // 默认 90 - satiety，至少1
        need += ceil(gap / restore) = (gap + restore - 1) / restore  // 猎人 80->90 需 1 块，其余需 2 块
    anyWeakened = anyWeakened || report.weakened

autoDeficit = max(0, need - max(0, 当前肉库存 game.meat))             // 还差几块
肉批次 batch = max(1, 刷新后的 meatBatchSize)                         // 默认 6
hunger = clamp(floor(autoDeficit * 100 / batch), 0, max(0, pressureMax))
if anyWeakened && 当前肉库存 <= 0: hunger = max(0, pressureMax)       // 已知有人虚弱且一块肉都没有：保底拉满
```

  例：非猎人饱食80 → `ceil(10/5)=2` 块；猎人饱食80 → `ceil(10/10)=1` 块；四名（3非猎人+1猎人）都报80、库存0 → `need=7` → `floor(7*100/6)=116` 夹到100；tick302 #1 吃掉首块肉后 `need=5 → floor(5*100/6)=83`，即刻回落。虚弱保底只看报告里的 `weakened` 与库存是否 ≤0。
- **手动肉压（`manualMeatPressure_`）公式**：`manual = clamp(floor(max(0, targetMeat - max(0, game.meat)) * 100 / max(1, 肉批次)), 0, pressureMax)`。它只由手动目标与当前库存决定；`requestMeatBatch`、`stopAll`、`onDelivered(Meat)` 以及每 tick 的 `refreshMeatPressure` 都会按此式重算它（`refresh` 还会先按配置刷新批次）。
- **直接叠加**：`demand_.meatPressure = clamp(manualMeatPressure_ + hungerMeatPressure_, 0, pressureMax)`。两路各自先夹到上限再相加再夹一次，不互相覆盖；例如 `manual=50, hunger=50 → 100`；两路都100时最终仍100。群体层只读最终 `demand_.meatPressure`：p=100 → `Hunt weight=1.000`；p=66 → `weight=0.660`。
- **这是每 tick 重算的响应式反馈**：⑥-3 必刷新，所以交货抬高库存、吃肉降低库存并改善上报、饱食继续下降使上报跨线，都会改变下一轮 manual/hunger/composite。压力不是“一次交货永久归零”的闩锁：库存被吃空后饥饿需求仍在就会回到高位；反过来也可能回落后再升。实测种子7中 manual 全程0，仅靠 hunger 就驱动了完整打猎—交货—吃肉循环。
- **只读访问器**：`Kingdom::manualMeatPressure()`、`hungerMeatPressure()`、`reportedHungryCount(kcfg)`（最后报告中 `satiety<=threshold` 条数）、`reportedWeakenedCount()`（最后报告中 `weakened==true` 条数）、`lastReportOf(id)`（指针或 `nullptr`）、`reportCount()`、`demand()`。摘要与 `--trace` 的读取口径见 §9/§10。

#### 实测：seed 7 无按键 600 / 1000 tick 自主闭环（v4 Stage 2 Round 1）

以下为当前构建在同一配置下的实测闭环（指纹只对该配置成立，不是常量）：

| tick | 发生的事（实测） |
|---:|---|
| 300 | 四名居民此前都在据点内 Idle；1× 消耗使饱食从 100 降到 80（无人虚弱）。⑥-3 上报饱食80命中阈值：3名非猎人各2块 + 猎人（2×上报10）1块 → `need=7`，库存0 → `floor(7*100/6)=116` 夹到100。`hungerMeatPressure=100`、manual=0、综合100。 |
| 301 | ①/② 读到综合肉压100 → `meatOrder = Hunt [狩猎], beta=1.000`；猎人在据点内同步并外出狩猎。 |
| 302 | 猎人首次回据点交货入库1块（⑥-1）；⑥-2 居民#1获批吃掉这块肉：饱食 80→85（+5），`eatCooldown=4`；剩余需肉 7→5，⑥-3 刷新后饥饿肉压与综合肉压即刻从 **100 回落到 83**（manual 仍0）。 |
| 600 | 累计交肉 13 块 = 累计吃肉 13 块、库存肉 0、全员 `hp=100` 0 虚弱；终态 manual=0、hunger=100、综合=100；上报饥饿 3、上报虚弱 0；居民终态饱食 95/80/20/70（猎人 #3 野外 Return 背肉 2/3，sat20/hp100/Healthy）；最终指纹 **`c1ad3b3e3576c953`**。 |
| 1000 | 1000 tick 长跑累计交肉 29 = 累计吃肉 29，全员 `hp=100` 0 虚弱；猎人虽降到 `sat=0` 但因免疫饥饿虚弱持续正常供肉；最终指纹 **`35a17a30d91dcc55`**。 |

> 结论口径（Round 1 实测）：无按键 600/1000 tick 的闭环节奏保持不变（首次饥饿上报 tick300、首肉入库/进食 tick302、肉压 100→83、600 tick 交13=吃13、1000 tick 交29=吃29，新指纹 `c1ad3b3e3576c953` / `35a17a30d91dcc55`）。**连续催木 600 tick（seed7，脚本 `111111` + 594 个空操作）**：旧 Stage 2 曾出现非免疫伐木工在野外 sat0 虚弱掉血；Round 1 精确门控下实测 `木材=12（目标30）、剩余树=3、肉类库存0、累计交肉19=累计吃肉19、上报虚弱0`，终态 `#1` 伐木工在据点内 Idle `饱食22/100 血量100/100 虚弱=否`、`#2` 在野外 Return 背木1/1 `饱食10/100 血量100/100 虚弱=否`、`#3` 猎人 sat0 但免疫 `血量100/100 虚弱=否`、`#4` 矿工 Idle `饱食95/100 血量100/100 虚弱=否`；右栏 `[虚弱]` 标记 0 处。非免疫伐木工不再白白饿弱冻结，饱食低于门控门槛时提前留守/返巢补给。

#### 实测：停工 `0/S` 后手动肉压可以重新出现（v4 重要推论）

- v3 里三项库存只增不减：停工把目标冻结为当时库存后缺口恒0，所以“停工后压力保持0”对木/铁仍成立。**v4 肉库存会被吃**：⑥-3 每 tick 仍调用 `refreshMeatPressure`，用冻结的手动目标减最新库存重算 manual；一旦 `game.meat` 被吃到低于停工目标，`max(0, targetMeat - meat)` 重新为正，手动肉压按同一公式重新出现，并与仍然保留的饥饿肉压相加。`stopAll` 清掉的只是当刻手动目标对应的 manual 值（置0后重算），不是永久免于手动缺口。
- `stopAll` 也不清 `lastReports_` 和 `hungerMeatPressure_`，所以按 `0/S` 当刻及之后综合肉压仍可能 >0，猎人可能继续出猎。
- Round 1 脚本实测（`tools/smoke_test.ps1`）：按 `0` 的脚本后段观察到 `manualMeatPressure=16`、`combined=16`；按 `S`（tick160，脚本 `123`+156空+S+40空）实测停时冻结目标为木4/肉3/铁3，t160 同 tick 吃肉使库存3→2，⑥-3 即回升 `manual=16`、`hunger=33`、`combined=49`；t179 吃空库存后 `manual=50`、`hunger=100`、综合 `combined=100`；t200 终态维持 `manual=50/hunger=100/combined=100`、累计交11=吃11、上报饥饿2。
- 木/铁库存不会被消耗，停工后不会因消费反弹；晚到的肉仍入账抬高库存，之后被吃又可能压低——手动与饥饿两路都随公式动态变化。

### 3.8 精确物理往返饱食门控（Round 1，仅非免疫职业，零人为缓冲）

实现全部在 `src/resident.cpp` 内部（`buildTravelTables` / `quoteTrip` / `probeWork` / `ensureWorkTarget`），`map.h` 只保留原寻路接口，零侵入。方向固定 `kCardinalDirs`（Up,Down,Left,Right），确定性最小堆键 `(sumCost,rowMajorIndex)`，地形代价统一 `Resident::terrainMoveCost(Tile)`（Floor=1、Water=2、Wall/Ore=0），移动基础间隔 `I=max(1,rcfg.moveIntervalTicks)`。

- **前向单源加权 Dijkstra（去程）**：从 `position_` 出发，`occupiedByOthers` 视为不可走（与 `findPathAvoiding` 一致），`sumGo[position_]=0`；从 `u` 扩展到可走且未占的邻居 `v`，边权 `edge=(u==position_)?0:I*terrainMoveCost(map.at(u))`。抵达站位 `s`：若 `s==position_` 则 `T_go=0, cdArrive=moveCooldown_`；否则 `T_go=max(1,moveCooldown_)+sumGo[s]`、`cdArrive=I*terrainMoveCost(map.at(s))`。
- **反向多源加权 Dijkstra（回程）**：种子为 `base` 矩形内全部 `inBounds && isWalkable` 格，`sumBack[b]=0`；反向 `v -> u` 要求 `u` 可走且 `!base.contains(u)`，边权 `edge=base.contains(v)?0:I*terrainMoveCost(map.at(v))`（对应正向从据点外 `u` 踏入 `v`）。若 `base.contains(s)` 则 `T_back=1`（下一 tick 在据点内直接交货）；否则 `T_back=max(1,c_ret)+sumBack[s]`，`sumBack[s]` 不可达则跳过该站位。
- **作业读条与回程起始冷却**：`c_ret=max(0,cdArrive-T_work)`。伐木工 `needed=max(1,resourceInfo(Tree).harvestTicks)`（默认 6）：若 `hasTarget_ && claimedEntityId_==tree.id && position_==tree.position` 则 `T_work=max(1,neededTicks_-progress_)`，否则 `T_work=needed`。矿工 `needed=max(1,rcfg.minerMineTicks)`（默认 10）：若 `hasTarget_ && hasOreClaim_ && claimedOrePos_==orePos && position_==stand` 则 `T_work=max(1,neededTicks_-progress_)`，否则 `T_work=needed`。猎人默认免疫不进入此门控（若配置关闭免疫特质，其 `T_work=0`，仅按同一加权去回程框架计）。
- **精确饱食门槛**：`T_trip=T_go+T_work+T_back`。当 `rcfg.satietyCostPerPoint>0 && rcfg.satietyDrainWork>0` 时，`deltaS=(satietyDrainAccum_+T_trip*satietyDrainWork)/satietyCostPerPoint`（整数向下取整，余数计入），`satietyRequired=deltaS+1`，保证终态 `satiety>=1` 不触发 `Weakened`；否则 `satietyRequired=0`。非免疫职业必须 `satiety_ >= satietyRequired` 才买得起，否则跳过该候选并置 `sawUnaffordable=true`。无任何人为 buffer、余量系数或估算折扣。
- **目标择优**：`probeWork` 只对 `roleTraits(role_,rcfg).immuneToHungerWeakening==false` 的职业启用。非免疫职业在所有买得起的候选目标/矿工站位中按 `T_trip` **严格更小**择优（平局保留先出现者）；矿工对同一矿格先选买得起且 `T_trip` 最小的合法站位，再在矿格间比较。`T_trip` 优先于曼哈顿距离（例：矿格 (30,25) 的西邻据点内站位 `T_trip=18`，北/南邻 22，东邻绕矿 30）。若存在可达但全部买不起的候选，`probe.found=false`、`probe.unavailableReason="饱食不足以完成往返"`，`Work` 不可行且 total=0 仍显示在候选表；据点内有肉时可选 `Rest` 留巢补给，无肉则 `Idle` 待命。
- **旧锁实时校验**：`ensureWorkTarget` 保留旧锁前会用本次精确账本复算旧目标/旧站位是否仍买得起。仍买得起则保留旧锁与进度（即使新目标 `T_trip` 更短也不无故换锁）；被队友挡路/绕行变长导致 `satiety_ < satietyRequired` 或不可达时，立即释放旧锁；若 `probe.found` 有别的买得起近目标则改认领它，否则 `Work` 不可行并在 `choose` 当 tick 自动切 `Return` 并清锁；`Return` 路径每 tick 避开实时占位重算，安全折返。
- **实测锚点（`verify` §24 / `smoke` §3、§9）**：默认配置、全平地据点 `[15..24]²`：相邻据点内树 `T_go=1,T_work=6,T_back=1,T_trip=8`，`accum=0` 时 `S_req=2`（多1点余数则 `S_req=3`）；平地/水走廊对照 `T_trip=14/20`、`S_req=3/5`（中间三格 Water 各 4 tick，实际涉水 tick20 交货时恰好剩 sat1）；据点内到外树 (35,20) `T_trip=56,S_req=12`；被挡路前 `T_trip=48,S_req=10` 恰好买得起，堵住下一格后 `T_trip=51,S_req=11 > sat10`，当 tick `Work` 不可行→`Return` 释锁，32 个 `execute` 后活着回据点（sat4/accum9/hp100/未虚弱）。

---

## 4. 一个 tick 的七段同步钟

```
① 王国层   消费本 tick 输入（无输入沿用旧值）：1->木目标=max(旧目标,库存)+5；2->肉目标=+6；3->铁目标=+9；
           0/S->三目标=各自当前库存；对应压力重算：木/铁按缺口公式；肉先把手动一路按缺口重算，再与
           已存饥饿肉压直接相加；无输入也沿用上一 tick ⑥-3 写入的综合压力                -> KingdomDemand【只读世界】
② 群体层   木/肉/铁三压力分别 -> Harvest/Hunt/Mine/Standby + 动态 beta -> 三条 GroupOrder   【只读世界】
③④ 个体层 4 人全部 decide()：据点内同步本职业令 -> 探测 -> 四候选打分选态 -> Work 时独占认领/否则释放；
          虚弱使 Work 不可行、野外虚弱使 Return 不可行。全完成后才进⑤。只改自身决策与共享认领表【只读世界】
────────────────────────────────────────────────────────────────────────────────────────────────────────
⑤ 执行     固定顺序 #1->#2->#3->#4 execute()；实时维护 occupiedByKingdom。每人：
           开头递减 moveCooldown_/attackCooldown_/eatCooldown_ -> settlePhysiology：
             饱食消耗（据点内 Idle 1×/其余3×）、首次到0进虚弱并装填10、已虚弱者倒计时扣血；
             Work 中首次进虚弱当刻释放认领、清目标、转 Idle；
           然后仅当 !(虚弱且在据点外) 才执行当前状态动作：走一格/砍树/挥刀/采矿/归巢交货；
             据点外虚弱冻结：不移动不工作不归巢不交货（背货也不动）；
           末尾：据点内 Idle/Rest 且吃冷却0且饱食<=95 -> 只置 requestEatMeat（不扣库存）。
           可改 map/资源场/认领表/个体生理与背负                                         【改世界】
⑥ 结算     1. 汇总 ActionResult：仅 delivered 按资源入账 game.wood/meat/iron；对应调 onDelivered 重算
             （肉只重算手动一路并与已存饥饿肉压叠加）；统计砍猎挖枯竭/新虚弱/扣血/吃生肉申请
           2. 按 #1..#4 审批吃生肉：仅 game.meat>=1 才 --game.meat 并 applyMeal；无肉不扣不恢复不置冷却
           3. 仅据点内居民 receiveReport；随后无条件 refreshMeatPressure(game.meat,...)：
             按最后上报与扣完口粮后的肉库存重算 hunger 与 manual，并直接叠加写 demand.meatPressure
           4. 动态事件消息：交货/吃生肉/进入虚弱/饥饿扣血/砍倒树/击杀/采出铁矿/矿脉枯竭（正文<=90列，交货优先）
           5. tickWander(动物游荡) -> tickRespawn(自然刷新)                              【改世界】
⑦ 计时指纹 tick 已在开头+1；fingerprintOf 在渲染/--trace/摘要时现算（含王国两路肉压/上报与居民生理）【观测】
```

- **①②③④ 都在任何世界改动之前完成**：四名个体全部决策完，⑤ 才开始执行；地图/资源/账本/生理/认领只在 ⑤⑥ 修改，③④ 只改自身决策状态与认领表（认领是只读 decide 末尾的共享写入，供后规划者立即看到），①② 只改控制器。
- **⑤ 的占位实时更新且先生理后动作**：第 i 人执行完立刻用其新位置更新，后面的人看到最新占位；序号大者可踏入序号小者刚腾出的旧格，反向不行，同 tick 换位不可能。生理结算使用当前位置与当 tick 选定状态；若跌到0则当 tick 起按虚弱处理。
- **⑥ 的 v4 顺序是规格**：⑥-1 交货入账 → ⑥-2 吃肉扣库存并回调 `applyMeal` → ⑥-3 据点内上报并重算两路肉压 → ⑥-4 动态消息 → ⑥-5 先 `tickWander` 后 `tickRespawn`。因此同 tick 刚交的肉可当 tick 被吃；⑥-3 看到的是吃后饱食与扣后库存；消息中的压力是刷新后的值；到期动物先从原地+四邻合法 `Floor` 空位中随机选一个（含原地不动），随后刷新补缺口的自然个体；新刷出的本 tick 不游荡，⑤ 已击杀的不参与。
- **0.5x 不进入逻辑**：`tickWorld` 没有时间/deltaMs 参数，冷却/消耗/读条/游荡/刷新全整数 tick。

### 状态指纹包含什么（v4 扩展）

`fingerprintOf(game)` 固定顺序汇总，64 位 FNV-1a → 16 位小写十六进制；右栏显示完整值的末 6 位：

- `tick`；`GameMap::mixInto`：宽高/矿参数/**每格地形+剩余矿储量**；`ResourceField::mixInto`：四刷新计时器、`nextId_`、每实例 `id/position/type/origin/hp/moveCooldown`；
- `TargetClaimTable::mixInto`：条目数 + 按 key 有序的每条 `kind/entityId/tile.x/tile.y/owner`；
- **`Kingdom::mixInto`（v4 Stage 2）**：据点 `base_`（`center/level/width/height`）→ 三套 `target,batchSize` → 三压力 `demand_.woodPressure, meatPressure, ironPressure`（肉为叠加后综合值）→ `manualMeatPressure_` → `hungerMeatPressure_` → `lastReports_.size()` → 按 `residentId` 升序每条报告 `residentId, satiety, maxSatiety, hp, maxHp, weakened?1:0, meatSatietyRestore`。随后内核账本 `wood,meat,iron`；
- 居民数组长度 + 每个 `Resident::mixInto`：id、职业、攻击/攻击冷却、位置/状态、目标/进度/所需tick、`hp,satiety,armor` → `satietyDrainAccum_, starveDamageCooldown_, eatCooldown_, restHealAccum_, weakened_?1:0` → 移动冷却、**`heldOrder_.task` + `weight` 的 double 位模式**、背负类型/数量/容量、实体锁/矿格锁/站位（已移除未复用的路径缓存字段与全部承诺期字段 `committedTicks_/stateWasChosen_/stateComplete_`）；最后 `Rng::draws()`。精确门控的 `TravelTables/TripQuote/S_req/T_trip` 是每次 `decide` 现算的只读瞬时量，不存储、不进指纹；`DecisionConfig::alpha/alphaGroupSuppression` 是策略参数同理。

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

## 7. 界面：方案 1A 左右分栏 + 严格全图（v4 Stage 2 观测台）

- **总尺寸**：左栏 102 列（50×2 内容+2 边框）+ 右栏 56 列（内宽54+2 边框）= **158 列**；高度 50 行地图 + 上下边框 = **52 行**。`frameWidth()/frameHeight()` 恒等于实际 `compose()` 输出。
- **固定取景**：`RenderState` 无 focus，`computeOrigin` 不读任何居民/资源坐标；完整视口 origin=(0,0)，显式小视口固定居中，越界格留空。
- **严格降级**：未传 `--view` 且终端 `< 所需宽 || < 所需高` → 只输出 64×7 等宽提示块（当前终端宽高、所需最小宽高、拉大窗口/调小字号、`--view` 调试提示），不画裁切帧；差 1 列/行也降级，窗口够大自动恢复。显式 `--view WxH` 绕过门控，宽夹 `10..400`、高夹 `6..400`，固定输出 `viewW×2+2+56` 列、`viewH+2` 行，右栏只显示内容前 `viewH` 行。
- **左栏颜色/字形**（每格2列，优先级 居民>资源>据点>地形）：居民健康时 `o` 暗灰 / `@` 亮黄 / `R` 亮绿 / `z` 亮青；**v4 虚弱者（`weakened()` 真）保持当前状态字形不变，但整格颜色一律改成亮红 `BrightRed`**（优先于状态色）。资源 `T` 绿 / `C` 黄 / `S` 亮白 / `k` 亮黄；据点中心 `B` 亮青、其余据点内 Floor `.` 青色；普通 Floor `.` 暗灰、Wall `##` 白、Water `~~` 亮蓝、Ore `**` 亮紫。据点标记只覆盖 Floor。
- **右栏内容（正常游戏恰 50 行；`viewH=50` 全显示）**：

| 内容行 | 显示 | 颜色 |
| ---: | --- | --- |
| 1–3 | `TANK KINGDOM \| 王国观测台`；`Tick N \| 倍速 <0.5x/1x/...> \| 运行中/已暂停`；`种子 S \| 指纹 xxxxxx` | 标题亮青；运行行暂停亮紫/运行亮绿；种子指纹白 |
| 4–13 | 分隔线；`[王国库存] 木/肉/铁`；三组各两行：`木材/肉类/铁矿 库存 x \| 目标 y \| 缺口 z`（实际如 `木材 库存 0 \| 目标 0 \| 缺口 0`）+ `木/肉/铁压力 [10格条] p`（填充 `ceil(p*10/100)` 个 `#`；**第9行肉压力条显示的是手动+饥饿综合后的 `demand.meatPressure`**）；`据点 中心(25,25) \| 范围 10x10 \| 等级 1` | 小节亮蓝；数据白；压力 p≥80 亮红、1..79 亮黄、0 亮绿 |
| 14–18 | `[世界生态] 自然数/自然上限 \| 铁矿脉`；`Tree(T) 12/12 \| Cow(C) 3/3`；`Sheep(S) 4/4 \| Chicken(k) 5/5`；`铁矿脉 6 格 \| 总储量 180 \| 每次 3 铁矿`（数字随局面变） | 物种行绿；铁矿脉行亮紫 |
| 19–24 | `[第一层 王国 -> 群体]`：第20行 `木材: 压力 <wp> \| 缺口 <wd>/<wb>`；**第21行（v4 新格式）`肉类: 压力 <mp> (手<m>+饿<h>) \| 缺口 <md>/<mb>`**，其中 `mp` 是叠加后的综合肉压、`m=manualMeatPressure_`、`h=hungerMeatPressure_`、`md/mb` 为手动肉目标缺口/肉批次；第22行 `铁矿: 压力 <ip> \| 缺口 <id>/<ib>`；第23行静态提示 `压力=clamp(缺口*100/批次,0,100) \| 交货才降压`（v3 沿用文案，v4 肉压还每 tick ⑥-3 重算，实际口径以第21行为准） | 数据亮黄；公式暗灰 |
| 25–29 | `[第二层 群体 -> 个体]`：`木: <task> beta=0.xxx \| 提示>`、`肉: ...`、`铁: ...`；Standby 提示"无缺口待命归巢"，Harvest/Hunt/Mine 分别"有缺口派伐木/狩猎/采矿" | 亮青 |
| 30–38 | `[第三层 个体层] 4 名王国实体`：每槽两行。**状态行（格式不变）**如 `#1 伐木工 @ Work (24,25) 背负 木1/1 [据点内-已同步]`（`#3` 猎人、`#4` 矿工；野外标记 `[野外-沿用旧令]`；空手时也按职业显示对应 `木/肉/铁 0/容量`）。**v4 第二行**在手持令后追加饱食/血量：`    手持 <groupTaskName> beta=<%.3f> 饱<sat> 血<hp>`，虚弱时再追加 ` [虚弱]`；例 `    手持 Hunt [狩猎] beta=1.000 饱85 血100`、虚弱 `    手持 Standby [待命] beta=1.000 饱0 血93 [虚弱]`。默认满值/虚弱行在最长任务名下仍 ≤54 显示列（verify 守门；渲染统一裁到内宽54）。空槽 `#n [空槽]`+`    手持 -` | 状态行：**虚弱亮红 BrightRed**，健康按居民状态色；手持/饱食/血量行白；空槽暗灰 |
| 39–46 | 分隔线；`主观测 #1: <状态> <总分> [换]/[保持]`（亮黄）；`理由: ...`；`四项 自身 .. \| 群体 .. \| 环境 ..`、`     代价 .. \| 总分 ..`（白）；`Top3 #1/#2/#3 <状态> <分>`，选中追加 `[采纳]`、不可行追加 `[不可行]`（#1白，其余暗灰）。固定观察 `residents[0]`（默认 #1） | 见左 |
| 47–50 | `[事件消息]` 两行（白；v4 实时消息含交货/吃生肉/进入虚弱/饥饿扣血/砍倒/击杀/采出铁矿/矿脉枯竭；`message` 为空时由 main 填 `seed=.. 地图 WxH plain/彩色模式`，渲染器兜底 `...`；正文见下）；`[按键提示]` 两行（暗灰；main 实传 `1木材 2肉类 3铁矿 \| 0/S停工 \| [ ] 变速0.5x \| SPACE 暂停 \| R 重开 \| Q 退出`） | 白 / 暗灰 |

- **v4 动态事件消息（main.cpp ⑥-4）**：正文显示宽上限 **90 列**，发生时按详细→紧凑→兜底三层压缩，再经 `[事件消息] ` 前缀按 54 列折成前两行（TTL 90 tick，新局初始提示 TTL 200；无新事件不覆盖旧消息）。
  - **详细层**（实测优先展示）：`交货入库 木+.. 肉+.. 铁+.. | 库存 木.. 肉.. 铁.. | 压力 木../肉../铁..`；`吃生肉<k>块(居民#..) 每块饱食+5 肉库存<..>`；`进入虚弱<n>人(居民#..) 饱食0 无法工作`；`饥饿扣血<n>人(居民#..)`；收获事件段 `砍倒树: 木材记入背负, 回据点交货才入库降压` / `击杀猎物: 肉记入背负, ...` / `开采铁矿: 铁矿记入背负, ...` / `矿脉枯竭: 该格变为平地`，多段以 ` | ` 拼接。
  - **紧凑层**（详细正文 >90）：有交货时**交货优先**，保留 `交货入库 木+.. 肉+.. 铁+.. | 库存 ...` 前缀再接 `吃<e> 弱<n> 血<n> 伐<n> 猎<n> 矿<n>`；无交货时只发发生的计数（如 `吃生肉2块 余肉0`、`入虚弱1人`、`饥饿扣血1人`、`砍倒树1 击杀猎物0 采出铁矿0 枯竭矿脉0`）；纯砍猎挖过长退回旧紧凑提示（含“回据点交货才入库降压”）。
  - **兜底层**（仍 >90）：`事件: 交木+<w> 肉+<m> 铁+<i> 吃<e> 弱<弱n> 血<血n> 伐<f> 猎<k> 矿<m> | 肉<M> 压<wp>/<mp>/<ip>`。
  - 交货/吃肉/虚弱/扣血是独立于木/肉/铁/采矿事件的 v4 观测面；进入虚弱与饥饿扣血也进摘要/trace 统计（见 §9/§10）与自检事件标记。
- **排版铁律**：所有行宽、补齐、折行、截断只用 `tk::terminal::displayWidth()`（中文/全角占2列），不按字节；对齐区禁用 Unicode 歧义宽度字符 `→ ← · β × （）`，统一 ASCII `-> <- | beta x ()`。16 色 ANSI 仅在颜色变化时写前景色；`--plain` 无转义（重定向自动启用，`--color` 强制彩色）。
- 渲染器**纯只读**：`RenderState` 只含只读指针/值快照，不修改世界、不调 Rng、不读现实时间。右栏仅正常运行时为 50 行；若外部构造的 `RenderState` 尚无决策或 Top3 不足 3 条，内容会少行，但右栏仍固定 50 行高、余下留空，帧尺寸不变。

---

## 8. 怎么验证它现在是好的

```powershell
.\build.ps1                              # 配置+编译 tank_kingdom.exe（零编译警告目标）
cmake --build build --target verify       # 编译自检器 build\bin\verify.exe（v4 Stage 2）
.\build\bin\verify.exe                   # 退出码 0、失败 0、输出“全部通过”
.\tools\smoke_test.ps1                   # 端到端回归：退出码 0、全部 [PASS]
```

全部零编译警告、全绿才算完成。**测试口径（实测）**：历史基线为 v2（`351 / 57`）、v3（`453 / 113`）、v4 Stage 1（`842 / 215`）、v4 Stage 2 旧提交 `95be6fb`（verify `863 / 863`、smoke `222 / 222`）。**v4 Stage 2 Round 1** 最终干净门控实测：`.\build.ps1 -Clean` 与 `cmake --build build --target verify` 均零编译警告；`.\build\bin\verify.exe` **925 / 925 全部通过**，`.\tools\smoke_test.ps1` **223 / 223 全部通过**（退出码均为 0；smoke 脚本 UTF-8 BOM + CRLF 完整保留）。

### 8.1 `verify.exe`（C++ 可执行规格）

`tools/verify.cpp` 链接当前 v4 Stage 2 Round 1 源码，逐节输出 `[标题]` 与 `ok/FAIL`，末尾 `检查项 N 个，失败 M 个`，退出码 0 表示全过。保留 v3/Stage 1 全量模块与 §22 `RoleTraits`（猎人免疫虚弱、生肉 2×=+10、按上报 `meatSatietyRestore` 估肉）后，§23 的 `Rest` 可行性矩阵、恢复闭环与博弈断言已按 B2 重基线（满压 sat20→Work、半压 sat35→Return self0.6825、满压 sat18 守令 Work、sat5 门控切 Return 释锁），并新增 **§24 精确加权往返饱食门控与动态注意力 B2 专项**：直接断言平地 `T_go=1,T_work=6,T_back=1,T_trip=8,S_req=2`、余数 accum6 使 `S_req=3`、过河 2× 使 `T_trip=20,S_req=5` 并真实涉水 tick20 交货剩 sat1、远树 `T_trip=56,S_req=12`、矿工四站位精确 `T_trip`（西/北/南/东=18/22/22/30，绕矿已计入）、剩余读条与 `c_ret=cdArrive-T_work`、旧锁仍买得起保留/被挡到买不起立即换锁、据点内买不起远树 `Work` 不可行理由精确且留巢补给、买得起近树选近树出门、野外遇阻当 tick `Return` 释锁并 32 execute 安全归巢（sat4/accum9/hp100/未虚弱）、猎人 sat0 仍完全豁免与非免疫伐木工被拒对照、B2 压力 20/50/100 梯度（Rest self 0.264/0.210/0.120，Work 0.170/0.425/0.850）、线性血量 `hp50→Rest self0.30`、`healFloor=0.25` 待命 0.775>Idle0.700 与满压 0.150<<Work0.850；同时全字段指纹扰动移除三个已删除字段，确定性基线更新为 seed7 600 tick `c1ad3b3e3576c953` / 1000 tick `35a17a30d91dcc55` 逐 tick 复现，实测 **925 / 925 全部通过**。

### 8.2 `tools\smoke_test.ps1`（黑盒进程级）

驱动真实 `build/bin/tank_kingdom.exe`（`--script/--frames/--trace/--turbo/--plain/--view/--speed`），核对退出码、stdout 摘要/帧、stderr trace。Round 1 在既有确定性、严格全图/降级/排版、三资源催单与停工、seed7 600 tick 自治闭环之外，按新决策模型重基线并实测：verify 门控核对新增 B2/精确门控/无承诺期关键词；长程 600 tick 新指纹 `c1ad3b3e3576c953`、1000 tick `35a17a30d91dcc55`；连续催木 600 tick 实测无 `[虚弱]` 标记，非免疫 #1/#2 饱食 22/10 血量100 健康，猎人 sat0 仍免疫，`上报虚弱0`；狩猎/采矿/协作/停工 `S` 等受门控与 B2 影响的轨迹均按新实测同步（狩猎余肉2、上报饥饿1；采矿交肉6=吃6；协作交肉12=吃12；停工 S 冻结肉目标3、t179 manual50+hunger100→combined100）。实测 **223 / 223 项全部通过**（脚本 UTF-8 BOM + CRLF）。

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
  --trace N         tick 数能被 N 整除的帧后往 stderr 打一行（含 tick=0 初始帧）；原有字段：16位指纹、木/肉/铁库存、三压力、树数、矿格数、居民数及每人角色/状态/坐标/背负；v4 行尾追加两路肉压/上报统计/累计交吃肉/每人饱食血量虚弱与冷却（见下）；不污染 stdout
显示
  --plain / --color  关闭/强制 ANSI 颜色与光标控制；-h / --help 显示帮助（含 v4 Stage 2 Round 1 简介：alpha=1.5, alphaGroupSuppression=0.60, beta=1.0, 无承诺期, 精确加权往返饱食门控）
```

**v4 可观测输出（只读、不进指纹）**：

- **右上角指纹**仍是完整16位 FNV-1a 小写 hex 的末6位；完整16位在 `--trace` 与退出摘要里。
- **摘要**新增行：`手动肉压 : <manualMeatPressure>`、`饥饿肉压 : <hungerMeatPressure>`、`上报饥饿 : <reportedHungryCount>`、`上报虚弱 : <reportedWeakenedCount>`、`累计交肉 : <meatDeliveredTotal>`、`累计吃肉 : <meatEatenTotal>`；原有 `肉类压力` 为两路叠加后的综合值。居民摘要行尾追加 `饱食=<satiety>/<maxSatiety> 血量=<hp>/<maxHp> 虚弱=<是/否>`。累计交肉/吃肉仅观测（每局清零），不进指纹；上报饥饿/虚弱来自 `lastReports_`。
- **`--trace N` 行尾追加**：先全局一次 ` | manualMeat=<m> hungerMeat=<h> hungry=<上报饥饿人数> weak=<上报虚弱人数> meatIn=<累计交肉> meatOut=<累计吃肉>`；随后每名居民一次 ` | #<i> sat=<satiety> hp=<hp> weak=<0/1 活体虚弱> eatCd=<eatCooldown> starveCd=<starveDamageCooldown>`。全局 `hungry/weak` 是王国最后上报口径，居民行 `weak` 才是实时个体状态；既有字段/正则不受影响（全部追加在行尾）。

---

## 10. 配置与"想改什么，改哪里"

`include/config.h` 是唯一数字源。**沿用关键默认**：据点宽高10（`kDefaultBaseWidth/Height`，MapConfig/KingdomConfig共用）、三批 **5/6/9**、pressureMax100、初始人数 **2/1/1**；矿 **每格储量30/每趟产量3**、oreClusters3/orePerCluster2、wallDensityPercent10/wallSmoothingIterations3/generateRiver=true/spawnClearRadius3；`ResourceConfig::species` 见第6节；`ResidentConfig` moveIntervalTicks2/carryCapacity1/hunterAttack10/hunterAttackIntervalTicks4/hunterCarryCapacity3/minerMineTicks10/minerCarryCapacity3；`DecisionConfig` alpha1.5/alphaGroupSuppression0.60/beta1.0/gamma0.0/delta0.0/switchMargin1.15（已删除 `commitTicks`）；`GroupConfig::harvestPressureThreshold1`；`GameConfig::frameIntervalMs=33`（已移除无读取点的 `tickMs`/`defaultSpeedMultiplier`）。

**v4 Stage 2 Round 1 生效参数（全部在 `include/config.h`）**：

| 参数 | 默认 | 含义 / 生效情况 |
| --- | ---: | --- |
| `ResidentConfig::satietyCostPerPoint` | 15 | 累计多少消耗点扣1点饱食 |
| `ResidentConfig::satietyDrainIdle` | 1 | 仅“据点内 + Idle”每tick累加的消耗点（1× → 15 tick/点） |
| `ResidentConfig::satietyDrainWork` | 3 | 其余所有状态/位置（含野外 Idle、Rest）每tick累加（3× → 5 tick/点） |
| `ResidentConfig::minHpFloor` | 1 | 饥饿扣血最低血量，绝不降到更低/删实体 |
| `ResidentConfig::starveDamageIntervalTicks` | 10 | 虚弱时每隔多少tick扣一次血（进入当tick不扣；计时下限按 `max(1,..)`） |
| `ResidentConfig::starveDamageAmount` | 1 | 每次饥饿扣血（`max(0,..)` 参与，只有实际掉血才置 `tookStarveDamage`） |
| `ResidentConfig::meatSatietyRestore` | 5 | 基础职业每块生肉恢复饱食（封顶 maxSatiety；不直接回血） |
| `ResidentConfig::hunterMeatSatietyMultiplier` | 2 | **Stage 2 新增**：猎人吃生肉恢复倍率（`5 * 2 = +10`，并经上报透传给王国） |
| `ResidentConfig::hunterImmuneToHungerWeakening` | `true` | **Stage 2 新增**：猎人免疫饥饿虚弱与饥饿扣血 |
| `ResidentConfig::eatTriggerSatiety` | 95 | 据点内 Idle/Rest 可申请吃生肉的饱食上限（`satiety <= 95`，含等号） |
| `ResidentConfig::eatCooldownTicks` | 4 | 成功吃一块后置的吃冷却 |
| `ResidentConfig::restHealIntervalTicks` | 10 | **Stage 2 生效**：据点内 `Rest` 且 `satiety > 0` 时每隔多少 tick 回一次血 |
| `ResidentConfig::restHealAmount` | 2 | **Stage 2 生效**：据点内 `Rest` 每次回血量（封顶 `maxHp`） |
| `ResidentConfig::restExitSatiety` | 90 | **Stage 2 生效**：`Rest` 退出饱食线（`satiety >= 90 && hp >= maxHp` 时退出） |
| `ResidentConfig::hungryReturnThreshold` | 50 | 非免疫职业野外空手 `satiety <= 50` 允许 `Return` 参与 `effectiveAlpha·selfUrgency` vs 群体 `Work` 博弈（Round 1 下满压倾向于先靠门控预防，半压/低压可自主回巢） |
| `KingdomConfig::hungerReportThreshold` | 80 | 上报 `satiety <= 80` 计入“上报饥饿”并参与补肉块数估算 |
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
| 饱食消耗/虚弱扣血/吃生肉阈值与冷却 | `ResidentConfig` 的 `satiety*` / `minHpFloor` / `starve*` / `meatSatietyRestore` / `eat*`；`src/resident.cpp` 的 `settlePhysiology`、`applyMeal`、`execute`；审批在 `main.cpp` ⑥-2 |
| 上行上报阈值/目标线、两路肉压叠加、停工后公式行为 | `KingdomConfig::hungerReportThreshold / hungerTargetSatiety`、`pressureMax / meatBatchSize`；`src/kingdom.cpp` 的 `refreshMeatPressure` / `recalcPressure` / `stopAll`；⑥-3 在 `main.cpp` |
| Rest 回血与退出、healFloor=0.25、猎人豁免与特质 | `ResidentConfig::restHealIntervalTicks / restHealAmount / restExitSatiety / hungryReturnThreshold / hunterImmuneToHungerWeakening / hunterMeatSatietyMultiplier`；`src/resident.cpp` 的 `actRest/selfFit/selfUrgency`；`RoleTraits` 仍是职业特质单一事实源 |
| 群体阈值/契合度表 | `GroupConfig` + `src/group.cpp` 的 `kFitTable` |
| 王国批次/压力上限/据点宽高/初始人数、据点几何与扩展口 | `KingdomConfig` + `src/kingdom.cpp`；`include/kingdom_base.h`（level 恒1，尚无自动扩张） |
| 认领/探测/碰撞/归巢空位排序/按职业同步 | `include/claim.h` + `src/claim.cpp`；`src/resident.cpp` |
| 铁矿石/生态游荡刷新/矿脉接口 | `src/map.cpp`、`src/resource.cpp`；指纹字段在各 `mixInto` |
| 终端版式/右栏内容/配色 | `src/renderer.cpp`；改完同步 `verify` 渲染节与 `smoke` 版式节 |

---

## 11. 已知边界（诚实清单）

- **v4 Stage 2 Round 1 已开启动态注意力 B2（`alpha=1.5, alphaGroupSuppression=0.60`）、线性饱食/血量、`healFloor=0.25`、无承诺期与精确往返饱食门控**；`gamma = 0.0, delta = 0.0`（环境项与距离代价项）仍关闭。门控按每个 tick 的实时占位/位置/余数现算，不给 `Resident` 增加状态字段也不改 `map.h`。
- **v4 居民生理与职业特质边界**：`satiety/hp` 已动态、`armor` 仍恒0且不参与。非免疫职业（伐木工/矿工）饱食归零仍会进入 `Weakened`、每 10 tick 扣 1 血至 `minHpFloor=1`（绝不死亡/删实体），据点外虚弱被冻结；但正常决策下精确门控使非免疫职业不会接买不起的往返单，连续性催木实测不再白白饿弱冻结。猎人 `roleTraits.immuneToHungerWeakening==true` 完全豁免门控与虚弱/饥饿扣血，吃生肉恢复 2×（+10），野外不因饥饿空手折返（仅受伤折返）；吃生肉只回饱食，回血由据点内 `Rest`（`satiety > 0` 时每 10 tick +2 血，饱食 ≥90 且满血自动退出）完成。
- **v4 王国知识与压力边界**：王国只认每名居民最后一次**据点内**上报（按 id 覆盖，含 `meatSatietyRestore`），野外虚弱不上报；`refreshMeatPressure` 每 tick 在 ⑥-3 重算，`stopAll` 冻结三项目标并保留上报与饥饿肉压，吃肉消耗库存低于冻结目标时手动肉压按公式重新出现（Round 1 实测 `0` 后段 manual=16/combined=16；`S` 在 tick160 冻结肉目标3，同 tick 吃肉后库存2使 manual=16、hunger=33、combined=49，t179 库存0后 manual=50、hunger=100、combined=100，终态维持）。木/铁不被消耗，停工后仍保持0不反弹。
- **动物会动也可被猎杀，但没有逃跑/反击 AI、不繁殖**；只有 Cow/Sheep/Chicken 三种动物与 Tree，产出只分 Wood/Meat，没有皮革/羽毛等副产物。
- **矿脉可采且会枯竭，但铁矿只作库存与需求目标**；没有冶炼、工具、装备或建造消耗；`add(..., Kingdom)` 是预留接口（不占自然上限），当前没有生产建造系统。
- **据点 `level` 恒 1**：`width/height` 可配、已进指纹，但没有升级曲线或自动扩张逻辑；玩家仍不能直接指挥个体或凭空加库存，也不能直接喂食/改饱食血量。
- **没有怪物、难度曲线、存档/读档、胜负结束**；指纹只验证确定性，不能保存状态。
- **默认严格全图要求终端至少 158×52**；小终端请拉大/调小字号或用 `--view WxH` 固定视口调试（右栏会被视口高度截取）。
- **测试状态（实测）**：历史基线为 v2（351/57）、v3（453/113）、v4 Stage 1（842/215）、v4 Stage 2 旧提交（863/222）；v4 Stage 2 Round 1 最终干净构建零编译警告，`verify.exe` **925 / 925 通过**，`tools/smoke_test.ps1` **223 / 223 通过**（本次原始产物见 `.agy-dsh-loop/tk-v4-exact-gate-dyn-alpha/rounds/r001/artifacts/`）。
- `build.ps1` / `tools/smoke_test.ps1` 带 UTF-8 BOM；Windows PowerShell 5.1 读无 BOM 的 UTF-8 脚本会按 ANSI 解码，改 `.ps1` 请保留 BOM 与 CRLF。
