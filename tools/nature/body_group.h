#pragma once

#include "generation/gen_core.h"
#include "generation/island_hydro.h"
#include "generation/py_format.h"
#include "generation/watershed_archive.h"
#include "island_data/island_package.h"
#include "skyisle/island/body_group.hpp"
#include "skyisle/planet/view.hpp"
#include "territory_cache.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <stdexcept>

namespace nature {
using skyisle::Json;
namespace isl = skyisle::island;
namespace fs = std::filesystem;
constexpr int day = 85;
constexpr double seconds = 27000.;
inline Json object(std::initializer_list<std::pair<std::string,Json>> fields) {
    Json j=Json::obj();
    for (const auto &field:fields) j.set(field.first,field.second);
    return j;
}

inline double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

inline void event(const char *stage, int done = 0, int total = 0) {
    std::printf("nature %s %d %d\n",stage,done,total);
    std::fflush(stdout);
}

inline std::string read(const std::string &file) {
    std::string bytes;
    if (!gen_core::read_file(file,bytes)) throw std::runtime_error("无法读取 " + file);
    return bytes;
}

inline void write(const std::string &file, const std::string &bytes) {
    std::string error;
    if (!gen_core::write_file(file,bytes,error)) throw std::runtime_error(error);
}

inline void fresh(const std::string &out) {
    if (out.empty() || !fs::create_directories(fs::u8path(out)))
        throw std::runtime_error("只接受全新输出目录");
}

inline zhouzhu::island_data::IslandPackage load(const GenConfig &cfg,uint64_t seed,int node,int id,const std::string &dir) {
    const auto stem = dir+"/island-"+std::to_string(id);
    return zhouzhu::island_data::read_island_package({{seed,node,id,cfg.island_sha1,day,seconds},cfg.sha1},
        cfg.text,read(stem+".zib"),read(dir+"/weather.bin"),read(stem+".hydro"));
}

// 同一布局只形成一次。原生高程和连续体投影的差异只供量测，不把前者发布为远景。
inline Json compare_native(const isl::Group &g,const isl::IslandBody3D &b) {
    const double start = now();
    size_t same = 0, only_grid = 0, only_body = 0;
    double sum = 0, worst = 0;
    for (int row=0;row<b.rows;row++) for (int col=0;col<b.cols;col++) {
        const double x = b.x0_m+col*b.spacing_m, z = b.z0_m+row*b.spacing_m;
        const int i=int(std::floor((z+g.y0*1000.)/b.spacing_m)), j=int(std::floor((x-g.x0*1000.)/b.spacing_m));
        if (i<0 || i>=g.H || j<0 || j>=g.W) throw std::runtime_error("母网与岛体坐标不一致");
        const bool grid = g.island_id(i,j)==b.island_id;
        const auto s=b.sample_surface(x,z);
        if (grid && s.land) {
            const double diff=std::abs(s.ground_y-g.height(i,j));
            sum+=diff;
            worst=std::max(worst,diff);
            ++same;
        } else if (grid) ++only_grid;
        else if (s.land) ++only_body;
    }
    Json j=object({{"id",b.island_id},{"shared",same},{"nativeOnly",only_grid},{"finalOnly",only_body},
        {"maxHeightDelta",worst},{"seconds",now()-start}});
    if (same) j.set("meanHeightDelta",sum/same);
    return j;
}

inline void footprint(const isl::Group&,const std::string&);
inline void group(const GenConfig &cfg,uint64_t seed,int node,const std::string &planet,const std::string &out,
                  const std::string& cache={}) {
    if (!skyisle::planet::natural_v2(cfg.planet) || cfg.island.num.empty() || seed>UINT32_MAX)
        throw std::invalid_argument("需指定 v2 行星、原始种子及岛体参数");
    event("verify");
    const auto ps=gen_core::planet_state(cfg,seed);
    const auto published=read(planet);
    if (published!=gen_export::planet_bin(ps->world,seed,"seed"+std::to_string(seed)+" natural-v2",&cfg.planet))
        throw std::invalid_argument("按配置复算与选定版本的行星包不一致，未展开岛群");
    auto input=skyisle::planet::node_inputs(ps->world.islands,ps->world.climate,node,seed,cfg.planet);
    input.pop=0;
    fresh(out);
    if(!cache.empty() && cfg.island.get("territory.enabled",1.)!=0)
        event(prepare_boundaries(ps->view,cfg,seed,published,cache,out));
    const auto dir=out+"/watershed";
    Json islands=Json::arr();
    Json audit=object({{"seed",seed},{"node",node},{"lat",input.lat},{"lon",input.lon},
        {"allCenters",ps->view.isl_lat.size()},{"exclusions",ps->view.exclusion_caps.size()},
        {"configHash",cfg.sha1},{"islandHash",cfg.island_sha1}});
    write(dir+"/config.tsv",cfg.text);
    std::string meteo;
    int done=0;
    const double start=now();
    event("forming");
    const auto g=isl::generate_body_group(input,ps->view,cfg.island,cfg.threads(),
        [&](const isl::IslandBody3D &body,const isl::LocalWaterForcing &weather,const isl::Group &source) {
            if (!done) {
                if (source.territory.has_violation && source.territory.violation>1.e-7)
                    throw std::runtime_error("原生岸线超出允许范围，拒绝发布");
                meteo=gen_export::watershed_weather_bin(weather,node,cfg);
                write(dir+"/weather.bin",meteo);
            }
            event("body",done,int(source.islands.size()));
            const auto stem=dir+"/island-"+std::to_string(body.island_id);
            const auto packed=body.serialize_zib1(true);
            const std::string zib(reinterpret_cast<const char*>(packed.data()),packed.size());
            const isl::HydroIdentity id{seed,node,body.island_id,cfg.island_sha1,day,seconds};
            const auto delivered=gen_export::read_hydro_source(id,zib,meteo);
            const auto hydro=isl::HydroInput::build(delivered).encode();
            islands.push(compare_native(source,delivered.body));
            write(stem+".zib",zib);
            write(stem+".hydro",std::string(reinterpret_cast<const char*>(hydro.data()),hydro.size()));
            ++done;
        },[&](const isl::Group& native) {
            if(native.territory.has_violation && native.territory.violation>1.e-7)
                throw std::runtime_error("原生岸线越界，未发布预览");
            footprint(native,out+"/coast.nxz");
            event("coast",int(native.islands.size()),int(native.islands.size()));
        });
    if (!done || done!=int(g.islands.size())) throw std::runtime_error("缺失岛体");
    // 独立实验还要读同一群的日历，不能拿别的岛群的 weather.tsv 配包。
    gen_export::GroupMeta meta;
    meta.tilt_deg=ps->world.planet.axial_tilt_deg;
    meta.lapse_c_per_km=cfg.planet.get("s04.climate.lapse_c_per_km");
    meta.snow_temp_c=cfg.island.get("weather.snow_temp_c");
    meta.fog_surface_max_m=cfg.island.get("weather.fog_surface_max_m");
    write(out+"/weather.tsv",gen_export::group_weather_tsv(g,meta));
    audit.set("islands",std::move(islands));
    audit.set("layout",std::to_string(g.layout_fingerprint));
    audit.set("neighbors",g.territory.neighbours);
    audit.set("layoutSeconds",g.sec_layout);
    audit.set("nativeSeconds",g.sec_total);
    audit.set("totalSeconds",now()-start);
    write(out+"/analysis.json",pyfmt::json_dumps(audit,1));
    event("formed",done,done);
}
} // namespace nature
