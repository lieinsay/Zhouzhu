#pragma once

// P2 验收与调试台共用宿主输入、推进及只读采样。每个入口独立编译。
#include "liquid_water/opening.h"
#include "environment/weather.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <tuple>

namespace water_host {
namespace fs = std::filesystem;
namespace data = zhouzhu::island_data;
using namespace zhouzhu::liquid_water;
using namespace swe;
constexpr size_t budget = 384ull << 20;
void require(bool ok, const char *reason) {
    if (!ok) throw std::runtime_error(reason);
}

template<class T>
T number(std::string_view s) {
    T value{};
    const auto end = s.data() + s.size();
    const auto result = std::from_chars(s.data(), end, value);
    require(result.ec == std::errc{} && result.ptr == end, "无效数字");
    return value;
}

std::string read(const fs::path &path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto length = file.tellg();
    if (length <= 0) throw std::runtime_error("文件缺失、为空或不可读 " + path.u8string());
    std::string bytes(size_t(length), '\0');
    if (!file.seekg(0).read(bytes.data(), length)) throw std::runtime_error("读取失败 " + path.u8string());
    return bytes;
}

struct Tank final : DynamicBedSampler {
    uint64_t terrain_version() const override { return 1; }
    DynamicBedSample sample(double x, double z) const override {
        DynamicBedSample b;
        b.valid_land = x >= 0 && x < 128 && z >= 0 && z < 32;
        b.blocked = {x < 2, x >= 126, z < 2, z >= 30};
        b.manning_n = .03;
        return b;
    }
};

struct Scene {
    Opening opening;
    double x, z;
    std::string weather;
};

Scene tank() {
    MacroTerrain t;
    t.bed = std::make_shared<Tank>();
    t.initial_depth = [](double x, double, const auto &b) {
        return b.holds_water() ? (x < 64 ? 1. : .5) : 0.;
    };
    return {{t, {0, 0, 0, t.bed->terrain_version(), 0, 0.}}, 65., 17., "tank"};
}

std::pair<double, double> probe(const MacroTerrain &t) {
    const auto &body = *t.opening->body;
    const auto land = [&](double x, double z) {
        return t.bed->sample_cell(2 * std::floor(x / 2) + 1, 2 * std::floor(z / 2) + 1, 2).holds_water();
    };
    const auto reach = std::max_element(body.reaches.begin(), body.reaches.end(), [](const auto &a, const auto &b) {
        return a.stations.size() < b.stations.size();
    });
    if (reach != body.reaches.end() && !reach->stations.empty()) {
        const auto &mid = reach->stations[reach->stations.size() / 2];
        if (land(mid.x, mid.z)) return {mid.x, mid.z};
    }
    // 无河岛也能在真实陆面测试注水。按母网格从中心行向外找可持水的实床。
    for (int i = 0; i < body.rows; ++i) {
        const int row = body.rows / 2 + (i % 2 ? -(i + 1) / 2 : i / 2);
        const double z = body.z0_m + row * body.spacing_m;
        for (int j = 0; j < body.cols; ++j) {
            const double x = body.x0_m + ((j + body.cols / 2) % body.cols) * body.spacing_m;
            if (land(x, z)) return {x, z};
        }
    }
    throw std::runtime_error("母网格上找不到可持水的陆地探针");
}

Scene island(char **argv) {
    const fs::path group = fs::u8path(argv[2]);
    const auto dir = group / "watershed";
    const double day = number<double>(argv[6]);
    require(day >= 0 && day < INT32_MAX, "开局历日越界");
    const data::PackageIdentity expected{{number<uint64_t>(argv[3]), number<int>(argv[4]),
        number<int32_t>(argv[5]), argv[8], int(day), (day - int(day)) * skyisle::island::HydroInput::day_seconds}, argv[7]};
    const auto stem = "island-" + std::to_string(expected.hydro.island);
    const auto weather = read(dir / "weather.bin");
    const std::string version = argv[9];
    require((version == "ZWW1" || version == "ZWW2") && weather.substr(0, 4) == version,
            "weather.bin 版本不匹配");
    Climate climate;
    std::string error;
    if (!parse_climate(read(group / "weather.tsv"), climate, error)) throw std::runtime_error(error);
    require(climate.calendar.year_days == skyisle::island::HydroInput::year_days, "weather.tsv 历法年份不匹配");
    auto opening = try_open_island(expected, read(dir / "config.tsv"), read(dir / (stem + ".zib")),
                                   weather, read(dir / (stem + ".hydro")), climate.calendar, error);
    if (!opening) throw std::runtime_error(stem + " " + error);
    const auto [x, z] = probe(opening->terrain);
    return {std::move(*opening), x, z, version};
}

void advance(TiledMacroWater &water, double seconds) {
    const double end = water.audit().elapsed_s + seconds;
    const auto timeout = std::chrono::steady_clock::now() + std::chrono::minutes(2);
    while (water.audit().elapsed_s < end) {
        require(std::chrono::steady_clock::now() < timeout, "等待水窗推进超时");
        const auto step = water.advance_time(end - water.audit().elapsed_s);
        if (step.waiting_for_tiles) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        require(step.dt > 0 && water.audit().relative_mass(water.hydro_columns().audit) < mass_tolerance,
                "推进停滞或水账不平");
    }
}

struct Sample {
    double elapsed, stock, flight, supply, injected, pumped, rim, residual;
    double depth, vx, vz;
    sim::FoldState state;
    size_t units;

    // 库存单独按原水账口径比较。残差是每条轨自己的独立检查值。
    auto readings() const {
        return std::tie(elapsed, flight, supply, injected, pumped, rim, depth, vx, vz, state, units);
    }
};

Sample sample(const TiledMacroWater &water, const Scene &scene) {
    const auto &a = water.audit();
    const auto p = water.read(scene.x, scene.z);
    const auto &id = scene.opening.identity;
    const auto provider = DynamicWaterRuntime::observe_domain(water, int(id.node), id.island);
    const auto count = provider->collect_fold_snapshot().units.size();
    const auto fold = water.fold_report();
    const auto residual = a.relative_mass(water.hydro_columns().audit);
    require(count && p && std::isfinite(p->depth_m + p->vx_m_s + p->vz_m_s) && residual < mass_tolerance,
            "探针、折叠观测或水账无效");
    return {a.elapsed_s, a.current_m3, a.flight_m3, a.hydro_supply_m3, a.artificial_in_m3,
            a.pumped_m3, a.rim_outflow_m3, residual, p->depth_m, p->vx_m_s, p->vz_m_s, fold.state, count};
}

std::ostream &operator<<(std::ostream &out, const Sample &s) {
    return out << std::setprecision(17) << R"({"elapsed_s":)" << s.elapsed
        << R"(,"stock_m3":)" << s.stock << R"(,"flight_m3":)" << s.flight
        << R"(,"supply_m3":)" << s.supply << R"(,"injected_m3":)" << s.injected
        << R"(,"pumped_m3":)" << s.pumped << R"(,"rim_m3":)" << s.rim
        << R"(,"mass_error":)" << s.residual << R"(,"depth_m":)" << s.depth
        << R"(,"vx_m_s":)" << s.vx << R"(,"vz_m_s":)" << s.vz
        << R"(,"fold":")" << sim::fold_state_name(s.state) << R"(","units":)" << s.units << '}';
}

} // namespace water_host
