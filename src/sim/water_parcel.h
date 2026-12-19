#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sim {

struct SoluteHandle {
    uint32_t raw = 0;

    static constexpr SoluteHandle pure() noexcept { return {}; }
    constexpr explicit operator bool() const noexcept { return raw != 0; }
    constexpr bool operator==(SoluteHandle other) const noexcept { return raw == other.raw; }
    constexpr bool operator!=(SoluteHandle other) const noexcept { return !(*this == other); }
};

constexpr double default_water_temp_c = 15.0;

struct WaterParcel {
    double volume_m3 = 0.0;
    double enthalpy_m3_c = 0.0;
    double sediment_m3 = 0.0;
    SoluteHandle solutes{};

    static WaterParcel from_volume(double volume_m3, double temp_c = default_water_temp_c,
            double sediment_m3 = 0.0, SoluteHandle solutes = {}) noexcept {
        if (!(volume_m3 > 0.0) || !std::isfinite(volume_m3)) return {};
        return {volume_m3, volume_m3 * temp_c, std::min(volume_m3, std::max(0.0, sediment_m3)), solutes};
    }

    double temp_c(double fallback_temp_c = default_water_temp_c) const noexcept {
        return volume_m3 > 1e-12 ? enthalpy_m3_c / volume_m3 : fallback_temp_c;
    }

    double turbidity() const noexcept {
        if (!(sediment_m3 > 0.0 && volume_m3 > 1e-12)) return 0.0;
        const double ratio = std::min(1.0, sediment_m3 / volume_m3);
        return 2.0 * ratio / (1.0 + ratio);
    }

    static WaterParcel mix(const WaterParcel &a, const WaterParcel &b) noexcept {
        // S4 接入稀疏溶质表后合并组分。暂取最小非零句柄，保证交换顺序不影响结果。
        const auto handle = !a.solutes || (b.solutes && b.solutes.raw < a.solutes.raw) ? b.solutes : a.solutes;
        return {a.volume_m3 + b.volume_m3, a.enthalpy_m3_c + b.enthalpy_m3_c,
                a.sediment_m3 + b.sediment_m3, handle};
    }

    void merge(const WaterParcel &other) noexcept { *this = mix(*this, other); }

    WaterParcel split(double take_volume_m3) noexcept {
        if (!(take_volume_m3 > 0.0 && volume_m3 > 0.0) || !std::isfinite(take_volume_m3)) return {};
        if (take_volume_m3 >= volume_m3) {
            const auto all = *this;
            *this = {};
            return all;
        }
        const double f = take_volume_m3 / volume_m3;
        const WaterParcel taken{take_volume_m3, enthalpy_m3_c * f, sediment_m3 * f, solutes};
        volume_m3 -= taken.volume_m3;
        enthalpy_m3_c -= taken.enthalpy_m3_c;
        sediment_m3 -= taken.sediment_m3;
        return taken;
    }
};

struct WaterFlux {
    double flow_m3s = 0.0;
    double enthalpy_rate_m3_c_s = 0.0;
    double sediment_m3s = 0.0;
    SoluteHandle solutes{};

    static WaterFlux from_flow(double flow_m3s, double temp_c = default_water_temp_c,
            double sediment_m3s = 0.0, SoluteHandle solutes = {}) noexcept {
        const auto p = WaterParcel::from_volume(flow_m3s, temp_c, sediment_m3s, solutes);
        return {p.volume_m3, p.enthalpy_m3_c, p.sediment_m3, p.solutes};
    }

    WaterParcel integrate(double dt_s) const noexcept {
        if (!(dt_s > 0.0) || !std::isfinite(dt_s)) return {};
        return {flow_m3s * dt_s, enthalpy_rate_m3_c_s * dt_s, sediment_m3s * dt_s, solutes};
    }

    double temp_c(double fallback_temp_c = default_water_temp_c) const noexcept {
        return integrate(1.0).temp_c(fallback_temp_c);
    }
    double turbidity() const noexcept { return integrate(1.0).turbidity(); }
};

} // namespace sim
