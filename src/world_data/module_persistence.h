#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "world_data/crypto_json.h"
#include "world_data/world_identity.h"

namespace zhouzhu::world_data {

using WorldTimeUs = int64_t;
class WorldDataService;

// 模块存档作用域（支持全局、行星、岛群、单岛、跨岛因果组、局部分块、单实体）。
enum class SaveScopeKind : uint8_t {
    Global = 0,
    Planet,
    Group,
    Island,
    CausalGroup,
    RegionTile,
    Entity,
};

const char *save_scope_kind_name(SaveScopeKind p_kind) noexcept;
bool parse_save_scope_kind(std::string_view p_name, SaveScopeKind &r_out) noexcept;

struct SaveScope {
    SaveScopeKind kind = SaveScopeKind::Global;
    int32_t group_node = 0;
    int32_t island_id = -1;
    int32_t tile_x = 0;
    int32_t tile_z = 0;
    uint64_t entity_id = 0;
    std::string custom_id;

    static SaveScope global();
    static SaveScope planet();
    static SaveScope group(int32_t p_node);
    static SaveScope island(int32_t p_node, int32_t p_island_id);
    static SaveScope causal_group(std::string p_id);
    static SaveScope region_tile(int32_t p_node, int32_t p_island_id, int32_t p_tx, int32_t p_tz);
    static SaveScope entity(uint64_t p_entity_id);

    std::string canonical_key() const;
    bool operator==(const SaveScope &o) const noexcept;
    bool operator<(const SaveScope &o) const noexcept;

    JsonValue to_json() const;
    static bool from_json(const JsonValue &p_j, SaveScope &r_out, std::string &r_error);
};

enum class ModuleRecordDisposition : uint8_t {
    AuthoritativeSnapshot = 0, // 完整权威状态快照（如 ZZCW / ZHWS）
    AuthoritativeDelta = 1,    // 权威增量改动（如 ZMTE）
    DormantClean = 2,          // 休眠且零未结算变更，可无载荷仅记 settled_at_us
};

const char *module_record_disposition_name(ModuleRecordDisposition p_disp) noexcept;
bool parse_module_record_disposition(std::string_view p_name, ModuleRecordDisposition &r_out) noexcept;

// 模块存档记录元数据（载荷本体为原生二进制 blob，绝不经 JSON 转义）。
struct ModuleRecordMeta {
    std::string module_id;         // 例："liquid_water" / "solid_mechanics" / "settlement"
    SaveScope scope;
    std::string codec_id;          // 例："zzcw" / "zhws" / "zmte" / "wd_bin"
    uint32_t schema_version = 1;
    std::string dependency_digest; // 绑定的基线或拓扑指纹（如 GraphDef 指纹）
    WorldTimeUs settled_at_us = 0; // 该作用域已结算到的权威微秒时刻（支持休眠欠账补演）
    ModuleRecordDisposition disposition = ModuleRecordDisposition::AuthoritativeSnapshot;
    std::string payload_sha256;    // 内容寻址 blob SHA-256；DormantClean 空载荷可为空
    uint64_t payload_bytes = 0;

    std::string record_key() const { return make_record_key(module_id, scope); }
    static std::string make_record_key(const std::string &p_module_id, const SaveScope &p_scope);

    JsonValue to_json() const;
    static bool from_json(const JsonValue &p_j, ModuleRecordMeta &r_out, std::string &r_error);
};

struct ModuleRecordWrite {
    ModuleRecordMeta meta;
    std::string raw_bytes; // 提交时由服务自动计算 payload_sha256 与 payload_bytes
};

struct ModuleRecordView {
    ModuleRecordMeta meta;
    std::string raw_bytes;
};

// 版本迁移注册表：按 (module_id, codec_id, from_version -> to_version) 链式无损升级。
class SchemaMigrationRegistry {
public:
    using MigrationFn = std::function<bool(std::string_view p_old_bytes,
            std::string &r_new_bytes, std::string &r_error)>;

private:
    struct Edge {
        uint32_t to_version = 0;
        MigrationFn fn;
    };
    struct Key {
        std::string module_id;
        std::string codec_id;
        uint32_t from_version = 0;
        bool operator<(const Key &o) const noexcept {
            if (module_id != o.module_id) return module_id < o.module_id;
            if (codec_id != o.codec_id) return codec_id < o.codec_id;
            return from_version < o.from_version;
        }
    };
    std::map<Key, std::vector<Edge>> edges_;

public:
    void register_migration(const std::string &p_module_id, const std::string &p_codec_id,
            uint32_t p_from_version, uint32_t p_to_version, MigrationFn p_fn);

    // 若 from == target 原样拷贝；若 from > target 直接拒收；否则 BFS 最短路径链式迁移。
    bool migrate_chain(const std::string &p_module_id, const std::string &p_codec_id,
            uint32_t p_from_version, uint32_t p_target_version,
            std::string_view p_input, std::string &r_output, std::string &r_error) const;
};

struct SaveContext {
    const WorldManifest *manifest = nullptr;
    uint64_t base_revision = 0;
    WorldTimeUs world_time_us = 0;
};

struct LoadContext {
    const WorldManifest *manifest = nullptr;
    uint64_t revision = 0;
    WorldTimeUs world_time_us = 0;
    const SchemaMigrationRegistry *migrations = nullptr;
};

// 所有业务模块统一实现的存档参与者接口（两阶段提交语义：prepare -> commit / abort）。
class IModuleSaveParticipant {
public:
    virtual ~IModuleSaveParticipant() = default;

    virtual std::string module_id() const = 0;
    virtual std::string codec_id() const = 0;
    virtual uint32_t current_schema_version() const = 0;

    // 仅需输出本次新增或脏改动的记录；未提及的 scope 自动沿用上一提交的 blob SHA-256。
    virtual bool collect_save_records(const SaveContext &p_ctx,
            std::vector<ModuleRecordWrite> &r_writes,
            std::vector<SaveScope> &r_deletes,
            std::string &r_error) const = 0;

    // 阶段 1：只读反序列化、校验依赖指纹与不变量，结果暂存内部 staging，不得修改运行态。
    virtual bool prepare_load(const LoadContext &p_ctx,
            const std::vector<ModuleRecordView> &p_records,
            std::string &r_error) = 0;

    // 阶段 2a：全员 prepare 成功后统一生效。
    virtual void commit_loaded() noexcept = 0;

    // 阶段 2b：任一模块 prepare 失败时丢弃 staging，运行态零污染。
    virtual void abort_load() noexcept = 0;
};

// 跨模块两阶段存档协调器（支持全量保存/加载、未挂载模块保全、按单个作用域惰性加载与版本迁移）。
class WorldSaveCoordinator {
    std::vector<IModuleSaveParticipant *> participants_;
    std::map<std::string, IModuleSaveParticipant *> by_id_;
    SchemaMigrationRegistry migrations_;

    bool upgrade_record_if_needed(const IModuleSaveParticipant &p_part,
            ModuleRecordView &r_view, std::string &r_error) const;

public:
    bool register_participant(IModuleSaveParticipant *p_participant, std::string &r_error);
    SchemaMigrationRegistry &migrations() noexcept { return migrations_; }
    const SchemaMigrationRegistry &migrations() const noexcept { return migrations_; }

    // 单笔事务原子保存全部已注册模块；未注册模块的既有记录自动原样保留。
    bool save_all(WorldDataService &r_service, const std::string &p_note,
            uint64_t &r_new_revision, std::string &r_error) const;

    // 两阶段原子加载全部已注册模块；任一模块校验/迁移/反序列化失败，全员回滚不生效。
    bool load_all(const WorldDataService &p_service, std::string &r_error) const;

    // 按需加载指定模块的单个作用域（例如玩家飞往休眠岛时仅取出该岛快照并得知其 settled_at_us）。
    bool load_scope(const WorldDataService &p_service, const std::string &p_module_id,
            const SaveScope &p_scope, std::string &r_error) const;
};

struct ModulePersistenceCheckItem {
    std::string name;
    bool passed = false;
    std::string detail;

    JsonValue to_json() const;
};

struct ModulePersistenceCheckReport {
    bool all_passed = false;
    int passed_count = 0;
    int total_count = 0;
    std::vector<ModulePersistenceCheckItem> items;

    JsonValue to_json() const;
};

} // namespace zhouzhu::world_data
