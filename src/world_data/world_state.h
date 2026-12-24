#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "world_data/crypto_json.h"
#include "world_data/module_persistence.h"

namespace zhouzhu::world_data {

constexpr WorldTimeUs kUsPerSecond = 1'000'000LL;
constexpr WorldTimeUs kUsPerDay = 86'400LL * kUsPerSecond;

struct IslandKey {
    int32_t group_node = 0;
    int32_t island_id = 0;

    bool operator<(const IslandKey &o) const noexcept {
        return group_node != o.group_node ? (group_node < o.group_node) : (island_id < o.island_id);
    }
    bool operator==(const IslandKey &o) const noexcept {
        return group_node == o.group_node && island_id == o.island_id;
    }

    std::string label() const {
        return std::to_string(group_node) + ":" + std::to_string(island_id);
    }
    JsonValue to_json() const;
    static bool from_json(const JsonValue &p_j, IslandKey &r_out, std::string &r_error);
};

// 精确空间地址：序列化同时保存 IEEE 754 位模式，确保 0 ULP 往返。
struct SpatialAddress {
    int32_t group_node = 0;
    int32_t island_id = 0;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    JsonValue to_json() const;
    static bool from_json(const JsonValue &p_j, SpatialAddress &r_out, std::string &r_error);
};

// 区域逻辑存在、细节生成与表现加载分离。
struct RegionClockState {
    IslandKey key;
    bool natural_detail_generated = false;
    bool scene_loaded = false; // 纯表现标记，不参与逻辑等价摘要
    WorldTimeUs settled_at_us = 0;
    WorldTimeUs valid_until_us = 0;
    WorldTimeUs next_event_due_us = -1;

    JsonValue to_json(bool p_include_presentation = true) const;
    static bool from_json(const JsonValue &p_j, RegionClockState &r_out, std::string &r_error);
};

// 实体稳定身份：与位置/持有者解耦；天然对象用墓碑记录防止重建复生。
struct EntityRecord {
    uint64_t entity_id = 0;
    std::string kind;
    bool is_natural = false;
    std::string natural_key;
    bool tombstoned = false;
    SpatialAddress location;
    uint64_t holder_entity_id = 0;
    std::map<std::string, int64_t> stocks;
    std::string payload;

    JsonValue to_json() const;
    static bool from_json(const JsonValue &p_j, EntityRecord &r_out, std::string &r_error);
};

// 权威跨岛在途货物（只有一份权威记录，到达时刻确定性结算）。
struct TransitShipment {
    uint64_t transit_id = 0;
    IslandKey origin;
    IslandKey dest;
    std::string item_id;
    int64_t amount = 0;
    WorldTimeUs depart_us = 0;
    WorldTimeUs arrive_us = 0;
    uint64_t seq = 0;

    JsonValue to_json() const;
    static bool from_json(const JsonValue &p_j, TransitShipment &r_out, std::string &r_error);
};

// 跨岛自动转运规则：hub 收到某物品且库存超过 keep_amount 时，当刻把超出部分转发往 next_dest。
struct ForwardingRule {
    std::string rule_id;
    IslandKey hub;
    IslandKey next_dest;
    std::string item_id;
    int64_t keep_amount = 0;
    WorldTimeUs leg_duration_us = 0;

    JsonValue to_json() const;
    static bool from_json(const JsonValue &p_j, ForwardingRule &r_out, std::string &r_error);
};

struct WorldEventRecord {
    uint64_t event_id = 0;
    uint64_t seq = 0;
    std::string kind;
    WorldTimeUs occurred_us = 0;
    WorldTimeUs deliver_us = 0;
    IslandKey source;
    IslandKey target;
    std::string item_id;
    int64_t amount = 0;
    std::string detail;

    JsonValue to_json() const;
    static bool from_json(const JsonValue &p_j, WorldEventRecord &r_out, std::string &r_error);
};

struct WorldSnapshotState {
    WorldTimeUs world_time_us = 0;
    uint64_t next_entity_id = 1;
    uint64_t next_event_id = 1;
    uint64_t next_event_seq = 1;
    uint64_t next_transit_id = 1;

    std::map<IslandKey, RegionClockState> regions;
    std::map<uint64_t, EntityRecord> entities;
    std::map<std::string, uint64_t> natural_key_index;
    std::map<IslandKey, std::map<std::string, int64_t>> island_stocks;
    std::map<uint64_t, TransitShipment> transits;
    std::map<std::string, ForwardingRule> forwarding_rules;
    std::vector<WorldEventRecord> event_log;
    // 逻辑分区名 -> 内容寻址 blob SHA-256（未修改分区自动复用旧 blob）
    std::map<std::string, std::string> partition_blobs;
    // 全系统通用模块存档记录（record_key -> 元数据；载荷为原生二进制 blob，绝不经 JSON 转义）
    std::map<std::string, ModuleRecordMeta> module_records;

    int64_t get_stock(const IslandKey &p_island, const std::string &p_item) const noexcept;
    int64_t total_in_transit(const std::string &p_item) const noexcept;

    JsonValue to_json(bool p_include_presentation = true) const;
    static bool from_json(const JsonValue &p_j, WorldSnapshotState &r_out, std::string &r_error);

    // logical_canonical_digest 会剥离 scene_loaded/natural_detail_generated，仅对比世界真实演化事实。
    std::string logical_canonical_digest() const;
    std::string full_digest() const;
};

} // namespace zhouzhu::world_data
