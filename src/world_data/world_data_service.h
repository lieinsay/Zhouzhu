#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "world_data/storage_backend.h"
#include "world_data/world_identity.h"
#include "world_data/world_state.h"

namespace zhouzhu::world_data {

struct CommitSummary {
    uint64_t revision = 0;
    uint64_t parent_revision = 0;
    WorldTimeUs world_time_us = 0;
    std::string state_blob_sha256;
    std::string logical_digest;
    std::string commit_note;
    size_t entity_count = 0;
    size_t transit_count = 0;
    size_t event_count = 0;
    size_t partition_count = 0;
    size_t module_record_count = 0;

    JsonValue to_json() const;
};

struct OpenRecoveryReport {
    bool rolled_back = false;
    uint64_t recovered_revision = 0;
    std::vector<std::string> corrupted_files;
    std::vector<std::string> quarantined_files;
    std::string message;

    JsonValue to_json() const;
};

struct AdvanceStats {
    WorldTimeUs from_us = 0;
    WorldTimeUs to_us = 0;
    uint64_t arrivals_processed = 0;
    uint64_t forwards_emitted = 0;
    uint64_t new_revision = 0;

    JsonValue to_json() const;
};

// 一次跨模块原子事务：在副本上应用并验证全部不变量，写完新块并回读校验后才切换 CURRENT。
struct WorldTransaction {
    std::string note;
    bool advance_time = false;
    WorldTimeUs new_world_time_us = 0;

    // 逻辑分区载荷写入/删除（未列出的分区自动复用上一提交的 blob SHA-256）
    std::map<std::string, std::string> put_partitions;
    std::vector<std::string> delete_partitions;

    // 通用模块原生二进制存档记录写入/删除（未提及的记录自动沿用上一提交的 blob SHA-256）
    std::vector<ModuleRecordWrite> put_module_records;
    std::vector<std::string> delete_module_records;

    // 实体变更
    std::vector<EntityRecord> create_entities; // entity_id 为 0 时由世界分配持久编号
    struct MoveEntityOp {
        uint64_t entity_id = 0;
        SpatialAddress new_location;
        uint64_t new_holder_entity_id = 0;
        bool update_holder = false;
    };
    std::vector<MoveEntityOp> move_entities;
    struct EntityStockDelta {
        uint64_t entity_id = 0;
        std::string item_id;
        int64_t delta = 0;
    };
    std::vector<EntityStockDelta> entity_stock_deltas;
    std::vector<uint64_t> tombstone_entities;

    // 岛屿库存变更（支持绝对设置或原子增减，禁止负库存）
    struct IslandStockDelta {
        IslandKey island;
        std::string item_id;
        int64_t delta = 0;
    };
    std::vector<IslandStockDelta> island_stock_deltas;

    // 区域状态（细节生成/表现加载标记）
    std::vector<RegionClockState> upsert_regions;

    // 跨岛自动转发规则登记
    std::vector<ForwardingRule> add_forwarding_rules;

    // 跨岛发运：同一事务内原子扣除出发岛库存并登记唯一权威在途记录
    struct ShipCargoOp {
        IslandKey origin;
        IslandKey dest;
        std::string item_id;
        int64_t amount = 0;
        WorldTimeUs leg_duration_us = 0;
    };
    std::vector<ShipCargoOp> ship_cargos;

    // 可选事件备注
    std::vector<WorldEventRecord> extra_events;
};

struct EquivalenceCheckpoint {
    std::string label;
    WorldTimeUs time_us = 0;
    int64_t stock_a = 0;
    int64_t stock_b = 0;
    int64_t stock_c = 0;
    int64_t in_transit = 0;
    std::string digest_continuous;
    std::string digest_folded;
    std::string digest_restarted;
    bool match = false;

    JsonValue to_json() const;
};

struct CrossIslandEquivalenceReport {
    bool consistent = false;
    std::string first_divergence;
    std::vector<EquivalenceCheckpoint> checkpoints;
    std::string summary;

    JsonValue to_json() const;
};

struct FaultCaseResult {
    std::string fault_name;
    bool commit_rejected = false;
    bool memory_preserved = false;
    bool recovery_ok = false;
    bool rolled_back_to_prev = false;
    bool recovered_to_new_complete = false;
    bool digest_exact_match = false;
    bool quarantine_recorded = false;
    bool readonly_reopen_untouched = false;
    bool passed = false;
    std::string note;

    JsonValue to_json() const;
};

struct FaultInjectionSuiteReport {
    bool all_passed = false;
    int passed_count = 0;
    int total_count = 0;
    std::vector<FaultCaseResult> cases;

    JsonValue to_json() const;
};

// 世界数据管理独立核心服务（纯 C++17，零 Godot / WorldKernel / 液态水 / 生成器依赖）。
class WorldDataService {
    std::filesystem::path dir_;
    std::unique_ptr<IStorageBackend> storage_;
    FaultInjector *injector_ = nullptr;
    WorldManifest manifest_;
    uint64_t current_revision_ = 0;
    WorldSnapshotState state_;
    std::unique_ptr<RebuildableCache> cache_;

    static std::string commit_rel_path(uint64_t p_rev);
    static std::string blob_rel_path(const std::string &p_sha256);

    bool persist_commit_internal(const WorldSnapshotState &p_next_state,
            const std::map<std::string, std::string> &p_new_partition_payloads,
            const std::string &p_note,
            uint64_t &r_new_revision,
            std::string &r_error);
    bool load_commit_and_verify(uint64_t p_rev, const std::string &p_expected_sha256,
            WorldSnapshotState &r_state, CommitSummary &r_summary, std::string &r_error) const;
    bool try_read_commit_manifest(const std::string &p_rel, JsonValue &r_commit_json,
            std::string &r_sha256, std::string &r_error) const;

public:
    WorldDataService(std::filesystem::path p_dir,
            std::unique_ptr<IStorageBackend> p_storage,
            FaultInjector *p_injector,
            WorldManifest p_manifest,
            uint64_t p_rev,
            WorldSnapshotState p_state,
            uint64_t p_cache_budget_bytes);

    static bool create_world(const std::filesystem::path &p_dir,
            const WorldManifest &p_manifest,
            std::unique_ptr<WorldDataService> &r_service,
            std::string &r_error,
            FaultInjector *p_injector = nullptr,
            uint64_t p_cache_budget_bytes = 64ull * 1024ull * 1024ull);

    // 打开世界绝不清空或消费原存档；若发现损坏提交或损坏块，自动隔离现场并回退到最近完整提交。
    static bool open_world(const std::filesystem::path &p_dir,
            std::unique_ptr<WorldDataService> &r_service,
            OpenRecoveryReport &r_recovery,
            std::string &r_error,
            FaultInjector *p_injector = nullptr,
            uint64_t p_cache_budget_bytes = 64ull * 1024ull * 1024ull);

    const std::filesystem::path &dir() const noexcept { return dir_; }
    const WorldManifest &manifest() const noexcept { return manifest_; }
    uint64_t current_revision() const noexcept { return current_revision_; }
    const WorldSnapshotState &state() const noexcept { return state_; }
    RebuildableCache &cache() noexcept { return *cache_; }
    const RebuildableCache &cache() const noexcept { return *cache_; }
    void set_fault_injector(FaultInjector *p_injector) noexcept;

    bool commit_transaction(const WorldTransaction &p_tx, uint64_t &r_new_revision, std::string &r_error);
    bool advance_time_to(WorldTimeUs p_target_us, AdvanceStats &r_stats, std::string &r_error, bool p_commit = true);
    bool read_partition_bytes(const std::string &p_key, std::string &r_bytes, std::string &r_error) const;
    bool read_module_record(const std::string &p_module_id, const SaveScope &p_scope,
            ModuleRecordView &r_view, std::string &r_error) const;
    std::vector<ModuleRecordMeta> list_module_records(const std::string &p_module_id_filter = "") const;
    bool list_commits(std::vector<CommitSummary> &r_commits, std::string &r_error) const;
    bool verify_natural_source(const NaturalBaselineSpec &p_candidate, std::string &r_error) const;

    // 从指定历史完整提交派生独立实验实例（原世界保持只读且不被修改）。
    bool fork_experiment(const std::filesystem::path &p_dest_dir,
            uint64_t p_from_revision,
            const std::string &p_display_name,
            std::unique_ptr<WorldDataService> &r_forked,
            std::string &r_error) const;

    JsonValue inspect_json(bool p_include_history = true) const;
};

// 内置验收：第三年甲岛发 10 份货给乙岛（留 6 份、转 4 份给丙岛），第十年首访乙岛，三路径等价对拍。
bool run_cross_island_equivalence_check(const std::filesystem::path &p_work_dir,
        CrossIslandEquivalenceReport &r_report, std::string &r_error);

// 内置验收：6 类持久化故障注入、回退恢复、损坏现场隔离与只读重开不改原档测试。
bool run_fault_injection_suite(const std::filesystem::path &p_work_dir,
        FaultInjectionSuiteReport &r_report, std::string &r_error);

// 内置验收：多模块原生二进制序列化、2PC 原子加载/回滚、未挂载模块保全、休眠欠账按需加载、格式迁移与实验分支隔离。
bool run_module_persistence_check(const std::filesystem::path &p_work_dir,
        ModulePersistenceCheckReport &r_report, std::string &r_error);

} // namespace zhouzhu::world_data
