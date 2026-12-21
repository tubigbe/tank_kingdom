// ============================================================================
// group.h —— 三大群体中间层（v5 双向压缩：Civilian / Worker / Soldier）
// ----------------------------------------------------------------------------
// 双向职责：
//   * 下行：把 KingdomDirective（6 路压力）按任务翻译成 2 字段 GroupOrder（居民恒 Standby）；
//   * 上行：接收据点内个体的 MemberReport（按 group 路由、按 id 覆盖），在死亡时清除，
//           聚合压缩为严格 O(1) 定长 ThreeGroupSummaries（Civilian/Worker/Soldier）上交王国。
//
// 依赖铁律：只依赖 config.h / contract.h / fingerprint.h，绝不 include resident.h / kingdom.h。
// 指纹纪律：三份据点上报缓存影响后续粮食压力与王国决策，全部由 mixInto() 折入全局指纹。
// ============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include "config.h"
#include "contract.h"

namespace tk {

class Fingerprint;
class GameMap;
struct KingdomBase;

// v6 Round 5：近期死亡事件记录（只保留 tick/群体/死因三个标量，供窗口裁剪、O(1) 死因计数与指纹）。
// 不持有任何个体明细（residentId 只在 onMemberDied 当次用于清理上报表，不落库）。
struct DeathRecord {
    std::uint64_t tick = 0;
    GroupKind group = GroupKind::Civilian;
    DeathCause cause = DeathCause::Starve;
};

// v6 Round 6：士兵群体层可见的工人受伤/战斗阵亡区域权重事件（只保留 tick/zoneId/weight）。
// 王国层绝不接收本记录：WorldEconomyFacts / GroupSummary 均为无坐标、无区域的 O(1) 标量摘要。
struct WorkerHazardEvent {
    std::uint64_t tick = 0;
    int zoneId = 0;
    int weight = 0;
};

// 轻量只读造物外廓视图（仅本层生成巡逻航点用；不反向 include building.h）。
//   workBuilding：Farm / TreeFarm（外部工作造物，Patrol 绕其外围）；
//   solid       ：status != Planned（已落地实体；规划蓝图不阻挡/不作为航点）。
struct SoldierBuildingView {
    std::uint64_t id = 0;
    Vec2 origin{};
    int width = 0;
    int height = 0;
    bool workBuilding = false;
    bool solid = false;
};

class KingdomGroup {
public:
    void reset();

    // ---- v6 Round 6：地图区域划分 / 工人危险区域权重（仅群体层可见）----
    // 开局在地图确定后调用：记录地图宽高、区域配置并清零 25 区权重与危险事件列表。
    void configureHazards(int mapW, int mapH, const GroupConfig& cfg);
    // 当前世界 tick（群体层给上报的受击事件打时间戳；每 tick 上报前由编排层同步）。
    void setWorldTick(std::uint64_t tick) { currentTick_ = tick; }
    // 确定性区域映射：zoneX=clamp(x*cols/mapW,0,cols-1)，zoneY 同理；zoneId=zoneY*cols+zoneX。
    [[nodiscard]] static int zoneIdFor(const Vec2& pos, int mapW, int mapH,
                                       const GroupConfig& cfg);
    // 登记一条区域危险权重事件；非法 zoneId 或 weight<=0 直接忽略。
    void recordWorkerHazard(std::uint64_t tick, int zoneId, int weight);
    [[nodiscard]] int zoneHazardWeight(int zoneId) const;
    // 当前总权重最高且 >0 的区域；平局取 zoneId 最小者；全 0 返回 -1。
    [[nodiscard]] int highestHazardZone() const;
    [[nodiscard]] const std::vector<WorkerHazardEvent>& workerHazardEvents() const {
        return workerHazardEvents_;
    }
    [[nodiscard]] std::uint64_t dispatchSeq() const { return dispatchSeq_; }

    // 个体层 -> 所属群体层：仅据点内上报。若成员转群（如 Civilian <-> Worker），
    // 自动从旧群体上报表中移除该 id，避免跨群重复计数。
    void receiveMemberReport(const MemberReport& report);
    // v6 Round 6：士兵群体层实时可见每名士兵（含野外）的 SoldierState 等状态，用于
    // SoldierGroupSummary 的 O(1) 计数；仅替换 soldierReports_ 中该 id，不触碰王国层。
    void updateSoldierStatus(const MemberReport& report);

    // ⑥ 死亡原子清理：从对应群体上报表中彻底移除已死成员 id，杜绝僵尸记录。
    void onMemberDied(std::uint64_t id);

    // v6 Round 5：带死因的原子清理 —— 移除上报表 + 追加一条确定性近期死亡记录并累加 O(1) 计数。
    // 死因由内核按真实死亡路径给出（战斗击杀 / 无家可归扣死 / 饥饿扣死）。
    void onMemberDied(std::uint64_t id, std::uint64_t tick, GroupKind group, DeathCause cause);

    // v6 Round 5：按窗口裁剪过期死亡记录（currentTick > rec.tick 且 currentTick - rec.tick > windowTicks）。
    // 保持剩余记录原插入顺序，并同步扣减 O(1) 计数；开局与 ⑥-3 每次上报前调用。
    void pruneCasualties(std::uint64_t currentTick, int windowTicks);

    // 群体层 -> 王国层：严格 O(1) 定长压缩摘要（零个体明细泄露给王国层）。
    [[nodiscard]] ThreeGroupSummaries summarize(const KingdomConfig& kcfg,
                                                const ResidentConfig& rcfg) const;

    // 群体层 -> 个体层：把 KingdomDirective 翻译为 2 字段 GroupOrder。
    // Standby（居民群体）恒返回 {Standby, 1.0}；其余按各自压力与阈值生成。
    [[nodiscard]] GroupOrder buildOrder(const KingdomDirective& directive, const GroupConfig& cfg,
                                        GroupTask duty) const;

    // v6 Round 6：士兵群体层确定性任务分派（Patrol 造物/据点外围闭环 vs AreaAlert 最高权重区）。
    // 读取区域权重事件、当前士兵任务分布与 dispatchSeq_；返回最新 SoldierAssignment 并登记本兵任务类型。
    // 仅士兵在据点内刚转化或补粮结算完成时由内核/编排层调用（野外沿用旧任务，无心灵感应）。
    [[nodiscard]] SoldierAssignment buildSoldierAssignment(
        std::uint64_t soldierId, const GameMap& map, const KingdomBase& base,
        const std::vector<SoldierBuildingView>& buildingBounds, const GroupConfig& gcfg,
        const ResidentConfig& rcfg);

    // 只读观测/自检接口（按 id 查找任一群体的最近一次据点上报）。
    [[nodiscard]] const MemberReport* lastReportOf(std::uint64_t id) const;
    [[nodiscard]] std::size_t reportCount() const;
    [[nodiscard]] const std::vector<DeathRecord>& deathRecords() const { return deathRecords_; }

    // 三大群体全部据点上报缓存确定性折进指纹（std::map 按 id 升序）。
    // v6 Round 5：近期死亡事件列表（长度 + 每条 tick/group/cause）同样折进指纹。
    // v6 Round 6：工人危险区域事件/区域权重、士兵任务分布、dispatchSeq_ 与 O(1) 士兵计数一并折入。
    void mixInto(Fingerprint& fp) const;

private:
    // v6 Round 6：全字段指纹扰动探针（tools/verify.cpp）直接扰动私有行为状态。
    friend struct KingdomGroupFingerprintProbe;

    [[nodiscard]] int zoneCount() const;
    void ensureZoneStorage(const GroupConfig& cfg);
    void applySoldierCounters(const MemberReport& report, int delta);
    void storeSoldierReport(const MemberReport& report);

    std::map<std::uint64_t, MemberReport> civilianReports_;
    std::map<std::uint64_t, MemberReport> workerReports_;
    std::map<std::uint64_t, MemberReport> soldierReports_;
    // 确定性死亡事件窗口（按发生顺序追加；reset 清空）。
    std::vector<DeathRecord> deathRecords_;
    // O(1) 计数表：[GroupKind 0..2][DeathCause 0..2]；随 onMemberDied 递增、pruneCasualties 递减。
    std::array<std::array<int, 3>, 3> deathCounts_{};

    // ---- v6 Round 6：士兵群体层行为状态（全部进指纹）----
    int mapWidth_ = 0;
    int mapHeight_ = 0;
    GroupConfig hazardPolicy_{};
    std::uint64_t currentTick_ = 0;
    std::vector<WorkerHazardEvent> workerHazardEvents_;
    std::vector<int> zoneHazardWeights_{25, 0};  // 每区当前有效权重（默认 5x5；随事件登记/裁剪增减）
    std::uint64_t dispatchSeq_ = 0;       // 确定性派发序号（多兵交替覆盖巡逻/区域警戒）
    std::map<std::uint64_t, SoldierMissionKind> soldierMissions_;  // 每名士兵当前任务类型
    int soldierReadyCount_ = 0;           // O(1)：Healthy && !homeless 的士兵数
    int soldierCombatCount_ = 0;          // O(1)：SoldierState::Combat 的士兵数
    int soldierResupplyCount_ = 0;        // O(1)：SoldierState::Resupply 的士兵数
};

using GroupLayer = KingdomGroup;

}  // namespace tk
