#include "gen_core.h"

#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <list>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "skyisle/island/build.hpp"
#include "skyisle/island/body_group.hpp"
#include "skyisle/island/climate.hpp"
#include "skyisle/island/generate.hpp"
#include "skyisle/island/resources.hpp"
#include "skyisle/planet/view.hpp"

#include "gen_export.h"
#include "island_hydro.h"
#include "py_format.h"
#include "watershed_archive.h"

#ifndef ZHOUZHU_GENERATOR_COMMIT
#define ZHOUZHU_GENERATOR_COMMIT "?"
#endif

using skyisle::Json;
using skyisle::pyround;
namespace fs = std::filesystem;
namespace isl = skyisle::island;
namespace pln = skyisle::planet;

namespace gen_core {

const char *generator_commit() {
    return ZHOUZHU_GENERATOR_COMMIT;
}

namespace {

double now_s() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

fs::path upath(const std::string &p_utf8) {
    return fs::u8path(p_utf8);
}

// datetime.now().isoformat(timespec="seconds")
std::string now_iso() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &tm);
    return buf;
}

#ifdef _WIN32
constexpr bool CRLF = true; // Python 的 write_text 在 Windows 上把 \n 写成 \r\n（stamp.json、world.json）
#else
constexpr bool CRLF = false;
#endif

Json generator_json() {
    Json g = Json::obj();
    g.set("root", "zhouzhu");
    g.set("commit", generator_commit());
    g.set("dirty", false);
    g.set("backend", "游戏内");
    return g;
}

Json seconds_json(const std::vector<std::pair<std::string, double>> &p_seconds) {
    Json s = Json::obj();
    for (const auto &kv : p_seconds) {
        s.set(kv.first, pyround(kv.second, 2));
    }
    return s;
}

std::string island_config_str(const GenConfig &p_config, const std::string &p_key, const std::string &p_fallback) {
    return p_config.island.gets(p_key, p_fallback);
}

gen_export::GroupMeta meta_of(const PlanetState &p_planet, int64_t p_node) {
    gen_export::GroupMeta m;
    m.node = p_node;
    m.seed = p_planet.seed;
    m.run = p_planet.run;
    m.cls = int(p_planet.world.islands.cls[size_t(p_node)]);
    m.tilt_deg = p_planet.world.planet.axial_tilt_deg;
    m.lapse_c_per_km = p_planet.config.planet.get("s04.climate.lapse_c_per_km", 6.0);
    m.snow_temp_c = p_planet.config.island.get("weather.snow_temp_c", 0.5);
    m.fog_surface_max_m = p_planet.config.island.get("weather.fog_surface_max_m", 800.0);
    m.stream_min_km2 = p_planet.config.island.get("hydro.stream_min_km2", 0.3);
    m.station_width_exp = p_planet.config.island.get("hydro.at_station_width_b", 0.26);
    m.station_depth_exp = p_planet.config.island.get("hydro.at_station_depth_f", 0.40);
    m.capture_topographic = p_planet.config.island.get("hydro.capture_topographic_v1", 0) != 0;
    m.capture_passes = int(p_planet.config.island.get("hydro.capture_topographic_passes", 1));
    m.reach_geometry = p_planet.config.island.get("hydro.reach_geometry_v1", 0) != 0;
    return m;
}

// 本群纯自然 NodeInputs：清零预画耕地份额与旧人口，保留 100% 原生植被。
isl::NodeInputs inputs_of(const PlanetState &p_planet, int64_t p_node) {
    isl::NodeInputs x = pln::node_inputs(p_planet.world.islands, p_planet.world.climate, p_node, p_planet.seed, p_planet.config.planet);
    x.arable_frac = 0.0;
    x.pop = 0.0;
    return x;
}

std::vector<double> group_lod_resolutions(const std::vector<double> &p_resolutions) {
    const std::vector<double> resolutions = p_resolutions.empty() ? std::vector<double>{ 2000.0 } : p_resolutions;
    for (double res : resolutions) {
        if (!std::isfinite(res) || res <= 0.0) {
            throw std::invalid_argument("粗版格距必须为正的有限米数");
        }
    }
    return resolutions;
}

std::vector<gen_export::LodEntry> encode_group_lods(int64_t p_node, const isl::Group &p_group, const std::vector<isl::LodBlock> &p_blocks) {
    std::vector<gen_export::LodEntry> lods;
    lods.reserve(p_blocks.size());
    for (const isl::LodBlock &block : p_blocks) {
        lods.push_back(gen_export::lod_entry(p_node, p_group, block));
    }
    return lods;
}

} // namespace

std::array<double, 3> precip_formula(const GenConfig &p_config) {
    return { p_config.island.get("climate.precip_mm_min", 150.0), p_config.island.get("climate.precip_mm_max", 4000.0),
        p_config.island.get("climate.precip_mm_exp", 1.3) };
}

std::vector<gen_export::LodEntry> group_lods(int64_t p_node, const isl::Group &p_group, const std::vector<double> &p_resolutions) {
    return encode_group_lods(p_node, p_group, isl::block_reduce_lods(p_group, group_lod_resolutions(p_resolutions)));
}

static isl::GeneratedGroup generate_group_impl(const PlanetState &p_planet, int64_t p_node, std::vector<gen_export::LodEntry> *r_lods,
        gen_export::WeatherEntry *r_weather, const std::vector<double> &p_resolutions, isl::GenerationOptions options = {}) {
    const GenConfig &cfg = p_planet.config;
    options.threads = cfg.threads();
    options.steps = std::min(options.steps, 4); // 纯自然生成：止步于第 4 步（无旧聚落步骤 5）
    if (r_lods) {
        options.lod_resolutions_m = group_lod_resolutions(p_resolutions);
    }
    const isl::NodeInputs x = inputs_of(p_planet, p_node);
    isl::GeneratedGroup result = isl::generate(x, p_planet.view, cfg.island, options);
    if (r_lods) {
        *r_lods = encode_group_lods(p_node, result.group, result.lods);
    }
    if (r_weather) {
        *r_weather = gen_export::weather_entry(p_node, result.group, meta_of(p_planet, p_node));
    }
    return result;
}

isl::Group generate_group(const PlanetState &p_planet, int64_t p_node, gen_export::LodEntry *r_lod, gen_export::WeatherEntry *r_weather) {
    std::vector<gen_export::LodEntry> lods;
    isl::Group g = generate_group_impl(p_planet, p_node, r_lod ? &lods : nullptr, r_weather, {}).group;
    if (r_lod) {
        *r_lod = std::move(lods.front());
    }
    return g;
}

isl::Group generate_group(const PlanetState &p_planet, int64_t p_node, std::vector<gen_export::LodEntry> &r_lods,
        gen_export::WeatherEntry &r_weather, const std::vector<double> &p_resolutions) {
    return generate_group_impl(p_planet, p_node, &r_lods, &r_weather, p_resolutions).group;
}

// 粗版：同 lod.build_lod（cpp 后端）——原生分辨率的地形 + 水系 → 四季、逐日曲线、一年的逐日天气（岸缘取水系之后主岛的 rim_m）→ 块降采样
void lod_only(const PlanetState &p_planet, int64_t p_node, gen_export::LodEntry &r_lod, gen_export::WeatherEntry &r_weather, double p_lod_res_m) {
    const GenConfig &cfg = p_planet.config;
    const isl::NodeInputs x = inputs_of(p_planet, p_node);
    isl::Group g = isl::build_terrain(x, p_planet.view, cfg.island, 0.0, cfg.threads());
    isl::finalize_islands(g);
    isl::build_hydro(g, p_planet.view, cfg.island, cfg.threads());
    isl::finalize_islands(g);
    // weather_year：build_climate → daily_curves → season_params → simulate_year（随机流 weather:0）
    g.clim = isl::build_climate(x, p_planet.view, cfg.island);
    g.daily = isl::daily_curves(g.clim, x);
    g.has_climate = true;
    g.wparams = isl::season_params(g.clim, cfg.island);
    skyisle::Rng r = isl::part_rng(x, "weather:0");
    g.weather = isl::simulate_year(r, g.clim, g.daily, g.wparams, x.height_m, cfg.island, g.islands[0].rim_j, x.lapse_c_per_km);
    g.year = 0;
    g.has_weather = true;
    const int f = gen_export::lod_factor(g.res_km * 1000.0, p_lod_res_m);
    const isl::LodBlock b = isl::block_reduce(g, f);
    r_lod = gen_export::lod_entry(p_node, g, b);
    r_weather = gen_export::weather_entry(p_node, g, meta_of(p_planet, p_node));
}

namespace {

bool write_lod_files(const PlanetState &p_planet, const std::string &p_lod_dir, const std::vector<gen_export::LodEntry> &p_lods, const gen_export::WeatherEntry &p_weather,
        std::string &r_error) {
    std::error_code ec;
    fs::create_directories(upath(p_lod_dir), ec);
    const std::string base = (upath(p_lod_dir) / std::to_string(p_weather.node)).u8string();
    // 天气先写：游戏看到 <节点>.bin 就去读 .wx
    if (!write_file(base + ".wx", gen_export::weather_bin({ p_weather }, precip_formula(p_planet.config), std::string()), r_error)) {
        return false;
    }
    return write_file(base + ".bin", gen_export::lods_bin(p_lods), r_error);
}

struct CacheEntry {
    std::string sha1;
    uint64_t seed = 0;
    std::shared_ptr<const PlanetState> state;
    std::shared_ptr<std::mutex> building;
};

std::mutex g_cache_mutex;
std::list<CacheEntry> g_cache; // 最近用的在前

} // namespace

// ---------------------------------------------------------------- 进度

void GenStatus::progress(const std::string &p_stage, double p_value, const std::string &p_text) {
    std::lock_guard<std::mutex> lock(mutex);
    state.stage = p_stage;
    state.progress = p_value < 0.0 ? 0.0 : (p_value > 1.0 ? 1.0 : p_value);
    state.text = p_text;
}

void GenStatus::event(const std::string &p_key, int64_t p_node, const std::string &p_text) {
    std::lock_guard<std::mutex> lock(mutex);
    state.events.push_back(Event{ p_key, p_node, p_text });
    state.text = p_text;
}

void GenStatus::finish(const std::vector<std::pair<std::string, double>> &p_seconds) {
    std::lock_guard<std::mutex> lock(mutex);
    state.done = true;
    state.progress = 1.0;
    state.seconds = p_seconds;
    state.text = "好了";
}

void GenStatus::fail(const std::string &p_error) {
    std::lock_guard<std::mutex> lock(mutex);
    state.failed = true;
    state.error = p_error;
    state.text = "出错：" + p_error;
}

bool GenStatus::settled() {
    std::lock_guard<std::mutex> lock(mutex);
    return state.done || state.failed;
}

GenStatus::Snapshot GenStatus::take() {
    std::lock_guard<std::mutex> lock(mutex);
    Snapshot s = state;
    state.events.clear();
    return s;
}

// ---------------------------------------------------------------- 行星层

std::shared_ptr<const PlanetState> planet_state(const GenConfig &p_config, uint64_t p_seed) {
    std::shared_ptr<std::mutex> building;
    {
        std::lock_guard<std::mutex> lock(g_cache_mutex);
        for (auto it = g_cache.begin(); it != g_cache.end(); ++it) {
            if (it->sha1 == p_config.sha1 && it->seed == p_seed) {
                if (it->state) {
                    g_cache.splice(g_cache.begin(), g_cache, it);
                    return g_cache.front().state;
                }
                building = it->building;
                break;
            }
        }
        if (!building) {
            building = std::make_shared<std::mutex>();
            g_cache.push_front(CacheEntry{ p_config.sha1, p_seed, nullptr, building });
        }
    }
    // 同一份只算一回：先拿到这把锁的算，后来的等它
    std::lock_guard<std::mutex> build_lock(*building);
    {
        std::lock_guard<std::mutex> lock(g_cache_mutex);
        for (CacheEntry &e : g_cache) {
            if (e.sha1 == p_config.sha1 && e.seed == p_seed && e.state) {
                return e.state;
            }
        }
    }
    const double t0 = now_s();
    auto ps = std::make_shared<PlanetState>();
    ps->config = p_config;
    ps->seed = p_seed;
    ps->run = "seed" + std::to_string(p_seed);
    ps->world = pln::run(p_config.planet, p_seed);
    ps->view = pln::planet_view(ps->world.planet, ps->world.islands, ps->world.climate, p_config.planet);
    ps->seconds = now_s() - t0;
    std::lock_guard<std::mutex> lock(g_cache_mutex);
    for (auto it = g_cache.begin(); it != g_cache.end(); ++it) {
        if (it->sha1 == p_config.sha1 && it->seed == p_seed) {
            it->state = ps;
            g_cache.splice(g_cache.begin(), g_cache, it);
            break;
        }
    }
    // 只留最近的两份（一份约 60 MB）
    while (g_cache.size() > 2 && g_cache.back().state) {
        g_cache.pop_back();
    }
    return ps;
}

bool has_planet_state(const GenConfig &p_config, uint64_t p_seed) {
    std::lock_guard<std::mutex> lock(g_cache_mutex);
    for (const CacheEntry &e : g_cache) {
        if (e.sha1 == p_config.sha1 && e.seed == p_seed && e.state) {
            return true;
        }
    }
    return false;
}

void clear_planet_states() {
    std::lock_guard<std::mutex> lock(g_cache_mutex);
    g_cache.remove_if([](const CacheEntry &e) { return bool(e.state); });
}

static isl::Group group_weather_source(const GenConfig &cfg, uint64_t seed, int node, double rim_m) {
    const auto planet = planet_state(cfg,seed);
    isl::Group group;
    group.inp = inputs_of(*planet,node);
    group.clim = isl::build_climate(group.inp,planet->view,cfg.island);
    group.daily = isl::daily_curves(group.clim,group.inp);
    group.wparams = isl::season_params(group.clim,cfg.island);
    group.islands.resize(1);
    group.islands[0].rim_j = rim_m;
    group.year = 0;
    return group;
}

void extend_group_weather(const GenConfig &cfg, uint64_t seed, int node, double rim_m, isl::LocalWaterForcing &weather, size_t days) {
    if (days <= weather.rain_mm.size()) return;
    const auto group=group_weather_source(cfg,seed,node,rim_m);
    isl::extend_watershed_weather(weather,group,cfg.island,days);
}

isl::WeatherYear group_weather_year(const GenConfig &cfg, uint64_t seed, int node, double rim_m, int year) {
    const auto group=group_weather_source(cfg,seed,node,rim_m);
    skyisle::Rng rng=isl::part_rng(group.inp,"weather:"+std::to_string(year));
    return isl::simulate_year(rng,group.clim,group.daily,group.wparams,group.inp.height_m,cfg.island,rim_m,group.inp.lapse_c_per_km);
}

// 原生地表和所有远景档取同一连续床面。固定 0 年 0 日投影，换日由游戏用水历求解，
// 确保走访日期和淘汰顺序不改变基底、存档坐标和远景内容。
static void project_body(const isl::IslandBody3D &body, const isl::LocalWaterForcing &weather,
        const isl::Group &group, gen_export::GroupMeta &meta) {
    if (meta.watershed_grid.empty()) {
        meta.watershed_grid.resize(group.height.size());
        meta.watershed_peaks.assign(group.islands.size(), -std::numeric_limits<double>::infinity());
    }
    const auto water = body.solve_water_moment(weather, 0, 0.);
    auto &peak = meta.watershed_peaks.at(body.island_id);
    const double step = body.spacing_m;
    const int r0 = int(std::llround((body.z0_m + group.y0*1000.)/step - .5));
    const int c0 = int(std::llround((body.x0_m - group.x0*1000.)/step - .5));
    for (int r=0; r<body.rows; ++r) for (int c=0; c<body.cols; ++c) {
        if (group.island_id(r0+r,c0+c) != body.island_id) continue;
        const double x=body.x0_m+c*step, z=body.z0_m+r*step;
        const auto s=body.sample_surface(x,z);
        if (!s.land) continue; // 岸线的亚格裁剪留给连续体，格心在外时沿用原生高度。
        auto &cell=meta.watershed_grid.at(size_t(r0+r)*group.W+c0+c);
        cell.height=float(s.ground_y);
        cell.lith=s.bedrock_lith;
        cell.wet=body.evaluate_continuous_water(x,z,s,water).second>0.;
        peak=std::max(peak,s.ground_y);
    }
    if (!std::isfinite(peak)) throw std::runtime_error("连续岛体没有可投影的陆地格心");
    meta.watershed_islands.push_back(body.island_id);
}

// ---------------------------------------------------------------- 一群

bool make_group(const PlanetState &p_planet, int64_t p_node, const std::string &p_out_dir, const std::string &p_lod_dir, const std::string &p_config_file,
        GenStatus *p_status, double p_p0, double p_p1, GroupTimes &r_times, std::string &r_error, const std::vector<double> &p_lod_resolutions,
        double p_calendar_day, int p_watershed_island, const std::string &p_checkpoint, bool p_previous_weather_year,
        uint64_t p_visit_bytes, std::optional<int> p_hydro_island) {
    const GenConfig &cfg = p_planet.config;
    const int64_t n_nodes = int64_t(p_planet.world.islands.n());
    if (p_node < 0 || p_node >= n_nodes) {
        r_error = "节点号 " + std::to_string(p_node) + " 超出范围 [0, " + std::to_string(n_nodes) + ")";
        return false;
    }
    const double span = p_p1 - p_p0;
    const double t0 = now_s();
    try {
        const bool visit = p_visit_bytes != 0;
        if (p_hydro_island) {
            if (!visit || *p_hydro_island < -1)
                throw std::invalid_argument("天然供水需要逐岛制包和有效的岛号");
            if (!(p_calendar_day >= 0. && p_calendar_day < isl::HydroInput::year_days))
                throw std::invalid_argument("逐岛天然供水的开局时刻超出首年天气");
            // 配置表可由游戏调用方改写。制包前核对实际参数，避免用旧文本给新结果签名。
            GenConfig parsed;
            std::string error;
            if (!parse_gen_config(cfg.text, parsed, error)) throw std::invalid_argument(error);
            const auto same = [](const skyisle::Config &a, const skyisle::Config &b) {
                return a.num == b.num && a.str == b.str && a.vec == b.vec;
            };
            if (cfg.sha1 != parsed.sha1 || cfg.island_sha1 != parsed.island_sha1 ||
                    !same(cfg.planet, parsed.planet) || !same(cfg.island, parsed.island) || !same(cfg.engine, parsed.engine))
                throw std::invalid_argument("天然供水的配置内容与 config.tsv 不匹配");
        }
        if (visit && (!cfg.generates_watersheds() || !p_lod_dir.empty() || p_watershed_island >= 0 || p_previous_weather_year))
            throw std::invalid_argument("分页走访需要完整群、内置粗版和行星流域配置");
        if (p_previous_weather_year && !cfg.generates_watersheds())
            throw std::invalid_argument("前期天气需要精细岛群的水文配置");
        if (!p_checkpoint.empty() && p_watershed_island<0)
            throw std::invalid_argument("恢复水情检查点需要指定一座精细岛");
        if (p_status) {
            p_status->progress("generate", p_p0 + 0.05 * span, "生成岛群 #" + std::to_string(p_node) + "：布局、地形、水系、气候、天气、聚落、资源");
        }
        const bool want_lod = visit || !p_lod_dir.empty() || !p_lod_resolutions.empty();
        std::vector<gen_export::LodEntry> lods;
        gen_export::WeatherEntry wx;
        auto meta = meta_of(p_planet, p_node);
        const fs::path out = upath(p_out_dir);
        if (out.filename().empty() || out.filename()=="." || out.filename()=="..") throw std::invalid_argument("岛群输出需要独立目录");
        std::error_code ec;
        if (!out.parent_path().empty()) fs::create_directories(out.parent_path());
        fs::path tmp;
        const auto tick=std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned sequence=0;;++sequence) {
            tmp=out.parent_path()/upath(out.filename().u8string()+".tmp-"+std::to_string(tick)+"-"+std::to_string(sequence));
            if (fs::create_directory(tmp)) break;
        }
        struct PendingGroup {
            fs::path dir;
            ~PendingGroup() { if (!dir.empty()) { std::error_code ignore; fs::remove_all(dir,ignore); } }
        } pending{tmp};
        const auto dir = tmp / "watershed";
        uint64_t remaining = p_visit_bytes;
        const auto charge = [&](size_t n) {
            if (visit && n > remaining) throw std::length_error("分页走访单群超过暂存字节上限");
            if (visit) remaining -= n;
        };
        const auto save = [&](const std::string &name, const std::string &data) {
            charge(data.size());
            if (!write_file((dir / name).u8string(), data, r_error)) throw std::runtime_error(r_error);
            return gen_export::watershed_checksum(reinterpret_cast<const uint8_t *>(data.data()), data.size());
        };
        uint32_t weather_checksum = 0;
        std::optional<isl::LocalWaterForcing> extended_weather;
        isl::GenerationOptions options;
        if (p_watershed_island>=0) {
            if (!cfg.generates_watersheds()) throw std::invalid_argument("指定精细岛需要流域配置");
            options.watershed_rock_islands=std::vector<int>{p_watershed_island};
        }
        Json formation=Json::arr();
        const bool direct=cfg.island.get("watershed.direct_formation",0)!=0;
        size_t island_index=0, island_count=0;
        const auto report_island = [&](int island, const std::string &detail) {
            if (!p_status) return;
            if (p_status->cancelled()) throw std::runtime_error("岛群生成已撤销");
            const double progress = island_count ? double(island_index) / island_count : 0.;
            p_status->progress("watershed", p_p0 + span*(0.05 + 0.55*progress),
                    "岛 " + std::to_string(island) + "（" + std::to_string(island_index+1) + "/" +
                    std::to_string(island_count) + "）" + detail);
        };
        if (p_status) options.watershed_progress = [&](size_t index, size_t count, int island, int refinement, double years) {
            island_index=index;
            island_count=count;
            report_island(island, "地貌加密 " + std::to_string(refinement) + " 倍，已演化 " + std::to_string(int64_t(years)) + " 年");
        };
        options.receive_watershed_bed = [&meta, &dir, &save, &extended_weather, &cfg, &weather_checksum, &report_island,
                &formation,&p_checkpoint,direct,t0,p_calendar_day,p_previous_weather_year,p_node,p_status](const isl::Group &group, const isl::WatershedBed &bed, const isl::LocalWaterForcing &source) {
            if (meta.watershed_islands.empty()) {
                fs::create_directories(dir);
                save("config.tsv", cfg.text);
                if (!(p_calendar_day >= 0 && p_calendar_day < std::numeric_limits<int>::max())) throw std::invalid_argument("水文历日无效");
                if (p_previous_weather_year || p_calendar_day >= double(source.rain_mm.size())) {
                    extended_weather = source;
                    if (p_previous_weather_year) isl::attach_previous_weather_year(*extended_weather,group,cfg.island);
                    isl::extend_watershed_weather(*extended_weather,group,cfg.island,size_t(p_calendar_day)+1);
                }
                weather_checksum = save("weather.bin", gen_export::watershed_weather_bin(extended_weather ? *extended_weather : source,p_node,cfg));
            }
            const auto &weather = extended_weather ? *extended_weather : source;
            const int island = bed.terrain.island;
            Json measurement=Json::obj();
            if (direct) {
                measurement.set("island",island);
                measurement.set("vertices",int64_t(bed.terrain.nodes.size()));
                measurement.set("triangles",int64_t(bed.terrain.triangles.size()));
                measurement.set("structural_epochs",bed.solid.steps);
                measurement.set("bed_ready_elapsed_s",now_s()-t0);
                measurement.set("rock_eroded_m3",bed.solid.fluvial);
                measurement.set("weathered_m3",bed.solid.weather);
                measurement.set("bed_export_m3",bed.solid.bed_out);
                measurement.set("fines_export_m3",bed.solid.fines_out);
                measurement.set("dissolved_m3",bed.solid.dissolved);
                measurement.set("loose_solid_change_m3",bed.solid.soil1-bed.solid.soil0);
                measurement.set("solid_residual_m3",bed.solid.residual);
                measurement.set("backwater_reassigned_solid_m3",bed.solid.backwater_reassigned_solid_m3);
                if (cfg.island.get("watershed.inlet_deltas",0)!=0) {
                    measurement.set("delta_basin_updates",bed.solid.delta_basins);
                    measurement.set("delta_inlet_groups",bed.solid.delta_inlets);
                    measurement.set("delta_retained_solid_m3",bed.solid.delta_retained_solid_m3);
                }
                if (cfg.island.get("watershed.direct_creep",0)!=0) {
                    measurement.set("hillslope_solid_transfer_m3",bed.solid.creep_solid_transfer_m3);
                    measurement.set("hillslope_substeps",bed.solid.creep_substeps);
                }
                if(cfg.island.get("watershed.shore_weathering",0)!=0 || cfg.island.get("watershed.recharge_weathering",0)!=0)
                    measurement.set("shore_weather_substeps",bed.solid.shore_weather_steps);
                if(cfg.island.get("watershed.recharge_weathering",0)!=0) {
                    measurement.set("submerged_lime_recharge_m3",bed.solid.submerged_lime_recharge_m3);
                    measurement.set("submerged_lime_dissolved_m3",bed.solid.submerged_lime_dissolved_m3);
                    measurement.set("max_recharge_survey_error_m3yr",bed.solid.max_recharge_survey_error_m3yr);
                }
                auto bank_record=[](const isl::ShoreExchange& bank) {
                    Json row=Json::obj();
                    row.set("eroded_rock_m3",bank.rock_m3);row.set("eroded_loose_solid_m3",bank.loose_m3);
                    row.set("settled_solid_m3",bank.settled_m3);row.set("exported_solid_m3",bank.exported_m3);
                    row.set("inner_bar_solid_m3",bank.bar_m3);row.set("contacts",bank.contacts);
                    row.set("peak_cut_m",bank.peak_cut_m);row.set("peak_x",bank.peak_x);row.set("peak_z",bank.peak_z);
                    return row;
                };
                if(cfg.island.get("watershed.river_banks",0)!=0)measurement.set("river_banks",bank_record(bed.solid.river_banks));
                if(cfg.island.get("watershed.lake_banks",0)!=0) {
                    auto row=bank_record(bed.solid.lake_banks);
                    row.set("max_fetch_m",bed.solid.lake_max_fetch_m);row.set("max_shields",bed.solid.lake_max_shields);
                    measurement.set("lake_banks",std::move(row));
                }
            }
            report_island(island, "保存成熟岩土");
            const auto suffix = "-" + std::to_string(island) + ".bin";
            const auto bed_checksum = save("bed" + suffix, gen_export::watershed_bed_bin(bed,p_node,cfg));
            const int day = int(p_calendar_day);
            const auto at = isl::watershed_moment(cfg.island, day, (p_calendar_day-day)*weather.day_seconds);
            auto state = isl::prepare_watershed_replay(bed.terrain,bed.forming_config,at);
            if (!p_checkpoint.empty()) {
                std::string checkpoint;
                if (!read_file(p_checkpoint,checkpoint)) throw std::runtime_error("无法读取水情起始检查点");
                gen_export::restore_watershed_checkpoint(state,reinterpret_cast<const uint8_t*>(checkpoint.data()),
                    checkpoint.size(),p_node,cfg,bed_checksum,weather_checksum);
                const double start=state.water.moment_day+state.water.moment_seconds/weather.day_seconds;
                if (start>p_calendar_day) throw std::invalid_argument("水情起始检查点晚于请求历日");
                if (direct) measurement.set("replayed_from_day",start);
            }
            const double water_start=now_s();
            std::function<void(int,double,double)> replay_progress;
            if (p_status) replay_progress = [&](int date,double,double) {
                report_island(island, "水文回放到第 " + std::to_string(date) + " 天");
            };
            isl::seek_watershed(state,bed.forming_config,weather,at,replay_progress);
            if (direct) {
                measurement.set("weather_replay_s",now_s()-water_start);
                formation.push(std::move(measurement));
            }
            gen_export::project_watershed_grid(group,state,meta);
            save("state" + suffix, gen_export::watershed_checkpoint_bin(state,p_node,cfg,bed_checksum,weather_checksum));
            meta.watershed_islands.push_back(island);
            meta.watershed_day = p_calendar_day;
        };
        const bool detailed = cfg.generates_watersheds();
        isl::GeneratedGroup result;
        double body_seconds = 0., project_seconds = 0.;
        if (visit) {
            fs::create_directories(dir);
            meta.island_bodies = true;
            std::string weather_bytes;
            if (p_hydro_island) {
                meta.watershed_day = p_calendar_day;
                meta.hydro_config_sha1 = cfg.sha1;
            }
            auto config = cfg.island;
            config.num["surface.alluvial_banks"] = 1.;
            config.num["surface.subsurface_network"] = 1.;
            result.group = isl::generate_body_group(inputs_of(p_planet,p_node),p_planet.view,config,cfg.threads(),
                [&](const isl::IslandBody3D &body, const isl::LocalWaterForcing &weather, const isl::Group &source) {
                    island_count = source.islands.size();
                    island_index = meta.watershed_islands.size();
                    report_island(body.island_id,"连续床面与 ZIB1 v5 分页");
                    if (!island_index) {
                        if (p_hydro_island && *p_hydro_island >= int(island_count))
                            throw std::invalid_argument("天然供水岛号超出本群范围");
                        save("config.tsv",cfg.text);
                        weather_bytes = gen_export::watershed_weather_bin(weather,p_node,cfg);
                        save("weather.bin",weather_bytes);
                    }
                    body_seconds += body.build_seconds;
                    const double projected_at = now_s();
                    project_body(body,weather,source,meta);
                    project_seconds += now_s() - projected_at;
                    const auto bytes = body.serialize_zib1(true);
                    const auto stem = "island-" + std::to_string(body.island_id);
                    const std::string zib(reinterpret_cast<const char *>(bytes.data()), bytes.size());
                    save(stem + ".zib", zib);
                    if (p_hydro_island && (*p_hydro_island == -1 || *p_hydro_island == body.island_id)) {
                        report_island(body.island_id, "生成天然供水 ZHY1");
                        const int day = int(p_calendar_day);
                        const isl::HydroIdentity expected{p_planet.seed, p_node, body.island_id,
                                cfg.island_sha1, day, (p_calendar_day - day) * weather.day_seconds};
                        // 重新打开交付字节，沿用量化后的床面、湖盆及前期天气。初态只回放一次。
                        const auto input = isl::HydroInput::build(gen_export::read_hydro_source(expected, zib, weather_bytes));
                        const auto hydro = input.encode();
                        save(stem + ".hydro", std::string(reinterpret_cast<const char *>(hydro.data()), hydro.size()));
                        meta.hydro_islands.push_back(body.island_id);
                    }
                });
            if (p_hydro_island && meta.hydro_islands.empty()) throw std::runtime_error("缺少选定的天然供水岛体");
            wx = gen_export::weather_entry(p_node,result.group,meta);
            result.group.has_settle = false;
            result.group.settle = skyisle::Json();
            for (size_t k = 0; k < result.group.landcover.size(); ++k) {
                if (result.group.landcover.v[k] == 7 || result.group.landcover.v[k] == 8) {
                    result.group.landcover.v[k] = 4;
                }
            }
        } else {
            result = generate_group_impl(p_planet, p_node, want_lod && !detailed ? &lods : nullptr, want_lod ? &wx : nullptr, p_lod_resolutions, std::move(options));
        }
        auto &group=result.group;
        for (size_t k=0;!meta.watershed_grid.empty() && k<group.height.size();++k) {
            const int id=group.island_id.v[k];
            if (id<0 || !std::isfinite(meta.watershed_peaks[id])) continue;
            if (meta.watershed_grid[k].lith<0) meta.watershed_peaks[id]=std::max(meta.watershed_peaks[id],group.height.v[k]);
            if ((group.landcover.v[k]==10 || group.landcover.v[k]==11) && group.landcover_before_water.size())
                group.landcover.v[k]=group.landcover_before_water.v[k];
        }
        for (int id:meta.watershed_islands) group.islands.at(id).peak_j=skyisle::pyround(meta.watershed_peaks[id],1);
        r_times.generate = now_s() - t0;
        const double t1 = now_s();
        if (p_status) {
            p_status->progress("export", p_p0 + 0.6 * span, "导出岛群 #" + std::to_string(p_node));
        }
        auto files = gen_export::group_files(group, meta);
        if (visit || cfg.island.get("watershed.compact_files",0)!=0) files.terrain_bin=gen_export::compact_terrain_bin(files.terrain_bin);
        const bool compact_rivers=visit || (cfg.island.get("watershed.compact_files",0)!=0 && cfg.island.get("watershed.direct_formation",0)>=2);
        if (compact_rivers) files.rivers_tsv=gen_export::compact_rivers_bin(files.rivers_tsv);
        if (want_lod && detailed) {
            std::vector<uint8_t> covered(group.islands.size());
            for (int id:meta.watershed_islands) covered[id]=1;
            for (size_t k=0;k<group.height.size();++k) {
                const int id=group.island_id.v[k];
                if (id<0 || !covered[id]) continue;
                const auto &cell=meta.watershed_grid[k];
                if (cell.lith>=0) group.height.v[k]=cell.height;
                group.lake.v[k]=cell.wet;
            }
            lods=group_lods(p_node,group,p_lod_resolutions);
        }
        const std::pair<const char *, const std::string *> parts[] = { { "terrain.bin", &files.terrain_bin }, { "weather.tsv", &files.weather_tsv },
            { "world.json", &files.world_json }, { "sites.tsv", &files.sites_tsv }, { "resources.tsv", &files.resources_tsv }, { compact_rivers?"rivers.bin":"rivers.tsv", &files.rivers_tsv },
            { "lakes.tsv", &files.lakes_tsv } };
        for (const auto &p : parts) {
            charge(p.second->size());
            std::ofstream f(tmp / p.first, std::ios::binary | std::ios::trunc);
            f.write(p.second->data(), std::streamsize(p.second->size()));
            if (!f) {
                r_error = "写不了 " + (tmp / p.first).u8string();
                return false;
            }
        }
        r_times.write = now_s() - t1;
        if (want_lod) {
            const double t2 = now_s();
            if (p_status) {
                p_status->progress("lod", p_p0 + 0.85 * span, "岛群 #" + std::to_string(p_node) + "：同源粗版 " + std::to_string(lods.size()) + " 档");
            }
            if (p_lod_dir.empty()) {
                const auto terrain = gen_export::lods_bin(lods);
                const auto weather = gen_export::weather_bin({wx},precip_formula(cfg),{});
                charge(terrain.size());
                charge(weather.size());
                if (!write_file((tmp / "lod.bin").u8string(), terrain, r_error) ||
                    !write_file((tmp / (visit ? "lod.wx" : "lod-weather.bin")).u8string(), weather, r_error)) return false;
            } else if (!write_lod_files(p_planet, p_lod_dir, lods, wx, r_error)) {
                return false;
            }
            r_times.lod = now_s() - t2;
        }
        // stamp.json（缓存键，计划 4.7）：生成器提交号与后端、配置哈希、导出版本
        Json stamp = Json::obj();
        stamp.set("node", p_node);
        stamp.set("created", now_iso());
        stamp.set("generator", generator_json());
        if (visit) {
            stamp.set("visit_zib_version",5);
            auto marker = "ZIB5 " + std::to_string(p_node) + " " + std::to_string(meta.watershed_islands.size());
            if (!meta.hydro_islands.empty()) {
                marker += " ZHY1 " + std::to_string(meta.hydro_islands.size());
                for (int id : meta.hydro_islands) marker += " " + std::to_string(id);
                stamp.set("hydro_calendar_day", meta.watershed_day);
                stamp.set("hydro_version", int(isl::HydroInput::version));
            }
            marker += "\n";
            charge(marker.size());
            if (!write_file((tmp / "visit.id").u8string(),marker,r_error)) return false;
        }
        else if (direct) stamp.set("direct_formation",std::move(formation));
        Json run = Json::obj();
        run.set("config", p_config_file);
        run.set("seed", int64_t(p_planet.seed));
        run.set("config_sha1", cfg.sha1);
        run.set("island_sha1", cfg.island_sha1);
        stamp.set("run", run);
        Json exp = Json::obj();
        exp.set("terrain_version", 8);
        exp.set("river_version", 2);
        exp.set("lake_version", 1);
        exp.set("exporter", "src/gen_export.cpp");
        stamp.set("export", exp);
        std::vector<std::pair<std::string, double>> secs = { { "generate", r_times.generate }, { "write", r_times.write } };
        if (visit) {
            secs.insert(secs.end(), {{"native_terrain",group.sec_total},{"native_layout",group.sec_layout},{"native_hydro",group.sec_hydro},
                {"settlements",group.sec_settle},{"body_cpu_sum",body_seconds},{"projection",project_seconds}});
        }
        if (want_lod) {
            secs.push_back({ "lod", r_times.lod });
        }
        stamp.set("seconds", seconds_json(secs));
        {
            const std::string text = pyfmt::json_dumps(stamp, 1, CRLF);
            charge(text.size());
            std::ofstream f(tmp / "stamp.json", std::ios::binary | std::ios::trunc);
            f.write(text.data(), std::streamsize(text.size()));
            if (!f) {
                r_error = "写不了 stamp.json";
                return false;
            }
        }
        fs::path previous=tmp;
        previous+=".previous";
        if (p_status && p_status->cancelled()) throw std::runtime_error("岛群生成已撤销");
        const bool replacing=fs::exists(out);
        if (visit && replacing) throw std::invalid_argument("分页走访拒绝覆盖原目录");
        if (replacing && !fs::is_directory(out)) throw std::invalid_argument("岛群输出路径已有同名文件");
        if (replacing) fs::rename(out,previous);
        fs::rename(tmp, out, ec);
        if (ec) {
            r_error = "改不了名 " + tmp.u8string() + " → " + out.u8string() + "：" + ec.message();
            if (replacing) {
                fs::rename(previous,out,ec);
                if (ec) r_error += "；旧包保存在 " + previous.u8string();
            }
            return false;
        }
        pending.dir.clear();
        if (replacing) fs::remove_all(previous,ec);
        r_times.total = now_s() - t0;
        return true;
    } catch (const std::exception &e) {
        r_error = std::string("生成岛群 #") + std::to_string(p_node) + " 出错：" + e.what();
        return false;
    }
}

bool make_lod(const PlanetState &p_planet, int64_t p_node, const std::string &p_lod_dir, double &r_seconds, std::string &r_error) {
    const double t0 = now_s();
    const int64_t n_nodes = int64_t(p_planet.world.islands.n());
    if (p_node < 0 || p_node >= n_nodes) {
        r_error = "节点号超出范围";
        return false;
    }
    try {
        gen_export::LodEntry lod;
        gen_export::WeatherEntry wx;
        lod_only(p_planet, p_node, lod, wx);
        if (!write_lod_files(p_planet, p_lod_dir, { lod }, wx, r_error)) {
            return false;
        }
    } catch (const std::exception &e) {
        r_error = std::string("粗版 #") + std::to_string(p_node) + " 出错：" + e.what();
        return false;
    }
    r_seconds = now_s() - t0;
    return true;
}

// ---------------------------------------------------------------- 新建世界

int64_t pick_spawn(const PlanetState &p_planet, std::string &r_reason) {
    // 纯自然选点：在气候温润、有水系的中疏岛群（cls == 1）中按可生长平原与陆地规模挑选自然宜居岛群
    const pln::Islands &I = p_planet.world.islands;
    const pln::Climate &C = p_planet.world.climate;
    int64_t best = 0;
    double best_score = -1.0;
    for (size_t k = 0; k < I.n(); k++) {
        if (I.cls[k] != 1) {
            continue;
        }
        const double arable_eff = !C.i_arable_frac_eff.empty() ? C.i_arable_frac_eff[k] : I.arable_frac[k];
        const double temp_c = !C.i_temp.empty() ? C.i_temp[k] : 15.0;
        const double temp_fit = std::max(0.1, 1.0 - std::abs(temp_c - 15.0) / 22.0);
        const double river_bonus = (!C.i_has_river.empty() && C.i_has_river[k]) ? 1.25 : 0.75;
        const double score = I.area[k] * std::max(0.02, arable_eff) * temp_fit * river_bonus;
        if (score > best_score) {
            best_score = score;
            best = int64_t(k);
        }
    }
    r_reason = "自然温润宜居中疏岛群";
    return best;
}

bool make_world(const GenConfig &p_config, uint64_t p_seed, const std::string &p_world_dir, GenStatus *p_status, WorldResult &r_result,
        std::string &r_error, double p_calendar_day) {
    const double t0 = now_s();
    const fs::path world = upath(p_world_dir);
    std::error_code ec;
    fs::create_directories(world, ec);
    try {
        if (p_status) {
            p_status->progress("planet", 0.02, "种子 " + std::to_string(p_seed) + "：行星自然层 ①–④（板块、风带、岛群分布、全球气候）");
        }
        const std::shared_ptr<const PlanetState> ps = planet_state(p_config, p_seed);
        r_result.seconds.push_back({ "planet", now_s() - t0 });
        const double t1 = now_s();
        if (p_status) {
            p_status->progress("export_planet", 0.45, "导出行星包（planet.bin；还没有粗版，远处先画替身）");
        }
        const fs::path planet = world / "planet";
        fs::create_directories(planet, ec);
        const std::string source = ps->run + " " + generator_commit();
        if (!write_file((planet / "config.tsv").u8string(), p_config.text, r_error) ||
                !write_file((planet / "planet.bin").u8string(), gen_export::planet_bin(ps->world, p_seed, source), r_error) ||
                !write_file((planet / "lods.bin").u8string(), gen_export::lods_bin({}), r_error) ||
                !write_file((planet / "weather.bin").u8string(), gen_export::weather_bin({}, precip_formula(p_config), source), r_error)) {
            return false;
        }
        r_result.seconds.push_back({ "export_planet", now_s() - t1 });
        r_result.spawn = pick_spawn(*ps, r_result.spawn_reason);
        if (p_status) {
            p_status->progress("spawn", 0.55, "出生的岛群：#" + std::to_string(r_result.spawn) + "（" + r_result.spawn_reason + "）");
        }
        GroupTimes times;
        if (!make_group(*ps, r_result.spawn, (world / "groups" / std::to_string(r_result.spawn)).u8string(), (world / "lods").u8string(),
                    (planet / "config.tsv").u8string(), p_status, 0.55, 0.98, times, r_error, {}, p_calendar_day)) {
            return false;
        }
        r_result.seconds.push_back({ "spawn_group", times.total });
        Json info = Json::obj();
        info.set("name", world.filename().u8string());
        info.set("mode", "survival");
        info.set("seed", int64_t(p_seed));
        info.set("spawn", r_result.spawn);
        info.set("spawn_reason", r_result.spawn_reason);
        info.set("planet", "planet");
        info.set("config", "planet/config.tsv");
        info.set("generator", generator_json());
        info.set("config_sha1", p_config.sha1);
        info.set("created", now_iso());
        info.set("seconds", seconds_json(r_result.seconds));
        if (!write_file((world / "world.json").u8string(), pyfmt::json_dumps(info, 1, CRLF), r_error)) {
            return false;
        }
        r_result.seconds.push_back({ "total", now_s() - t0 });
        return true;
    } catch (const std::exception &e) {
        r_error = std::string("新建世界出错：") + e.what();
        return false;
    }
}

// ---------------------------------------------------------------- 文件

bool write_file(const std::string &p_path, const std::string &p_data, std::string &r_error) {
    const fs::path path = upath(p_path);
    const fs::path tmp = path.parent_path() / (path.filename().u8string() + ".tmp");
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(p_data.data(), std::streamsize(p_data.size()));
        if (!f) {
            r_error = "写不了 " + tmp.u8string();
            return false;
        }
    }
    fs::rename(tmp, path, ec); // 目标已有就换掉
    if (ec) {
        // MSVC 的系统错误文本使用本机窄字符编码，不能直接拼进 UTF-8 的工具日志。
        r_error = "改不了名 " + tmp.u8string() + " → " + path.u8string() + "：" + fs::path(ec.message()).u8string();
        return false;
    }
    return true;
}

bool read_file(const std::string &p_path, std::string &r_data) {
    std::ifstream f(upath(p_path), std::ios::binary);
    if (!f) {
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    r_data = ss.str();
    return true;
}

bool file_exists(const std::string &p_path) {
    std::error_code ec;
    return fs::exists(upath(p_path), ec);
}

} // namespace gen_core
