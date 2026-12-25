#pragma once

// 纯容器液态水接入全局折叠观测（sim::IFoldProvider）的零侵入只读薄适配器。
// 仅在宿主或观测层引入此头；纯水核心库 zhouzhu_container_water 保持零 sim/kernel 依赖。

#include "liquid_water/container/solver.h"
#include "sim/fold_observability.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace zhouzhu::liquid_water::container {

class ContainerWaterFoldAdapter final : public sim::IFoldProvider {
public:
    struct ObservedTarget {
        std::string scope_path;
        const ContainerWorld *world = nullptr;
        const WorldState *state = nullptr;
        double initial_volume_m3 = 0.0;
        WeatherSpan forcing{};
    };

    explicit ContainerWaterFoldAdapter(std::string provider_id = "liquid_water.container")
        : provider_id_(std::move(provider_id)) {}

    void set_targets(std::vector<ObservedTarget> targets) {
        targets_ = std::move(targets);
    }

    void add_target(ObservedTarget target) {
        targets_.push_back(std::move(target));
    }

    void clear_targets() noexcept {
        targets_.clear();
    }

    std::string provider_id() const override { return provider_id_; }
    std::string system_name() const override { return "liquid_water"; }

    sim::ProviderFoldSnapshot collect_fold_snapshot() const override {
        sim::ProviderFoldSnapshot snap;
        snap.provider_id = provider_id_;
        snap.system = "liquid_water";
        for (const auto &t : targets_) {
            if (!t.world || !t.state) continue;
            const auto summaries = t.world->inspect_fold_summary(*t.state, t.forcing);
            const double mass_res = compute_mass_residual(*t.state, t.initial_volume_m3);
            for (const auto &cs : summaries) {
                sim::FoldUnitRecord u;
                u.scope_path = t.scope_path + "/comp_" + std::to_string(cs.comp_id);
                u.system = "liquid_water";
                u.representation = "pure_container_blockf";
                u.is_aggregate = false;
                u.aggregated_count = 1;
                u.cluster_id = static_cast<uint64_t>(cs.comp_id);
                u.active_elements = cs.active_containers;

                if (cs.mode == ComponentFoldMode::Transient) {
                    u.fold_layer = sim::FoldLayer::None;
                    u.fold_state = sim::FoldState::Unfolded;
                    u.state_reason = sim::FoldStateReason::GuardTripped;
                    u.reason_detail = "erodible_boundary_active";
                } else if (cs.mode == ComponentFoldMode::Dormant) {
                    u.fold_layer = sim::FoldLayer::Exact;
                    u.fold_state = sim::FoldState::Dormant;
                    u.state_reason = sim::FoldStateReason::IdleZeroFlux;
                    u.reason_detail = "zero_water_zero_inflow";
                } else {
                    u.fold_layer = sim::FoldLayer::Exact;
                    u.fold_state = sim::FoldState::Steady;
                    u.state_reason = sim::FoldStateReason::ExactCompiled;
                    u.reason_detail = "dyadic_blockf_exact";
                }

                u.metrics.push_back({"stored_volume_m3", cs.stored_volume_m3});
                u.metrics.push_back({"inflight_volume_m3", cs.inflight_volume_m3});
                u.metrics.push_back({"mass_residual_m3", mass_res});
                snap.units.push_back(std::move(u));
            }
        }
        return snap;
    }

private:
    std::string provider_id_;
    std::vector<ObservedTarget> targets_;
};

} // namespace zhouzhu::liquid_water::container
