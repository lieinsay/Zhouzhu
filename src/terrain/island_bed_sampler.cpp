#include "island_bed_sampler.h"

#include "island_body_view.h"
#include "skyisle/island/island_body_survey.hpp"
#include "macro_geology.h"
#include <stdexcept>

namespace swe {
namespace isl = skyisle::island;

namespace {
// 2 m 足迹内的颗粒和形状阻力。只计未展开的迎水面积，几何坡降仍由 SWE 求解。
// 用等效输水系数表示深潭滞流，储水始终是整根水柱，漫滩也不设任何侧墙。
void channel_resistance(const isl::ContinuousSurfaceSample &sf,const isl::ContinuousReach &r,
                        const isl::RiverAxisPoint &a,DynamicBedSample &bed) {
    const double material=bed.manning_n;
    const auto &l=r.stations[a.next-1],&h=r.stations[a.next];
    const auto mix=[&](double x,double y){return x+a.fraction*(y-x);};
    const double d=mix(l.d_bf_m,h.d_bf_m),deep=mix(l.d_max_m,h.d_max_m);
    const double width=mix(l.w_bf_m,h.w_bf_m);
    if (!(d>0 && width>0 && deep>0)) return;
    const double d50=mix(l.d50_mm,h.d50_mm)*.001;
    const double grain=d50>0 ? std::pow(d50,1./6.)/21.1 : material;
    const double cover=sf.alluvium_m+sf.soil_m;
    const double loose=cover>0 ? cover/(cover+std::max(0.,d50)) : 0.;
    const bool hard=sf.bedrock_lith==isl::LI_GABBRO || sf.bedrock_lith==isl::LI_LIME;
    const double rock=hard?.040:material;
    const double skin2=loose*grain*grain+(1.-loose)*rock*rock;
    // 湖槛下平岸线可以近水平而深泓已陡降，阻力尺度用实槽纵坡补足。
    const double fall=(l.z_thalweg-h.z_thalweg)/std::max(1.,h.s_m-l.s_m);
    const double slope=std::max(mix(l.slope,h.slope),fall);
    const double bend=std::abs(mix(l.curvature,h.curvature))*width;
    // τ_form/ρ = 0.5 C_D a_f |u|²。块石投影随比降、弯曲与相对粒径增加。
    const double frontal=slope*(1.+d50/d)+.04*bend;
    const double form2=.5*frontal*std::cbrt(d)/9.81;
    // 抛物线超深区的均值是峰高的 2/3。χ 同时作用于 A 和 R，K 随 χ^(5/3) 变化。
    const double pocket=2./3.*std::max(0.,deep-d);
    const double mobile=d/(d+pocket);
    const double factor=std::pow(mobile,-10./3.);
    const double weight=std::clamp(sf.chan_valley_w,0.,1.);
    const double base=skin2+form2;
    bed.manning_n=std::sqrt(weight*base+(1.-weight)*material*material);
    // Ferguson 变幂阻力的浅水项。包内只有 D50，按已知粒径计算，不猜 D84。
    // 超深区只折算基础输水能力，低于满岸平均深度后不再加重这项损失。
    bed.drag={weight*d50*d50/(2.5*2.5*9.81),weight*(factor-1.)*base,d};
}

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
    if (!b.holds_water() || b.edited || cell_m!=2. || sf.reach_id<0 ||
            (edits_ && edits_->at(x,z))) return b;
    const auto &reach=body_->reaches.at(sf.reach_id);
    const auto a=isl::sample_river_axis(reach,sf.reach_s_m);
    channel_resistance(sf,reach,a,b);
    const double width=reach.stations[a.next-1].w_bf_m*(1.-a.fraction)+reach.stations[a.next].w_bf_m*a.fraction;
    // 河轴斜穿格角时，两相邻格心可能同时落在历日湿区外。满岸内的干肩仍有链距，
    // 保留其天然切向，不把历日水面标签当作 1D 槽段的连通判据。
    const bool marked=sf.zone==1 || sf.zone==2;
    // 取正方形在河轴法向上的实际投影半宽。湿槽斜过格角时格心可在满岸线外。
    const double half=.5*cell_m*(std::abs(a.nx)+std::abs(a.nz));
    if (!marked && std::abs(sf.reach_n_m)>.5*width+half) return b;
    b.river_tx=int16_t(std::round(a.nz*32767.));
    b.river_tz=int16_t(std::round(-a.nx*32767.));
    if (width<=0. || width>8.) return b;
    if (opening_ && std::abs(sf.reach_n_m)<=.5*width+half) {
        cut_section(x,z,b);
        if (b.channel) return b;
    }
    if (std::abs(sf.reach_n_m)>half) return b;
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
