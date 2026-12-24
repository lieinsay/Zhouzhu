#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "world_data/world_identity.h"

namespace zhouzhu::world_data {

struct LegacyMigrationReport {
    std::string source_dir;
    std::string target_dir;
    std::string source_tree_sha256_before;
    std::string source_tree_sha256_after;
    bool source_untouched = false;
    std::string new_world_id;
    std::string genesis_fingerprint;
    uint64_t initial_revision = 0;
    std::vector<std::string> imported_partitions;
    std::vector<std::string> missing_fields;

    JsonValue to_json() const;
};

// 旧存档只读副本迁移：绝不修改/删除 legacy_dir，new_world_dir 必须尚不存在；
// 旧档未记录的历史、玩家背包、船上摆件与精确时间明确标记进 missing_fields。
bool import_legacy_world_copy(const std::filesystem::path &p_legacy_dir,
        const std::filesystem::path &p_new_world_dir,
        LegacyMigrationReport &r_report, std::string &r_error);

} // namespace zhouzhu::world_data
