#include "tiled_macro_state.h"
#include "island_body_view.h"
#include "swe_parallel.h"
#include <chrono>

namespace swe {
using namespace tiled;
namespace {
constexpr int ratio=HydraulicTable::ratio;
constexpr int count=ratio*ratio;
constexpr double area=dx*dx;
static_assert(sizeof(WindowMemory::Column)==12 && sizeof(WindowMemory)+4*n*n*12<=4*1024*1024);

struct Slope {
    double head=0, vx=0, vz=0;
    Slope operator-(Slope b) const { return {head-b.head,vx-b.vx,vz-b.vz}; }
    Slope operator*(double w) const { return {head*w,vx*w,vz*w}; }
    Slope operator+(Slope b) const { return {head+b.head,vx+b.vx,vz+b.vz}; }
};

Slope center(const Zone &z) { return {z.level.stage_m,z.velocity.vx(),z.velocity.vz()}; }

// 仅用两侧水位均高于同一条带门槛的共享面。多洼地格按真实湿断面面积加权。
void gradients(const Zone &z,const std::vector<Face> &faces,Slope &gx,Slope &gz) {
    double ax=0,az=0;
    const auto origin=center(z);
    for (auto id:z.incident) {
        const auto &f=faces[id];
        const Zone *other=f.a==&z ? f.b : f.a;
        if (!other || other->volume<=0) continue;
        const auto &link=*f.link;
        const double h=std::min(origin.head,other->level.stage_m);
        if (h<=link.profile.sill()) continue;
        const double weight=link.profile.at(h).area_m2;
        auto &g=link.along_x ? gx : gz;
        g=g+(center(*other)-origin)*((f.a==&z ? weight : -weight)/cell_m);
        (link.along_x ? ax : az)+=weight;
    }
    if (ax>0) gx=gx*(1./ax);
    if (az>0) gz=gz*(1./az);
}

// 分段线性库容有唯一的正库存根。牛顿步跨过干湿或槽肩时重新统计有效面积。
// 所有迭代都以局部相对水位进行，避免 H+delta 再减地面造成精度损失。
struct Column {
    int id;
    double h, vx, vz, bank, fraction;
    double storage(double depth) const {
        return bank>0 ? fraction*std::min(depth,bank)+std::max(0.,depth-bank) : depth;
    }
};

double balance(Column *begin,Column *end,double target,std::vector<State> &cells) {
    double shift=0, highest=begin->h;
    for (auto p=begin+1;p<end;++p) highest=std::max(highest,p->h);
    if (highest<=0) shift=-highest;
    for (int pass=0;pass<=2*count+2;++pass) {
        double volume=0,error=0,surface=0;
        for (auto p=begin;p<end;++p) {
            const double h=p->h+shift;
            if (h<0) continue;
            accumulate_volume(volume,error,area*p->storage(h));
            surface+=area*(h<p->bank ? p->fraction : 1.);
        }
        const double delta=target-volume;
        if (std::abs(delta)<1.e-12) break;
        if (!(surface>0)) throw std::domain_error("SWE: missing wet transfer section");
        if (shift+delta/surface==shift) break;
        shift+=delta/surface;
    }
    double volume=0,error=0;
    auto deepest=begin;
    for (auto p=begin;p<end;++p) {
        const double h=std::max(0.,p->h+shift);
        if (h>cells[deepest->id].h) deepest=p;
        cells[p->id]={h,h*p->vx,h*p->vz};
        accumulate_volume(volume,error,area*p->storage(h));
    }
    // 最深柱吸收最后几个 ulp，保持该柱速度。按真实截面逆变换，绝不补负深。
    auto &s=cells[deepest->id];
    const double old=deepest->storage(s.h);
    const double stored=old+(target-volume)/area;
    if (!(stored>=0 && std::isfinite(stored))) throw std::domain_error("SWE: invalid zone transfer");
    const double shoulder=deepest->bank*deepest->fraction;
    const double h=stored<shoulder ? stored/deepest->fraction : (stored-shoulder)+deepest->bank;
    s={h,h*deepest->vx,h*deepest->vz};
    return std::abs(target-volume-area*(deepest->storage(h)-old));
}
} // namespace

void WindowMemory::remember(const TiledPatch &p) {
    auto *slot=&slots.front();
    for (auto &s:slots) {
        if (s.data && s.west==p.grid.west_m && s.north==p.grid.north_m) {slot=&s; break;}
        if (s.stamp<slot->stamp) slot=&s;
    }
    if (!slot->data) slot->data=std::make_unique<Column[]>(n*n);
    slot->west=p.grid.west_m;
    slot->north=p.grid.north_m;
    slot->written=slot->stamp=++clock;
    for (int k=0;k<n*n;++k) {
        const auto &s=p.solver->cells()[k];
        slot->data[k]=s.h>0 ? Column{float(s.h),float(s.hu/s.h),float(s.hv/s.h)} : Column{};
    }
}

const WindowMemory::Column *WindowMemory::lookup(double west,double north) {
    Slot *best=nullptr;
    for (auto &s:slots) {
        if (s.data && west>=s.west && west<s.west+span && north>=s.north && north<s.north+span &&
                (!best || s.written>best->written)) best=&s;
    }
    if (!best) return nullptr;
    best->stamp=++clock;
    return best->data.get()+int((north-best->north)/dx)*n+int((west-best->west)/dx);
}

WindowTransfer TiledMacroWater::transfer() const {
    WindowTransfer t=domain_->transfer;
    t.bytes=sizeof(WindowMemory);
    for (const auto &s:domain_->memory.slots) if (s.data) {
        ++t.slots;
        t.bytes+=n*n*sizeof(WindowMemory::Column);
    }
    return t;
}

void TiledMacroWater::Domain::expand(TiledPatch &p) {
    transfer={};
    const auto &terrain=cache.terrain();
    auto &fine=*p.solver;
    auto &water=fine.cells_;
    struct Work {
        int origin;
        const Zone *begin,*end;
        double error;
    };
    Work slopes[cells*cells];
    int queued=0;
    const auto natural=[&](const Zone &q) {
        return !q.evolved && terrain.initial_depth && q.volume==q.bed->initial_m3;
    };
    // 只读归属、湿面与床高。各分区独占其细格，输出顺序不影响库存求和。
    const auto project=[&](int origin,const Zone &q,const WindowMemory::Column *saved) {
        Column columns[count];
        auto *end=columns;
        Slope gx,gz;
        if (!saved) gradients(q,faces,gx,gz);
        const auto base=center(q);
        // 无坡度时原库容曲线已经精确求出平移量。大量仅收微雨的洼地
        // 只需访问湿柱，不必再把所有干侧高地送入牛顿迭代。
        const bool level=!saved && gx.head==0. && gz.head==0.;
        const double floor=q.bed->storage.floor();
        for (int r=0;r<ratio;++r) {
            const auto row=base+gz*(dx*(r+.5)-cell_m*.5);
            for (int c=0;c<ratio;++c) {
                const int offset=r*n+c,k=origin+offset;
                if (p.sites[k]!=&q) continue;
                const double y=fine.bed_[k].bed_y;
                if (level && y>=base.head && y>floor) continue;
                const auto &sec=fine.sections_[k];
                Slope ref;
                if (saved) {
                    const auto &m=saved[offset];
                    ref=m.head>0 ? Slope{m.head,m.vx,m.vz} : Slope{std::min(0.,base.head-y),base.vx,base.vz};
                } else {
                    ref=row+gx*(dx*(c+.5)-cell_m*.5);
                    ref.head-=y;
                }
                *end++={k,ref.head,ref.vx,ref.vz,sec.bank_m,sec.hi-sec.lo};
            }
        }
        if (end==columns) throw std::domain_error("SWE: wet zone without columns");
        return balance(columns,end,q.volume,water);
    };
    for (int j=0;j<cells;++j) for (int i=0;i<cells;++i) {
        const double x=p.grid.west_m+i*cell_m,z=p.grid.north_m+j*cell_m;
        const int origin=(j*n+i)*ratio;
        const int old=patch ? patch->index(x,z) : -1;
        const auto &block=blocks.at(TileKey::at(x,z));
        const int cell=int((z-block.tile->grid().north_m)/cell_m)*cells+int((x-block.tile->grid().west_m)/cell_m);
        const auto *saved=old<0 ? memory.lookup(x,z) : nullptr;
        const auto range=block.tile->zone_range(cell);
        bool pending=false;
        for (int zone=range.first;zone<range.second;++zone) {
            const auto &q=block.zones[zone];
            if (q.volume<=0) continue;
            if (saved) {
                ++transfer.cached_zones;
                transfer.max_error_m3=std::max(transfer.max_error_m3,project(origin,q,saved));
                continue;
            }
            if (old<0 && !natural(q)) {
                ++transfer.slope_zones;
                pending=true;
                continue;
            }
            if (old<0) ++transfer.initial_zones;
            double storage=0,roundoff=0;
            for (int r=0;r<ratio;++r) for (int c=0;c<ratio;++c) {
                const int offset=r*n+c,k=origin+offset;
                if (p.sites[k]!=&q) continue;
                auto &s=water[k];
                if (old>=0) s=patch->solver->cells()[old+offset];
                else {
                    const double px=x+dx*(c+.5),pz=z+dx*(r+.5);
                    const auto native=works->dams.empty() ? fine.bed_[k] : terrain.bed->sample_cell(px,pz,dx);
                    s.h=terrain.initial_depth(px,pz,native);
                    if (s.h>0 && terrain.opening) {
                        const auto &o=*terrain.opening;
                        const auto sf=o.body->sample_surface(px,pz);
                        const auto v=island_body_current(o,sf,island_body_water_at(o,px,pz,sf,native.bed_y));
                        s.hu=s.h*v.vx; s.hv=s.h*v.vz;
                    }
                }
                accumulate_volume(storage,roundoff,area*fine.sections_[k].stored_depth(s.h));
            }
            transfer.max_error_m3=std::max(transfer.max_error_m3,std::abs(q.volume-storage));
        }
        if (pending) slopes[queued++]={origin,block.zones.data()+range.first,block.zones.data()+range.second,0.};
    }
    if (queued) {
        const auto start=std::chrono::steady_clock::now();
        parallel_ranges(queued>24 ? &pool : nullptr,queued,[&](int begin,int end) {
            for (int k=begin;k<end;++k) {
                auto &job=slopes[k];
                for (auto *q=job.begin;q!=job.end;++q) if (q->volume>0 && !natural(*q))
                    job.error=std::max(job.error,project(job.origin,*q,nullptr));
            }
        });
        for (int k=0;k<queued;++k) transfer.max_error_m3=std::max(transfer.max_error_m3,slopes[k].error);
        transfer.slope_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    }
    double total=0,error=0;
    for (size_t k=0;k<water.size();++k) {
        Solver::check_state(water[k]);
        accumulate_volume(total,error,area*fine.sections_[k].stored_depth(water[k].h));
    }
    fine.audit_.current_m3=fine.audit_.initial_m3=total;
}
} // namespace swe
