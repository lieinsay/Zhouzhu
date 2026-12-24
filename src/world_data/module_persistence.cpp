#include "world_data/module_persistence.h"

#include <algorithm>
#include <queue>
#include <set>
#include <tuple>

#include "world_data/world_data_service.h"

namespace zhouzhu::world_data {

// ---------------------------------------------------------------- SaveScope

const char *save_scope_kind_name(SaveScopeKind p_kind) noexcept {
    switch (p_kind) {
        case SaveScopeKind::Global: return "global";
        case SaveScopeKind::Planet: return "planet";
        case SaveScopeKind::Group: return "group";
        case SaveScopeKind::Island: return "island";
        case SaveScopeKind::CausalGroup: return "causal_group";
        case SaveScopeKind::RegionTile: return "region_tile";
        case SaveScopeKind::Entity: return "entity";
    }
    return "global";
}

bool parse_save_scope_kind(std::string_view p_name, SaveScopeKind &r_out) noexcept {
    if (p_name == "global") { r_out = SaveScopeKind::Global; return true; }
    if (p_name == "planet") { r_out = SaveScopeKind::Planet; return true; }
    if (p_name == "group") { r_out = SaveScopeKind::Group; return true; }
    if (p_name == "island") { r_out = SaveScopeKind::Island; return true; }
    if (p_name == "causal_group") { r_out = SaveScopeKind::CausalGroup; return true; }
    if (p_name == "region_tile") { r_out = SaveScopeKind::RegionTile; return true; }
    if (p_name == "entity") { r_out = SaveScopeKind::Entity; return true; }
    return false;
}

SaveScope SaveScope::global() { return SaveScope{ SaveScopeKind::Global }; }
SaveScope SaveScope::planet() { return SaveScope{ SaveScopeKind::Planet }; }
SaveScope SaveScope::group(int32_t p_node) {
    SaveScope s;
    s.kind = SaveScopeKind::Group;
    s.group_node = p_node;
    return s;
}
SaveScope SaveScope::island(int32_t p_node, int32_t p_island_id) {
    SaveScope s;
    s.kind = SaveScopeKind::Island;
    s.group_node = p_node;
    s.island_id = p_island_id;
    return s;
}
SaveScope SaveScope::causal_group(std::string p_id) {
    SaveScope s;
    s.kind = SaveScopeKind::CausalGroup;
    s.custom_id = std::move(p_id);
    return s;
}
SaveScope SaveScope::region_tile(int32_t p_node, int32_t p_island_id, int32_t p_tx, int32_t p_tz) {
    SaveScope s;
    s.kind = SaveScopeKind::RegionTile;
    s.group_node = p_node;
    s.island_id = p_island_id;
    s.tile_x = p_tx;
    s.tile_z = p_tz;
    return s;
}
SaveScope SaveScope::entity(uint64_t p_entity_id) {
    SaveScope s;
    s.kind = SaveScopeKind::Entity;
    s.entity_id = p_entity_id;
    return s;
}

std::string SaveScope::canonical_key() const {
    switch (kind) {
        case SaveScopeKind::Global: return "global";
        case SaveScopeKind::Planet: return "planet";
        case SaveScopeKind::Group: return "group/" + std::to_string(group_node);
        case SaveScopeKind::Island: return "island/" + std::to_string(group_node) + "/" + std::to_string(island_id);
        case SaveScopeKind::CausalGroup: return "causal_group/" + custom_id;
        case SaveScopeKind::RegionTile:
            return "region_tile/" + std::to_string(group_node) + "/" + std::to_string(island_id) +
                    "/" + std::to_string(tile_x) + "_" + std::to_string(tile_z);
        case SaveScopeKind::Entity: return "entity/" + std::to_string(entity_id);
    }
    return "global";
}

bool SaveScope::operator==(const SaveScope &o) const noexcept {
    return kind == o.kind && group_node == o.group_node && island_id == o.island_id &&
            tile_x == o.tile_x && tile_z == o.tile_z && entity_id == o.entity_id &&
            custom_id == o.custom_id;
}

bool SaveScope::operator<(const SaveScope &o) const noexcept {
    return std::tie(kind, group_node, island_id, tile_x, tile_z, entity_id, custom_id) <
            std::tie(o.kind, o.group_node, o.island_id, o.tile_x, o.tile_z, o.entity_id, o.custom_id);
}

JsonValue SaveScope::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["kind"] = JsonValue::make_string(save_scope_kind_name(kind));
    j["group_node"] = JsonValue::make_int(group_node);
    j["island_id"] = JsonValue::make_int(island_id);
    j["tile_x"] = JsonValue::make_int(tile_x);
    j["tile_z"] = JsonValue::make_int(tile_z);
    j["entity_id"] = JsonValue::make_string(u64_to_hex(entity_id));
    j["custom_id"] = JsonValue::make_string(custom_id);
    return j;
}

bool SaveScope::from_json(const JsonValue &p_j, SaveScope &r_out, std::string &r_error) {
    if (!p_j.is_object()) {
        r_error = "SaveScope 必须是 JSON 对象";
        return false;
    }
    std::string kname;
    if (!p_j.get_string("kind", kname)) {
        r_error = "SaveScope 缺少 kind";
        return false;
    }
    SaveScope s;
    if (!parse_save_scope_kind(kname, s.kind)) {
        r_error = "未知 SaveScope 类型: " + kname;
        return false;
    }
    p_j.get_i32("group_node", s.group_node);
    p_j.get_i32("island_id", s.island_id);
    p_j.get_i32("tile_x", s.tile_x);
    p_j.get_i32("tile_z", s.tile_z);
    p_j.get_u64("entity_id", s.entity_id);
    p_j.get_string("custom_id", s.custom_id);
    r_out = std::move(s);
    return true;
}

// ---------------------------------------------------------------- ModuleRecordMeta

const char *module_record_disposition_name(ModuleRecordDisposition p_disp) noexcept {
    switch (p_disp) {
        case ModuleRecordDisposition::AuthoritativeSnapshot: return "snapshot";
        case ModuleRecordDisposition::AuthoritativeDelta: return "delta";
        case ModuleRecordDisposition::DormantClean: return "dormant_clean";
    }
    return "snapshot";
}

bool parse_module_record_disposition(std::string_view p_name, ModuleRecordDisposition &r_out) noexcept {
    if (p_name == "snapshot") { r_out = ModuleRecordDisposition::AuthoritativeSnapshot; return true; }
    if (p_name == "delta") { r_out = ModuleRecordDisposition::AuthoritativeDelta; return true; }
    if (p_name == "dormant_clean") { r_out = ModuleRecordDisposition::DormantClean; return true; }
    return false;
}

std::string ModuleRecordMeta::make_record_key(const std::string &p_module_id, const SaveScope &p_scope) {
    return p_module_id + "::" + p_scope.canonical_key();
}

JsonValue ModuleRecordMeta::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["module_id"] = JsonValue::make_string(module_id);
    j["scope"] = scope.to_json();
    j["codec_id"] = JsonValue::make_string(codec_id);
    j["schema_version"] = JsonValue::make_int(static_cast<int64_t>(schema_version));
    j["dependency_digest"] = JsonValue::make_string(dependency_digest);
    j["settled_at_us"] = JsonValue::make_int(settled_at_us);
    j["disposition"] = JsonValue::make_string(module_record_disposition_name(disposition));
    j["payload_sha256"] = JsonValue::make_string(payload_sha256);
    j["payload_bytes"] = JsonValue::make_int(static_cast<int64_t>(payload_bytes));
    return j;
}

bool ModuleRecordMeta::from_json(const JsonValue &p_j, ModuleRecordMeta &r_out, std::string &r_error) {
    if (!p_j.is_object()) {
        r_error = "ModuleRecordMeta 必须是 JSON 对象";
        return false;
    }
    ModuleRecordMeta m;
    if (!p_j.get_string("module_id", m.module_id) || m.module_id.empty()) {
        r_error = "ModuleRecordMeta 缺少合法 module_id";
        return false;
    }
    const JsonValue *sj = p_j.find("scope");
    if (!sj || !SaveScope::from_json(*sj, m.scope, r_error)) {
        if (r_error.empty()) r_error = "ModuleRecordMeta 缺少 scope";
        return false;
    }
    if (!p_j.get_string("codec_id", m.codec_id) || m.codec_id.empty()) {
        r_error = "ModuleRecordMeta 缺少合法 codec_id";
        return false;
    }
    if (!p_j.get_u32("schema_version", m.schema_version) || m.schema_version == 0) {
        r_error = "ModuleRecordMeta schema_version 无效";
        return false;
    }
    p_j.get_string("dependency_digest", m.dependency_digest);
    p_j.get_i64("settled_at_us", m.settled_at_us);
    std::string disp_name = "snapshot";
    p_j.get_string("disposition", disp_name);
    if (!parse_module_record_disposition(disp_name, m.disposition)) {
        r_error = "未知 ModuleRecordDisposition: " + disp_name;
        return false;
    }
    p_j.get_string("payload_sha256", m.payload_sha256);
    p_j.get_u64("payload_bytes", m.payload_bytes);
    if (m.payload_bytes > 0 && m.payload_sha256.size() != 64u) {
        r_error = "ModuleRecordMeta 非空载荷缺少合法 payload_sha256: " + m.record_key();
        return false;
    }
    if (!m.payload_sha256.empty() && m.payload_sha256.size() != 64u) {
        r_error = "ModuleRecordMeta payload_sha256 长度异常: " + m.record_key();
        return false;
    }
    r_out = std::move(m);
    return true;
}

// ---------------------------------------------------------------- SchemaMigrationRegistry

void SchemaMigrationRegistry::register_migration(const std::string &p_module_id,
        const std::string &p_codec_id, uint32_t p_from_version, uint32_t p_to_version, MigrationFn p_fn) {
    if (!p_fn || p_from_version == p_to_version) return;
    edges_[Key{ p_module_id, p_codec_id, p_from_version }].push_back(Edge{ p_to_version, std::move(p_fn) });
}

bool SchemaMigrationRegistry::migrate_chain(const std::string &p_module_id,
        const std::string &p_codec_id, uint32_t p_from_version, uint32_t p_target_version,
        std::string_view p_input, std::string &r_output, std::string &r_error) const {
    if (p_from_version == p_target_version) {
        r_output.assign(p_input.data(), p_input.size());
        return true;
    }
    if (p_from_version > p_target_version) {
        r_error = "存档格式版本高于当前模块支持版本：" + p_module_id + "/" + p_codec_id +
                " 存档=v" + std::to_string(p_from_version) + " > 当前=v" + std::to_string(p_target_version);
        return false;
    }

    // BFS 寻找最短迁移链（防环）
    struct Step {
        uint32_t from = 0;
        const Edge *edge = nullptr;
    };
    std::queue<uint32_t> q;
    std::set<uint32_t> visited;
    std::map<uint32_t, Step> prev;
    q.push(p_from_version);
    visited.insert(p_from_version);
    bool found = false;

    while (!q.empty()) {
        const uint32_t cur = q.front();
        q.pop();
        if (cur == p_target_version) {
            found = true;
            break;
        }
        const auto it = edges_.find(Key{ p_module_id, p_codec_id, cur });
        if (it == edges_.end()) continue;
        for (const auto &edge : it->second) {
            if (visited.count(edge.to_version) > 0) continue;
            visited.insert(edge.to_version);
            prev[edge.to_version] = Step{ cur, &edge };
            q.push(edge.to_version);
        }
    }

    if (!found) {
        r_error = "缺少存档格式迁移链：" + p_module_id + "/" + p_codec_id +
                " v" + std::to_string(p_from_version) + " -> v" + std::to_string(p_target_version);
        return false;
    }

    std::vector<const MigrationFn *> chain;
    for (uint32_t cur = p_target_version; cur != p_from_version;) {
        const Step &st = prev.at(cur);
        chain.push_back(&st.edge->fn);
        cur = st.from;
    }
    std::reverse(chain.begin(), chain.end());

    std::string current(p_input.data(), p_input.size());
    for (const MigrationFn *fn : chain) {
        std::string next;
        if (!(*fn)(current, next, r_error)) {
            return false;
        }
        current = std::move(next);
    }
    r_output = std::move(current);
    return true;
}

// ---------------------------------------------------------------- WorldSaveCoordinator

bool WorldSaveCoordinator::register_participant(IModuleSaveParticipant *p_participant, std::string &r_error) {
    if (!p_participant) {
        r_error = "存档参与者指针不能为空";
        return false;
    }
    const std::string id = p_participant->module_id();
    if (id.empty() || p_participant->codec_id().empty() || p_participant->current_schema_version() == 0) {
        r_error = "存档参与者元数据无效（module_id / codec_id / schema_version 必填）";
        return false;
    }
    if (by_id_.count(id) > 0) {
        r_error = "重复注册存档参与者: " + id;
        return false;
    }
    by_id_[id] = p_participant;
    participants_.push_back(p_participant);
    return true;
}

bool WorldSaveCoordinator::upgrade_record_if_needed(const IModuleSaveParticipant &p_part,
        ModuleRecordView &r_view, std::string &r_error) const {
    if (r_view.meta.codec_id != p_part.codec_id()) {
        r_error = "模块编解码器标识不匹配：" + p_part.module_id() + " 存档=" +
                r_view.meta.codec_id + " 当前=" + p_part.codec_id();
        return false;
    }
    const uint32_t target_ver = p_part.current_schema_version();
    if (r_view.meta.schema_version == target_ver) {
        return true;
    }
    std::string upgraded;
    if (!migrations_.migrate_chain(p_part.module_id(), r_view.meta.codec_id,
                r_view.meta.schema_version, target_ver, r_view.raw_bytes, upgraded, r_error)) {
        return false;
    }
    r_view.raw_bytes = std::move(upgraded);
    r_view.meta.schema_version = target_ver;
    r_view.meta.payload_bytes = static_cast<uint64_t>(r_view.raw_bytes.size());
    return true;
}

bool WorldSaveCoordinator::save_all(WorldDataService &r_service, const std::string &p_note,
        uint64_t &r_new_revision, std::string &r_error) const {
    SaveContext ctx;
    ctx.manifest = &r_service.manifest();
    ctx.base_revision = r_service.current_revision();
    ctx.world_time_us = r_service.state().world_time_us;

    WorldTransaction tx;
    tx.note = p_note;

    for (IModuleSaveParticipant *part : participants_) {
        std::vector<ModuleRecordWrite> writes;
        std::vector<SaveScope> deletes;
        if (!part->collect_save_records(ctx, writes, deletes, r_error)) {
            return false;
        }
        const std::string expected_mod = part->module_id();
        for (auto &w : writes) {
            if (w.meta.module_id.empty()) w.meta.module_id = expected_mod;
            if (w.meta.module_id != expected_mod) {
                r_error = "模块尝试写入不属于自己的存档记录: " + expected_mod + " -> " + w.meta.module_id;
                return false;
            }
            if (w.meta.codec_id.empty()) w.meta.codec_id = part->codec_id();
            if (w.meta.schema_version == 0) w.meta.schema_version = part->current_schema_version();
            tx.put_module_records.push_back(std::move(w));
        }
        for (const auto &ds : deletes) {
            tx.delete_module_records.push_back(ModuleRecordMeta::make_record_key(expected_mod, ds));
        }
    }

    return r_service.commit_transaction(tx, r_new_revision, r_error);
}

bool WorldSaveCoordinator::load_all(const WorldDataService &p_service, std::string &r_error) const {
    LoadContext ctx;
    ctx.manifest = &p_service.manifest();
    ctx.revision = p_service.current_revision();
    ctx.world_time_us = p_service.state().world_time_us;
    ctx.migrations = &migrations_;

    std::vector<IModuleSaveParticipant *> prepared;
    prepared.reserve(participants_.size());
    auto rollback_all = [&]() {
        for (IModuleSaveParticipant *p : prepared) {
            p->abort_load();
        }
    };

    for (IModuleSaveParticipant *part : participants_) {
        const std::string mod_id = part->module_id();
        const auto metas = p_service.list_module_records(mod_id);
        std::vector<ModuleRecordView> views;
        views.reserve(metas.size());
        for (const auto &meta : metas) {
            ModuleRecordView view;
            if (!p_service.read_module_record(mod_id, meta.scope, view, r_error)) {
                rollback_all();
                return false;
            }
            if (!upgrade_record_if_needed(*part, view, r_error)) {
                rollback_all();
                return false;
            }
            views.push_back(std::move(view));
        }
        if (!part->prepare_load(ctx, views, r_error)) {
            part->abort_load();
            rollback_all();
            return false;
        }
        prepared.push_back(part);
    }

    for (IModuleSaveParticipant *part : prepared) {
        part->commit_loaded();
    }
    return true;
}

bool WorldSaveCoordinator::load_scope(const WorldDataService &p_service,
        const std::string &p_module_id, const SaveScope &p_scope, std::string &r_error) const {
    const auto it = by_id_.find(p_module_id);
    if (it == by_id_.end()) {
        r_error = "未注册的模块参与者: " + p_module_id;
        return false;
    }
    IModuleSaveParticipant *part = it->second;

    ModuleRecordView view;
    if (!p_service.read_module_record(p_module_id, p_scope, view, r_error)) {
        return false;
    }
    if (!upgrade_record_if_needed(*part, view, r_error)) {
        return false;
    }

    LoadContext ctx;
    ctx.manifest = &p_service.manifest();
    ctx.revision = p_service.current_revision();
    ctx.world_time_us = p_service.state().world_time_us;
    ctx.migrations = &migrations_;

    std::vector<ModuleRecordView> single;
    single.push_back(std::move(view));
    if (!part->prepare_load(ctx, single, r_error)) {
        part->abort_load();
        return false;
    }
    part->commit_loaded();
    return true;
}

// ---------------------------------------------------------------- Check Reports

JsonValue ModulePersistenceCheckItem::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["name"] = JsonValue::make_string(name);
    j["passed"] = JsonValue::make_bool(passed);
    j["detail"] = JsonValue::make_string(detail);
    return j;
}

JsonValue ModulePersistenceCheckReport::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["all_passed"] = JsonValue::make_bool(all_passed);
    j["passed_count"] = JsonValue::make_int(passed_count);
    j["total_count"] = JsonValue::make_int(total_count);
    JsonValue arr = JsonValue::make_array();
    for (const auto &it : items) arr.array_val.push_back(it.to_json());
    j["items"] = std::move(arr);
    return j;
}

} // namespace zhouzhu::world_data
