#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "world_data/crypto_json.h"

namespace zhouzhu::world_data {

// 天然开局规格（创世时永久锁定；同版按需重建依赖全部字段严格一致）。
struct NaturalBaselineSpec {
    uint64_t seed = 0;
    std::string generator_version = "absorbed-modular";
    int32_t layout_revision = 3;
    std::string config_sha1;
    std::string island_sha1;
    std::string planet_digest;
    std::string natural_format = "zib1_v5";
    std::string calendar_id = "standard_86400s";
    int64_t day_duration_us = 86400LL * 1000000LL;
    int64_t origin_epoch_us = 0;
    double grid_origin_x = 0.0;
    double grid_origin_z = 0.0;
    double grid_step_m = 1.0;

    JsonValue to_json() const;
    static bool from_json(const JsonValue &p_json, NaturalBaselineSpec &r_out, std::string &r_error);
};

// 第一层身份：哪一个天然开局。
struct GenesisId {
    std::string fingerprint; // "gen_" + sha256(canonical_spec_json)
    NaturalBaselineSpec spec;

    static GenesisId from_spec(const NaturalBaselineSpec &p_spec);
    bool compatible_with(const NaturalBaselineSpec &p_candidate, std::string &r_reason) const;

    JsonValue to_json() const;
    static bool from_json(const JsonValue &p_json, GenesisId &r_out, std::string &r_error);
};

// 第二层身份：哪一次独立的世界演化实例（与目录路径、改名解耦）。
struct WorldId {
    std::string id;
    std::string display_name;
    std::string runtime_rules_version = "world_data_v1";
    bool is_experiment = false;
    std::string parent_world_id;
    uint64_t parent_revision = 0;

    JsonValue to_json() const;
    static bool from_json(const JsonValue &p_json, WorldId &r_out, std::string &r_error);
};

// 世界清单（manifest.json）。
struct WorldManifest {
    uint32_t schema_version = 1;
    GenesisId genesis;
    WorldId world;
    std::vector<std::string> missing_fields;

    JsonValue to_json() const;
    static bool from_json(const JsonValue &p_json, WorldManifest &r_out, std::string &r_error);
};

// 生成全球唯一的 WorldId（基于时间、随机熵与名称哈希）。
std::string generate_world_instance_id(const std::string &p_salt = "");

// 纯只读检查指定行星包目录（如 game/planet/seed42），提取天然基线摘要，绝不写入任何文件。
bool inspect_planet_package_baseline(const std::filesystem::path &p_planet_dir,
        NaturalBaselineSpec &r_spec, std::string &r_error);

} // namespace zhouzhu::world_data
