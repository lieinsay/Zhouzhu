#include "world_data/legacy_importer.h"

#include <fstream>
#include <map>
#include <sstream>

#include "world_data/world_data_service.h"

namespace fs = std::filesystem;

namespace zhouzhu::world_data {

namespace {

bool read_file_raw(const fs::path &p_path, std::string &r_bytes, std::string &r_error) {
    std::ifstream ifs(p_path, std::ios::binary);
    if (!ifs) {
        r_error = "无法读取旧存档文件: " + p_path.u8string();
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    r_bytes = oss.str();
    return true;
}

} // namespace

JsonValue LegacyMigrationReport::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["source_dir"] = JsonValue::make_string(source_dir);
    j["target_dir"] = JsonValue::make_string(target_dir);
    j["source_tree_sha256_before"] = JsonValue::make_string(source_tree_sha256_before);
    j["source_tree_sha256_after"] = JsonValue::make_string(source_tree_sha256_after);
    j["source_untouched"] = JsonValue::make_bool(source_untouched);
    j["new_world_id"] = JsonValue::make_string(new_world_id);
    j["genesis_fingerprint"] = JsonValue::make_string(genesis_fingerprint);
    j["initial_revision"] = JsonValue::make_int(static_cast<int64_t>(initial_revision));
    JsonValue parts = JsonValue::make_array();
    for (const auto &p : imported_partitions) parts.array_val.push_back(JsonValue::make_string(p));
    j["imported_partitions"] = std::move(parts);
    JsonValue miss = JsonValue::make_array();
    for (const auto &m : missing_fields) miss.array_val.push_back(JsonValue::make_string(m));
    j["missing_fields"] = std::move(miss);
    return j;
}

bool import_legacy_world_copy(const fs::path &p_legacy_dir,
        const fs::path &p_new_world_dir,
        LegacyMigrationReport &r_report, std::string &r_error) {
    r_report = LegacyMigrationReport{};
    r_report.source_dir = p_legacy_dir.u8string();
    r_report.target_dir = p_new_world_dir.u8string();

    std::error_code ec;
    if (!fs::exists(p_legacy_dir, ec) || !fs::is_directory(p_legacy_dir, ec)) {
        r_error = "旧存档目录不存在: " + p_legacy_dir.u8string();
        return false;
    }
    if (fs::exists(p_new_world_dir, ec)) {
        r_error = "迁移目标目录已存在，拒绝覆盖: " + p_new_world_dir.u8string();
        return false;
    }
    if (!directory_tree_sha256(p_legacy_dir, r_report.source_tree_sha256_before, r_error)) {
        return false;
    }

    // 1. 解析旧世界 world.json
    std::string world_json_text;
    if (!read_file_raw(p_legacy_dir / "world.json", world_json_text, r_error)) {
        return false;
    }
    JsonValue wj;
    if (!parse_json(world_json_text, wj, r_error) || !wj.is_object()) {
        r_error = "旧存档 world.json 损坏: " + r_error;
        return false;
    }

    NaturalBaselineSpec spec;
    spec.natural_format = "legacy_world_copy";
    spec.generator_version = "legacy";
    spec.layout_revision = 1;
    wj.get_u64("seed", spec.seed);
    std::string display_name;
    wj.get_string("name", display_name);
    if (display_name.empty()) {
        display_name = p_legacy_dir.filename().u8string();
    }

    // 2. 只读提取可选 planet/config.tsv 摘要
    std::string planet_cfg;
    const fs::path pcfg = p_legacy_dir / "planet" / "config.tsv";
    if (fs::exists(pcfg, ec) && fs::is_regular_file(pcfg, ec)) {
        if (!read_file_raw(pcfg, planet_cfg, r_error)) return false;
        spec.config_sha1 = sha256_hex(planet_cfg);
        spec.planet_digest = sha256_hex("legacy_planet_cfg:" + spec.config_sha1);
    } else {
        spec.planet_digest = sha256_hex("legacy_world_json:" + world_json_text);
    }

    // 3. 收集 memory/*.txt 和 works/*.txt（原样保留并记录分区）
    std::map<std::string, std::string> partitions;
    partitions["legacy_meta/world.json"] = world_json_text;

    auto collect_dir = [&](const std::string &sub, const std::string &prefix) -> bool {
        const fs::path d = p_legacy_dir / sub;
        if (!fs::exists(d, ec) || !fs::is_directory(d, ec)) return true;
        for (const auto &entry : fs::directory_iterator(d, ec)) {
            if (ec) {
                r_error = "遍历旧存档子目录失败 (" + sub + "): " + ec.message();
                return false;
            }
            if (!entry.is_regular_file(ec)) continue;
            std::string raw;
            if (!read_file_raw(entry.path(), raw, r_error)) return false;
            if (raw.empty()) {
                r_error = "旧存档文件为空，拒绝静默导入: " + entry.path().u8string();
                return false;
            }
            partitions[prefix + entry.path().stem().u8string()] = std::move(raw);
        }
        return true;
    };
    if (!collect_dir("memory", "legacy_memory/") || !collect_dir("works", "legacy_works/")) {
        return false;
    }

    // 4. 构建新版 WorldManifest，明确标记旧档从未记录的字段（禁止推测补造）
    WorldManifest manifest;
    manifest.schema_version = 1;
    manifest.genesis = GenesisId::from_spec(spec);
    manifest.world.id = generate_world_instance_id("legacy_import:" + display_name);
    manifest.world.display_name = display_name + "（旧档副本）";
    manifest.world.runtime_rules_version = "world_data_v1";
    manifest.missing_fields = {
        "authoritative_world_time_us",
        "player_inventory",
        "ship_props",
        "pre_migration_event_history",
    };

    std::unique_ptr<WorldDataService> svc;
    if (!WorldDataService::create_world(p_new_world_dir, manifest, svc, r_error)) {
        return false;
    }
    WorldTransaction tx;
    tx.note = "从旧存档只读副本迁移: " + p_legacy_dir.filename().u8string();
    tx.put_partitions = std::move(partitions);
    uint64_t new_rev = 0;
    if (!svc->commit_transaction(tx, new_rev, r_error)) {
        return false;
    }
    svc.reset();

    // 5. 回读校验新世界完整，并核对原旧档目录树字节 100% 未变
    OpenRecoveryReport rec;
    std::unique_ptr<WorldDataService> verify_svc;
    if (!WorldDataService::open_world(p_new_world_dir, verify_svc, rec, r_error) || rec.rolled_back) {
        if (r_error.empty()) r_error = "迁移后回读校验失败";
        return false;
    }
    if (!directory_tree_sha256(p_legacy_dir, r_report.source_tree_sha256_after, r_error)) {
        return false;
    }
    r_report.source_untouched = (r_report.source_tree_sha256_before == r_report.source_tree_sha256_after);
    if (!r_report.source_untouched) {
        r_error = "严重错误：源旧存档目录校验摘要在迁移后发生变化";
        return false;
    }

    r_report.new_world_id = manifest.world.id;
    r_report.genesis_fingerprint = manifest.genesis.fingerprint;
    r_report.initial_revision = new_rev;
    for (const auto &kv : verify_svc->state().partition_blobs) {
        r_report.imported_partitions.push_back(kv.first);
    }
    r_report.missing_fields = manifest.missing_fields;
    return true;
}

} // namespace zhouzhu::world_data
