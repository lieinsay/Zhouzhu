#include "water_works.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace swe {
namespace {
void require_work(bool ok, const char *reason) {
    if (!ok) throw std::invalid_argument(reason);
}

struct Point { double x,z; };

// 在格心局部坐标系内将格方形依次裁到矩形的四个半平面，避免大世界坐标造成面积消减。
double overlap(double along, double across, double u, double v, double length, double width, double cell) {
    const double a=cell*0.5;
    const double r=a*(std::abs(u)+std::abs(v));
    if (std::abs(along)>=length+r || std::abs(across)>=width+r) return 0;
    if (std::abs(along)+r<=length && std::abs(across)+r<=width) return cell*cell;
    std::array<Point,12> p{{{-a,-a},{a,-a},{a,a},{-a,a}}}, q{};
    int count=4;
    const auto clip=[&](double nx,double nz,double limit) {
        int n=0;
        for (int i=0;i<count;++i) {
            const auto l=p[i], h=p[(i+1)%count];
            const double dl=nx*l.x+nz*l.z-limit, dh=nx*h.x+nz*h.z-limit;
            if (dl<=0) q[n++]=l;
            if ((dl<0 && dh>0) || (dl>0 && dh<0)) {
                const double t=dl/(dl-dh);
                q[n++]={l.x+t*(h.x-l.x),l.z+t*(h.z-l.z)};
            }
        }
        count=n;
        p.swap(q);
    };
    clip(u,v,length-along);
    clip(-u,-v,length+along);
    clip(-v,u,width-across);
    clip(v,-u,width+across);
    double twice=0;
    for (int i=0;i<count;++i) {
        const auto l=p[i], h=p[(i+1)%count];
        twice+=l.x*h.z-l.z*h.x;
    }
    return 0.5*std::abs(twice);
}

bool inside(double d, double span) {
    return d>=-0.5*span && d<0.5*span;
}

// 消除直角三角函数的舍入尾数，避免恰在半开边界上的格心因沿坝距离而换侧。
double axis(double component) {
    return std::abs(component)<1.e-14 ? 0. : component;
}

double coverage(const Grid &g, const std::vector<uint8_t> &land, double x, double z, double yaw,
                double length, double width, bool dam, Source *out=nullptr) {
    require_work(std::isfinite(x) && std::isfinite(z) && std::isfinite(yaw),"non-finite work position or yaw");
    require_work(length>0 && width>0 && std::isfinite(length+width) && std::isfinite(length*width),
                 "invalid work dimensions");
    require_work(land.size()==size_t(g.columns)*g.rows && g.cell_m>0,"missing work grid");
    const double u=axis(std::cos(yaw)), v=axis(std::sin(yaw));
    const double rx=0.5*(std::abs(u)*length+std::abs(v)*width);
    const double rz=0.5*(std::abs(v)*length+std::abs(u)*width);
    const auto col=[&](double d) {return std::clamp((x-g.west_m+d)/g.cell_m,0.,double(g.columns));};
    const auto row=[&](double d) {return std::clamp((z-g.north_m+d)/g.cell_m,0.,double(g.rows));};
    double area=0;
    for (int j=int(row(-rz));j<row(rz);++j) for (int i=int(col(-rx));i<col(rx);++i) {
        if (!land[j*g.columns+i]) continue;
        const double dx=g.west_m+(i+0.5)*g.cell_m-x, dz=g.north_m+(j+0.5)*g.cell_m-z;
        const double along=u*dx+v*dz, across=u*dz-v*dx;
        if (dam) {
            if (inside(along,length) && inside(across,width)) {
                if (!out) return g.cell_m*g.cell_m;
                area+=g.cell_m*g.cell_m;
                out->cells.push_back({i,j,g.cell_m*g.cell_m});
            }
            continue;
        }
        const double weight=overlap(along,across,u,v,length*0.5,width*0.5,g.cell_m);
        if (weight<=0) continue;
        area+=weight;
        if (out) out->cells.push_back({i,j,weight});
    }
    return area;
}
WorkFootprint footprint(const DynamicBedSampler &bed,double x,double z,double yaw,double length,double width,bool dam) {
    require_work(std::isfinite(x) && std::isfinite(z) && std::isfinite(yaw) &&
                 length>0 && width>0 && length<=1024 && width<=1024,"invalid water work footprint");
    const double r=0.5*std::hypot(length,width);
    const double west=2*std::floor((x-r)/2),north=2*std::floor((z-r)/2);
    const int n=int(std::ceil(r))+2;
    Grid grid{n,n,2,west,north};
    Source parts;
    coverage(grid,std::vector<uint8_t>(n*n,1),x,z,yaw,length,width,dam,&parts);
    WorkFootprint result;
    for (auto &c : parts.cells) {
        const double px=west+c.column*2+1,pz=north+c.row*2+1;
        if (!bed.sample_cell(px,pz,2).holds_water()) continue;
        result.sites.push_back({px,pz,c.weight});
        result.area+=c.weight;
    }
    require_work(result.area>0.0,"no land under water work");
    return result;
}
} // namespace

WorkFootprint work_footprint(const DynamicBedSampler &bed,const WaterWorkSource &s) {
    return footprint(bed,s.x,s.z,s.yaw_rad,s.length_m,s.width_m,false);
}

WorkFootprint work_footprint(const DynamicBedSampler &bed,const TemporaryDam &d) {
    return footprint(bed,d.x,d.z,d.yaw_rad,d.length_m,d.thickness_m,true);
}

double WaterWorkSource::flow_at(double t) const {
    const double goal=enabled ? flow_m3s : 0;
    if (t<start_s) return start_flow_m3s;
    if (ramp_s==0 || t>=start_s+ramp_s) return goal;
    if (t<=start_s) return start_flow_m3s;
    const double f=(t-start_s)/ramp_s;
    return (1-f)*start_flow_m3s+f*goal;
}

double WaterWorkSource::volume(double t, double dt) const {
    const double before=std::clamp(start_s-t,0.,dt);
    if (before>0.) return before*start_flow_m3s+(dt>before?volume(start_s,dt-before):0.);
    const double ramp=std::clamp(start_s+ramp_s-t,0.,dt);
    return 0.5*(flow_at(t)+flow_at(t+ramp))*ramp+(dt-ramp)*(enabled ? flow_m3s : 0.);
}

void WaterWorkSource::prepare(const Grid &g, const std::vector<uint8_t> &land, double t,
                              const WaterWorkSource *old) {
    require_work(length_m<=1024 && width_m<=1024,"invalid work dimensions");
    require_work(std::isfinite(flow_m3s) && flow_m3s!=0 && flow_m3s<=5000,"invalid flow_m3s");
    require_work(speed_m_s>=0 && std::isfinite(speed_m_s) && std::isfinite(speed_m_s*flow_m3s),
                 "invalid speed_m_s");
    require_work(ramp_s>=0 && std::isfinite(t+ramp_s),"invalid ramp_s");
    const bool same=old && x==old->x && z==old->z && yaw_rad==old->yaw_rad &&
                    width_m==old->width_m && length_m==old->length_m;
    area_m2=same ? old->area_m2 : coverage(g,land,x,z,yaw_rad,length_m,width_m,false);
    require_work(area_m2>0,"source has no effective land coverage");
    start_s=t;
    start_flow_m3s=old ? old->flow_at(t) : 0;
    if (old && old->flow_m3s==flow_m3s && old->enabled==enabled && old->ramp_s==ramp_s) {
        start_s=old->start_s;
        start_flow_m3s=old->start_flow_m3s;
    }
    // 人工注水的分辨率限制：一个最大发布批次内，供水自身增加的水深至多一个格宽。
    // 抽水独立按每格可用库存封顶。关闭或改档期间还须校验斜坡起点。
    const double peak=std::max(flow_m3s,ramp_s>0 ? start_flow_m3s : 0.);
    require_work(peak*WaterWorkForcing::max_batch_s<=area_m2*g.cell_m,"source discharge too large for covered area");
}

void TemporaryDam::validate(const Grid &g, const std::vector<uint8_t> &land, const TemporaryDam *old) const {
    require_work(length_m<=1024 && thickness_m<=1024,"invalid work dimensions");
    require_work(thickness_m>=2 && std::isfinite(crest_y_m),"invalid dam thickness or crest");
    require_work(gate_open>=0 && gate_open<=1 && gate_width_m>=0 && gate_width_m<=length_m,
                 "invalid gate opening or width");
    require_work(!gate_sill_y_m || (std::isfinite(*gate_sill_y_m) && *gate_sill_y_m<=crest_y_m),
                 "invalid gate sill");
    if (old && x==old->x && z==old->z && yaw_rad==old->yaw_rad && thickness_m==old->thickness_m &&
        length_m==old->length_m) return;
    require_work(coverage(g,land,x,z,yaw_rad,length_m,thickness_m,true)>0,"dam covers no land cell center");
}

double TemporaryDam::gate_height(double bed) const {
    const double sill=std::max(bed,gate_sill_y_m.value_or(bed));
    return std::max(bed,(1-gate_open)*crest_y_m+gate_open*sill);
}

DamBedSampler::DamBedSampler(const DynamicBedSampler &natural, const WaterWorks &works)
    : natural_(natural), version_(works.bed_version) {
    for (const auto &item : works.dams) {
        const auto &d=item.second;
        segments_.push_back({d,axis(std::cos(d.yaw_rad)),axis(std::sin(d.yaw_rad))});
    }
}

double DamBedSampler::height(double x, double z, double bed) const {
    double result=bed;
    for (const auto &s : segments_) {
        const auto &d=s.dam;
        const double dx=x-d.x, dz=z-d.z;
        const double along=dx*s.dx+dz*s.dz;
        if (!inside(along,d.length_m) || !inside(dz*s.dx-dx*s.dz,d.thickness_m)) continue;
        result=std::max(result,inside(along,d.gate_width_m) ? d.gate_height(bed) : d.crest_y_m);
    }
    return result;
}

DynamicBedSample DamBedSampler::sample(double x,double z) const {
    auto b=natural_.sample(x,z);
    if (b.holds_water()) b.bed_y=height(x,z,b.bed_y);
    return b;
}

DynamicBedSample DamBedSampler::sample_cell(double x,double z,double span) const {
    auto b=natural_.sample_cell(x,z,span);
    if (b.holds_water()) {
        const double y=height(x,z,b.bed_y);
        b.dam=y>b.bed_y;
        if (b.dam && (!natural_.sample_cell(x-span,z,span).valid_land ||
                !natural_.sample_cell(x+span,z,span).valid_land ||
                !natural_.sample_cell(x,z-span,span).valid_land ||
                !natural_.sample_cell(x,z+span,span).valid_land)) b.rim_crest=y;
        else b.bed_y=y;
    }
    return b;
}

void DamBedSampler::apply(Solver &solver, const std::vector<double> &natural_y) const {
    const auto &g=solver.grid();
    require_work(natural_y.size()==solver.bed_.size(),"missing natural bed");
    // 坝床平移保留原格亚格截面、h、hu、hv、库存和历史进出账。
    for (size_t i=0;i<natural_y.size();++i) if (solver.bed_[i].holds_water()) {
        const double x=g.west_m+(i%g.columns+0.5)*g.cell_m;
        const double z=g.north_m+(i/g.columns+0.5)*g.cell_m;
        auto &bed=solver.bed_[i];
        if (bed.dam || height(x,z,natural_y[i])>natural_y[i]) bed=sample_cell(x,z,g.cell_m);
    }
    solver.terrain_version_=version_;
}

WaterWorkForcing::WaterWorkForcing(const WaterWorks &works, const Grid &g, const std::vector<uint8_t> &land) {
    for (const auto &item : works.sources) {
        const auto &s=item.second;
        Source rate;
        const double area=coverage(g,land,s.x,s.z,s.yaw_rad,s.length_m,s.width_m,false,&rate);
        if (area==0) continue;
        rate.vx_m_s=s.speed_m_s*std::cos(s.yaw_rad);
        rate.vz_m_s=s.speed_m_s*std::sin(s.yaw_rad);
        entries_.push_back({s,area/std::max(area,s.area_m2),item.first});
        rates_.push_back(std::move(rate));
    }
}

double WaterWorkForcing::step(Solver &solver, double t, double limit, const std::vector<Source> &natural,
                              JobPool *pool, double &artificial_in_m3, ExchangeBoundary *boundary) {
    if (entries_.empty()) return solver.step(limit,natural,boundary,pool);
    // 正负切换分开积分，抽水永远不能抵消同一步其他水源的注入账。
    for (const auto &e : entries_) {
        const auto &s=e.source;
        if (!s.enabled || !s.ramp_s || (s.start_flow_m3s<0)==(s.flow_m3s<0)) continue;
        const double zero=s.start_s+s.ramp_s*(s.start_flow_m3s/(s.start_flow_m3s-s.flow_m3s));
        if (zero>t) limit=std::min(limit,zero-t);
    }
    const auto timed=[&](double dt) -> const std::vector<Source> & {
        for (size_t i=0;i<entries_.size();++i)
            rates_[i].flow_m3s=entries_[i].source.volume(t,dt)*entries_[i].fraction/dt;
        return rates_;
    };
    const double dt=solver.step(limit,natural,boundary,pool,timed);
    for (const auto &e : entries_)
        artificial_in_m3+=std::max(0.,e.source.volume(t,dt))*e.fraction;
    return dt;
}
} // namespace swe
