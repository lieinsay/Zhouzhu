#pragma once

#include "../planet_cache.h"
#include "skyisle/island/territory.hpp"
#include <filesystem>
#include <cmath>

namespace nature {
// 只读本机重新生成的缓存。目录由服务按程序摘要和版本隔离，内容绑定原配置和行星字节。
inline const char* prepare_boundaries(const skyisle::island::PlanetView& view,const GenConfig& cfg,
    uint64_t seed,const std::string& planet,const std::string& folder,const std::string& work) {
    namespace fs=std::filesystem;
    namespace si=skyisle::island;
    const double gap=cfg.island.get("territory.gap_km",3.),reach=cfg.island.get("territory.reach",3.);
    const double extra=cfg.island.get("territory.reach_km",40.);
    const auto key=pyfmt::sha1_hex("territory/1/"+std::to_string(seed)+"/"+cfg.sha1+"/"+pyfmt::sha1_hex(planet));
    // 先消解从深层工作目录返回的 ..，避免 Windows 在规范化前就遇到长路径限制。
    const auto dir=fs::absolute(fs::u8path(folder)).lexically_normal();
    const auto cacheFile=dir/(key+".stage");
    const size_t n=view.isl_lat.size();
    auto codec=[&](planet_cache::Archive& ar,si::CapacityModel& model,bool load) {
        ar.arrays(n,model.pressure_km,model.usable_area_km2,model.radius_bound_km);
        ar.numbers(model.sweeps,model.certificates,model.added_pairs,model.worst_relative,model.max_pressure_km);
        if(load)model.boundaries.resize(n);
        for(size_t i=0;i<n;++i) {
            auto& edges=model.boundaries.at(i);
            auto count=uint32_t(edges.size());
            ar.numbers(count);
            if(!count || count>n+view.exclusion_caps.size())throw std::runtime_error("缓存群界数量错误");
            if(load)edges.resize(count);
            for(auto& edge:edges) {
                ar.numbers(edge.node,edge.dist_km,edge.ux,edge.uy,edge.limit_km);
                if(edge.node==int64_t(i)||edge.node>=int64_t(n)||edge.node< -16||
                   !std::isfinite(edge.limit_km)||!std::isfinite(edge.dist_km)||!(edge.dist_km>0.)||
                   !(std::abs(std::hypot(edge.ux,edge.uy)-1.)<1e-8))
                    throw std::runtime_error("缓存群界几何错误");
            }
        }
    };
    si::CapacityModel cached;
    std::error_code ec;
    if(fs::file_size(cacheFile,ec)<64*1024*1024 && !ec) {
        const auto state=planet_cache::Cache(dir.u8string()).restore(key,[&](std::string& bytes){
            planet_cache::Archive ar(bytes,true);codec(ar,cached,true);ar.finish();
        });
        if(std::string(state)=="hit") {
            si::capacity_model(view,gap,reach,extra,&cached);
            return "bounds_hit";
        }
    }
    const auto& solved=si::capacity_model(view,gap,reach,extra);
    // 写入本次唯一的暂存目录后再发布，两个进程同时算完也不会共用临时文件。
    try {
        std::string bytes;
        planet_cache::Archive ar(bytes,false);
        auto snapshot=solved;
        codec(ar,snapshot,false);
        planet_cache::Cache(work).save(key,bytes);
        fs::rename(fs::u8path(work)/(key+".stage"),cacheFile,ec);
        if(ec) {
            std::fprintf(stderr,"群界缓存发布失败，系统错误码 %d\n",ec.value());
            return "bounds_uncached";
        }
    } catch(const std::runtime_error&) { return "bounds_uncached"; }
    return "bounds_saved";
}
} // namespace nature
