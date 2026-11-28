#include "world.h"

#include "environment/world_clock.h"
#include "generation/gen_core.h"
#include "generation/watershed_archive.h"
#include "skyisle/island/generate.hpp"
#include "terrain/watershed_view.h"
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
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
    std::string error;
};
}

struct GroupWatershedRuntime {
    String dir;
    int node=-1;
    uint64_t seed=0;
    double rim=0, initial_day=0, sample_days=0;
    GenConfig config;
    isl::LocalWaterForcing weather;
    uint32_t weather_checksum=0;
    std::map<int,IslandBounds> bounds;
    std::map<int,std::shared_ptr<IslandWater>> states;
    std::map<int,double> accepted;
    std::set<int> failed;
    int pending=-1;
    int displayed_weather_year=0;
    std::atomic<bool> stopping{false};

    // 同一群一次只推进一个岛，工作线程独占该岛可变的库存。主线程只读已发布的几何和时刻。
    std::unique_ptr<WaterFrame> frame(const WorldGrid &grid, int island, double day, int previous_year, std::shared_ptr<IslandWater> state) {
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
                auto actual=gen_core::group_weather_year(config,seed,node,rim,year);
                const size_t first=size_t(year)*actual.day.size();
                for (size_t d=0;d<actual.day.size();++d) {
                    if (actual.precip_mm[d]!=weather.rain_mm.at(first+d) || actual.temp_c[d]!=weather.temp_c.at(first+d))
                        throw std::invalid_argument("显示天气与水文输入不符");
                    result->weather_days.push_back({WeatherKind(actual.type[d]),skyisle::pyround(actual.precip_mm[d],1),skyisle::pyround(actual.temp_c[d],1),
                            skyisle::pyround(actual.wind_from_deg[d],0),skyisle::pyround(actual.wind_ms[d],1),bool(actual.sailable[d]),actual.storm_event[d]});
                }
                result->year=year;
            }
            isl::seek_watershed(state->replay,state->config,weather,options,[this](int,double,double) {
                if (stopping.load()) throw std::runtime_error("已结束该岛群的水文回放");
            });
            const auto &volume=state->replay.water.moment_volume;
            if (!state->basins && std::any_of(volume.begin(),volume.end(),[](double v){ return v>0; })) {
                state->basins=isl::survey_local_basins(state->replay.terrain);
                state->drainage=std::make_shared<const std::vector<isl::DrainagePoint>>(
                    isl::survey_local_channels(state->replay.terrain,state->config));
            }
            result->geometry=watershed_replay_view(grid,state->replay,state->alluvium,state->config.get("surface.h_star_m"),
                    state->basins ? &*state->basins : nullptr,state->drainage);
            result->day=day;
            result->state=std::move(state);
        } catch(const std::exception &e) { result->error=e.what(); }
        return result;
    }
};

bool GroupWorld::load_watershed_manifest(std::string &error) try {
    const Dictionary hydro=info.get("hydro",Dictionary());
    if (!hydro.has("watershed_source_version")) return true;
    if (int(hydro["watershed_source_version"])!=1) throw std::invalid_argument("未知的整群流域数据版本");
    auto runtime=std::make_shared<GroupWatershedRuntime>();
    runtime->dir=data_dir.path_join("watershed");
    const CharString text=FileAccess::get_file_as_string(runtime->dir.path_join("config.tsv")).utf8();
    if (!parse_gen_config(std::string(text.get_data(),size_t(text.length())),runtime->config,error)) return false;
    const auto bytes=FileAccess::get_file_as_bytes(runtime->dir.path_join("weather.bin"));
    runtime->node=node_id;
    runtime->seed=uint64_t(int64_t(Dictionary(info["source"])["seed"]));
    runtime->initial_day=hydro.get("watershed_calendar_day",-1.);
    runtime->rim=hydro.get("watershed_weather_rim_m",NAN);
    runtime->weather_checksum=gen_export::watershed_checksum(bytes.ptr(),size_t(bytes.size()));
    runtime->weather=gen_export::read_watershed_weather(bytes.ptr(),size_t(bytes.size()),node_id,runtime->config);
    runtime->sample_days=runtime->config.island.get("local.max_water_step_s")/runtime->weather.day_seconds;
    if (!(runtime->initial_day>=0 && runtime->initial_day<double(runtime->weather.rain_mm.size()) && runtime->sample_days>0 && std::isfinite(runtime->rim)))
        throw std::invalid_argument("整群流域缺少有效的天气和检查点时刻");
    const Array ids=hydro.get("watershed_source_islands",Array());
    const Array islands=info.get("islands",Array());
    for (int i=0;i<ids.size();++i) {
        const double v=ids[i];
        if (!(v>=0 && v<islands.size() && v==std::floor(v)) || !runtime->bounds.emplace(int(v),IslandBounds{}).second)
            throw std::invalid_argument("整群流域含无效或重复的岛号");
    }
    if (runtime->bounds.empty()) throw std::invalid_argument("整群流域缺少有源地貌的岛");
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
    for (const auto &entry:runtime->bounds) if (entry.second.west>entry.second.east) throw std::invalid_argument("流域索引指向无陆地的岛");
    // 少数过窄的陆地没有源三角网，只为那些岛保留各自的原生河网。
    std::vector<int> remap(grid.source_stems.size(),-1);
    std::vector<WorldGrid::SourceStem> other;
    for (size_t i=0;i<grid.source_stems.size();++i) {
        auto &stem=grid.source_stems[i];
        if (!runtime->bounds.count(stem.island)) { remap[i]=int(other.size()); other.push_back(std::move(stem)); }
    }
    for (auto &stem:other) if (stem.down>=0) {
        stem.down=remap.at(stem.down);
        if (stem.down<0) throw std::invalid_argument("源河段的下游跨越不同岛屿");
    }
    grid.source_stems=std::move(other);
    lakes.lakes.erase(std::remove_if(lakes.lakes.begin(),lakes.lakes.end(),[&](const auto &lake){return runtime->bounds.count(lake.island);}),lakes.lakes.end());
    watershed_runtime=std::move(runtime);
    return true;
} catch(const std::exception &e) { error=e.what(); return false; }

void GroupWorld::stop_watersheds() {
    if (watershed_runtime) watershed_runtime->stopping.store(true);
}

double GroupWorld::accepted_watershed_day(int island) const {
    const auto &days=watershed_runtime->accepted;
    const auto it=days.find(island);
    return it==days.end() ? -1. : it->second;
}

void GroupWorld::update_watersheds(bool immediate) {
    const auto runtime=watershed_runtime;
    if (!runtime) return;
    const auto key=job_key(JobKind::WATERSHED,0);
    bool changed=false;
    const auto protect_readers=[&] {
        if (changed) return;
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
        terrain.set_island_watershed(frame->island,std::move(frame->geometry));
        runtime->states[frame->island]=std::move(frame->state);
        runtime->accepted[frame->island]=frame->day;
    };
    if (runtime->pending>=0) {
        if (immediate) { auto result=pool->run_now(key); if (result) accept(std::move(result)); }
        std::vector<JobPool::Done> done;
        pool->collect(JobKind::WATERSHED,done,lane);
        for (auto &d:done) accept(std::move(d.result));
        if (runtime->pending>=0) return;
    }
    const WorldClock *clock=WorldClock::get_singleton();
    const double day=clock ? clock->get_calendar_day() : runtime->initial_day;
    if (!(day>=0 && day<std::numeric_limits<int>::max())) return;
    const int under=grid.island[grid.nearest_cell(focus.x,focus.z)];
    int target=-1;
    double nearest=INFINITY;
    for (const auto &entry:runtime->bounds) {
        const int id=entry.first;
        const double dist=entry.second.distance(focus.x,focus.z);
        const double last=accepted_watershed_day(id);
        if (last>=0 && dist>1.25*river_radius) {
            protect_readers();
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
        auto work=[runtime,state,target,day,previous_year,this]() -> std::unique_ptr<JobResult> { return runtime->frame(grid,target,day,previous_year,state); };
        if (immediate) accept(work());
        else { runtime->pending=target; pool->submit(key,0.,std::move(work)); }
    }
    if (!changed) return;
    tile_ready.clear(); river_ready.clear(); collision_ready.clear();
    for (auto &entry:tiles) entry.second.needs_surface_refresh=true;
    for (auto &entry:river_nodes) if (entry.second) { remove_child(entry.second); entry.second->queue_free(); }
    river_nodes.clear();
    index_water_chunks();
    river_targeted=false; has_target=false;
}
