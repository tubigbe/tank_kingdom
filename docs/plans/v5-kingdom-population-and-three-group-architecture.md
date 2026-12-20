# TANK KINGDOM v5 设计与实施完整方案
## —— 基因式人口最大化、三大群体双向压缩架构、1×1 住房扩容与一次性职业装备消耗

> **文档状态**：方案已由用户拍板定案，供新对话 / 执行智能体直接接手按 Step 1 → Step 2 分步落地。  
> **基准基线**：`master` 分支 `95c2c18` 及紧随其后的 DSH 冗余代码清理轮次（抽离 `include/simulation.h` + `src/simulation.cpp`）。  
> **Git 身份硬要求**：提交与推送必须使用 **`tubigbe <chenyoo.zhang@gmail.com>`**，远端 `git@github-chen:tubigbe/tank_kingdom.git`（绝不切回其他账号）。

---

## 0. 接手开工前必查清单

在写任何业务代码前，执行者必须先完成以下 3 项核对：

1. **阅读 [AGENTS.md](../../AGENTS.md)** 与 [.dsh/logs/design/架构.md](../../.dsh/logs/design/架构.md)（只读，严禁修改或删除 `.dsh/logs/` 下的任何已有条目）。
2. **核验 DSH 冗余清理轮次结果**：
   - 检查 `build/_cleanup_report.md`、`git status -sb` 与工作区修改（特别是新抽出的 `include/simulation.h` / `src/simulation.cpp`）。
   - 若 DSH 清理改动尚未提交，先独立跑通 `.\build.ps1` → `cmake --build build --target verify --parallel` → `.\build\bin\verify.exe` → `cmake --build build --target sim_bench --parallel` → `.\tools\smoke_test.ps1`，确认全绿后先做一次干净的 `refactor` 提交再开始 Step 1。
3. **检查 Git 身份**：确认 `git config user.name` 为 `tubigbe`，`git config user.email` 为 `chenyoo.zhang@gmail.com`。

---

## 1. 核心设计哲学与已拍板规则清单

以下所有规则均已由用户逐条确认，实施中不得擅自改弱或偷换概念：

| # | 模块 | 已拍板规格 |
|---|---|---|
| 1 | **王国底层哲学** | 类似生物基因：王国**唯一终极目标是存活人口最大化**，一路顶满当前等级理论上限（Lv1 10×10 据点为 **400 人**）。粮食、住房、木铁、分工全部退居为服务人口存续与增长的手段与物理约束。 |
| 2 | **删除旧边界储粮奖励** | 彻底移除旧版“全员跑一趟地图边界所需饱食储备（`boundarySatietyRequired` / `expeditionTarget`）”对王国奖励和粮食压力的绑定。住房本身也不直接作为奖励项。 |
| 3 | **Lv1 胜利条件** | 存活人口达到 **400**（$N_{\text{alive}} \ge 400$）时，**王国胜利，游戏正常结束**并输出结算摘要。 |
| 4 | **放开人口上限** | 删除 `KingdomConfig::maxResidentsCap = 48` 硬上限。人口按固定周期（100 tick）持续外生自然增长（挨饿照涨），物理上界完全由当前等级理论满房容量（400）决定。 |
| 5 | **全员平等死亡机制** | 删除 `minHpFloor = 1` 不死保底。**全员（包含初始 4 元老）**只要因饥饿（`Starving`）或无家可归（`Homeless`）扣血至 `hp <= 0`，即**真正死亡并从世界移除**，同步释放一切认领与农田绑定。 |
| 6 | **1×1 住房（单格 4 人）** | 建在 10×10 据点内部的普通空地上（1×1 格，完工后替换显示字符如 `H`）。普通据点格容量 1 人（初始总容量 100），住房格容量 **4 人**（每座住房净增 +3 容量；100 格全建满 = 400）。同一已完工住房格允许最多 4 人重叠站立/居住。 |
| 7 | **无家可归惩罚与顺序** | 当 $N_{\text{alive}} > \text{当前据点总容量}$ 时，按**确定性先来后到（按 `residentId` 升序分配床位，ID 最大的后生人口优先无家可归）**判定 `Homeless`。无家可归者：**无法在据点进食补粮**，且**每 tick 固定扣 1 滴血**（满血 100 最多撑 100 tick 死亡）。容量恢复后立即解除。 |
| 8 | **三大群体与三层压缩** | 激活中间层（群体层），严格划分 **居民群体（Civilian）**、**工作群体（Worker）**、**士兵群体（Soldier）**。个体在据点内只向所属群体上报，群体聚合压缩为 **O(1) 定长 `GroupSummary`** 上交王国；彻底消灭王国层的 `map<residentId, Report>`。 |
| 9 | **新出生默认进入居民群体** | 所有外生新增人口**默认出生为无职业居民（Civilian）**，吃粮、占房、不生产、不作战。**绝不强行默认塞成伐木工**，完全由王国自主决策是否配装转职。 |
| 10 | **一次性职业装备消耗** | 方案一（一次性配装消耗）：初始 4 元老（1 伐木 + 1 工匠 + 1 猎人 + 1 矿工）永久锁职且免消耗；猎人永不新增；后续人口每次分配/转职到目标工种时一次性扣库：**伐木工 = 免费（0）**、**矿工 = 木**、**工匠 = 铁**、**农民 = 木 + 铁**、**士兵 = 预留配置位**。 |
| 11 | **买不起 = 等着攒料** | 买不起目标职业装备时，该动作 `feasible = false`（绝不降级塞给免费伐木工）；缺木/缺铁的配装需求自动汇入木/铁压力，等工人攒够料后由王国再次决策上岗。 |
| 12 | **允许撤回居民群体** | 允许王国通过 `DismissToCivilian` 把闲置过剩的非元老工人**免费撤回居民群体**（不退还之前消耗的装备；日后再上岗重新扣一次性装备费）。 |
| 13 | **数值物理标定** | 住房建造成本（木+铁）与工期、各职业一次性装备成本（木/铁）、短期食物周转系数与住房提前量，全部通过 `tools/sim_bench.cpp` 跑多组参数标定后落盘 `include/config.h`，不拍脑袋写死。 |

---

## 2. 三层双向压缩架构与通信契约（`include/contract.h`）

### 2.1 四跳通道总图

```
                 下行指令                                    上行反馈
      ┌─────────────────────────┐                ┌─────────────────────────┐
      │       王国层 Kingdom     │                │       王国层 Kingdom     │
      └────────────┬────────────┘                └────────────▲────────────┘
                   │ ① KingdomDirective                       │ ④ KingdomFeedback
                   │    (6 个压力 + 1 个动作)                   │    (3 份定长群体摘要 + 世界账本)
                   ▼                                          │
      ┌─────────────────────────┐                ┌────────────┴────────────┐
      │  三大群体层 (Groups)     │                │  三大群体层 (Groups)     │
      │ Civilian/Worker/Soldier │                │ Civilian/Worker/Soldier │
      └────────────┬────────────┘                └────────────▲────────────┘
                   │ ② GroupOrder                             │ ③ MemberReport
                   │    (保持 2 字段: task, weight)            │    (仅据点内上报: 7 字段)
                   ▼                                          │
      ┌─────────────────────────┐                ┌────────────┴────────────┐
      │       个体层 Resident    │                │       个体层 Resident    │
      └─────────────────────────┘                └─────────────────────────┘
```

**依赖方向铁律不变**：
- `include/contract.h` 是层间唯一契约；
- `Kingdom` 绝不 `#include "resident.h"` 或 `"building.h"`；
- `Group` 只依赖 `contract.h` 与 `config.h`，绝不 `#include "resident.h"`；
- 双向禁止心灵感应：个体**仅在据点内**向所属群体递交 `MemberReport` 并同步最新 `GroupOrder`。

### 2.2 新增基础契约枚举

```cpp
enum class GroupKind {
    Civilian,  // 居民群体：无职业自由人口（所有新增人口默认出生在此）
    Worker,    // 工作群体：伐木/猎人/矿工/工匠/农民
    Soldier,   // 士兵群体：独立非生产作战群体（本阶段先建完整契约与骨架）
};

// 轻量子专业标签：放在 contract.h，避免群体层反向依赖 resident.h
enum class WorkSpecialty {
    None,        // 居民（无生产职业）
    Woodcutter,  // 伐木工
    Hunter,      // 猎人（仅开局存在，永不新增）
    Miner,       // 矿工
    Builder,     // 工匠
    Farmer,      // 农民
    Soldier,     // 士兵（预留骨架）
};
```

### 2.3 下行通道契约

#### ① 王国层 → 群体层：`KingdomDirective`（替代原 `KingdomDemand`）

| 字段 | 类型 | 消费群体 | 语义 |
|---|---|---|---|
| `woodPressure` | `int` (0..100) | Worker（伐木工） | 手动催木 + 计划建筑/配装缺木自动压力 |
| `foodPressure` | `int` (0..100) | Worker（猎人/农民） | 替代原 `meatPressure`，由三群体缺粮汇总算出 |
| `ironPressure` | `int` (0..100) | Worker（矿工） | 手动催铁 + 计划住房/配装缺铁自动压力（**新增**） |
| `buildPressure` | `int` (0..100) | Worker（工匠） | 有在建农场或住房工地时拉起 |
| `farmPressure` | `int` (0..100) | Worker（农民） | 有待种/待收农田格时拉起 |
| `defensePressure` | `int` (0..100) | Soldier（预留） | 现阶段恒 0；未来刷怪/防御时由王国拉起 |

离散结构动作枚举 `KingdomActionKind`（每决策周期至多产出 1 条）：
```cpp
enum class KingdomActionKind {
    Hold,              // 维持现状
    PlanFarm,          // 规划 3x3 农场（据点外）
    PlanHouse,         // 规划 1x1 住房（据点内，单格容量 1 -> 4）
    AssignWoodcutter,  // 调配为伐木工（免费）
    AssignMiner,       // 调配为矿工（一次性耗木）
    AssignBuilder,     // 调配为工匠（一次性耗铁）
    AssignFarmer,      // 调配为农民（一次性耗木 + 铁）
    AssignSoldier,     // 调配为士兵（预留骨架）
    DismissToCivilian, // 将闲置过剩非元老工人免费撤回居民群体
};
```
> **非法状态不可表示**：枚举中不包含 `AssignHunter`；开局唯一猎人不可复制。

#### ② 群体层 → 个体层：`GroupOrder`（沿用现有 2 字段）

| 字段 | 类型 | 说明 |
|---|---|---|
| `task` | `GroupTask` | `Standby / Harvest / Hunt / Mine / Build / Farm / Defend`（仅新增 `Defend` 给士兵占位；居民群体恒下发 `Standby`） |
| `weight` | `double` (0..1) | 命令权重 $\beta_{\text{order}}$（`pressure >= threshold` 时为 `pressure/100`，`Standby` 时为 `1.0`） |

### 2.4 上行通道契约

#### ③ 个体层 → 所属群体层：`MemberReport`（替代原 `ResidentStatusReport`，仅据点内上报）

| 字段 | 类型 | 说明 |
|---|---|---|
| `id` | `uint64_t` | 成员 ID（群体内按 ID 覆盖最新据点快照） |
| `group` | `GroupKind` | 所属群体路由键（`Civilian / Worker / Soldier`） |
| `specialty` | `WorkSpecialty` | 仅 Worker 群体按工种计数使用 |
| `satiety` | `int` | 当前饱食度 |
| `maxSatiety` | `int` | 最大饱食度 |
| `condition` | `ResidentCondition` | `Healthy / Weakened / Starving` |
| `homeless` | `bool` | 是否处于超容无家可归状态 |
| `reassignable` | `bool` | 是否非元老且在据点内空手、可被转职或撤回 |

> 个体死亡时，编排层 ⑥ 结算段必须调用 `groups.onMemberDied(id)` 从对应群体上报表中清除该 ID，避免僵尸记录残留在群体统计里。

#### ④ 群体层 → 王国层：`GroupSummary`（严格 O(1) 定长）

三个群体共用同一份 6 字段 `GroupSummary`：

| 字段 | 类型 | 说明 |
|---|---|---|
| `headcount` | `int` | 该群体当前存活总人数（权威计数） |
| `starvingCount` | `int` | 处于 `Starving` 的人数 |
| `homelessCount` | `int` | 处于 `Homeless` 的人数 |
| `dyingCount` | `int` | `Starving || Homeless` 的并集去重人数（避免同一个人被重复扣两次） |
| `foodNeedSatiety` | `int` | 该群体上报饥饿成员的总缺粮饱食度（群体内部汇总为单一整数） |
| `avgSatietyPct` | `int` (0..100) | 该群体平均饱食百分比 |
| `reassignableCount` | `int` | 该群体内据点空手可调配的非元老人数 |

群体专属定长补充：
- `WorkerGroupSummary` = `GroupSummary base` + `std::array<int, 5> roleCounts`（`[Woodcutter, Hunter, Miner, Builder, Farmer]`）+ `std::array<int, 5> reassignableByRole`（各工种可调配/可撤回非元老人数，用于精准判断 `DismissToCivilian` 与跨工种转职可行性）。
- `CivilianGroupSummary` = `GroupSummary base`。
- `SoldierGroupSummary` = `GroupSummary base` + `int readyCount`（健康可战人数，现阶段占位）。

#### 附：内核 → 王国 的世界账本 `WorldEconomyFacts`（替代原臃肿的 `KingdomEconomySnapshot`）

```cpp
struct WorldEconomyFacts {
    // 权威库存
    int wood = 0;
    int meat = 0;
    int iron = 0;
    int wheat = 0;

    // 住房容量与人口增长时钟
    int housingCapacity = 100;    // 当前总床位（100 + 3 * completedHouses）
    int maxPopulationCap = 400;   // Lv1 理论人口上限（100 格 * 4）
    int ticksToNextBirth = 100;   // 距下一次自然增口剩余 tick

    // 建筑工地现状
    int plannedFarms = 0;
    int buildingFarms = 0;
    int completedFarms = 0;
    int plannedHouses = 0;
    int buildingHouses = 0;
    int completedHouses = 0;
    bool hasAvailableFarmSite = false;
    bool hasAvailableHouseSite = false;

    // 三群体定长压缩上行摘要
    CivilianGroupSummary civilians;
    WorkerGroupSummary workers;
    SoldierGroupSummary soldiers;
};
```

> **指纹纪律**：群体层现在持有各群体的据点上报缓存（从原 `Kingdom::lastReports_` 迁入），属于影响后续压力与决策的状态，因此群体层必须提供 `mixInto(Fingerprint&)` 并在 ⑦ 折入全局状态指纹；`Kingdom` 不再持有 `lastReports_`。

---

## 3. 王国层新数学模型（奖励函数、瓶颈打分与 6 路压力）

### 3.1 宏观状态奖励函数 $R \in [0, 1]$（上限 `1.0` = 400 人胜利）

总存活人口与正在掉血人数完全来自三群体摘要：

$$N = \text{civ.headcount} + \text{wrk.headcount} + \text{sld.headcount}$$
$$N_{\text{dying}} = \text{civ.dyingCount} + \text{wrk.dyingCount} + \text{sld.dyingCount}$$

王国状态奖励：

$$R = \operatorname{clamp}_{0, 1}\!\left(\frac{N - N_{\text{dying}}}{N_{\max}}\right), \qquad N_{\max} = 400$$

- **上限严格为 `1.0`**，对应 $N = 400$ 且 $N_{\text{dying}} = 0$（王国胜利）。
- 归一化到 `[0, 1]` 保证未来王国升级（如 Lv2 上限 900）时完全尺度无关。

### 3.2 4 类尺度无关物理瓶颈（全部归一化到 $[0, 1]$）

> **为什么动作不直接与绝对 $R$ 竞争**：开局 $N=4$ 时 $R=0.01$，后期 $N=360$ 时 $R=0.90$。若令 `Hold = R`，开局会疯建、后期会躺平。因此用 **$R$ 衡量全局成绩**，用**尺度无关的边际瓶颈消除度 $U(a)$** 与 **`Hold = 1 - B_max`** 平权博弈。

1. **粮食瓶颈 $B_{\text{food}} \in [0, 1]$**（无边界往返项）：
   - 三群体加权平均饱食率：$\bar{s} \in [0, 1]$；
   - 仓库等效饱食池：$F_{\text{stock}} = \text{meat} \cdot r_{\text{meat}} + \text{wheat} \cdot r_{\text{wheat}}$（$5\cdot\text{meat} + 3\cdot\text{wheat}$）；
   - 当前 $N$ 人维持短期周转窗所需饱食量：$F_{\text{cycle}}(N) = \max(1, N) \cdot c_{\text{cycle}}$（$c_{\text{cycle}}$ 由 `sim_bench` 标定，配置于 `KingdomConfig`）；
   - 公式：
     $$B_{\text{food}} = \operatorname{clamp}_{0,1}\!\left(0.4(1 - \bar{s}) + 0.6\left(1 - \operatorname{clamp}_{0,1}\!\left(\frac{F_{\text{stock}}}{F_{\text{cycle}}(N)}\right)\right) + 0.5\cdot\mathbb{I}(N_{\text{starve}} > 0)\right)$$

2. **住房瓶颈 $B_{\text{house}} \in [0, 1]$**（单格 4 人，理论上限 400）：
   - 含在途住房的规划容量：$C_{\text{proj}} = \min\bigl(N_{\max},\; C_{\text{house}} + 3 \cdot (N_{\text{planned\_houses}} + N_{\text{building\_houses}})\bigr)$；
   - 剩余规划床位：$\text{headroom} = C_{\text{proj}} - N$；
   - 建造提前量 $L_{\text{house}}$（造完一批住房期间预计新增人数，配置于 `KingdomConfig`，由 `sim_bench` 标定）：
     $$B_{\text{house}} = \begin{cases} 0, & C_{\text{proj}} \ge N_{\max} \text{ 且 } N_{\text{homeless}} = 0 \\ 1, & N_{\text{homeless}} > 0 \text{ 或 } \text{headroom} \le 0 \\ \operatorname{clamp}_{0,1}\!\left(1 - \dfrac{\text{headroom}}{L_{\text{house}}}\right), & \text{其他} \end{cases}$$

3. **施工瓶颈 $B_{\text{build}} \in [0, 1]$**：
   - 未完工工地总数 $W_{\text{sites}} = N_{\text{building\_farms}} + N_{\text{building\_houses}}$（或含 `planned` 待开工工地）；
     $$B_{\text{build}} = \begin{cases} 0, & W_{\text{sites}} \le N_{\text{builder}} \\ \operatorname{clamp}_{0,1}\!\left(\dfrac{W_{\text{sites}} - N_{\text{builder}}}{W_{\text{sites}}}\right), & W_{\text{sites}} > N_{\text{builder}} \end{cases}$$

4. **木 / 铁 / 防御瓶颈**：
   $$B_{\text{wood}} = \frac{\text{woodPressure}}{100}, \qquad B_{\text{iron}} = \frac{\text{ironPressure}}{100}, \qquad B_{\text{def}} = \frac{\text{defensePressure}}{100}$$

### 3.3 王国层动作打分函数 $U(a)$（复用 `decision.h` + `KingdomWeights`）

所有权重集中在 `include/config.h` 的 `KingdomWeights` 中（严禁在 `kingdom.cpp` 里硬编码魔法数字）：
- 初始参考权重：`wHouse = 1.0`, `wFood = 1.0`, `wRole = 0.95`, `wCrisis = 0.50`, `wEquipCost = 0.15`, `wDismiss = 0.45`，迟滞余量 `kingdomSwitchMargin = 1.15`。
- 令 $B_{\max} = \max(B_{\text{food}}, B_{\text{house}}, B_{\text{build}}, B_{\text{wood}}, B_{\text{iron}}, B_{\text{def}})$，装备相对库存负担 $c_{\text{equip}} \in [0, 1]$（如 `woodCost / max(1, wood + woodCost)` 与 `ironCost / max(1, iron + ironCost)` 的均值；免费职业为 `0`）。

| 候选动作 | 得分公式 $U(a)$ | 可行性硬门槛（不满足则 `feasible = false`，得 `0`） |
|---|---|---|
| **Hold（基准）** | $1 - B_{\max}$ | 恒可行 |
| **PlanHouse** | $w_{\text{house}} \cdot B_{\text{house}} + w_{\text{crisis}} \cdot B_{\text{house}}^3$ | 据点内有普通空地、$C_{\text{proj}} < 400$、在途未完工住房 < `maxConcurrentHouses` |
| **PlanFarm** | $w_{\text{food}} \cdot B_{\text{food}} + w_{\text{crisis}} \cdot B_{\text{food}}^3$ | 据点外有 3×3 农场地、总农场 < `maxFarmsCap`、在途未完工农场 < 2 |
| **AssignFarmer** | $w_{\text{role}} \cdot \max(B_{\text{food}}, f_{\text{vacant\_farm}}) + w_{\text{crisis}} \cdot B_{\text{food}}^3 - w_{\text{cost}} \cdot c_{\text{equip}}$ | 有可调配人、**木够且铁够**、`农民 < 已完工农场` |
| **AssignBuilder** | $w_{\text{role}} \cdot B_{\text{build}} + w_{\text{crisis}} \cdot \max(B_{\text{food}}, B_{\text{house}})^3 - w_{\text{cost}} \cdot c_{\text{equip}}$ | 有可调配人、**铁够**、`未完工工地 > 工匠` |
| **AssignWoodcutter** | $w_{\text{role}} \cdot B_{\text{wood}}$ | 有可调配人、`woodPressure > 0` |
| **AssignMiner** | $w_{\text{role}} \cdot B_{\text{iron}} - w_{\text{cost}} \cdot c_{\text{equip}}$ | 有可调配人、**木够**、`ironPressure > 0` |
| **AssignSoldier** | $w_{\text{role}} \cdot B_{\text{def}} + w_{\text{crisis}} \cdot B_{\text{def}}^3 - w_{\text{cost}} \cdot c_{\text{equip}}$ | 预留骨架（现阶段 `B_def = 0`，恒不触发） |
| **DismissToCivilian** | $w_{\text{dismiss}} \cdot r_{\text{excess}}$ | 存在处于零压且过剩产线的非元老据点空手工人（例如无工地时的非元老工匠、无农田可绑的非元老农民、零木压/零铁压下的多余采集工） |

> **调配人选来源优先级**（由编排层执行 `Assign*` 时决定）：优先从**居民群体（Civilian）**的据点空手成员里选（按 `id` 升序确定性选取）；居民群体无人可用时，再从当前产线压力为 0 的非元老空手工人中转职（绝不碰 4 名锁职元老）。

### 3.4 6 路 Pressure 与“买不起自动攒料”闭环

所有资源缺口压力沿用统一换算：$P(\text{gap}, B) = \operatorname{clamp}_{0,100}(\lfloor \max(0,\text{gap})\cdot 100 / B \rfloor)$，两路 1:1 相加后夹到 `100`：

1. **`foodPressure`**：
   - $\text{needSatiety} = (\text{civ.foodNeedSatiety} + \text{wrk.foodNeedSatiety} + \text{sld.foodNeedSatiety}) + N \cdot S_{\text{buffer}}$（**彻底移除旧版地图边界往返项**；$S_{\text{buffer}}$ 为极小稳态口粮周转余量，由 `sim_bench` 标定）。
   - 扣掉仓库粮池 $5\cdot\text{meat} + 3\cdot\text{wheat}$ 后向上取整折算肉块缺口，按 $B_{\text{肉}}$ 算 `hungerFoodPressure`，与手动按 `2` 叠加；若任一群有 `starvingCount > 0` 且 `meat == 0 && wheat == 0`，拉满急救 `100`。
2. **`woodPressure`** = `manualWood` + `autoWood`：
   - $\text{autoWoodNeed} = \text{计划农场需木} + \text{计划住房需木} + \text{受阻配装需木（矿工/农民因缺木而 feasible=false 时计入）}$。
3. **`ironPressure`** = `manualIron` + `autoIron`（**新增自动催铁**）：
   - $\text{autoIronNeed} = \text{计划住房需铁} + \text{受阻配装需铁（工匠/农民因缺铁而 feasible=false 时计入）}$。
4. **`buildPressure`**：存在 `UnderConstruction` 农场或住房工地 → `100`，否则 `0`。
5. **`farmPressure`**：存在待播种或待收获农田格 → $\max(\text{foodPressure}, \text{farmPressureFloor})$，否则 `0`。
6. **`defensePressure`**：预留，现阶段恒 `0`。

> **闭环验证**：新人口出生在居民群体，若王国需要农民但缺铁 → `AssignFarmer` 标为 `feasible = false`（不强转伐木工），同时受阻缺铁量汇入 `autoIronNeed` 拉起 `ironPressure` → 矿工挖铁（缺矿工则 `B_iron` 自动驱动配矿工）→ 铁入库后王国正式买单转农民。全程零硬编码！

---

## 4. 关键物理机制详细规格

### 4.1 1×1 住房建筑（`BuildingType::House`）

- **选址**：必须在 `KingdomBase`（10×10 据点矩形）内部、地形为 `Tile::Floor`、尚未被任何建筑（含已规划/在建/已完工住房）占用的格子。
- **状态机**：复用现有通用建筑三态：`Planned`（等待 ⑥-1b 原子扣除 `houseWoodCost + houseIronCost`）→ `UnderConstruction`（工匠独占认领施工 `houseBuildTicks` tick）→ `Completed`。
- **渲染**：在据点内用明确区分空地的 ASCII 字符渲染（如 `H` = 已完工住房、`h` = 在建住房、`+` = 规划住房；严格遵守 `displayWidth()`，不使用歧义宽度 Unicode）。
- **容量计算**：`housingCapacity = base.width * base.height + completedHouseCount * (houseTileCapacity - 1)`，其中 `houseTileCapacity = 4`，故每座完工住房净增 `+3` 容量，Lv1 10×10 最高 `100 + 100 * 3 = 400`。
- **移动与占位碰撞**：
  - 原 `occupiedByOthers`（1 格至多 1 人）升级为容量感知查询（例如传递 `std::vector<Vec2>` 改为或附带 `BuildingField` 只读容量查询，或只把“已达该格人数上限”的格视作被堵死）：
    - 普通格容量 = `1`（已有 1 名其他王国实体即不可踏入）；
    - 已完工住房格容量 = `4`（已有 `< 4` 名其他王国实体时允许重叠踏入/停留，达到 `4` 人后视作满格阻挡）。

### 4.2 确定性无家可归（`Homeless`）判定与扣血

- **判定时机**：每 tick 在 ⑤ 执行前（或 ⑥ 人口变动后、下一 tick 开始前）按确定性顺序更新：
  - 将当前所有存活居民按 `id()` 升序排列（`residents` 本身按出生顺序追加，天然有序，仍建议显式按 `id` 序保障确定性）；
  - 前 `housingCapacity` 名居民 `homeless_ = false`，超出部分 `homeless_ = true`。
- **物理后果**：
  - `homeless_ == true` 的居民：
    1. 据点内**禁止申请/批准进食**（`requestEatFood = false`，且 ⑥-2 双重拦截）；
    2. 即使在据点 `Rest`，也不回血；
    3. 每 tick 固定扣血 `homelessDamagePerTick = 1`（配置在 `ResidentConfig`），直到 `hp <= 0`。
- **状态指纹**：`homeless_` 直接影响进食与扣血，必须折进 `Resident::mixInto()`。

### 4.3 死亡与实体移除（全员平等，含 4 元老）

- **触发条件**：⑤ 执行完成后，任何个体 `hp() <= 0`（无论因 `Starving` 还是 `Homeless`）在 ⑥ 结算段被判定死亡。
- **原子清理流程（⑥ 段，严禁遗漏）**：
  1. 释放该个体在 `TargetClaimTable` 中的所有目标认领；
  2. 若该个体是农民，调用 `buildings.unassignFarmer(id)` 解绑农田；若该个体正在施工工地，释放工地认领；
  3. 调用 `groups.onMemberDied(id)` 从所属群体的上报表中移除该 ID；
  4. 累加死亡观测计数（`totalStarveDeaths` / `totalHomelessDeaths`，仅观测不进指纹）；
  5. 从 `game.residents` 中移除该实体（保持其余成员相对顺序不变，保障确定性）。

### 4.4 职业装备一次性消耗配置（`include/config.h`）

在 `KingdomConfig` 或新增 `ProfessionCostConfig` 中集中定义（初值占位，Step 2 用 `sim_bench` 标定）：
- `woodcutterWoodCost = 0`, `woodcutterIronCost = 0`（永久免费）
- `minerWoodCost = 2`, `minerIronCost = 0`
- `builderWoodCost = 0`, `builderIronCost = 2`
- `farmerWoodCost = 2`, `farmerIronCost = 2`
- `soldierWoodCost = 0`, `soldierIronCost = 3`（预留）
- **4 位开局创世元老**（`roleLocked_ == true`）：开局生成时零消耗，终身不可转职、不可撤回，但**与其他人一样会饿死/无房死**。

---

## 5. 分步实施路线图（严格分两步，每步独立全绿提交）

### Step 1：三层压缩契约 + 三大群体 + 职业装备消耗 + 死亡机制 + 放开 48 人上限

**目标**：先把架构骨架、新人口默认居民、三大群体双向压缩、一次性装备扣费、撤回居民、死亡移除和放开 48 人上限全部立住并跑通回归。此步暂不加入住房建筑与新奖励函数（保持现有农耕逻辑平稳过渡，降低一次性排错面）。

#### Step 1 涉及文件与具体工作
1. **`include/config.h`**：
   - 删除/移除 `maxResidentsCap = 48` 对人口增长的人为拦截，新增 `lv1MaxPopulationCap = 400`；
   - 删除 `minHpFloor = 1` 不死保底（允许 `hp` 降到 `0` 触发死亡）；
   - 新增职业一次性装备成本字段（木/铁）与 `homelessDamagePerTick = 1`；
   - 预留 `KingdomWeights` 结构体。
2. **`include/contract.h` + `src/contract.cpp`**：
   - 新增 `GroupKind`、`WorkSpecialty`、`MemberReport`、`GroupSummary`、`CivilianGroupSummary`、`WorkerGroupSummary`、`SoldierGroupSummary`、`WorldEconomyFacts`、`KingdomDirective`；
   - `GroupTask` 新增 `Defend`；`KingdomActionKind` 新增 `PlanHouse`、`AssignSoldier`、`DismissToCivilian`（Step 1 先让 `PlanHouse` / `AssignSoldier` 在未开启前保持 `feasible = false`）。
3. **`include/group.h` + `src/group.cpp`**：
   - 将 `KingdomGroup` 升级为真正的中间层（如 `GroupLayer` 或扩展 `KingdomGroup`）：
     - 维护三大群体（Civilian / Worker / Soldier）的据点上报缓存（从 `Kingdom::lastReports_` 迁移过来）；
     - 提供 `receiveMemberReport(const MemberReport&)`、`onMemberDied(uint64_t id)`、`summarize()` 输出三份定长 `GroupSummary`、`buildOrder(...)` 下发 2 字段 `GroupOrder`（含 `Defend` 行与居民恒 `Standby`）；
     - 实现 `mixInto(Fingerprint&)` 折入所有群体的上报状态。
4. **`include/resident.h` + `src/resident.cpp`**：
   - `ResidentRole` 新增 `Civilian`（无职业居民：在据点吃粮休息，无野外工作）与 `Soldier`（预留骨架：不参与采集/建造/农耕）；
   - 新增 `GroupKind groupOf(ResidentRole)` 与 `WorkSpecialty specialtyOf(ResidentRole)`；
   - 新增 `homeless_` 状态字段（折进 `mixInto()`）、`setHomeless(bool)`、`isHomeless()`、`isAlive() const { return hp_ > 0; }`；
   - 取消 `minHpFloor` 截断：饥饿扣血可降到 `0`；`homeless_` 每 tick 扣 1 血且禁止进食/回血；
   - `reassignRole()` 支持：`Civilian -> 任意可分配工种`、`工种 <-> 工种`、`非元老工人 -> Civilian`（免费撤回，解绑农田与认领），依然严格禁止改锁职元老与分配 `Hunter`；
   - `makeMemberReport(...)` 替代 `makeStatusReport(...)`。
5. **`include/kingdom.h` + `src/kingdom.cpp`**：
   - 删除 `lastReports_` 与直接接收个体上报的 `receiveReport`；
   - 改为消费三群体 `GroupSummary` + `WorldEconomyFacts`；
   - 新增 `autoIronPressure_`（Step 1 先支持受阻配装缺铁自动催铁，Step 2 叠加计划住房需铁）；
   - 实现 `Assign*` 买不起即 `feasible = false` + 受阻木/铁缺口反推自动压力，以及 `DismissToCivilian`。
6. **`include/simulation.h` + `src/simulation.cpp` + `main.cpp` + `tools/sim_bench.cpp`**：
   - 接入三大群体层：⑥ 结算段完成 **死亡原子清理** → **据点成员向所属群体上报** → **群体汇总定长摘要给王国** → **王国自主经济扣一次性装备费执行转职/撤回**；
   - 新增人口出生直接创建 `ResidentRole::Civilian`（**绝不默认转伐木工**）；
   - 同步渲染层 `src/renderer.cpp`（居民/士兵显示符号、死亡计数、群体摘要展示、全部宽度走 `displayWidth()`）。
7. **Step 1 验收门控**：
   - `.\build.ps1`（零警告）
   - `tools/verify.cpp` 新增专项单测：三大群体压缩 O(1) 摘要、新增人口默认 Civilian、一次性装备扣费与买不起自动催木/铁、允许免费撤回 Civilian、全员（含元老）`hp <= 0` 真正死亡并释放 claim/farm/群体缓存、确定性回放逐位一致；
   - `cmake --build build --target verify --parallel` & `.\build\bin\verify.exe` 全绿（0 FAIL）；
   - `cmake --build build --target sim_bench --parallel` 零警告编过；
   - `.\tools\smoke_test.ps1` 全绿（0 FAIL）。
   - 用 `tubigbe` 账号提交 Step 1。

---

### Step 2：1×1 住房（4 人/格）+ 无家可归 + 基因式新奖励与动作打分 + 400 人胜利 + `sim_bench` 标定

**目标**：在 Step 1 干净的三层底座上，上线住房建筑、无家可归扣血、新奖励函数 $R \in [0, 1]$、4 瓶颈动作打分、400 人胜利结束，并用 `sim_bench` 标定全部关键成本/工期/提前量参数。

#### Step 2 涉及文件与具体工作
1. **`include/building.h` + `src/building.cpp`**：
   - `BuildingType` 新增 `House`（1×1 格，仅允许建在 `KingdomBase` 内部普通 `Floor` 空地）；
   - `BuildingConfig` 新增 `houseWoodCost`、`houseIronCost`、`houseBuildTicks`、`houseTileCapacity = 4`、`maxConcurrentHouses`；
   - 提供 `findHouseSite(const GameMap&, const KingdomBase&)`、`totalHousingCapacity(const KingdomBase&)`、`tileCapacityAt(const Vec2&, const KingdomBase&)`、`plannedHouseWoodNeeded()`、`plannedHouseIronNeeded()`；
   - ⑥-1b 开工逻辑支持同时原子校验并扣除 `woodCost + ironCost`。
2. **`include/resident.h` + `src/resident.cpp`**：
   - 移动与寻路碰撞升级为**容量感知**：普通格 1 人上限，已完工住房格 4 人上限，避免 400 人时据点内卡死堵路；
   - 工匠（`Builder`）天然复用通用 `UnderConstruction` 工地认领逻辑，同时支持建农场与建住房。
3. **`include/kingdom.h` + `src/kingdom.cpp`**：
   - **彻底删除** `computeBoundaryMetrics`、`BoundaryReachMetrics` 及一切边界往返储粮计算；
   - 上线第 3 节完整新数学模型：
     - $R = \operatorname{clamp}_{0,1}((N - N_{\text{dying}}) / 400)$；
     - 4 瓶颈 $B_{\text{food}}, B_{\text{house}}, B_{\text{build}}, B_{\text{wood}}/B_{\text{iron}}/B_{\text{def}}$；
     - 平权打分 $U(a)$ 与 `Hold = 1 - B_max`（读取 `KingdomWeights`）；
     - `PlanHouse` 规划动作 + `autoWoodNeed` / `autoIronNeed` 完整叠加建筑与配装需求。
4. **`include/simulation.h` + `src/simulation.cpp` + `main.cpp` + `src/renderer.cpp`**：
   - 接入每 tick 确定性床位分配（`id` 升序前 `housingCapacity` 人有房，其余 `homeless_ = true`）；
   - 接入 **400 存活人口胜利判定**：触发 `game.victory = true`，优雅结束主循环并输出完整胜利战报（耗时 tick、完工住房/农场数、累计死亡数、最终指纹）；
   - HUD / 摘要面板显示：`R = 0.xxx (N/400)`、三群体人数与健康摘要、住房容量 `N / housingCapacity`、`H/h/+` 住房渲染、铁矿自动压力。
5. **`tools/sim_bench.cpp` 参数标定**：
   - 更新并新增无头长程基准场景（5 颗种子 `7, 13, 42, 101, 2026`，跑至达成 400 人胜利或超时上限），标定：
     - 住房木/铁成本与工期（`houseWoodCost`, `houseIronCost`, `houseBuildTicks`）；
     - 矿工/工匠/农民一次性装备成本；
     - 短期粮食周转系数 $c_{\text{cycle}}$、口粮缓冲 $S_{\text{buffer}}$ 与住房提前量 $L_{\text{house}}$。
   - 验收目标：王国能在零手动干预（`--auto-economy`）下自主经历“初期猎人撑场 → 建农配农 → 采木挖铁 → 接近 100 人前自主造 1×1 住房 → 最终稳步冲顶 400 人胜利”，且无死锁、同种子两次运行指纹逐位一致。
6. **Step 2 验收门控**：
   - `.\build.ps1`（零警告）
   - `tools/verify.cpp` 新增专项单测：1×1 住房 4 人叠站碰撞、超容后生优先无家可归且禁食每 tick 扣 1 血、住房完工解除无家可归、新奖励 $R \in [0, 1]$ 与 $B_{\text{house}}$ 边界行为、400 人胜利结束、确定性回放；
   - `cmake --build build --target verify --parallel` & `.\build\bin\verify.exe` 全绿（0 FAIL）；
   - `cmake --build build --target sim_bench --parallel` 实跑标定通过；
   - `.\tools\smoke_test.ps1` 全绿（0 FAIL）；
   - 用 `tubigbe` 账号提交并推送 `origin master`。

---

## 6. 严守红线与高频踩坑提示

1. **依赖单向**：`Kingdom` 绝不 `#include "resident.h"` / `"building.h"`；`Group` 绝不 `#include "resident.h"`；`map.cpp` 绝不出现 `resident.`。
2. **唯一随机源**：全部随机走 `Game::rng`（`tk::Rng`），禁用 `std::uniform_int_distribution` / `std::shuffle`；逻辑不读现实时间。
3. **指纹完整性**：所有影响后续行为的新状态（`Resident::homeless_`、群体上报缓存、`Kingdom::autoIronPressure_`、`BuildingField` 住房实例等）必须全部折进 `mixInto()`。
4. **死亡清理必须原子化**：实体死亡移除时，必须同步清 `claims`、`buildings` 绑定、以及 `groups` 上报缓存，否则会产生悬挂 ID 导致卡死或僵尸饥饿压力。
5. **终端 UI 排版**：宽度一律用 `tk::terminal::displayWidth()`；对齐区禁止使用 `→ ← · β ×` 等歧义宽度 Unicode；`.ps1` 文件必须保留 UTF-8 BOM；源文件只用文件工具修改，禁止 shell 管道覆写。
6. **工程日志规程**：禁止编辑或删除 `.dsh/logs/` 下的任何已有条目。
