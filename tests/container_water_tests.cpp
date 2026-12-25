#include "liquid_water/container/island_adapter.h"
#include "liquid_water/container/solver.h"
#include "liquid_water/container/state_codec.h"
#include "liquid_water/container/types.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace zhouzhu::liquid_water::container;

namespace {

constexpr double kTenYearsSec = 10.0 * kSecPerYear;
constexpr double kWeatherSegSec = 6.0 * kSecPerHour;
constexpr int kTotalWeatherSegs = static_cast<int>(kTenYearsSec / kWeatherSegSec); // 14,600
constexpr double kWaterfallDelaySec = 10.1;

int g_failures = 0;

void check_impl(bool cond, const char *expr, int line, const std::string &msg = "") {
    if (!cond) {
        ++g_failures;
        std::cerr << "[FAIL] line " << line << ": " << expr;
        if (!msg.empty()) std::cerr << " | " << msg;
        std::cerr << "\n";
    }
}

#define CHECK(cond, ...) check_impl((cond), #cond, __LINE__, ##__VA_ARGS__)

struct DiffReport {
    double max_vol_abs = 0.0;
    double max_vol_rel = 0.0;
    std::string worst_container;
    double max_sill_diff = 0.0;
    double max_event_dt = 0.0;
    double max_inflight_diff = 0.0;
    bool event_seq_match = true;
    size_t events_a = 0;
    size_t events_b = 0;
    std::string first_event_mismatch;
};

DiffReport compare_states(const GraphDef &g, const WorldState &a, const WorldState &b) {
    DiffReport r;
    for (size_t i = 0; i < a.volumes_m3.size(); ++i) {
        const double ad = std::abs(a.volumes_m3[i] - b.volumes_m3[i]);
        const double sc = std::max({1.0, std::abs(a.volumes_m3[i]), std::abs(b.volumes_m3[i])});
        const double rd = ad / sc;
        if (ad > r.max_vol_abs) {
            r.max_vol_abs = ad;
            r.worst_container = g.containers[i].name;
        }
        if (rd > r.max_vol_rel) r.max_vol_rel = rd;
    }
    for (size_t e = 0; e < a.doors.size(); ++e) {
        r.max_sill_diff = std::max(r.max_sill_diff, std::abs(a.doors[e].sill_m - b.doors[e].sill_m));
        r.max_inflight_diff = std::max(r.max_inflight_diff, std::abs(a.waterfall_inflight_m3[e] - b.waterfall_inflight_m3[e]));
    }
    r.events_a = a.events.size();
    r.events_b = b.events.size();
    if (a.events.size() != b.events.size()) {
        r.event_seq_match = false;
        r.first_event_mismatch = "count " + std::to_string(a.events.size()) + " vs " + std::to_string(b.events.size());
    } else {
        for (size_t k = 0; k < a.events.size(); ++k) {
            if (a.events[k].kind != b.events[k].kind ||
                    a.events[k].subject_id != b.events[k].subject_id ||
                    a.events[k].sub_id != b.events[k].sub_id) {
                r.event_seq_match = false;
                r.first_event_mismatch = "idx " + std::to_string(k) + ": " +
                        event_kind_name(a.events[k].kind) + " vs " + event_kind_name(b.events[k].kind);
                break;
            }
            r.max_event_dt = std::max(r.max_event_dt, std::abs(a.events[k].t_s - b.events[k].t_s));
        }
    }
    return r;
}

bool states_bit_exact(const WorldState &a, const WorldState &b) {
    if (a.t_s != b.t_s || a.volumes_m3 != b.volumes_m3 || a.evap_factors != b.evap_factors ||
            a.point_sources_m3s != b.point_sources_m3s) return false;
    if (a.threshold_active != b.threshold_active) return false;
    if (a.waterfall_inflight_m3 != b.waterfall_inflight_m3) return false;
    if (a.total_rain_in_m3 != b.total_rain_in_m3 || a.total_external_in_m3 != b.total_external_in_m3 ||
            a.total_point_in_m3 != b.total_point_in_m3 ||
            a.total_evap_out_m3 != b.total_evap_out_m3 || a.total_deep_seep_out_m3 != b.total_deep_seep_out_m3 ||
            a.total_point_out_m3 != b.total_point_out_m3 ||
            a.total_cliff_in_m3 != b.total_cliff_in_m3 || a.total_waterfall_landed_m3 != b.total_waterfall_landed_m3 ||
            a.total_island_export_m3 != b.total_island_export_m3) return false;
    if (a.doors.size() != b.doors.size() || a.events.size() != b.events.size()) return false;
    for (size_t e = 0; e < a.doors.size(); ++e) {
        if (a.doors[e].sill_m != b.doors[e].sill_m || a.doors[e].conductance != b.doors[e].conductance ||
                a.doors[e].breached != b.doors[e].breached || a.doors[e].eroding != b.doors[e].eroding) return false;
    }
    for (size_t k = 0; k < a.events.size(); ++k) {
        if (a.events[k].t_s != b.events[k].t_s || a.events[k].kind != b.events[k].kind ||
                a.events[k].subject_id != b.events[k].subject_id || a.events[k].sub_id != b.events[k].sub_id ||
                a.events[k].detail != b.events[k].detail) return false;
    }
    return true;
}

std::vector<WeatherSegment> generate_10yr_weather(uint64_t seed = 424242ULL) {
    std::vector<WeatherSegment> w(kTotalWeatherSegs);
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> u01(0.0, 1.0);
    for (int s = 0; s < kTotalWeatherSegs; ++s) {
        const double t0 = s * kWeatherSegSec;
        const double day = t0 / kSecPerDay;
        const int year = static_cast<int>(day / kDaysPerYear);
        const double doy = std::fmod(day, kDaysPerYear);

        const double season = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * (doy - 30.0) / kDaysPerYear);
        const double base_rain_mm_hr = 0.15 + 1.8 * std::pow(season, 2.2);
        const double r = u01(rng);
        double rain_mm_hr = (r < 0.45) ? 0.0 : base_rain_mm_hr * (0.4 + 1.8 * u01(rng));
        double evap_mm_day = std::round(2.0 + 4.0 * (1.0 - 0.5 * season));

        if (year == 6 && doy < 260.0) {
            rain_mm_hr *= 0.05;
            evap_mm_day = 9.0;
        }
        double twin_rain_mm_hr = rain_mm_hr;
        if (year == 0 && doy >= 120.0 && doy < 122.0) {
            twin_rain_mm_hr = 35.0;
            rain_mm_hr = 0.0;
        }
        if (year == 2 && doy >= 195.0 && doy < 195.75) {
            rain_mm_hr = 68.0;
            twin_rain_mm_hr = 55.0;
        }
        if (year == 4 && doy >= 205.0 && doy < 205.5) {
            rain_mm_hr = 38.0;
            twin_rain_mm_hr = 38.0;
        }
        if (year == 7 && doy >= 188.0 && doy < 188.75) {
            rain_mm_hr = 72.0;
            twin_rain_mm_hr = 60.0;
        }
        if (year == 9 && doy >= 170.0 && doy < 170.5) {
            rain_mm_hr = 42.0;
            twin_rain_mm_hr = 42.0;
        }

        w[s].t0_s = t0;
        w[s].t1_s = t0 + kWeatherSegSec;
        w[s].evap_rate_ms = (evap_mm_day * 1e-3) / kSecPerDay;
        w[s].rain_rates_ms = {
            (rain_mm_hr * 1e-3) / kSecPerHour,
            (twin_rain_mm_hr * 1e-3) / kSecPerHour
        };
    }
    return w;
}

struct ComplexIslandBundle {
    GraphDef graph;
    std::vector<ActionDef> actions;
    std::vector<double> init_volumes;
    int32_t idx_upper = -1;
    int32_t idx_reservoir = -1;
    int32_t idx_farm = -1;
    int32_t idx_bypass = -1;
    int32_t idx_village = -1;
    int32_t idx_bucket = -1;
    int32_t idx_splash = -1;
    int32_t idx_downhill = -1;
    int32_t door_main_dam = -1;
    int32_t door_cliff_main = -1;
    int32_t door_bypass_gate = -1;
    int32_t door_ir_gate = -1;
};

ComplexIslandBundle build_complex_island(bool stone_dam, bool dig_bypass,
        bool stone_irrigation_canal, bool mid_run_rebuild) {
    ComplexIslandBundle b;
    auto add_c = [&](ContainerDef c) -> int32_t {
        const int32_t id = static_cast<int32_t>(b.graph.containers.size());
        b.graph.containers.push_back(std::move(c));
        return id;
    };
    auto add_d = [&](DoorDef d) -> int32_t {
        const int32_t id = static_cast<int32_t>(b.graph.doors.size());
        b.graph.doors.push_back(std::move(d));
        return id;
    };

    const int32_t c_hill = add_c({"HillCatchment",
            {{0, 60, 0, 0}, {80000, 62, 200000, 200000}, {400000, 68, 500000, 500000}, {2000000, 80, 500000, 500000}},
            2.0e6, 0.35, 1.5e-7, -1, 0, {}});
    const int32_t c_upper = add_c({"UpperLake",
            {{0, 44, 0, 0}, {150000, 48, 45000, 45000}, {300000, 50.5, 65000, 65000}, {1200000, 58, 120000, 120000}},
            80000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_tcanal = add_c({"TwinCanal",
            {{0, 47.5, 0, 0}, {4000, 49.5, 2000, 2000}, {30000, 58, 3500, 3500}},
            2000, 1.0, 0.0, -1, 0, {}});
    const int32_t c_twin = add_c({"TwinLake",
            {{0, 45, 0, 0}, {100000, 48, 35000, 35000}, {220000, 50.5, 50000, 50000}, {900000, 58, 90000, 90000}},
            250000, 1.0, 2e-8, -1, 1, {}});
    const int32_t c_r1a = add_c({"River1_SegA",
            {{0, 40, 0, 0}, {8000, 41, 8000, 8000}, {60000, 44.5, 16000, 16000}, {400000, 52, 25000, 25000}},
            12000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_r1b = add_c({"River1_SegB",
            {{0, 34, 0, 0}, {8000, 35, 8000, 8000}, {60000, 38.5, 16000, 16000}, {400000, 46, 25000, 25000}},
            12000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_r1c = add_c({"River1_SegC",
            {{0, 28, 0, 0}, {8000, 29, 8000, 8000}, {60000, 32.5, 16000, 16000}, {400000, 40, 25000, 25000}},
            12000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_res = add_c({"DamReservoir",
            {{0, 18, 0, 0}, {80000, 21.5, 30000, 30000}, {220000, 24.5, 55000, 55000},
             {340000, 26.5, 70000, 70000}, {1200000, 34, 120000, 120000}},
            60000, 1.0, 1e-8, -1, 0, {}});
    const int32_t c_fsoil = add_c({"FarmSoil",
            {{0, 12, 0, 0}, {50000, 15, 20000, 20000}, {300000, 20, 20000, 20000}},
            0, 0.2, 4e-7, -1, 0, {}});
    const int32_t c_ircan = add_c({"IrrigationCanal",
            {{0, 21, 0, 0}, {1500, 22, 1500, 2500}, {15000, 25, 2500, 4000}},
            1500, 1.0, stone_irrigation_canal ? 0.0 : 8e-5, c_fsoil, 0, {}});
    const int32_t c_farm = add_c({"HighlandFarm",
            {{0, 19, 0, 0}, {5000, 19.5, 10000, 10000}, {40000, 21, 25000, 25000}},
            20000, 1.0, 2e-6, c_fsoil, 0, {}});
    const int32_t c_bypass = add_c({"FloodBypassCanal",
            {{0, 15, 0, 0}, {12000, 17, 6000, 6000}, {120000, 23, 12000, 12000}},
            0, 1.0, 0.0, -1, 0,
            {{"bypass_active", 0, 0.0, true, false}}});
    const int32_t c_lowr = add_c({"LowerRiver",
            {{0, 10, 0, 0}, {24000, 12, 12000, 12000}, {42000, 13, 18000, 18000},
             {180000, 16.5, 40000, 40000}, {1000000, 24, 80000, 80000}},
            15000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_vsoil = add_c({"VillageSoil",
            {{0, 8, 0, 0}, {80000, 10, 30000, 30000}, {400000, 14, 30000, 30000}},
            0, 0.2, 5e-7, -1, 0, {}});
    // 村子淹水/退干事件直接绑定在几何折点 1（50 m^3），零 +1e-4 经验偏移！
    const int32_t c_village = add_c({"VillagePlain",
            {{0, 11.2, 0, 0}, {50, 11.205, 12000, 12000}, {15000, 12.2, 25000, 25000},
             {55000, 13.0, 50000, 50000}, {400000, 17.0, 100000, 100000}},
            0, 1.0, 1.2e-5, c_vsoil, 0,
            {{"village_flood", 1, 0.0, true, true}}});
    const int32_t c_bucket = add_c({"PlayerBucket",
            {{0, 100.0, 0.05, 0.0}, {0.02, 100.4, 0.05, 0.0}, {0.05, 101.0, 0.05, 0.0}},
            0, 1.0, 0.0, -1, 0, {}});
    const int32_t c_gsoil = add_c({"GroundSoil",
            {{0, 15, 0, 0}, {100, 17, 10, 10}, {1000, 20, 10, 10}},
            0, 0.2, 5e-6, -1, 0, {}});
    const int32_t c_splash = add_c({"SplashGround",
            {{0, 20.0, 10, 10}, {0.05, 20.005, 10, 10}, {5.0, 20.5, 10, 10}},
            0, 1.0, 4e-5, c_gsoil, 0,
            {{"splash_wet", 0, 0.0, false, true}}});
    const int32_t c_downhill = add_c({"DownhillSlope",
            {{0, 18.0, 15, 15}, {2.0, 18.1, 20, 20}, {50.0, 19.0, 40, 40}},
            0, 1.0, 4e-5, c_gsoil, 0,
            {{"downhill_wet", 0, 0.0, true, true}}});

    add_d({"HillRunoff", c_hill, c_upper, 61.5, 6.5, false, false, 0.0});
    add_d({"Upper_TwinCanal", c_upper, c_tcanal, 48.0, 8.0, true, false, 0.0});
    add_d({"TwinCanal_TwinLake", c_tcanal, c_twin, 48.0, 8.0, true, false, 0.0});
    add_d({"UpperLakeOutlet", c_upper, c_r1a, 49.0, 4.5, false, false, 0.0});
    add_d({"River1_AB", c_r1a, c_r1b, 40.0, 6.0, false, false, 0.0});
    add_d({"River1_BC", c_r1b, c_r1c, 34.0, 6.0, false, false, 0.0});
    add_d({"River1_ToRes", c_r1c, c_res, 28.0, 6.0, false, false, 0.0});

    DoorDef dam;
    dam.name = stone_dam ? "StoneMainDam" : "EarthMainDam";
    dam.a = c_res;
    dam.b = c_lowr;
    dam.sill_m = 26.0;
    dam.conductance = 12.0;
    dam.erodible_boundary = true;
    dam.base_sill_m = 19.0;
    dam.max_conductance = 75.0;
    dam.pressure_limit_head_m = stone_dam ? 33.0 : 26.8;
    dam.erode_rate = stone_dam ? 0.0 : 0.004;
    dam.collapse_wear_frac = 0.30;
    const int32_t id_dam = add_d(dam);

    add_d({"DamBaseCulvert", c_res, c_lowr, 20.5, 1.4, false, false, 0.0});
    add_d({"DamSpillway", c_res, c_lowr, 24.5, 10.0, false, false, 0.0});
    const int32_t id_ir = add_d({"IrrigationGate", c_res, c_ircan, 19.5, 0.35, false, false, 0.0});
    add_d({"IrrigationOut", c_ircan, c_farm, 21.2, 1.5, false, false, 0.0});
    add_d({"FarmOverflow", c_farm, c_lowr, 20.5, 2.0, false, false, 0.0});
    const int32_t id_bypass = add_d({"FloodBypassGate", c_res, c_bypass, 23.8, dig_bypass ? 32.0 : 0.0, false, false, 0.0});
    add_d({"BypassToCliff", c_bypass, -1, 15.0, 35.0, false, true, kWaterfallDelaySec});
    add_d({"VillageLevee", c_lowr, c_village, 13.0, 28.0, true, false, 0.0});
    const int32_t id_cliff = add_d({"LowerRiverCliff", c_lowr, -1, 10.2, 12.0, false, true, kWaterfallDelaySec});
    add_d({"SplashOverflow", c_splash, c_downhill, 20.005, 0.8, false, false, 0.0});

    b.actions.push_back({10.0 * kSecPerDay, ActionKind::SetEvapFactor, c_bucket, -1, 0.0, 0.0, "cap_bucket"});
    b.actions.push_back({10.0 * kSecPerDay + 1.0, ActionKind::TransferVolume, c_upper, c_bucket, 0.020, 0.0, "scoop_20L"});
    b.actions.push_back({210.0 * kSecPerDay, ActionKind::SetEvapFactor, c_bucket, -1, 1.0, 0.0, "uncap_bucket"});
    b.actions.push_back({220.0 * kSecPerDay, ActionKind::TransferVolume, c_bucket, c_splash, 0.010, 0.0, "pour_10L"});
    b.actions.push_back({(365.0 + 50.0) * kSecPerDay, ActionKind::InjectExternalVolume, c_splash, -1, 0.500, 0.0, "dump_500L"});
    b.actions.push_back({(365.0 + 200.0) * kSecPerDay, ActionKind::SetDoorConductance, id_cliff, -1, 0.0, 0.0, "close_cliff"});
    b.actions.push_back({(365.0 + 200.0) * kSecPerDay + 30.0, ActionKind::SetDoorConductance, id_cliff, -1, 12.0, 0.0, "open_cliff"});
    b.actions.push_back({(6.0 * 365.0 + 60.0) * kSecPerDay, ActionKind::SetDoorConductance, id_ir, -1, 1.2, 0.0, "widen_ir_gate"});
    if (mid_run_rebuild) {
        b.actions.push_back({(4.0 * 365.0 + 10.0) * kSecPerDay, ActionKind::SetDoorBoundaryStub, id_dam, -1, 0.0, 33.0, "rebuild_stone_dam"});
        b.actions.push_back({(4.0 * 365.0 + 10.0) * kSecPerDay, ActionKind::SetDoorConductance, id_bypass, -1, 32.0, 0.0, "open_bypass"});
    }
    std::stable_sort(b.actions.begin(), b.actions.end(), [](const ActionDef &x, const ActionDef &y) {
        return x.t_s < y.t_s;
    });

    b.init_volumes.assign(b.graph.containers.size(), 0.0);
    b.init_volumes[c_hill] = 100000.0;
    b.init_volumes[c_upper] = 240000.0;
    b.init_volumes[c_tcanal] = 3500.0;
    b.init_volumes[c_twin] = 175000.0;
    b.init_volumes[c_r1a] = 10000.0;
    b.init_volumes[c_r1b] = 10000.0;
    b.init_volumes[c_r1c] = 10000.0;
    b.init_volumes[c_res] = 150000.0;
    b.init_volumes[c_farm] = 10000.0;
    b.init_volumes[c_lowr] = 20000.0;

    b.idx_upper = c_upper;
    b.idx_reservoir = c_res;
    b.idx_farm = c_farm;
    b.idx_bypass = c_bypass;
    b.idx_village = c_village;
    b.idx_bucket = c_bucket;
    b.idx_splash = c_splash;
    b.idx_downhill = c_downhill;
    b.door_main_dam = id_dam;
    b.door_cliff_main = id_cliff;
    b.door_bypass_gate = id_bypass;
    b.door_ir_gate = id_ir;
    return b;
}

void append_basin_to_graph(GraphDef &g, std::vector<double> &init_v,
        bool stone_dam, bool dig_bypass, bool stone_irrigation, double scale,
        int32_t &out_dam_door, int32_t &out_village_idx, int32_t &out_farm_idx) {
    const int32_t base_c = static_cast<int32_t>(g.containers.size());
    auto add_c = [&](ContainerDef c) -> int32_t {
        for (auto &k : c.knots) {
            k.volume_m3 *= scale;
            k.area_m2 *= scale;
            k.seep_area_m2 *= scale;
        }
        c.rain_area_m2 *= scale;
        if (c.seep_target >= 0) c.seep_target += base_c;
        const int32_t id = static_cast<int32_t>(g.containers.size());
        g.containers.push_back(std::move(c));
        return id;
    };
    auto add_d = [&](DoorDef d) -> int32_t {
        d.conductance *= scale;
        d.max_conductance *= scale;
        const int32_t id = static_cast<int32_t>(g.doors.size());
        g.doors.push_back(std::move(d));
        return id;
    };

    const int32_t c_hill   = add_c({"Hill",      {{0,60,0,0},{80000,62,2e5,2e5},{400000,68,5e5,5e5}}, 2.0e6, 0.35, 1.5e-7, -1, 0, {}});
    const int32_t c_upper  = add_c({"UpperLake", {{0,44,0,0},{150000,48,45000,45000},{300000,50.5,65000,65000},{1.2e6,58,1.2e5,1.2e5}}, 80000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_tcan   = add_c({"TwinCanal", {{0,47.5,0,0},{4000,49.5,2000,2000},{30000,58,3500,3500}}, 2000, 1.0, 0.0, -1, 0, {}});
    const int32_t c_twin   = add_c({"TwinLake",  {{0,45,0,0},{100000,48,35000,35000},{220000,50.5,50000,50000},{9e5,58,90000,90000}}, 250000, 1.0, 2e-8, -1, 1, {}});
    const int32_t c_trib1  = add_c({"TribHill",  {{0,55,0,0},{40000,57,1e5,1e5},{200000,63,2e5,2e5}}, 5.0e5, 0.35, 1.5e-7, -1, 0, {}});
    const int32_t c_trib2  = add_c({"TribCreek", {{0,41,0,0},{5000,42.5,4000,4000},{40000,47,8000,8000}}, 6000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_r1a    = add_c({"River1A",   {{0,40,0,0},{8000,41,8000,8000},{60000,44.5,16000,16000},{4e5,52,25000,25000}}, 12000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_r1b    = add_c({"River1B",   {{0,34,0,0},{8000,35,8000,8000},{60000,38.5,16000,16000},{4e5,46,25000,25000}}, 12000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_r1c    = add_c({"River1C",   {{0,28,0,0},{8000,29,8000,8000},{60000,32.5,16000,16000},{4e5,40,25000,25000}}, 12000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_res    = add_c({"Reservoir", {{0,18,0,0},{180000,21.5,45000,45000},{350000,24.5,65000,65000},{480000,26.5,80000,80000},{1.4e6,34,1.2e5,1.2e5}}, 60000, 1.0, 1e-8, -1, 0, {}});
    const int32_t c_fsoil  = add_c({"FarmSoil",  {{0,12,0,0},{50000,15,20000,20000},{300000,20,20000,20000}}, 0, 0.2, 4e-7, -1, 0, {}});
    const int32_t c_ircan1 = add_c({"IrrCanalA", {{0,20,0,0},{1500,21,2000,3000},{15000,24,3000,5000}}, 1500, 1.0, stone_irrigation ? 0.0 : 1.5e-4, c_fsoil - base_c, 0, {}});
    const int32_t c_ircan2 = add_c({"IrrCanalB", {{0,19.5,0,0},{1500,20.5,2000,3000},{15000,23.5,3000,5000}}, 1500, 1.0, stone_irrigation ? 0.0 : 1.5e-4, c_fsoil - base_c, 0, {}});
    const int32_t c_farm   = add_c({"Farm",      {{0,18,0,0},{5000,18.5,10000,10000},{40000,20,25000,25000}}, 20000, 1.0, 2e-6, c_fsoil - base_c, 0, {}});
    const int32_t c_byp    = add_c({"Bypass",    {{0,15,0,0},{12000,17,6000,6000},{120000,23,12000,12000}}, 0, 1.0, 0.0, -1, 0, {}});
    const int32_t c_low1   = add_c({"LowerRivA", {{0,10,0,0},{24000,12,12000,12000},{42000,13,18000,18000},{180000,16.5,40000,40000}}, 15000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_low2   = add_c({"LowerRivB", {{0,8,0,0},{20000,10,12000,12000},{150000,14,35000,35000}}, 12000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_vsoil  = add_c({"VillSoil",  {{0,8,0,0},{80000,10,30000,30000},{400000,14,30000,30000}}, 0, 0.2, 5e-7, -1, 0, {}});
    const int32_t c_vill   = add_c({"Village",   {{0,11.2,0,0},{50,11.205,12000,12000},{15000,12.2,25000,25000},{55000,13.0,50000,50000},{400000,17.0,1e5,1e5}}, 0, 1.0, 1.2e-5, c_vsoil - base_c, 0, {{"flood", 1, 0.0, true, true}}});
    const int32_t c_pond   = add_c({"SidePond",  {{0,14,0,0},{10000,15.5,6000,6000},{50000,18,12000,12000}}, 8000, 1.0, 5e-8, -1, 0, {}});

    add_d({"HillRunoff", c_hill, c_upper, 61.5, 6.5, false, false, 0.0});
    add_d({"TribRunoff", c_trib1, c_trib2, 56.5, 3.0, false, false, 0.0});
    add_d({"TribJoin", c_trib2, c_r1b, 41.2, 4.0, false, false, 0.0});
    add_d({"TwinA", c_upper, c_tcan, 48.0, 8.0, true, false, 0.0});
    add_d({"TwinB", c_tcan, c_twin, 48.0, 8.0, true, false, 0.0});
    add_d({"UpperOut", c_upper, c_r1a, 49.0, 4.5, false, false, 0.0});
    add_d({"R1AB", c_r1a, c_r1b, 40.0, 6.0, false, false, 0.0});
    add_d({"R1BC", c_r1b, c_r1c, 34.0, 6.0, false, false, 0.0});
    add_d({"R1Res", c_r1c, c_res, 28.0, 6.0, false, false, 0.0});

    DoorDef dam;
    dam.name = stone_dam ? "StoneDam" : "EarthDam";
    dam.a = c_res;
    dam.b = c_low1;
    dam.sill_m = 26.0;
    dam.conductance = 12.0;
    dam.erodible_boundary = true;
    dam.base_sill_m = 19.0;
    dam.max_conductance = 75.0;
    dam.pressure_limit_head_m = stone_dam ? 33.0 : 26.8;
    dam.erode_rate = stone_dam ? 0.0 : 0.004;
    dam.collapse_wear_frac = 0.30;
    out_dam_door = add_d(dam);

    add_d({"Culvert", c_res, c_low1, 20.5, 1.4, false, false, 0.0});
    add_d({"Spillway", c_res, c_low1, 24.5, 10.0, false, false, 0.0});
    add_d({"IrrGate", c_res, c_ircan1, 18.8, 0.55, false, false, 0.0});
    add_d({"IrrAB", c_ircan1, c_ircan2, 20.2, 2.0, false, false, 0.0});
    add_d({"IrrOut", c_ircan2, c_farm, 19.7, 2.0, false, false, 0.0});
    add_d({"FarmOut", c_farm, c_low2, 19.2, 2.0, false, false, 0.0});
    add_d({"BypassGate", c_res, c_byp, 23.8, dig_bypass ? 32.0 : 0.0, false, false, 0.0});
    add_d({"BypassCliff", c_byp, -1, 15.0, 35.0, false, false, 0.0});
    add_d({"Levee", c_low1, c_vill, 13.0, 28.0, true, false, 0.0});
    add_d({"LowAB", c_low1, c_low2, 10.2, 14.0, false, false, 0.0});
    add_d({"PondOut", c_pond, c_low2, 15.8, 2.0, false, false, 0.0});
    add_d({"CliffMain", c_low2, -1, 8.2, 14.0, false, false, 0.0});

    init_v.resize(g.containers.size(), 0.0);
    init_v[c_hill] = 100000 * scale;
    init_v[c_upper] = 240000 * scale;
    init_v[c_tcan] = 3500 * scale;
    init_v[c_twin] = 175000 * scale;
    init_v[c_trib1] = 45000 * scale;
    init_v[c_trib2] = 4000 * scale;
    init_v[c_r1a] = 10000 * scale;
    init_v[c_r1b] = 10000 * scale;
    init_v[c_r1c] = 10000 * scale;
    init_v[c_res] = 240000 * scale;
    init_v[c_farm] = 10000 * scale;
    init_v[c_low1] = 20000 * scale;
    init_v[c_low2] = 18000 * scale;
    init_v[c_pond] = 8000 * scale;
    out_village_idx = c_vill;
    out_farm_idx = c_farm;
}

void test_validation_and_codec() {
    std::cout << "[Test 1] Boundary Validation & Transactional Save/Load Codec\n";
    auto weather = generate_10yr_weather();
    std::string err;

    // 1. 空图拒绝
    GraphDef bad_empty;
    CHECK(ContainerWorld::try_create(bad_empty, weather, {}, err) == nullptr, err);

    // 2. 非递增折点拒绝
    GraphDef bad_knots;
    bad_knots.containers.push_back({"Bad", {{0, 10, 0, 0}, {0, 11, 1, 1}}, 0, 1, 0, -1, 0, {}});
    CHECK(ContainerWorld::try_create(bad_knots, weather, {}, err) == nullptr, err);

    // 3. 永动机水泵 lift_ratio >= 1.0 拒绝
    GraphDef bad_pump;
    bad_pump.containers.push_back({"Top", {{0, 20, 0, 0}, {100, 25, 20, 0}}, 0, 0, 0, -1, 0, {}});
    bad_pump.containers.push_back({"Bot", {{0, 0, 0, 0}, {100, 5, 20, 0}}, 0, 0, 0, -1, 0, {}});
    bad_pump.doors.push_back({"Chute", 0, 1, 20, 0.2, false, false, 0.0});
    bad_pump.return_edges.push_back({"Perpetual", 0, 1, 0, 1.0});
    CHECK(ContainerWorld::try_create(bad_pump, weather, {}, err) == nullptr, err);

    // 4. 事务式读档校验（CRC 损坏、魔数错、版本错、拓扑指纹错绝不破坏旧状态）
    auto b = build_complex_island(false, false, false, false);
    auto world = ContainerWorld::try_create(b.graph, weather, b.actions, err);
    CHECK(world != nullptr, err);
    WorldState st;
    CHECK(world->make_initial_state(b.init_volumes, st, err), err);
    std::string bytes = world->save_state(st);
    CHECK(!bytes.empty());

    WorldState sentinel = st;
    sentinel.t_s = 12345.0;
    sentinel.volumes_m3[0] = 777.0;

    std::string bad_crc = bytes;
    bad_crc.back() ^= 0x55;
    CHECK(!world->load_state(bad_crc, sentinel, err));
    CHECK(sentinel.t_s == 12345.0 && sentinel.volumes_m3[0] == 777.0, "CRC 失败不应污染旧状态");

    std::string bad_magic = bytes;
    bad_magic[0] = 'X';
    CHECK(!world->load_state(bad_magic, sentinel, err));
    CHECK(sentinel.t_s == 12345.0 && sentinel.volumes_m3[0] == 777.0);

    std::string bad_ver = bytes;
    bad_ver[4] = 99;
    CHECK(!world->load_state(bad_ver, sentinel, err));
    CHECK(sentinel.t_s == 12345.0 && sentinel.volumes_m3[0] == 777.0);

    std::string bad_schema = bytes;
    bad_schema[8] ^= 0x01;
    CHECK(!world->load_state(bad_schema, sentinel, err));
    CHECK(sentinel.t_s == 12345.0 && sentinel.volumes_m3[0] == 777.0);

    CHECK(world->load_state(bytes, sentinel, err), err);
    CHECK(sentinel.t_s == 0.0 && sentinel.volumes_m3[0] == b.init_volumes[0]);
    std::cout << "  PASS (save size=" << bytes.size() << " bytes)\n\n";
}

void test_ten_year_complex_island_and_30d_1s() {
    auto weather = generate_10yr_weather();
    std::string err;

    // [Test 2A] 30 天暴雨 + 溃坝窗：逐 1 秒真展开基准 vs 折叠快进
    {
        std::cout << "[Test 2A] 30-Day Storm & Breach: Brute-Force 1s vs Folded\n";
        auto b = build_complex_island(false, false, false, false);
        auto world = ContainerWorld::try_create(b.graph, weather, b.actions, err);
        CHECK(world != nullptr, err);
        const double t_start = (2.0 * 365.0 + 185.0) * kSecPerDay;
        const double t_end = (2.0 * 365.0 + 215.0) * kSecPerDay;

        WorldState prep;
        CHECK(world->make_initial_state(b.init_volumes, prep, err), err);
        AdvanceOptions opt_fold;
        opt_fold.folded = true;
        CHECK(world->advance_to(prep, t_start, opt_fold, err), err);

        WorldState ref1s = prep;
        AdvanceOptions opt_1s;
        opt_1s.folded = false;
        opt_1s.unfolded_dt_s = 1.0;
        world->reset_stats();
        const auto a0 = std::chrono::steady_clock::now();
        CHECK(world->advance_to(ref1s, t_end, opt_1s, err), err);
        const double ref_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a0).count();

        WorldState folded = prep;
        world->reset_stats();
        const auto b0 = std::chrono::steady_clock::now();
        CHECK(world->advance_to(folded, t_end, opt_fold, err), err);
        const double fold_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - b0).count();

        const auto diff = compare_states(b.graph, ref1s, folded);
        std::cout << "  1s Ref: " << ref_ms << " ms | Folded: " << fold_ms << " ms ("
                  << (ref_ms / std::max(fold_ms, 0.001)) << "x) | max_rel=" << std::scientific << diff.max_vol_rel
                  << " | sill_diff=" << diff.max_sill_diff << " m | events="
                  << (diff.event_seq_match ? "EXACT" : diff.first_event_mismatch)
                  << " (dt=" << diff.max_event_dt << " s)\n" << std::fixed;
        CHECK(folded.doors[b.door_main_dam].breached, "第 3 年土坝必须真溃坝");
        CHECK(diff.max_vol_rel < 1e-5, "30 天溃坝相对误差过大");
        CHECK(diff.max_sill_diff < 1e-9, "坝高差过大");
        CHECK(diff.event_seq_match, "30 天溃坝事件序列不一致: " + diff.first_event_mismatch);
        CHECK(diff.max_event_dt < 1.5, "30 天溃坝事件时差过大");
    }

    // [Test 2B] 完整 10 年三轨对照（放任不管）
    {
        std::cout << "[Test 2B] FULL 10 YEARS — 3-Track Equivalence (Unfolded 60s / Folded / 200 Random + 5 SaveLd + Cache Clear)\n";
        auto b = build_complex_island(false, false, false, false);
        auto world = ContainerWorld::try_create(b.graph, weather, b.actions, err);
        CHECK(world != nullptr, err);
        // 自动切分分量应包含：主流域、独立水桶、泼水坡地组（共 3 个独立分量！）
        CHECK(world->component_count() == 3, "预期 3 个独立连通分量");

        WorldState pathA, pathB, pathC;
        CHECK(world->make_initial_state(b.init_volumes, pathA, err), err);
        CHECK(world->make_initial_state(b.init_volumes, pathB, err), err);
        CHECK(world->make_initial_state(b.init_volumes, pathC, err), err);
        const double init_total_v = compute_total_stored_volume(pathB);

        AdvanceOptions optA;
        optA.folded = false;
        optA.unfolded_dt_s = 60.0;
        world->reset_stats();
        const auto a0 = std::chrono::steady_clock::now();
        CHECK(world->advance_to(pathA, kTenYearsSec, optA, err), err);
        const double msA = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a0).count();

        AdvanceOptions optB;
        optB.folded = true;
        world->reset_stats();
        const auto b0 = std::chrono::steady_clock::now();
        CHECK(world->advance_to(pathB, kTenYearsSec, optB, err), err);
        const double msB = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - b0).count();
        const SolverStats statsB = world->last_stats();

        std::mt19937_64 rng(999);
        std::uniform_real_distribution<double> u_t(1.0, kTenYearsSec - 1.0);
        std::vector<double> probes;
        for (int i = 0; i < 195; ++i) probes.push_back(u_t(rng));
        probes.push_back(209.5 * kSecPerDay);
        probes.push_back(220.0 * kSecPerDay + 5.0);
        probes.push_back((365.0 + 200.0) * kSecPerDay + 5.0);
        probes.push_back((365.0 + 200.0) * kSecPerDay + 11.0);
        probes.push_back((2.0 * 365.0 + 195.4) * kSecPerDay);
        std::sort(probes.begin(), probes.end());
        probes.push_back(kTenYearsSec);

        double bucket_after_200d = -1.0;
        double downhill_after_10L = -1.0;
        double wf_5s = -1.0;
        double wf_11s = -1.0;
        const auto c0 = std::chrono::steady_clock::now();
        for (size_t i = 0; i < probes.size(); ++i) {
            if (i % 5 == 0 && probes[i] - pathC.t_s > 120.0) {
                CHECK(world->advance_to(pathC, probes[i] - 120.0, optB, err), err);
                AdvanceOptions opt_short;
                opt_short.folded = false;
                opt_short.unfolded_dt_s = 10.0;
                CHECK(world->advance_to(pathC, probes[i], opt_short, err), err);
            } else {
                CHECK(world->advance_to(pathC, probes[i], optB, err), err);
            }
            if (std::abs(probes[i] - 209.5 * kSecPerDay) < 1e-6) bucket_after_200d = pathC.volumes_m3[b.idx_bucket];
            if (std::abs(probes[i] - (220.0 * kSecPerDay + 5.0)) < 1e-6) downhill_after_10L = pathC.volumes_m3[b.idx_downhill];
            if (std::abs(probes[i] - ((365.0 + 200.0) * kSecPerDay + 5.0)) < 1e-6) wf_5s = pathC.waterfall_inflight_m3[b.door_cliff_main];
            if (std::abs(probes[i] - ((365.0 + 200.0) * kSecPerDay + 11.0)) < 1e-6) wf_11s = pathC.waterfall_inflight_m3[b.door_cliff_main];

            if (i == 20 || i == 60 || i == 100 || i == 140 || i == 180) {
                std::string saved = world->save_state(pathC);
                WorldState reloaded;
                CHECK(world->load_state(saved, reloaded, err), err);
                pathC = std::move(reloaded);
                if (i == 60 || i == 140) world->clear_caches();
            }
        }
        const double msC = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();

        const auto diffAB = compare_states(b.graph, pathA, pathB);
        const auto diffAC = compare_states(b.graph, pathA, pathC);
        const double mass_res = compute_mass_residual(pathB, init_total_v);

        bool village_flooded = false, village_dried = false, downhill_woke = false, downhill_dried = false;
        for (const auto &ev : pathB.events) {
            if (ev.subject_id == b.idx_village && ev.kind == EventKind::ThresholdUp) village_flooded = true;
            if (ev.subject_id == b.idx_village && ev.kind == EventKind::ThresholdDown) village_dried = true;
            if (ev.subject_id == b.idx_downhill && ev.kind == EventKind::ThresholdUp) downhill_woke = true;
            if (ev.subject_id == b.idx_downhill && ev.kind == EventKind::ThresholdDown) downhill_dried = true;
        }

        std::cout << "  A(60s): " << msA << " ms | B(Fold): " << msB << " ms (" << (msA / std::max(msB, 0.001))
                  << "x) | C(200Rnd+5Save): " << msC << " ms | comps=" << world->component_count() << "\n";
        std::cout << "  [B stats] linear=" << statsB.linear_steps << " breach=" << statsB.breach_steps
                  << " bisections=" << statsB.bisections << " exp_builds=" << statsB.exp_cache_builds
                  << " exp_hits=" << statsB.exp_cache_hits << "\n";
        std::cout << "  [A vs B] max|dV|=" << std::scientific << diffAB.max_vol_abs << " m3 (rel=" << diffAB.max_vol_rel
                  << ") | events=" << (diffAB.event_seq_match ? "EXACT" : diffAB.first_event_mismatch)
                  << " (dt=" << diffAB.max_event_dt << " s)\n";
        std::cout << "  [A vs C] max|dV|=" << diffAC.max_vol_abs << " m3 (rel=" << diffAC.max_vol_rel
                  << ") | events=" << (diffAC.event_seq_match ? "EXACT" : diffAC.first_event_mismatch)
                  << " (dt=" << diffAC.max_event_dt << " s)\n";
        std::cout << "  Mass residual=" << mass_res << " m3 | rain_in=" << pathB.total_rain_in_m3 << " m3\n" << std::fixed;
        std::cout << "  Bucket 199.5d=" << (bucket_after_200d * 1000.0) << " L | Splash10L downhill="
                  << (downhill_after_10L * 1000.0) << " L | WF +5s=" << wf_5s << " m3, +11s=" << wf_11s << " m3\n\n";

        CHECK(diffAB.max_vol_rel < 1e-6, "A vs B 相对误差过大");
        CHECK(diffAC.max_vol_rel < 1e-6, "A vs C 相对误差过大");
        CHECK(diffAB.event_seq_match, "A vs B 事件序列不一致: " + diffAB.first_event_mismatch);
        CHECK(diffAC.event_seq_match, "A vs C 事件序列不一致: " + diffAC.first_event_mismatch);
        CHECK(diffAB.max_event_dt < 1e-2, "A vs B 事件时差过大");
        CHECK(diffAC.max_event_dt < 1e-2, "A vs C 事件时差过大");
        CHECK(std::abs(mass_res) < 1e-2, "质量守恒残差过大");
        CHECK(pathB.doors[b.door_main_dam].breached, "土坝应溃塌");
        CHECK(village_flooded && village_dried, "村子应经历淹水与干透回休眠");
        CHECK(std::abs(bucket_after_200d - 0.020) < 1e-12, "盖盖水桶 199.5 天应零蒸发");
        CHECK(downhill_after_10L == 0.0, "泼 10L 不应越过 50L 湿膜门槛");
        CHECK(downhill_woke && downhill_dried, "破 500L 罐应唤醒下坡并最终干透休眠");
        CHECK(wf_5s > 0.1 && wf_11s == 0.0, "500m 瀑布关闸延迟异常");
    }

    // [Test 2C] 石坝 + 泄洪渠 + 石渠保村，及第 5 年中途返岛重建
    {
        std::cout << "[Test 2C] 10-Year Flood Protection & Mid-Run Year 5 Rebuild\n";
        auto b_stone = build_complex_island(true, true, true, false);
        auto w_stone = ContainerWorld::try_create(b_stone.graph, weather, b_stone.actions, err);
        CHECK(w_stone != nullptr, err);
        WorldState sA, sB;
        CHECK(w_stone->make_initial_state(b_stone.init_volumes, sA, err), err);
        CHECK(w_stone->make_initial_state(b_stone.init_volumes, sB, err), err);
        AdvanceOptions oA; oA.folded = false; oA.unfolded_dt_s = 60.0;
        AdvanceOptions oB; oB.folded = true;
        CHECK(w_stone->advance_to(sA, kTenYearsSec, oA, err), err);
        CHECK(w_stone->advance_to(sB, kTenYearsSec, oB, err), err);
        const auto d_stone = compare_states(b_stone.graph, sA, sB);

        bool vill_flooded_stone = false, bypass_woke = false;
        for (const auto &ev : sB.events) {
            if (ev.subject_id == b_stone.idx_village && ev.kind == EventKind::ThresholdUp) vill_flooded_stone = true;
            if (ev.subject_id == b_stone.idx_bypass && ev.kind == EventKind::ThresholdUp) bypass_woke = true;
        }
        CHECK(!sB.doors[b_stone.door_main_dam].breached, "石坝应完好");
        CHECK(bypass_woke, "泄洪渠应自动唤醒排洪");
        CHECK(!vill_flooded_stone && sB.volumes_m3[b_stone.idx_village] == 0.0, "保村场景村子应 0 积水");
        CHECK(d_stone.max_vol_rel < 1e-6 && d_stone.event_seq_match, "石坝场景 A vs B 不一致: " + d_stone.first_event_mismatch);

        auto b_mid = build_complex_island(false, false, false, true);
        auto w_mid = ContainerWorld::try_create(b_mid.graph, weather, b_mid.actions, err);
        CHECK(w_mid != nullptr, err);
        if (!w_mid) return;
        WorldState mA, mB;
        CHECK(w_mid->make_initial_state(b_mid.init_volumes, mA, err), err);
        CHECK(w_mid->make_initial_state(b_mid.init_volumes, mB, err), err);
        CHECK(w_mid->advance_to(mA, kTenYearsSec, oA, err), err);
        CHECK(w_mid->advance_to(mB, kTenYearsSec, oB, err), err);
        const auto d_mid = compare_states(b_mid.graph, mA, mB);
        int village_flood_count = 0;
        for (const auto &ev : mB.events) {
            if (ev.subject_id == b_mid.idx_village && ev.kind == EventKind::ThresholdUp) ++village_flood_count;
        }
        CHECK(!mB.doors[b_mid.door_main_dam].breached, "第 5 年重修后石坝应扛住第 8 年特大暴雨");
        CHECK(village_flood_count == 1, "第 3 年应淹一次，第 8 年不应再淹");
        CHECK(d_mid.max_vol_rel < 1e-6 && d_mid.event_seq_match, "中途干预 A vs B 不一致: " + d_mid.first_event_mismatch);
        std::cout << "  PASS (stone rel=" << std::scientific << d_stone.max_vol_rel
                  << ", mid rel=" << d_mid.max_vol_rel << ")\n\n" << std::fixed;
    }
}

void test_200_containers_multithread() {
    std::cout << "[Test 3] 200-Container Giant Island (10 Auto-Detected Basins) x 10 Years ST vs MT Bit-Exact\n";
    auto weather = generate_10yr_weather();
    GraphDef g;
    std::vector<double> init_v;
    std::vector<int32_t> dam_doors;
    for (int b = 0; b < 10; ++b) {
        int32_t d_id = -1, v_id = -1, f_id = -1;
        append_basin_to_graph(g, init_v, (b % 3 == 0), (b % 2 == 0), false, 0.6 + 0.15 * b, d_id, v_id, f_id);
        dam_doors.push_back(d_id);
    }
    CHECK(g.containers.size() == 200);

    std::string err;
    auto world_st = ContainerWorld::try_create(g, weather, {}, err);
    auto world_mt = ContainerWorld::try_create(g, weather, {}, err);
    CHECK(world_st != nullptr && world_mt != nullptr, err);
    CHECK(world_st->component_count() == 10, "Union-Find 应自动拆成 10 个独立流域");

    WorldState st1, st10;
    CHECK(world_st->make_initial_state(init_v, st1, err), err);
    CHECK(world_mt->make_initial_state(init_v, st10, err), err);
    const double init_sum = compute_total_stored_volume(st1);

    AdvanceOptions opt1; opt1.folded = true; opt1.num_threads = 1;
    AdvanceOptions opt10; opt10.folded = true; opt10.num_threads = 10;

    const auto t0 = std::chrono::steady_clock::now();
    CHECK(world_st->advance_to(st1, kTenYearsSec, opt1, err), err);
    const double ms1 = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    const auto m0 = std::chrono::steady_clock::now();
    CHECK(world_mt->advance_to(st10, kTenYearsSec, opt10, err), err);
    const double ms10 = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - m0).count();

    CHECK(states_bit_exact(st1, st10), "单核与 10 核终态/事件/账本必须逐比特完全一致");
    const double res = compute_mass_residual(st1, init_sum);
    CHECK(std::abs(res) < 1e-1, "200 容器 10 年质量残差过大");

    // 对前 2 个代表流域（0=石坝+泄洪渠，1=土坝无泄洪渠）跑独立单流域 60s 展开对拍
    GraphDef g_sub;
    std::vector<double> iv_sub;
    int32_t sd = -1, sv = -1, sf = -1;
    append_basin_to_graph(g_sub, iv_sub, false, false, false, 0.75, sd, sv, sf);
    auto w_sub = ContainerWorld::try_create(g_sub, weather, {}, err);
    WorldState rA, rB;
    CHECK(w_sub->make_initial_state(iv_sub, rA, err), err);
    CHECK(w_sub->make_initial_state(iv_sub, rB, err), err);
    AdvanceOptions oA; oA.folded = false; oA.unfolded_dt_s = 60.0;
    CHECK(w_sub->advance_to(rA, kTenYearsSec, oA, err), err);
    CHECK(w_sub->advance_to(rB, kTenYearsSec, opt1, err), err);
    const auto d_sub = compare_states(g_sub, rA, rB);
    CHECK(d_sub.max_vol_rel < 1e-6 && d_sub.event_seq_match, "200 容器代表流域折展不一致");

    int breached = 0;
    for (int32_t id : dam_doors) if (st1.doors[id].breached) ++breached;
    std::cout << "  ST=" << ms1 << " ms | MT(10T)=" << ms10 << " ms | BitExact="
              << (states_bit_exact(st1, st10) ? "YES" : "NO")
              << " | RepRelErr=" << std::scientific << d_sub.max_vol_rel
              << " | MassRes=" << res << " m3 | Breached=" << breached << "/10\n\n" << std::fixed;
}

void test_pump_loop_and_non_metzler_guard() {
    std::cout << "[Test 4] PumpLoop Monotonic Dissipation (ZERO Perpetual Motion) & Non-Metzler Guard\n";
    std::vector<WeatherSegment> dry(1);
    dry[0] = {0.0, kTenYearsSec, 0.0, {0.0}};

    GraphDef g;
    g.containers.push_back({"UpperTower", {{0, 20.0, 0, 0}, {500.0, 25.0, 100, 0}}, 0, 0, 0, -1, 0, {}});
    g.containers.push_back({"LowerPool", {{0, 0.0, 0, 0}, {1000.0, 5.0, 200, 0}}, 0, 0, 0, -1, 0, {}});
    g.doors.push_back({"WaterwheelChute", 0, 1, 20.0, 0.20, false, false, 0.0});
    g.return_edges.push_back({"WheelPump", 0, 1, 0, 0.55});

    std::string err;
    auto world = ContainerWorld::try_create(g, dry, {}, err);
    CHECK(world != nullptr, err);
    WorldState ref1s, folded;
    CHECK(world->make_initial_state({500.0, 200.0}, ref1s, err), err);
    CHECK(world->make_initial_state({500.0, 200.0}, folded, err), err);
    const double e_init = world->total_potential_energy_j(folded);
    double e_prev = e_init;
    double max_dv_24h = 0.0;
    AdvanceOptions o1; o1.folded = false; o1.unfolded_dt_s = 1.0;
    AdvanceOptions oF; oF.folded = true;
    for (int hr = 1; hr <= 24; ++hr) {
        CHECK(world->advance_to(ref1s, hr * kSecPerHour, o1, err), err);
        CHECK(world->advance_to(folded, hr * kSecPerHour, oF, err), err);
        const double e_now = world->total_potential_energy_j(folded);
        CHECK(e_now <= e_prev + 1e-6, "泵回环势能不得上升");
        e_prev = e_now;
        for (size_t i = 0; i < 2; ++i) max_dv_24h = std::max(max_dv_24h, std::abs(ref1s.volumes_m3[i] - folded.volumes_m3[i]));
    }
    CHECK(world->advance_to(folded, kTenYearsSec, oF, err), err);
    const double e_final = world->total_potential_energy_j(folded);
    const double res = compute_mass_residual(folded, 700.0);
    CHECK(max_dv_24h < 1e-6 && e_final < e_init && std::abs(res) < 1e-8);

    // 独立源池抽水（非 Metzler 负非对角元防护路径）
    GraphDef g_nm;
    g_nm.containers.push_back({"Top", {{0, 20, 0, 0}, {500, 25, 100, 0}}, 0, 0, 0, -1, 0, {}});
    g_nm.containers.push_back({"Tail", {{0, 0, 0, 0}, {1000, 5, 200, 0}}, 0, 0, 0, -1, 0, {}});
    g_nm.containers.push_back({"Well", {{0, 0, 0, 0}, {400, 4, 100, 0}}, 0, 0, 0, -1, 0, {}});
    g_nm.doors.push_back({"Chute", 0, 1, 20.0, 0.20, false, false, 0.0});
    g_nm.return_edges.push_back({"RemotePump", 0, 2, 0, 0.40});
    auto w_nm = ContainerWorld::try_create(g_nm, dry, {}, err);
    CHECK(w_nm != nullptr, err);
    WorldState n1, nF;
    CHECK(w_nm->make_initial_state({400.0, 100.0, 300.0}, n1, err), err);
    CHECK(w_nm->make_initial_state({400.0, 100.0, 300.0}, nF, err), err);
    CHECK(w_nm->advance_to(n1, 10.0 * kSecPerHour, o1, err), err);
    CHECK(w_nm->advance_to(nF, 10.0 * kSecPerHour, oF, err), err);
    const auto d_nm = compare_states(g_nm, n1, nF);
    CHECK(d_nm.max_vol_rel < 1e-6 && std::abs(compute_mass_residual(nF, 800.0)) < 1e-8);
    std::cout << "  PASS (24h max|dV|=" << std::scientific << max_dv_24h
              << ", E: " << std::fixed << (e_init / 1e6) << " -> " << (e_final / 1e6)
              << " MJ, NonMetzler rel=" << std::scientific << d_nm.max_vol_rel << ")\n\n" << std::fixed;
}

void test_chained_sky_islands_and_large_chain() {
    std::cout << "[Test 5] Chained Stacked Sky Islands (Exact Causal Group) & 40-Stage River (> MAX_N=32)\n";
    auto weather = generate_10yr_weather();
    std::string err;

    // 5A: 上下双浮空岛串联因果组（零均速 FluxStream 涂抹）
    GraphDef g;
    g.containers.push_back({"HighHill",    {{0,60,0,0},{80000,62,2e5,2e5},{4e5,68,5e5,5e5}}, 2.2e6, 0.35, 1.5e-7, -1, 0, {}});
    g.containers.push_back({"HighRes",     {{0,18,0,0},{180000,21.5,45000,45000},{340000,26.0,70000,70000},{1.2e6,34,1.2e5,1.2e5}}, 80000, 1.0, 1e-8, -1, 0, {}});
    g.containers.push_back({"HighRiver",   {{0,10,0,0},{20000,12,12000,12000},{160000,16,35000,35000}}, 15000, 1.0, 2e-8, -1, 0, {}});
    g.containers.push_back({"RecvLake",    {{0,20,0,0},{100000,22,40000,40000},{400000,28,80000,80000}}, 40000, 1.0, 2e-8, -1, 0, {}});
    g.containers.push_back({"LowRiver",    {{0,10,0,0},{30000,12.5,15000,15000},{50000,13.5,20000,20000},{250000,17.5,50000,50000}}, 15000, 1.0, 2e-8, -1, 0, {}});
    g.containers.push_back({"LowVillSoil", {{0,8,0,0},{80000,10,30000,30000},{4e5,14,30000,30000}}, 0, 0.2, 5e-7, -1, 0, {}});
    g.containers.push_back({"LowVillage",  {{0,11.5,0,0},{50,11.505,12000,12000},{20000,12.5,25000,25000},{60000,13.5,50000,50000},{4e5,17.5,1e5,1e5}}, 0, 1.0, 1.2e-5, 5, 0, {{"low_flood", 1, 0.0, true, true}}});

    g.doors.push_back({"HighHillOut", 0, 1, 61.5, 7.0, false, false, 0.0});
    DoorDef hdam;
    hdam.name = "HighEarthDam"; hdam.a = 1; hdam.b = 2; hdam.sill_m = 26.0; hdam.conductance = 12.0;
    hdam.erodible_boundary = true; hdam.base_sill_m = 19.0; hdam.max_conductance = 85.0;
    hdam.pressure_limit_head_m = 26.8; hdam.erode_rate = 0.005; hdam.collapse_wear_frac = 0.30;
    g.doors.push_back(hdam);
    g.doors.push_back({"HighCulvert", 1, 2, 20.5, 1.5, false, false, 0.0});
    g.doors.push_back({"HighSpill", 1, 2, 24.8, 7.0, false, false, 0.0});
    g.doors.push_back({"InterIslandWF", 2, 3, 10.2, 22.0, false, false, 0.0});
    g.doors.push_back({"RecvOut", 3, 4, 21.0, 18.0, false, false, 0.0});
    g.doors.push_back({"LowLevee", 4, 6, 13.5, 30.0, true, false, 0.0});
    g.doors.push_back({"LowCliffOut", 4, -1, 10.2, 14.0, false, false, 0.0});
    g.causal_links.push_back({2, 3});

    auto w_chain = ContainerWorld::try_create(g, weather, {}, err);
    CHECK(w_chain != nullptr, err);
    CHECK(w_chain->component_count() == 1, "跨岛瀑布强串联应并入同一因果组");
    WorldState cA, cB;
    CHECK(w_chain->make_initial_state({100000, 200000, 15000, 80000, 20000, 0, 0}, cA, err), err);
    CHECK(w_chain->make_initial_state({100000, 200000, 15000, 80000, 20000, 0, 0}, cB, err), err);
    AdvanceOptions oA; oA.folded = false; oA.unfolded_dt_s = 60.0;
    AdvanceOptions oB; oB.folded = true;
    CHECK(w_chain->advance_to(cA, kTenYearsSec, oA, err), err);
    CHECK(w_chain->advance_to(cB, kTenYearsSec, oB, err), err);
    const auto d_chain = compare_states(g, cA, cB);
    bool low_flooded = false;
    for (const auto &ev : cB.events) if (ev.subject_id == 6 && ev.kind == EventKind::ThresholdUp) low_flooded = true;
    CHECK(low_flooded, "上层岛溃坝应引发下层岛级联洪水");
    CHECK(d_chain.max_vol_rel < 1e-6 && d_chain.event_seq_match && d_chain.max_event_dt < 1e-2,
            "双岛因果组 A vs B 不一致: " + d_chain.first_event_mismatch);

    // 5B: 40 级串联河段（突破原型 MAX_N=32 硬限制）
    GraphDef g40;
    std::vector<double> iv40(40, 0.0);
    for (int i = 0; i < 40; ++i) {
        const double z = 100.0 - 2.0 * i;
        g40.containers.push_back({"Seg_" + std::to_string(i),
                {{0, z, 0, 0}, {5000, z + 1.0, 4000, 4000}, {40000, z + 4.0, 8000, 8000}},
                (i == 0) ? 50000.0 : 1000.0, 1.0, 1e-8, -1, 0, {}});
        if (i == 0) iv40[0] = 6000.0;
        if (i > 0) g40.doors.push_back({"D_" + std::to_string(i), i - 1, i, z + 2.2, 4.0, false, false, 0.0});
    }
    g40.doors.push_back({"Outlet", 39, -1, 22.2, 4.0, false, false, 0.0});
    std::vector<WeatherSegment> w30d(1, {0.0, 30.0 * kSecPerDay, 3e-8, {2e-6}});
    auto w40 = ContainerWorld::try_create(g40, w30d, {}, err);
    CHECK(w40 != nullptr, err);
    WorldState s40A, s40B;
    CHECK(w40->make_initial_state(iv40, s40A, err), err);
    CHECK(w40->make_initial_state(iv40, s40B, err), err);
    CHECK(w40->advance_to(s40A, 30.0 * kSecPerDay, oA, err), err);
    CHECK(w40->advance_to(s40B, 30.0 * kSecPerDay, oB, err), err);
    const auto d40 = compare_states(g40, s40A, s40B);
    CHECK(d40.max_vol_rel < 1e-6 && std::abs(compute_mass_residual(s40B, 6000.0)) < 1e-5);
    std::cout << "  PASS (chained rel=" << std::scientific << d_chain.max_vol_rel
              << ", dt=" << d_chain.max_event_dt << " s | 40-seg rel=" << d40.max_vol_rel << ")\n\n" << std::fixed;
}

void test_queries_and_live_interventions() {
    std::cout << "[Test 6] Read-Only Queries, Transactional Rollback & Mid-Run Live Interventions Equivalence\n";
    const auto base_weather = generate_10yr_weather();
    std::string err;

    auto b = build_complex_island(false, false, false, false);
    auto live_world = ContainerWorld::try_create(b.graph, base_weather, b.actions, err);
    CHECK(live_world != nullptr, err);

    WorldState live_st;
    CHECK(live_world->make_initial_state(b.init_volumes, live_st, err), err);
    const double init_v = compute_total_stored_volume(live_st);

    // 1. 只读查询接口核对
    CHECK(std::abs(live_world->container_capacity_hint_m3(b.idx_reservoir) - 1200000.0) < 1e-9);
    CHECK(std::abs(live_world->container_capacity_hint_m3(b.idx_bucket) - 0.05) < 1e-12);
    CHECK(live_world->container_capacity_hint_m3(-1) == 0.0);
    CHECK(live_world->container_capacity_hint_m3(999) == 0.0);

    const auto w_y0_d121 = live_world->query_weather_at(121.0 * kSecPerDay);
    CHECK(w_y0_d121.rain_rates_ms.size() == 2);
    CHECK(std::abs(w_y0_d121.rain_rates_ms[0]) < 1e-15);
    CHECK(std::abs(w_y0_d121.rain_rates_ms[1] - (35.0e-3 / kSecPerHour)) < 1e-12);
    CHECK(live_world->query_weather_at(-10.0).evap_rate_ms == 0.0);

    // 推进至第 0 年第 121.5 天（姐妹湖局地暴雨触发双向通道 b -> a 倒流）
    AdvanceOptions opt_fold;
    opt_fold.folded = true;
    CHECK(live_world->advance_to(live_st, 121.5 * kSecPerDay, opt_fold, err), err);
    const double q_twin_backflow = live_world->door_flow_rate_m3s(live_st, 1); // Upper_TwinCanal (Upper <-> TwinCanal)
    CHECK(q_twin_backflow < -0.5, "姐妹湖暴雨期间双向通道应测得负值倒流 (b -> a)");
    CHECK(live_world->door_flow_rate_m3s(live_st, b.door_bypass_gate) == 0.0, "关闭的侧分流门流量必须为 0");
    CHECK(live_world->door_flow_rate_m3s(live_st, -1) == 0.0);

    // 2. 非法参数事务回滚校验（失败绝不污染 WorldState / actions / weather）
    const WorldState snap_st = live_st;
    const size_t snap_act_count = live_world->actions().size();
    const size_t snap_weather_count = live_world->weather().size();

    // 门槛低于冲刷基底高程（base_sill_m = 19.0）
    CHECK(!live_world->apply_action_now(live_st,
            {live_st.t_s, ActionKind::SetDoorSill, b.door_main_dam, -1, 15.0, 0.0, "bad_sill"}, err));
    // 对非测试桩普通门启用外部边界冲刷桩
    CHECK(!live_world->apply_action_now(live_st,
            {live_st.t_s, ActionKind::SetDoorBoundaryStub, b.door_bypass_gate, -1, 0.004, 28.0, "bad_stub"}, err));
    // 负导水率
    CHECK(!live_world->apply_action_now(live_st,
            {live_st.t_s, ActionKind::SetDoorConductance, b.door_bypass_gate, -1, -1.0, 0.0, "bad_k"}, err));
    // 错位时间戳
    CHECK(!live_world->apply_action_now(live_st,
            {live_st.t_s + 500.0, ActionKind::InjectExternalVolume, b.idx_reservoir, -1, 100.0, 0.0, "bad_t"}, err));
    // 非法天气覆盖区间与负降雨
    CHECK(!live_world->set_weather_override(200.0, 100.0, 0.0, {0.0}, err));
    CHECK(!live_world->set_weather_override(live_st.t_s, live_st.t_s + 3600.0, 0.0, {-1e-5}, err));

    CHECK(states_bit_exact(live_st, snap_st), "非法操作失败后 WorldState 必须逐比特保持原状");
    CHECK(live_world->actions().size() == snap_act_count, "非法动作失败后 actions 列表不得被污染");
    CHECK(live_world->weather().size() == snap_weather_count, "非法天气覆盖失败后 weather 列表不得被污染");

    // 3. 运行中途连续混合实时干预（调门槛 + 改天气 + 开分流 + 切换刚性边界桩 + 干旱 + 恢复自然天气）
    // 3a: 在 121.5d 手动抬高侧分流门槛至 24.2m 并开启开度 28.0，同时触发 24h 强降雨
    CHECK(live_world->apply_action_now(live_st,
            {0.0, ActionKind::SetDoorSill, b.door_bypass_gate, -1, 24.2, 0.0, "manual_bypass_sill"}, err), err);
    CHECK(live_world->apply_action_now(live_st,
            {live_st.t_s, ActionKind::SetDoorConductance, b.door_bypass_gate, -1, 28.0, 0.0, "manual_bypass_open"}, err), err);
    CHECK(live_world->set_weather_override(live_st.t_s, live_st.t_s + kSecPerDay,
            1.5e-3 / kSecPerDay, {68.0e-3 / kSecPerHour, 58.0e-3 / kSecPerHour}, err), err);
    CHECK(std::abs(live_world->query_weather_at(live_st.t_s + 100.0).rain_rates_ms[0] - (68.0e-3 / kSecPerHour)) < 1e-12);

    // 推进至第 2 年第 100 天，切换主挡水边界为刚性（抑制第 3 年特大暴雨冲刷失稳）
    CHECK(live_world->advance_to(live_st, (2.0 * 365.0 + 100.0) * kSecPerDay, opt_fold, err), err);
    CHECK(live_world->apply_action_now(live_st,
            {live_st.t_s, ActionKind::SetDoorBoundaryStub, b.door_main_dam, -1, 0.0, 35.0, "stub_to_rigid"}, err), err);

    // 推进至第 2 年第 150 天，先覆盖 30 天低雨高蒸，跑 10 天后在 160 天切回自然天气序列
    CHECK(live_world->advance_to(live_st, (2.0 * 365.0 + 150.0) * kSecPerDay, opt_fold, err), err);
    CHECK(live_world->set_weather_override(live_st.t_s, live_st.t_s + 30.0 * kSecPerDay,
            9.5e-3 / kSecPerDay, {0.0, 0.0}, err), err);
    CHECK(live_world->advance_to(live_st, (2.0 * 365.0 + 160.0) * kSecPerDay, opt_fold, err), err);
    CHECK(live_world->replace_weather_from(live_st.t_s, base_weather, err), err);

    // 推进至第 3 年结束（跨越第 3 年第 195 天强降雨期）
    const double t_target = 3.5 * kSecPerYear;
    CHECK(live_world->advance_to(live_st, t_target, opt_fold, err), err);
    CHECK(!live_st.doors[b.door_main_dam].breached, "切换刚性边界并开侧分流后主边界应保持不失稳");

    // 4. 双轨重演对账：用 live_world 累积的完整 weather() 与 actions() 从 t=0 分别跑持续展开轨与折叠快进轨
    auto replay_unfolded_world = ContainerWorld::try_create(b.graph, live_world->weather(), live_world->actions(), err);
    auto replay_folded_world = ContainerWorld::try_create(b.graph, live_world->weather(), live_world->actions(), err);
    CHECK(replay_unfolded_world != nullptr && replay_folded_world != nullptr, err);

    WorldState st_unfolded, st_folded;
    CHECK(replay_unfolded_world->make_initial_state(b.init_volumes, st_unfolded, err), err);
    CHECK(replay_folded_world->make_initial_state(b.init_volumes, st_folded, err), err);

    AdvanceOptions opt_unfold;
    opt_unfold.folded = false;
    opt_unfold.unfolded_dt_s = 60.0;
    CHECK(replay_unfolded_world->advance_to(st_unfolded, t_target, opt_unfold, err), err);
    CHECK(replay_folded_world->advance_to(st_folded, t_target, opt_fold, err), err);

    const auto diff_live_vs_unfold = compare_states(b.graph, st_unfolded, live_st);
    const auto diff_fold_vs_unfold = compare_states(b.graph, st_unfolded, st_folded);
    const auto diff_live_vs_fold = compare_states(b.graph, st_folded, live_st);
    const double mass_res = compute_mass_residual(live_st, init_v);

    std::cout << "  Live vs Unfolded(60s): max_rel=" << std::scientific << diff_live_vs_unfold.max_vol_rel
              << " | Live vs ReplayFold: max|dV|=" << diff_live_vs_fold.max_vol_abs
              << " | events=" << (diff_live_vs_unfold.event_seq_match ? "EXACT" : diff_live_vs_unfold.first_event_mismatch)
              << " (dt=" << diff_live_vs_unfold.max_event_dt << " s) | MassRes=" << mass_res << " m3\n\n" << std::fixed;

    CHECK(diff_live_vs_unfold.max_vol_rel < 1e-6, "中途实时干预轨 vs 持续展开轨相对误差过大");
    CHECK(diff_fold_vs_unfold.max_vol_rel < 1e-6, "重放折叠轨 vs 持续展开轨相对误差过大");
    CHECK(diff_live_vs_fold.max_vol_rel < 1e-9, "中途实时干预轨 vs 重放折叠轨应高度重合");
    CHECK(diff_live_vs_unfold.event_seq_match, "中途干预后事件序列不一致: " + diff_live_vs_unfold.first_event_mismatch);
    CHECK(diff_live_vs_unfold.max_event_dt < 1e-2, "中途干预后事件时差过大");
    CHECK(std::abs(mass_res) < 1e-2, "中途干预后质量守恒残差过大");
}

void test_real_island_6068_1_integration() {
    std::cout << "[Test 7] Real Island 6068-1 (ZIB1 v5 + ZHY1 v1 + ZWW2) Read-Only Pure-Container Integration\n";
    namespace fs = std::filesystem;

    fs::path island_dir;
    std::string env_str;
#ifdef _MSC_VER
    char *env_buf = nullptr;
    size_t env_len = 0;
    if (_dupenv_s(&env_buf, &env_len, "ZHOUZHU_ISLAND_6068_DIR") == 0 && env_buf != nullptr) {
        env_str = env_buf;
        std::free(env_buf);
    }
#else
    if (const char *p = std::getenv("ZHOUZHU_ISLAND_6068_DIR")) env_str = p;
#endif
    if (!env_str.empty()) {
        island_dir = fs::u8path(env_str);
        CHECK(fs::is_directory(island_dir), "环境变量 ZHOUZHU_ISLAND_6068_DIR 指向的目录不存在: " + env_str);
        if (!fs::is_directory(island_dir)) return;
    } else {
        const std::vector<fs::path> probes = {
            fs::u8path("build/p1-review-20261224/all"),
            fs::u8path("../Zhouzhu/build/p1-review-20261224/all"),
            fs::u8path("../build/p1-review-20261224/all"),
            fs::u8path("../../Zhouzhu/build/p1-review-20261224/all"),
        };
        for (const auto &cand : probes) {
            std::error_code ec;
            if (fs::is_regular_file(cand / "watershed" / "island-1.hydro", ec)) {
                island_dir = cand;
                break;
            }
        }
        if (island_dir.empty()) {
            std::cout << "  SKIP (未找到只读实岛包 6068-1 目录)\n\n";
            return;
        }
    }

    // 1. 只读加载、失败回滚保护与纯内存容器图构建校验
    IslandPackageSpec spec;
    spec.dir_path = island_dir.u8string();
    zhouzhu::island_data::IslandPackage pkg;
    std::string err;
    const auto t_load0 = std::chrono::steady_clock::now();
    CHECK(load_island_package_from_dir(spec, pkg, err), err);
    if (!pkg.body || !pkg.hydro) return;

    const auto *body_ptr_before = pkg.body.get();
    IslandPackageSpec bad_spec = spec;
    bad_spec.dir_path = (island_dir / "__nonexistent__").u8string();
    std::string bad_err;
    CHECK(!load_island_package_from_dir(bad_spec, pkg, bad_err));
    CHECK(!bad_err.empty() && pkg.body.get() == body_ptr_before, "读包失败不得破坏既有 IslandPackage");

    IslandContainerModel model;
    IslandAdapterOptions aopts;
    CHECK(build_island_container_model(pkg, aopts, model, err), err);
    const double load_build_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t_load0).count();

    CHECK(validate_graph(model.graph, err), err);
    CHECK(validate_weather(model.weather, err), err);
    CHECK(model.container_geom.size() == model.graph.containers.size(), "container_geom 长度须与容器数一致");
    CHECK(model.door_geom.size() == model.graph.doors.size(), "door_geom 长度须与接触门数一致");
    CHECK(model.calendar_year_days == 336 && model.opening_day == 85);
    CHECK(model.weather.size() == 13440, "10 历年 x 336 天 x 4 段/天 = 13440 段");
    CHECK(model.data_note.find("6068-1") != std::string::npos &&
            model.data_note.find("149.4") != std::string::npos,
            "data_note 应记录数据源与外缘未建容器面积: " + model.data_note);

    int compact_l_cnt = 0, seg_r_cnt = 0, parcel_p_cnt = 0, bypass_cnt = 0;
    double sum_rain_area = 0.0;
    for (size_t i = 0; i < model.graph.containers.size(); ++i) {
        const auto &cg = model.container_geom[i];
        const auto &cd = model.graph.containers[i];
        sum_rain_area += cd.rain_area_m2;
        CHECK(std::isfinite(cg.x_m) && std::isfinite(cg.z_m) && cg.width_m > 0.0,
                "容器空间几何坐标或宽度无效: " + cd.name);
        if (cd.name.rfind("L", 0) == 0) {
            ++compact_l_cnt;
            CHECK(!cg.has_segment, "紧凑容器 L* 不应带线段端点: " + cd.name);
        } else if (cd.name.rfind("R", 0) == 0) {
            ++seg_r_cnt;
            CHECK(cg.has_segment && std::hypot(cg.x1_m - cg.x0_m, cg.z1_m - cg.z0_m) > 1.0,
                    "长条容器 R* 应携带有效起止端点: " + cd.name);
        } else if (cd.name.rfind("P-", 0) == 0) {
            ++parcel_p_cnt;
            CHECK(!cg.has_segment, "侧向休眠容器 P-* 不应带线段端点: " + cd.name);
            CHECK(model.init_volumes_m3[i] == 0.0 && cd.rain_area_m2 == 0.0,
                    "休眠干容器 P-* 初态蓄水与直接受雨面积必须严格为 0");
        } else {
            CHECK(false, "未知容器记录命名格式: " + cd.name);
        }
    }
    for (size_t e = 0; e < model.graph.doors.size(); ++e) {
        const auto &dd = model.graph.doors[e];
        const auto &dg = model.door_geom[e];
        if (dg.is_bypass) {
            ++bypass_cnt;
            CHECK(dd.name.find("⇢") != std::string::npos, "旁路通道名称应采用 A⇢B 表示: " + dd.name);
        } else if (dd.b < 0) {
            CHECK(dd.name.find("→OUT") != std::string::npos, "外部导出门名称应采用 A→OUT 表示: " + dd.name);
        } else {
            CHECK(dd.name.find(dd.two_way ? "↔" : "→") != std::string::npos,
                    "直接接触门名称应采用纯端点表示: " + dd.name);
        }
    }
    const double expected_eff_area = (pkg.hydro->area().effective_m2 - pkg.hydro->areas().back().effective_m2) +
            pkg.hydro->area().lake_m2;
    const double area_diff = std::abs(sum_rain_area - expected_eff_area);
    CHECK(compact_l_cnt == 30, "6068-1 L* 紧凑容器数应为 30");
    CHECK(seg_r_cnt > 76, "76 条长条记录经切分后 R* 子容器数应大于 76");
    CHECK(parcel_p_cnt >= 10, "P-* 休眠干容器数应 >= 10");
    CHECK(bypass_cnt >= 1, "6068-1 应包含至少 1 条旁路通道 A⇢B");
    CHECK(area_diff < 1e-3, "容器总有效受雨面积必须与 ZHY1 严格吻合 (<1e-3 m^2)");

    auto world = ContainerWorld::try_create(model.graph, model.weather, {}, err);
    CHECK(world != nullptr, err);
    if (!world) return;
    CHECK(world->component_count() == 19, "ContainerWorld 自动连通分量数必须为 19");

    std::cout << "  Graph built in " << load_build_ms << " ms: containers=" << model.graph.containers.size()
              << " (L=" << compact_l_cnt << ", R=" << seg_r_cnt << ", P=" << parcel_p_cnt
              << "), doors=" << model.graph.doors.size() << " (bypass=" << bypass_cnt
              << "), components=" << world->component_count()
              << ", area_diff=" << std::scientific << area_diff << " m2\n" << std::fixed;

    // 2. 30 天春汛（Day 85~115，含 97mm/d 强降雨）单线程 vs 8 线程逐比特一致 + 60s 展开 vs 折叠双轨等价
    const double t_30d = 30.0 * kSecPerDay;
    WorldState st_1t, st_8t, st_unfold;
    CHECK(world->make_initial_state(model.init_volumes_m3, st_1t, err), err);
    CHECK(world->make_initial_state(model.init_volumes_m3, st_8t, err), err);
    CHECK(world->make_initial_state(model.init_volumes_m3, st_unfold, err), err);
    const double init_total_v = compute_total_stored_volume(st_8t);

    AdvanceOptions opt_1t; opt_1t.folded = true; opt_1t.num_threads = 1;
    AdvanceOptions opt_8t; opt_8t.folded = true; opt_8t.num_threads = 8;
    AdvanceOptions opt_u60; opt_u60.folded = false; opt_u60.unfolded_dt_s = 60.0; opt_u60.num_threads = 8;

    auto w_st = ContainerWorld::try_create(model.graph, model.weather, {}, err);
    auto w_mt = ContainerWorld::try_create(model.graph, model.weather, {}, err);
    auto w_uf = ContainerWorld::try_create(model.graph, model.weather, {}, err);
    CHECK(w_st && w_mt && w_uf);

    const auto t_st0 = std::chrono::steady_clock::now();
    CHECK(w_st->advance_to(st_1t, t_30d, opt_1t, err), err);
    const double ms_30d_1t = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_st0).count();

    const auto t_mt0 = std::chrono::steady_clock::now();
    CHECK(w_mt->advance_to(st_8t, t_30d, opt_8t, err), err);
    const double ms_30d_8t = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_mt0).count();

    CHECK(states_bit_exact(st_1t, st_8t), "实岛 30 天推进单线程与 8 线程必须逐比特一致");

    const auto t_uf0 = std::chrono::steady_clock::now();
    CHECK(w_uf->advance_to(st_unfold, t_30d, opt_u60, err), err);
    const double ms_30d_uf = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_uf0).count();

    const auto diff_30d = compare_states(model.graph, st_unfold, st_8t);
    const double res_30d = compute_mass_residual(st_8t, init_total_v);
    const double speedup_30d = ms_30d_uf / std::max(0.05, ms_30d_8t);
    std::cout << "  30d Spring Flood: Unfolded(60s)=" << ms_30d_uf << " ms | Folded(1T)=" << ms_30d_1t
              << " ms | Folded(8T)=" << ms_30d_8t << " ms (" << speedup_30d << "x) | BitExact(1T==8T)="
              << (states_bit_exact(st_1t, st_8t) ? "YES" : "NO")
              << " | max_rel=" << std::scientific << diff_30d.max_vol_rel
              << " | events=" << st_8t.events.size() << " (" << (diff_30d.event_seq_match ? "EXACT" : diff_30d.first_event_mismatch)
              << ", dt=" << diff_30d.max_event_dt << " s) | MassRes=" << res_30d << " m3\n" << std::fixed;

    CHECK(diff_30d.max_vol_rel < 1e-5, "实岛 30 天春汛展开 vs 折叠相对误差超过 1e-5");
    CHECK(diff_30d.event_seq_match, "实岛 30 天春汛事件序列不一致: " + diff_30d.first_event_mismatch);
    CHECK(std::abs(res_30d) < 0.1, "实岛 30 天春汛质量守恒残差超过 0.1 m3");
    // BlockF + 稀疏 build_regime 同步将 Unfolded(60s) 提速近 2x（1147 -> 603 ms），冷启动 30d 窗加速比保持 > 3x，10y 仅约 1s
    CHECK(speedup_30d > 3.0, "实岛 30 天春汛折叠加速比应大于 3x");

    // 3. 休眠干容器拉低接触门槛唤醒与枯水期退干回休眠测试
    const int32_t fp_door = model.sample_dormant_door;
    const int32_t fp_cont = model.sample_dormant_container;
    CHECK(fp_door >= 0 && fp_cont >= 0, "应选出代表性休眠容器接触门与容器下标");
    if (fp_door >= 0 && fp_cont >= 0) {
        auto w_fp = ContainerWorld::try_create(model.graph, model.weather, {}, err);
        WorldState st_fp;
        CHECK(w_fp->make_initial_state(model.init_volumes_m3, st_fp, err), err);
        const double orig_sill = st_fp.doors[static_cast<size_t>(fp_door)].sill_m;
        const double lowered_sill = orig_sill - 1.2;
        CHECK(w_fp->apply_action_now(st_fp,
                {st_fp.t_s, ActionKind::SetDoorSill, fp_door, -1, lowered_sill, 0.0, "lower_fp_sill"}, err), err);

        double peak_fp_vol = 0.0;
        for (int day = 1; day <= 30; ++day) {
            CHECK(w_fp->advance_to(st_fp, static_cast<double>(day) * kSecPerDay, opt_8t, err), err);
            peak_fp_vol = std::max(peak_fp_vol, st_fp.volumes_m3[static_cast<size_t>(fp_cont)]);
        }

        bool woke_up = false;
        for (const auto &ev : st_fp.events) {
            if (ev.kind == EventKind::ThresholdUp && ev.subject_id == fp_cont) woke_up = true;
        }
        CHECK(peak_fp_vol > 1000.0, "拉低主河岸坎 1.2m 后漫滩洪峰进水量应 > 1000 m3，实测=" + std::to_string(peak_fp_vol));
        CHECK(woke_up, "漫滩入水应触发 ThresholdUp 唤醒事件");

        // 恢复天然岸坎高度并推进跨越完整实岛旱季（至第 1 历年枯水期结束 +240d = Day 325），验证积水完全回排/下渗/蒸发归零回休眠
        CHECK(w_fp->apply_action_now(st_fp,
                {st_fp.t_s, ActionKind::SetDoorSill, fp_door, -1, orig_sill, 0.0, "restore_fp_sill"}, err), err);
        double min_dry_vol = peak_fp_vol;
        for (int day = 31; day <= 240; ++day) {
            CHECK(w_fp->advance_to(st_fp, static_cast<double>(day) * kSecPerDay, opt_8t, err), err);
            min_dry_vol = std::min(min_dry_vol, st_fp.volumes_m3[static_cast<size_t>(fp_cont)]);
        }
        const double dry_fp_vol = st_fp.volumes_m3[static_cast<size_t>(fp_cont)];
        bool fell_back = false;
        for (const auto &ev : st_fp.events) {
            if (ev.kind == EventKind::ThresholdDown && ev.subject_id == fp_cont) fell_back = true;
        }
        std::cout << "  Floodplain Wake & Reclaim (" << model.graph.containers[static_cast<size_t>(fp_cont)].name
                  << "): sill " << orig_sill << " -> " << lowered_sill
                  << " m | peak_V=" << peak_fp_vol << " m3 | min_dry_V=" << min_dry_vol
                  << " m3 | 240d_V=" << dry_fp_vol
                  << " m3 | woke=" << (woke_up ? "YES" : "NO") << " | reclaimed=" << (fell_back ? "YES" : "NO") << "\n";
        CHECK(dry_fp_vol == 0.0, "恢复岸坎进入枯水期后漫滩残水应彻底下渗/蒸发归 0.0 m3");
        CHECK(fell_back, "漫滩排干后应触发 ThresholdDown 回休眠事件");
    }

    // 4. 完整 10 实岛历年（3,360 天）折叠快进 + ZZCW 中途存读续算一致性
    const double t_5yr = 5.0 * 336.0 * kSecPerDay;
    const double t_10yr = 10.0 * 336.0 * kSecPerDay;

    auto w_10y = ContainerWorld::try_create(model.graph, model.weather, {}, err);
    WorldState st_10y;
    CHECK(w_10y->make_initial_state(model.init_volumes_m3, st_10y, err), err);
    const auto t_10y0 = std::chrono::steady_clock::now();
    CHECK(w_10y->advance_to(st_10y, t_10yr, opt_8t, err), err);
    const double ms_10yr = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_10y0).count();
    const double res_10yr = compute_mass_residual(st_10y, init_total_v);
    const double rel_res_10yr = std::abs(res_10yr) / std::max(1.0, st_10y.total_rain_in_m3 + init_total_v);

    auto w_half1 = ContainerWorld::try_create(model.graph, model.weather, {}, err);
    WorldState st_half;
    CHECK(w_half1->make_initial_state(model.init_volumes_m3, st_half, err), err);
    CHECK(w_half1->advance_to(st_half, t_5yr, opt_8t, err), err);
    const std::string saved_5yr = w_half1->save_state(st_half);
    CHECK(!saved_5yr.empty());

    auto w_half2 = ContainerWorld::try_create(model.graph, model.weather, {}, err);
    WorldState st_restored;
    CHECK(w_half2->load_state(saved_5yr, st_restored, err), err);
    CHECK(w_half2->advance_to(st_restored, t_10yr, opt_8t, err), err);

    const auto diff_save_cont = compare_states(model.graph, st_10y, st_restored);
    std::cout << "  10-Island-Year (3,360d) Folded(8T): " << ms_10yr << " ms | ZZCW=" << saved_5yr.size()
              << " B | MassRes=" << std::scientific << res_10yr << " m3 (rel=" << rel_res_10yr
              << ") | Save/Restore Cont max_rel=" << diff_save_cont.max_vol_rel
              << " | events=" << st_10y.events.size() << " (" << (diff_save_cont.event_seq_match ? "EXACT" : diff_save_cont.first_event_mismatch)
              << ")\n\n" << std::fixed;

    CHECK(std::abs(res_10yr) < 1.0, "10 实岛年绝对质量守恒残差超过 1.0 m3");
    CHECK(rel_res_10yr < 1e-8, "10 实岛年相对质量守恒残差超过 1e-8");
    CHECK(diff_save_cont.max_vol_rel < 1e-6, "ZZCW 5 年存读续算与连续 10 年结果偏差超过 1e-6");
    CHECK(diff_save_cont.event_seq_match, "ZZCW 5 年存读续算事件序列不一致: " + diff_save_cont.first_event_mismatch);
}

void test_continuous_point_source_sink() {
    std::cout << "[Test 8] Continuous Point Source/Sink (+Q wake, -Q drain clamp, dry pass-through, ZZCW v2)\n";
    std::string err;

    // 8A. 边界校验：拒绝 NaN / 超限值 / 越界容器索引
    {
        GraphDef g;
        g.containers.push_back({"C0", {{0, 0.0, 100.0, 0.0}, {1000.0, 10.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
        std::string v_err;
        CHECK(!validate_single_action(g, {0.0, ActionKind::SetPointSource, 0, -1, std::numeric_limits<double>::quiet_NaN(), 0.0, "nan"}, v_err));
        CHECK(!validate_single_action(g, {0.0, ActionKind::SetPointSource, 0, -1, 1.5e6, 0.0, "huge_pos"}, v_err));
        CHECK(!validate_single_action(g, {0.0, ActionKind::SetPointSource, 0, -1, -1.5e6, 0.0, "huge_neg"}, v_err));
        CHECK(!validate_single_action(g, {0.0, ActionKind::SetPointSource, 1, -1, 1.0, 0.0, "oob"}, v_err));
        CHECK(validate_single_action(g, {0.0, ActionKind::SetPointSource, 0, -1, -50.0, 0.0, "ok_neg"}, v_err), v_err);
    }

    // 8B. 正向持续源 +Q 唤醒休眠干容器并向下游溢流，折叠 vs 1s 展开等价
    {
        GraphDef g;
        g.containers.push_back({"A", {{0, 10.0, 100.0, 0.0}, {1000.0, 20.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0,
                {{"A_wet", 0, 0.0, true, true}}});
        g.containers.push_back({"B", {{0, 0.0, 100.0, 0.0}, {1000.0, 10.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0,
                {{"B_wet", 0, 0.0, true, true}}});
        g.doors.push_back({"A->B", 0, 1, 11.0, 2.0, false, false, 0.0});
        std::vector<WeatherSegment> weather = {{0.0, 3600.0, 0.0, {0.0}}};
        std::vector<ActionDef> actions = {{10.0, ActionKind::SetPointSource, 0, -1, 2.0, 0.0, "source_on"}};

        auto wf = ContainerWorld::try_create(g, weather, actions, err);
        auto wu = ContainerWorld::try_create(g, weather, actions, err);
        CHECK(wf && wu, err);

        WorldState sf, su;
        CHECK(wf->make_initial_state({0.0, 0.0}, sf, err), err);
        CHECK(wu->make_initial_state({0.0, 0.0}, su, err), err);

        AdvanceOptions of; of.folded = true;
        AdvanceOptions ou; ou.folded = false; ou.unfolded_dt_s = 1.0;

        const double T = 300.0;
        CHECK(wf->advance_to(sf, T, of, err), err);
        CHECK(wu->advance_to(su, T, ou, err), err);

        const auto diff = compare_states(g, su, sf);
        const double expected_in = 2.0 * (T - 10.0);
        const double res = compute_mass_residual(sf, 0.0);
        CHECK(std::abs(sf.total_point_in_m3 - expected_in) < 1e-6, "正向持续源累计注入量应严格等于 Q*dt");
        CHECK(sf.volumes_m3[0] > 100.0 && sf.volumes_m3[1] > 100.0, "正向持续源应唤醒 A 并溢流至 B");
        CHECK(diff.max_vol_rel < 1e-7, "8B 展开 vs 折叠相对偏差应 < 1e-7");
        CHECK(diff.event_seq_match, "8B 事件序列应一致: " + diff.first_event_mismatch);
        CHECK(std::abs(res) < 1e-9, "8B 质量守恒残差应 < 1e-9");
    }

    // 8C. 负向持续汇 -Q 将有水容器精确排空至 0.0（不出现负水量，不误记蒸发）
    {
        GraphDef g;
        g.containers.push_back({"Tank", {{0, 0.0, 100.0, 0.0}, {1000.0, 10.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0,
                {{"Tank_empty", 0, 0.0, true, true}}});
        std::vector<WeatherSegment> weather = {{0.0, 3600.0, 0.0, {0.0}}};
        std::vector<ActionDef> actions = {{0.0, ActionKind::SetPointSource, 0, -1, -10.0, 0.0, "pump_out"}};

        auto wf = ContainerWorld::try_create(g, weather, actions, err);
        auto wu = ContainerWorld::try_create(g, weather, actions, err);
        CHECK(wf && wu, err);

        WorldState sf, su;
        CHECK(wf->make_initial_state({500.0}, sf, err), err);
        CHECK(wu->make_initial_state({500.0}, su, err), err);

        AdvanceOptions of; of.folded = true;
        AdvanceOptions ou; ou.folded = false; ou.unfolded_dt_s = 1.0;

        CHECK(wf->advance_to(sf, 50.0, of, err), err);
        CHECK(sf.volumes_m3[0] == 0.0, "t=50s 应精确排空至 0.0 m3");
        CHECK(std::abs(sf.total_point_out_m3 - 500.0) < 1e-6, "t=50s 定点抽取应为 500 m3");

        CHECK(wf->advance_to(sf, 100.0, of, err), err);
        CHECK(wu->advance_to(su, 100.0, ou, err), err);
        CHECK(sf.volumes_m3[0] == 0.0 && su.volumes_m3[0] == 0.0, "排空后继续负向抽取须钳位在 0.0");
        CHECK(std::abs(sf.total_point_out_m3 - 500.0) < 1e-6, "空槽继续抽取不得虚增总账");
        CHECK(sf.total_evap_out_m3 == 0.0 && su.total_evap_out_m3 == 0.0, "负向抽取钳位不得误计为蒸发");
        CHECK(std::abs(compute_mass_residual(sf, 500.0)) < 1e-9, "8C 质量守恒残差应 < 1e-9");
    }

    // 8D. 干槽负源汇直通钳位：常量面注入(2 m3/s) + 上游递增门流(0 -> >3 m3/s) 进入带 -5 m3/s 汇的干槽 B，
    //     检验入流<=5时 B 保持 0 且实际抽取=入流，入流>5后 B 平滑唤醒蓄水；同时核验 1T==4T 与展开 vs 折叠
    {
        GraphDef g;
        g.containers.push_back({"Up", {{0, 10.0, 100.0, 0.0}, {1000.0, 20.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
        g.containers.push_back({"DrySink", {{0, 0.0, 100.0, 0.0}, {1000.0, 10.0, 100.0, 0.0}}, 200.0, 0.0, 0.0, -1, 0,
                {{"DrySink_wet", 0, 0.0, true, true}}});
        // 隔离单容器组件以测试多线程逐比特一致
        g.containers.push_back({"IsoDry", {{0, 0.0, 100.0, 0.0}, {1000.0, 10.0, 100.0, 0.0}}, 200.0, 0.0, 0.0, -1, 0, {}});
        g.doors.push_back({"Up->DrySink", 0, 1, 10.0, 2.0, false, false, 0.0});
        // rain = 0.01 m/s * 200 m2 = 2.0 m3/s
        std::vector<WeatherSegment> weather = {{0.0, 1000.0, 0.0, {0.01}}};
        std::vector<ActionDef> actions = {
            {0.0, ActionKind::SetPointSource, 0, -1, 4.0, 0.0, "up_in"},
            {0.0, ActionKind::SetPointSource, 1, -1, -5.0, 0.0, "sink_extract"},
            {0.0, ActionKind::SetPointSource, 2, -1, -5.0, 0.0, "iso_extract"},
        };

        auto wf1 = ContainerWorld::try_create(g, weather, actions, err);
        auto wf4 = ContainerWorld::try_create(g, weather, actions, err);
        auto wu = ContainerWorld::try_create(g, weather, actions, err);
        CHECK(wf1 && wf4 && wu, err);

        WorldState sf1, sf4, sf_mid, su;
        CHECK(wf1->make_initial_state({0.0, 0.0, 0.0}, sf1, err), err);
        CHECK(wf4->make_initial_state({0.0, 0.0, 0.0}, sf4, err), err);
        CHECK(wf1->make_initial_state({0.0, 0.0, 0.0}, sf_mid, err), err);
        CHECK(wu->make_initial_state({0.0, 0.0, 0.0}, su, err), err);

        AdvanceOptions of1; of1.folded = true; of1.num_threads = 1;
        AdvanceOptions of4; of4.folded = true; of4.num_threads = 4;
        AdvanceOptions ou; ou.folded = false; ou.unfolded_dt_s = 1.0; ou.num_threads = 1;

        // 先推进 20s：上游 q_in = 4 * (1 - exp(-0.02*20)) ≈ 1.32 m3/s < 3.0 m3/s，DrySink 应仍保持 0.0
        CHECK(wf1->advance_to(sf_mid, 20.0, of1, err), err);
        CHECK(sf_mid.volumes_m3[1] == 0.0, "入流<=5时干槽 DrySink 应保持 0.0");
        CHECK(sf_mid.volumes_m3[2] == 0.0, "纯常量面注入 2.0 < 5.0 的孤立干槽 IsoDry 应保持 0.0");
        CHECK(std::abs(compute_mass_residual(sf_mid, 0.0)) < 1e-9, "8D t=20s 质量守恒残差应 < 1e-9");

        // 推进至 250s：上游 q_in -> ~4.0 m3/s，总入流 6.0 > 5.0，DrySink 应在 t≈69.3s 跨越唤醒蓄水
        CHECK(wf1->advance_to(sf1, 250.0, of1, err), err);
        CHECK(wf4->advance_to(sf4, 250.0, of4, err), err);
        CHECK(wu->advance_to(su, 250.0, ou, err), err);

        CHECK(states_bit_exact(sf1, sf4), "8D 单线程与 4 线程必须逐比特一致");
        CHECK(sf1.volumes_m3[1] > 100.0, "总入流越过抽取上限后 DrySink 应唤醒蓄水");
        CHECK(sf1.volumes_m3[2] == 0.0, "IsoDry 全程入流 2.0 < 5.0 应始终为 0.0");
        const auto diff = compare_states(g, su, sf1);
        const double res = compute_mass_residual(sf1, 0.0);
        std::cout << "  DryPassThrough: V_up=" << sf1.volumes_m3[0]
                  << " | V_sink=" << sf1.volumes_m3[1]
                  << " | V_iso=" << sf1.volumes_m3[2]
                  << " | point_in=" << sf1.total_point_in_m3
                  << " | point_out=" << sf1.total_point_out_m3
                  << " | max_rel=" << std::scientific << diff.max_vol_rel
                  << " | MassRes=" << res << " m3\n" << std::fixed;
        CHECK(diff.max_vol_rel < 1e-5, "8D 展开 vs 折叠相对偏差应 < 1e-5");
        CHECK(diff.event_seq_match, "8D 事件序列应一致: " + diff.first_event_mismatch);
        CHECK(std::abs(res) < 1e-9, "8D 质量守恒残差应 < 1e-9");
        CHECK(wf1->point_source_m3s(sf1, 1) == -5.0, "point_source_m3s 查询应返回 -5.0");
    }

    // 8E. ZZCW v2 存读续算一致性（含运行中 SetPointSource 状态）
    {
        GraphDef g;
        g.containers.push_back({"Pool", {{0, 0.0, 100.0, 0.0}, {1000.0, 10.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0,
                {{"Pool_wet", 0, 0.0, true, true}}});
        std::vector<WeatherSegment> weather = {{0.0, 1000.0, 0.0, {0.0}}};
        auto w_cont = ContainerWorld::try_create(g, weather, {}, err);
        WorldState st_cont;
        CHECK(w_cont->make_initial_state({0.0}, st_cont, err), err);
        AdvanceOptions of; of.folded = true;

        CHECK(w_cont->apply_action_now(st_cont, {0.0, ActionKind::SetPointSource, 0, -1, 3.0, 0.0, "start_in"}, err), err);
        CHECK(w_cont->advance_to(st_cont, 100.0, of, err), err);
        const std::string saved = w_cont->save_state(st_cont);

        // 连续跑至 200s
        CHECK(w_cont->advance_to(st_cont, 200.0, of, err), err);

        // 从存档恢复至新 world 并跑至 200s（注意动作游标已过 start_in，源汇值由 ZZCW v2 完整恢复）
        auto w_rest = ContainerWorld::try_create(g, weather, {}, err);
        WorldState st_rest;
        CHECK(w_rest->load_state(saved, st_rest, err), err);
        CHECK(w_rest->point_source_m3s(st_rest, 0) == 3.0, "ZZCW v2 恢复后应完整保留 point_sources_m3s");
        CHECK(w_rest->advance_to(st_rest, 200.0, of, err), err);

        const auto diff = compare_states(g, st_cont, st_rest);
        CHECK(diff.max_vol_rel < 1e-12, "8E ZZCW v2 续算偏差应 < 1e-12");
        CHECK(diff.event_seq_match, "8E ZZCW v2 续算事件应一致");
        CHECK(std::abs(st_rest.total_point_in_m3 - 600.0) < 1e-9, "8E total_point_in_m3 应严格等于 600.0");
    }
    std::cout << "  PASS\n\n";
}

void test_dynamic_topology_mutations() {
    std::cout << "[Test 9] Dynamic Topology Mutations (Reshape, Split, Add/Merge, Retire, ZZCW v3)\n";
    std::string err;

    // 9A. ReshapeContainer（填浅抬高水位触发溢流 + 挖深降水位），水量零损失且 1s 展开 vs 折叠一致
    {
        GraphDef g;
        g.containers.push_back({"Basin", {{0, 10.0, 100.0, 0.0}, {1000.0, 20.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
        g.containers.push_back({"Out", {{0, 0.0, 100.0, 0.0}, {1000.0, 10.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0,
                {{"Out_wet", 0, 0.0, true, true}}});
        g.doors.push_back({"Basin->Out", 0, 1, 14.0, 2.0, false, false, 0.0});
        std::vector<WeatherSegment> weather = {{0.0, 1000.0, 0.0, {0.0}}};

        auto mut_fill = std::make_shared<TopologyMutation>();
        mut_fill->new_knots = {{0, 12.0, 100.0, 0.0}, {1000.0, 22.0, 100.0, 0.0}}; // 填高 2m：300m3 水位从 13m 顶到 15m > 14m 门槛！
        auto mut_deep = std::make_shared<TopologyMutation>();
        mut_deep->new_knots = {{0, 8.0, 100.0, 0.0}, {1400.0, 22.0, 100.0, 0.0}}; // 挖深 4m

        std::vector<ActionDef> actions = {
            {20.0, ActionKind::ReshapeContainer, 0, -1, 2.0, 0.0, "fill_shallow", mut_fill},
            {120.0, ActionKind::ReshapeContainer, 0, -1, 4.0, 0.0, "deepen", mut_deep},
        };

        auto wf = ContainerWorld::try_create(g, weather, actions, err);
        auto wu = ContainerWorld::try_create(g, weather, actions, err);
        CHECK(wf && wu, err);

        WorldState sf, su;
        CHECK(wf->make_initial_state({300.0, 0.0}, sf, err), err);
        CHECK(wu->make_initial_state({300.0, 0.0}, su, err), err);

        AdvanceOptions of; of.folded = true;
        AdvanceOptions ou; ou.folded = false; ou.unfolded_dt_s = 1.0;

        CHECK(wf->advance_to(sf, 200.0, of, err), err);
        CHECK(wu->advance_to(su, 200.0, ou, err), err);

        const auto diff = compare_states(wf->graph(), su, sf);
        CHECK(sf.volumes_m3[1] > 50.0, "填浅抬高水位后应越过门槛溢流至 Out");
        CHECK(std::abs(compute_mass_residual(sf, 300.0)) < 1e-9, "9A 质量守恒残差应 < 1e-9");
        CHECK(diff.max_vol_rel < 1e-7, "9A 展开 vs 折叠相对偏差应 < 1e-7");
        CHECK(diff.event_seq_match, "9A 事件序列应一致");
    }

    // 9B. SplitContainer（拦腰筑坝拆分为 A 与 B），按拆前水位精确守恒分水
    {
        GraphDef g;
        g.containers.push_back({"Reach", {{0, 10.0, 200.0, 0.0}, {2000.0, 20.0, 200.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
        g.containers.push_back({"Down", {{0, 0.0, 100.0, 0.0}, {1000.0, 10.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
        g.doors.push_back({"Reach->Down", 0, 1, 10.0, 1.0, false, false, 0.0});
        std::vector<WeatherSegment> weather = {{0.0, 1000.0, 0.0, {0.0}}};

        auto mut_split = std::make_shared<TopologyMutation>();
        mut_split->split_part_a = {"Reach-A", {{0, 10.0, 100.0, 0.0}, {1000.0, 20.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}};
        mut_split->split_part_b = {"Reach-B", {{0, 10.0, 100.0, 0.0}, {1000.0, 20.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}};
        mut_split->split_door = {"A->B-Weir", 0, 2, 13.0, 2.0, false, false, 0.0};
        mut_split->move_doors_to_b = {0}; // 原 Reach->Down 移至 B

        std::vector<ActionDef> actions = {
            {0.0, ActionKind::SetPointSource, 0, -1, 5.0, 0.0, "inflow"},
            {60.0, ActionKind::SplitContainer, 0, -1, 0.5, 0.0, "split_weir", mut_split},
        };

        auto wf = ContainerWorld::try_create(g, weather, actions, err);
        auto wu = ContainerWorld::try_create(g, weather, actions, err);
        CHECK(wf && wu, err);

        WorldState sf, su;
        CHECK(wf->make_initial_state({400.0, 0.0}, sf, err), err);
        CHECK(wu->make_initial_state({400.0, 0.0}, su, err), err);

        AdvanceOptions of; of.folded = true;
        AdvanceOptions ou; ou.folded = false; ou.unfolded_dt_s = 1.0;

        CHECK(wf->advance_to(sf, 200.0, of, err), err);
        CHECK(wu->advance_to(su, 200.0, ou, err), err);

        CHECK(wf->graph().containers.size() == 3, "拆分后应有 3 个容器");
        CHECK(wf->graph().doors[0].a == 2, "原下游门应已重定向至 B(2)");
        CHECK(wf->head_m(sf, 0) > wf->head_m(sf, 2) + 0.5, "拦腰筑堰后上游 A 水位应高于下游 B");
        const auto diff = compare_states(wf->graph(), su, sf);
        CHECK(diff.max_vol_rel < 1e-6, "9B 展开 vs 折叠相对偏差应 < 1e-6");
        CHECK(std::abs(compute_mass_residual(sf, 400.0)) < 1e-9, "9B 质量守恒残差应 < 1e-9");
    }

    // 9C. AddTopology（动态桥接两个不连通分量 2 -> 1）+ 9D. RetireContainer（有水拒删/无水归档）+ 9E. ZZCW v3 完整往返
    {
        GraphDef g;
        g.containers.push_back({"Iso1", {{0, 10.0, 100.0, 0.0}, {1000.0, 20.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
        g.containers.push_back({"Iso2", {{0, 0.0, 100.0, 0.0}, {1000.0, 10.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0,
                {{"Iso2_wet", 0, 0.0, true, true}}});
        g.containers.push_back({"DryPit", {{0, 5.0, 10.0, 0.0}, {100.0, 15.0, 10.0, 0.0}}, 100.0, 0.0, 0.0, -1, 0, {}});
        std::vector<WeatherSegment> weather = {{0.0, 1000.0, 0.0, {0.0}}};

        auto w = ContainerWorld::try_create(g, weather, {}, err);
        CHECK(w != nullptr, err);
        CHECK(w->component_count() == 3, "初始应为 3 个独立连通分组");

        WorldState st;
        CHECK(w->make_initial_state({500.0, 0.0, 0.0}, st, err), err);

        // 先尝试在无排水目标时填平仍有水的 Iso1，必须拒绝且原状态完全不变
        const auto bad_err_count_before = st.events.size();
        std::string retire_err;
        CHECK(!w->apply_action_now(st, {0.0, ActionKind::RetireContainer, 0, -1, 0.0, 0.0, "retire_wet_fail"}, retire_err),
                "仍有积水且未指定去向容器时必须拒绝填平");
        CHECK(!retire_err.empty());
        CHECK(w->graph().containers.size() == 3 && !w->graph().containers[0].retired);
        CHECK(st.volumes_m3[0] == 500.0 && st.events.size() == bad_err_count_before);

        AdvanceOptions of; of.folded = true;
        CHECK(w->advance_to(st, 30.0, of, err), err);

        // 动态新增干渠容器(3)与两条门，桥接 Iso1(0) -> Canal(3) -> Iso2(1)
        auto mut_add = std::make_shared<TopologyMutation>();
        mut_add->add_containers.push_back({"Canal", {{0, 5.0, 50.0, 0.0}, {500.0, 15.0, 50.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0,
                {{"Canal_wet", 0, 0.0, true, true}}});
        mut_add->add_doors.push_back({"Iso1->Canal", 0, 3, 12.0, 2.0, false, false, 0.0});
        mut_add->add_doors.push_back({"Canal->Iso2", 3, 1, 5.5, 2.0, false, false, 0.0});
        CHECK(w->apply_action_now(st, {30.0, ActionKind::AddTopology, 0, 1, 12.0, 2.0, "dig_canal", mut_add}, err), err);
        CHECK(w->component_count() == 2, "桥接后连通分组应从 3 合并为 2");
        CHECK(w->is_topology_mutated());

        // 填平已干的 DryPit(2)
        CHECK(w->apply_action_now(st, {30.0, ActionKind::RetireContainer, 2, -1, 0.0, 0.0, "retire_dry"}, err), err);
        CHECK(w->graph().containers[2].retired);

        CHECK(w->advance_to(st, 100.0, of, err), err);
        CHECK(st.volumes_m3[1] > 50.0, "新增水渠后 Iso1 的水应流入 Iso2");
        CHECK(st.volumes_m3[2] == 0.0, "已填平归档的 DryPit 水量必须保持 0.0");

        // 9E. ZZCW v3 完整快照保存与恢复续算
        const std::string snap = w->save_state(st);
        const uint64_t base_hash = w->base_graph_schema_hash();
        CHECK(!snap.empty() && base_hash == graph_schema_hash(g), "ZZCW v3 头部须锚定 base_graph 指纹");

        // 固定拓扑 load_state 必须拒收带动态改图载荷的快照
        WorldState dummy_st;
        std::string load_err;
        CHECK(!w->load_state(snap, dummy_st, load_err), "带动态改图载荷的快照须拒收旧 load_state 接口");

        // 损坏快照 load_snapshot 必须事务回滚不污染原 world
        std::string bad_snap = snap;
        bad_snap[bad_snap.size() - 1] ^= 0x55;
        auto w_check = ContainerWorld::try_create(g, weather, {}, err);
        WorldState st_before = dummy_st;
        CHECK(!w_check->load_snapshot(bad_snap, st_before, load_err));
        CHECK(w_check->graph().containers.size() == 3 && !w_check->is_topology_mutated());

        // 正确恢复到基于 base_graph 创建的新 world 并续算至 200s
        CHECK(w_check->load_snapshot(snap, dummy_st, err), err);
        CHECK(w_check->graph().containers.size() == 4 && w_check->is_topology_mutated());
        CHECK(w_check->graph().containers[2].retired);
        CHECK(w_check->component_count() == 2);

        CHECK(w->advance_to(st, 200.0, of, err), err);
        CHECK(w_check->advance_to(dummy_st, 200.0, of, err), err);

        const auto diff_v3 = compare_states(w->graph(), st, dummy_st);
        CHECK(diff_v3.max_vol_rel < 1e-12, "9E ZZCW v3 快照恢复续算偏差应 < 1e-12");
        CHECK(diff_v3.event_seq_match, "9E ZZCW v3 快照恢复续算事件应一致");
        CHECK(std::abs(compute_mass_residual(dummy_st, 500.0)) < 1e-9, "9E 质量守恒残差应 < 1e-9");
        std::cout << "  Reshape+Split+Add(3->2 comps)+Retire+ZZCWv3(" << snap.size()
                  << " B): max_rel=" << std::scientific << diff_v3.max_vol_rel
                  << " | MassRes=" << compute_mass_residual(dummy_st, 500.0) << " m3\n" << std::fixed;
    }

    // 9F. MergeContainers（水量与点源精确相加、对外门重定向、内部门关闭、seep_target 重定向、1s 展开 vs 折叠、ZZCW v3）
    {
        GraphDef g;
        g.containers.push_back({"A", {{0, 10.0, 100.0, 50.0}, {1000.0, 20.0, 100.0, 50.0}}, 100.0, 0.0, 0.0, -1, 0,
                {{"A_wet", 0, 0.0, true, true}}});
        g.containers.push_back({"B", {{0, 10.0, 100.0, 50.0}, {1000.0, 20.0, 100.0, 50.0}}, 150.0, 0.0, 0.0, -1, 0, {}});
        g.containers.push_back({"C", {{0, 0.0, 100.0, 0.0}, {1000.0, 10.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
        g.containers.push_back({"SeepSrc", {{0, 15.0, 50.0, 50.0}, {500.0, 25.0, 50.0, 50.0}}, 0.0, 0.0, 1e-4, 1, 0, {}}); // 渗入 B(1)
        g.doors.push_back({"A<->B", 0, 1, 10.0, 2.0, true, false, 0.0});
        g.doors.push_back({"B->C", 1, 2, 11.0, 2.0, false, false, 0.0});
        std::vector<WeatherSegment> weather = {{0.0, 1000.0, 0.0, {0.0}}};

        auto mut_merge = std::make_shared<TopologyMutation>();
        mut_merge->merged_container = {"AB", {{0, 10.0, 200.0, 100.0}, {2000.0, 20.0, 200.0, 100.0}}, 250.0, 0.0, 0.0, -1, 0,
                {{"AB_wet", -1, 0.0, true, true}}};

        std::vector<ActionDef> actions = {
            {30.0, ActionKind::MergeContainers, 0, 1, 0.0, 0.0, "merge_AB", mut_merge},
        };

        auto wf = ContainerWorld::try_create(g, weather, actions, err);
        auto wu = ContainerWorld::try_create(g, weather, actions, err);
        CHECK(wf && wu, err);

        WorldState sf, su;
        CHECK(wf->make_initial_state({300.0, 200.0, 0.0, 100.0}, sf, err), err);
        CHECK(wu->make_initial_state({300.0, 200.0, 0.0, 100.0}, su, err), err);

        AdvanceOptions of; of.folded = true;
        AdvanceOptions ou; ou.folded = false; ou.unfolded_dt_s = 1.0;
        CHECK(wf->advance_to(sf, 200.0, of, err), err);
        CHECK(wu->advance_to(su, 200.0, ou, err), err);

        CHECK(wf->graph().containers[1].retired, "被合并容器 B 须标记 retired");
        CHECK(wf->graph().containers[3].seep_target == 0, "指向 B 的 seep_target 须重定向至 A");
        CHECK(wf->graph().doors[0].conductance == 0.0, "内部门 A<->B 须禁用");
        CHECK(wf->graph().doors[1].a == 0, "外部出流门 B->C 须改接至 A");
        CHECK(sf.volumes_m3[2] > 50.0, "合并后水量应经改接门持续流向 C");
        const auto diff_m = compare_states(wf->graph(), su, sf);
        CHECK(diff_m.max_vol_rel < 1e-6, "9F MergeContainers 展开 vs 折叠偏差应 < 1e-6");
        CHECK(std::abs(compute_mass_residual(sf, 600.0)) < 1e-9, "9F 质量守恒残差应 < 1e-9");
    }

    // 9G. 已归档容器与下渗目标保护回归测试
    {
        GraphDef g;
        g.containers.push_back({"Src", {{0, 10.0, 50.0, 50.0}, {500.0, 20.0, 50.0, 50.0}}, 0.0, 0.0, 1e-3, 1, 0, {}});
        g.containers.push_back({"OldTarget", {{0, 0.0, 50.0, 0.0}, {500.0, 10.0, 50.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
        g.containers.push_back({"NewTarget", {{0, 0.0, 50.0, 0.0}, {500.0, 10.0, 50.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
        g.doors.push_back({"Src->Old", 0, 1, 10.0, 1.0, false, false, 0.0});
        std::vector<WeatherSegment> weather = {{0.0, 500.0, 0.0, {0.0}}};

        auto w = ContainerWorld::try_create(g, weather, {}, err);
        WorldState st;
        CHECK(w->make_initial_state({200.0, 0.0, 0.0}, st, err), err);

        // 归档 OldTarget(1) 且不指定去向 -> Src.seep_target 须重定向到 -1（深层导出），零漏水
        CHECK(w->apply_action_now(st, {0.0, ActionKind::RetireContainer, 1, -1, 0.0, 0.0, "retire_target"}, err), err);
        CHECK(w->graph().containers[0].seep_target == -1, "归档无去向时指向它的 seep_target 应改为 -1");

        // 向已归档容器发注水 / 转移 / 源汇 / 改门均须被拒
        std::string rej;
        CHECK(!w->apply_action_now(st, {0.0, ActionKind::InjectExternalVolume, 1, -1, 10.0, 0.0, "bad_inj"}, rej));
        CHECK(!w->apply_action_now(st, {0.0, ActionKind::TransferVolume, 0, 1, 10.0, 0.0, "bad_tr"}, rej));
        CHECK(!w->apply_action_now(st, {0.0, ActionKind::SetPointSource, 1, -1, 1.0, 0.0, "bad_ps"}, rej));
        CHECK(!w->apply_action_now(st, {0.0, ActionKind::SetDoorConductance, 0, -1, 2.0, 0.0, "bad_dc"}, rej));
        CHECK(!w->apply_action_now(st, {0.0, ActionKind::SetDoorSill, 0, -1, 11.0, 0.0, "bad_ds"}, rej));

        AdvanceOptions of; of.folded = true;
        CHECK(w->advance_to(st, 100.0, of, err), err);
        CHECK(st.total_deep_seep_out_m3 > 0.0, "重定向至深层导出后下渗水须正确计入 total_deep_seep_out_m3");
        CHECK(std::abs(compute_mass_residual(st, 200.0)) < 1e-9, "9G 归档后下渗守恒残差应 < 1e-9");
    }

    // 9H. 泵回环保护 + 瀑布在途水归档保护
    {
        GraphDef g;
        g.containers.push_back({"Hi", {{0, 10.0, 50.0, 0.0}, {500.0, 20.0, 50.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
        g.containers.push_back({"Lo", {{0, 0.0, 50.0, 0.0}, {500.0, 10.0, 50.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
        g.doors.push_back({"Hi->Lo", 0, 1, 10.0, 1.0, false, false, 0.0});
        g.return_edges.push_back({"P0", 0, 1, 0, 0.5});
        std::vector<WeatherSegment> weather = {{0.0, 200.0, 0.0, {0.0}}};
        auto w = ContainerWorld::try_create(g, weather, {}, err);
        WorldState st;
        CHECK(w->make_initial_state({0.0, 0.0}, st, err), err);
        std::string rej;
        CHECK(!w->apply_action_now(st, {0.0, ActionKind::RetireContainer, 1, -1, 0.0, 0.0, "retire_pump"}, rej),
                "被泵回环引用的容器不可归档");
    }

    // 9I. 全流程连环组合（旁侧盲端 + rain_area 划拨 + 跨组桥接 + 改渗透率 + 拆分 + 合并 + 归档 + ZZCW v3 + 1T==4T）
    {
        GraphDef g;
        g.containers.push_back({"G0", {{0, 10.0, 100.0, 50.0}, {1000.0, 20.0, 100.0, 50.0}}, 200.0, 0.0, 0.0, -1, 0, {}});
        g.containers.push_back({"G1", {{0, 0.0, 100.0, 50.0}, {1000.0, 10.0, 100.0, 50.0}}, 0.0, 0.0, 0.0, -1, 0,
                {{"G1_wet", 0, 0.0, true, true}}});
        std::vector<WeatherSegment> weather = {{0.0, 1000.0, 0.0, {1e-3}}}; // 0.2 m3/s 总面注入

        auto mut_adj = std::make_shared<TopologyMutation>();
        mut_adj->rain_area_adjustments.emplace_back(0, 120.0); // 从 G0 划拨 80m2 给 N2
        mut_adj->add_containers.push_back({"N2", {{0, 9.5, 50.0, 50.0}, {500.0, 19.5, 50.0, 50.0}}, 80.0, 0.0, 0.0, -1, 0, {}});
        mut_adj->add_doors.push_back({"G0<->N2", 0, 2, 11.0, 2.0, true, false, 0.0}); // 盲端旁侧

        auto mut_seep = std::make_shared<TopologyMutation>();
        mut_seep->new_knots = {{0, 9.5, 50.0, 50.0}, {500.0, 19.5, 50.0, 50.0}};
        mut_seep->new_seep_rate_ms = 5e-5;

        auto mut_bridge = std::make_shared<TopologyMutation>();
        mut_bridge->add_doors.push_back({"N2->G1", 2, 1, 10.0, 2.0, false, false, 0.0});

        auto mut_split = std::make_shared<TopologyMutation>();
        mut_split->split_part_a = {"G0a", {{0, 10.0, 50.0, 25.0}, {500.0, 20.0, 50.0, 25.0}}, 60.0, 0.0, 0.0, -1, 0, {}};
        mut_split->split_part_b = {"G0b", {{0, 10.0, 50.0, 25.0}, {500.0, 20.0, 50.0, 25.0}}, 60.0, 0.0, 0.0, -1, 0, {}};
        mut_split->split_door = {"G0a->G0b", 0, 3, 12.0, 2.0, false, false, 0.0};

        auto mut_merge = std::make_shared<TopologyMutation>();
        mut_merge->merged_container = {"G0m", {{0, 10.0, 100.0, 50.0}, {1000.0, 20.0, 100.0, 50.0}}, 120.0, 0.0, 0.0, -1, 0, {}};

        std::vector<ActionDef> actions = {
            {10.0, ActionKind::AddTopology, 0, -2, 11.0, 2.0, "add_dead_end", mut_adj},
            {25.0, ActionKind::ReshapeContainer, 2, -1, 5e-5, 0.0, "set_seep", mut_seep},
            {40.0, ActionKind::AddTopology, 2, 1, 10.0, 2.0, "bridge_comps", mut_bridge},
            {60.0, ActionKind::SplitContainer, 0, -1, 0.5, 0.0, "split_g0", mut_split},
            {90.0, ActionKind::MergeContainers, 0, 3, 0.0, 0.0, "merge_g0", mut_merge},
            {110.0, ActionKind::RetireContainer, 2, 1, 0.0, 0.0, "retire_n2_drain_g1"},
        };

        auto wf1 = ContainerWorld::try_create(g, weather, actions, err);
        auto wf4 = ContainerWorld::try_create(g, weather, actions, err);
        auto wu = ContainerWorld::try_create(g, weather, actions, err);
        CHECK(wf1 && wf4 && wu, err);

        WorldState sf1, sf4, su;
        CHECK(wf1->make_initial_state({400.0, 0.0}, sf1, err), err);
        CHECK(wf4->make_initial_state({400.0, 0.0}, sf4, err), err);
        CHECK(wu->make_initial_state({400.0, 0.0}, su, err), err);

        AdvanceOptions of1; of1.folded = true; of1.num_threads = 1;
        AdvanceOptions of4; of4.folded = true; of4.num_threads = 4;
        AdvanceOptions ou; ou.folded = false; ou.unfolded_dt_s = 1.0;

        CHECK(wf1->advance_to(sf1, 80.0, of1, err), err);
        CHECK(wf4->advance_to(sf4, 80.0, of4, err), err);
        const std::string mid_snap = wf1->save_state(sf1);
        CHECK(wf1->advance_to(sf1, 160.0, of1, err), err);
        CHECK(wf4->advance_to(sf4, 160.0, of4, err), err);
        CHECK(wu->advance_to(su, 160.0, ou, err), err);

        CHECK(states_bit_exact(sf1, sf4), "9I 单线程与 4 线程必须逐比特一致");
        const auto diff_chain = compare_states(wf1->graph(), su, sf1);
        CHECK(diff_chain.max_vol_rel < 1e-6, "9I 连环变更展开 vs 折叠偏差应 < 1e-6");
        CHECK(std::abs(compute_mass_residual(sf1, 400.0)) < 1e-9, "9I 连环变更质量守恒残差应 < 1e-9");
        CHECK(wf1->graph().containers[2].retired && wf1->graph().containers[3].retired);

        // 从 80s 快照恢复并继续跑过 90s Merge 和 110s Retire 到 160s
        auto w_res = ContainerWorld::try_create(g, weather, actions, err);
        WorldState s_res;
        CHECK(w_res->load_snapshot(mid_snap, s_res, err), err);
        CHECK(w_res->advance_to(s_res, 160.0, of1, err), err);
        const auto diff_res = compare_states(wf1->graph(), sf1, s_res);
        CHECK(diff_res.max_vol_rel < 1e-12, "9I ZZCW v3 中途续算偏差应 < 1e-12");
        CHECK(diff_res.event_seq_match, "9I ZZCW v3 中途续算事件应一致");
        std::cout << "  Chain(Adj+RainShift+Seep+Bridge+Split+Merge+Retire+ZZCWv3): max_rel="
                  << std::scientific << diff_chain.max_vol_rel
                  << " | MassRes=" << compute_mass_residual(sf1, 400.0)
                  << " m3 | 1T==4T=" << (states_bit_exact(sf1, sf4) ? "YES" : "NO") << "\n" << std::fixed;
    }
    std::cout << "  PASS\n\n";
}

void profile_island_6068_1() {
    std::cout << "[Profile 6068-1] 10-Island-Year (3,360d) Baseline Telemetry\n";
    IslandPackageSpec spec;
    spec.dir_path = R"(D:\Project\My\Zhouzhu\build\p1-review-20261224\all)";
    zhouzhu::island_data::IslandPackage pkg;
    std::string err;
    CHECK(load_island_package_from_dir(spec, pkg, err), err);
    if (!pkg.body || !pkg.hydro) return;

    IslandAdapterOptions aopts;
    IslandContainerModel model;
    CHECK(build_island_container_model(pkg, aopts, model, err), err);

    const double t_10yr = 10.0 * 336.0 * kSecPerDay;
    auto run_mode = [&](int threads) {
        auto w = ContainerWorld::try_create(model.graph, model.weather, {}, err);
        WorldState st;
        CHECK(w->make_initial_state(model.init_volumes_m3, st, err), err);
        w->reset_stats();
        AdvanceOptions opt;
        opt.folded = true;
        opt.num_threads = threads;
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(w->advance_to(st, t_10yr, opt, err), err);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const auto s = w->last_stats();
        std::cout << "  " << threads << "T: " << ms << " ms | comps=" << s.component_count
                  << " | lin_steps=" << s.linear_steps
                  << " | exp_builds=" << s.exp_cache_builds
                  << " | exp_hits=" << s.exp_cache_hits
                  << " | bisect=" << s.bisections
                  << " | dormant_skip=" << s.dormant_skipped_slots
                  << " | events=" << st.events.size() << "\n";
        return st;
    };

    auto w_info = ContainerWorld::try_create(model.graph, model.weather, {}, err);
    std::vector<int> comp_sizes(w_info->component_count(), 0);
    for (size_t i = 0; i < model.graph.containers.size(); ++i) {
        const int32_t cid = w_info->component_of_container(static_cast<int32_t>(i));
        if (cid >= 0 && static_cast<size_t>(cid) < comp_sizes.size()) ++comp_sizes[static_cast<size_t>(cid)];
    }
    std::sort(comp_sizes.begin(), comp_sizes.end(), std::greater<int>());
    std::cout << "  Containers=" << model.graph.containers.size()
              << " | Doors=" << model.graph.doors.size()
              << " | Top comp sizes: ";
    for (size_t i = 0; i < std::min<size_t>(8, comp_sizes.size()); ++i) {
        if (i > 0) std::cout << ", ";
        std::cout << comp_sizes[i];
    }
    std::cout << "\n";

    WorldState s1 = run_mode(1);
    WorldState s8 = run_mode(8);
    CHECK(states_bit_exact(s1, s8), "Profile 1T vs 8T 必须逐比特一致");
    std::cout << "  1T vs 8T BitExact=" << (states_bit_exact(s1, s8) ? "YES" : "NO") << "\n\n";
}

void stress_all_39_islands() {
    std::cout << "[Stress 39] Read-Only Multi-Scale Container Graph Stress Test (island-0 .. island-38)\n";
    const std::string dir = R"(D:\Project\My\Zhouzhu\build\p1-review-20261224\all)";
    struct BuiltInfo {
        int id = -1;
        size_t containers = 0;
        size_t doors = 0;
        size_t comps = 0;
        double build_ms = 0.0;
    };
    std::vector<BuiltInfo> built;
    int skipped = 0;
    for (int id = 0; id <= 38; ++id) {
        IslandPackageSpec spec;
        spec.dir_path = dir;
        spec.island = id;
        zhouzhu::island_data::IslandPackage pkg;
        std::string err;
        const auto t0 = std::chrono::steady_clock::now();
        if (!load_island_package_from_dir(spec, pkg, err)) {
            std::cerr << "  [FAIL] island-" << id << " load failed: " << err << "\n";
            ++g_failures;
            continue;
        }
        IslandAdapterOptions aopts;
        IslandContainerModel model;
        if (!build_island_container_model(pkg, aopts, model, err)) {
            if (pkg.body->reaches.empty() && pkg.body->lakes.empty()) {
                ++skipped;
                std::cout << "  island-" << id << ": skipped (no reaches/lakes)\n";
                continue;
            }
            std::cerr << "  [FAIL] island-" << id << " build failed: " << err << "\n";
            ++g_failures;
            continue;
        }
        std::string v_err;
        auto w = ContainerWorld::try_create(model.graph, model.weather, {}, v_err);
        if (!w) {
            std::cerr << "  [FAIL] island-" << id << " try_create failed: " << v_err << "\n";
            ++g_failures;
            continue;
        }
        const double bms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        built.push_back({id, model.graph.containers.size(), model.graph.doors.size(), w->component_count(), bms});
    }
    std::cout << "  Loaded & validated " << built.size() << " / 39 graphs (skipped empty=" << skipped << ")\n";
    for (const auto &bi : built) {
        std::cout << "    island-" << std::setw(2) << bi.id
                  << ": C=" << std::setw(3) << bi.containers
                  << " D=" << std::setw(3) << bi.doors
                  << " comps=" << std::setw(2) << bi.comps
                  << " build=" << bi.build_ms << " ms\n";
    }
    CHECK(built.size() + skipped == 39, "全部 39 份数据包均须成功构建校验或确认空水系跳过");

    // 选取 5 个代表性规模（特大 / 大 / 中 / 小 / 迷你）执行 30d 双轨、10y 守恒及动态增拆合 + ZZCW v3 续算
    std::vector<int> targets = {0, 1, 5, 20, 38};
    std::cout << "\n  Running full 30d dual-track + 10y conservation + dynamic mutation on 5 scales:\n";
    for (int id : targets) {
        auto it = std::find_if(built.begin(), built.end(), [&](const BuiltInfo &b) { return b.id == id; });
        if (it == built.end()) continue;
        IslandPackageSpec spec;
        spec.dir_path = dir;
        spec.island = id;
        zhouzhu::island_data::IslandPackage pkg;
        std::string err;
        CHECK(load_island_package_from_dir(spec, pkg, err), err);
        IslandContainerModel model;
        CHECK(build_island_container_model(pkg, IslandAdapterOptions{}, model, err), err);

        const double t_30d = 30.0 * kSecPerDay;
        const double t_10y = 10.0 * 336.0 * kSecPerDay;
        auto w1 = ContainerWorld::try_create(model.graph, model.weather, {}, err);
        auto w8 = ContainerWorld::try_create(model.graph, model.weather, {}, err);
        auto wu = ContainerWorld::try_create(model.graph, model.weather, {}, err);
        WorldState s1, s8, su;
        CHECK(w1->make_initial_state(model.init_volumes_m3, s1, err), err);
        CHECK(w8->make_initial_state(model.init_volumes_m3, s8, err), err);
        CHECK(wu->make_initial_state(model.init_volumes_m3, su, err), err);
        const double init_v = compute_total_stored_volume(s1);

        AdvanceOptions of1; of1.folded = true; of1.num_threads = 1;
        AdvanceOptions of8; of8.folded = true; of8.num_threads = 8;
        AdvanceOptions ou; ou.folded = false; ou.unfolded_dt_s = 60.0; ou.num_threads = 8;

        const auto t_f0 = std::chrono::steady_clock::now();
        CHECK(w8->advance_to(s8, t_30d, of8, err), err);
        const double ms_30d_f = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_f0).count();
        CHECK(w1->advance_to(s1, t_30d, of1, err), err);
        const auto t_u0 = std::chrono::steady_clock::now();
        CHECK(wu->advance_to(su, t_30d, ou, err), err);
        const double ms_30d_u = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_u0).count();

        const bool be = states_bit_exact(s1, s8);
        const auto d30 = compare_states(model.graph, su, s8);
        CHECK(be, "island-" + std::to_string(id) + " 1T==8T 须逐比特一致");
        CHECK(d30.max_vol_rel < 1e-5, "island-" + std::to_string(id) + " 30d 相对误差须 < 1e-5");
        CHECK(d30.event_seq_match, "island-" + std::to_string(id) + " 30d 事件序列须一致: " + d30.first_event_mismatch);

        const auto t_10 = std::chrono::steady_clock::now();
        CHECK(w8->advance_to(s8, t_10y, of8, err), err);
        const double ms_10y = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_10).count();
        const double res_10y = compute_mass_residual(s8, init_v);
        const double rel_10y = std::abs(res_10y) / std::max(1.0, s8.total_rain_in_m3 + init_v);
        CHECK(std::abs(res_10y) < 1.0 && rel_10y < 1e-8,
                "island-" + std::to_string(id) + " 10y 质量守恒残差超限: " + std::to_string(res_10y));

        // 中途动态增容器（盲端）+ 拆分 + 合并 + ZZCW v3 恢复 + 3d 双轨对照
        auto wd_f = ContainerWorld::try_create(model.graph, model.weather, {}, err);
        auto wd_u = ContainerWorld::try_create(model.graph, model.weather, {}, err);
        WorldState sd_f, sd_u;
        CHECK(wd_f->make_initial_state(model.init_volumes_m3, sd_f, err), err);
        CHECK(wd_u->make_initial_state(model.init_volumes_m3, sd_u, err), err);
        int32_t anchor = 0;
        for (size_t i = 0; i < model.graph.containers.size(); ++i) {
            if (sd_f.volumes_m3[i] > 100.0) { anchor = static_cast<int32_t>(i); break; }
        }
        const auto &ac = model.graph.containers[static_cast<size_t>(anchor)];
        const double bed_a = ac.knots.front().head_m;
        const int32_t n_base = static_cast<int32_t>(model.graph.containers.size());
        auto mut_adj = std::make_shared<TopologyMutation>();
        mut_adj->add_containers.push_back({"N_adj", {{0, bed_a, 0.0, 0.0}, {1000.0, bed_a + 1.0, 1000.0, 1000.0},
                {20000.0, bed_a + 6.0, 4000.0, 4000.0}}, 0.0, 1.0, 0.0, -1, 0, {}});
        mut_adj->add_doors.push_back({"adj_door", anchor, n_base, bed_a + 0.2, 5.0, true, false, 0.0});
        ActionDef act_adj{3600.0, ActionKind::AddTopology, anchor, -2, bed_a + 0.2, 5.0, "stress_adj", mut_adj};
        CHECK(wd_f->advance_to(sd_f, 3600.0, of8, err), err);
        CHECK(wd_f->apply_action_now(sd_f, act_adj, err), err);
        const std::string snap_d = wd_f->save_state(sd_f);
        auto wd_r = ContainerWorld::try_create(model.graph, model.weather, {}, err);
        WorldState sd_r;
        CHECK(wd_r->load_snapshot(snap_d, sd_r, err), err);
        CHECK(wd_r->advance_to(sd_r, 3.0 * kSecPerDay, of8, err), err);
        CHECK(wd_u->advance_to(sd_u, 3600.0, ou, err), err);
        CHECK(wd_u->apply_action_now(sd_u, act_adj, err), err);
        CHECK(wd_u->advance_to(sd_u, 3.0 * kSecPerDay, ou, err), err);
        const auto d_dyn = compare_states(wd_r->graph(), sd_u, sd_r);
        CHECK(d_dyn.max_vol_rel < 1e-5, "island-" + std::to_string(id) + " 动态盲端+ZZCWv3 3d 偏差须 < 1e-5");

        std::cout << "    island-" << std::setw(2) << id
                  << " (C=" << model.graph.containers.size() << "): 30d " << ms_30d_u << "/" << ms_30d_f
                  << " ms (" << (ms_30d_u / std::max(0.05, ms_30d_f)) << "x) max_rel=" << std::scientific << d30.max_vol_rel
                  << " | 10y=" << std::fixed << ms_10y << " ms res=" << std::scientific << res_10y
                  << " | dyn3d=" << d_dyn.max_vol_rel << " | BE=" << (be ? "Y" : "N") << "\n" << std::fixed;
    }
    std::cout << "  PASS\n\n";
}

void diagnose_folding() {
    std::cout << "[Fold Diagnose] Deep Root-Cause Analysis Across Representative Real Islands\n";
    const std::string dir = R"(D:\Project\My\Zhouzhu\build\p1-review-20261224\all)";
    for (int id : {0, 1, 2, 18, 30}) {
        IslandPackageSpec spec;
        spec.dir_path = dir;
        spec.island = id;
        zhouzhu::island_data::IslandPackage pkg;
        std::string err;
        if (!load_island_package_from_dir(spec, pkg, err)) continue;
        IslandContainerModel model;
        if (!build_island_container_model(pkg, IslandAdapterOptions{}, model, err)) continue;

        auto w = ContainerWorld::try_create(model.graph, model.weather, {}, err);
        if (!w) continue;
        const size_t n = model.graph.containers.size();
        const size_t n_comps = w->component_count();

        // 统计各连通组规模与单/双向门数 + Tarjan SCC
        struct CompInfo {
            int count = 0;
            int two_way = 0;
            int one_way = 0;
            int max_scc = 0;
            int scc_cnt = 0;
            std::vector<int32_t> nodes;
        };
        std::vector<CompInfo> cinfo(n_comps);
        for (size_t i = 0; i < n; ++i) {
            const int cid = w->component_of_container(static_cast<int32_t>(i));
            ++cinfo[static_cast<size_t>(cid)].count;
            cinfo[static_cast<size_t>(cid)].nodes.push_back(static_cast<int32_t>(i));
        }
        std::vector<std::vector<int>> adj(n);
        for (const auto &d : model.graph.doors) {
            const int cid = w->component_of_container(d.a);
            if (d.two_way) ++cinfo[static_cast<size_t>(cid)].two_way;
            else ++cinfo[static_cast<size_t>(cid)].one_way;
            if (d.b >= 0) {
                adj[static_cast<size_t>(d.a)].push_back(d.b);
                if (d.two_way) adj[static_cast<size_t>(d.b)].push_back(d.a);
            }
        }
        // Tarjan SCC on each component
        std::vector<int> idx_v(n, -1), low_v(n, 0);
        std::vector<uint8_t> on_st(n, 0);
        std::vector<int> st_v;
        int cur_idx = 0;
        for (auto &ci : cinfo) {
            std::function<void(int)> dfs = [&](int u) {
                idx_v[static_cast<size_t>(u)] = low_v[static_cast<size_t>(u)] = cur_idx++;
                st_v.push_back(u);
                on_st[static_cast<size_t>(u)] = 1;
                for (int v : adj[static_cast<size_t>(u)]) {
                    if (idx_v[static_cast<size_t>(v)] == -1) {
                        dfs(v);
                        low_v[static_cast<size_t>(u)] = std::min(low_v[static_cast<size_t>(u)], low_v[static_cast<size_t>(v)]);
                    } else if (on_st[static_cast<size_t>(v)]) {
                        low_v[static_cast<size_t>(u)] = std::min(low_v[static_cast<size_t>(u)], idx_v[static_cast<size_t>(v)]);
                    }
                }
                if (low_v[static_cast<size_t>(u)] == idx_v[static_cast<size_t>(u)]) {
                    int sz = 0;
                    while (true) {
                        int x = st_v.back();
                        st_v.pop_back();
                        on_st[static_cast<size_t>(x)] = 0;
                        ++sz;
                        if (x == u) break;
                    }
                    ++ci.scc_cnt;
                    ci.max_scc = std::max(ci.max_scc, sz);
                }
            };
            for (int32_t u : ci.nodes) {
                if (idx_v[static_cast<size_t>(u)] == -1) dfs(u);
            }
        }
        std::sort(cinfo.begin(), cinfo.end(), [](const CompInfo &a, const CompInfo &b) { return a.count > b.count; });

        WorldState st;
        w->make_initial_state(model.init_volumes_m3, st, err);
        w->reset_stats();
        AdvanceOptions opt;
        opt.folded = true;
        opt.num_threads = 1;
        opt.collect_diag = true;
        const double t_10y = 10.0 * 336.0 * kSecPerDay;
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(w->advance_to(st, t_10y, opt, err), err);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const auto s = w->last_stats();

        std::cout << "\n  island-" << id << " (C=" << n << ", D=" << model.graph.doors.size() << ", comps=" << n_comps
                  << "): 10y(1T)=" << ms << " ms | lin=" << s.linear_steps
                  << " | bisect=" << s.bisections << " | exp_b=" << s.exp_cache_builds
                  << " | exp_h=" << s.exp_cache_hits << " | taylor=" << s.taylor_steps
                  << " | wx_coal=" << s.weather_coalesced
                  << " | ev=" << st.events.size() << "\n";
        std::cout << "    Top comps (N / 2way / 1way / SCCs / maxSCC): ";
        for (size_t k = 0; k < std::min<size_t>(4, cinfo.size()); ++k) {
            if (k > 0) std::cout << " | ";
            std::cout << cinfo[k].count << "/" << cinfo[k].two_way << "/" << cinfo[k].one_way
                      << "/" << cinfo[k].scc_cnt << "/" << cinfo[k].max_scc;
        }
        std::cout << "\n    Rejects: true=" << s.bound_true_rejects
                  << " | env_false=" << s.bound_env_rejects
                  << " | time(ms) build=" << s.ms_build
                  << " exp=" << s.ms_exp
                  << " safe=" << s.ms_safe
                  << " mul=" << s.ms_mul
                  << " taylor=" << s.ms_taylor << "\n";
        std::cout << "    Level hist (0..18): ";
        for (int lv = 0; lv <= 18; ++lv) {
            if (s.level_hist[lv] > 0) std::cout << "L" << lv << ":" << s.level_hist[lv] << " ";
        }
        std::cout << "\n";
        auto rej = s.top_rejects;
        std::sort(rej.begin(), rej.end(), [](const FoldRejectEntry &a, const FoldRejectEntry &b) {
            return a.total_rejects > b.total_rejects;
        });
        std::cout << "    Top reject containers: ";
        for (size_t k = 0; k < std::min<size_t>(8, rej.size()); ++k) {
            if (k > 0) std::cout << ", ";
            std::cout << rej[k].name << "(T=" << rej[k].true_rejects << "/E=" << rej[k].env_rejects << ")";
        }
        std::cout << "\n";

        // 统计连续相同天气段数量（只看用到的 rain_zone）
        int eq_wx = 0;
        for (size_t i = 1; i < model.weather.size(); ++i) {
            if (model.weather[i].evap_rate_ms == model.weather[i - 1].evap_rate_ms &&
                    model.weather[i].rain_rates_ms == model.weather[i - 1].rain_rates_ms) {
                ++eq_wx;
            }
        }
        std::cout << "    Weather segs=" << model.weather.size() << " | identical_adj=" << eq_wx << "\n";
    }
    std::cout << "\n";
}

void run_fold_benchmark() {
    std::cout << "[Fold Benchmark] Synthetic (20-C, 200-C) + Representative Real Islands\n";
    auto weather = generate_10yr_weather();
    std::string err;

    // 1. 20-C 30d (1s vs folded) & 10y (60s vs folded)
    {
        auto b = build_complex_island(false, false, false, false);
        auto w = ContainerWorld::try_create(b.graph, weather, b.actions, err);
        CHECK(w != nullptr, err);
        const double t_s = (2.0 * 365.0 + 185.0) * kSecPerDay;
        const double t_e = (2.0 * 365.0 + 215.0) * kSecPerDay;
        WorldState prep;
        w->make_initial_state(b.init_volumes, prep, err);
        AdvanceOptions oF; oF.folded = true;
        w->advance_to(prep, t_s, oF, err);

        WorldState r1 = prep, f1 = prep;
        AdvanceOptions o1; o1.folded = false; o1.unfolded_dt_s = 1.0;
        const auto a0 = std::chrono::steady_clock::now();
        CHECK(w->advance_to(r1, t_e, o1, err), err);
        const double ms_1s = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a0).count();
        const auto b0 = std::chrono::steady_clock::now();
        CHECK(w->advance_to(f1, t_e, oF, err), err);
        const double ms_f30 = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - b0).count();
        const auto d30 = compare_states(b.graph, r1, f1);

        WorldState r60, f10;
        w->make_initial_state(b.init_volumes, r60, err);
        w->make_initial_state(b.init_volumes, f10, err);
        AdvanceOptions o60; o60.folded = false; o60.unfolded_dt_s = 60.0;
        const auto c0 = std::chrono::steady_clock::now();
        CHECK(w->advance_to(r60, kTenYearsSec, o60, err), err);
        const double ms_60s = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
        w->reset_stats();
        const auto d0 = std::chrono::steady_clock::now();
        CHECK(w->advance_to(f10, kTenYearsSec, oF, err), err);
        const double ms_f10 = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - d0).count();
        const auto st10 = w->last_stats();
        const auto d10 = compare_states(b.graph, r60, f10);
        std::cout << "  20-C  30d(1s vs F): " << ms_1s << " / " << ms_f30 << " ms (" << (ms_1s / std::max(0.05, ms_f30))
                  << "x) max_rel=" << std::scientific << d30.max_vol_rel
                  << " ev=" << (d30.event_seq_match ? "EXACT" : d30.first_event_mismatch) << "\n" << std::fixed;
        std::cout << "  20-C  10y(60s vs F): " << ms_60s << " / " << ms_f10 << " ms (" << (ms_60s / std::max(0.05, ms_f10))
                  << "x) max_rel=" << std::scientific << d10.max_vol_rel
                  << " ev=" << (d10.event_seq_match ? "EXACT" : d10.first_event_mismatch)
                  << " lin=" << st10.linear_steps << " bisect=" << st10.bisections << " exp_b=" << st10.exp_cache_builds << "\n" << std::fixed;
        CHECK(d30.max_vol_rel < 1e-5 && d30.event_seq_match);
        CHECK(d10.max_vol_rel < 1e-6 && d10.event_seq_match);
    }

    // 2. 200-C 10y ST vs MT
    {
        GraphDef g;
        std::vector<double> init_v;
        for (int b = 0; b < 10; ++b) {
            int32_t d_id = -1, v_id = -1, f_id = -1;
            append_basin_to_graph(g, init_v, (b % 3 == 0), (b % 2 == 0), false, 0.6 + 0.15 * b, d_id, v_id, f_id);
        }
        auto ws = ContainerWorld::try_create(g, weather, {}, err);
        auto wm = ContainerWorld::try_create(g, weather, {}, err);
        WorldState s1, s10;
        ws->make_initial_state(init_v, s1, err);
        wm->make_initial_state(init_v, s10, err);
        AdvanceOptions o1; o1.folded = true; o1.num_threads = 1;
        AdvanceOptions o10; o10.folded = true; o10.num_threads = 10;
        const auto a0 = std::chrono::steady_clock::now();
        CHECK(ws->advance_to(s1, kTenYearsSec, o1, err), err);
        const double ms1 = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a0).count();
        wm->reset_stats();
        const auto b0 = std::chrono::steady_clock::now();
        CHECK(wm->advance_to(s10, kTenYearsSec, o10, err), err);
        const double ms10 = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - b0).count();
        const auto st = wm->last_stats();
        const bool be = states_bit_exact(s1, s10);
        CHECK(be, "200-C ST vs MT BitExact");
        std::cout << "  200-C 10y: 1T=" << ms1 << " ms | 10T=" << ms10 << " ms | BE=" << (be ? "YES" : "NO")
                  << " lin=" << st.linear_steps << " bisect=" << st.bisections << " exp_b=" << st.exp_cache_builds << "\n";
    }

    // 3. Representative real islands: 0, 1, 2, 5, 18, 20, 30, 38
    const std::string dir = R"(D:\Project\My\Zhouzhu\build\p1-review-20261224\all)";
    std::cout << "\n  Real Islands (30d 60s vs F | 10y F 1T/8T):\n";
    for (int id : {0, 1, 2, 5, 18, 20, 30, 38}) {
        IslandPackageSpec spec;
        spec.dir_path = dir;
        spec.island = id;
        zhouzhu::island_data::IslandPackage pkg;
        if (!load_island_package_from_dir(spec, pkg, err)) {
            std::cerr << "  [FAIL] island-" << id << " load failed: " << err << "\n";
            ++g_failures;
            continue;
        }
        IslandContainerModel model;
        CHECK(build_island_container_model(pkg, IslandAdapterOptions{}, model, err), err);
        auto w1 = ContainerWorld::try_create(model.graph, model.weather, {}, err);
        auto w8 = ContainerWorld::try_create(model.graph, model.weather, {}, err);
        auto wu = ContainerWorld::try_create(model.graph, model.weather, {}, err);
        WorldState s1, s8, su;
        w1->make_initial_state(model.init_volumes_m3, s1, err);
        w8->make_initial_state(model.init_volumes_m3, s8, err);
        wu->make_initial_state(model.init_volumes_m3, su, err);
        const double init_v = compute_total_stored_volume(s1);
        const double t_30d = 30.0 * kSecPerDay;
        const double t_10y = 10.0 * 336.0 * kSecPerDay;

        AdvanceOptions oU; oU.folded = false; oU.unfolded_dt_s = 60.0; oU.num_threads = 8;
        AdvanceOptions oF1; oF1.folded = true; oF1.num_threads = 1;
        AdvanceOptions oF8; oF8.folded = true; oF8.num_threads = 8;

        const auto tu0 = std::chrono::steady_clock::now();
        CHECK(wu->advance_to(su, t_30d, oU, err), err);
        const double ms_u30 = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tu0).count();
        const auto tf0 = std::chrono::steady_clock::now();
        CHECK(w8->advance_to(s8, t_30d, oF8, err), err);
        const double ms_f30 = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tf0).count();
        CHECK(w1->advance_to(s1, t_30d, oF1, err), err);
        const auto d30 = compare_states(model.graph, su, s8);

        w1->reset_stats();
        const auto t1_0 = std::chrono::steady_clock::now();
        CHECK(w1->advance_to(s1, t_10y, oF1, err), err);
        const double ms_1t = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1_0).count();
        w8->reset_stats();
        const auto t8_0 = std::chrono::steady_clock::now();
        CHECK(w8->advance_to(s8, t_10y, oF8, err), err);
        const double ms_8t = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t8_0).count();
        const auto st8 = w8->last_stats();
        const bool be = states_bit_exact(s1, s8);
        const double res = compute_mass_residual(s8, init_v);

        CHECK(be, "island-" + std::to_string(id) + " 1T==8T BitExact");
        CHECK(d30.max_vol_rel < 1e-5, "island-" + std::to_string(id) + " 30d max_rel");
        CHECK(d30.event_seq_match, "island-" + std::to_string(id) + " 30d events: " + d30.first_event_mismatch);
        CHECK(std::abs(res) < 1.0, "island-" + std::to_string(id) + " 10y mass res");

        std::cout << "    island-" << std::setw(2) << id
                  << " (C=" << std::setw(3) << model.graph.containers.size() << ",D=" << std::setw(3) << model.graph.doors.size()
                  << "): 30d " << std::setw(6) << ms_u30 << "/" << std::setw(5) << ms_f30 << "ms ("
                  << (ms_u30 / std::max(0.05, ms_f30)) << "x) rel=" << std::scientific << d30.max_vol_rel
                  << " ev=" << (d30.event_seq_match ? "EXACT" : "DIFF")
                  << " | 10y 1T=" << std::fixed << ms_1t << "ms 8T=" << ms_8t << "ms"
                  << " lin=" << st8.linear_steps << " bisect=" << st8.bisections << " exp_b=" << st8.exp_cache_builds
                  << " res=" << std::scientific << res << " BE=" << (be ? "YES" : "NO") << "\n" << std::fixed;
    }
    std::cout << "\n";
}

} // namespace

void test_external_event_driven_and_slot_reuse() {
    std::cout << "[Test 10] External Event-Driven API, WeatherSpan, Slot Reuse (200 cycles), take_events & FoldSummary\n";
    std::string err;

    // 1. 无预设天气/无预设动作轻量构造 + 外部 WeatherSpan 推进，与预装模式完全等价
    GraphDef g;
    g.containers.push_back({"BasinA", {{0, 10.0, 100.0, 20.0}, {1000.0, 20.0, 100.0, 20.0}},
            150.0, 1.0, 0.0, -1, 0, {{"A_wet", 0, 0.0, true, true}}});
    g.containers.push_back({"BasinB", {{0, 0.0, 100.0, 20.0}, {1000.0, 10.0, 100.0, 20.0}},
            0.0, 1.0, 0.0, -1, 0, {{"B_wet", 0, 0.0, true, true}}});
    g.doors.push_back({"A->B", 0, 1, 11.0, 2.0, false, false, 0.0});

    std::vector<WeatherSegment> wx = {
        {0.0, 300.0, 1.0e-7, {2.0e-3}},
        {300.0, 900.0, 2.0e-7, {0.0}},
    };

    auto w_pre = ContainerWorld::try_create(g, wx, {}, err);
    CHECK(w_pre != nullptr, err);
    WorldState s_pre;
    CHECK(w_pre->make_initial_state({200.0, 0.0}, s_pre, err), err);

    auto w_ext = ContainerWorld::try_create(g, err);
    CHECK(w_ext != nullptr, err);
    WorldState s_ext;
    CHECK(w_ext->make_initial_state({200.0, 0.0}, s_ext, err), err);

    AdvanceOptions opt;
    opt.folded = true;
    CHECK(w_pre->advance_to(s_pre, 900.0, opt, err), err);
    CHECK(w_ext->advance_to(s_ext, 300.0, WeatherSpan{wx.data(), 1}, opt, err), err);
    CHECK(w_ext->advance_to(s_ext, 900.0, WeatherSpan{wx.data() + 1, 1}, opt, err), err);
    double max_rel = 0.0;
    for (size_t i = 0; i < s_pre.volumes_m3.size(); ++i) {
        const double d = std::abs(s_pre.volumes_m3[i] - s_ext.volumes_m3[i]);
        const double sc = std::max({1.0, std::abs(s_pre.volumes_m3[i]), std::abs(s_ext.volumes_m3[i])});
        max_rel = std::max(max_rel, d / sc);
    }
    CHECK(max_rel < 1e-12, "外部 WeatherSpan 分片推进应与预装天气等价");
    CHECK(s_ext.next_action_idx == 0, "外部事件驱动路径不依赖脚本游标");

    // 2. 空切片 WeatherSpan（零雨零蒸发）+ 只读折叠摘要 Dormant / Folded / Transient
    auto w_sum = ContainerWorld::try_create(g, err);
    CHECK(w_sum != nullptr, err);
    WorldState s_sum;
    CHECK(w_sum->make_initial_state({0.0, 0.0}, s_sum, err), err);
    auto fs0 = w_sum->inspect_fold_summary(s_sum);
    CHECK(fs0.size() == 1 && fs0[0].mode == ComponentFoldMode::Dormant, "全干零入流应报告 Dormant");
    auto fs_rain = w_sum->inspect_fold_summary(s_sum, WeatherSpan{wx.data(), 1});
    CHECK(fs_rain.size() == 1 && fs_rain[0].mode == ComponentFoldMode::Folded, "有外部降雨切片应报告 Folded");

    // 验证 Transient 摘要（可变门槛边界处于侵蚀中）
    GraphDef gd;
    gd.containers.push_back({"Hi", {{0, 10.0, 100.0, 0.0}, {1000.0, 20.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
    gd.containers.push_back({"Lo", {{0, 0.0, 100.0, 0.0}, {1000.0, 10.0, 100.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
    DoorDef ed;
    ed.name = "ErodibleEdge"; ed.a = 0; ed.b = 1; ed.sill_m = 12.0; ed.conductance = 5.0;
    ed.erodible_boundary = true; ed.base_sill_m = 10.0; ed.max_conductance = 20.0;
    ed.pressure_limit_head_m = 19.0; ed.erode_rate = 0.01; ed.collapse_wear_frac = 0.5;
    gd.doors.push_back(ed);
    auto wd = ContainerWorld::try_create(gd, err);
    CHECK(wd != nullptr, err);
    WorldState sd;
    CHECK(wd->make_initial_state({400.0, 0.0}, sd, err), err);
    CHECK(wd->advance_to(sd, 1.0, WeatherSpan{}, opt, err), err);
    auto fsd = wd->inspect_fold_summary(sd);
    CHECK(fsd.size() == 1 && fsd[0].mode == ComponentFoldMode::Transient, "激活侵蚀边界应报告 Transient");

    // 3. 模拟水魔法 200 轮：建临时容器（reuse_retired_slots=true）-> 转移水 -> 推进 -> 倒回并归档
    GraphDef gm;
    gm.containers.push_back({"Lake", {{0, 0.0, 500.0, 0.0}, {5000.0, 10.0, 500.0, 0.0}}, 0.0, 0.0, 0.0, -1, 0, {}});
    auto wm = ContainerWorld::try_create(gm, err);
    CHECK(wm != nullptr, err);
    WorldState sm;
    CHECK(wm->make_initial_state({1000.0}, sm, err), err);
    const double init_v = compute_total_stored_volume(sm);

    size_t peak_c = 0;
    size_t peak_d = 0;
    for (int iter = 0; iter < 200; ++iter) {
        const int32_t cslot = wm->find_reusable_container_slot(sm);
        const int32_t dslot = wm->find_reusable_door_slot(sm);
        const int32_t tmp_idx = (cslot >= 0) ? cslot : static_cast<int32_t>(wm->graph().containers.size());
        if (iter > 0) {
            CHECK(cslot == 1, "第 2 轮起必须复用容器空槽 1，避免墓碑膨胀");
            CHECK(dslot == 0, "第 2 轮起必须复用门空槽 0，避免墓碑膨胀");
        }
        auto mut = std::make_shared<TopologyMutation>();
        mut->reuse_retired_slots = true;
        mut->add_containers.push_back({"SpellOrb",
                {{0, 5.0, 10.0, 0.0}, {100.0, 15.0, 10.0, 0.0}},
                0.0, 0.0, 0.0, -1, 0, {{"orb_wet", 0, 0.0, true, true}}});
        mut->add_doors.push_back({"OrbLink", tmp_idx, 0, 10.0, 0.5, false, false, 0.0});
        CHECK(wm->apply_event_now(sm, {sm.t_s, ActionKind::AddTopology, -1, -1, 0.0, 0.0, "spawn_orb", mut}, err), err);
        CHECK(wm->apply_event_now(sm, {sm.t_s, ActionKind::TransferVolume, 0, tmp_idx, 50.0, 0.0, "lift"}, err), err);
        CHECK(wm->advance_to(sm, sm.t_s + 5.0, WeatherSpan{}, opt, err), err);
        CHECK(wm->apply_event_now(sm, {sm.t_s, ActionKind::RetireContainer, tmp_idx, 0, 0.0, 0.0, "dismiss_orb"}, err), err);
        auto drained = take_events(sm);
        CHECK(!drained.empty() && sm.events.empty(), "take_events 应取出并清空增量事件");
        peak_c = std::max(peak_c, wm->graph().containers.size());
        peak_d = std::max(peak_d, wm->graph().doors.size());
    }
    CHECK(wm->graph().containers.size() == 2 && peak_c == 2, "200 轮建毁后容器数组大小必须恒定为 2");
    CHECK(wm->graph().doors.size() == 1 && peak_d == 1, "200 轮建毁后门数组大小必须恒定为 1");
    const double res = compute_mass_residual(sm, init_v);
    CHECK(std::abs(res) < 1e-11, "200 轮空槽复用后质量守恒残差须 < 1e-11");

    // 4. 空槽复用状态经 ZZCW v3 快照存读续算验证
    const std::string snap = wm->save_state(sm);
    auto wm2 = ContainerWorld::try_create(gm, err);
    CHECK(wm2 != nullptr, err);
    WorldState sm2;
    CHECK(wm2->load_snapshot(snap, sm2, err), err);
    CHECK(wm2->graph().containers.size() == 2 && wm2->graph().containers[1].retired, "ZZCW v3 须恢复已归档容器槽");
    CHECK(wm2->graph().doors.size() == 1 && wm2->graph().doors[0].retired, "ZZCW v3 须恢复已归档门槽");
    CHECK(wm2->find_reusable_container_slot(sm2) == 1 && wm2->find_reusable_door_slot(sm2) == 0,
            "恢复后须继续可复用空槽");

    std::cout << "  PASS (max_rel=" << max_rel << ", 200 cycles containers=" << peak_c
              << ", doors=" << peak_d << ", res=" << res << ", snap=" << snap.size() << " B)\n";
}

int main(int argc, char **argv) {
    std::cout << std::unitbuf << std::fixed << std::setprecision(4);
    if (argc > 1 && std::string_view(argv[1]) == "--test7") {
        test_real_island_6068_1_integration();
        return g_failures > 0 ? 1 : 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--profile-6068") {
        profile_island_6068_1();
        return g_failures > 0 ? 1 : 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--stress-islands") {
        stress_all_39_islands();
        return g_failures > 0 ? 1 : 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--fold-diagnose") {
        diagnose_folding();
        return g_failures > 0 ? 1 : 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--fold-benchmark") {
        run_fold_benchmark();
        return g_failures > 0 ? 1 : 0;
    }
    std::cout << "=====================================================================\n";
    std::cout << "  Zhouzhu Pure-Container Liquid Water Core Library Tests (Step 1)\n";
    std::cout << "=====================================================================\n\n";

    test_validation_and_codec();
    test_ten_year_complex_island_and_30d_1s();
    test_200_containers_multithread();
    test_pump_loop_and_non_metzler_guard();
    test_chained_sky_islands_and_large_chain();
    test_queries_and_live_interventions();
    test_real_island_6068_1_integration();
    test_continuous_point_source_sink();
    test_dynamic_topology_mutations();
    test_external_event_driven_and_slot_reuse();

    if (g_failures > 0) {
        std::cerr << "FAILED: " << g_failures << " check(s) failed.\n";
        return 1;
    }
    std::cout << "ALL CHECKS PASSED!\n";
    return 0;
}
