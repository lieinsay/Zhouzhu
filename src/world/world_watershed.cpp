#include "world.h"

#include "environment/world_clock.h"
#include "generation/gen_core.h"
#include "generation/island_hydro.h"
#include "generation/watershed_archive.h"
#include "skyisle/island/generate.hpp"
#include "terrain/watershed_view.h"
#include "terrain/island_body_view.h"
#include "terrain/island_bed_sampler.h"
#include "terrain/dynamic_water_runtime.h"
#include "terrain/water_render_frame.h"
#include "sim/fold_observability.h"
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/time.hpp>
#include <chrono>
#include <cstring>
#include <mutex>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/packed_float64_array.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>

using namespace godot;
namespace isl = skyisle::island;

namespace {
struct IslandWater {
    skyisle::Config config;
    std::vector<double> alluvium;
    isl::WatershedReplay replay;
    std::optional<isl::LocalBasinSurvey> basins;
    std::shared_ptr<const std::vector<isl::DrainagePoint>> drainage;
    uint32_t bed_checksum=0;
};
struct IslandBounds {
    double west=INFINITY, east=-INFINITY, north=INFINITY, south=-INFINITY;
    double distance(double x, double z) const {
        return std::hypot(std::max({0.,west-x,x-east}),std::max({0.,north-z,z-south}));
    }
};
struct WaterFrame : JobResult {
    int island=-1;
    double day=-1;
    int year=0;
    std::vector<ClimateDay> weather_days;
    std::shared_ptr<IslandWater> state;
    std::shared_ptr<const isl::WatershedGeometry> geometry;
    std::vector<RiverChunkKey> chunks;
    std::string error;
};
}

struct GroupWatershedRuntime {
    String dir;
    int node=-1;
    uint64_t seed=0;
    double rim=0, initial_day=0, sample_days=0, cloud_y=0;
    GenConfig config;
    isl::LocalWaterForcing weather;
    uint32_t weather_checksum=0;
    std::map<int,IslandBounds> bounds;
    std::set<int> body_islands;
    std::optional<std::set<int>> supplied_islands; // 历史包无清单，沿用逐岛发现伴生档
    // 与旧版后台回放分开，后者可跨年扩展自己的天气序列。
    isl::LocalWaterForcing body_weather;
    PackedByteArray body_weather_bytes; // 只在 GROUP_LOAD 期间保留，验签和读天气共用同一份字节
    struct IslandCalendar {
        std::shared_ptr<const isl::IslandBody3D> body;
        std::shared_ptr<const MacroTerrainEdits> macro;
        std::shared_ptr<const swe::CatchmentSummary> catchments;
        std::shared_ptr<const isl::HydroInput> hydro;
        uint64_t terrain_version = 0;
        uint64_t hydro_version = 0;
        std::unique_ptr<isl::IslandWaterCalendar> archive, remote;
        int remote_year=-1;
    };
    std::map<int,IslandCalendar> calendars;
    std::map<int,std::shared_ptr<IslandWater>> states;
    std::map<int,double> accepted;
    // 只延后已脱离地形的纯 C++ 回放与几何的析构，工作线程不持有 World 或 Godot 资源。
    std::vector<std::shared_ptr<const void>> retired;
    std::future<void> releasing;
    void release_retired() {
        if (retired.empty() || (releasing.valid() &&
                releasing.wait_for(std::chrono::seconds(0)) != std::future_status::ready)) return;
        try {
            releasing = std::async(std::launch::async, [batch=std::move(retired)]() mutable { batch.clear(); });
        } catch (const std::system_error &) {
            retired.clear(); // 无可用线程，按同步路径回收。
        }
    }
    std::set<int> failed;
    int pending=-1;
    int displayed_weather_year=0;
    std::atomic<bool> stopping{false};

    std::vector<ClimateDay> source_year(int year,const isl::LocalWaterForcing &forcing) const {
        const auto actual=gen_core::group_weather_year(config,seed,node,rim,year);
        const size_t first=size_t(year)*actual.day.size();
        const bool archived=first<forcing.rain_mm.size();
        std::vector<ClimateDay> days;
        days.reserve(actual.day.size());
        for (size_t d=0;d<actual.day.size();++d) {
            if (archived && (actual.precip_mm[d]!=forcing.rain_mm.at(first+d) || actual.temp_c[d]!=forcing.temp_c.at(first+d)))
                throw std::invalid_argument("显示天气与水文输入不符");
            days.push_back({WeatherKind(actual.type[d]),skyisle::pyround(actual.precip_mm[d],1),skyisle::pyround(actual.temp_c[d],1),
                    skyisle::pyround(actual.wind_from_deg[d],0),skyisle::pyround(actual.wind_ms[d],1),bool(actual.sailable[d]),actual.storm_event[d]});
        }
        return days;
    }

    // 登记年份连续接续。远年只请求目标年和上一年，与生成器网页采用相同的预热范围。
    // 每岛最多保留一份额外日历，跳回登记年份不丢已建立的日界。
    std::shared_ptr<const IslandBodySnapshot> body_snapshot(int id,double day,double chunk_m,
            std::shared_ptr<const std::vector<isl::HydraulicNodeOverride>> overrides={}) {
        auto &entry=calendars.at(id);
        auto *calendar=entry.archive.get();
        if (size_t(day)>=body_weather.rain_mm.size()) {
            const size_t count=body_weather.reference_temp_c.size();
            const int year=int(size_t(day)/count);
            if (entry.remote_year!=year) {
                auto current=gen_core::group_weather_year(config,seed,node,rim,year);
                isl::LocalWaterForcing input;
                input.day_seconds=body_weather.day_seconds;
                input.climate_rain_mm=body_weather.climate_rain_mm;
                input.reference_height_m=body_weather.reference_height_m;
                input.lapse_c_km=body_weather.lapse_c_km;
                input.reference_temp_c=body_weather.reference_temp_c;
                input.rain_mm=std::move(current.precip_mm);
                input.temp_c=std::move(current.temp_c);
                if (size_t(year)*count==body_weather.rain_mm.size()) {
                    input.antecedent_rain_mm.assign(body_weather.rain_mm.end()-count,body_weather.rain_mm.end());
                    input.antecedent_temp_c.assign(body_weather.temp_c.end()-count,body_weather.temp_c.end());
                } else {
                    auto previous=gen_core::group_weather_year(config,seed,node,rim,year-1);
                    input.antecedent_rain_mm=std::move(previous.precip_mm);
                    input.antecedent_temp_c=std::move(previous.temp_c);
                }
                if (input.rain_mm.size()!=count || input.antecedent_rain_mm.size()!=count)
                    throw std::invalid_argument("岛体气象年长与群包不符");
                entry.remote=std::make_unique<isl::IslandWaterCalendar>(*entry.body,std::move(input),int(year*count));
                entry.remote_year=year;
            }
            calendar=entry.remote.get();
        }
        auto snap=solve_island_body_snapshot(entry.body,body_weather,day,std::move(overrides),chunk_m,calendar);
        if (cloud_y!=snap->cloud_y) {
            auto local=std::make_shared<IslandBodySnapshot>(*snap);
            local->cloud_y=cloud_y;
            snap=std::move(local);
        }
        if (entry.hydro && day==initial_day && !snap->overrides)
            return swe::MacroTerrain::calibrated_opening(snap,entry.hydro,entry.terrain_version);
        return snap;
    }

    // 同一群一次只推进一个岛，工作线程独占该岛可变的库存。主线程只读已发布的几何和时刻。
    std::unique_ptr<WaterFrame> frame(const WorldGrid &grid, int island, double day, int previous_year, std::shared_ptr<IslandWater> state, double chunk_m) {
        auto result=std::make_unique<WaterFrame>();
        result->island=island;
        try {
            if (!(day>=0 && day<std::numeric_limits<int>::max())) throw std::invalid_argument("游戏水文历日无效");
            const auto options=isl::watershed_moment(config.island,int(day),(day-std::floor(day))*weather.day_seconds);
            const String suffix=String("-")+itos(island)+".bin";
            if (!state) {
                state=std::make_shared<IslandWater>();
                isl::WatershedBed bed;
                {
                    const auto bytes=FileAccess::get_file_as_bytes(dir.path_join(String("bed")+suffix));
                    state->bed_checksum=gen_export::watershed_checksum(bytes.ptr(),size_t(bytes.size()));
                    bed=gen_export::read_watershed_bed(bytes.ptr(),size_t(bytes.size()),node,island,config);
                }
                if (stopping.load()) return result;
                state->replay=isl::prepare_watershed_replay(bed.terrain,bed.forming_config,options);
                state->config=std::move(bed.forming_config);
                state->alluvium=std::move(bed.solid.direct_alluvium_m);
            }
            const auto &prev=state->replay.water;
            if (prev.moment_day<0 || (day>=initial_day && day<prev.moment_day+prev.moment_seconds/weather.day_seconds)) {
                const auto bytes=FileAccess::get_file_as_bytes(dir.path_join(String("state")+suffix));
                gen_export::restore_watershed_checkpoint(state->replay,bytes.ptr(),size_t(bytes.size()),node,config,state->bed_checksum,weather_checksum);
                const auto &water=state->replay.water;
                if (std::abs(water.moment_day+water.moment_seconds/weather.day_seconds-initial_day)>
                        4*std::numeric_limits<double>::epsilon()*std::max(1.,initial_day))
                    throw std::invalid_argument("岛群索引与水文检查点的时刻不同");
            }
            if (stopping.load()) return result;
            gen_core::extend_group_weather(config,seed,node,rim,weather,size_t(day)+1);
            const int year=int(day)/int(weather.reference_temp_c.size());
            if (previous_year!=year) {
                result->weather_days=source_year(year,weather);
                result->year=year;
            }
            if (!isl::seek_watershed(state->replay,state->config,weather,options,{},&stopping)) return result;
            const auto &volume=state->replay.water.moment_volume;
            if (!state->basins && std::any_of(volume.begin(),volume.end(),[](double v){ return v>0; })) {
                state->basins=isl::survey_local_basins(state->replay.terrain);
                state->drainage=std::make_shared<const std::vector<isl::DrainagePoint>>(
                    isl::survey_local_channels(state->replay.terrain,state->config));
            }
            if (stopping.load()) return result;
            result->geometry=watershed_replay_view(grid,state->replay,state->alluvium,state->config.get("surface.h_star_m"),
                    state->basins ? &*state->basins : nullptr,state->drainage);
            if (result->geometry) result->chunks=watershed_chunks(*result->geometry,chunk_m);
            result->day=day;
            result->state=std::move(state);
        } catch(const std::exception &e) { result->error=e.what(); }
        return result;
    }
};

bool GroupWorld::load_watershed_manifest(std::string &error) {
    const Dictionary hydro=info.get("hydro",Dictionary());
    const bool legacy=hydro.has("watershed_source_version"), body=hydro.has("island_body_version");
    const bool supplied = hydro.has("island_hydro_version") || hydro.has("island_hydro_islands") ||
            hydro.has("island_hydro_config_sha1");
    const auto reject = [&](const std::string &reason) {
        error = "群 #" + std::to_string(node_id) + " " + reason;
        return false;
    };
    if (supplied && !body) return reject("world.json 天然供水清单缺少岛体");
    if (!legacy && !body) return true;
    auto check_version=[&](const char *field) {
        const Variant v=hydro.get(field,Variant());
        if ((v.get_type()!=Variant::INT && v.get_type()!=Variant::FLOAT) || double(v)!=1.)
            return reject(std::string("world.json 未知的整群流域数据版本：")+field);
        return true;
    };
    if (legacy && !check_version("watershed_source_version")) return false;
    if (body && !check_version("island_body_version")) return false;
    if (supplied && !check_version("island_hydro_version")) return false;
    auto runtime=std::make_shared<GroupWatershedRuntime>();
    runtime->dir=data_dir.path_join("watershed");
    const CharString text=FileAccess::get_file_as_string(runtime->dir.path_join("config.tsv")).utf8();
    std::string detail;
    if (!parse_gen_config(std::string(text.get_data(),size_t(text.length())),runtime->config,detail)) return reject(detail);
    if (supplied) {
        const Variant hash = hydro.get("island_hydro_config_sha1", Variant());
        if (hash.get_type() != Variant::STRING || String(hash) != String::utf8(runtime->config.sha1.c_str()))
            return reject("config.tsv 天然供水配置不匹配");
    }
    const auto bytes=FileAccess::get_file_as_bytes(runtime->dir.path_join("weather.bin"));
    runtime->cloud_y=hydro.get("cloud_y",info.get("cloud_y",has_planet_weather()?VerticalDatum::CLOUD_TOP_Y:0.));
    if (!std::isfinite(runtime->cloud_y)) return reject("world.json 云海高度无效");
    runtime->node=node_id;
    runtime->seed=uint64_t(int64_t(Dictionary(info["source"])["seed"]));
    runtime->initial_day=hydro.get("watershed_calendar_day",-1.);
    runtime->rim=hydro.get("watershed_weather_rim_m",NAN);
    if (bytes.is_empty() || uint64_t(bytes.size()) > UINT32_MAX) return reject("weather.bin 文件长度无效");
    if (!gen_export::try_read_watershed_weather(bytes.ptr(),size_t(bytes.size()),node_id,runtime->config,runtime->weather,detail))
        return reject("weather.bin " + detail);
    runtime->weather_checksum=gen_export::watershed_checksum(bytes.ptr(),size_t(bytes.size()));
    if (body) {
        if (runtime->weather.reference_temp_c.empty() || runtime->weather.rain_mm.size()%runtime->weather.reference_temp_c.size()!=0)
            return reject("weather.bin 岛体天气没有覆盖完整历年");
        runtime->body_weather=runtime->weather;
        runtime->body_weather_bytes=bytes;
    }
    runtime->sample_days=runtime->config.island.get("local.max_water_step_s",0.)/runtime->weather.day_seconds;
    if (!(runtime->sample_days>0 && std::isfinite(runtime->sample_days))) return reject("config.tsv 缺少有效的 local.max_water_step_s");
    if (!(runtime->initial_day>=0 && runtime->initial_day<double(runtime->weather.rain_mm.size()) && std::isfinite(runtime->rim)))
        return reject("world.json 整群流域缺少有效的天气和检查点时刻");
    const Array islands=info.get("islands",Array());
    const auto read_ids=[&](const char *field, const auto &accept) {
        const Variant raw=hydro.get(field,Variant());
        const auto label=std::string("world.json ")+field;
        if (raw.get_type()!=Variant::ARRAY) return reject(label+" 岛号清单无效");
        const Array ids=raw;
        if (ids.is_empty()) return reject(label+" 岛号清单为空");
        for (int i=0;i<ids.size();++i) {
            const Variant id=ids[i];
            if (id.get_type()!=Variant::INT && id.get_type()!=Variant::FLOAT) return reject(label+" 岛号类型无效");
            const double v=id;
            if (!(v>=0 && v<islands.size() && v==std::floor(v))) return reject(label+" 岛号越界或不是整数");
            if (!accept(int(v))) return reject(label+" 岛号不配套或重复 "+std::to_string(int(v)));
        }
        return true;
    };
    const auto register_island=[&](int id) { return runtime->bounds.emplace(id,IslandBounds{}).second; };
    if (legacy && !read_ids("watershed_source_islands",register_island)) return false;
    if (body && !read_ids("island_body_islands",[&](int id) {
        return register_island(id) && runtime->body_islands.insert(id).second;
    })) return false;
    if (supplied) {
        auto &set = runtime->supplied_islands.emplace();
        if (!read_ids("island_hydro_islands",[&](int id) {
            return runtime->body_islands.count(id) && set.insert(id).second;
        })) return false;
    }
    if (runtime->bounds.empty()) return reject("整群流域缺少有源地貌的岛");
    for (int r=0;r<grid.rows;++r) for (int c=0;c<grid.cols;++c) {
        const size_t k=grid.index(r,c);
        if (grid.shore[k]<=0) continue;
        auto it=runtime->bounds.find(grid.island[k]);
        if (it==runtime->bounds.end()) continue;
        auto &b=it->second;
        const double x=grid.x0+c*grid.res,z=grid.z0+r*grid.res;
        b.west=std::min(b.west,x); b.east=std::max(b.east,x);
        b.north=std::min(b.north,z); b.south=std::max(b.south,z);
    }
    for (const auto &entry:runtime->bounds) if (entry.second.west>entry.second.east)
        return reject("流域索引指向无陆地的岛 "+std::to_string(entry.first));
    // 少数过窄的陆地没有源三角网，只为那些岛保留各自的原生河网。
    std::vector<int> remap(grid.source_stems.size(),-1);
    std::vector<WorldGrid::SourceStem> other;
    for (size_t i=0;i<grid.source_stems.size();++i) {
        auto &stem=grid.source_stems[i];
        if (!runtime->bounds.count(stem.island)) { remap[i]=int(other.size()); other.push_back(std::move(stem)); }
    }
    for (auto &stem:other) if (stem.down>=0) {
        if (size_t(stem.down)>=remap.size() || remap[stem.down]<0) return reject("源河段的下游越界或跨越不同岛屿");
        stem.down=remap[stem.down];
    }
    grid.source_stems=std::move(other);
    lakes.lakes.erase(std::remove_if(lakes.lakes.begin(),lakes.lakes.end(),[&](const auto &lake){return runtime->bounds.count(lake.island);}),lakes.lakes.end());
    watershed_runtime=std::move(runtime);
    return true;
}

bool GroupWorld::load_island_bodies(std::string &error) try {
    natural_falls={};
    if (!watershed_runtime) return true;
    // 后面的岛也可能拒绝加载。整群校验结束前，日历和水面都只由这次加载持有。
    auto pending=std::move(watershed_runtime);
    auto &runtime=*pending;
    IslandBodySources snapshots;
    for (int id:runtime.body_islands) {
        const auto start=std::chrono::steady_clock::now();
        auto &entry=runtime.calendars[id];
        const String base=runtime.dir.path_join(String("island-")+itos(id));
        const auto reject=[&](const std::string &reason) {
            error="群 #"+std::to_string(node_id)+" watershed/island-"+std::to_string(id)+reason;
            return false;
        };
        size_t total=0;
        const String hydro_path=base+String(".hydro"), zib_path=base+String(".zib");
        const bool has_hydro = FileAccess::file_exists(hydro_path);
        if (runtime.supplied_islands && has_hydro != (runtime.supplied_islands->count(id) != 0))
            return reject(has_hydro ? ".hydro 未在天然供水清单登记" : ".hydro 缺少已登记的天然供水伴生档");
        std::string detail;
        if (has_hydro) {
            // 验签在原 GROUP_LOAD 中完成。发布给数值线程的岛体不再借用 Godot 文件句柄。
            const auto zib=FileAccess::get_file_as_bytes(zib_path);
            const auto hydro=FileAccess::get_file_as_bytes(hydro_path);
            if (zib.is_empty()) return reject(".zib 为空或无法读取");
            if (hydro.is_empty()) return reject(".hydro 为空或无法读取");
            const auto view=[](const PackedByteArray &data) {
                return std::string_view(reinterpret_cast<const char *>(data.ptr()),size_t(data.size()));
            };
            const int day=int(runtime.initial_day);
            const isl::HydroIdentity expected{runtime.seed,node_id,id,runtime.config.island_sha1,day,
                    (runtime.initial_day-day)*runtime.weather.day_seconds};
            if (!gen_export::try_read_island_hydro(expected,view(zib),view(runtime.body_weather_bytes),
                    view(hydro),entry.body,entry.hydro,detail))
                return reject(".hydro 配套校验失败，"+detail);
            entry.terrain_version=swe::IslandBedSampler::archive_version(view(zib));
            entry.hydro_version=swe::IslandBedSampler::archive_version(view(hydro));
            total=size_t(zib.size());
        } else {
            const auto file=FileAccess::open(zib_path,FileAccess::READ);
            if (file.is_null()) return reject(".zib 无法读取");
            total=size_t(file->get_length());
            // 旧样板仍分页读取。后台任务共享游标，只串行化 seek 和读取。
            auto read=[file,guard=std::make_shared<std::mutex>()](size_t offset,size_t count) {
                std::lock_guard<std::mutex> lock(*guard);
                file->seek(offset);
                const auto data=file->get_buffer(count);
                // 交给 ZIB1 读包器在同一异常配置内检查长度和 CRC。
                if (size_t(data.size())!=count) return std::vector<uint8_t>{};
                return std::vector<uint8_t>(data.ptr(),data.ptr()+count);
            };
            if (!open_island_body_zib1(total,std::move(read),node_id,id,entry.body,detail)) return reject(".zib "+detail);
        }
        const auto opened=std::chrono::steady_clock::now();
        entry.archive=std::make_unique<isl::IslandWaterCalendar>(*entry.body,runtime.body_weather);
        snapshots.emplace(id,runtime.body_snapshot(id,runtime.initial_day,river_mesh_rules.chunk_m));
        runtime.accepted[id]=runtime.initial_day;
        if (OS::get_singleton()->has_environment("ZHOUZHU_BODY3D_TRACE")) {
            const auto stats=entry.body->page_stats();
            using namespace std::chrono;
            print_line(vformat("body open %d/%d bytes, index %d us, water %d us, grid %d/%d lake %d/%d",
                    int64_t(stats.read_bytes),int64_t(total),duration_cast<microseconds>(opened-start).count(),
                    duration_cast<microseconds>(steady_clock::now()-opened).count(),int(stats.grid_reads),
                    int(stats.grid_count),int(stats.lake_reads),int(stats.lake_count)));
        }
    }
    if (!suppress_legacy_water && !snapshots.empty()) start_island_body_mesh_workers();
    for (auto &[id,snapshot]:snapshots) {
        if (!suppress_legacy_water && !external_water_driven) natural_falls.add_island(*snapshot);
        terrain.set_island_body(id,std::move(snapshot));
    }
    runtime.body_weather_bytes.clear();
    watershed_runtime=std::move(pending);
    if (!suppress_legacy_water && !external_water_driven) prepare_natural_waterfalls();
    return true;
} catch (const std::exception &e) { error=e.what(); return false; }

void GroupWorld::sync_body_weather_year(double day) {
    if (suppress_legacy_water || external_water_driven || !watershed_runtime) return;
    auto &runtime=*watershed_runtime;
    const size_t year_days=runtime.body_weather.reference_temp_c.size();
    const int year=int(size_t(day)/year_days);
    if (year!=runtime.displayed_weather_year) {
        auto days=runtime.source_year(year,runtime.body_weather);
        weather.set_source_year(std::move(days));
        runtime.displayed_weather_year=year;
        attach_planet_weather();
    }
}

std::future<std::shared_ptr<const IslandBodySnapshot>> GroupWorld::solve_landing_water(
        const std::shared_ptr<const IslandBodySnapshot> &p_current, bool archive_only) {
    if (suppress_legacy_water || external_water_driven) return {};
    const auto runtime = watershed_runtime;
    const auto *clock = WorldClock::get_singleton();
    if (!runtime || !clock || dynamic_source(p_current->island) || runtime->body_islands.size() != runtime->bounds.size()) return {};
    const double day = clock->get_calendar_day();
    if (day == p_current->calendar_day || !(day >= 0 && day < std::numeric_limits<int>::max())) return {};
    // 登记年日历内部带锁，寿命与 runtime 相同。远年日历可被替换，不借到下一帧。
    if (archive_only && size_t(day)>=runtime->body_weather.rain_mm.size()) return {};
    try {
        return std::async(std::launch::async, [runtime, p_current, day] {
            return runtime->body_snapshot(p_current->island, day, p_current->chunk_m, p_current->overrides);
        });
    } catch (const std::system_error &) {
        return {}; // 无空闲线程时，调用方按原路径同步求解。
    }
}

void GroupWorld::publish_island_body_water(int island,std::shared_ptr<const IslandBodySnapshot> snapshot) {
    if (suppress_legacy_water || external_water_driven || dynamic_source(island)) return;
    const auto old=terrain.get_island_body_at(island);
    if (!old || old->body!=snapshot->body) return;
    sync_body_weather_year(snapshot->calendar_day);
    // 同岛体换水情时，两池正在生成的水面都持有旧快照，
    // 交回时按 water_revision 验收。换掉地形、改地和退场仍须等待读者。
    if (landfall_pool) landfall_pool->cancel_kind(JobKind::RIVER, lane);
    // 排队项由两池取消。对已启动的旧版网格只发出让出算力的信号，仍由代次校验拒收结果。
    obsolete_water_mesh->store(true,std::memory_order_relaxed);
    obsolete_water_mesh=std::make_shared<std::atomic_bool>(false);
    ++body_water_revision;
    // 已开始的读者持有只读快照；仅取消排队项。旧结果在主线程按代次丢弃，无需等整条 lane。
    pool->cancel_kind(JobKind::TILE,lane);
    pool->cancel_kind(JobKind::RIVER,lane);
    tile_ready.clear(); river_ready.clear();
    terrain.set_island_body(island,snapshot);
    watershed_runtime->accepted[island]=snapshot->calendar_day;
    for (auto &entry:tiles) {
        auto &tile=entry.second;
        if (!tile.needs_surface_refresh) tile.water_surface_only=true;
        tile.needs_surface_refresh=true;
    }
    // 水情变动常常只改变水位。覆盖块逐键相同时保留空间索引，只刷新已挂的水面。
    const auto &prior = old->water_chunks;
    const auto &next = snapshot->water_chunks;
    if (watershed_runtime->body_islands.size() == 1 && std::equal(prior.begin(), prior.end(), next.begin(), next.end(),
            [](const auto &a, const auto &b) { return a.packed() == b.packed(); })) {
        for (const auto &node : river_nodes) {
            if (island_body_water_keys.count(node.first)) dirty_body_water_keys.insert(node.first);
        }
        river_targeted = false;
        has_target = false;
        return;
    }
    std::set<int64_t> affected;
    for (const auto &key:old->water_chunks) affected.insert(key.packed());
    for (const auto &key:snapshot->water_chunks) affected.insert(key.packed());
    for (const auto &edit:river_edit_revisions) affected.insert(edit.first);
    index_water_chunks();
    std::set<int64_t> still_indexed;
    for (const auto &key:river_chunk_keys) still_indexed.insert(key.packed());
    for (int64_t key:affected) {
        const auto it=river_nodes.find(key);
        if (it==river_nodes.end()) continue;
        if (still_indexed.count(key)) {
            dirty_body_water_keys.insert(key); // 同帧保留旧网格，等新代次原位换上。
        } else {
            body_water_mesh_cache.erase(key);
            if (it->second) { remove_child(it->second); it->second->queue_free(); }
            river_lods.erase(key);
            river_nodes.erase(it);
            dirty_body_water_keys.erase(key);
        }
    }
    river_targeted=false; has_target=false;
}

bool GroupWorld::publish_external_water_moment(
        int p_island,
        const skyisle::island::WaterMomentState &p_water,
        double p_calendar_day,
        bool p_refresh_waterfalls) {
    if (!external_water_driven || suppress_legacy_water) return false;
    const auto old = terrain.get_island_body_at(p_island);
    if (!old || !old->body) return false;

    std::shared_ptr<IslandBodySnapshot> snap = std::make_shared<IslandBodySnapshot>(*old);
    snap->water = p_water;
    snap->calendar_day = p_calendar_day;
    index_island_body_water(*snap);

    if (landfall_pool) landfall_pool->cancel_kind(JobKind::RIVER, lane);
    obsolete_water_mesh->store(true, std::memory_order_relaxed);
    obsolete_water_mesh = std::make_shared<std::atomic_bool>(false);
    ++body_water_revision;
    if (pool) {
        pool->cancel_kind(JobKind::TILE, lane);
        pool->cancel_kind(JobKind::RIVER, lane);
    }
    tile_ready.clear();
    river_ready.clear();
    terrain.set_island_body(p_island, snap);
    if (watershed_runtime) {
        watershed_runtime->accepted[p_island] = p_calendar_day;
    }
    for (auto &entry : tiles) {
        auto &tile = entry.second;
        if (!tile.needs_surface_refresh) tile.water_surface_only = true;
        tile.needs_surface_refresh = true;
    }

    const auto &prior = old->water_chunks;
    const auto &next = snap->water_chunks;
    const bool single_body_island = watershed_runtime ? (watershed_runtime->body_islands.size() == 1) : true;
    if (single_body_island && std::equal(prior.begin(), prior.end(), next.begin(), next.end(),
            [](const auto &a, const auto &b) { return a.packed() == b.packed(); })) {
        for (const auto &node : river_nodes) {
            if (island_body_water_keys.count(node.first)) dirty_body_water_keys.insert(node.first);
        }
    } else {
        std::set<int64_t> affected;
        for (const auto &key : old->water_chunks) affected.insert(key.packed());
        for (const auto &key : snap->water_chunks) affected.insert(key.packed());
        for (const auto &edit : river_edit_revisions) affected.insert(edit.first);
        index_water_chunks();
        std::set<int64_t> still_indexed;
        for (const auto &key : river_chunk_keys) still_indexed.insert(key.packed());
        for (int64_t key : affected) {
            const auto it = river_nodes.find(key);
            if (it == river_nodes.end()) continue;
            if (still_indexed.count(key)) {
                dirty_body_water_keys.insert(key);
            } else {
                body_water_mesh_cache.erase(key);
                if (it->second) {
                    remove_child(it->second);
                    it->second->queue_free();
                }
                river_lods.erase(key);
                river_nodes.erase(it);
                dirty_body_water_keys.erase(key);
            }
        }
    }
    river_targeted = false;
    has_target = false;

    if (p_refresh_waterfalls) {
        natural_falls = {};
        natural_falls.add_island(*snap);
        if (loaded) {
            prepare_natural_waterfalls();
            if (!waterfall_draw.material.is_valid() || !mist_draw.material.is_valid()) {
                install_waterfalls();
            } else if (water_view) {
                apply_water(water_view, false);
            }
        }
    }

    ++external_water_publish_count;
    return true;
}

bool GroupWorld::set_hydraulic_overrides(int island,const Array &values) try {
    if (suppress_legacy_water || external_water_driven || !loaded || !watershed_runtime || dynamic_source(island)) return false;
    const auto old=terrain.get_island_body_at(island);
    if (!old) return false;
    auto next=std::make_shared<std::vector<isl::HydraulicNodeOverride>>();
    std::set<std::pair<int,int>> nodes;
    for (int64_t i=0;i<values.size();++i) {
        if (values[i].get_type()!=Variant::DICTIONARY) return false;
        const Dictionary value=values[i];
        auto number=[&](const char *key,double fallback) {
            const Variant v=value.get(key,fallback);
            if ((v.get_type()!=Variant::INT && v.get_type()!=Variant::FLOAT) || !std::isfinite(double(v)))
                throw std::invalid_argument("水工节点字段不是有限数");
            return double(v);
        };
        auto id=[&](const char *key) {
            const double v=number(key,-1.);
            if (!(v>=-1 && v<=std::numeric_limits<int>::max() && v==std::floor(v)))
                throw std::invalid_argument("水工节点编号无效");
            return int(v);
        };
        isl::HydraulicNodeOverride item;
        item.reach_id=id("reach_id"); item.station_id=id("station_id"); item.lake_id=id("lake_id");
        item.crest_elev_m=number("crest_elev_m",item.crest_elev_m);
        item.gate_width_m=number("gate_width_m",item.gate_width_m);
        item.source_sink_m3s=number("source_sink_m3s",item.source_sink_m3s);
        // 当前源求解器只消费河道站、坝槛、开/关两态及源汇；不静默吞掉未实现的输入。
        if (item.lake_id!=-1 || !island_body_hydraulic_range(*old->body,item) ||
                item.reach_id<0 || size_t(item.reach_id)>=old->body->reaches.size() ||
                item.station_id<0 || size_t(item.station_id)>=old->body->reaches[item.reach_id].stations.size() ||
                !nodes.emplace(item.reach_id,item.station_id).second) return false;
        next->push_back(item);
    }
    const WorldClock *clock=WorldClock::get_singleton();
    const double day=clock ? clock->get_calendar_day() : old->calendar_day;
    auto &r=*watershed_runtime;
    if (!(day>=0 && day<std::numeric_limits<int>::max())) return false;
    publish_island_body_water(island,r.body_snapshot(island,day,river_mesh_rules.chunk_m,next->empty() ? nullptr : next));
    return true;
} catch (const std::exception &e) {
    ERR_PRINT(String(U"水工覆写无效：")+String::utf8(e.what()));
    return false;
}

namespace {
struct SlotError { const char *reason; };
swe::WaterIdentity water_identity(const GroupWatershedRuntime &w,int island) {
    const auto &entry=w.calendars.at(island);
    if (!entry.hydro) throw SlotError{"ZHWS missing hydro"};
    const auto &id=entry.hydro->identity();
    const swe::IslandBedSampler bed(entry.body,entry.terrain_version,entry.macro);
    return {id.seed,id.node,id.island,bed.terrain_version(),entry.hydro_version,w.initial_day};
}

String water_path(const String &path) {
    const auto clean=path.replace("\\","/").simplify_path();
    const auto lower=clean.to_lower();
    // 只接受显式的水情文件；样板和资源包目录始终只读。
    if (!clean.is_absolute_path() || lower.begins_with("res://") || !lower.ends_with(".zhws") ||
        lower.contains("/game/planet/") || lower.contains("/build/island-body-") ||
        lower.contains("/.git/") || lower.contains("/../")) throw SlotError{"ZHWS invalid save path"};
    return clean;
}
} // namespace

void GroupWorld::set_dynamic_water_slot(const String &path) {
    dynamic_slot=path;
}

String GroupWorld::get_dynamic_water_slot() const {
    if (!dynamic_slot.is_empty()) return dynamic_slot;
    return String("user://hydro1-sandbox/node-")+itos(node_id)+"-island-"+itos(dynamic_island)+".zhws";
}

bool GroupWorld::save_dynamic_water_file(const String &path) try {
    if (suppress_legacy_water || external_water_driven) return false;
    if (!dynamic_water || dynamic_candidate || !dynamic_frame || !dynamic_frame->error.empty() ||
        dynamic_frame->window_id!=dynamic_window || dynamic_frame->works_revision!=dynamic_water->works()->revision)
        throw SlotError{"ZHWS pending changes"};
    const String file=water_path(path.is_empty()?get_dynamic_water_slot():path);
    swe::DynamicWaterState state;
    std::string raw,reason;
    if (!swe::try_export_water_state(dynamic_frame->macro,water_identity(*watershed_runtime,dynamic_island),
                                      dynamic_follow,state,&raw,reason)) {
        dynamic_storage_error=String::utf8(reason.c_str());
        return false;
    }
    PackedByteArray payload;
    payload.resize(int64_t(raw.size()));
    std::memcpy(payload.ptrw(),raw.data(),raw.size());
    if (DirAccess::make_dir_recursive_absolute(file.get_base_dir())!=OK)
        throw SlotError{"ZHWS cannot create directory"};
    const auto temp=file+String(".tmp");
    auto f=FileAccess::open(temp,FileAccess::WRITE);
    if (f.is_null() || !f->store_buffer(payload)) throw SlotError{"ZHWS write failed"};
    f->close();
    if (FileAccess::get_file_as_bytes(temp)!=payload || DirAccess::rename_absolute(temp,file)!=OK)
        throw SlotError{"ZHWS replacement failed"};
    dynamic_storage_error=String();
    dynamic_storage_status=vformat(String(U"已保存 %.2f s"),dynamic_frame->sim_time_s);
    return true;
} catch (const SlotError &e) {
    dynamic_storage_error=String::utf8(e.reason);
    return false;
} catch (...) {
    dynamic_storage_error=String(U"水情文件操作失败");
    return false;
}

bool GroupWorld::clear_dynamic_water_file(const String &path) try {
    const auto file=water_path(path.is_empty()?get_dynamic_water_slot():path);
    if (dynamic_candidate) throw SlotError{"ZHWS busy"};
    if (FileAccess::file_exists(file)) {
        auto f=FileAccess::open(file,FileAccess::READ);
        if (f.is_null() || f->get_buffer(4).get_string_from_ascii()!="ZHWS")
            throw SlotError{"ZHWS invalid slot"};
        f->close();
        if (DirAccess::remove_absolute(file)!=OK) throw SlotError{"ZHWS removal failed"};
    }
    dynamic_storage_error=String();
    dynamic_storage_status=String(U"已清除存档");
    return true;
} catch (const SlotError &e) {
    dynamic_storage_error=String::utf8(e.reason);
    return false;
} catch (...) {
    dynamic_storage_error=String(U"水情文件操作失败");
    return false;
}

bool GroupWorld::load_dynamic_water_file(const String &path,bool revisit) try {
    if (suppress_legacy_water || external_water_driven) return false;
    if (!loaded || !watershed_runtime || dynamic_candidate) throw SlotError{"ZHWS not ready"};
    const auto file=water_path(path.is_empty()?get_dynamic_water_slot():path);
    const auto f=FileAccess::open(file,FileAccess::READ);
    if (f.is_null() || f->get_length()<12 || f->get_length()>swe::water_file_limit)
        throw SlotError{"ZHWS missing or invalid file"};
    const auto bytes=f->get_buffer(int64_t(f->get_length()));
    if (uint64_t(bytes.size())!=f->get_length()) throw SlotError{"ZHWS truncated"};
    const std::string_view raw(reinterpret_cast<const char*>(bytes.ptr()),size_t(bytes.size()));
    // 从已验签的岛体集合取期望身份。文件自身的身份从不充当期望值。
    std::string error="ZHWS missing hydro";
    for (const auto &[island,entry]:watershed_runtime->calendars) {
        if (!entry.hydro || (dynamic_water && island!=dynamic_island)) continue;
        swe::DynamicWaterState state;
        if (!swe::try_read_water_state(raw,water_identity(*watershed_runtime,island),state,error)) continue;
        const auto *clock=WorldClock::get_singleton();
        // 以秒相减，避免在历日大数上舍入，造成同刻档被误判为极短的离岛续算。
        const double origin=clock ? (state.id.opening_day-clock->get_calendar_offset())*86400. : 0.;
        const double elapsed=revisit && clock ? std::max(0.,clock->get_seconds()-(origin+state.budget.elapsed_s)) : 0.;
        return stage_water_state(std::move(state),elapsed);
    }
    dynamic_storage_error=String::utf8(error.c_str());
    return false;
} catch (const SlotError &e) {
    dynamic_storage_error=String::utf8(e.reason);
    return false;
} catch (...) {
    dynamic_storage_error=String(U"水情文件操作失败");
    return false;
}

bool GroupWorld::catchup_dynamic_water(double seconds) try {
    if (suppress_legacy_water || external_water_driven) return false;
    if (!dynamic_water || !dynamic_frame || dynamic_candidate || !(seconds>0 && std::isfinite(seconds)) ||
        dynamic_frame->works_revision!=dynamic_water->works()->revision || dynamic_frame->window_id!=dynamic_window)
        throw SlotError{"ZHWS catchup unavailable"};
    swe::DynamicWaterState state;
    std::string reason;
    if (!swe::try_export_water_state(dynamic_frame->macro,water_identity(*watershed_runtime,dynamic_island),
                                      dynamic_follow,state,nullptr,reason)) {
        dynamic_storage_error=String::utf8(reason.c_str());
        return false;
    }
    return stage_water_state(std::move(state),seconds);
} catch (const SlotError &e) {
    dynamic_storage_error=String::utf8(e.reason);
    return false;
} catch (...) {
    dynamic_storage_error=String(U"水情文件操作失败");
    return false;
}

void GroupWorld::bind_macro_water(int island,std::shared_ptr<const MacroTerrainEdits> edits) {
    if (!watershed_runtime) return;
    auto &entry=watershed_runtime->calendars.at(island);
    entry.macro=std::move(edits);
    entry.catchments.reset();
}

Dictionary GroupWorld::get_macro_catchment_summary() const {
    Dictionary result;
    if (!watershed_runtime || !dynamic_frame || !dynamic_frame->macro.state || dynamic_candidate) return result;
    auto &entry=watershed_runtime->calendars.at(dynamic_island);
    const auto &h=*entry.hydro;
    const auto overlay=dynamic_frame->macro.hydro_overlay();
    // 由主线程首次查询时按已接受版本重算。F9 的逐帧读数只消费水账。
    if (!entry.catchments) entry.catchments=std::make_shared<swe::CatchmentSummary>(
        swe::recalculate_catchments(*entry.body,h,overlay.get()));
    const auto &s=*entry.catchments;
    Array owners,columns;
    double land=0,lake=0,effective=0,captured=0;
    for (int i=0;i<int(s.areas.size());++i) {
        const auto &a=s.areas[i];
        const auto old=i<=s.rim?h.areas()[i]:isl::HydroArea{};
        land+=a.land_m2;
        lake+=a.lake_m2;
        effective+=a.effective_m2;
        if (i>s.rim) captured+=s.captured_m2[i];
        Dictionary d;
        d["owner"]=i;
        d["kind"]=i<h.reaches()?"reach":i<s.rim?"lake":i==s.rim?"rim":"void";
        d["land_m2"]=a.land_m2;
        d["lake_m2"]=a.lake_m2;
        d["effective_m2"]=a.effective_m2;
        d["delta_m2"]=a.land_m2+a.lake_m2-old.land_m2-old.lake_m2;
        d["effective_delta_m2"]=a.effective_m2-old.effective_m2;
        d["captured_m2"]=s.captured_m2[i];
        d["lost_m2"]=s.lost_m2[i];
        owners.push_back(d);
    }
    if (overlay) for (const auto &e:dynamic_frame->macro.hydro_columns().entries) {
        const auto &c=overlay->cells.at(e.index);
        Dictionary d;
        d["index"]=int64_t(e.index);
        d["land_m2"]=c.land_m2;
        d["lake_m2"]=c.lake_m2;
        d["source_y"]=c.original.elevation_m;
        d["top_y"]=c.current.elevation_m;
        d["precipitation_scale"]=c.current.precipitation_scale;
        d["warming_c"]=c.current.offset_c-c.original.offset_c;
        d["source_runoff_ratio"]=c.original.runoff_ratio;
        d["runoff_ratio"]=c.current.runoff_ratio;
        d["ksat_m_day"]=c.ksat_m_day;
        d["material"]=int(c.material);
        d["bfi"]=c.current.bfi;
        d["snow_mm"]=e.stores.snow_mm;
        d["fast_mm"]=e.stores.fast_mm;
        d["slow_mm"]=e.stores.slow_mm;
        columns.push_back(d);
    }
    result["owners"]=owners;
    result["columns"]=columns;
    result["land_m2"]=land;
    result["lake_m2"]=lake;
    result["effective_m2"]=effective;
    result["removed_m2"]=s.removed_m2;
    result["void_captured_m2"]=captured;
    result["bed_version"]=int64_t(dynamic_frame->bed_version);
    return result;
}

bool GroupWorld::stage_water_state(swe::DynamicWaterState state,double absence) {
    if (suppress_legacy_water || external_water_driven) return false;
    auto *clock=WorldClock::get_singleton();
    if (!clock || !clock->is_external_pace()) throw SlotError{"ZHWS physical clock required"};
    const int id=state.id.island;
    auto &w=*watershed_runtime;
    const auto &entry=w.calendars.at(id);
    auto opening=terrain.get_island_body_at(id);
    if (!opening || opening->calendar_day!=w.initial_day) opening=w.body_snapshot(id,w.initial_day,river_mesh_rules.chunk_m);
    if (entry.macro && opening->macro!=entry.macro) {
        auto current=std::make_shared<IslandBodySnapshot>(*opening);
        current->macro=entry.macro;
        opening=current;
    }
    auto candidate=std::make_shared<swe::DynamicWaterRuntime>(opening,entry.hydro,w.body_weather,entry.terrain_version,0,weather.calendar(),water_preparer());
    candidate->set_steady_cache(dynamic_steady_enabled,entry.hydro_version);
    const bool follow=state.follow;
    if (!candidate->resume_macro(std::move(state),water_identity(w,id),absence,dynamic_window,
                                 dynamic_frame?dynamic_frame->revision:0,dynamic_frame)) {
        dynamic_storage_error=String::utf8(candidate->last_work_error().c_str());
        return false;
    }
    if (dynamic_water) dynamic_water->set_paused(true);
    dynamic_candidate=std::move(candidate);
    dynamic_pending_follow=follow;
    dynamic_pending_island=id;
    dynamic_absence=absence;
    dynamic_storage_error=String();
    dynamic_storage_status=absence>0 ? String(U"离岛宏观续算中") : String(U"正在恢复水情");
    clock->advance_external(0,0);
    set_physics_process_priority(-999);
    set_physics_process(true);
    return true;
}

void GroupWorld::poll_water_state() {
    const auto frame=dynamic_candidate->poll_snapshot();
    if (!frame || frame->waiting_for_tiles) return;
    auto *clock=WorldClock::get_singleton();
    if (!frame->error.empty() || !clock || !clock->restore_water_time(watershed_runtime->initial_day,frame->sim_time_s)) {
        dynamic_storage_error=frame->error.empty()?String(U"物理钟无法恢复"):String::utf8(frame->error.c_str());
        dynamic_storage_status=String(U"恢复失败");
        dynamic_candidate.reset();
        if (dynamic_water) dynamic_water->set_paused(false);
        return;
    }
    water_waiting_display.reset();
    dynamic_water=std::move(dynamic_candidate);
    dynamic_frame=frame;
    dynamic_island=dynamic_pending_island;
    dynamic_window=frame->window_id;
    dynamic_follow=dynamic_pending_follow;
    dynamic_anchor=Vector2(focus.x,focus.z);
    dynamic_anchor_valid=true;
    dynamic_moved_at=0;
    dynamic_wall_usec=Time::get_singleton()->get_ticks_usec();
    dynamic_water->set_target_rate(clock->get_target_rate());
    dynamic_storage_status=vformat(String(U"已恢复 %.2f s"),frame->sim_time_s);
    refresh_dynamic_water_view(*dynamic_water->works());
    publish_water_fold_sideband();
}

void GroupWorld::set_dynamic_water_follow(bool follow) {
    if (suppress_legacy_water || external_water_driven || dynamic_candidate) return;
    dynamic_follow=follow;
    dynamic_moved_at=0;
    if (follow) follow_water_focus(true);
}

void GroupWorld::set_dynamic_water_steady_cache(bool enabled) {
    if (suppress_legacy_water || external_water_driven || dynamic_candidate || dynamic_steady_enabled==enabled) return;
    dynamic_steady_enabled=enabled;
    if (dynamic_water && watershed_runtime) {
        const auto &entry=watershed_runtime->calendars.at(dynamic_island);
        dynamic_window=dynamic_water->set_steady_cache(enabled,entry.hydro_version);
    }
}

bool GroupWorld::wake_dynamic_water() {
    return !suppress_legacy_water && !external_water_driven && !dynamic_candidate && dynamic_water && dynamic_water->wake_steady();
}

std::shared_ptr<const swe::DynamicWaterSnapshot> GroupWorld::steady_water_frame() const {
    return !dynamic_candidate && dynamic_frame && dynamic_frame->window_id==dynamic_window &&
            dynamic_frame->steady_reference && dynamic_frame->steady.last.converged ?
            dynamic_frame : nullptr;
}

void GroupWorld::follow_water_focus(bool force) {
    if (!dynamic_follow || !dynamic_frame || !dynamic_water || dynamic_candidate ||
        dynamic_frame->window_id!=dynamic_window || !focus.is_finite()) return;
    const auto published=dynamic_water->poll_snapshot();
    if (!published || published->waiting_for_tiles || !published->error.empty()) return;
    const Vector2 here(focus.x,focus.z);
    if (!dynamic_anchor_valid) {dynamic_anchor=here; dynamic_anchor_valid=true;}
    const Vector2 center(real_t(dynamic_frame->grid.west_m+256),real_t(dynamic_frame->grid.north_m+256));
    if ((!force && here.distance_squared_to(dynamic_anchor)<0.0625f) || here.distance_squared_to(center)<=96.f*96.f) {
        dynamic_moved_at=0;
        return;
    }
    const auto now=Time::get_singleton()->get_ticks_usec();
    // 跨出滞回圈后短暂去抖，给同帧显式切站和瞬移落点更新留出时间。
    if (!dynamic_moved_at) dynamic_moved_at=now;
    if (!force && now-dynamic_moved_at<150000) return;
    if (get_island_at(here.x,here.y)!=dynamic_island || !std::isfinite(get_surface_height(here.x,here.y))) return;
    // 沿河连续跟随仅移动约 96 m 时新旧 512 m 窗高度重叠，保留当前动态水面直至新帧原子交接，避免闪回静态水。
    const bool overlap_follow=!force && here.distance_squared_to(center)<200.f*200.f;
    relocate_dynamic_water_center(here.x,here.y,overlap_follow);
}

bool GroupWorld::restore_group_water(const String &directory) {
    if (suppress_legacy_water || external_water_driven || directory.is_empty() || !loaded || !watershed_runtime || dynamic_candidate) return false;
    for (const auto &[id,entry]:watershed_runtime->calendars) if (entry.hydro) {
        const auto file=directory.path_join("dynamic_water").path_join("node-"+itos(node_id)+"-island-"+itos(id)+".zhws");
        if (FileAccess::file_exists(file)) return load_dynamic_water_file(file,true);
    }
    return false;
}

bool GroupWorld::dynamic_source(int island) const {
    return (dynamic_water && dynamic_island == island) || (dynamic_candidate && dynamic_pending_island==island);
}

bool GroupWorld::set_dynamic_water_center(double x, double z) {
    if (suppress_legacy_water || external_water_driven) return false;
    return relocate_dynamic_water_center(x,z,false);
}

bool GroupWorld::relocate_dynamic_water_center(double x, double z, bool keep_view) try {
    if (suppress_legacy_water || external_water_driven || !loaded || loading || dynamic_candidate || !std::isfinite(x) || !std::isfinite(z) || !watershed_runtime ||
            watershed_runtime->stopping.load()) return false;
    const auto *clock = WorldClock::get_singleton();
    if (!clock || !clock->is_external_pace() || clock->get_day_seconds() != PhysicalPace::day_seconds) return false;
    const int id = get_island_at(x,z);
    const auto it = watershed_runtime->calendars.find(id);
    if (it == watershed_runtime->calendars.end() || !it->second.hydro) {
        ERR_PRINT(String(U"动态水中心缺少已校验的 .hydro 伴生档"));
        return false;
    }
    if (!dynamic_water) {
        auto *source=WorldClock::get_singleton();
        auto pause=callable_mp(this,&GroupWorld::align_water_time);
        if (!source->is_connected("external_pause",pause)) source->connect("external_pause",pause);
        const auto snapshot = terrain.get_island_body_at(id);
        if (!snapshot || std::abs(snapshot->calendar_day-clock->get_calendar_day()) > 1.e-10)
            throw std::invalid_argument("动态水开局与世界时钟不一致");
        dynamic_water = std::make_shared<swe::DynamicWaterRuntime>(snapshot,it->second.hydro,
                watershed_runtime->body_weather,it->second.terrain_version,0,weather.calendar(),water_preparer());
        dynamic_island = id;
        dynamic_water->set_steady_cache(dynamic_steady_enabled,it->second.hydro_version);
        dynamic_water->set_target_rate(clock->get_target_rate());
        set_physics_process_priority(-999); // 时钟之后、其他物理消费者之前
        set_physics_process(true);
    }
    if (dynamic_island != id) return false;
    water_waiting_display.reset();
    dynamic_window = dynamic_water->set_center(x,z,dynamic_frame);
    dynamic_anchor=Vector2(focus.x,focus.z);
    dynamic_anchor_valid=bool(dynamic_frame);
    dynamic_moved_at=0;
    // 显式切窗/远距瞬移时立即释放旧动态水面并恢复旧静态块；短距沿河自动跟随保留重叠水面直到新帧就绪。
    if (!keep_view && dynamic_draw.window && dynamic_draw.window!=dynamic_window) clear_dynamic_water_view(true);
    dynamic_wall_usec = Time::get_singleton()->get_ticks_usec();
    return dynamic_window != 0;
} catch (const std::exception &e) {
    ERR_PRINT(String(U"动态水激活失败 ")+String::utf8(e.what()));
    return false;
}

bool GroupWorld::inject_water_failure_for_test(bool render,bool reject) {
    if (!dynamic_water || DisplayServer::get_singleton()->get_name()!="headless") return false;
    dynamic_water->inject_for_test(render,reject);
    return true;
}

bool GroupWorld::recover_dynamic_water() {
    if (!dynamic_water || !dynamic_water->diagnostics().failed || !dynamic_frame || dynamic_candidate) return false;
    swe::DynamicWaterState state;
    std::string reason;
    if (!swe::try_export_water_state(dynamic_frame->macro,water_identity(*watershed_runtime,dynamic_island),
                                    dynamic_follow,state,nullptr,reason)) {
        dynamic_storage_error=String::utf8(reason.c_str());
        return false;
    }
    return stage_water_state(std::move(state),0.);
}

void GroupWorld::align_water_time() {
    if (!dynamic_water || !dynamic_frame || dynamic_candidate || dynamic_frame->window_id!=dynamic_window) return;
    dynamic_water->set_target_rate(0.);
    const double t=dynamic_water->diagnostics().clock.accepted;
    if (dynamic_frame->sim_time_s>=t) return;
    const auto aligned=dynamic_water->align(dynamic_frame,t);
    if (aligned && aligned!=dynamic_frame && aligned->error.empty()) {
        water_waiting_display.reset();
        dynamic_frame=aligned;
        refresh_dynamic_water_view(*dynamic_water->works());
    }
}

void GroupWorld::_physics_process(double /*delta*/) {
    if (!physics_on) return;
    if (dynamic_candidate) { poll_water_state(); return; }
    if (!dynamic_water) return;
    auto *clock = WorldClock::get_singleton();
    if (!clock || !clock->is_external_pace()) {
        dynamic_water->set_target_rate(0.0);
        return;
    }
    const auto now = Time::get_singleton()->get_ticks_usec();
    const double wall = double(now-dynamic_wall_usec)*1.e-6;
    dynamic_wall_usec = now;
    const double target = clock->get_target_rate();
    const auto prior=dynamic_water->diagnostics();
    dynamic_water->set_target_rate(target);
    const auto solved=dynamic_water->poll_physics();
    if (!solved) return;
    if (!solved->error.empty()) {
        if (dynamic_work_error!=String::utf8(solved->error.c_str())) {
            dynamic_work_error=String::utf8(solved->error.c_str());
            if (auto log=FileAccess::open("user://water-physics-fault.log",FileAccess::WRITE);log.is_valid())
                log->store_line(dynamic_work_error);
            ERR_PRINT(String(U"动态水物理故障，可从上次接受帧重建 ")+dynamic_work_error);
        }
        clock->set_target_rate(0.);
        return;
    }

    const auto works=dynamic_water->works();
    const bool waiting=solved->waiting_for_tiles || solved->window_id!=dynamic_window ||
        solved->works_revision!=works->revision;
    const double dt=dynamic_water->accept_wall(wall,target,dynamic_frame && dynamic_frame->render?
        dynamic_frame->sim_time_s:prior.clock.displayed,waiting);
    const auto pace=dynamic_water->diagnostics().clock;
    if (target>0.) clock->advance_external(dt,pace.actual);
    if (waiting) {publish_water_fold_sideband();return;}
    auto fresh=dynamic_water->poll_snapshot();
    const auto valid=[&](const auto &s) {
        return s && !s->waiting_for_tiles && s->error.empty() && s->window_id==dynamic_window &&
            s->works_revision==works->revision && (!dynamic_frame || s->revision>dynamic_frame->revision);
    };
    if (!valid(water_waiting_display)) water_waiting_display.reset();
    if (valid(fresh) && fresh->sim_time_s>pace.accepted+1.e-9) {
        if (!water_waiting_display) water_waiting_display=fresh;
        fresh=water_waiting_display;
    }
    if (valid(fresh) && fresh->sim_time_s<=pace.accepted+1.e-9) {
        const auto sync_begin=std::chrono::steady_clock::now();
        dynamic_frame=fresh;
        water_waiting_display.reset();
        water_sync_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-sync_begin).count();
        water_sync_peak_ms=std::max(water_sync_peak_ms,water_sync_ms);
        refresh_dynamic_water_view(*works);
    }
    publish_water_fold_sideband();
    follow_water_focus(false);
}

void GroupWorld::publish_water_fold_sideband() const {
    sim::FoldSidebandTiming sb;
    sb.snapshot_sync_ms = water_sync_ms;
    sb.snapshot_sync_peak_ms = water_sync_peak_ms;
    sb.render_submit_ms = water_view_ms;
    sb.render_submit_peak_ms = water_view_peak_ms;
    sb.gpu_water_ms = -1.0;
    if (const auto *clock = WorldClock::get_singleton()) {
        sb.has_clock_override = true;
        sb.target_time_scale = clock->get_target_rate();
        sb.actual_time_scale = clock->get_actual_rate();
        sb.paused = !(sb.target_time_scale > 0.0);
    }
    sim::FoldRegistry::global().update_sideband_timing("water", sb);
}

String GroupWorld::get_fold_summary_json(int top_k) const {
    const size_t k = top_k > 0 ? size_t(top_k) : size_t(8);
    const std::string json = sim::FoldRegistry::global().summary_json(k);
    return String::utf8(json.c_str(), int64_t(json.size()));
}

String GroupWorld::get_fold_events_json(int64_t since_seq, int limit) const {
    const uint64_t since = since_seq > 0 ? uint64_t(since_seq) : 0;
    const size_t cap = limit > 0 ? size_t(limit) : size_t(64);
    const std::string json = sim::FoldRegistry::global().events_json(since, cap);
    return String::utf8(json.c_str(), int64_t(json.size()));
}

String GroupWorld::get_fold_unit_json(const String &scope_path) const {
    const CharString utf8 = scope_path.utf8();
    const std::string path(utf8.get_data(), size_t(utf8.length()));
    const std::string json = sim::FoldRegistry::global().unit_json(path);
    return String::utf8(json.c_str(), int64_t(json.size()));
}

String GroupWorld::query_fold_units_json(const String &system, const String &state, int limit) const {
    sim::FoldUnitQuery q;
    if (!system.is_empty()) {
        const CharString utf8 = system.utf8();
        q.system.assign(utf8.get_data(), size_t(utf8.length()));
    }
    if (!state.is_empty()) {
        const CharString utf8 = state.utf8();
        q.state = sim::parse_fold_state(std::string(utf8.get_data(), size_t(utf8.length())));
    }
    q.limit = limit > 0 ? size_t(limit) : size_t(64);
    const std::string json = sim::FoldRegistry::global().query_units_json(q);
    return String::utf8(json.c_str(), int64_t(json.size()));
}

Dictionary GroupWorld::get_fold_summary(int top_k) const {
    const Variant parsed = JSON::parse_string(get_fold_summary_json(top_k));
    if (parsed.get_type() == Variant::DICTIONARY) return parsed;
    return Dictionary();
}

bool GroupWorld::export_fold_report_json(const String &path, int top_k, int event_limit) const {
    if (path.is_empty()) return false;
    const String dir = path.get_base_dir();
    if (!dir.is_empty()) DirAccess::make_dir_recursive_absolute(dir);
    auto file = FileAccess::open(path, FileAccess::WRITE);
    if (file.is_null()) return false;
    const size_t k = top_k > 0 ? size_t(top_k) : size_t(8);
    const size_t ev = event_limit > 0 ? size_t(event_limit) : size_t(128);
    const std::string payload = sim::FoldRegistry::global().full_report_json(k, ev);
    const bool ok = file->store_string(String::utf8(payload.c_str(), int64_t(payload.size())) + String("\n"));
    file->close();
    return ok;
}

Dictionary GroupWorld::get_conduit_summary() const {
    Dictionary result;
    if (!dynamic_frame || !dynamic_frame->macro.state) return result;
    Array systems;
    for (const auto &[id,c]:dynamic_frame->macro.conduits().active) {
        Dictionary data;
        data["cavity_id"]=id; data["kind"]=int(c.kind);
        data["initial_m3"]=c.initial_m3; data["current_m3"]=c.current_m3();
        data["in_m3"]=c.in_m3; data["out_m3"]=c.out_m3; data["removed_m3"]=c.removed_m3;
        data["residual_m3"]=c.residual_m3();
        Array sections,portals;
        for (size_t i=0;i<c.volumes.size();++i) {
            const auto &s=c.path->at(i);
            Dictionary node;
            node["x"]=s.x;node["z"]=s.z;node["arc_m"]=s.arc_m;node["length_m"]=s.length_m;
            node["invert_m"]=s.invert;node["crown_m"]=s.crown;node["area_m2"]=s.area_m2;
            node["capacity_m3"]=s.capacity_m3;node["volume_m3"]=c.volumes[i];
            sections.push_back(node);
        }
        for (const auto &p:c.portals) {
            Dictionary row;
            row["type"]=p.type==swe::PortalType::sink?"sink":p.type==swe::PortalType::spring?"spring":"cut";
            row["x"]=p.x;row["z"]=p.z;row["bed_y"]=p.bed;
            row["section"]=int(p.section);row["arc_m"]=c.path->at(p.section).arc_m;
            row["surface_head_m"]=p.surface_head;row["pipe_head_m"]=p.pipe_head;
            row["flow_m3s"]=p.flow_m3s;row["in_m3"]=p.in_m3;row["out_m3"]=p.out_m3;
            row["through_void"]=p.drain;row["removed_m3"]=p.removed_m3;
            row["fine"]=dynamic_frame->index_at(p.x,p.z)>=0;
            portals.push_back(row);
        }
        data["sections"]=sections;data["portals"]=portals;
        systems.push_back(data);
    }
    result["conduits"]=systems;
    result["revision"]=int64_t(dynamic_frame->revision);
    result["sim_time_s"]=dynamic_frame->sim_time_s;
    return result;
}

Dictionary GroupWorld::sample_water_reference_for_test(const PackedVector2Array &points) {
    if (!dynamic_frame || DisplayServer::get_singleton()->get_name()!="headless") return {};
    Dictionary d;
    d["t"]=dynamic_frame->sim_time_s;
    if (points.is_empty()) {
        water_test_reference=dynamic_frame;
        return d;
    }
    auto frame=std::move(water_test_reference);
    if (!frame || frame->works_revision!=dynamic_frame->works_revision) return {};
    std::vector<std::pair<double,double>> sites;
    for (int i=0;i<points.size();++i) sites.emplace_back(points[i].x,points[i].y);
    std::vector<swe::MacroReading> readings;
    if (!frame->macro.reference_samples(dynamic_frame->sim_time_s,sites,readings)) return {};
    Array samples;
    for (const auto &p:readings)
        samples.push_back(Array::make(p.stage_m,p.vx_m_s,p.vz_m_s,p.depth_m));
    d["samples"]=samples;
    return d;
}

Dictionary GroupWorld::get_dynamic_water_stats() const {
    Dictionary d;
    d["enabled"] = has_dynamic_water();
    d["ready"] = !dynamic_candidate && dynamic_frame && dynamic_frame->window_id == dynamic_window && dynamic_frame->error.empty();
    d["follow_player"]=dynamic_follow;
    d["steady_cache_enabled"]=dynamic_steady_enabled;
    d["steady_building"]=dynamic_water && dynamic_water->steady_building();
    const swe::SteadyStats empty;
    const auto &cache=dynamic_frame ? dynamic_frame->steady : empty;
    d["steady_cache_hits"]=int64_t(cache.hits);
    d["steady_cache_misses"]=int64_t(cache.misses);
    d["steady_cache_entries"]=int64_t(cache.entries);
    d["steady_cache_bytes"]=int64_t(cache.bytes);
    d["steady_cache_budget_bytes"]=int64_t(cache.budget_bytes);
    d["steady_cache_evictions"]=int64_t(cache.evictions);
    d["steady_last_hit"]=cache.last_hit;
    d["steady_last_build_ms"]=cache.last_build_ms;
    d["steady_entry_build_ms"]=cache.last.build_ms;
    d["steady_last_hit_ms"]=cache.last_hit_ms;
    d["steady_last_entry_bytes"]=int64_t(cache.last.bytes);
    d["steady_reference"]=dynamic_frame && dynamic_frame->steady_reference;
    d["steady_converged"]=bool(steady_water_frame());
    d["steady_dormant_tiles"]=dynamic_frame && dynamic_frame->window_id==dynamic_window &&
                              dynamic_frame->steady_dormant ? 1 : 0;
    d["steady_wake_count"]=dynamic_frame ? int64_t(dynamic_frame->steady_wake_count) : 0;
    d["steady_relaxation_s"]=cache.last.seconds;
    d["steady_steps"]=int64_t(cache.last.steps);
    d["steady_fine_steps"]=int64_t(cache.last.fine_steps);
    d["steady_quiet_cells"]=int64_t(cache.last.quiet_cells);
    d["steady_max_drift_m_s"]=cache.last.max_drift_m_s;
    d["steady_flux_change_m2_s2"]=cache.last.flux_change_m2_s2;
    d["steady_relative_volume_rate"]=cache.last.relative_volume_rate;
    d["steady_max_residual"]=cache.last.max_residual;
    d["steady_hydro_supply_m3"]=cache.last.hydro_supply_m3;
    d["storage_busy"]=bool(dynamic_candidate);
    d["storage_status"]=dynamic_storage_status;
    d["storage_error"]=dynamic_storage_error;
    d["save_path"]=get_dynamic_water_slot();
    d["catchup_s"]=dynamic_absence;
    d["body_water_revision"] = int64_t(body_water_revision);
    d["wet_shore_enabled"]=wet_texture.is_valid();
    d["wet_shore_revision"]=int64_t(wet_revision);
    d["wet_shore_wet_cells"]=wet_revision ? dynamic_frame->shore.wet_cells : 0;
    d["wet_shore_receding_cells"]=wet_revision ? dynamic_frame->shore.receding_cells : 0;
    d["wet_shore_compute_ms"]=wet_revision ? dynamic_frame->shore.compute_ms : 0.;
    d["water_render_ms"]=water_view_ms;
    d["water_render_peak_ms"]=water_view_peak_ms;
    d["water_peak_when"]=water_peak_when;
    d["water_peak_bed_ms"]=water_peak_bed_ms;
    d["water_peak_flight_ms"]=water_peak_flight_ms;
    d["water_peak_shore_ms"]=water_peak_shore_ms;
    d["water_peak_profile_ms"]=water_peak_profile_ms;
    d["water_bed_ms"]=water_bed_ms;
    d["water_profiles_ms"]=water_profiles_ms;
    d["water_flight_ms"]=waterfall_update_ms;
    d["wet_shore_upload_ms"]=wet_upload_ms;
    d["wet_shore_max_upload_ms"]=wet_max_upload_ms;
    d["dynamic_wet_rect"]=wet_rect;
    d["requested_window"] = int64_t(dynamic_window);
    d["island"] = dynamic_island;
    d["last_work_error"] = dynamic_work_error;
    d["dynamic_shading_tracked"] = dynamic_draw.water_material.is_valid() &&
        std::find(shaded.begin(),shaded.end(),dynamic_draw.water_material)!=shaded.end();
    if (body_water_material.is_valid()) d["static_water_clip"]=body_water_material->get_shader_parameter("dynamic_water_clip");
    if (far_water_material.is_valid()) d["static_far_clip"]=far_water_material->get_shader_parameter("dynamic_water_clip");
    const auto *clock = WorldClock::get_singleton();
    d["target_rate"] = clock ? clock->get_target_rate() : 0.0;
    d["actual_rate"] = clock ? clock->get_actual_rate() : 0.0;
    const auto pending = dynamic_water ? dynamic_water->poll_physics() : nullptr;
    const auto diag=dynamic_water?dynamic_water->diagnostics():swe::WaterDiagnostics{};
    d["physics_failed"]=diag.failed;
    d["render_failures"]=int64_t(diag.render_errors);
    d["render_error"]=String::utf8(diag.render_error.c_str());
    d["trial_rejections"]=int64_t(diag.rejected);
    d["requested_time_s"]=diag.clock.requested;
    d["cancelled_time_s"]=diag.clock.cancelled;
    d["accepted_time_s"]=diag.clock.accepted;
    d["displayed_time_s"]=diag.clock.displayed;
    d["time_debt_s"]=diag.clock.debt();
    d["peak_debt_s"]=diag.clock.peak_debt;
    d["recovery_wall_s"]=diag.clock.recovery;
    d["solve_rate"]=pending?pending->solve_rate:0.;
    const bool waiting = pending && pending->waiting_for_tiles && pending->error.empty();
    d["waiting_for_tiles"] = waiting;
    d["missing_tile_count"] = waiting ? int64_t(pending->missing_tile_count) : 0;
    d["macro_coupled"] = dynamic_frame && dynamic_frame->macro_coupled;
    const auto *status = waiting ? pending.get() : dynamic_frame.get();
    d["waiting_steps"] = status ? int64_t(status->waiting_steps) : 0;
    d["macro_tiles_loaded"] = dynamic_frame ? int64_t(dynamic_frame->macro_tiles_loaded) : 0;
    d["macro_cache_bytes"] = status ? int64_t(status->macro_cache_bytes) : 0;
    d["macro_cache_pressure"] = status && status->macro_cache_pressure;
    if (waiting) d["actual_rate"] = 0.0;
    if (!dynamic_frame) return d;
    const auto &s = *dynamic_frame;
    const auto &a = s.audit;
    d["error"] = String::utf8(diag.failed && pending?pending->error.c_str():s.error.c_str());
    d["revision"] = int64_t(s.revision);
    d["dynamic_revision"] = int64_t(s.revision);
    d["window_id"] = int64_t(s.window_id);
    d["sim_time_s"] = diag.clock.accepted;
    d["snapshot_time_s"]=s.sim_time_s;
    d["guard_events"]=int64_t(s.fold.events);
    Array crossings;
    for (double t:s.fold.crossing_s) crossings.push_back(t);
    d["guard_crossings_s"]=crossings;
    d["graph_retries"]=int64_t(s.fold.retries);
    d["window_start_s"] = s.window_start_s;
    d["calendar_day"] = s.calendar_day;
    d["west_m"] = s.grid.west_m;
    d["north_m"] = s.grid.north_m;
    d["cell_m"] = s.grid.cell_m;
    d["columns"] = s.grid.columns;
    d["rows"] = s.grid.rows;
    d["threads"] = int(dynamic_water->threads());
    d["last_step_ms"] = s.last_step_ms;
    d["physics_solve_ms"] = s.physics_solve_ms;
    d["fold_transition_ms"] = s.fold_transition_ms;
    d["snapshot_capture_ms"] = s.snapshot_capture_ms;
    d["render_prep_ms"] = s.render_prep_ms;
    d["fine_substeps_last_step"] = int64_t(s.fine_substeps_last_step);
    d["active_fine_cells"] = int64_t(s.active_fine_cells);
    d["backlog_capped"] = s.backlog_capped;
    d["steps"] = int64_t(a.steps);
    const auto &all = s.island;
    const auto &underground=all.conduit;
    d["active_conduits"]=int64_t(s.macro.conduits().active.size());
    int ports=0;
    for (const auto &entry:s.macro.conduits().active) ports+=int(entry.second.portals.size());
    d["conduit_portals"]=ports;
    d["conduit_initial_m3"]=underground.initial_m3;
    d["conduit_current_m3"]=underground.current_m3;
    d["conduit_in_m3"]=underground.in_m3;
    d["conduit_out_m3"]=underground.out_m3;
    d["conduit_removed_m3"]=underground.removed_m3;
    d["conduit_exchange_m3s"]=underground.exchange_m3s;
    d["conduit_residual"]=underground.residual_m3()/std::max(1.,underground.initial_m3+underground.in_m3);
    d["coupled_steps"] = int64_t(all.steps);
    d["coupled_total_ms"] = s.coupled_total_ms;
    d["initial_m3"] = all.initial_m3;
    d["loaded_initial_m3"] = all.loaded_initial_m3;
    d["acquired_m3"] = all.current_m3; // 已接管页及在途水，不含待加载天然域
    d["current_m3"] = all.current_m3;
    d["macro_current_m3"] = all.macro_current_m3;
    d["remote_lake_exchange_m3"]=all.lake_exchange_m3();
    d["fine_current_m3"] = all.fine_current_m3;
    d["injected_m3"] = all.hydro_supply_m3+all.artificial_in_m3;
    d["pumped_m3"] = all.pumped_m3;
    d["boundary_out_m3"] = all.rim_outflow_m3;
    d["rim_outflow_m3"] = all.rim_outflow_m3;
    d["terrain_removed_m3"] = all.terrain_removed_m3;
    if (s.macro.state) {
        const auto &columns=s.macro.hydro_columns();
        const auto &land=columns.audit;
        const auto overlay=s.macro.hydro_overlay();
        d["edited_hydro_cells"]=int64_t(columns.entries.size());
        d["hydro_effective_area_delta_m2"]=overlay ? overlay->effective_delta_m2 : 0.;
        d["terrain_removed_snow_m3"]=land.terrain_removed_snow_m3;
        d["terrain_removed_subsurface_m3"]=land.terrain_removed_subsurface_m3;
        d["hydro_column_initial_m3"]=land.initial_m3;
        d["hydro_column_rain_m3"]=land.rain_m3;
        d["hydro_column_loss_m3"]=land.loss_m3;
        d["hydro_column_supply_m3"]=land.supplied_m3;
        d["hydro_column_current_m3"]=land.current_m3;
        d["hydro_column_returned_m3"]=land.returned_m3;
        d["hydro_column_residual"]=land.relative();
    }
    d["retired_rim_m3"] = all.retired_rim_m3;
    d["reflux_net_m3"] = all.reflux_net_m3;
    d["reflux_in_m3"] = all.reflux_in_m3;
    d["reflux_out_m3"] = all.reflux_out_m3;
    d["seam_max_m"] = s.seam_max_m;
    d["window_cache_slots"]=s.transfer.slots;
    d["water_fold_state"]=int(s.fold_state);
    d["fold_jumps"]=int64_t(s.fold.jumps);
    d["fold_cycles"]=int64_t(s.fold.cycles);
    d["fold_cooldown_s"]=s.fold.cooldown;
    d["fold_guard_margin"]=s.fold.margin;
    d["fold_stage_error"]=s.fold.stage_error;
    d["fold_flux_error"]=s.fold.flux_error;
    d["fold_guarded_zones"]=int64_t(s.river_audit.guarded_zones);
    d["catchup_jumps"]=int64_t(s.island.catchup_jumps);
    d["pending_s"]=s.pending_s;
    d["remote_through_m3"]=s.island.remote_through_m3;
    d["flight_packets"]=int64_t(s.macro.flight().packets.size());
    const auto solved=dynamic_water ? dynamic_water->poll_physics() : nullptr;
    d["solved_time_s"]=diag.clock.solved;
    d["solved_revision"]=int64_t(solved?solved->revision:s.revision);
    d["sloped_macro_zones"]=int64_t(s.sloped_macro_zones);
    d["flat_macro_zones"]=int64_t(s.flat_macro_zones);
    d["drain_shaft_count"]=int64_t(s.drain_shafts.size());
    int orphans=0;
    const auto owned=[&](uint64_t id){
        return std::any_of(s.drain_shafts.begin(),s.drain_shafts.end(),[&](const auto &shaft){return shaft.id==id;});
    };
    const auto &flight=s.macro.flight();
    for (const auto &stock:flight.columns) if (!owned(stock.source.id)) ++orphans;
    d["orphan_vertical_stocks"]=orphans;
    d["vertical_stock_count"]=int64_t(flight.columns.size());
    Dictionary mouths;
    for (const auto &source:flight.mouths) {
        double rate=0.,volume=0.;
        bool remote=false;
        for (const auto &p:flight.packets) if (p.source.natural() && uint32_t(p.source.id)==uint32_t(source.id)) {
            remote|=p.source.folded_mouth();
            if (p.end>=s.sim_time_s-1.e-8) rate+=p.rate;
            volume+=p.water.volume_m3;
        }
        Dictionary mouth;
        mouth["remote"]=remote;
        mouth["rate"]=rate;
        mouth["volume"]=volume;
        mouths[int(uint32_t(source.id))]=mouth;
    }
    d["natural_mouths"]=mouths;
    double q=0.,plug=0.;
    for (const auto &shaft:s.drain_shafts) q+=shaft.flow_m3s;
    for (const auto &c:s.macro.flight().columns) plug+=c.original;
    d["shaft_flow_m3s"]=q;
    d["initial_plug_m3"]=plug;
    d["vertical_m3"]=s.macro.flight().vertical_volume();
    d["flight_m3"]=s.flight_m3-s.macro.flight().vertical_volume();
    d["surface_m3"]=s.island.current_m3-s.flight_m3;
    d["graph_catchup_ms"]=s.island.catchup_ms;
    d["revisit_max_stage_jump_m"]=s.transfer.revisit_max_stage_jump_m;
    d["window_cache_bytes"]=int64_t(s.transfer.bytes);
    d["window_initial_zones"]=s.transfer.initial_zones;
    d["window_slope_zones"]=s.transfer.slope_zones;
    d["window_cached_zones"]=s.transfer.cached_zones;
    d["window_zone_error_m3"]=s.transfer.max_error_m3;
    d["window_slope_ms"]=s.transfer.slope_ms;
    d["residual_m3"] = all.residual_m3();
    const auto &column_state=s.macro.hydro_columns();
    double snow=0.,soil=0.;
    if (const auto overlay=s.macro.hydro_overlay()) for (const auto &e:column_state.entries) {
        const double area=overlay->cells.at(e.index).land_m2*.001;
        snow+=e.stores.snow_mm*area;
        soil+=(e.stores.fast_mm+e.stores.slow_mm)*area;
    }
    d["snow_m3"]=snow;
    d["soil_m3"]=soil;
    d["total_stock_m3"]=all.current_m3+underground.current_m3+soil+snow;
    d["relative_mass"]=all.relative_mass(column_state.audit);
    d["negative_depth_events"] = int64_t(a.negative_depth_events+all.negative_volume_events);
    d["negative_volume_events"] = int64_t(all.negative_volume_events);
    d["nan_inf_events"] = int64_t(a.nan_inf_events+all.nan_inf_events);
    d["clamped_volume_m3"] = a.clamped_volume_m3+all.clamped_volume_m3;
    d["hydro_supply_m3"] = all.hydro_supply_m3;
    d["fine_hydro_supply_m3"] = s.hydro_supply_m3;
    d["artificial_in_m3"] = all.artificial_in_m3;
    d["artificial_pump_m3"] = all.pumped_m3;
    d["bed_version"] = int64_t(s.bed_version);
    d["rebuilt_tiles"] = int64_t(s.rebuilt_tiles);
    d["migration_error_m3"] = s.migration_error_m3;
    d["works_revision"] = int64_t(s.works_revision);
    d["source_count"] = int64_t(s.source_count);
    d["dam_count"] = int64_t(s.dam_count);
    d["supply_area_m2"] = s.supply_area_m2;
    return d;
}

// 巡检只借用当前接受帧，不推动日历或触发新的地形页。
double GroupWorld::water_support_height(double x,double z) const {
    const double y=get_surface_height(x,z);
    if (!dynamic_frame || !dynamic_frame->dam_count || !std::isfinite(y)) return y;
    if (const auto *overlay=dynamic_frame->macro.solid_bed()) {
        const auto b=overlay->sample(x,z);
        if (b.holds_water()) return std::max(y,b.bed_y);
    }
    return y;
}

Dictionary GroupWorld::water_geometry_for_test(bool survey) const {
    Dictionary out;
    if (!dynamic_frame) return out;
    const auto &s=*dynamic_frame;
    out["revision"]=int64_t(s.revision);
    PackedByteArray links;
    links.resize(int64_t(s.land.size()));
    auto *link=links.ptrw();
    for (int i=0;i<int(s.land.size());++i) {
        const auto connected=[&](int j) {
            return swe::hydraulic_face(s,i,j)==swe::HydraulicFace::Connected;
        };
        link[i]=uint8_t((i%s.grid.columns+1<s.grid.columns && connected(i+1)?1:0) |
                       (i+s.grid.columns<int(s.land.size()) && connected(i+s.grid.columns)?2:0));
    }
    out["connected"]=links;
    if (!survey) return out;
    const auto resident=terrain.get_island_body_at(dynamic_island);
    const auto *active=s.macro.opening();
    if (!active || !resident || !resident->calibration) return out;
    int stations=0,mismatch=0;
    double maximum=0.;
    const auto &a=resident->water,&b=active->water;
    swe::WaterAtlas atlas;
    atlas.build(s.macro.render_profiles());
    for (const auto &reach:resident->body->reaches) {
        const int r=reach.id;
        for (size_t i=0;i<reach.stations.size();++i) {
            const double delta=atlas.sample(-1,r,reach.stations[i].s_m)[0];
            const double diff=std::abs(a.reach_stage_m[r][i]+delta-b.reach_stage_m[r][i]);
            const double depth=std::abs(a.reach_max_depth_m[r][i]-b.reach_max_depth_m[r][i]);
            maximum=std::max({maximum,diff,depth});
            mismatch+=!std::isfinite(diff+depth) || diff>.005 || depth>.005;
            ++stations;
        }
    }
    out["stations"]=stations;
    out["reaches"]=int(resident->body->reaches.size());
    out["mismatch"]=mismatch;
    out["max_error_m"]=maximum;
    out["cloud_y"]=active->cloud_y;
    Array sites;
    for (const auto &lake:resident->body->lakes) {
        Dictionary site;
        site["lake"]=lake.id;
        site["x"]=lake.cx;site["z"]=lake.cz;
        site["stage"]=a.lake_stage_m[lake.id];
        site["volume"]=a.lake_volume_m3[lake.id];
        sites.push_back(site);
    }
    out["lakes"]=sites;
    return out;
}

Dictionary GroupWorld::get_dynamic_water_cell(int column, int row) const {
    Dictionary result;
    if (!dynamic_frame || !dynamic_frame->error.empty()) return result;
    const auto &s = *dynamic_frame;
    if (row < 0 || row >= s.grid.rows) return result;
    // -1 读同一接受帧的整行南向通量，供断面仪表批量积分。折叠帧不提供历史细面。
    if (column==-1 && s.macro.state && s.fold_state==sim::FoldState::Unfolded) {
        const auto &q=s.macro.fine_discharge();
        const int start=row*s.grid.columns;
        if (start+s.grid.columns>int(q.size())) return result;
        PackedFloat64Array flux;
        flux.resize(s.grid.columns);
        auto *out=flux.ptrw();
        for (int k=0;k<s.grid.columns;++k) out[k]=q[start+k].south;
        result["revision"]=int64_t(s.revision);
        result["south_row_m3s"]=flux;
        return result;
    }
    if (column < 0 || column >= s.grid.columns) return result;
    const int i = row*s.grid.columns+column;
    result["revision"] = int64_t(s.revision);
    result["bed_y"] = s.bed_y[i];
    result["natural_bed_y"] = s.natural_bed_y[i];
    result["bed_version"] = int64_t(s.bed_version);
    result["depth_m"] = s.depth_m[i];
    if (s.macro.state && s.fold_state==sim::FoldState::Unfolded && i<int(s.macro.fine_discharge().size())) {
        const auto &q=s.macro.fine_discharge()[i];
        result["east_m3s"]=q.east;
        result["south_m3s"]=q.south;
    }
    result["vx_m_s"] = s.vx_m_s[i];
    result["vz_m_s"] = s.vz_m_s[i];
    result["land"] = bool(s.land[i]);
    return result;
}

namespace {
// 从同一份字段表导出登记值和解析局部修改。Dictionary 的隐式数值转换不能代替类型检查。
struct InvalidWorkField { std::string reason; };
Dictionary work_fields(const swe::WaterWorkSource &s) {
    Dictionary d;
    d["x"]=s.x; d["z"]=s.z; d["yaw_rad"]=s.yaw_rad;
    d["length_m"]=s.length_m; d["width_m"]=s.width_m;
    d["flow_m3s"]=s.flow_m3s; d["speed_m_s"]=s.speed_m_s;
    d["enabled"]=s.enabled; d["ramp_s"]=s.ramp_s;
    return d;
}

Dictionary work_fields(const swe::TemporaryDam &s) {
    Dictionary d;
    d["x"]=s.x; d["z"]=s.z; d["yaw_rad"]=s.yaw_rad;
    d["length_m"]=s.length_m; d["thickness_m"]=s.thickness_m; d["crest_y_m"]=s.crest_y_m;
    d["gate_width_m"]=s.gate_width_m; d["gate_open"]=s.gate_open;
    d["gate_sill_y_m"]=s.gate_sill_y_m ? Variant(*s.gate_sill_y_m) : Variant();
    return d;
}

void read_work_fields(Dictionary &d, const Dictionary &patch, int64_t id) {
    if (patch.is_empty() || (!id && (!patch.has("x") || !patch.has("z"))))
        throw InvalidWorkField{"missing water work parameters or position"};
    const Array keys=patch.keys();
    for (int i=0;i<keys.size();++i) {
        const Variant key=keys[i], value=patch[key];
        if (key.get_type()!=Variant::STRING && key.get_type()!=Variant::STRING_NAME)
            throw InvalidWorkField{"water work field name must be a string"};
        const String name=key;
        if (name=="id" && id>0 && value.get_type()==Variant::INT && int64_t(value)==id) continue;
        if (!d.has(name)) throw InvalidWorkField{"unknown water work field: "+std::string(name.utf8().get_data())};
        const auto type=value.get_type();
        if (name=="enabled" ? type!=Variant::BOOL :
                !(type==Variant::FLOAT || type==Variant::INT || (type==Variant::NIL && name=="gate_sill_y_m")))
            throw InvalidWorkField{"invalid water work field: "+std::string(name.utf8().get_data())};
        d[name]=value;
    }
}

swe::WaterWorkSource read_source(const Dictionary &patch, int64_t id=0, swe::WaterWorkSource s={}) {
    auto d=work_fields(s);
    read_work_fields(d,patch,id);
    s.x=d["x"]; s.z=d["z"]; s.yaw_rad=d["yaw_rad"];
    s.length_m=d["length_m"]; s.width_m=d["width_m"];
    s.flow_m3s=d["flow_m3s"]; s.speed_m_s=d["speed_m_s"];
    s.ramp_s=d["ramp_s"]; s.enabled=d["enabled"];
    return s;
}

swe::TemporaryDam read_dam(const Dictionary &patch, int64_t id=0, swe::TemporaryDam s={}) {
    if (!id && !patch.has("crest_y_m")) throw InvalidWorkField{"missing crest_y_m"};
    auto d=work_fields(s);
    read_work_fields(d,patch,id);
    s.x=d["x"]; s.z=d["z"]; s.yaw_rad=d["yaw_rad"];
    s.length_m=d["length_m"]; s.thickness_m=d["thickness_m"]; s.crest_y_m=d["crest_y_m"];
    s.gate_width_m=d["gate_width_m"]; s.gate_open=d["gate_open"];
    s.gate_sill_y_m.reset();
    if (d["gate_sill_y_m"].get_type()!=Variant::NIL) s.gate_sill_y_m=double(d["gate_sill_y_m"]);
    return s;
}

template<class Action>
int64_t run_work(const std::shared_ptr<swe::DynamicWaterRuntime> &runtime, String &error, Action action) try {
    if (!runtime) throw InvalidWorkField{"dynamic water is inactive"};
    const auto result=action(*runtime);
    error=result ? String() : String::utf8(runtime->last_work_error().c_str());
    return int64_t(result);
} catch (const InvalidWorkField &e) {
    error=String::utf8(e.reason.c_str());
    return 0;
} catch (...) {
    error=String(U"动态水工命令异常");
    return 0;
}
} // namespace

int64_t GroupWorld::add_dynamic_water_source(const Dictionary &params) {
    return run_work(dynamic_candidate ? nullptr : dynamic_water,dynamic_work_error,[&](auto &r) {
        return r.add_source(read_source(params),dynamic_frame);
    });
}

bool GroupWorld::update_dynamic_water_source(int64_t id,const Dictionary &params) {
    return run_work(dynamic_candidate ? nullptr : dynamic_water,dynamic_work_error,[&](auto &r) {
        const auto w=r.works();
        const auto found=w->sources.find(id);
        if (found==w->sources.end()) throw InvalidWorkField{"unknown source id"};
        return r.update_source(id,read_source(params,id,found->second),dynamic_frame);
    })!=0;
}

bool GroupWorld::remove_dynamic_water_source(int64_t id) {
    return run_work(dynamic_candidate ? nullptr : dynamic_water,dynamic_work_error,[&](auto &r) {return r.remove_source(id,dynamic_frame);})!=0;
}

int64_t GroupWorld::add_dynamic_water_dam(const Dictionary &params) {
    return run_work(dynamic_candidate ? nullptr : dynamic_water,dynamic_work_error,[&](auto &r) {
        return r.add_dam(read_dam(params),dynamic_frame);
    });
}

bool GroupWorld::update_dynamic_water_dam(int64_t id,const Dictionary &params) {
    return run_work(dynamic_candidate ? nullptr : dynamic_water,dynamic_work_error,[&](auto &r) {
        const auto w=r.works();
        const auto found=w->dams.find(id);
        if (found==w->dams.end()) throw InvalidWorkField{"unknown dam id"};
        return r.update_dam(id,read_dam(params,id,found->second),dynamic_frame);
    })!=0;
}

bool GroupWorld::remove_dynamic_water_dam(int64_t id) {
    return run_work(dynamic_candidate ? nullptr : dynamic_water,dynamic_work_error,[&](auto &r) {return r.remove_dam(id,dynamic_frame);})!=0;
}

bool GroupWorld::clear_dynamic_water_works() {
    return run_work(dynamic_candidate ? nullptr : dynamic_water,dynamic_work_error,[&](auto &r) {return r.clear_works(dynamic_frame);})!=0;
}

Dictionary GroupWorld::get_dynamic_water_works() const {
    Dictionary result;
    Array sources,dams;
    const auto works=dynamic_water ? dynamic_water->works() : nullptr;
    if (works) {
        for (const auto &p : works->sources) {
            auto d=work_fields(p.second);
            d["id"]=int64_t(p.first);
            sources.append(d);
        }
        for (const auto &p : works->dams) {
            auto d=work_fields(p.second);
            d["id"]=int64_t(p.first);
            dams.append(d);
        }
    }
    result["sources"]=sources;
    result["dams"]=dams;
    result["revision"]=works ? int64_t(works->revision) : 0;
    result["last_error"]=dynamic_work_error;
    return result;
}

void GroupWorld::stop_watersheds() {
    if (dynamic_candidate) {
        dynamic_candidate->stop();
        dynamic_candidate.reset();
    }
    if (dynamic_water) {
        clear_dynamic_water_view();
        dynamic_water->stop();
        dynamic_water.reset();
        dynamic_frame.reset();
        water_test_reference.reset();
        water_waiting_display.reset();
        dynamic_island=-1;
        dynamic_window=0;
    }
    water_sync_ms = water_sync_peak_ms = 0.0;
    sim::FoldRegistry::global().clear_sideband_timing("water");
    if (watershed_runtime) watershed_runtime->stopping.store(true);
}

void GroupWorld::_exit_tree() {
    // 尚在后台装包时不读其成员，动态线程只在主线程安装完成后才可创建。
    if (!loading && has_dynamic_water()) stop_watersheds();
    if (!loading && (waterfall_draw.view || mist_draw.view)) clear_waterfalls();
}

void GroupWorld::begin_retirement() {
    // GROUP_LOAD 还在构造 runtime 时不能碰它。已在读的任务最后由析构的 drain_lane 兜底。
    if (!loading) stop_watersheds();
    if (pool) {
        for (auto kind : {JobKind::GROUP_LOAD, JobKind::WATERSHED, JobKind::TILE, JobKind::RIVER})
            pool->cancel_kind(kind, lane);
    }
    if (landfall_pool) {
        landfall_pool->cancel_kind(JobKind::TILE, lane);
        landfall_pool->cancel_kind(JobKind::RIVER, lane);
    }
}

bool GroupWorld::ready_to_reap() {
    if ((pool && !pool->lane_idle(lane)) || (landfall_pool && !landfall_pool->lane_idle(lane))) return false;
    if (!watershed_runtime) return true;
    auto &r = *watershed_runtime;
    // 此时 World 已停用、子节点均已摘下。未被主线程接收的水文结果也可能带着整岛几何。
    if (pool && r.pending >= 0) {
        std::vector<JobPool::Done> done;
        pool->collect(JobKind::WATERSHED, done, lane);
        for (auto &item : done) {
            if (auto *frame = static_cast<WaterFrame *>(item.result.get())) {
                r.retired.push_back(std::move(frame->state));
                r.retired.push_back(std::move(frame->geometry));
            }
        }
        r.pending = -1;
    }
    for (auto &item : r.states) r.retired.push_back(std::move(item.second));
    r.states.clear();
    for (const auto &item : terrain.watershed_sources()) r.retired.push_back(item.second);
    terrain.set_watershed({});
    r.release_retired();
    return r.retired.empty() && (!r.releasing.valid() ||
            r.releasing.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
}

int GroupWorld::watershed_weather_year() const {
    return watershed_runtime ? watershed_runtime->displayed_weather_year : -1;
}

double GroupWorld::accepted_watershed_day(int island) const {
    const auto &days=watershed_runtime->accepted;
    const auto it=days.find(island);
    return it==days.end() ? -1. : it->second;
}

void GroupWorld::update_watersheds(bool immediate) {
    if (suppress_legacy_water || external_water_driven) return;
    const auto runtime=watershed_runtime;
    if (!runtime) return;
    const WorldClock *clock=WorldClock::get_singleton();
    const double day=clock ? clock->get_calendar_day() : runtime->initial_day;
    if (!(day>=0 && day<std::numeric_limits<int>::max())) return;
    if (runtime->body_islands.size()==runtime->bounds.size()) {
        try {sync_body_weather_year(day);}
        catch (const std::exception &e) {
            ERR_PRINT(String(U"更新岛群年度天气失败：")+String::utf8(e.what()));
            return;
        }
    }
    const int under=grid.island[grid.nearest_cell(focus.x,focus.z)];
    for (int id:runtime->body_islands) {
        if (dynamic_source(id)) continue;
        const auto snapshot=terrain.get_island_body_at(id);
        if (!snapshot || (id!=under && (immediate || runtime->bounds.at(id).distance(focus.x,focus.z)>river_radius))) continue;
        const double last=snapshot->calendar_day;
        if (day==last || (!immediate && day>last && day-last<runtime->sample_days)) continue;
        try {
            publish_island_body_water(id,runtime->body_snapshot(id,day,river_mesh_rules.chunk_m,snapshot->overrides));
        } catch (const std::exception &e) {
            ERR_PRINT(String(U"更新岛体水情失败：")+String::utf8(e.what()));
        }
    }
    if (runtime->body_islands.size()==runtime->bounds.size()) return;
    runtime->release_retired();
    const auto key=job_key(JobKind::WATERSHED,0);
    bool changed=false;
    const auto readers_idle = [&] {
        return pool->lane_idle(lane) && (!landfall_pool || landfall_pool->lane_idle(lane));
    };
    const auto protect_readers=[&] {
        if (changed) return;
        drain_landfall_geometry();
        pool->cancel_kind(JobKind::TILE,lane); pool->cancel_kind(JobKind::RIVER,lane);
        pool->wait_lane_idle(lane);
        std::vector<JobPool::Done> old;
        pool->collect(JobKind::TILE,old,lane); pool->collect(JobKind::RIVER,old,lane);
        changed=true;
    };
    const auto accept=[&](std::unique_ptr<JobResult> value) {
        runtime->pending=-1;
        auto *frame=static_cast<WaterFrame *>(value.get());
        if (!frame) return;
        if (!frame->error.empty()) {
            runtime->failed.insert(frame->island);
            ERR_PRINT(String(U"读取岛屿流域失败：")+String::utf8(frame->error.c_str()));
            return;
        }
        if (!frame->geometry) return;
        protect_readers();
        if (!frame->weather_days.empty()) {
            weather.set_source_year(std::move(frame->weather_days));
            runtime->displayed_weather_year=frame->year;
            attach_planet_weather();
        }
        const auto previous=terrain.watershed_sources().find(frame->island);
        if (previous!=terrain.watershed_sources().end()) runtime->retired.push_back(previous->second);
        watershed_chunk_index[frame->island]=std::move(frame->chunks);
        terrain.set_island_watershed(frame->island,std::move(frame->geometry));
        runtime->states[frame->island]=std::move(frame->state);
        runtime->accepted[frame->island]=frame->day;
    };
    if (runtime->pending>=0) {
        // 后台结果放在任务池中等读者退场，仍由原同步路径处理必须当场就绪的落点。
        if (!immediate && !readers_idle()) return;
        if (immediate) { auto result=pool->run_now(key); if (result) accept(std::move(result)); }
        std::vector<JobPool::Done> done;
        pool->collect(JobKind::WATERSHED,done,lane);
        for (auto &d:done) accept(std::move(d.result));
        if (runtime->pending>=0) return;
    }
    int target=-1;
    double nearest=INFINITY;
    for (const auto &entry:runtime->bounds) {
        const int id=entry.first;
        if (runtime->body_islands.count(id)) continue;
        const double dist=entry.second.distance(focus.x,focus.z);
        const double last=accepted_watershed_day(id);
        if (last>=0 && dist>1.25*river_radius) {
            // 远离的旧水面只需择机释放。换锚后不能为回收它阻塞仍在读取地形的村庄、散布或地面任务。
            if (!immediate && !changed && !readers_idle()) continue;
            protect_readers();
            const auto previous=terrain.watershed_sources().find(id);
            if (previous!=terrain.watershed_sources().end()) runtime->retired.push_back(previous->second);
            runtime->retired.push_back(std::move(runtime->states[id]));
            watershed_chunk_index.erase(id);
            terrain.set_island_watershed(id,{}); runtime->accepted.erase(id); runtime->states.erase(id);
        }
        if (dist>river_radius || runtime->failed.count(id) || (immediate && id!=under)) continue;
        if (last>=0 && day>=last && runtime->displayed_weather_year==int(day)/int(runtime->weather.reference_temp_c.size()) &&
                (day==last || (!immediate && day-last<runtime->sample_days))) continue;
        if (id==under || (target!=under && dist<nearest)) { target=id; nearest=dist; }
    }
    if (target>=0) {
        const auto state=runtime->states[target];
        const int previous_year=runtime->displayed_weather_year;
        auto work=[runtime,state,target,day,previous_year,this,chunk=river_mesh_rules.chunk_m]() -> std::unique_ptr<JobResult> {
            return runtime->frame(grid,target,day,previous_year,state,chunk);
        };
        if (immediate) accept(work());
        else { runtime->pending=target; pool->submit(key,0.,std::move(work)); }
    }
    if (!changed) return;
    runtime->release_retired();
    tile_ready.clear(); river_ready.clear(); collision_ready.clear();
    for (auto &entry:tiles) { entry.second.needs_surface_refresh=true; entry.second.water_surface_only=false; }
    for (auto &entry:river_nodes) if (entry.second) { remove_child(entry.second); entry.second->queue_free(); }
    river_nodes.clear();
    river_lods.clear();
    body_water_mesh_cache.clear();
    index_water_chunks();
    river_targeted=false; has_target=false;
}
