#pragma once

// 纯容器液态水（ZZCW v3）接入全系统通用世界数据管理（zhouzhu_world_data）的零侵入薄适配器。
// 仅在宿主或联调层引入此头；纯水核心库 zhouzhu_container_water 保持零外部依赖。

#include "liquid_water/container/solver.h"
#include "liquid_water/container/state_codec.h"
#include "world_data/module_persistence.h"

#include <cmath>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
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
        std::vector<double> baseline_volumes_m3;
        bool dirty = false;
        bool dormant_clean = false;
        bool has_loaded_meta = false;
        zhouzhu::world_data::ModuleRecordMeta last_loaded_meta;

        // 严格两阶段加载暂存区：prepare_load 仅写 staging_*，commit_loaded 生效，abort_load 丢弃
        std::unique_ptr<ContainerWorld> staging_world;
        WorldState staging_state;
        bool has_staging = false;
        bool has_staging_meta = false;
        zhouzhu::world_data::ModuleRecordMeta staging_meta;
    };

    // 全星尺度按需懒加载工厂：当 load_all / load_scope 遇到内存中尚未挂载的作用域时回调生成基准图与初始水量
    using ScopeFactory = std::function<bool(
            const zhouzhu::world_data::SaveScope &scope,
            GraphDef &r_base_graph,
            std::vector<double> &r_baseline_volumes_m3,
            std::string &r_error)>;

    void set_scope_factory(ScopeFactory factory) {
        scope_factory_ = std::move(factory);
    }

    Slot *emplace_slot(Slot slot) {
        const auto scope = slot.scope;
        auto [it, inserted] = slots_.insert_or_assign(scope, std::move(slot));
        (void)inserted;
        pending_deletes_.erase(scope);
        return &it->second;
    }

    Slot *find_slot(const zhouzhu::world_data::SaveScope &scope) noexcept {
        auto it = slots_.find(scope);
        return (it == slots_.end()) ? nullptr : &it->second;
    }

    const Slot *find_slot(const zhouzhu::world_data::SaveScope &scope) const noexcept {
        auto it = slots_.find(scope);
        return (it == slots_.end()) ? nullptr : &it->second;
    }

    size_t slot_count() const noexcept { return slots_.size(); }

    void mark_dirty(const zhouzhu::world_data::SaveScope &scope, bool dormant_clean = false) noexcept {
        if (Slot *s = find_slot(scope)) {
            s->dirty = true;
            s->dormant_clean = dormant_clean;
        }
    }

    void mark_deleted(const zhouzhu::world_data::SaveScope &scope) {
        slots_.erase(scope);
        staged_new_slots_.erase(scope);
        pending_deletes_.insert(scope);
    }

    std::string module_id() const override { return "liquid_water"; }
    std::string codec_id() const override { return "zzcw"; }
    uint32_t current_schema_version() const override { return kStateFormatVersion; }

    bool collect_save_records(
            const zhouzhu::world_data::SaveContext &,
            std::vector<zhouzhu::world_data::ModuleRecordWrite> &r_writes,
            std::vector<zhouzhu::world_data::SaveScope> &r_deletes,
            std::string &r_error) const override {
        for (const auto &del_scope : pending_deletes_) {
            r_deletes.push_back(del_scope);
        }
        for (const auto &[scope, s] : slots_) {
            if (!s.dirty || !s.world) continue;
            zhouzhu::world_data::ModuleRecordWrite w;
            w.meta.module_id = module_id();
            w.meta.scope = scope;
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
                    r_error = "液态水容器快照序列化为空: " + scope.canonical_key();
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
            Slot *target = nullptr;
            const GraphDef *base_graph_ptr = nullptr;
            const std::vector<double> *baseline_vols_ptr = nullptr;
            std::vector<WeatherSegment> carry_weather;
            std::vector<ActionDef> carry_actions;

            if (auto it = slots_.find(rv.meta.scope); it != slots_.end()) {
                target = &it->second;
                if (!target->world) {
                    r_error = "液态水存档槽位未初始化基准 ContainerWorld: " + rv.meta.scope.canonical_key();
                    abort_load();
                    return false;
                }
                base_graph_ptr = &target->world->base_graph();
                baseline_vols_ptr = &target->baseline_volumes_m3;
                carry_weather = target->world->weather();
                carry_actions = target->world->actions();
            } else {
                if (!scope_factory_) {
                    r_error = "液态水存档包含未挂载的作用域且未提供按需构建工厂: " + rv.meta.scope.canonical_key();
                    abort_load();
                    return false;
                }
                GraphDef factory_graph;
                std::vector<double> factory_vols;
                if (!scope_factory_(rv.meta.scope, factory_graph, factory_vols, r_error)) {
                    abort_load();
                    return false;
                }
                if (factory_vols.empty()) {
                    factory_vols.assign(factory_graph.containers.size(), 0.0);
                }
                Slot ns;
                ns.scope = rv.meta.scope;
                ns.baseline_volumes_m3 = std::move(factory_vols);
                auto [sit, ok] = staged_new_slots_.insert_or_assign(rv.meta.scope, std::move(ns));
                (void)ok;
                target = &sit->second;

                std::string create_err;
                target->staging_world = ContainerWorld::try_create(std::move(factory_graph), create_err);
                if (!target->staging_world) {
                    r_error = "按需创建液态水基准求解器失败: " + create_err;
                    abort_load();
                    return false;
                }
                base_graph_ptr = &target->staging_world->base_graph();
                baseline_vols_ptr = &target->baseline_volumes_m3;
            }

            const std::string expected_digest =
                    format_graph_dependency_digest(graph_schema_hash(*base_graph_ptr));
            if (!rv.meta.dependency_digest.empty() && rv.meta.dependency_digest != expected_digest) {
                r_error = "液态水基准拓扑指纹不匹配: " + rv.meta.scope.canonical_key();
                abort_load();
                return false;
            }

            // 创建独立候选求解器，确保无论 DormantClean 还是 AuthoritativeSnapshot 都能彻底隔离脏运行态
            std::string create_err;
            std::unique_ptr<ContainerWorld> cand_world = carry_weather.empty()
                    ? ContainerWorld::try_create(*base_graph_ptr, create_err)
                    : ContainerWorld::try_create(*base_graph_ptr, carry_weather, carry_actions, create_err);
            if (!cand_world) {
                r_error = "创建候选液态水求解器失败: " + create_err;
                abort_load();
                return false;
            }

            if (rv.meta.disposition == zhouzhu::world_data::ModuleRecordDisposition::DormantClean) {
                std::vector<double> clean_vols = *baseline_vols_ptr;
                if (clean_vols.empty()) {
                    clean_vols.assign(base_graph_ptr->containers.size(), 0.0);
                }
                if (!cand_world->make_initial_state(clean_vols, target->staging_state, r_error)) {
                    abort_load();
                    return false;
                }
                target->staging_state.t_s = static_cast<double>(rv.meta.settled_at_us) * 1.0e-6;
                target->staging_world = std::move(cand_world);
                target->has_staging = true;
                target->staging_meta = rv.meta;
                target->has_staging_meta = true;
                continue;
            }

            if (!cand_world->load_snapshot(rv.raw_bytes, target->staging_state, r_error)) {
                abort_load();
                return false;
            }
            target->staging_world = std::move(cand_world);
            target->has_staging = true;
            target->staging_meta = rv.meta;
            target->has_staging_meta = true;
        }
        return true;
    }

    void commit_loaded() noexcept override {
        for (auto &[scope, s] : slots_) {
            (void)scope;
            if (!s.has_staging) continue;
            if (s.staging_world) {
                s.world = std::move(s.staging_world);
            }
            s.live_state = std::move(s.staging_state);
            s.has_staging = false;
            if (s.has_staging_meta) {
                s.last_loaded_meta = std::move(s.staging_meta);
                s.has_loaded_meta = true;
                s.has_staging_meta = false;
                s.dormant_clean = (s.last_loaded_meta.disposition ==
                        zhouzhu::world_data::ModuleRecordDisposition::DormantClean);
            }
            s.dirty = false;
        }
        for (auto &[scope, ns] : staged_new_slots_) {
            if (!ns.has_staging) continue;
            if (ns.staging_world) {
                ns.world = std::move(ns.staging_world);
            }
            ns.live_state = std::move(ns.staging_state);
            ns.has_staging = false;
            if (ns.has_staging_meta) {
                ns.last_loaded_meta = std::move(ns.staging_meta);
                ns.has_loaded_meta = true;
                ns.has_staging_meta = false;
                ns.dormant_clean = (ns.last_loaded_meta.disposition ==
                        zhouzhu::world_data::ModuleRecordDisposition::DormantClean);
            }
            ns.dirty = false;
            pending_deletes_.erase(scope);
            slots_.insert_or_assign(scope, std::move(ns));
        }
        staged_new_slots_.clear();
    }

    void abort_load() noexcept override {
        for (auto &[scope, s] : slots_) {
            (void)scope;
            s.staging_world.reset();
            s.has_staging = false;
            s.has_staging_meta = false;
        }
        staged_new_slots_.clear();
    }

    void clear_dirty() noexcept {
        for (auto &[scope, s] : slots_) {
            (void)scope;
            s.dirty = false;
        }
        pending_deletes_.clear();
    }

private:
    std::map<zhouzhu::world_data::SaveScope, Slot> slots_;
    std::map<zhouzhu::world_data::SaveScope, Slot> staged_new_slots_;
    std::set<zhouzhu::world_data::SaveScope> pending_deletes_;
    ScopeFactory scope_factory_;
};

} // namespace zhouzhu::liquid_water::container
