#include "sim/fold_observability.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace sim {
namespace {

using SteadyClock = std::chrono::steady_clock;

double process_wall_seconds() noexcept {
    static const SteadyClock::time_point origin = SteadyClock::now();
    return std::chrono::duration<double>(SteadyClock::now() - origin).count();
}

size_t state_index(FoldState state) noexcept {
    const auto idx = static_cast<size_t>(state);
    return idx < 4 ? idx : 3;
}

bool bounds_intersect(const std::array<double, 3> &a_min, const std::array<double, 3> &a_max,
                      const std::array<double, 3> &b_min, const std::array<double, 3> &b_max) noexcept {
    return a_min[0] <= b_max[0] && a_max[0] >= b_min[0] &&
           a_min[1] <= b_max[1] && a_max[1] >= b_min[1] &&
           a_min[2] <= b_max[2] && a_max[2] >= b_min[2];
}

void append_json_escaped(std::string &out, const std::string &value) {
    out.push_back('"');
    for (unsigned char ch : value) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                out += buf;
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    out.push_back('"');
}

void append_json_double(std::string &out, double value) {
    if (!std::isfinite(value)) {
        out += "null";
        return;
    }
    if (std::abs(value) < 1e-12) value = 0.0;
    char buf[48];
    const double abs_v = std::abs(value);
    if (abs_v >= 1e-4 && abs_v < 1e9) {
        std::snprintf(buf, sizeof(buf), "%.4f", value);
        char *end = buf;
        while (*end) ++end;
        char *dot = buf;
        while (*dot && *dot != '.') ++dot;
        if (*dot == '.') {
            while (end > dot + 1 && *(end - 1) == '0') --end;
            if (end > dot && *(end - 1) == '.') --end;
            *end = '\0';
        }
    } else {
        std::snprintf(buf, sizeof(buf), "%.6g", value);
    }
    out += buf;
}

void append_json_u64(std::string &out, uint64_t value) {
    out += std::to_string(value);
}

void append_json_bool(std::string &out, bool value) {
    out += value ? "true" : "false";
}

void append_unit_compact(std::string &out, const FoldUnitRecord &u, bool include_details) {
    out += "{\"scope_path\":";
    append_json_escaped(out, u.scope_path);
    out += ",\"system\":";
    append_json_escaped(out, u.system);
    out += ",\"repr\":";
    append_json_escaped(out, u.representation);
    out += ",\"layer\":";
    append_json_escaped(out, fold_layer_name(u.fold_layer));
    out += ",\"state\":";
    append_json_escaped(out, fold_state_name(u.fold_state));
    out += ",\"reason\":";
    append_json_escaped(out, fold_reason_name(u.state_reason));
    if (!u.reason_detail.empty()) {
        out += ",\"reason_detail\":";
        append_json_escaped(out, u.reason_detail);
    }
    if (u.is_aggregate) {
        out += ",\"aggregate\":true,\"count\":";
        append_json_u64(out, u.aggregated_count);
    }
    out += ",\"cpu_us\":";
    append_json_double(out, u.cpu_us_ema);
    out += ",\"substeps\":";
    append_json_u64(out, u.substeps_last_frame);
    out += ",\"active_elements\":";
    append_json_u64(out, u.active_elements);
    out += ",\"state_age_s\":";
    append_json_double(out, u.state_age_s);
    if (std::isfinite(u.next_event_s)) {
        out += ",\"next_event_s\":";
        append_json_double(out, u.next_event_s);
    }
    if (!u.tightest_guard.empty()) {
        out += ",\"tightest_guard\":";
        append_json_escaped(out, u.tightest_guard);
        out += ",\"guard_margin\":";
        append_json_double(out, u.guard_margin);
    }
    if (u.cooldown_remaining_s > 0.0) {
        out += ",\"cooldown_s\":";
        append_json_double(out, u.cooldown_remaining_s);
    }
    if (u.is_decoupling_buffer) {
        out += ",\"decoupling_buffer\":true";
    }
    if (u.cluster_id != 0) {
        out += ",\"cluster_id\":";
        append_json_u64(out, u.cluster_id);
    }
    if (include_details) {
        if (u.has_bounds) {
            out += ",\"bounds\":{\"min\":[";
            append_json_double(out, u.bounds_min[0]); out.push_back(',');
            append_json_double(out, u.bounds_min[1]); out.push_back(',');
            append_json_double(out, u.bounds_min[2]);
            out += "],\"max\":[";
            append_json_double(out, u.bounds_max[0]); out.push_back(',');
            append_json_double(out, u.bounds_max[1]); out.push_back(',');
            append_json_double(out, u.bounds_max[2]);
            out += "]}";
        }
        if (!u.guards.empty()) {
            out += ",\"guards\":[";
            for (size_t i = 0; i < u.guards.size(); ++i) {
                if (i) out.push_back(',');
                out += "{\"name\":";
                append_json_escaped(out, u.guards[i].name);
                out += ",\"margin\":";
                append_json_double(out, u.guards[i].margin);
                out += ",\"tripped\":";
                append_json_bool(out, u.guards[i].tripped);
                out.push_back('}');
            }
            out.push_back(']');
        }
        if (!u.metrics.empty()) {
            out += ",\"metrics\":{";
            for (size_t i = 0; i < u.metrics.size(); ++i) {
                if (i) out.push_back(',');
                append_json_escaped(out, u.metrics[i].first);
                out.push_back(':');
                append_json_double(out, u.metrics[i].second);
            }
            out.push_back('}');
        }
    }
    out.push_back('}');
}

void append_event_json(std::string &out, const FoldTransitionEvent &ev) {
    out += "{\"seq\":";
    append_json_u64(out, ev.seq);
    out += ",\"sim_time_s\":";
    append_json_double(out, ev.sim_time_s);
    out += ",\"wall_time_s\":";
    append_json_double(out, ev.wall_time_s);
    out += ",\"scope_path\":";
    append_json_escaped(out, ev.scope_path);
    out += ",\"system\":";
    append_json_escaped(out, ev.system);
    out += ",\"from_state\":";
    append_json_escaped(out, fold_state_name(ev.from_state));
    out += ",\"to_state\":";
    append_json_escaped(out, fold_state_name(ev.to_state));
    if (!ev.from_repr.empty()) {
        out += ",\"from_repr\":";
        append_json_escaped(out, ev.from_repr);
    }
    if (!ev.to_repr.empty()) {
        out += ",\"to_repr\":";
        append_json_escaped(out, ev.to_repr);
    }
    out += ",\"reason\":";
    append_json_escaped(out, fold_reason_name(ev.reason));
    if (!ev.guard_name.empty()) {
        out += ",\"guard\":";
        append_json_escaped(out, ev.guard_name);
    }
    out += ",\"transition_us\":";
    append_json_double(out, ev.transition_us);
    if (ev.mass_residual_m3 != 0.0) {
        out += ",\"mass_residual_m3\":";
        append_json_double(out, ev.mass_residual_m3);
    }
    if (ev.energy_delta_j != 0.0) {
        out += ",\"energy_delta_j\":";
        append_json_double(out, ev.energy_delta_j);
    }
    out.push_back('}');
}

void append_summary_body(std::string &out, const FoldSummary &s) {
    out += "{\"snapshot_seq\":";
    append_json_u64(out, s.snapshot_seq);
    out += ",\"providers\":";
    append_json_u64(out, s.provider_count);

    out += ",\"clock\":{\"sim_time_s\":";
    append_json_double(out, s.clock.sim_time_s);
    out += ",\"target_rate\":";
    append_json_double(out, s.clock.target_time_scale);
    out += ",\"actual_rate\":";
    append_json_double(out, s.clock.actual_time_scale);
    out += ",\"frame_budget_ms\":";
    append_json_double(out, s.clock.frame_budget_ms);
    out += ",\"paused\":";
    append_json_bool(out, s.clock.paused);
    out += ",\"waiting_for_tiles\":";
    append_json_bool(out, s.clock.waiting_for_tiles);
    out += ",\"backlog_capped\":";
    append_json_bool(out, s.clock.scheduler_backlog_capped);
    out.push_back('}');

    out += ",\"timing_ms\":{\"physics_solve\":";
    append_json_double(out, s.timing.physics_solve_ms);
    out += ",\"fold_transition\":";
    append_json_double(out, s.timing.fold_transition_ms);
    out += ",\"snapshot_sync\":";
    append_json_double(out, s.timing.snapshot_sync_ms);
    out += ",\"render_prep\":";
    append_json_double(out, s.timing.render_prep_ms);
    out += ",\"render_submit\":";
    append_json_double(out, s.timing.render_submit_ms);
    out += ",\"gpu_water\":";
    if (s.timing.gpu_water_ms >= 0.0) append_json_double(out, s.timing.gpu_water_ms);
    else out += "null";
    out += ",\"peaks\":{\"physics_solve\":";
    append_json_double(out, s.timing.physics_solve_peak_ms);
    out += ",\"fold_transition\":";
    append_json_double(out, s.timing.fold_transition_peak_ms);
    out += ",\"snapshot_sync\":";
    append_json_double(out, s.timing.snapshot_sync_peak_ms);
    out += ",\"render_prep\":";
    append_json_double(out, s.timing.render_prep_peak_ms);
    out += ",\"render_submit\":";
    append_json_double(out, s.timing.render_submit_peak_ms);
    out += "}}";

    out += ",\"rate_bottleneck\":{\"kind\":";
    append_json_escaped(out, rate_bottleneck_name(s.rate_bottleneck));
    out += ",\"scope\":";
    append_json_escaped(out, s.bottleneck_scope);
    out += ",\"detail\":";
    append_json_escaped(out, s.bottleneck_detail);
    out.push_back('}');

    out += ",\"totals\":{\"units\":";
    append_json_u64(out, s.total_units);
    out += ",\"entities\":";
    append_json_u64(out, s.total_entities);
    out += ",\"transitions\":";
    append_json_u64(out, s.total_transitions);
    out += ",\"dropped_events\":";
    append_json_u64(out, s.dropped_events);
    out += ",\"latest_event_seq\":";
    append_json_u64(out, s.latest_event_seq);
    out.push_back('}');

    static constexpr std::array<FoldState, 4> kStates{
        FoldState::Dormant, FoldState::Steady, FoldState::Periodic, FoldState::Unfolded
    };
    out += ",\"by_state\":{";
    for (size_t i = 0; i < kStates.size(); ++i) {
        if (i) out.push_back(',');
        append_json_escaped(out, fold_state_name(kStates[i]));
        out += ":{\"units\":";
        append_json_u64(out, s.state_unit_counts[i]);
        out += ",\"entities\":";
        append_json_u64(out, s.state_entity_counts[i]);
        out += ",\"cpu_us\":";
        append_json_double(out, s.state_cpu_us[i]);
        out.push_back('}');
    }
    out.push_back('}');

    out += ",\"by_system\":{";
    bool first = true;
    for (const auto &[sys, count] : s.system_unit_counts) {
        if (!first) out.push_back(',');
        first = false;
        append_json_escaped(out, sys);
        out += ":{\"units\":";
        append_json_u64(out, count);
        out += ",\"entities\":";
        const auto ent_it = s.system_entity_counts.find(sys);
        append_json_u64(out, ent_it != s.system_entity_counts.end() ? ent_it->second : 0);
        out += ",\"cpu_us\":";
        const auto cpu_it = s.system_cpu_us.find(sys);
        append_json_double(out, cpu_it != s.system_cpu_us.end() ? cpu_it->second : 0.0);
        out.push_back('}');
    }
    out.push_back('}');

    out += ",\"by_repr\":{";
    first = true;
    for (const auto &[repr, count] : s.repr_unit_counts) {
        if (!first) out.push_back(',');
        first = false;
        append_json_escaped(out, repr);
        out.push_back(':');
        append_json_u64(out, count);
    }
    out.push_back('}');

    out += ",\"hotspots\":{\"top_cpu\":[";
    for (size_t i = 0; i < s.top_cpu.size(); ++i) {
        if (i) out.push_back(',');
        append_unit_compact(out, s.top_cpu[i], false);
    }
    out += "],\"top_substeps\":[";
    for (size_t i = 0; i < s.top_substeps.size(); ++i) {
        if (i) out.push_back(',');
        append_unit_compact(out, s.top_substeps[i], false);
    }
    out += "],\"top_unfolded_age\":[";
    for (size_t i = 0; i < s.top_unfolded_age.size(); ++i) {
        if (i) out.push_back(',');
        append_unit_compact(out, s.top_unfolded_age[i], false);
    }
    out += "]}";

    out += ",\"thrashing_alerts\":[";
    for (size_t i = 0; i < s.thrashing_alerts.size(); ++i) {
        if (i) out.push_back(',');
        const auto &a = s.thrashing_alerts[i];
        out += "{\"scope_path\":";
        append_json_escaped(out, a.scope_path);
        out += ",\"system\":";
        append_json_escaped(out, a.system);
        out += ",\"transitions\":";
        append_json_u64(out, a.transitions_in_window);
        out += ",\"window_sim_s\":";
        append_json_double(out, a.window_sim_s);
        out += ",\"window_wall_s\":";
        append_json_double(out, a.window_wall_s);
        out += ",\"state\":";
        append_json_escaped(out, fold_state_name(a.current_state));
        if (!a.last_guard.empty()) {
            out += ",\"last_guard\":";
            append_json_escaped(out, a.last_guard);
        }
        out.push_back('}');
    }
    out += "]}";
}

void classify_bottleneck(FoldSummary &summary) {
    const auto &c = summary.clock;
    const auto &t = summary.timing;
    const std::string top_cpu_scope = summary.top_cpu.empty() ? std::string{} : summary.top_cpu.front().scope_path;
    const std::string top_sub_scope = summary.top_substeps.empty() ? top_cpu_scope : summary.top_substeps.front().scope_path;

    if (c.paused || c.target_time_scale <= 0.0) {
        summary.rate_bottleneck = RateBottleneckKind::Paused;
        summary.bottleneck_detail = "clock_paused_or_zero_target";
        return;
    }
    if (c.waiting_for_tiles) {
        summary.rate_bottleneck = RateBottleneckKind::WaitingForTiles;
        summary.bottleneck_scope = top_cpu_scope;
        summary.bottleneck_detail = "waiting_for_macro_tiles";
        return;
    }
    if (c.actual_time_scale >= c.target_time_scale * 0.95) {
        summary.rate_bottleneck = RateBottleneckKind::None;
        summary.bottleneck_detail = "on_target";
        return;
    }

    const double render_side_ms = (c.asynchronous_render?0.:t.render_prep_ms) + t.render_submit_ms + t.snapshot_sync_ms;
    char buf[160];
    if (render_side_ms > t.physics_solve_ms && render_side_ms >= 1.0) {
        summary.rate_bottleneck = RateBottleneckKind::RenderSyncBackpressure;
        summary.bottleneck_scope = top_cpu_scope;
        std::snprintf(buf, sizeof(buf), "render_prep=%.2fms render_submit=%.2fms sync=%.2fms vs physics=%.2fms",
                      t.render_prep_ms, t.render_submit_ms, t.snapshot_sync_ms, t.physics_solve_ms);
        summary.bottleneck_detail = buf;
        return;
    }
    if (t.fold_transition_ms > t.physics_solve_ms && t.fold_transition_ms >= 1.0) {
        summary.rate_bottleneck = RateBottleneckKind::FoldTransitionSpike;
        summary.bottleneck_scope = top_cpu_scope;
        std::snprintf(buf, sizeof(buf), "fold_transition=%.2fms vs physics=%.2fms",
                      t.fold_transition_ms, t.physics_solve_ms);
        summary.bottleneck_detail = buf;
        return;
    }
    if (c.scheduler_backlog_capped && t.physics_solve_ms < c.frame_budget_ms * 0.5) {
        summary.rate_bottleneck = RateBottleneckKind::SchedulerBacklogCap;
        summary.bottleneck_scope = top_cpu_scope;
        std::snprintf(buf, sizeof(buf), "backlog_capped actual=%.2fx target=%.2fx physics=%.2fms",
                      c.actual_time_scale, c.target_time_scale, t.physics_solve_ms);
        summary.bottleneck_detail = buf;
        return;
    }
    if (!summary.top_substeps.empty() && summary.top_substeps.front().substeps_last_frame >= 8) {
        summary.rate_bottleneck = RateBottleneckKind::SubstepCflCap;
        summary.bottleneck_scope = top_sub_scope;
        std::snprintf(buf, sizeof(buf), "substeps=%llu physics=%.2fms",
                      static_cast<unsigned long long>(summary.top_substeps.front().substeps_last_frame),
                      t.physics_solve_ms);
        summary.bottleneck_detail = buf;
        return;
    }
    summary.rate_bottleneck = RateBottleneckKind::PhysicsUnfoldedBudget;
    summary.bottleneck_scope = top_cpu_scope;
    std::snprintf(buf, sizeof(buf), "physics=%.2fms actual=%.2fx target=%.2fx",
                  t.physics_solve_ms, c.actual_time_scale, c.target_time_scale);
    summary.bottleneck_detail = buf;
}

} // namespace

const char *fold_state_name(FoldState state) noexcept {
    switch (state) {
    case FoldState::Dormant: return "Dormant";
    case FoldState::Steady: return "Steady";
    case FoldState::Periodic: return "Periodic";
    case FoldState::Unfolded: return "Unfolded";
    }
    return "Unfolded";
}

const char *fold_layer_name(FoldLayer layer) noexcept {
    switch (layer) {
    case FoldLayer::None: return "None";
    case FoldLayer::Exact: return "Exact";
    case FoldLayer::Bounded: return "Bounded";
    }
    return "None";
}

const char *fold_reason_name(FoldStateReason reason) noexcept {
    switch (reason) {
    case FoldStateReason::Unknown: return "Unknown";
    case FoldStateReason::IdleZeroFlux: return "IdleZeroFlux";
    case FoldStateReason::SteadyConverged: return "SteadyConverged";
    case FoldStateReason::PeriodicLocked: return "PeriodicLocked";
    case FoldStateReason::ExactCompiled: return "ExactCompiled";
    case FoldStateReason::FarDistanceFolded: return "FarDistanceFolded";
    case FoldStateReason::GuardTripped: return "GuardTripped";
    case FoldStateReason::UnconvergedTransient: return "UnconvergedTransient";
    case FoldStateReason::PlayerEditing: return "PlayerEditing";
    case FoldStateReason::CooldownWaiting: return "CooldownWaiting";
    case FoldStateReason::BudgetThrottled: return "BudgetThrottled";
    case FoldStateReason::ForcedFineNearPlayer: return "ForcedFineNearPlayer";
    }
    return "Unknown";
}

const char *rate_bottleneck_name(RateBottleneckKind kind) noexcept {
    switch (kind) {
    case RateBottleneckKind::None: return "None";
    case RateBottleneckKind::Paused: return "Paused";
    case RateBottleneckKind::PhysicsUnfoldedBudget: return "PhysicsUnfoldedBudget";
    case RateBottleneckKind::SubstepCflCap: return "SubstepCflCap";
    case RateBottleneckKind::FoldTransitionSpike: return "FoldTransitionSpike";
    case RateBottleneckKind::WaitingForTiles: return "WaitingForTiles";
    case RateBottleneckKind::RenderSyncBackpressure: return "RenderSyncBackpressure";
    case RateBottleneckKind::SchedulerBacklogCap: return "SchedulerBacklogCap";
    }
    return "None";
}

std::optional<FoldState> parse_fold_state(const std::string &name) noexcept {
    if (name == "Dormant" || name == "dormant") return FoldState::Dormant;
    if (name == "Steady" || name == "steady") return FoldState::Steady;
    if (name == "Periodic" || name == "periodic") return FoldState::Periodic;
    if (name == "Unfolded" || name == "unfolded") return FoldState::Unfolded;
    return std::nullopt;
}

FoldRegistration::FoldRegistration(FoldRegistry *registry, std::string provider_id)
    : registry_(registry), provider_id_(std::move(provider_id)) {}

FoldRegistration::~FoldRegistration() { reset(); }

FoldRegistration::FoldRegistration(FoldRegistration &&other) noexcept
    : registry_(other.registry_), provider_id_(std::move(other.provider_id_)) {
    other.registry_ = nullptr;
    other.provider_id_.clear();
}

FoldRegistration &FoldRegistration::operator=(FoldRegistration &&other) noexcept {
    if (this != &other) {
        reset();
        registry_ = other.registry_;
        provider_id_ = std::move(other.provider_id_);
        other.registry_ = nullptr;
        other.provider_id_.clear();
    }
    return *this;
}

void FoldRegistration::reset() {
    if (registry_ && !provider_id_.empty()) {
        registry_->unregister_provider(provider_id_);
    }
    registry_ = nullptr;
    provider_id_.clear();
}

FoldRegistry::FoldRegistry(size_t event_capacity, FoldThrashConfig thrash)
    : event_capacity_(std::max<size_t>(16, event_capacity)),
      thrash_config_(thrash),
      events_ring_(event_capacity_) {}

FoldRegistry &FoldRegistry::global() {
    static FoldRegistry instance;
    return instance;
}

FoldRegistration FoldRegistry::register_provider(std::shared_ptr<const IFoldProvider> provider) {
    if (!provider) return {};
    const std::string id = provider->provider_id();
    if (id.empty()) return {};
    {
        std::lock_guard<std::mutex> lock(providers_mutex_);
        providers_[id] = std::move(provider);
    }
    return FoldRegistration(this, id);
}

void FoldRegistry::unregister_provider(const std::string &provider_id) {
    if (provider_id.empty()) return;
    std::lock_guard<std::mutex> lock(providers_mutex_);
    providers_.erase(provider_id);
}

size_t FoldRegistry::provider_count() const {
    std::lock_guard<std::mutex> lock(providers_mutex_);
    return providers_.size();
}

void FoldRegistry::update_sideband_timing(const std::string &system, const FoldSidebandTiming &timing) {
    if (system.empty()) return;
    std::lock_guard<std::mutex> lock(providers_mutex_);
    sideband_[system] = timing;
}

void FoldRegistry::clear_sideband_timing(const std::string &system) {
    if (system.empty()) return;
    std::lock_guard<std::mutex> lock(providers_mutex_);
    sideband_.erase(system);
}

uint64_t FoldRegistry::record_transition(FoldTransitionEvent event) {
    if (!(event.wall_time_s > 0.0) || !std::isfinite(event.wall_time_s)) {
        event.wall_time_s = process_wall_seconds();
    }
    std::lock_guard<std::mutex> lock(events_mutex_);
    event.seq = next_event_seq_++;
    ++total_transitions_;

    const size_t slot = (event_head_ + event_count_) % event_capacity_;
    if (event_count_ == event_capacity_) {
        event_head_ = (event_head_ + 1) % event_capacity_;
        ++dropped_events_;
    } else {
        ++event_count_;
    }
    events_ring_[slot] = event;

    if (!event.scope_path.empty() && event.from_state != event.to_state) {
        auto &bucket = thrash_history_[event.scope_path];
        bucket.system = event.system;
        bucket.entries.push_back(ThrashEntry{
            event.sim_time_s,
            event.wall_time_s,
            event.to_state,
            event.guard_name
        });
        const double max_keep_sim = std::max(1.0, thrash_config_.window_sim_s * 2.0);
        const double max_keep_wall = std::max(1.0, thrash_config_.window_wall_s * 2.0);
        auto &entries = bucket.entries;
        entries.erase(
            std::remove_if(entries.begin(), entries.end(), [&](const ThrashEntry &e) {
                const bool old_sim = (event.sim_time_s - e.sim_time_s) > max_keep_sim;
                const bool old_wall = (event.wall_time_s - e.wall_time_s) > max_keep_wall;
                return old_sim && old_wall;
            }),
            entries.end());
    }
    return event.seq;
}

void FoldRegistry::clear_events() {
    std::lock_guard<std::mutex> lock(events_mutex_);
    event_head_ = 0;
    event_count_ = 0;
    total_transitions_ = 0;
    dropped_events_ = 0;
    thrash_history_.clear();
}

std::vector<ProviderFoldSnapshot> FoldRegistry::collect_all_snapshots() const {
    std::vector<std::shared_ptr<const IFoldProvider>> active_providers;
    {
        std::lock_guard<std::mutex> lock(providers_mutex_);
        active_providers.reserve(providers_.size());
        for (const auto &[id, ptr] : providers_) {
            if (ptr) active_providers.push_back(ptr);
        }
    }
    std::vector<ProviderFoldSnapshot> snaps;
    snaps.reserve(active_providers.size());
    for (const auto &p : active_providers) {
        snaps.push_back(p->collect_fold_snapshot());
    }
    return snaps;
}

std::vector<FoldThrashAlert> FoldRegistry::collect_thrash_alerts_locked(double now_sim_s, double now_wall_s) const {
    std::vector<FoldThrashAlert> alerts;
    for (const auto &[path, bucket] : thrash_history_) {
        if (bucket.entries.size() < thrash_config_.threshold_transitions) continue;
        uint32_t sim_hits = 0;
        uint32_t wall_hits = 0;
        for (const auto &e : bucket.entries) {
            if (now_sim_s >= e.sim_time_s && (now_sim_s - e.sim_time_s) <= thrash_config_.window_sim_s) {
                ++sim_hits;
            }
            if (now_wall_s >= e.wall_time_s && (now_wall_s - e.wall_time_s) <= thrash_config_.window_wall_s) {
                ++wall_hits;
            }
        }
        const uint32_t hits = std::max(sim_hits, wall_hits);
        if (hits >= thrash_config_.threshold_transitions) {
            const auto &last = bucket.entries.back();
            alerts.push_back(FoldThrashAlert{
                path,
                bucket.system,
                hits,
                thrash_config_.window_sim_s,
                thrash_config_.window_wall_s,
                last.to_state,
                last.guard_name
            });
        }
    }
    std::sort(alerts.begin(), alerts.end(), [](const FoldThrashAlert &a, const FoldThrashAlert &b) {
        if (a.transitions_in_window != b.transitions_in_window)
            return a.transitions_in_window > b.transitions_in_window;
        return a.scope_path < b.scope_path;
    });
    return alerts;
}

FoldSummary FoldRegistry::summarize(size_t top_k) const {
    const auto snaps = collect_all_snapshots();
    std::map<std::string, FoldSidebandTiming> sideband_copy;
    {
        std::lock_guard<std::mutex> lock(providers_mutex_);
        sideband_copy = sideband_;
    }

    FoldSummary summary;
    {
        std::lock_guard<std::mutex> lock(seq_mutex_);
        summary.snapshot_seq = ++snapshot_seq_;
    }
    summary.provider_count = snaps.size();

    std::vector<FoldUnitRecord> all_units;
    bool have_clock = false;
    for (const auto &snap : snaps) {
        if (snap.has_clock) {
            if (!have_clock || snap.clock.sim_time_s > summary.clock.sim_time_s) {
                summary.clock = snap.clock;
                have_clock = true;
            } else {
                summary.clock.waiting_for_tiles = summary.clock.waiting_for_tiles || snap.clock.waiting_for_tiles;
                summary.clock.scheduler_backlog_capped =
                    summary.clock.scheduler_backlog_capped || snap.clock.scheduler_backlog_capped;
            }
        }
        if (snap.has_timing) {
            summary.timing.physics_solve_ms += snap.timing.physics_solve_ms;
            summary.timing.fold_transition_ms += snap.timing.fold_transition_ms;
            summary.timing.snapshot_sync_ms += snap.timing.snapshot_sync_ms;
            summary.timing.render_prep_ms += snap.timing.render_prep_ms;
            summary.timing.render_submit_ms += snap.timing.render_submit_ms;
            if (snap.timing.gpu_water_ms >= 0.0) {
                summary.timing.gpu_water_ms = summary.timing.gpu_water_ms < 0.0
                    ? snap.timing.gpu_water_ms
                    : (summary.timing.gpu_water_ms + snap.timing.gpu_water_ms);
            }
            summary.timing.physics_solve_peak_ms =
                std::max(summary.timing.physics_solve_peak_ms, snap.timing.physics_solve_peak_ms);
            summary.timing.fold_transition_peak_ms =
                std::max(summary.timing.fold_transition_peak_ms, snap.timing.fold_transition_peak_ms);
            summary.timing.snapshot_sync_peak_ms =
                std::max(summary.timing.snapshot_sync_peak_ms, snap.timing.snapshot_sync_peak_ms);
            summary.timing.render_prep_peak_ms =
                std::max(summary.timing.render_prep_peak_ms, snap.timing.render_prep_peak_ms);
            summary.timing.render_submit_peak_ms =
                std::max(summary.timing.render_submit_peak_ms, snap.timing.render_submit_peak_ms);
        }
        for (const auto &u : snap.units) {
            all_units.push_back(u);
            ++summary.total_units;
            const uint64_t entities = std::max<uint64_t>(1, u.aggregated_count);
            summary.total_entities += entities;
            const size_t si = state_index(u.fold_state);
            ++summary.state_unit_counts[si];
            summary.state_entity_counts[si] += entities;
            summary.state_cpu_us[si] += u.cpu_us_ema;

            ++summary.system_unit_counts[u.system];
            summary.system_entity_counts[u.system] += entities;
            summary.system_cpu_us[u.system] += u.cpu_us_ema;
            ++summary.repr_unit_counts[u.representation];
        }
    }

    for (const auto &[sys, sb] : sideband_copy) {
        summary.timing.snapshot_sync_ms += sb.snapshot_sync_ms;
        summary.timing.render_submit_ms += sb.render_submit_ms;
        summary.timing.snapshot_sync_peak_ms =
            std::max(summary.timing.snapshot_sync_peak_ms, sb.snapshot_sync_peak_ms);
        summary.timing.render_submit_peak_ms =
            std::max(summary.timing.render_submit_peak_ms, sb.render_submit_peak_ms);
        if (sb.gpu_water_ms >= 0.0) {
            summary.timing.gpu_water_ms = summary.timing.gpu_water_ms < 0.0
                ? sb.gpu_water_ms
                : (summary.timing.gpu_water_ms + sb.gpu_water_ms);
        }
        if (sb.has_clock_override) {
            summary.clock.target_time_scale = sb.target_time_scale;
            summary.clock.actual_time_scale = sb.actual_time_scale;
            summary.clock.paused = sb.paused;
            if (sb.frame_budget_ms > 0.0) summary.clock.frame_budget_ms = sb.frame_budget_ms;
        }
    }

    const size_t k = std::max<size_t>(1, top_k);

    // Top-K CPU
    {
        auto by_cpu = all_units;
        std::sort(by_cpu.begin(), by_cpu.end(), [](const FoldUnitRecord &a, const FoldUnitRecord &b) {
            if (a.cpu_us_ema != b.cpu_us_ema) return a.cpu_us_ema > b.cpu_us_ema;
            if (a.active_elements != b.active_elements) return a.active_elements > b.active_elements;
            return a.scope_path < b.scope_path;
        });
        if (by_cpu.size() > k) by_cpu.resize(k);
        summary.top_cpu = std::move(by_cpu);
    }

    // Top-K Substeps
    {
        std::vector<FoldUnitRecord> by_sub;
        for (const auto &u : all_units) {
            if (u.substeps_last_frame > 0) by_sub.push_back(u);
        }
        std::sort(by_sub.begin(), by_sub.end(), [](const FoldUnitRecord &a, const FoldUnitRecord &b) {
            if (a.substeps_last_frame != b.substeps_last_frame) return a.substeps_last_frame > b.substeps_last_frame;
            if (a.cpu_us_ema != b.cpu_us_ema) return a.cpu_us_ema > b.cpu_us_ema;
            return a.scope_path < b.scope_path;
        });
        if (by_sub.size() > k) by_sub.resize(k);
        summary.top_substeps = std::move(by_sub);
    }

    // Top-K Unfolded Age
    {
        std::vector<FoldUnitRecord> unfolded;
        for (const auto &u : all_units) {
            if (u.fold_state == FoldState::Unfolded) unfolded.push_back(u);
        }
        std::sort(unfolded.begin(), unfolded.end(), [](const FoldUnitRecord &a, const FoldUnitRecord &b) {
            if (a.state_age_s != b.state_age_s) return a.state_age_s > b.state_age_s;
            if (a.cpu_us_ema != b.cpu_us_ema) return a.cpu_us_ema > b.cpu_us_ema;
            return a.scope_path < b.scope_path;
        });
        if (unfolded.size() > k) unfolded.resize(k);
        summary.top_unfolded_age = std::move(unfolded);
    }

    {
        double now_wall = process_wall_seconds();
        std::lock_guard<std::mutex> lock(events_mutex_);
        summary.total_transitions = total_transitions_;
        summary.dropped_events = dropped_events_;
        summary.latest_event_seq = next_event_seq_ > 1 ? (next_event_seq_ - 1) : 0;
        if (event_count_ > 0) {
            const auto &latest = events_ring_[(event_head_ + event_count_ - 1) % event_capacity_];
            now_wall = std::max(now_wall, latest.wall_time_s);
        }
        const double now_sim = have_clock ? summary.clock.sim_time_s
            : (event_count_ > 0 ? events_ring_[(event_head_ + event_count_ - 1) % event_capacity_].sim_time_s : 0.0);
        summary.thrashing_alerts = collect_thrash_alerts_locked(now_sim, now_wall);
    }

    classify_bottleneck(summary);
    return summary;
}

std::vector<FoldTransitionEvent> FoldRegistry::events_since(uint64_t since_seq, size_t limit,
                                                            uint64_t *dropped_out) const {
    std::vector<FoldTransitionEvent> result;
    std::lock_guard<std::mutex> lock(events_mutex_);
    if (dropped_out) *dropped_out = dropped_events_;
    if (event_count_ == 0 || limit == 0) return result;
    result.reserve(std::min(event_count_, limit));
    for (size_t i = 0; i < event_count_; ++i) {
        const auto &ev = events_ring_[(event_head_ + i) % event_capacity_];
        if (ev.seq > since_seq) {
            result.push_back(ev);
            if (result.size() >= limit) break;
        }
    }
    return result;
}

std::optional<FoldUnitRecord> FoldRegistry::find_unit(const std::string &scope_path) const {
    if (scope_path.empty()) return std::nullopt;
    const auto snaps = collect_all_snapshots();
    for (const auto &snap : snaps) {
        for (const auto &u : snap.units) {
            if (u.scope_path == scope_path) return u;
        }
    }
    return std::nullopt;
}

std::vector<FoldUnitRecord> FoldRegistry::query_units(const FoldUnitQuery &query) const {
    std::vector<FoldUnitRecord> out;
    if (query.limit == 0) return out;
    const auto snaps = collect_all_snapshots();
    for (const auto &snap : snaps) {
        if (!query.system.empty() && snap.system != query.system) continue;
        for (const auto &u : snap.units) {
            if (!query.system.empty() && u.system != query.system) continue;
            if (query.state.has_value() && u.fold_state != *query.state) continue;
            if (!query.representation.empty() && u.representation != query.representation) continue;
            if (query.filter_bounds) {
                if (!u.has_bounds || !bounds_intersect(u.bounds_min, u.bounds_max, query.bounds_min, query.bounds_max))
                    continue;
            }
            out.push_back(u);
            if (out.size() >= query.limit) return out;
        }
    }
    return out;
}

std::string FoldRegistry::summary_json(size_t top_k) const {
    auto s = summarize(top_k);
    std::string out;
    out.reserve(4096);
    append_summary_body(out, s);
    // 丰富的守卫明细可下钻查询。仅逐条缩短热点尾部，计数、归因和报警保持完整。
    while (out.size()>8192) {
        auto *list=&s.top_unfolded_age;
        if (s.top_cpu.size()>list->size()) list=&s.top_cpu;
        if (s.top_substeps.size()>list->size()) list=&s.top_substeps;
        if (list->size()<=1) break;
        list->pop_back();
        out.clear();
        append_summary_body(out,s);
    }
    return out;
}

std::string FoldRegistry::events_json(uint64_t since_seq, size_t limit) const {
    uint64_t dropped = 0;
    const auto events = events_since(since_seq, limit, &dropped);
    std::string out;
    out.reserve(1024 + events.size() * 192);
    out += "{\"since_seq\":";
    append_json_u64(out, since_seq);
    out += ",\"dropped_events\":";
    append_json_u64(out, dropped);
    out += ",\"count\":";
    append_json_u64(out, events.size());
    out += ",\"events\":[";
    for (size_t i = 0; i < events.size(); ++i) {
        if (i) out.push_back(',');
        append_event_json(out, events[i]);
    }
    out += "]}";
    return out;
}

std::string FoldRegistry::unit_json(const std::string &scope_path) const {
    const auto unit = find_unit(scope_path);
    std::string out;
    out.reserve(1024);
    out += "{\"scope_path\":";
    append_json_escaped(out, scope_path);
    out += ",\"found\":";
    append_json_bool(out, unit.has_value());
    if (unit.has_value()) {
        out += ",\"unit\":";
        append_unit_compact(out, *unit, true);
    }
    std::vector<FoldTransitionEvent> recent;
    {
        std::lock_guard<std::mutex> lock(events_mutex_);
        for (size_t i = event_count_; i > 0 && recent.size() < 16; --i) {
            const auto &ev = events_ring_[(event_head_ + i - 1) % event_capacity_];
            if (ev.scope_path == scope_path) recent.push_back(ev);
        }
    }
    std::reverse(recent.begin(), recent.end());
    out += ",\"recent_events\":[";
    for (size_t i = 0; i < recent.size(); ++i) {
        if (i) out.push_back(',');
        append_event_json(out, recent[i]);
    }
    out += "]}";
    return out;
}

std::string FoldRegistry::query_units_json(const FoldUnitQuery &query) const {
    const auto units = query_units(query);
    std::string out;
    out.reserve(512 + units.size() * 256);
    out += "{\"count\":";
    append_json_u64(out, units.size());
    out += ",\"units\":[";
    for (size_t i = 0; i < units.size(); ++i) {
        if (i) out.push_back(',');
        append_unit_compact(out, units[i], true);
    }
    out += "]}";
    return out;
}

std::string FoldRegistry::full_report_json(size_t top_k, size_t event_limit) const {
    const auto summary = summarize(top_k);
    uint64_t dropped = 0;
    const auto events = events_since(0, event_limit, &dropped);
    const auto units = query_units(FoldUnitQuery{{}, std::nullopt, {}, false, {}, {}, 256});

    std::string out;
    out.reserve(8192);
    out += "{\"summary\":";
    append_summary_body(out, summary);
    out += ",\"events\":{\"dropped_events\":";
    append_json_u64(out, dropped);
    out += ",\"count\":";
    append_json_u64(out, events.size());
    out += ",\"items\":[";
    for (size_t i = 0; i < events.size(); ++i) {
        if (i) out.push_back(',');
        append_event_json(out, events[i]);
    }
    out += "]},\"units\":[";
    for (size_t i = 0; i < units.size(); ++i) {
        if (i) out.push_back(',');
        append_unit_compact(out, units[i], true);
    }
    out += "]}";
    return out;
}

} // namespace sim
