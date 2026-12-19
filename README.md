# TANK KINGDOM

C++17 终端**鱼缸**。

> 玩家不操控任何角色。玩家在缸外面：调需求、变速、暂停，然后**看王国在它自己的控制程序驱动下怎么应对、怎么发展**。

当前是 **v3（Round 1）**：默认完整的 50×50 世界——聚团山体、可涉水河流、山脚有限储量的铁矿脉、会游荡也会被猎杀的动物。王国有 **10×10 据点**与 **4 名居民：2 伐木工 + 1 猎人 + 1 矿工**；可分别催**木材 / 肉类 / 铁矿**，也可一键全部停工。界面仍是**左右分栏的严格全图**。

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
| `1` / `W`（也接受 `w`） | **催木材**：木材目标 = `max(旧目标, 当前木材库存) + 5`，重算木材压力；不动肉/铁 |
| `2` | **催肉类**：肉类目标 = `max(旧目标, 当前肉类库存) + 6`，重算肉类压力；不动木/铁 |
| `3` | **催铁矿**：铁矿目标 = `max(旧目标, 当前铁矿库存) + 9`，重算铁矿压力；不动木/肉 |
| `0` / `S`（也接受 `s`） | **全部停工**：三项目标全部降到各自当前库存，三项缺口/压力归零 |
| `[` `]` | 减速 / 加速：`0.5x → 1x → 2x → 5x → 10x → 30x → 100x → 500x`（到两端即停；`[` 从 1x 可降到 0.5x） |
| `空格` | 暂停 / 继续 |
| `R` | 换种子重开 |
| `Q` / `ESC` | 退出并打印本局摘要 |

> **v2 的"按 `2` 停工"已废弃**：v3 里 `2` 是催肉类；停工是 `0` 或 `S`。

玩家只能伸向世界/需求：不能直接指定某个居民去砍哪棵树/猎哪只/挖哪格，不能凭空加库存，也不能远程改野外个体的令。

- **按 `1`**：王国记下一批木材缺口 → 群体只读木压力，下 `Harvest` + 动态 `beta` → 两名伐木工**严格独占**分头找树（不抢同一棵）→ 砍倒只入各自背负（每棵 1 木）→ 回 10×10 据点踏入可用空格才**交货入库** → ⑥ 按剩余缺口降压、降 `beta`。
- **按 `2`**：猎人接 `Hunt` → 追到猎物同格或四邻，每 4 tick 挥一刀（10 伤害）；牛 30hp 三刀掉 3 肉、羊 20hp 两刀掉 2 肉、鸡 10hp 一刀掉 1 肉 → 整只记入背负并立即转 `Return` → 回据点交货，⑥ 才加肉库存并降压。
- **按 `3`**：矿工接 `Mine` → 走到矿脉四邻可通行格，读条 10 tick 挖一趟，每次 3 铁矿入背 → 回据点交货，⑥ 才加铁库存并降压。每格矿 30 储量，**恰好 10 趟枯竭变成平地**。
- **按 `0`/`S`**：三压力立刻归零，但野外者不会瞬间"心灵感应"——沿用出门前旧令（旧任务、旧权重）做完这趟，回据点才同步 `Standby` 留下；晚到的木/肉/铁仍正常入账，但缺口已 0，压力保持 0 不反弹。

### 图例（左栏）

| 符号 | 颜色 | 含义 |
| --- | --- | --- |
| `o` | 暗灰 | 居民 `Idle`：待命 |
| `@` | 亮黄 | 居民 `Work`：按职业工作（伐木工/猎人/矿工都可能是 `@`；河里半速） |
| `R` | 亮绿 | 居民 `Return`：回据点 / 踏入即交货 |
| `z` | 亮青 | 居民 `Rest`：保留状态（当前无恢复量） |
| `B` | 亮青 | 据点中心（默认 (25,25)） |
| `.` | 青色 | 据点 10×10 内其余空平地（默认 x,y∈[20..29]） |
| `T` / `C` / `S` / `k` | 绿 / 黄 / 亮白 / 亮黄 | Tree 树 / Cow 牛 / Sheep 羊 / Chicken 鸡 |
| `##` / `~~` / `**` | 白 / 亮蓝 / 亮紫 | 山体 Wall（不可走、挡视线）/ 河流 Water（可走、不挡视线、任何职业半速）/ 矿脉 Ore（不可走、挡视线、有限储量，挖空当刻变平地） |
| `.` | 暗灰 | 普通平地 Floor：可走，自然生态生成/刷新与游荡唯一落点 |

一格只画一个对象，优先级 **居民 > 资源 > 据点标记 > 地形**：居民与世界实体可同格（跨层重叠允许），同格只显示居民；据点标记只覆盖普通平地（矿挖空成平地且位于据点内就显示青色 `.`）。字形是**状态**不是职业；右栏第三层 `#1 #2` 是伐木工、`#3` 猎人、`#4` 矿工。

---

## 3. 三层架构与 v3 机制

```
王国层 Kingdom ──KingdomDemand{木压力, 肉压力, 铁压力}──▶ 群体层 KingdomGroup
  ▲                                                         │ 三条 GroupOrder：木 Harvest / 肉 Hunt / 铁 Mine（各带动态 beta 与契合度）
  │                                                         ▼
  └──── ActionResult{交货类型/数量 + 事件标记} ◀──── 个体层 Resident ×4（2 伐木工 + 1 猎人 + 1 矿工）
```

**只读快照进，申报出来。** 通过 `include/contract.h` 通信；`main.cpp` 只编排。

| 层 | 现在做什么 |
| --- | --- |
| **王国层** `Kingdom` | 木/肉/铁各一套 `{target, batchSize}`（默认 5 / 6 / 9）；压力 = `clamp(floor(缺口 * 100 / 批次), 0, 100)`；只在按键/停工或 ⑥ 收到对应资源交货时重算该项。持有 `KingdomBase`：默认 `center=(25,25), level=1, width=10, height=10` → `[20..29]²` 共100格 |
| **群体层** `KingdomGroup` | 无行为状态纯函数（别名 `WoodcutterGroup` 保留）：每职业只读自己那份压力；`p>0 且 p>=阈值(默认1)` → `Harvest/Hunt/Mine`、`weight=clamp01(p/100)`；否则 `Standby`、`weight=1.0` |
| **个体层** `Resident` ×4 | ③④ 只读：据点内同步本职业最新命令 → 探测未锁定目标 → 四候选打分选状态 → `Work` 时独占认领；⑤ 固定顺序执行走/砍/攻击/采矿/归巢交货；⑥ 落账 |

### 3.1 三类资源的账与压力

```
缺口 deficit  = max(0, target - max(0, 当前库存))
压力 pressure = clamp(floor(deficit * 100 / max(1, batchSize)), 0, pressureMax)   // 默认上限 100
```

| 资源 | 默认一批/目标 | 默认交货节奏 → 库存 → 压力（向下取整） |
| --- | --- | --- |
| 木材 Wood | 5 | 每次交 1：库存 0→100%；1→80%；2→60%；3→40%；4→20%；5→0% |
| 肉类 Meat | 6 | 每次交 3（一头牛）：库存 3→`300/6=50`；6→0% |
| 铁矿 Iron | 9 | 每次交 3（一趟）：库存 3→`600/9=66`；6→`300/9=33`；9→0% |

- **只有交货入库才降压**：砍树/击杀/挖矿只增加个体背负，库存/缺口/压力/群体 `beta` 都不动；⑥ 才 `game.wood/meat/iron += deliveredAmount` 并重算该项压力。
- **库存唯一权威**：只在 `main.cpp` 的 `Game::wood/meat/iron`；`Kingdom` 不存库存，个体背负不是库存。
- **再次催货**：目标 = `max(旧目标, 当前库存) + 一批`。例：木材目标5库存2时再按 `1` → 目标10、缺口8 → 压力 `min(160,100)=100`；库存已7、旧目标5时再按 `1` → 目标12、缺口5 → 100。超额入库库存照记、缺口夹0。三项请求互不影响；`0/S` 同时把三项目标降为当前库存并归零三压力。停工后晚到入库仍记账，但目标不变、压力保持0。
- **`ActionResult`**：`deliveredType/Amount` 只在 `Return` 踏入据点时非零（单一资源）；`treeFell`（本tick砍倒，Wood+1已入背）、`preyKilled`（本tick击杀，整只肉3/2/1已入背）、`oreMined`（本tick挖出`actual=min(储量,3)`已入背）、`oreDepleted`（本次挖后该格归零并变`Floor`）。事件本身不入库，只供消息/自检。

### 3.2 三职业、四居民

| 职业 | 默认人数/序号 | 攻击 | 负重上限 | 工作参数 | 产出（先入背） |
| --- | --- | ---: | ---: | --- | --- |
| 伐木工 `Woodcutter` | 2 名 #1 #2 | 0 | 1 木材 | 站上树格读条 6 tick | 每棵 1 木材 |
| 猎人 `Hunter` | 1 名 #3 | 10（唯一有攻击力） | 3 肉 | 同格或四邻（不含斜）挥刀，每 4 tick 一刀 | 牛 3 肉（30hp/3刀）/ 羊 2 肉（20hp/2刀）/ 鸡 1 肉（10hp/1刀） |
| 矿工 `Miner` | 1 名 #4 | 0 | 3 铁矿 | 站到矿脉四邻可通行格读条 10 tick | 每趟 `min(该格剩余储量, 3)` 铁矿；默认每格 30 储量→10 趟挖空变 `Floor` |

- 开局按"伐木工→猎人→矿工"创建，id 1..N；默认出生格 `(24,25)`、`(26,25)`、`(25,24)`、`(25,26)`（据点内可用平地）。人数可配 `KingdomConfig::woodcutterCount/hunterCount/minerCount`。
- 三职业共用四状态骨架；`Work` 按职业分派。地形移动代价共用：Floor 1、Water 2，移动冷却 `max(1,移动间隔2)*cost` → 平地每 2 tick 一格、水里每 4 tick 一格（任何职业都半速）。
- **完成后立即转 `Return`**：砍倒/击杀/挖出矿的那一 tick 在 ⑤ 里直接置 `Return`，下一 tick 才按归巢规则走回，不要求先回中心。

### 3.3 打分公式、可行性与迟滞

```
行为分 = α·自身需求 + (β · heldOrder_.weight)·群体契合度 + γ·环境 − δ·代价
当前 alpha=0, beta=1.0, gamma=0, delta=0（仅群体项生效）；四项特征先归一化；Candidate.total()=可行?总分:0
```

木材压力 100 时 `beta=1.000`，Work 群体项 `1.0×1.0×0.85=0.850`；交货后压力 80，据点内个体下一 tick 同步新令后 Work 项 `1.0×0.8×0.85=0.680`。右栏 `四项` 与 `Top3` 显示同一份 `ScoreTerms`。

| 群体任务 | Idle | Work | Return | Rest | beta（weight） |
| --- | ---: | ---: | ---: | ---: | --- |
| `Standby` 待命 | 0.70 | 0.00 | 1.00 | 0.40 | 固定 1.000 |
| `Harvest` 伐木 | 0.20 | 0.85 | 1.00 | 0.00 | `clamp01(woodPressure/100)` |
| `Hunt` 狩猎 | 0.20 | 0.85 | 1.00 | 0.00 | `clamp01(meatPressure/100)` |
| `Mine` 采矿 | 0.20 | 0.85 | 1.00 | 0.00 | `clamp01(ironPressure/100)` |

- **四状态**：`Idle` 待命不动；`Work` 按职业工作；`Return` 归巢交货；`Rest` 保留（α 未开、无恢复量）。
- `Work` 可行 = 未满载（`carryingAmount_ < carryCapacity_`）**且**探测到可用目标（未锁、树格/站位未被其他王国实体占、矿有可达站位）。不可行原因显示在候选里，如"已满载，先回据点交货"、"所有树已被队友锁定"；`Top3` 仍列出并标 `[不可行]`、分数0，但永远不会被选中。
- `Return` 可行 = 背上有货，**或**（在据点外且（手持旧令为 `Standby` 或 当前没有可行工作））。在据点内空手想 Return 不可行。
- 迟滞：`switchMargin=1.15`、`commitTicks=10`；挑战者须超过当前分×1.15（当前分<=0 时 >0 即可）。但**当前状态不可行时立即换**；`stateComplete_`（刚完成任务）豁免承诺期。
- **归巢**：若已在 10×10 据点内立即交货（有背货则整份申报并清空背负；空手也完成归巢，申报 None/0）。在外则每次走一步前收集据点矩形内**在界内、可通行（Floor/Water）、未被其他王国实体占用**的格，按到当前位置的曼哈顿距离升序（平局 y 小、再 x 小），依次尝试加权最短路，第一个有路的走一步；踏入矩形任意合法格的当 tick 立即交货。

### 3.4 禁止心灵感应：按职业同步

- 每个居民私有 `heldOrder_`（任务+权重）。每次 `decide()` 开头**仅当 `base.contains(position_)`** 才同步本职业最新命令：伐木工读木令（Harvest/Standby）、猎人读肉令（Hunt/Standby）、矿工读铁令（Mine/Standby）。
- 野外者探测、可行性、契合度、weight 全用旧 `heldOrder_`：催别的资源、按 `0/S`、队友交货导致压力下降，都不会立刻改变其任务或权重；必须等某 tick 在据点内由 decide 开头刷新。据点内同步后本 tick 立即生效；若在 ⑤ 刚踏入并交货，手持令下一 tick decide 才刷新。
- `heldOrder_.task` 与 `weight` 的精确 double 位模式都进指纹。右栏 `[据点内-已同步]`/`[野外-沿用旧令]` 按当前位置是否在据点内显示。

### 3.5 严格独占认领与分层碰撞

**`TargetClaimTable`（别名 `ClaimRegistry`，`include/claim.h`）**是全体居民共享的行为状态：

- 两类键：`TargetKey::entity(EntityId)` 用于树/牛/羊/鸡（按确定性唯一 id，**动物游荡不脱锁**）；`TargetKey::ore(Vec2)` 用于矿脉格（按坐标）。
- **严格独占**：一个目标只要被某 owner 认领，其他任何 owner 的 `claim()` 都失败且不改锁；查询者必须先避开他人已认领的目标。旧版"只剩最后一棵允许共用"已删除：最后一棵先规划者锁定，后规划者 `Work` 不可行（"所有…已被队友锁定"），只能归巢待命或等锁释放。
- 同一 owner 重复认领幂等；一个 owner 同时只持一个目标，认领新目标先释放自己的旧锁；`ownerId=0` 保留为无人认领；`release(key)`、`releaseByOwner(owner)`、`clear()` 供释放/重开。全部条目按 key 顺序进指纹。
- **规划时锁定**：认领/换锁在只读 `decide()` 末尾（仅最终状态 Work），四人按 #1→#4 规划，先规划者新锁对后规划者立即可见。
- **释放时机**：切离 Work/没选上 Work → 立即释放；砍倒树、击杀猎物、挖出矿（或目标/站位失效、放弃本次锁定）→ ⑤ 释放；未击杀的挥刀保留锁；猎人按 id 跟踪移动中的猎物不脱锁不重选；`Return` 踏入据点交货释放；新开一局清空。

**碰撞分两层，层内严格互斥，跨层允许重叠**：

| 层 | 层内规则 | 跨层 |
| --- | --- | --- |
| 王国实体层（4 居民） | 寻路回调把其他王国实体当前占位代价记为 `0`（不可走）；`stepToward` 真正移动前再做执行层硬校验，绝不踏入他人所在格 | 可与树/动物同格；Wall/Ore 不可走 |
| 世界实体层（树/动物） | 任意两个世界实体不同格；生成/刷新只落无世界实体的 Floor，游荡只选原地或世界层无占用的四邻 Floor | 可进据点、可在居民出生格上、可与居民同格；游荡不看据点/居民 |

- ⑤ 的占位**实时**：`main.cpp` 维护 `occupiedByKingdom`，第 i 人执行完立刻更新为新位置，后面的人看到最新占位；③④ 探测用 tick 起始静态快照，目标冲突靠认领表。
- 世界生态生成/刷新/游荡与据点完全解耦：没有"避开据点"或"离出生点多远"规则（旧 `minDistanceFromSpawn` 已删除）；开局在据点里甚至居民出生格上看到树/动物都合法。

---

## 4. 一个 tick 的七段同步钟

```
① 王国层   输入：1->木目标+5；2->肉目标+6；3->铁目标+9；0/S->三目标=当前库存；对应压力重算 -> KingdomDemand【只读世界】
② 群体层   木/肉/铁压力分别 -> Harvest/Hunt/Mine/Standby + 动态 beta -> 三条 GroupOrder        【只读世界】
③④ 个体层 4 人全部：据点内同步本职业令 -> 探测 -> 四候选打分选态 -> Work 时独占认领/否则释放；全完成后才进⑤【只读世界】
──────────────────────────────────────────────────────────────────────────────────────────────
⑤ 执行    固定顺序 #1->#2->#3->#4：按实时 occupiedByKingdom 走一格 / 砍树 / 挥刀 / 矿边读条 / 踏入据点交货；
          每人执行完立即更新占位；完成/放弃释放认领；可改 map/资源场/认领表               【改世界】
⑥ 结算    仅 delivered 按资源入账 wood/meat/iron；对应 onDelivered 重算压力；写消息；
          tickWander(动物游荡) -> tickRespawn(自然刷新)                                    【改世界】
⑦ 计时指纹 tick 已在开头+1；fingerprintOf 在渲染/--trace/摘要时现算                             【观测】
```

- **①②③④ 都在任何世界改动之前完成**：四名个体全部决策完，⑤ 才开始执行；地图/资源/账本只在 ⑤⑥ 修改，③④ 只改自身决策状态与认领表，①② 只改控制器。
- **⑤ 的占位实时更新**：第 i 人执行完立刻用其新位置更新，后面的人看到最新占位；序号大者可踏入序号小者刚腾出的旧格，反向不行，同 tick 换位不可能。
- **⑥ 先 `tickWander` 后 `tickRespawn`**：到期动物先从原地+四邻合法 `Floor` 空位中随机选一个（含原地不动）；随后刷新补缺口的自然个体；新刷出的本 tick 不游荡，⑤ 已击杀的不参与。消息：有任一入库只发合并交货消息；否则有砍/猎/挖/枯竭才发事件提示（记入背负、回据点交货才入库降压/枯竭格变平地）。
- **0.5x 不进入逻辑**：`tickWorld` 没有时间/deltaMs 参数，冷却/读条/游荡/刷新全整数 tick。

### 状态指纹包含什么

`fingerprintOf(game)` 固定顺序汇总，64 位 FNV-1a → 16 位小写十六进制；右栏显示完整值的末 6 位：

- `tick`；`GameMap::mixInto`：宽高/矿参数/**每格地形+剩余矿储量**；`ResourceField::mixInto`：四刷新计时器、`nextId_`、每实例 `id/position/type/origin/hp/moveCooldown`；
- `TargetClaimTable::mixInto`：条目数 + 按 key 有序的每条 `kind/entityId/tile.x/tile.y/owner`；
- `Kingdom::mixInto`：三套 `target/batchSize`、三压力、据点 `center/level/width/height`；内核 `wood/meat/iron`；
- 居民数组长度 + 每个 `Resident::mixInto`：id、职业、攻击/攻击冷却、位置/状态、目标/进度/所需tick、hp/satiety/armor、移动冷却、承诺计数/标记、**`heldOrder_.task` + `weight` 的 double 位模式**、背负类型/数量/容量、实体锁/矿格锁/站位、缓存路径；`Rng::draws()`。

观测字段（面板理由、`source_`、`injections_`、`lastDecision_/lastCandidates_/decisionCount_`、消息 TTL、倍速、暂停、渲染状态等）不进指纹。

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

- 默认二参 `findPath` 每格代价1；加权重载按固定 **Up,Down,Left,Right** 松弛，最小堆键 `(累计代价, 行优先格下标)` 稳定破平，只在严格更小时更新前驱。返回不含起点、含终点的最短路；起终点任一不可走/相同/空回调/不可达返回空。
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
- **与据点解耦**：`spawn(map,cfg,rng)`、`tickWander(map,rng)`、`tickRespawn(map,cfg,rng)` 都不接 `KingdomBase`；带 `base` 的旧重载完全忽略它。自然生成/刷新/游荡只认 `Floor` + 世界实体层内部互斥，不避开 10×10 据点、不看居民、不再有 `minDistanceFromSpawn`。世界实体可落在据点内/出生格上/与居民同格（跨层允许）；但任意两个世界实体永不同格。

---

## 7. 界面：方案 1A 左右分栏 + 严格全图（v3 观测台）

- **总尺寸**：左栏 102 列（50×2 内容+2 边框）+ 右栏 56 列（内宽54+2 边框）= **158 列**；高度 50 行地图 + 上下边框 = **52 行**。`frameWidth()/frameHeight()` 恒等于实际 `compose()` 输出。
- **固定取景**：`RenderState` 无 focus，`computeOrigin` 不读任何居民/资源坐标；完整视口 origin=(0,0)，显式小视口固定居中，越界格留空。
- **严格降级**：未传 `--view` 且终端 `< 所需宽 || < 所需高` → 只输出 64×7 等宽提示块（当前终端宽高、所需最小宽高、拉大窗口/调小字号、`--view` 调试提示），不画裁切帧；差 1 列/行也降级，窗口够大自动恢复。显式 `--view WxH` 绕过门控，宽夹 `10..400`、高夹 `6..400`，固定输出 `viewW×2+2+56` 列、`viewH+2` 行，右栏只显示内容前 `viewH` 行。
- **左栏颜色/字形**（每格2列，优先级 居民>资源>据点>地形）：居民 `o` 暗灰 / `@` 亮黄 / `R` 亮绿 / `z` 亮青；资源 `T` 绿 / `C` 黄 / `S` 亮白 / `k` 亮黄；据点中心 `B` 亮青、其余据点内 Floor `.` 青色；普通 Floor `.` 暗灰、Wall `##` 白、Water `~~` 亮蓝、Ore `**` 亮紫。据点标记只覆盖 Floor。
- **右栏内容（正常游戏恰 50 行；`viewH=50` 全显示）**：

| 内容行 | 显示 | 颜色 |
| ---: | --- | --- |
| 1–3 | `TANK KINGDOM \| 王国观测台`；`Tick N \| 倍速 <0.5x/1x/...> \| 运行中/已暂停`；`种子 S \| 指纹 xxxxxx` | 标题亮青；运行行暂停亮紫/运行亮绿；种子指纹白 |
| 4–13 | 分隔线；`[王国库存] 木/肉/铁`；三组各两行：`木材/肉类/铁矿 库存 x \| 目标 y \| 缺口 z` + `木/肉/铁压力 [10格条] p`（填充 `ceil(p*10/100)` 个 `#`）；`据点 中心(25,25) \| 范围 10x10 \| 等级 1` | 小节亮蓝；数据白；压力 p≥80 亮红、1..79 亮黄、0 亮绿 |
| 14–18 | `[世界生态] 自然数/自然上限 \| 铁矿脉`；`Tree(T) 12/12 \| Cow(C) 3/3`；`Sheep(S) 4/4 \| Chicken(k) 5/5`；`铁矿脉 6 格 \| 总储量 180 \| 每次 3 铁矿`（数字随局面变） | 物种行绿；铁矿脉行亮紫 |
| 19–24 | `[第一层 王国 -> 群体]`：木/肉/铁各 `压力 p \| 缺口 d/批次 b`；`压力=clamp(缺口*100/批次,0,100) \| 交货才降压` | 数据亮黄；公式暗灰 |
| 25–29 | `[第二层 群体 -> 个体]`：`木: <task> beta=0.xxx \| 提示>`、`肉: ...`、`铁: ...`；Standby 提示"无缺口待命归巢"，Harvest/Hunt/Mine 分别"有缺口派伐木/狩猎/采矿" | 亮青 |
| 30–38 | `[第三层 个体层] 4 名王国实体`：每槽两行。状态行如 `#1 伐木工 @ Work (24,25) 背负 木1/1 [据点内-已同步]`（`#3` 猎人、`#4` 矿工；野外标记 `[野外-沿用旧令]`）；手持行 `    手持 Harvest [伐木] beta=1.000`。空槽 `#n [空槽]`+`    手持 -` | 状态行按居民状态色；手持行白；空槽暗灰 |
| 39–46 | 分隔线；`主观测 #1: <状态> <总分> [换]/[保持]`（亮黄）；`理由: ...`；`四项 自身 .. \| 群体 .. \| 环境 ..`、`     代价 .. \| 总分 ..`（白）；`Top3 #1/#2/#3 <状态> <分>`，选中追加 `[采纳]`、不可行追加 `[不可行]`（#1白，其余暗灰）。固定观察 `residents[0]`（默认 #1） | 见左 |
| 47–50 | `[事件消息]` 两行（白；交货/砍倒/击杀/采矿/枯竭等实时消息；无消息时由 main 填种子/地图尺寸/显示模式）；`[按键提示]` 两行（暗灰；`1催木材 2催肉类 3催铁矿 \| 0/S 全部停工 \| [ ] 变速(0.5x起) \| SPACE 暂停 \| R 重开 \| Q 退出`） | 白 / 暗灰 |

- **排版铁律**：所有行宽、补齐、折行、截断只用 `tk::terminal::displayWidth()`（中文/全角占2列），不按字节；对齐区禁用 Unicode 歧义宽度字符 `→ ← · β × （）`，统一 ASCII `-> <- | beta x ()`。16 色 ANSI 仅在颜色变化时写前景色；`--plain` 无转义（重定向自动启用，`--color` 强制彩色）。
- 渲染器**纯只读**：`RenderState` 只含只读指针/值快照，不修改世界、不调 Rng、不读现实时间。右栏仅正常运行时为 50 行；若外部构造的 `RenderState` 尚无决策或 Top3 不足 3 条，内容会少行，但右栏仍固定 50 行高、余下留空，帧尺寸不变。

---

## 8. 怎么验证它现在是好的

```powershell
.\build.ps1                              # 配置+编译 tank_kingdom.exe（零编译警告目标）
cmake --build build --target verify       # 编译 v3 自检器 build\bin\verify.exe
.\build\bin\verify.exe                   # 退出码 0、失败 0、输出“全部通过”
.\tools\smoke_test.ps1                   # 端到端回归：退出码 0、全部 [PASS]
```

全部零编译警告、全绿才算完成。**v3 实测：`verify.exe` 检查项 453 个、失败 0 个、全部通过；`smoke_test.ps1` 通过 113 / 113 项、失败 0 项、全部通过；干净重建零编译警告。** 旧文档的 `verify 351 项 / smoke 57 项` 是 v2 历史计数，v3 不沿用。

### 8.1 `verify.exe`（C++ 可执行规格）

`tools/verify.cpp` 直接链接 v3 源码，逐节输出 `[标题]` 与 `ok/FAIL`，末尾 `检查项 N 个，失败 M 个`，退出码 0 表示全过。v3 覆盖：Rng/打分基础；地图 50×50、边框、10×10 保护、河避让、矿脉边缘与连通、视线；矿 30 储量/每趟3/10次枯竭成 Floor、非法挖掘返回0、`mixInto` 含储量；等权/加权 Dijkstra、地形与占位代价0；生态表/id唯一递增/只落Floor不避据点/游荡含原地无逃跑/刷新计时上限/`damageById`/指纹；认领两类键/严格独占/幂等/释放/有序 `mixInto`；王国批次5/6/9、三种压力示例、二次催货、停工晚到、10×10边界、契合度表、三职业读压与动态β、Input脚本映射；三职业属性/移动节奏/伐木6tick/猎人10伤4tick/矿工10tick/枯竭、完成即转Return、10×10归巢空位排序、按职业无心灵感应、独占不共享、余量承诺；七段全链路木/肉/铁/stopAll与账本守恒；渲染158×52/右栏50行/配色/字形/降级/显式视口；指纹确定性。

### 8.2 `tools\smoke_test.ps1`（黑盒进程级）

驱动真实 `build/bin/tank_kingdom.exe`（`--script/--frames/--trace/--turbo/--plain/--view/--speed`），核对退出码、stdout 摘要/帧、stderr trace；临时输出在 `build/_smoke/`。v3 覆盖：verify门禁；确定性（同种子同输入重复、turbo与正常、相同tick输入下0.5x/1x/10x一致、显示模式不改世界、换种子/换输入变指纹、0.5x显示、`[`降到0.5x、`--speed`小数/越界取最近档）；降级提示与 `--view 50x50/40x15/4x3`；右栏v3 50行与宽度/歧义字符审计；仅木/仅肉/仅铁/三项全催端到端与`--trace`；`0`与`S`停工、野外沿用旧令、晚到入库；无命令基线（不砍/不猎/不挖，但动物照常游荡）；边界地图/重开/`--help`。共 113 项断言，实测全部通过。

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
  --trace N         tick 数能被 N 整除的帧后往 stderr 打一行（含 tick=0 初始帧）；含16位指纹、木/肉/铁库存、三压力、树数、矿格数、居民数及每人角色/状态/坐标/背负；不污染 stdout
显示
  --plain / --color  关闭/强制 ANSI 颜色与光标控制；-h / --help 显示帮助
```

---

## 10. 配置与"想改什么，改哪里"

`include/config.h` 是唯一数字源。v3 关键默认：据点宽高10（`kDefaultBaseWidth/Height`，MapConfig/KingdomConfig共用）、三批 **5/6/9**、pressureMax100、初始人数 **2/1/1**；矿 **每格储量30/每趟产量3**、oreClusters3/orePerCluster2、wallDensityPercent10/wallSmoothingIterations3/generateRiver=true/spawnClearRadius3；`ResourceConfig::species` 见第6节（已删 `minDistanceFromSpawn`）；`ResidentConfig` moveIntervalTicks2/carryCapacity1/**hunterAttack10/hunterAttackIntervalTicks4/hunterCarryCapacity3/minerMineTicks10/minerCarryCapacity3**；`DecisionConfig` alpha0/beta1.0/gamma0/delta0/switchMargin1.15/commitTicks10；`GroupConfig::harvestPressureThreshold1`；`GameConfig` tickMs33、frameIntervalMs33、defaultSpeedMultiplier1（运行时起始档实取 main 的 kDefaultSpeedIndex=1；tickMs/defaultSpeedMultiplier当前无读取点）。

| 想做的事 | 改哪里 |
| --- | --- |
| 地图尺寸/山密度/CA轮数/河开关/矿簇/矿储量与产量/据点保护宽高 | `config.h` 的 `MapConfig` + `src/map.cpp` 对应步骤；默认值同步 `ResourceField`/`KingdomConfig` 相关字段 |
| 生态数量/上限/刷新/间距、物种数值表（血量/产出/耗时/游荡间隔） | `ResourceConfig::species`；`src/resource.cpp` 的 `kResourceTable` + `include/resource.h` |
| 职业攻击/攻速/负重/移动间隔/矿工读条、决策权重与迟滞 | `ResidentConfig` / `DecisionConfig`；行为在 `src/resident.cpp` |
| 群体阈值/契合度表 | `GroupConfig` + `src/group.cpp` 的 `kFitTable` |
| 王国批次/压力上限/据点宽高/初始人数、据点几何与扩展口 | `KingdomConfig` + `src/kingdom.cpp`；`include/kingdom_base.h`（level 恒1，尚无自动扩张） |
| 认领/探测/碰撞/归巢空位排序/按职业同步 | `include/claim.h` + `src/claim.cpp`；`src/resident.cpp` |
| 铁矿石/生态游荡刷新/矿脉接口 | `src/map.cpp`、`src/resource.cpp`；指纹字段在各 `mixInto` |
| 终端版式/右栏内容/配色 | `src/renderer.cpp`；改完同步 `verify` 渲染节与 `smoke` 版式节 |

---

## 11. 已知边界（诚实清单）

- **仍是 β 主导的 Round 1。** `alpha=gamma=delta=0`、`beta=1.0`；`Rest` 是保留状态，无恢复量。居民 `hp/satiety/armor` 是常量，不会受伤/饿死；个体拒绝旧令靠可行性与契合度表，不是自身需求。
- **动物会动也可被猎杀，但没有逃跑/反击 AI、不繁殖**；只有 Cow/Sheep/Chicken 三种动物与 Tree，产出只分 Wood/Meat，没有皮革/羽毛等副产物。
- **矿脉可采且会枯竭，但铁矿只作库存与需求目标**；没有冶炼、工具、装备或建造消耗；`add(..., Kingdom)` 是给将来王国种树/培育预留的接口（不占自然上限），当前没有生产建造系统。
- **据点 `level` 恒 1**：`width/height` 可配、已进指纹，但没有升级曲线或自动扩张逻辑；玩家仍手动按键催三类资源，王国不会自动看人口/威胁立项。
- **没有怪物、难度曲线、存档/读档、胜负结束**（`game.over/gameOver` 保留未启用）；指纹只验证确定性，不能保存状态。
- **默认严格全图要求终端至少 158×52**；小终端请拉大/调小字号或用 `--view WxH` 固定视口调试（右栏会被视口高度截取）。
- **测试状态**：v3 干净重建零编译警告；`verify.exe` 453 项、失败 0；`smoke_test.ps1` 113 项、失败 0，全部通过。以实际测试输出为准。
- `build.ps1` / `tools/smoke_test.ps1` 带 UTF-8 BOM；Windows PowerShell 5.1 读无 BOM 的 UTF-8 脚本会按 ANSI 解码，改 `.ps1` 请保留 BOM 与 CRLF。
