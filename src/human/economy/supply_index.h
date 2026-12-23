#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "human/building/building_world.h"
#include "local_resource_pool.h"

namespace human::economy {

// 设施找到供货源（另一个储物设施或自然资源池）后建立的临时供货绑定边（期间 0 搜索，直至源空或边断）
struct SupplyBinding {
    bool bound_to_resource_pool = false;
    building::FacilityId source_facility_id = 0;
    ResourcePoolId source_pool_id = 0;
    double walk_distance_m = 0.0;
    std::vector<building::PortalId> portal_path;
    bool valid = false;
};

// 防缺料搜索风暴索引器（32 m 稀疏物资摘要 + 临时供货绑定边 + 贴条订阅 0 轮询休眠）：
// 严格遵循设计文档 3.1 与 3.2.2（锁门折叠态微秒级原地代数重绑，绝不触发 3D 展开）。
class SupplyIndex {
public:
    static constexpr double DEFAULT_MAX_CARRY_WALK_M = 72.0; // 人力搬运几十米物理上限

private:
    // (32 m 区块, 物资名) -> 该块内全部设施+自然资源池的可用总量摘要
    std::map<std::pair<building::Chunk2, std::string>, double> chunk_item_totals_;

    // (消费设施号, 所需物资名) -> 当前生效的供货绑定边
    std::map<std::pair<building::FacilityId, std::string>, SupplyBinding> input_bindings_;

    // 产出溢流搬运绑定：生产设施号 -> 就近储物箱/粮仓绑定边
    std::map<building::FacilityId, SupplyBinding> output_sink_bindings_;

    // 缺料贴条休眠名单：(32 m 区块, 物资名) -> 等待该物资入账唤醒的休眠设施集合（0 轮询！）
    std::map<std::pair<building::Chunk2, std::string>, std::set<building::FacilityId>> item_wait_tags_;

    // 硬锁门唤醒贴条：门户号 -> 因该门 HardLocked 断供而休眠的设施集合（解锁瞬间 O(1) 唤醒！）
    std::map<building::PortalId, std::set<building::FacilityId>> portal_unlock_tags_;

public:
    void clear();

    // 全量或局部刷新 32 m 区块物资计数摘要
    void rebuild_summaries(const building::BuildingWorld &p_buildings,
            const std::map<ResourcePoolId, LocalResourcePool> &p_pools);

    double chunk_stock_of(building::Chunk2 p_chunk, const std::string &p_item) const noexcept;

    // 通知某 32 m 区块有新物资入账，返回所有在此贴条订阅该物资的休眠设施并移除其旧贴条
    std::vector<building::FacilityId> notify_stock_added(building::Chunk2 p_chunk, const std::string &p_item, double p_added);

    // 通知某道门户门锁状态变化：
    // - 若变为 HardLocked：仅对穿过该门的绑定边返回需原地代数重绑的消费设施列表（0 3D 展开！）；
    // - 若解除锁死：返回所有贴在该门上等待解锁唤醒的休眠设施列表。
    std::vector<building::FacilityId> notify_portal_lock_changed(
            building::PortalId p_portal, bool p_now_blocked_for_public);

    // 为消费设施的某项输入解析或复用供货绑定边：
    // 优先在同 Room / 同 Suite 内取料，不足再查 32 m 摘要并沿 PortalGraph 真实步程找源；
    // 若步程圈内均无货，自动在周边 32 m 区块（或阻挡的硬锁门上）贴条订阅并返回 valid=false。
    SupplyBinding resolve_input_binding(
            building::FacilityId p_consumer_id,
            const std::string &p_item,
            double p_needed_amount,
            const building::BuildingWorld &p_buildings,
            const std::map<ResourcePoolId, LocalResourcePool> &p_pools,
            double p_max_carry_walk_m = DEFAULT_MAX_CARRY_WALK_M,
            double p_hour_of_day = 12.0);

    // 为产出设施寻找同屋/同套间或步程内的空闲储物箱/粮仓以倾倒成品
    SupplyBinding resolve_output_sink(
            building::FacilityId p_producer_id,
            const std::string &p_item,
            double p_amount,
            const building::BuildingWorld &p_buildings,
            double p_max_carry_walk_m = DEFAULT_MAX_CARRY_WALK_M,
            double p_hour_of_day = 12.0);

    void invalidate_facility(building::FacilityId p_id);

    size_t active_binding_count() const noexcept { return input_bindings_.size(); }
    size_t sleeping_subscription_count() const noexcept;
};

} // namespace human::economy
