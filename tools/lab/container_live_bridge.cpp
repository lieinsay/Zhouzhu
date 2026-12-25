// 纯容器液态水实况桥接工具（方案 A）：
//   1. serve-demo           启动带实时推进 + 休眠岛 + 本机只读 HTTP 观察口的无头模拟进程
//   2. inspect-archive      严格只读扫描真实 world_data 世界存档中的 liquid_water 记录
//   3. export-archive-scene 严格只读导出指定作用域的同构场景 JSON（可选 --dump-zzcw）
//   4. seed-sample-world    生成含活跃动态改图岛 + DormantClean 休眠岛的真实样本世界存档

#include "liquid_water/container/island_adapter.h"
#include "liquid_water/container/live_observer_server.h"
#include "liquid_water/container/live_telemetry.h"
#include "liquid_water/container/solver.h"
#include "liquid_water/container/state_codec.h"
#include "liquid_water/container/types.h"
#include "liquid_water/container/world_data_adapter.h"
#include "world_data/crypto_json.h"
#include "world_data/module_persistence.h"
#include "world_data/world_data_service.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

namespace fs = std::filesystem;
namespace cw = zhouzhu::liquid_water::container;
namespace wd = zhouzhu::world_data;

namespace {

constexpr double kTenYearsSec = 10.0 * cw::kSecPerYear;
constexpr double kWeatherSegSec = 6.0 * cw::kSecPerHour;
constexpr int kTotalWeatherSegs = static_cast<int>(kTenYearsSec / kWeatherSegSec);
constexpr double kWaterfallDelaySec = 10.1;

std::atomic<bool> g_stop_requested{false};

void handle_signal(int) {
    g_stop_requested.store(true);
}

struct PresetDef {
    std::string id;
    std::string title;
    std::string subtitle;
    int32_t calendar_year_days = 365;
    int32_t opening_day = 0;
    double opening_seconds = 0.0;
    std::string data_note;
    int32_t portable_container_idx = -1;
    cw::GraphDef graph;
    std::vector<cw::WeatherSegment> weather;
    std::vector<cw::ActionDef> actions;
    std::vector<double> init_volumes;
    std::vector<cw::ContainerGeomMeta> container_geom;
    std::vector<cw::DoorGeomMeta> door_geom;
};

std::vector<cw::WeatherSegment> generate_10yr_weather(uint64_t seed = 424242ULL) {
    std::vector<cw::WeatherSegment> w(kTotalWeatherSegs);
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> u01(0.0, 1.0);
    for (int s = 0; s < kTotalWeatherSegs; ++s) {
        const double t0 = s * kWeatherSegSec;
        const double day = t0 / cw::kSecPerDay;
        const int year = static_cast<int>(day / cw::kDaysPerYear);
        const double doy = std::fmod(day, cw::kDaysPerYear);

        const double season = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * (doy - 30.0) / cw::kDaysPerYear);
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
        w[s].evap_rate_ms = (evap_mm_day * 1e-3) / cw::kSecPerDay;
        w[s].rain_rates_ms = {
            (rain_mm_hr * 1e-3) / cw::kSecPerHour,
            (twin_rain_mm_hr * 1e-3) / cw::kSecPerHour
        };
    }
    return w;
}

PresetDef build_basin_net_preset() {
    PresetDef p;
    p.id = "basin-net-stub";
    p.title = "多容器水网 · 边界突发测试桩";
    p.subtitle = "19 容器 / 18 接触边界 · 实时推进与休眠岛对照";
    p.weather = generate_10yr_weather(424242ULL);

    auto add_c = [&](cw::ContainerDef c) -> int32_t {
        const int32_t id = static_cast<int32_t>(p.graph.containers.size());
        p.graph.containers.push_back(std::move(c));
        return id;
    };
    auto add_d = [&](cw::DoorDef d) -> int32_t {
        const int32_t id = static_cast<int32_t>(p.graph.doors.size());
        p.graph.doors.push_back(std::move(d));
        return id;
    };

    const int32_t c_hill = add_c({"高地汇水盆",
            {{0, 60, 0, 0}, {80000, 62, 200000, 200000}, {400000, 68, 500000, 500000}, {2000000, 80, 500000, 500000}},
            2.0e6, 0.35, 1.5e-7, -1, 0, {}});
    const int32_t c_upper = add_c({"上湖",
            {{0, 44, 0, 0}, {150000, 48, 45000, 45000}, {300000, 50.5, 65000, 65000}, {1200000, 58, 120000, 120000}},
            80000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_tcanal = add_c({"湖间连通槽",
            {{0, 47.5, 0, 0}, {4000, 49.5, 2000, 2000}, {30000, 58, 3500, 3500}},
            2000, 1.0, 0.0, -1, 0, {}});
    const int32_t c_twin = add_c({"姐妹湖",
            {{0, 45, 0, 0}, {100000, 48, 35000, 35000}, {220000, 50.5, 50000, 50000}, {900000, 58, 90000, 90000}},
            250000, 1.0, 2e-8, -1, 1, {}});
    const int32_t c_r1a = add_c({"上游阶梯槽段一",
            {{0, 40, 0, 0}, {8000, 41, 8000, 8000}, {60000, 44.5, 16000, 16000}, {400000, 52, 25000, 25000}},
            12000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_r1b = add_c({"上游阶梯槽段二",
            {{0, 34, 0, 0}, {8000, 35, 8000, 8000}, {60000, 38.5, 16000, 16000}, {400000, 46, 25000, 25000}},
            12000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_r1c = add_c({"上游阶梯槽段三",
            {{0, 28, 0, 0}, {8000, 29, 8000, 8000}, {60000, 32.5, 16000, 16000}, {400000, 40, 25000, 25000}},
            12000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_res = add_c({"主蓄水盆",
            {{0, 18, 0, 0}, {80000, 21.5, 30000, 30000}, {220000, 24.5, 55000, 55000},
             {340000, 26.5, 70000, 70000}, {1200000, 34, 120000, 120000}},
            60000, 1.0, 1e-8, -1, 0, {}});
    const int32_t c_tsoil = add_c({"支流下渗土层",
            {{0, 12, 0, 0}, {50000, 15, 20000, 20000}, {300000, 20, 20000, 20000}},
            0, 0.2, 4e-7, -1, 0, {}});
    const int32_t c_tcan = add_c({"支流渗水通道",
            {{0, 21, 0, 0}, {1500, 22, 1500, 2500}, {15000, 25, 2500, 4000}},
            1500, 1.0, 8e-5, c_tsoil, 0, {}});
    const int32_t c_tbasin = add_c({"支流高地盆地",
            {{0, 19, 0, 0}, {5000, 19.5, 10000, 10000}, {40000, 21, 25000, 25000}},
            20000, 1.0, 2e-6, c_tsoil, 0, {}});
    const int32_t c_bypass = add_c({"侧向分流槽",
            {{0, 15, 0, 0}, {12000, 17, 6000, 6000}, {120000, 23, 12000, 12000}},
            0, 1.0, 0.0, -1, 0,
            {{"侧向分流槽过水激活", 0, 0.0, true, false}}});
    const int32_t c_lowr = add_c({"下游河道",
            {{0, 10, 0, 0}, {24000, 12, 12000, 12000}, {42000, 13, 18000, 18000},
             {180000, 16.5, 40000, 40000}, {1000000, 24, 80000, 80000}},
            15000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_lsoil = add_c({"低洼下渗土层",
            {{0, 8, 0, 0}, {80000, 10, 30000, 30000}, {400000, 14, 30000, 30000}},
            0, 0.2, 5e-7, -1, 0, {}});
    const int32_t c_lowland = add_c({"低洼干盆地",
            {{0, 11.2, 0, 0}, {50, 11.205, 12000, 12000}, {15000, 12.2, 25000, 25000},
             {55000, 13.0, 50000, 50000}, {400000, 17.0, 100000, 100000}},
            0, 1.0, 1.2e-5, c_lsoil, 0,
            {{"低洼干盆地越线", 1, 0.0, true, true}}});
    const int32_t c_bucket = add_c({"封闭移动容器",
            {{0, 100.0, 0.05, 0.0}, {0.02, 100.4, 0.05, 0.0}, {0.05, 101.0, 0.05, 0.0}},
            0, 1.0, 0.0, -1, 0, {}});
    const int32_t c_gsoil = add_c({"坡地下渗土层",
            {{0, 15, 0, 0}, {100, 17, 10, 10}, {1000, 20, 10, 10}},
            0, 0.2, 5e-6, -1, 0, {}});
    const int32_t c_splash = add_c({"干坡浅凹台",
            {{0, 20.0, 10, 10}, {0.05, 20.005, 10, 10}, {5.0, 20.5, 10, 10}},
            0, 1.0, 4e-5, c_gsoil, 0,
            {{"干坡浅凹台退干", 0, 0.0, false, true}}});
    const int32_t c_downhill = add_c({"下坡漫流面",
            {{0, 18.0, 15, 15}, {2.0, 18.1, 20, 20}, {50.0, 19.0, 40, 40}},
            0, 1.0, 4e-5, c_gsoil, 0,
            {{"下坡漫流面漫水", 0, 0.0, true, true}}});

    add_d({"高地汇流口", c_hill, c_upper, 61.5, 6.5, false, false, 0.0});
    add_d({"上湖连通口", c_upper, c_tcanal, 48.0, 8.0, true, false, 0.0});
    add_d({"姐妹湖连通口", c_tcanal, c_twin, 48.0, 8.0, true, false, 0.0});
    add_d({"上湖溢流口", c_upper, c_r1a, 49.0, 4.5, false, false, 0.0});
    add_d({"阶梯河跌水口一", c_r1a, c_r1b, 40.0, 6.0, false, false, 0.0});
    add_d({"阶梯河跌水口二", c_r1b, c_r1c, 34.0, 6.0, false, false, 0.0});
    add_d({"阶梯河入盆口", c_r1c, c_res, 28.0, 6.0, false, false, 0.0});

    cw::DoorDef main_boundary;
    main_boundary.name = "主挡水边界";
    main_boundary.a = c_res;
    main_boundary.b = c_lowr;
    main_boundary.sill_m = 26.0;
    main_boundary.conductance = 12.0;
    main_boundary.erodible_boundary = true;
    main_boundary.base_sill_m = 19.0;
    main_boundary.max_conductance = 75.0;
    main_boundary.pressure_limit_head_m = 26.8;
    main_boundary.erode_rate = 0.004;
    main_boundary.collapse_wear_frac = 0.30;
    add_d(main_boundary);

    add_d({"主盆底孔通道", c_res, c_lowr, 20.5, 1.4, false, false, 0.0});
    add_d({"主盆表层溢流口", c_res, c_lowr, 24.5, 10.0, false, false, 0.0});
    const int32_t id_trib = add_d({"支流取水口", c_res, c_tcan, 19.5, 0.35, false, false, 0.0});
    add_d({"支流末端出口", c_tcan, c_tbasin, 21.2, 1.5, false, false, 0.0});
    add_d({"支流高地回流口", c_tbasin, c_lowr, 20.5, 2.0, false, false, 0.0});
    add_d({"侧向分流入口", c_res, c_bypass, 23.8, 0.0, false, false, 0.0});
    add_d({"分流槽悬崖出口", c_bypass, -1, 15.0, 35.0, false, true, kWaterfallDelaySec});
    add_d({"低洼盆地漫流边", c_lowr, c_lowland, 13.0, 28.0, true, false, 0.0});
    const int32_t id_cliff = add_d({"主河道悬崖出口", c_lowr, -1, 10.2, 12.0, false, true, kWaterfallDelaySec});
    add_d({"干坡浅凹溢流边", c_splash, c_downhill, 20.005, 0.8, false, false, 0.0});

    p.actions.push_back({10.0 * cw::kSecPerDay, cw::ActionKind::SetEvapFactor, c_bucket, -1, 0.0, 0.0, "封闭容器盖盖（零蒸发）"});
    p.actions.push_back({10.0 * cw::kSecPerDay + 1.0, cw::ActionKind::TransferVolume, c_upper, c_bucket, 0.020, 0.0, "封闭容器从上湖装水 20L"});
    p.actions.push_back({210.0 * cw::kSecPerDay, cw::ActionKind::SetEvapFactor, c_bucket, -1, 1.0, 0.0, "封闭容器开盖（恢复蒸发）"});
    p.actions.push_back({220.0 * cw::kSecPerDay, cw::ActionKind::TransferVolume, c_bucket, c_splash, 0.010, 0.0, "向干坡浅凹台泼水 10L"});
    p.actions.push_back({(365.0 + 50.0) * cw::kSecPerDay, cw::ActionKind::InjectExternalVolume, c_splash, -1, 0.500, 0.0, "向干坡浅凹台倾倒 500L"});
    p.actions.push_back({(365.0 + 200.0) * cw::kSecPerDay, cw::ActionKind::SetDoorConductance, id_cliff, -1, 0.0, 0.0, "关闭主河道悬崖出口"});
    p.actions.push_back({(365.0 + 200.0) * cw::kSecPerDay + 30.0, cw::ActionKind::SetDoorConductance, id_cliff, -1, 12.0, 0.0, "重开主河道悬崖出口"});
    p.actions.push_back({(6.0 * 365.0 + 60.0) * cw::kSecPerDay, cw::ActionKind::SetDoorConductance, id_trib, -1, 1.2, 0.0, "调大支流取水口开度至 1.2"});
    std::stable_sort(p.actions.begin(), p.actions.end(),
            [](const cw::ActionDef &x, const cw::ActionDef &y) { return x.t_s < y.t_s; });

    p.init_volumes.assign(p.graph.containers.size(), 0.0);
    p.init_volumes[c_hill] = 100000.0;
    p.init_volumes[c_upper] = 240000.0;
    p.init_volumes[c_tcanal] = 3500.0;
    p.init_volumes[c_twin] = 175000.0;
    p.init_volumes[c_r1a] = 10000.0;
    p.init_volumes[c_r1b] = 10000.0;
    p.init_volumes[c_r1c] = 10000.0;
    p.init_volumes[c_res] = 150000.0;
    p.init_volumes[c_tbasin] = 10000.0;
    p.init_volumes[c_lowr] = 20000.0;
    p.portable_container_idx = c_bucket;
    return p;
}

PresetDef build_pump_loop_preset() {
    PresetDef p;
    p.id = "pump-loop";
    p.title = "落水驱动回抽闭环";
    p.subtitle = "高位蓄水塔盆 → 落水驱动槽 → 低位承接水池 (η=0.55)";
    p.weather = {{0.0, kTenYearsSec, 0.0, {0.0, 0.0}}};
    p.graph.containers.push_back({"高位蓄水塔盆",
            {{0, 20.0, 0, 0}, {500.0, 25.0, 100.0, 0.0}, {1200.0, 32.0, 120.0, 0.0}},
            800.0, 1.0, 0.0, -1, 0,
            {{"高位塔盆低水位线 (50m³)", -1, 50.0, true, true}}});
    p.graph.containers.push_back({"低位承接水池",
            {{0, 0.0, 0, 0}, {1000.0, 5.0, 200.0, 0.0}, {2400.0, 12.0, 250.0, 0.0}},
            1200.0, 1.0, 0.0, -1, 0, {}});
    p.graph.doors.push_back({"落水驱动槽", 0, 1, 20.0, 0.20, false, false, 0.0});
    p.graph.return_edges.push_back({"水力机械回抽端口 (η=0.55)", 0, 1, 0, 0.55});
    p.init_volumes = {500.0, 200.0};
    return p;
}

PresetDef build_stacked_islands_preset() {
    PresetDef p;
    p.id = "stacked-islands";
    p.title = "上下双浮空岛 · 500m 瀑布串联";
    p.subtitle = "上岛(510~568m) 与下岛(8~28m) 绑定同一因果组";
    p.weather = generate_10yr_weather(424242ULL);

    auto add_c = [&](cw::ContainerDef c) -> int32_t {
        const int32_t id = static_cast<int32_t>(p.graph.containers.size());
        p.graph.containers.push_back(std::move(c));
        return id;
    };
    auto add_d = [&](cw::DoorDef d) -> int32_t {
        const int32_t id = static_cast<int32_t>(p.graph.doors.size());
        p.graph.doors.push_back(std::move(d));
        return id;
    };

    const int32_t c_up_hill = add_c({"上岛高地汇水盆",
            {{0, 560, 0, 0}, {80000, 562, 2e5, 2e5}, {4e5, 568, 5e5, 5e5}, {1.6e6, 578, 5e5, 5e5}},
            2.2e6, 0.35, 1.5e-7, -1, 0, {}});
    const int32_t c_up_res = add_c({"上岛主蓄水盆",
            {{0, 518, 0, 0}, {180000, 521.5, 45000, 45000}, {340000, 526.0, 70000, 70000}, {1.2e6, 534, 1.2e5, 1.2e5}},
            80000, 1.0, 1e-8, -1, 0, {}});
    const int32_t c_up_riv = add_c({"上岛出流槽段",
            {{0, 510, 0, 0}, {20000, 512, 12000, 12000}, {160000, 516, 35000, 35000}, {600000, 522, 60000, 60000}},
            15000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_dn_recv = add_c({"下岛瀑布承接湖",
            {{0, 20, 0, 0}, {100000, 22, 40000, 40000}, {400000, 28, 80000, 80000}, {1.2e6, 35, 1.2e5, 1.2e5}},
            40000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_dn_riv = add_c({"下岛主河道",
            {{0, 10, 0, 0}, {30000, 12.5, 15000, 15000}, {50000, 13.5, 20000, 20000}, {250000, 17.5, 50000, 50000}, {900000, 24, 80000, 80000}},
            15000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_dn_soil = add_c({"下岛下渗土层",
            {{0, 8, 0, 0}, {80000, 10, 30000, 30000}, {4e5, 14, 30000, 30000}},
            0, 0.2, 5e-7, -1, 0, {}});
    const int32_t c_dn_low = add_c({"下岛低洼干盆地",
            {{0, 11.5, 0, 0}, {50, 11.505, 12000, 12000}, {20000, 12.5, 25000, 25000}, {60000, 13.5, 50000, 50000}, {4e5, 17.5, 1e5, 1e5}},
            0, 1.0, 1.2e-5, c_dn_soil, 0,
            {{"下岛低洼干盆地越线", 1, 0.0, true, true}}});

    add_d({"上岛汇流口", c_up_hill, c_up_res, 561.5, 7.0, false, false, 0.0});
    cw::DoorDef hboundary;
    hboundary.name = "上岛主挡水边界";
    hboundary.a = c_up_res;
    hboundary.b = c_up_riv;
    hboundary.sill_m = 526.0;
    hboundary.conductance = 12.0;
    hboundary.erodible_boundary = true;
    hboundary.base_sill_m = 519.0;
    hboundary.max_conductance = 85.0;
    hboundary.pressure_limit_head_m = 526.8;
    hboundary.erode_rate = 0.005;
    hboundary.collapse_wear_frac = 0.30;
    add_d(hboundary);
    add_d({"上岛底孔通道", c_up_res, c_up_riv, 520.5, 1.5, false, false, 0.0});
    add_d({"上岛溢流口", c_up_res, c_up_riv, 524.8, 7.0, false, false, 0.0});
    add_d({"跨岛 500m 悬崖瀑布口", c_up_riv, c_dn_recv, 510.2, 22.0, false, false, 0.0});
    add_d({"承接湖出流口", c_dn_recv, c_dn_riv, 21.0, 18.0, false, false, 0.0});
    add_d({"下岛低洼漫流边", c_dn_riv, c_dn_low, 13.5, 30.0, true, false, 0.0});
    add_d({"下岛外部悬崖出口", c_dn_riv, -1, 10.2, 14.0, false, true, kWaterfallDelaySec});

    p.graph.causal_links.push_back({c_up_riv, c_dn_recv});
    p.init_volumes = {100000.0, 200000.0, 15000.0, 80000.0, 20000.0, 0.0, 0.0};
    return p;
}

bool build_island_6068_1_preset(const std::string &island_dir, PresetDef &r_out, std::string &r_error) {
    cw::IslandPackageSpec spec;
    spec.dir_path = island_dir;
    zhouzhu::island_data::IslandPackage pkg;
    if (!cw::load_island_package_from_dir(spec, pkg, r_error)) {
        return false;
    }
    cw::IslandContainerModel model;
    if (!cw::build_island_container_model(pkg, {}, model, r_error)) {
        return false;
    }
    r_out.id = "island-6068-1";
    r_out.title = "外部实测数据 · 6068-1（只读）";
    r_out.subtitle = "181 容器 / 201 接触边界 / 19 独立连通分组";
    r_out.calendar_year_days = model.calendar_year_days;
    r_out.opening_day = model.opening_day;
    r_out.opening_seconds = model.opening_seconds;
    r_out.data_note = model.data_note;
    r_out.graph = std::move(model.graph);
    r_out.weather = std::move(model.weather);
    r_out.init_volumes = std::move(model.init_volumes_m3);
    r_out.container_geom = std::move(model.container_geom);
    r_out.door_geom = std::move(model.door_geom);
    return true;
}

bool load_preset_by_id(const std::string &id, const std::string &island_dir, PresetDef &r_out, std::string &r_error) {
    if (id == "basin-net-stub") { r_out = build_basin_net_preset(); return true; }
    if (id == "pump-loop") { r_out = build_pump_loop_preset(); return true; }
    if (id == "stacked-islands") { r_out = build_stacked_islands_preset(); return true; }
    if (id == "island-6068-1") { return build_island_6068_1_preset(island_dir, r_out, r_error); }
    r_error = "不支持的预设 ID: " + id;
    return false;
}

std::vector<PresetDef> load_known_presets(const std::string &island_dir) {
    std::vector<PresetDef> list;
    list.push_back(build_basin_net_preset());
    list.push_back(build_pump_loop_preset());
    list.push_back(build_stacked_islands_preset());
    if (!island_dir.empty()) {
        PresetDef isl;
        std::string err;
        if (build_island_6068_1_preset(island_dir, isl, err)) {
            list.push_back(std::move(isl));
        }
    }
    return list;
}

const PresetDef *match_preset_by_digest(const std::vector<PresetDef> &presets, const std::string &digest) {
    for (const auto &p : presets) {
        if (cw::format_graph_dependency_digest(cw::graph_schema_hash(p.graph)) == digest) {
            return &p;
        }
    }
    return nullptr;
}

std::string get_arg_value(int argc, char **argv, const std::string &flag, const std::string &def = "") {
    for (int i = 1; i + 1 < argc; ++i) {
        if (flag == argv[i]) return argv[i + 1];
    }
    return def;
}

void write_file_binary(const std::string &path, const std::string &bytes) {
    std::ofstream out(fs::u8path(path), std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
}

int cmd_serve_demo(int argc, char **argv) {
    const uint16_t port = static_cast<uint16_t>(std::stoi(get_arg_value(argc, argv, "--port", "4194")));
    const std::string preset_id = get_arg_value(argc, argv, "--preset", "basin-net-stub");
    const std::string island_dir = get_arg_value(argc, argv, "--island-dir", "game/planet/seed42/groups/6068");
    const double rate = std::stod(get_arg_value(argc, argv, "--rate", "3600"));
    const double max_sim_s = std::stod(get_arg_value(argc, argv, "--max-sim-s", "-1"));
    const std::string dump_final = get_arg_value(argc, argv, "--dump-final", "");

    PresetDef preset;
    std::string err;
    if (!load_preset_by_id(preset_id, island_dir, preset, err)) {
        std::cerr << err << "\n";
        return 1;
    }

    auto live_world = cw::ContainerWorld::try_create(preset.graph, preset.weather, preset.actions, err);
    if (!live_world) {
        std::cerr << "创建活跃求解器失败: " << err << "\n";
        return 1;
    }
    cw::WorldState live_state;
    if (!live_world->make_initial_state(preset.init_volumes, live_state, err)) {
        std::cerr << "初始化活跃态失败: " << err << "\n";
        return 1;
    }
    const double init_vol = cw::compute_total_stored_volume(live_state);
    const double init_energy_mj = live_world->total_potential_energy_j(live_state) * 1e-6;

    // 同时挂载一个休眠岛作用域，验证监控绝不会唤醒休眠岛
    auto dorm_world = cw::ContainerWorld::try_create(build_pump_loop_preset().graph, err);
    cw::WorldState dorm_state;
    if (!dorm_world || !dorm_world->make_initial_state({0.0, 0.0}, dorm_state, err)) {
        std::cerr << "创建休眠对照岛失败: " << err << "\n";
        return 1;
    }

    const std::string active_scope_id = (preset_id == "island-6068-1") ? "island:6068:1" : ("demo:" + preset_id);
    const std::string dormant_scope_id = "island:6068:dormant";
    std::mutex mu;

    cw::LiveObserverCallbacks cbs;
    cbs.status_json = [&]() -> std::string {
        std::lock_guard<std::mutex> lk(mu);
        std::ostringstream out;
        out << "{\"service\":\"zhouzhu.liquid_water.live.v1\",\"readonly\":true";
        out << ",\"sim_time_s\":"; cw::detail_telemetry::write_json_num(out, live_state.t_s);
        out << ",\"active_scopes\":[{\"scope_id\":"; cw::detail_telemetry::write_json_str(out, active_scope_id);
        out << ",\"preset_id\":"; cw::detail_telemetry::write_json_str(out, preset.id);
        out << ",\"title\":"; cw::detail_telemetry::write_json_str(out, preset.title);
        out << ",\"dormant_clean\":false,\"t_s\":"; cw::detail_telemetry::write_json_num(out, live_state.t_s);
        out << ",\"fold_summary\":" << cw::serialize_fold_summary_json(*live_world, live_state) << "}]";
        out << ",\"dormant_scopes\":[{\"scope_id\":"; cw::detail_telemetry::write_json_str(out, dormant_scope_id);
        out << ",\"preset_id\":\"pump-loop\",\"title\":\"休眠对照岛（零算力）\",\"dormant_clean\":true,\"settled_at_us\":0"
            << ",\"fold_summary\":" << cw::serialize_fold_summary_json(*dorm_world, dorm_state) << "}]}";
        return out.str();
    };
    cbs.scene_json = [&](const std::string &scope) -> cw::LiveHttpResponse {
        std::lock_guard<std::mutex> lk(mu);
        const std::string use_scope = scope.empty() ? active_scope_id : scope;
        if (use_scope == active_scope_id) {
            cw::LiveTelemetrySource src;
            src.scope_id = active_scope_id;
            src.preset_id = preset.id;
            src.title = preset.title;
            src.subtitle = preset.subtitle;
            src.origin_label = "实时模拟进程 127.0.0.1:" + std::to_string(port) + "（只读）";
            src.observation_mode = "live";
            src.calendar_year_days = preset.calendar_year_days;
            src.opening_day = preset.opening_day;
            src.opening_seconds = preset.opening_seconds;
            src.world = live_world.get();
            src.state = &live_state;
            src.initial_volume_m3 = init_vol;
            src.initial_energy_mj = init_energy_mj;
            src.container_geom = &preset.container_geom;
            src.door_geom = &preset.door_geom;
            src.init_volumes_m3 = &preset.init_volumes;
            src.data_note = preset.data_note;
            src.portable_container_idx = preset.portable_container_idx;
            src.settled_at_us = static_cast<int64_t>(std::llround(live_state.t_s * 1.0e6));
            return {200, cw::serialize_live_scene_json(src)};
        }
        if (use_scope == dormant_scope_id) {
            cw::LiveTelemetrySource src;
            src.scope_id = dormant_scope_id;
            src.preset_id = "pump-loop";
            src.title = "休眠对照岛（零算力）";
            src.subtitle = "观察绝不会唤醒休眠岛";
            src.origin_label = "实时模拟进程 127.0.0.1:" + std::to_string(port) + "（休眠只读）";
            src.observation_mode = "live";
            src.world = dorm_world.get();
            src.state = &dorm_state;
            src.dormant_clean = true;
            return {200, cw::serialize_live_scene_json(src)};
        }
        return {404, "{\"error\":\"未找到指定实时作用域\"}"};
    };
    cbs.snapshot_json = [&](const std::string &scope) -> cw::LiveHttpResponse {
        std::lock_guard<std::mutex> lk(mu);
        const std::string use_scope = scope.empty() ? active_scope_id : scope;
        const cw::ContainerWorld *w = nullptr;
        const cw::WorldState *st = nullptr;
        std::string pid;
        if (use_scope == active_scope_id) {
            w = live_world.get();
            st = &live_state;
            pid = preset.id;
        } else if (use_scope == dormant_scope_id) {
            w = dorm_world.get();
            st = &dorm_state;
            pid = "pump-loop";
        } else {
            return {404, "{\"error\":\"未找到指定实时作用域\"}"};
        }
        const std::string zzcw = w->save_state(*st);
        std::ostringstream out;
        out << "{\"ok\":true,\"scope_id\":"; cw::detail_telemetry::write_json_str(out, use_scope);
        out << ",\"preset_id\":"; cw::detail_telemetry::write_json_str(out, pid);
        out << ",\"t_s\":"; cw::detail_telemetry::write_json_num(out, st->t_s);
        out << ",\"base_schema_hash\":"; cw::detail_telemetry::write_json_str(out, std::to_string(w->base_graph_schema_hash()));
        out << ",\"zzcw_b64\":"; cw::detail_telemetry::write_json_str(out, cw::encode_base64(zzcw));
        out << '}';
        return {200, out.str()};
    };

    cw::LiveObserverServer server;
    if (!server.start(port, std::move(cbs), err)) {
        std::cerr << err << "\n";
        return 1;
    }

    std::cout << "{\"ok\":true,\"service\":\"zhouzhu.liquid_water.live.v1\",\"port\":" << port
              << ",\"scope_id\":"; cw::detail_telemetry::write_json_str(std::cout, active_scope_id);
    std::cout << ",\"preset_id\":"; cw::detail_telemetry::write_json_str(std::cout, preset.id);
    std::cout << "}" << std::endl;

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    cw::AdvanceOptions adv_opt;
    adv_opt.folded = true;
    const double tick_real_s = 0.05;
    const double tick_sim_s = std::max(1.0, rate * tick_real_s);
    while (!g_stop_requested.load()) {
        double target = 0.0;
        {
            std::lock_guard<std::mutex> lk(mu);
            target = live_state.t_s + tick_sim_s;
            if (max_sim_s > 0.0 && target > max_sim_s) {
                target = max_sim_s;
            }
            if (target > live_state.t_s + 1e-9) {
                if (!live_world->advance_to(live_state, target, adv_opt, err)) {
                    std::cerr << "推进失败: " << err << "\n";
                    server.stop();
                    return 2;
                }
            }
            if (max_sim_s > 0.0 && live_state.t_s >= max_sim_s - 1e-9) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(tick_real_s * 1000.0)));
    }

    server.stop();
    if (!dump_final.empty()) {
        std::ostringstream out;
        out << "{\"t_s\":"; cw::detail_telemetry::write_json_num(out, live_state.t_s);
        out << ",\"events\":" << live_state.events.size();
        out << ",\"dormant_t_s\":"; cw::detail_telemetry::write_json_num(out, dorm_state.t_s);
        out << ",\"dormant_stored\":"; cw::detail_telemetry::write_json_num(out, cw::compute_total_stored_volume(dorm_state));
        out << ",\"volumes\":[";
        for (size_t i = 0; i < live_state.volumes_m3.size(); ++i) {
            if (i > 0) out << ',';
            out << std::setprecision(17) << live_state.volumes_m3[i];
        }
        out << "]}";
        write_file_binary(dump_final, out.str());
    }
    return 0;
}

int cmd_inspect_archive(int argc, char **argv) {
    const std::string world_dir = get_arg_value(argc, argv, "--world-dir");
    const std::string island_dir = get_arg_value(argc, argv, "--island-dir", "game/planet/seed42/groups/6068");
    if (world_dir.empty()) {
        std::cerr << "{\"ok\":false,\"error\":\"缺少 --world-dir\"}\n";
        return 1;
    }
    std::unique_ptr<wd::WorldDataService> svc;
    wd::OpenRecoveryReport rec;
    std::string err;
    if (!wd::WorldDataService::open_world(fs::u8path(world_dir), svc, rec, err)) {
        std::ostringstream o;
        o << "{\"ok\":false,\"error\":"; cw::detail_telemetry::write_json_str(o, err); o << "}\n";
        std::cout << o.str();
        return 1;
    }
    const auto presets = load_known_presets(island_dir);
    const auto records = svc->list_module_records("liquid_water");
    std::ostringstream out;
    out << "{\"ok\":true,\"world_id\":"; cw::detail_telemetry::write_json_str(out, svc->manifest().world.id);
    out << ",\"display_name\":"; cw::detail_telemetry::write_json_str(out, svc->manifest().world.display_name);
    out << ",\"revision\":" << svc->current_revision();
    out << ",\"records\":[";
    for (size_t i = 0; i < records.size(); ++i) {
        if (i > 0) out << ',';
        const auto &m = records[i];
        const PresetDef *matched = match_preset_by_digest(presets, m.dependency_digest);
        out << "{\"scope_key\":"; cw::detail_telemetry::write_json_str(out, m.scope.canonical_key());
        out << ",\"disposition\":"; cw::detail_telemetry::write_json_str(out, wd::module_record_disposition_name(m.disposition));
        out << ",\"settled_at_us\":" << m.settled_at_us;
        out << ",\"schema_version\":" << m.schema_version;
        out << ",\"payload_bytes\":" << m.payload_bytes;
        out << ",\"dependency_digest\":"; cw::detail_telemetry::write_json_str(out, m.dependency_digest);
        out << ",\"preset_hint\":"; cw::detail_telemetry::write_json_str(out, matched ? matched->id : "");
        out << '}';
    }
    out << "]}\n";
    std::cout << out.str();
    return 0;
}

int cmd_export_archive_scene(int argc, char **argv) {
    const std::string world_dir = get_arg_value(argc, argv, "--world-dir");
    const std::string scope_key = get_arg_value(argc, argv, "--scope");
    const std::string island_dir = get_arg_value(argc, argv, "--island-dir", "game/planet/seed42/groups/6068");
    const std::string dump_zzcw = get_arg_value(argc, argv, "--dump-zzcw", "");
    if (world_dir.empty() || scope_key.empty()) {
        std::cout << "{\"ok\":false,\"error\":\"缺少 --world-dir 或 --scope\"}\n";
        return 1;
    }

    std::unique_ptr<wd::WorldDataService> svc;
    wd::OpenRecoveryReport rec;
    std::string err;
    if (!wd::WorldDataService::open_world(fs::u8path(world_dir), svc, rec, err)) {
        std::ostringstream o;
        o << "{\"ok\":false,\"error\":"; cw::detail_telemetry::write_json_str(o, err); o << "}\n";
        std::cout << o.str();
        return 1;
    }

    const auto records = svc->list_module_records("liquid_water");
    const wd::ModuleRecordMeta *found_meta = nullptr;
    for (const auto &m : records) {
        if (m.scope.canonical_key() == scope_key) {
            found_meta = &m;
            break;
        }
    }
    if (!found_meta) {
        std::cout << "{\"ok\":false,\"error\":\"存档中未找到指定的 liquid_water 作用域\"}\n";
        return 1;
    }

    const auto presets = load_known_presets(island_dir);
    const PresetDef *preset = match_preset_by_digest(presets, found_meta->dependency_digest);
    if (!preset) {
        std::cout << "{\"ok\":false,\"error\":\"未能匹配该存档基准拓扑指纹对应的预设图\"}\n";
        return 1;
    }

    cw::ContainerWaterSaveAdapter adapter;
    adapter.set_scope_factory([&](const wd::SaveScope &, cw::GraphDef &r_g,
            std::vector<double> &r_vols, std::string &) {
        r_g = preset->graph;
        r_vols = preset->init_volumes;
        return true;
    });
    wd::WorldSaveCoordinator coord;
    if (!coord.register_participant(&adapter, err) ||
            !coord.load_scope(*svc, "liquid_water", found_meta->scope, err)) {
        std::ostringstream o;
        o << "{\"ok\":false,\"error\":"; cw::detail_telemetry::write_json_str(o, err); o << "}\n";
        std::cout << o.str();
        return 1;
    }

    auto *slot = adapter.find_slot(found_meta->scope);
    if (!slot || !slot->world) {
        std::cout << "{\"ok\":false,\"error\":\"按需恢复存档作用域失败\"}\n";
        return 1;
    }

    if (!dump_zzcw.empty()) {
        write_file_binary(dump_zzcw, slot->world->save_state(slot->live_state));
    }

    double init_vol = 0.0;
    for (double v : preset->init_volumes) init_vol += v;
    const bool is_dormant = (found_meta->disposition == wd::ModuleRecordDisposition::DormantClean);

    cw::LiveTelemetrySource src;
    src.scope_id = scope_key;
    src.preset_id = preset->id;
    src.title = preset->title;
    src.subtitle = is_dormant ? "真实世界存档 · 休眠洁净作用域（只读）" : "真实世界存档 · 权威快照（只读）";
    src.origin_label = "世界存档 " + svc->manifest().world.display_name + " (rev " + std::to_string(svc->current_revision()) + ")";
    src.observation_mode = "archive";
    src.calendar_year_days = preset->calendar_year_days;
    src.opening_day = preset->opening_day;
    src.opening_seconds = preset->opening_seconds;
    src.world = slot->world.get();
    src.state = &slot->live_state;
    src.initial_volume_m3 = init_vol;
    src.container_geom = &preset->container_geom;
    src.door_geom = &preset->door_geom;
    src.init_volumes_m3 = &preset->init_volumes;
    src.data_note = preset->data_note;
    src.portable_container_idx = preset->portable_container_idx;
    src.dormant_clean = is_dormant;
    src.settled_at_us = found_meta->settled_at_us;
    src.archive_world_slug = fs::u8path(world_dir).filename().u8string();
    src.archive_world_name = svc->manifest().world.display_name;
    src.archive_revision = svc->current_revision();

    std::cout << cw::serialize_live_scene_json(src) << "\n";
    return 0;
}

int cmd_seed_sample_world(int argc, char **argv) {
    const std::string world_dir = get_arg_value(argc, argv, "--world-dir");
    const std::string preset_id = get_arg_value(argc, argv, "--preset", "basin-net-stub");
    const std::string island_dir = get_arg_value(argc, argv, "--island-dir", "game/planet/seed42/groups/6068");
    const std::string name = get_arg_value(argc, argv, "--name", "只读存档观察样本");
    if (world_dir.empty()) {
        std::cerr << "{\"ok\":false,\"error\":\"缺少 --world-dir\"}\n";
        return 1;
    }

    PresetDef preset;
    std::string err;
    if (!load_preset_by_id(preset_id, island_dir, preset, err)) {
        std::cerr << err << "\n";
        return 1;
    }

    wd::NaturalBaselineSpec spec;
    spec.seed = 42;
    spec.generator_version = "absorbed-modular";
    spec.layout_revision = 5;
    spec.config_sha1 = wd::sha256_hex("cfg");
    spec.island_sha1 = wd::sha256_hex("isl");
    spec.planet_digest = wd::sha256_hex("planet");
    wd::WorldManifest m;
    m.genesis = wd::GenesisId::from_spec(spec);
    m.world.id = wd::generate_world_instance_id("water_obs");
    m.world.display_name = name;

    std::unique_ptr<wd::WorldDataService> svc;
    if (!wd::WorldDataService::create_world(fs::u8path(world_dir), m, svc, err)) {
        std::cerr << "创建样本世界失败: " << err << "\n";
        return 1;
    }

    cw::ContainerWaterSaveAdapter adapter;
    {
        cw::ContainerWaterSaveAdapter::Slot s1;
        s1.scope = wd::SaveScope::island(6068, 1);
        s1.baseline_volumes_m3 = preset.init_volumes;
        s1.world = cw::ContainerWorld::try_create(preset.graph, preset.weather, preset.actions, err);
        if (!s1.world || !s1.world->make_initial_state(preset.init_volumes, s1.live_state, err)) {
            std::cerr << "初始化活跃岛失败: " << err << "\n";
            return 1;
        }
        cw::AdvanceOptions opt;
        opt.folded = true;
        if (!s1.world->advance_to(s1.live_state, 3.0 * cw::kSecPerDay, opt, err)) {
            std::cerr << "推进样本活跃岛失败: " << err << "\n";
            return 1;
        }
        s1.dirty = true;
        adapter.emplace_slot(std::move(s1));

        cw::ContainerWaterSaveAdapter::Slot s2;
        s2.scope = wd::SaveScope::island(6068, 99);
        s2.baseline_volumes_m3 = preset.init_volumes;
        s2.world = cw::ContainerWorld::try_create(preset.graph, preset.weather, preset.actions, err);
        if (!s2.world || !s2.world->make_initial_state(preset.init_volumes, s2.live_state, err)) {
            std::cerr << "初始化休眠岛失败: " << err << "\n";
            return 1;
        }
        s2.dormant_clean = true;
        s2.dirty = true;
        adapter.emplace_slot(std::move(s2));
    }

    wd::WorldSaveCoordinator coord;
    uint64_t new_rev = 0;
    if (!coord.register_participant(&adapter, err) ||
            !coord.save_all(*svc, "seed_liquid_water_observation_sample", new_rev, err)) {
        std::cerr << "保存样本世界失败: " << err << "\n";
        return 1;
    }
    std::cout << "{\"ok\":true,\"revision\":" << new_rev << ",\"preset_id\":";
    cw::detail_telemetry::write_json_str(std::cout, preset_id);
    std::cout << "}\n";
    return 0;
}

} // namespace

int main(int argc, char **argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
    if (argc < 2) {
        std::cerr << "用法: zhouzhu_container_live_bridge <serve-demo|inspect-archive|export-archive-scene|seed-sample-world> ...\n";
        return 1;
    }
    const std::string cmd = argv[1];
    if (cmd == "serve-demo") return cmd_serve_demo(argc, argv);
    if (cmd == "inspect-archive") return cmd_inspect_archive(argc, argv);
    if (cmd == "export-archive-scene") return cmd_export_archive_scene(argc, argv);
    if (cmd == "seed-sample-world") return cmd_seed_sample_world(argc, argv);
    std::cerr << "未知子命令: " << cmd << "\n";
    return 1;
}
