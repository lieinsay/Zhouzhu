#include "kernel/world_kernel_node.h"

#include <godot_cpp/core/class_db.hpp>

#include "human/shared/focus_window.h"

namespace godot {

namespace {

std::string to_std_utf8(const String &s) {
    const CharString cs = s.utf8();
    return std::string(cs.get_data(), static_cast<size_t>(cs.length()));
}

String from_std_utf8(const std::string &s) {
    return String::utf8(s.c_str(), static_cast<int64_t>(s.size()));
}

} // namespace

WorldKernelNode::WorldKernelNode() :
        kernel_(std::make_unique<zhouzhu::kernel::WorldKernel>(pending_config_)) {}

void WorldKernelNode::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_module_enabled", "module_id", "enabled"), &WorldKernelNode::set_module_enabled);
    ClassDB::bind_method(D_METHOD("configure_and_boot", "base_mode", "module_flags", "seed", "group_node", "pack_dir", "config_tsv_path"),
                         &WorldKernelNode::configure_and_boot,
                         DEFVAL(42), DEFVAL(6068),
                         DEFVAL(String("game/planet/seed42/groups/6068")),
                         DEFVAL(String("game/planet/seed42/config.tsv")));
    ClassDB::bind_method(D_METHOD("is_booted"), &WorldKernelNode::is_booted);
    ClassDB::bind_method(D_METHOD("get_last_error"), &WorldKernelNode::get_last_error);
    ClassDB::bind_method(D_METHOD("get_dependency_matrix_json"), &WorldKernelNode::get_dependency_matrix_json);
    ClassDB::bind_method(D_METHOD("get_dependency_graph_mermaid"), &WorldKernelNode::get_dependency_graph_mermaid);
    ClassDB::bind_method(D_METHOD("inspect_point_json", "x_m", "z_m"), &WorldKernelNode::inspect_point_json);
    ClassDB::bind_method(D_METHOD("get_combined_profile_json", "x0", "z0", "x1", "z1", "samples"),
                         &WorldKernelNode::get_combined_profile_json, DEFVAL(128));
    ClassDB::bind_method(D_METHOD("get_fold_summary_json"), &WorldKernelNode::get_fold_summary_json);
    ClassDB::bind_method(D_METHOD("get_fold_events_json", "since_seq", "limit"),
                         &WorldKernelNode::get_fold_events_json, DEFVAL(0), DEFVAL(128));
    ClassDB::bind_method(D_METHOD("run_shadow_parity_json", "duration_s", "is_raining"),
                         &WorldKernelNode::run_shadow_parity_json, DEFVAL(2000.0), DEFVAL(true));
    ClassDB::bind_method(D_METHOD("step_world", "dt_s", "focus_x", "focus_y", "focus_z", "has_focus"),
                         &WorldKernelNode::step_world, DEFVAL(0.0), DEFVAL(0.0), DEFVAL(0.0), DEFVAL(false));
}

void WorldKernelNode::set_module_enabled(const String &p_module_id, bool p_enabled) {
    pending_config_.modules.set_enabled(to_std_utf8(p_module_id), p_enabled);
    if (kernel_) {
        kernel_->set_config(pending_config_);
    }
}

bool WorldKernelNode::configure_and_boot(const String &p_base_mode, const Dictionary &p_module_flags,
                                         int64_t p_seed, int64_t p_group_node,
                                         const String &p_pack_dir, const String &p_config_tsv_path) {
    zhouzhu::kernel::WorldBaseMode mode = pending_config_.base_mode;
    zhouzhu::kernel::parse_world_base_mode(to_std_utf8(p_base_mode), mode);
    pending_config_.base_mode = mode;
    pending_config_.seed = static_cast<uint64_t>(p_seed);
    pending_config_.group_node = p_group_node;
    pending_config_.pack_dir = to_std_utf8(p_pack_dir);
    pending_config_.config_tsv_path = to_std_utf8(p_config_tsv_path);

    const Array keys = p_module_flags.keys();
    for (int64_t i = 0; i < keys.size(); ++i) {
        const Variant k = keys[i];
        pending_config_.modules.set_enabled(to_std_utf8(String(k)), bool(p_module_flags[k]));
    }

    kernel_->set_config(pending_config_);
    std::string err;
    return kernel_->assemble_and_boot(err);
}

bool WorldKernelNode::is_booted() const {
    return kernel_ && kernel_->is_booted();
}

String WorldKernelNode::get_last_error() const {
    return kernel_ ? from_std_utf8(kernel_->last_error()) : String();
}

String WorldKernelNode::get_dependency_matrix_json() const {
    return kernel_ ? from_std_utf8(kernel_->export_dependency_matrix_json()) : String("{}");
}

String WorldKernelNode::get_dependency_graph_mermaid() const {
    return kernel_ ? from_std_utf8(kernel_->export_dependency_graph_mermaid()) : String();
}

String WorldKernelNode::inspect_point_json(double p_x_m, double p_z_m) const {
    return kernel_ ? from_std_utf8(kernel_->inspect_point_json(p_x_m, p_z_m)) : String("{}");
}

String WorldKernelNode::get_combined_profile_json(double p_x0, double p_z0, double p_x1, double p_z1, int p_samples) const {
    return kernel_ ? from_std_utf8(kernel_->combined_profile_json(p_x0, p_z0, p_x1, p_z1, p_samples)) : String("{}");
}

String WorldKernelNode::get_fold_summary_json() const {
    return kernel_ ? from_std_utf8(kernel_->fold_summary_json()) : String("{}");
}

String WorldKernelNode::get_fold_events_json(int64_t p_since_seq, int64_t p_limit) const {
    return kernel_ ? from_std_utf8(kernel_->fold_events_json(
            static_cast<uint64_t>(p_since_seq > 0 ? p_since_seq : 0),
            static_cast<size_t>(p_limit > 0 ? p_limit : 64))) : String("[]");
}

String WorldKernelNode::run_shadow_parity_json(double p_duration_s, bool p_is_raining) const {
    return kernel_ ? from_std_utf8(kernel_->shadow_parity_json(p_duration_s, p_is_raining)) : String("{}");
}

void WorldKernelNode::step_world(double p_dt_s, double p_focus_x, double p_focus_y, double p_focus_z, bool p_has_focus) {
    if (!kernel_) {
        return;
    }
    human::FocusWindows focus;
    if (p_has_focus) {
        human::FocusWindow w;
        w.viewer_id = 1;
        w.x = p_focus_x;
        w.y = p_focus_y;
        w.z = p_focus_z;
        w.ground_y = p_focus_y;
        w.grounded = true;
        focus.push_back(w);
    }
    kernel_->step_world(p_dt_s, focus);
}

} // namespace godot
