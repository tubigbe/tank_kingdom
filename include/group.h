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

#include <cstddef>
#include <cstdint>
#include <map>

#include "config.h"
#include "contract.h"

namespace tk {

class Fingerprint;

class KingdomGroup {
public:
    void reset();

    // 个体层 -> 所属群体层：仅据点内上报。若成员转群（如 Civilian <-> Worker），
    // 自动从旧群体上报表中移除该 id，避免跨群重复计数。
    void receiveMemberReport(const MemberReport& report);

    // ⑥ 死亡原子清理：从对应群体上报表中彻底移除已死成员 id，杜绝僵尸记录。
    void onMemberDied(std::uint64_t id);

    // 群体层 -> 王国层：严格 O(1) 定长压缩摘要（零个体明细泄露给王国层）。
    [[nodiscard]] ThreeGroupSummaries summarize(const KingdomConfig& kcfg,
                                                const ResidentConfig& rcfg) const;

    // 群体层 -> 个体层：把 KingdomDirective 翻译为 2 字段 GroupOrder。
    // Standby（居民群体）恒返回 {Standby, 1.0}；其余按各自压力与阈值生成。
    [[nodiscard]] GroupOrder buildOrder(const KingdomDirective& directive, const GroupConfig& cfg,
                                        GroupTask duty) const;

    // 只读观测/自检接口（按 id 查找任一群体的最近一次据点上报）。
    [[nodiscard]] const MemberReport* lastReportOf(std::uint64_t id) const;
    [[nodiscard]] std::size_t reportCount() const;

    // 三大群体全部据点上报缓存确定性折进指纹（std::map 按 id 升序）。
    void mixInto(Fingerprint& fp) const;

private:
    std::map<std::uint64_t, MemberReport> civilianReports_;
    std::map<std::uint64_t, MemberReport> workerReports_;
    std::map<std::uint64_t, MemberReport> soldierReports_;
};

using GroupLayer = KingdomGroup;

}  // namespace tk
