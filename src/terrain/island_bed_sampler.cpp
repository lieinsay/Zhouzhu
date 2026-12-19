#include "island_bed_sampler.h"

#include "island_body_view.h"
#include "skyisle/island/island_body_survey.hpp"
#include "macro_geology.h"
#include <stdexcept>

namespace swe {
namespace isl = skyisle::island;

namespace {
uint64_t bed_version(uint64_t archive, const MacroTerrainEdits *edits) {
    if (!edits || edits->empty()) return archive;
    const uint64_t delta = edits->revision() * 0x9e3779b97f4a7c15ULL + edits->fingerprint();
    return archive ^ (delta ? delta : 1);
}
} // namespace

IslandBedSampler::IslandBedSampler(std::string_view bytes, int node, int island,
                                   std::shared_ptr<const MacroTerrainEdits> edits) : edits_(std::move(edits)) {
    std::string error;
    if (!parse_island_body_zib1(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size(),
                                node, island, body_, error))
        throw std::invalid_argument(error);
    version_ = bed_version(archive_version(bytes), edits_.get());
}

IslandBedSampler::IslandBedSampler(std::shared_ptr<const isl::IslandBody3D> body, uint64_t version,
                                   std::shared_ptr<const MacroTerrainEdits> edits)
        : body_(std::move(body)), edits_(std::move(edits)), version_(bed_version(version, edits_.get())) {
    if (!body_) throw std::invalid_argument("SWE: missing island body");
}

uint64_t IslandBedSampler::archive_version(std::string_view bytes) {
    // 用整份档案标记快照版本，不用文件时间或对象地址。格式与 CRC 校验由原读包器负责。
    uint64_t version = 14695981039346656037ULL;
    for (unsigned char c : bytes) version = (version ^ c) * 1099511628211ULL;
    return version;
}

static DynamicBedSample column_bed(const ResolvedColumn &col) {
    DynamicBedSample result;
    result.valid_land = col.valid_land;
    result.through_void = col.through_void;
    result.edited=col.edited;
    result.bed_y = col.top_y;
    result.surface_mat = col.surface_mat;
    result.manning_n = col.manning_n;
    result.infiltration_m_s = col.ksat_m_day / 86400.0; // 材料属性，不重复扣产流
    return result;
}

DynamicBedSample IslandBedSampler::sample(double x, double z) const {
    return column_bed(MacroGeology::resolve(*body_,edits_.get(),x,z));
}

DynamicBedSample IslandBedSampler::sample_cell(double x,double z,double cell_m) const {
    const auto sf=body_->sample_surface(x,z);
    auto b=column_bed(MacroGeology::resolve(*body_,edits_.get(),x,z,sf));
    if (!b.holds_water() || b.edited || cell_m!=2. || sf.reach_id<0 || (sf.zone!=1 && sf.zone!=2) ||
            (edits_ && edits_->at(x,z))) return b;
    const auto &reach=body_->reaches.at(sf.reach_id);
    const auto a=isl::sample_river_axis(reach,sf.reach_s_m);
    b.river_tx=int16_t(std::round(a.nz*32767.));
    b.river_tz=int16_t(std::round(-a.nx*32767.));
    const double width=reach.stations[a.next-1].w_bf_m*(1.-a.fraction)+reach.stations[a.next].w_bf_m*a.fraction;
    if (width<=0. || width>8.) return b;
    // 将实测轴线的局部切线裁到格子。只在确实相交通道内沿弦三点积分，不能从相邻格借床。
    double lo=-cell_m,hi=cell_m;
    const auto clip=[&](double d,double slope) {
        if (std::abs(slope)<1.e-10) return std::abs(d)<cell_m*.5;
        const double u=(-.5*cell_m-d)/slope,v=(.5*cell_m-d)/slope;
        lo=std::max(lo,std::min(u,v)); hi=std::min(hi,std::max(u,v));
        return hi>lo;
    };
    if (!clip(a.x-x,a.nz) || !clip(a.z-z,-a.nx)) return b;
    double y=0.;
    for (double t:{.25,.5,.75}) {
        const double s=lo+(hi-lo)*t;
        const auto p=body_->sample_hydraulic_surface(a.x+s*a.nz,a.z-s*a.nx);
        if (!p.land || p.reach_id!=sf.reach_id) return b;
        y+=p.ground_y;
    }
    const double fraction=std::min(1.,(hi-lo)/cell_m)*std::min(1.,width/cell_m);
    if (y/3.<b.bed_y) {
        b.bed_y+=fraction*(y/3.-b.bed_y);
        b.subcell=true;
    }
    return b;
}

} // namespace swe
