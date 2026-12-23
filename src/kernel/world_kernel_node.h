#pragma once

#include <cstdint>
#include <memory>

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/string.hpp>

#include "kernel/world_kernel.h"

namespace godot {

// 极薄 Godot 表现层只读挂载桥（证明游戏本体仅做渲染表现外壳，全部世界权威逻辑位于纯 C++17 WorldKernel）。
class WorldKernelNode : public Node {
    GDCLASS(WorldKernelNode, Node)

    zhouzhu::kernel::WorldKernelConfig pending_config_;
    std::unique_ptr<zhouzhu::kernel::WorldKernel> kernel_;

protected:
    static void _bind_methods();

public:
    WorldKernelNode();
    ~WorldKernelNode() override = default;

    void set_module_enabled(const String &p_module_id, bool p_enabled);
    bool configure_and_boot(const String &p_base_mode, const Dictionary &p_module_flags,
                            int64_t p_seed = 42, int64_t p_group_node = 6068,
                            const String &p_pack_dir = "game/planet/seed42/groups/6068",
                            const String &p_config_tsv_path = "game/planet/seed42/config.tsv");
    bool is_booted() const;
    String get_last_error() const;

    String get_dependency_matrix_json() const;
    String get_dependency_graph_mermaid() const;
    String inspect_point_json(double p_x_m, double p_z_m) const;
    String get_combined_profile_json(double p_x0, double p_z0, double p_x1, double p_z1, int p_samples = 128) const;
    String get_fold_summary_json() const;
    String get_fold_events_json(int64_t p_since_seq = 0, int64_t p_limit = 128) const;
    String run_shadow_parity_json(double p_duration_s = 2000.0, bool p_is_raining = true) const;
    void step_world(double p_dt_s, double p_focus_x = 0.0, double p_focus_y = 0.0,
                    double p_focus_z = 0.0, bool p_has_focus = false);

    zhouzhu::kernel::WorldKernel &core() noexcept { return *kernel_; }
    const zhouzhu::kernel::WorldKernel &core() const noexcept { return *kernel_; }
};

} // namespace godot
