#pragma once

#include "water_parcel.h"

namespace sim {

// 接受步的有向水力交换。符号取流入求解区为正，动量通量含水静压修正，单位除以水密度。
struct FluxPort {
    double head_m=0, volume_m3=0;
    double normal_m4_s=0, tangent_m4_s=0;
};

struct FluxProposal {
    uint32_t consumer_id = 0;
    int32_t priority = 0;
    WaterParcel requested{};
};

struct FluxAllocation {
    uint32_t consumer_id = 0;
    WaterParcel granted{};
};

struct PowerTransfer {
    double power_w = 0.0;
    double accumulated_work_j = 0.0;
    double duration_s = 0.0;

    double mean_power_w() const noexcept {
        return duration_s > 0.0 ? accumulated_work_j / duration_s : power_w;
    }
};

struct SignalValue {
    double value = 0.0;
    uint64_t revision = 0;
};

struct ActuatorRamp {
    double current = 0.0;
    double target = 0.0;
    double tau_s = 0.5;

    double advance(double dt_s) noexcept {
        if (!(dt_s > 0.0) || !std::isfinite(dt_s)) return current;
        if (tau_s <= 0.0) current = target;
        else current += (target - current) * -std::expm1(-dt_s / tau_s);
        return current;
    }
};

struct SpatialLoad {
    double bed_shear_pa = 0.0;
    double dynamic_pressure_pa = 0.0;
    double water_depth_m = 0.0;
    uint64_t bed_version = 0;
    bool support_lost = false;
    double impulse_x_ns=0, impulse_y_ns=0, impulse_z_ns=0; // 水传给接收者的冲量
    double impact_power_w=0, contact_s=0;
};

struct FieldGuard {
    int32_t tile_x = 0;
    int32_t tile_z = 0;
    double threshold = 0.0;
    uint32_t target_id = 0;

    bool triggered(double value) const noexcept { return value >= threshold; }
};

} // namespace sim
