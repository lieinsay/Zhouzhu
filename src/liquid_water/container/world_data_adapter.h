#pragma once

// 纯容器液态水（ZZCW v3）接入全系统通用世界数据管理（zhouzhu_world_data）的零侵入薄适配器。
// 仅在宿主或联调层引入此头；纯水核心库 zhouzhu_container_water 保持零外部依赖。

#include "liquid_water/container/solver.h"
#include "liquid_water/container/state_codec.h"
#include "world_data/module_persistence.h"

#include <cmath>
#include <cstdint>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace zhouzhu::liquid_water::container {

inline std::string format_graph_dependency_digest(uint64_t hash) {
    std::ostringstream oss;
    oss << "zzcw-base:" << std::hex << std::setfill('0') << std::setw(16) << hash;
    return oss.str();
}

class ContainerWaterSaveAdapter final : public zhouzhu::world_data::IModuleSaveParticipant {
public:
    struct Slot {
        zhouzhu::world_data::SaveScope scope;
        std::unique_ptr<ContainerWorld> world;
        WorldState live_state;
        bool dirty = false;
        bool dormant_clean = false;

        // 两阶段加载暂存区（prepare_load 写入，commit_loaded 生效，abort_load 丢弃）
        std::unique_ptr<ContainerWorld> staging_world;
        WorldState staging_state;
        bool has_staging = false;
        bool has_loaded_meta = false;
        zhouzhu::world_data::ModuleRecordMeta last_loaded_meta;
    };

    std::vector<Slot> slots;

    std::string module_id() const override { return "liquid_water"; }
    std::string codec_id() const override { return "zzcw"; }
    uint32_t current_schema_version() const override { return kStateFormatVersion; }

    bool collect_save_records(
            const zhouzhu::world_data::SaveContext &,
            std::vector<zhouzhu::world_data::ModuleRecordWrite> &r_writes,
            std::vector<zhouzhu::world_data::SaveScope> &,
            std::string &r_error) const override {
        for (const auto &s : slots) {
            if (!s.dirty || !s.world) continue;
            zhouzhu::world_data::ModuleRecordWrite w;
            w.meta.module_id = module_id();
            w.meta.scope = s.scope;
            w.meta.codec_id = codec_id();
            w.meta.schema_version = current_schema_version();
            w.meta.dependency_digest = format_graph_dependency_digest(s.world->base_graph_schema_hash());
            w.meta.settled_at_us = static_cast<zhouzhu::world_data::WorldTimeUs>(
                    std::llround(s.live_state.t_s * 1.0e6));
            if (s.dormant_clean) {
                w.meta.disposition = zhouzhu::world_data::ModuleRecordDisposition::DormantClean;
            } else {
                w.meta.disposition = zhouzhu::world_data::ModuleRecordDisposition::AuthoritativeSnapshot;
                w.raw_bytes = s.world->save_state(s.live_state);
                if (w.raw_bytes.empty()) {
                    r_error = "液态水容器快照序列化为空: " + s.scope.canonical_key();
                    return false;
                }
            }
            r_writes.push_back(std::move(w));
        }
        return true;
    }

    bool prepare_load(
            const zhouzhu::world_data::LoadContext &,
            const std::vector<zhouzhu::world_data::ModuleRecordView> &p_records,
            std::string &r_error) override {
        abort_load();
        for (const auto &rv : p_records) {
            for (auto &s : slots) {
                if (!(s.scope == rv.meta.scope)) continue;
                if (!s.world) {
                    r_error = "液态水存档槽位未初始化基准 ContainerWorld: " + s.scope.canonical_key();
                    abort_load();
                    return false;
                }
                const std::string expected_digest =
                        format_graph_dependency_digest(s.world->base_graph_schema_hash());
                if (!rv.meta.dependency_digest.empty() && rv.meta.dependency_digest != expected_digest) {
                    r_error = "液态水基准拓扑指纹不匹配: " + s.scope.canonical_key();
                    abort_load();
                    return false;
                }
                if (rv.meta.disposition == zhouzhu::world_data::ModuleRecordDisposition::DormantClean) {
                    s.staging_state = s.live_state;
                    s.staging_state.t_s = static_cast<double>(rv.meta.settled_at_us) * 1.0e-6;
                    s.has_staging = true;
                    s.last_loaded_meta = rv.meta;
                    s.has_loaded_meta = true;
                    continue;
                }
                // 使用基准图重建独立候选求解器，确保 load_snapshot 失败时运行态 s.world 零污染
                std::string create_err;
                auto cand_world = ContainerWorld::try_create(
                        s.world->base_graph(), s.world->weather(), s.world->actions(), create_err);
                if (!cand_world) {
                    r_error = "创建候选液态水求解器失败: " + create_err;
                    abort_load();
                    return false;
                }
                if (!cand_world->load_snapshot(rv.raw_bytes, s.staging_state, r_error)) {
                    abort_load();
                    return false;
                }
                s.staging_world = std::move(cand_world);
                s.has_staging = true;
                s.last_loaded_meta = rv.meta;
                s.has_loaded_meta = true;
            }
        }
        return true;
    }

    void commit_loaded() noexcept override {
        for (auto &s : slots) {
            if (!s.has_staging) continue;
            if (s.staging_world) {
                s.world = std::move(s.staging_world);
            }
            s.live_state = std::move(s.staging_state);
            s.has_staging = false;
            s.dirty = false;
        }
    }

    void abort_load() noexcept override {
        for (auto &s : slots) {
            s.staging_world.reset();
            s.has_staging = false;
            s.has_loaded_meta = false;
        }
    }

    void clear_dirty() noexcept {
        for (auto &s : slots) s.dirty = false;
    }
};

} // namespace zhouzhu::liquid_water::container
