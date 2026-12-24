#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace zhouzhu::kernel {

// 垂直大气与浮层零点结构参数（纯 C++17，零 godot_cpp 头文件）
// 高度一律相对零点（气压约 1 atm 的浮层基准），往上为正（米）；零点以下气温取零点处气温（云盖逆温层）。
struct VerticalAtmosphereSpec {
    bool present = false;
    double datum_pressure_atm = 1.0;
    double scale_height_km = 8.0;
    double o2_fraction = 0.2095;
    double sea_level_m = -6800.0;
    double cloud_base_m = -6200.0;
    double cloud_top_m = -5000.0;
    double keel_gap_m = 1000.0;
    double keel_floor_m = -4000.0;
    double sea_pressure_atm = 0.0;
    double sea_o2_atm = 0.0;
    double lapse_c_per_km = 6.0;

    double pressure_atm(double z_m) const noexcept {
        if (!(scale_height_km > 0.0) || !(datum_pressure_atm > 0.0)) {
            return datum_pressure_atm;
        }
        return datum_pressure_atm * std::exp(-z_m / (1000.0 * scale_height_km));
    }

    double o2_pressure_atm(double z_m) const noexcept {
        return o2_fraction * pressure_atm(z_m);
    }

    double temperature_at_elevation_c(double datum_temp_c, double elevation_m) const noexcept {
        return datum_temp_c - lapse_c_per_km * (std::max(0.0, elevation_m) / 1000.0);
    }
};

// 单个岛群的行星级气候摘要（零点口径与台面口径明确分离）
struct GroupClimateSummary {
    int64_t group_node = -1;
    double lat_deg = 0.0;
    double lon_deg = 0.0;
    double height_m = 0.0;                  // 主岛台面高（零点以上，m）
    double land_area_km2 = 0.0;             // 岛群陆地面积（km²）
    double main_area_km2 = 0.0;             // 主岛面积（km²）
    double precip_rel = 0.0;                // 年相对降水（P98 归一）
    double precip_mm = 0.0;                 // 年降水（mm，线性换算）
    double precip_eff_mm = 0.0;             // 有效雨（mm，按零点季温生长季折算）
    std::array<double, 4> precip_share{ 0.25, 0.25, 0.25, 0.25 }; // 四季降水份额（和为 1）
    double temp_datum_c = 0.0;              // 零点年均温（°C）
    double season_range_datum_c = 0.0;      // 零点全年温差（°C）
    double temp_surface_c = 0.0;            // 台面年均温（°C）
    double season_range_surface_c = 0.0;    // 台面全年温差（°C）
    double storm = 0.0;                     // 风暴强度（0..1）
    double catchment_m3_year = 0.0;          // v2 岛群毛集水潜力，未扣损失
    bool natural_v2 = false;                 // 下列旧摘要只在历史配置中有效
    double window = 0.0;                    // 航行窗口比例（0..1）
    double arable_frac_eff = 0.0;           // 降水线后可耕率
    bool has_river = false;
};

// 逐日天气瞬时采样结果
// 坐标约定：wind_x 为向东分量（+X），wind_z 为向南分量（+Z），wind_from_deg 为气象来向（0°=北风吹向南 +Z，90°=东风吹向西 -X）。
struct DailyWeatherSample {
    bool valid = false;
    int32_t calendar_day = 0;               // 自第 0 年第 0 日起的连续历日（支持负年前期天气）
    int32_t year = 0;
    int32_t day_of_year = 0;
    int32_t season = 0;
    int32_t month = 0;
    int32_t day_of_month = 0;
    int8_t weather_type = 0;                // 0 晴 / 1 多云 / 2 雨 / 3 大雨 / 4 云雾 / 5 风暴 / 6 雪 / 7 大雪 / 8 暴雪
    double precip_mm = 0.0;                 // 当日总降水量（mm）
    double rain_intensity_mm_h = 0.0;       // 当日瞬时雨强（mm/h，连续两段梯形重构，日积分等于 precip_mm）
    bool is_raining = false;                // 瞬时液态降水标志（雨雪按 elevation_m 处气温判定）
    double ref_temp_c = 0.0;                // 岛群参考气温（主岛台面 height_m 处，°C）
    double temp_c = 0.0;                    // 给定 elevation_m 处气温（°C）
    double snow_fraction = 0.0;             // 0.0=纯液态雨，1.0=纯雪
    double wind_x = 0.0;                    // 东西向风速（m/s，东正）
    double wind_z = 0.0;                    // 南北向风速（m/s，南正）
    double wind_speed_ms = 0.0;             // 风速标量（m/s）
    double wind_from_deg = 0.0;             // 来向（度，0=北，90=东）
    bool sailable = false;
};

// 行星与气候服务对外导出的只读抽象契约（CONTRACT_CLIMATE_FORCING，零 godot_cpp 头文件）
class IClimateForcingView {
public:
    virtual ~IClimateForcingView() = default;

    virtual double year_days() const = 0;
    virtual double day_seconds() const = 0;
    virtual int seasons() const = 0;
    virtual VerticalAtmosphereSpec vertical_atmosphere() const = 0;
    virtual size_t group_count() const = 0;

    virtual bool query_group_summary(int64_t group_node, GroupClimateSummary &r_out) const = 0;
    virtual bool sample_daily_weather(int64_t group_node, int32_t calendar_day, double time_of_day_01,
                                      double elevation_m, DailyWeatherSample &r_out) const = 0;
};

} // namespace zhouzhu::kernel
