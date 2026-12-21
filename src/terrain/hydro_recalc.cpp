#include "hydro_recalc.h"

#include "macro_geology.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <stdexcept>

namespace swe {
namespace isl=skyisle::island;
namespace {
constexpr double day_s=isl::HydroInput::day_seconds;
constexpr double cell_m=MacroTerrainEdits::CELL_M;

void require(bool valid,const char *why) {
    if (!valid) throw std::domain_error(why);
}

// 与生成器 hydro_input.cpp 中的线性入流解析解同式。小步长保留两个矩的低阶项。
double release(double &s,double tau,double a,double b,double dt) {
    const double x=dt/tau,decay=-std::expm1(-x);
    double f=dt-tau*decay,g=.5*dt*dt-tau*f;
    if (x<.001) {
        f=dt*x*(.5-x*(1./6.-x*(1./24.-x*(1./120.-x/720.))));
        g=dt*dt*x*(1./6.-x*(1./24.-x*(1./120.-x*(1./720.-x/5040.))));
    }
    const double out=s*decay+a*f+b*g;
    s+=dt*(a+.5*b*dt)-out;
    require(s>=0 && out>=0 && std::isfinite(s+out),"B1 invalid reservoir");
    return out;
}

// hydro.cpp:270-302 的季温 Thornthwaite 和傅抱璞式。用完整天气年合成四季气候态。
// 没有行星历法的独立试算沿用 Thornthwaite 标准 12 h 日长，游戏传入本群 weather.tsv。
struct Seasons {
    std::array<double,4> temp{},light{};
    Seasons(const isl::HydroInput &input,const std::optional<CalendarRules> &cal) {
        constexpr int length=isl::HydroInput::year_days/4;
        const size_t years=input.days().size()/isl::HydroInput::year_days;
        require(years>0,"B1 incomplete weather year");
        for (size_t d=0;d<years*4*length;++d) temp[d/length%4]+=input.days()[d].temp_c;
        for (int i=0;i<4;++i) {
            temp[i]/=double(years*length);
            const double middle=(i+.5)*length;
            // climate.cpp::season_thermal 取季中几何昼长，不加地平折射。
            light[i]=1.;
            if (cal) {
                const double pi=std::acos(-1.);
                const double lat=cal->latitude_deg*(pi/180.);
                const double dec=sun_declination_deg(middle,*cal)*(pi/180.);
                light[i]=2./pi*std::acos(std::clamp(-std::tan(lat)*std::tan(dec),-1.,1.));
            }
        }
    }
    double yield(double offset,double rain) const {
        double heat=0.,pet=0.;
        for (double t:temp) if (t+offset>0) heat+=3.*std::pow((t+offset)/5.,1.514);
        if (heat>0) {
            const double a=((6.75e-7*heat-7.71e-5)*heat+1.792e-2)*heat+.49239;
            for (int i=0;i<4;++i) {
                const double t=temp[i]+offset;
                if (t<=0) continue;
                const double month=t<26.5 ? 16.*std::pow(10.*t/heat,a) : -415.85+32.24*t-.43*t*t;
                pet+=month*light[i]*(isl::HydroInput::year_days/4./30.);
            }
        }
        require(rain>0 && std::isfinite(pet),"B1 invalid climate");
        const double phi=pet/rain;
        return std::clamp(std::pow(1.+std::pow(phi,2.6),1./2.6)-phi,0.,1.);
    }
};

double grid_error(const isl::HydroInput::Grid &g) {
    return 8.*std::numeric_limits<double>::epsilon()*std::max(
        std::abs(g.x0_m)+g.cols*g.spacing_m,std::abs(g.z0_m)+g.rows*g.spacing_m);
}

double overlap(double start,double end,double x,double tolerance) {
    const double length=std::min(end,x+cell_m*.5)-std::max(start,x-cell_m*.5);
    if (length<tolerance) return 0.;
    return cell_m-length<tolerance ? cell_m : length;
}

} // namespace

HydroFootprint::HydroFootprint(const isl::HydroInput::Grid &g,uint32_t cell):
    x(g.x0_m+cell%g.cols*g.spacing_m),z(g.z0_m+cell/g.cols*g.spacing_m),
    r(.5*g.spacing_m),tolerance(grid_error(g)) {}

double HydroFootprint::area(double wx,double wz) const {
    return overlap(x-r,x+r,wx,tolerance)*overlap(z-r,z+r,wz,tolerance);
}

namespace {
HydroColumn sample_column(const isl::IslandBody3D &body,const isl::HydroInput &input,
                          const MacroTerrainEdits &edits,const Seasons &seasons,const isl::HydroCell &cell) {
    const auto &g=input.grid();
    const auto &p=input.parameters();
    const HydroFootprint footprint(g,cell.grid);
    const double cx=footprint.x,cz=footprint.z,r=footprint.r;
    HydroColumn c;
    c.x0=int(std::floor((cx-r)/cell_m)); c.z0=int(std::floor((cz-r)/cell_m));
    c.width=int(std::ceil((cx+r)/cell_m))-c.x0;
    const int height=int(std::ceil((cz+r)/cell_m))-c.z0;
    c.mask.reserve(size_t(c.width)*height);
    c.lowest_m=std::numeric_limits<double>::infinity();
    std::array<double,isl::SUB_MAT_COUNT> materials{};
    double original=0.,current=0.,area=0.;
    for (int i=0;i<height;++i) for (int j=0;j<c.width;++j) {
        const double x=cell_m*(c.x0+j+.5),z=cell_m*(c.z0+i+.5);
        const double a=footprint.area(x,z);
        const auto sf=body.sample_surface(x,z);
        bool wet=false;
        if (sf.land && sf.lake_id>=0) {
            const auto &lake=body.lakes.at(sf.lake_id);
            wet=sf.ground_y<lake.spill_m && isl::lake_storage::sample_lake_access(lake,x,z)<=lake.spill_m;
        }
        ResolvedColumn q;
        if (edits.at(x,z)) q=MacroGeology::resolve(body,&edits,x,z);
        else { q.valid_land=sf.land; q.top_y=sf.ground_y; q.surface_mat=sf.surface_mat; }
        c.mask.push_back({q.top_y,sf.ground_y,a,q.valid_land && !wet,q.through_void,sf.land && !wet});
        if (!sf.land || a==0) continue;
        original+=sf.ground_y*a;
        area+=a;
        if (!wet) c.old_land_m2+=a;
        if (!q.valid_land) continue;
        current+=q.top_y*a;
        if (q.edited && q.top_cut_m>0) c.lowest_m=std::min(c.lowest_m,q.top_y);
        if (wet) c.lake_m2+=a;
        else {
            c.land_m2+=a;
            materials.at(q.surface_mat)+=a;
        }
    }
    // 控网只在陆地格心内登记整格；海岸半格的缺额与新天窗一并从总面积中显式扣除。
    const double remaining=c.land_m2+c.lake_m2;
    c.missing_m2=cell.area_m2-remaining;
    const double z0=area>0 ? original/area : double(cell.elevation_m);
    const double z1=remaining>0 ? current/remaining : z0;
    const auto lapse=[&](double z) {return body.lapse_c_km*(body.ref_height_m-z)*.001;};
    const auto oro=[&](double z) {return 1.+.4*std::clamp((z-body.rim_m)*.001,0.,2.);};
    c.original={z0,lapse(z0),1.,cell.runoff_ratio,p.bfi};
    c.current=c.original;
    if (z1!=z0) {
        const double scale=oro(z1)/oro(z0);
        // 气候 PET 沿用 hydro.cpp 的零高度下限；逐日相变用实际新顶面。
        const double before=seasons.yield(lapse(std::max(0.,z0)),body.mean_rain_mm);
        const double after=seasons.yield(lapse(std::max(0.,z1)),body.mean_rain_mm*scale);
        require(before>0,"B1 invalid Budyko anchor");
        c.current={z1,lapse(z1),scale,std::clamp(cell.runoff_ratio*after/before,.15,.85),p.bfi};
    }
    if (c.land_m2>0) {
        const double k0=p.ksat_m_day.at(cell.material);
        c.material=uint8_t(std::max_element(materials.begin(),materials.end())-materials.begin());
        for (size_t m=0;m<materials.size();++m) c.ksat_m_day+=materials[m]/c.land_m2*p.ksat_m_day[m];
        c.current.bfi=adjusted_baseflow(p.bfi,c.ksat_m_day,k0);
    }
    return c;
}
} // namespace

double adjusted_baseflow(double b,double k,double k0) {
    require(b>0 && b<1 && k>=0 && k0>0 && std::isfinite(k+k0),"B1 invalid permeability");
    // 固定梯度和快速通道，慢流与快流的分配比随达西导水能力 k/k0 变化；不重复扣入渗。
    return k==k0 ? b : b*k/((1.-b)*k0+b*k);
}

ColumnFlux advance_storm(const isl::HydroDay &day,const isl::HydroParameters &p,
        const HydroClimate &c,isl::HydroStores &s,double from,double until) {
    require(from>=0 && from<=until && until<=day_s,"B1 bad storm interval");
    ColumnFlux q;
    const auto rate=[&](double t) {
        const int i=t<day_s/2 ? 0 : 1;
        const double u=t/(day_s/2)-i;
        return ((1.-u)*day.rate[i]+u*day.rate[i+1])*c.precipitation_scale;
    };
    while (from<until) {
        const double end=from<day_s/2 ? std::min(until,day_s/2) : until;
        const double dt=(end-from)/day_s;
        const double a=rate(from),b=rate(end),rain=.5*(a+b)*dt;
        q.rain_mm+=rain;
        const auto feed=[&](double m,double gradient,double days) {
            const double slow=c.bfi*c.runoff_ratio,fast=(1.-c.bfi)*c.runoff_ratio;
            q.fast_mm+=release(s.fast_mm,p.fast_days,fast*m,fast*gradient,days);
            q.slow_mm+=release(s.slow_mm,p.slow_days,slow*m,slow*gradient,days);
        };
        const double temp=day.temp_c+c.offset_c;
        if (temp<=p.snow_c) {
            s.snow_mm+=rain;
            feed(0,0,dt);
        } else {
            const double melt=p.melt_mm_c_day*(temp-p.snow_c);
            const double amount=std::min(s.snow_mm,melt*dt);
            const double wet=amount==melt*dt ? dt : amount/melt;
            const double gradient=(b-a)/dt;
            if (wet>0) feed(a+melt,gradient,wet);
            if (wet<dt) feed(a+gradient*wet,gradient,dt-wet);
            s.snow_mm-=amount;
            q.melt_mm+=amount;
            q.loss_mm+=(rain+amount)*(1.-c.runoff_ratio);
        }
        require(s.snow_mm>=0 && std::isfinite(s.snow_mm+q.rain_mm),"B1 invalid snow");
        from=end;
    }
    return q;
}

ColumnFlux advance_column(const isl::HydroInput &input,const HydroClimate &climate,isl::HydroStores &s,
                          double from,double until) {
    require(from>=0 && from<=until && until<=input.days().size()*day_s,"B1 outside weather");
    ColumnFlux sum;
    while (from<until) {
        const auto d=size_t(from/day_s);
        const double end=std::min(until,(d+1)*day_s);
        const auto q=advance_storm(input.days().at(d),input.parameters(),climate,s,from-d*day_s,end-d*day_s);
        sum.rain_mm+=q.rain_mm; sum.melt_mm+=q.melt_mm;
        sum.fast_mm+=q.fast_mm; sum.slow_mm+=q.slow_mm; sum.loss_mm+=q.loss_mm;
        from=end;
    }
    return sum;
}

isl::HydroStores column_history(const isl::HydroInput &input,const HydroClimate &climate,double time) {
    auto s=input.moment(0,0).stores;
    s.fast_mm*=climate.runoff_ratio;
    s.slow_mm*=climate.runoff_ratio;
    advance_column(input,climate,s,0,time);
    return s;
}

const HydroColumn::Sample &HydroColumn::at(double x,double z) const {
    const int j=int(std::floor(x/cell_m))-x0,i=int(std::floor(z/cell_m))-z0;
    if (i<0 || j<0 || j>=width) throw std::out_of_range("B1 invalid sample");
    return mask.at(size_t(i)*width+j);
}

std::shared_ptr<const HydroOverlay> HydroOverlay::build(const isl::IslandBody3D &body,const isl::HydroInput &input,
        const MacroTerrainEdits *edits,const std::optional<CalendarRules> &calendar) {
    if (!edits || edits->empty()) return {};
    auto overlay=std::make_shared<HydroOverlay>();
    const auto &grid=input.grid();
    const double r=grid.spacing_m*.5;
    // 档中控网原点由多次坐标换算得到。避免共边的数个 ULP 把相邻整格带入新气候。
    const double tolerance=grid_error(grid);
    std::set<uint32_t> touched;
    edits->visit(edits->bounds(),[&](double x,double z,const MacroEdit &) {
        const int first=int(std::floor((x-cell_m*.5-grid.x0_m+r+tolerance)/grid.spacing_m));
        const int north=int(std::floor((z-cell_m*.5-grid.z0_m+r+tolerance)/grid.spacing_m));
        for (int i=north;grid.z0_m+i*grid.spacing_m-r<z+cell_m*.5-tolerance;++i)
            for (int j=first;grid.x0_m+j*grid.spacing_m-r<x+cell_m*.5-tolerance;++j)
                if (i>=0 && j>=0 && i<grid.rows && j<grid.cols) touched.insert(uint32_t(i*grid.cols+j));
    });
    const Seasons seasons(input,calendar);
    for (uint32_t i=0;i<input.cells().size();++i) {
        const auto &cell=input.cells()[i];
        if (!touched.count(cell.grid)) continue;
        const auto &col=overlay->cells.emplace(i,sample_column(body,input,*edits,seasons,cell)).first->second;
        overlay->effective_delta_m2+=col.land_m2*col.current.runoff_ratio-
            (cell.lake_surface ? 0. : double(cell.area_m2)*cell.runoff_ratio);
    }
    return overlay->cells.empty()?nullptr:overlay;
}

double ColumnAudit::residual_m3() const {
    return std::abs(initial_m3+rain_m3-loss_m3-supplied_m3-terrain_removed_snow_m3-
                    terrain_removed_subsurface_m3-returned_m3-current_m3);
}
double ColumnAudit::relative() const { return residual_m3()/std::max(1.,initial_m3+rain_m3); }

void ColumnState::validate(const HydroOverlay *overlay) const {
    require(entries.size()==(overlay?overlay->cells.size():0),"B1 inconsistent column count");
    double total=0.;
    size_t i=0;
    if (overlay) for (const auto &[index,col]:overlay->cells) {
        const auto &e=entries[i++];
        const auto &s=e.stores;
        require(index==e.index && s.snow_mm>=0 && s.fast_mm>=0 && s.slow_mm>=0 &&
                std::isfinite(s.snow_mm+s.fast_mm+s.slow_mm) &&
                (col.land_m2>0 || s.snow_mm+s.fast_mm+s.slow_mm==0),"B1 invalid column data");
        total+=col.stored(s);
    }
    require(std::abs(total-audit.current_m3)<=1.e-10*std::max(1.,total) &&
            audit.relative()<=1.e-8,"B1 column balance mismatch");
}

void ColumnState::replace(const isl::HydroInput &input,double time,const HydroOverlay *before,
                          const HydroOverlay *after) {
    validate(before);
    std::map<uint32_t,isl::HydroStores> old;
    for (const auto &e:entries) {
        if (!after || !after->cells.count(e.index)) {
            // 完全恢复天然后该列不再单独供水，剩余库存退出局地审计范围，明确交还 A0。
            audit.returned_m3+=before->cells.at(e.index).stored(e.stores);
        } else old.emplace(e.index,e.stores);
    }
    entries.clear();
    audit.current_m3=0.;
    if (after) for (const auto &[index,col]:after->cells) {
        const auto *prev=old.count(index)?&before->cells.at(index):nullptr;
        auto s=prev ? old.at(index) : column_history(input,col.original,time);
        const double original=prev ? prev->land_m2 : col.old_land_m2;
        if (!prev) audit.initial_m3+=original*.001*(s.snow_mm+s.fast_mm+s.slow_mm);
        // ZHY1 不提供铅垂含水分布。把雪和两个等效土岩库均匀分到旧陆地，
        // 每根本次被削掉的表层柱只结转一次。新增/恢复的裸柱不继承额外水。
        double retained=0.;
        for (size_t j=0;j<col.mask.size();++j) {
            const auto &q=col.mask[j];
            if (!q.land) continue;
            if (prev ? prev->mask[j].land && q.y>=prev->mask[j].y : q.natural_land && q.y>=q.natural_y)
                retained+=q.area;
        }
        require(retained<=original+1.e-6,"B1 inconsistent land mask");
        const double removed=std::max(0.,original-retained)*.001;
        audit.terrain_removed_snow_m3+=s.snow_mm*removed;
        audit.terrain_removed_subsurface_m3+=(s.fast_mm+s.slow_mm)*removed;
        const double factor=col.land_m2>0 ? retained/col.land_m2 : 0.;
        s.snow_mm*=factor; s.fast_mm*=factor; s.slow_mm*=factor;
        entries.push_back({index,s});
        audit.current_m3+=col.stored(s);
    }
    validate(after);
}

double ColumnState::advance(const isl::HydroInput &input,const HydroOverlay &overlay,double start,double end,
                          std::map<uint32_t,ColumnFlux> &flux) {
    audit.current_m3=0.;
    double delivered=0.;
    for (auto &e:entries) {
        const auto &col=overlay.cells.at(e.index);
        auto &q=flux[e.index];
        q=advance_column(input,col.current,e.stores,start,end);
        if (!col.land_m2) e.stores={};
        audit.rain_m3+=q.rain_mm*(col.land_m2+col.lake_m2)*.001;
        audit.loss_m3+=q.loss_mm*col.land_m2*.001;
        delivered+=q.volume(col.land_m2,false)+q.volume(col.lake_m2,true);
        audit.current_m3+=col.stored(e.stores);
    }
    audit.supplied_m3+=delivered;
    validate(&overlay);
    return delivered;
}

CatchmentSummary recalculate_catchments(const isl::IslandBody3D &b,const isl::HydroInput &input,
                                       const HydroOverlay *overlay) {
    CatchmentSummary result;
    const auto &cells=input.cells();
    const int rim=input.reaches()+input.lakes();
    result.rim=rim;
    result.owner.reserve(cells.size());
    result.station.reserve(cells.size());
    if (!overlay || overlay->cells.empty()) {
        result.areas=input.areas();
        for (const auto &cell:cells) {
            result.owner.push_back(cell.owner);
            result.station.push_back(cell.station);
        }
        result.captured_m2.resize(rim+1);
        result.lost_m2.resize(rim+1);
        return result;
    }
    // 天窗按 2 m 格四邻连通编号；控格只选一个首受水端。相交多个天窗时取覆盖面积最大者。
    using Site=std::pair<int,int>;
    std::map<Site,int> holes;
    const auto each_hole=[](const HydroColumn &c,auto visit) {
        for (int j=0;j<int(c.mask.size());++j) if (c.mask[j].voided && c.mask[j].area>0)
            visit(Site{c.x0+j%c.width,c.z0+j/c.width},c.mask[j].area);
    };
    for (const auto &entry:overlay->cells)
        each_hole(entry.second,[&](Site s,double){holes.emplace(s,-1);});
    int sinks=rim+1;
    for (auto &[site,id]:holes) if (id<0) {
        id=sinks++;
        std::vector<Site> stack{site};
        while (!stack.empty()) {
            auto [x,z]=stack.back();
            stack.pop_back();
            for (auto neighbor:{Site{x-1,z},Site{x+1,z},Site{x,z-1},Site{x,z+1}}) {
                auto it=holes.find(neighbor);
                if (it!=holes.end() && it->second<0) {
                    it->second=id;
                    stack.push_back(neighbor);
                }
            }
        }
    }
    result.areas.resize(sinks);
    result.captured_m2.resize(sinks);
    result.lost_m2.resize(sinks);
    const auto &g=input.grid();
    const int n=g.rows*g.cols;
    std::vector<int> index(n,-1);
    std::vector<double> bed(n),nearest(n,std::numeric_limits<double>::infinity());
    for (size_t i=0;i<cells.size();++i) {
        const auto &c=cells[i];
        const int k=int(c.grid);
        index[k]=int(i);
        // A0 的优先队列使用原始 double，裸档 HydroCell 的 float 只作诊断，不能用来重排平坡。
        bed[k]=b.sample_surface(g.x0_m+(k%g.cols)*g.spacing_m,g.z0_m+(k/g.cols)*g.spacing_m).ground_y;
        int owner=c.lake_surface?c.owner:-1;
        if (auto it=overlay->cells.find(uint32_t(i));it!=overlay->cells.end()) {
            const auto &col=it->second;
            result.removed_m2+=col.missing_m2;
            if (!col.lake_m2) owner=-1;
            bed[k]=std::min(bed[k],col.lowest_m);
            std::map<int,double> area;
            each_hole(col,[&](Site s,double a){area[holes.at(s)]+=a;});
            double largest=0;
            for (auto [id,a]:area) if (a>largest) { owner=id; largest=a; }
            // 入口的控制高程取存活侧的最低洞唇，不以 100 m 平均高程代替窄口。
            if (!area.empty()) {
                double sill=std::numeric_limits<double>::infinity();
                for (int j=0;j<int(col.mask.size());++j) {
                    const auto &s=col.mask[j];
                    if (s.area==0 || s.voided || (!s.land && !s.natural_land && !col.lake_m2)) continue;
                    const int x=col.x0+j%col.width,z=col.z0+j/col.width;
                    if (holes.count({x-1,z}) || holes.count({x+1,z}) || holes.count({x,z-1}) || holes.count({x,z+1}))
                        sill=std::min(sill,s.y);
                }
                if (std::isfinite(sill)) bed[k]=sill;
            }
        }
        result.owner.push_back(owner);
        result.station.push_back(-1);
    }
    // 与 hydro_input.cpp::catchments 同序放置湖面、最近河站和无河岸缘。
    for (int r=0;r<input.reaches();++r) {
        const auto &stations=b.reaches[r].stations;
        for (int j=0;j<int(stations.size());++j) {
            const auto &s=stations[j];
            const double x=(s.x-g.x0_m)/g.spacing_m,z=(s.z-g.z0_m)/g.spacing_m;
            if (!(x>=0 && z>=0 && x<g.cols-.5 && z<g.rows-.5)) continue;
            const int col=int(x+.5),row=int(z+.5),k=row*g.cols+col,i=index[k];
            const double d=(x-col)*(x-col)+(z-row)*(z-row);
            if (i>=0 && result.owner[i]<input.reaches() && d<nearest[k]) {
                nearest[k]=d;
                result.owner[i]=r;
                result.station[i]=j;
            }
        }
    }
    auto adjacent=[&](int k,auto visit) {
        for (int i=-1;i<=1;++i) for (int j=-1;j<=1;++j) if (i || j) {
            const int y=k/g.cols+i,x=k%g.cols+j;
            visit(y<0 || y>=g.rows || x<0 || x>=g.cols ? -1 : y*g.cols+x,i && j);
        }
    };
    using Entry=std::pair<double,int>;
    std::priority_queue<Entry,std::vector<Entry>,std::greater<Entry>> pending;
    std::vector<bool> queued(n);
    for (int i=0;i<int(cells.size());++i) {
        const int k=int(cells[i].grid);
        adjacent(k,[&](int j,bool){if (result.owner[i]<0 && (j<0 || index[j]<0)) result.owner[i]=rim;});
        if (result.owner[i]>=0) {queued[k]=true;pending.push({bed[k],k});}
    }
    while (!pending.empty()) {
        const int k=pending.top().second,i=index[k];
        pending.pop();
        if (result.owner[i]<0) {
            double best=-1.;
            adjacent(k,[&](int j,bool diagonal) {
                if (j<0 || index[j]<0 || bed[j]>bed[k]) return;
                const int down=index[j];
                const double slope=(bed[k]-bed[j])/(diagonal?std::sqrt(2.):1.);
                if (result.owner[down]>=0 && slope>best) {
                    best=slope;
                    result.owner[i]=result.owner[down];
                    result.station[i]=result.station[down];
                }
            });
            require(result.owner[i]>=0,"B1 missing downstream receiver");
        }
        adjacent(k,[&](int j,bool) {
            if (j<0 || index[j]<0 || queued[j]) return;
            queued[j]=true;
            bed[j]=std::max(bed[j],bed[k]);
            pending.push({bed[j],j});
        });
    }
    for (uint32_t i=0;i<cells.size();++i) {
        const auto &cell=cells[i];
        const int owner=result.owner[i];
        auto &target=result.areas.at(owner);
        double area=cell.area_m2;
        if (auto it=overlay->cells.find(i);it!=overlay->cells.end()) {
            const auto &c=it->second;
            target.land_m2+=c.land_m2;
            target.lake_m2+=c.lake_m2;
            target.effective_m2+=c.land_m2*c.current.runoff_ratio;
            area=c.land_m2+c.lake_m2;
        } else target.add(cell);
        if (owner!=cell.owner) {
            result.captured_m2[owner]+=area;
            result.lost_m2[cell.owner]+=area;
        }
    }
    return result;
}
ReceiverSupply::ReceiverSupply(const isl::HydroInput &input,const CatchmentSummary &routing,const HydroOverlay *overlay)
    :unedited_(routing.areas.size()) {
    for (uint32_t i=0;i<input.cells().size();++i) {
        const int owner=routing.owner.at(i);
        if (overlay && overlay->cells.count(i)) local_.emplace(i,owner);
        else unedited_.at(owner).add(input.cells()[i]);
    }
}

std::vector<double> ReceiverSupply::volumes(const isl::HydroInput &input,double from,double until,
        const std::map<uint32_t,ColumnFlux> &flux,const HydroOverlay *overlay) const {
    std::vector<double> totals(unedited_.size());
    if (!overlay) {
        for (size_t i=0;i<totals.size();++i) totals[i]=input.integrate_catchment(i,from,until).supply_m3();
        return totals;
    }
    const auto q=input.integrate(from,until);
    const double runoff=input.area().effective_m2>0?q.runoff_m3()/input.area().effective_m2:0.;
    for (size_t i=0;i<totals.size();++i)
        totals[i]=runoff*unedited_[i].effective_m2+q.rain_mm*.001*unedited_[i].lake_m2;
    for (auto [i,owner]:local_) {
        const auto &col=overlay->cells.at(i);
        const auto &s=flux.at(i);
        totals[owner]+=s.volume(col.land_m2,false)+s.volume(col.lake_m2,true);
    }
    return totals;
}
} // namespace swe
