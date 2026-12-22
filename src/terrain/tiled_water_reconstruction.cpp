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
    // 把未知量移到最低床上方。微量库存可能比格间高差的一个 ulp 更小，
    // 不得在世界高程上做近等数相减，也不得用固定绝对误差提前结束。
    double highest=begin->h;
    for (auto p=begin+1;p<end;++p) highest=std::max(highest,p->h);
    double surface_depth=std::max(0.,highest);
    for (auto p=begin;p<end;++p) p->h=highest-p->h;
    for (int pass=0;pass<=2*count+2;++pass) {
        double volume=0,error=0,surface=0;
        for (auto p=begin;p<end;++p) {
            const double h=surface_depth-p->h;
            if (h<0) continue;
            accumulate_volume(volume,error,area*p->storage(h));
            surface+=area*(h<p->bank ? p->fraction : 1.);
        }
        const double delta=target-volume;
        if (std::abs(delta)<=8.*std::numeric_limits<double>::epsilon()*target) break;
        if (!(surface>0)) throw std::domain_error("SWE: missing wet transfer section");
        const double estimate=surface_depth+delta/surface;
        if (estimate==surface_depth) break;
        surface_depth=estimate;
    }
    double volume=0,error=0;
    auto deepest=begin;
    for (auto p=begin;p<end;++p) {
        const double h=std::max(0.,surface_depth-p->h);
        cells[p->id]={h,h*p->vx,h*p->vz};
        if (p->storage(h)>deepest->storage(cells[deepest->id].h)) deepest=p;
        accumulate_volume(volume,error,area*p->storage(h));
    }
    // 储水最多的柱吸收最后几个 ulp，保持该柱速度。按真实截面逆变换，绝不补负深。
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

void TiledMacroWater::set_window_memory_slots(size_t capacity) {
    if (capacity>domain_->memory.slots.size()) throw std::invalid_argument("SWE: invalid window memory budget");
    domain_->memory={};
    domain_->memory.capacity=capacity;
}

void WindowStencil::remember(const TiledPatch &p) {
    if (!capacity) return;
    auto *slot=&slots.front();
    for (size_t i=0;i<capacity;++i) {
        auto &s=slots[i];
        if (!s.indices.empty() && s.west==p.grid.west_m && s.north==p.grid.north_m) {slot=&s; break;}
        if (s.stamp<slot->stamp) slot=&s;
    }
    slot->indices=p.indices;
    slot->west=p.grid.west_m;
    slot->north=p.grid.north_m;
    slot->stamp=++clock;
}

const int *WindowStencil::lookup(double x,double z) {
    for (auto &s:slots) if (!s.indices.empty() && x>=s.west && x<s.west+span && z>=s.north && z<s.north+span) {
        s.stamp=++clock;
        return s.indices.data()+int((z-s.north)/dx)*n+int((x-s.west)/dx);
    }
    return nullptr;
}

WindowTransfer TiledMacroWater::transfer() const {
    WindowTransfer t=domain_->transfer;
    t.bytes=sizeof(WindowStencil);
    for (const auto &s:domain_->memory.slots) if (!s.indices.empty()) {
        ++t.slots;
        t.bytes+=s.indices.capacity()*sizeof(int);
    }
    return t;
}

// 短时相继移窗可在同一物理时刻多次交接。零时长精确保留非零柱，
// 不用与床面梯度可能不兼容的斜面去替换较低势能的波形。
void TiledMacroWater::Domain::preserve(TiledPatch &p,bool retain) {
    const auto &s=*p.solver;
    for (auto *z:p.sites) if (z) {z->shape.reset();z->shear=0.;}
    for (int k=0;k<n*n;++k) {
        const auto &q=s.cells()[k];
        if (!q.h) continue;
        auto &z=*p.sites[k];
        if (!z.shape) {
            list_shape(z);
            z.shape=std::make_shared<FoldShape>();
            if (retain) {
                z.shape->volume=z.volume;
                z.shape->vx=z.velocity.vx();
                z.shape->vz=z.velocity.vz();
            }
        }
        auto &shape=*z.shape;
        const auto &section=s.sections()[k];
        // 沿坡河段以局部比能 h+u²/(2g) 为参数。固定湿宽下 Manning 的
        // du/dh=2u/(3h)，故 dh/dH 始终为正，急流浅滩有较小的水深响应。
        // 对静水或无纵坡的库区直接取 1，绝不按库存比例缩放水深。
        const double u=q.hu/q.h,w=q.hv/q.h;
        const double speed2=u*u+w*w;
        const double slope=z.bed->datum?1./(1.+(2./3.)*speed2/(gravity*q.h)):1.;
        if (retain) {
            auto scaled=section;
            scaled.bank_m/=slope;
            shape.profile.add(-q.h/slope,scaled,area*slope);
        }
        if (retain && (section.bank_m>0 || !shape.sections.empty())) {
            if (shape.sections.empty()) shape.sections.resize(shape.points.size());
            shape.sections.push_back(section);
        }
        const double v=area*section.stored_depth(q.h);
        const double upper=std::max(0.,q.h-section.bank_m);
        const double integral=.5*area*((section.hi-section.lo)*q.h*q.h+
            (1.-section.hi+section.lo)*upper*upper);
        const double kinetic=.5*v*(u*u+w*w);
        shape.kinetic+=kinetic;
        shape.energy+=kinetic+gravity*(v*(s.bed()[k].bed_y+q.h)-integral);
        // 静水沿用 stationary 的等势精度。舍入差若作为永久剖面随库存缩放，
        // 会把同一湖泊的公共水头扭成斜面。真实动量和零时长瞬态仍逐位检查。
        const double level=z.bed->stage(z.level.stage_m,k);
        const double bed=s.bed()[k].bed_y;
        const bool level_rest=retain && !q.hu && !q.hv && std::abs(bed+q.h-level)<=1.e-12;
        shape.exact_mean&=(q.h==level-bed || level_rest) &&
            q.hu==q.h*z.velocity.vx() && q.hv==q.h*z.velocity.vz();
        shape.points.push_back({ZoneDatum::index(k),q,slope});
    }
    if (retain) for (int k=0;k<n*n;++k) {
        auto *z=p.sites[k];
        if (z && z->shape && s.cells()[k].h && ZoneDatum::index(k)==z->shape->points.back().offset)
            z->shape->profile.finish();
    }
    // 平水静湖与断面等速流若可逐位表达，不常驻水柱副本。总动量给出动能的严格下界。
    for (int k=0;k<n*n;++k) if (!s.cells()[k].h) {
        auto *z=p.sites[k];
        if (z && z->shape && z->bed->stage(z->level.stage_m,k)>s.bed()[k].bed_y+(retain?1.e-12:0.))
            z->shape->exact_mean=false;
    }
    for (auto *z:p.sites) if (z && z->shape && z->shape->exact_mean) {
        const double u=z->velocity.vx(),w=z->velocity.vz();
        const double minimum=.5*z->volume*(u*u+w*w);
        const auto &f=*z->shape;
        if (!std::isfinite(f.energy) || minimum>f.kinetic+1.e-12*std::max(1.,f.kinetic))
            throw std::domain_error("SWE: inconsistent kinetic energy");
        z->shape.reset();
    }
}

// 零时长交接的水柱只存到下一步。已收敛的剖面随唯一库存投影，干涸或重新接管时作废。
void TiledMacroWater::Domain::expire_shapes() {
    size_t kept=0;
    for (auto *z:shaped) {
        auto &data=z->shape;
        // 弯道急流的横向水头差只在实测点邻域有效。平均水头越过交接
        // 残差界后，改用当前库存对应的实床纵坡曲线，不能永久外推旧横坡。
        const bool expired=data && data->volume && z->bed->datum &&
            std::abs(z->level.stage_m-z->bed->storage.level(data->volume).stage_m)>.02;
        if (expired && z->bed->river) {
            const double mean=.5*data->volume*(data->vx*data->vx+data->vz*data->vz);
            z->shear=std::max(0.,data->kinetic-mean)*std::min(1.,z->volume/data->volume);
        }
        if (!data || !data->volume || !z->volume || z->detailed() || expired) {
            data.reset();
            z->shape_listed=false;
            continue;
        }
        shaped[kept++]=z;
    }
    shaped.resize(kept);
}

void TiledMacroWater::Domain::clear_shapes() {
    for (auto *z:shaped) {
        z->shape.reset();
        z->shape_listed=false;
    }
    shaped.clear();
}

bool TiledMacroWater::Domain::needs_detail(const TiledPatch &p) const {
    const auto &s=*p.solver;
    // 同一水头在陡槽的相对误差并不小。逐柱同时检查露底、水头、两向流量。
    for (int k=0;k<n*n;++k) {
        auto *z=p.sites[k];
        if (!z || !z->volume) continue;
        const auto &q=s.cells()[k];
        const double h=std::max(0.,z->bed->stage(z->level.stage_m,k)-s.bed()[k].bed_y);
        const double flow=std::hypot(q.hu,q.hv);
        const bool rapid=flow*flow>gravity*q.h*q.h*q.h;
        if (std::abs(h-q.h)>(rapid?.05:.02) || (q.h>.02 && !h)) return true;
        if (q.h>.02 && std::hypot(q.hu-h*z->velocity.vx(),q.hv-h*z->velocity.vz())>
                .05*std::max(flow,.01*q.h)) return true;
    }
    return false;
}

void TiledMacroWater::Domain::release_guard(size_t index,bool settled) {
    auto &p=*guards.at(index);
    if (settled) memory.remember(p);
    preserve(p,settled);
    for (auto *z:p.owners) z->guarded=nullptr;
    guards.erase(guards.begin()+index);
    lakes_dirty=true;
}

void TiledMacroWater::Domain::release_guards() {
    while (!guards.empty()) release_guard(guards.size()-1);
}

void TiledMacroWater::Domain::restore_guard(Grid grid,const std::vector<State> &water) {
    guards.push_back(std::make_unique<TiledPatch>());
    auto &p=*guards.back();
    p.grid=grid;
    const auto &terrain=cache.terrain();
    const DamBedSampler bed(*terrain.bed,*works);
    p.solver=std::make_unique<Solver>(grid,bed);
    p.sites.resize(n*n);
    assign_sites(p);
    p.solver->cells_=water;
    double amount=0,err=0;
    for (int k=0;k<n*n;++k) {
        auto *z=p.sites[k];
        p.land.push_back(z!=nullptr);
        if (z && !z->guarded) {
            if (z->fine) throw std::logic_error("SWE: overlapping protected region");
            z->guarded=&p;
            z->shape.reset();
            include(*z);
            p.owners.push_back(z);
            accumulate_volume(amount,err,z->volume);
        }
    }
    p.solver->audit_.initial_m3=p.solver->audit_.current_m3=amount;
    p.map_supply(terrain);
    p.works=works;
    p.forcing=WaterWorkForcing(*works,grid,p.land);
    bind_edges(p,p.edges,true);
    lakes_dirty=true;
}

void TiledMacroWater::Domain::restrict_guard(TiledPatch &p) {
    for (auto *z:p.owners) {
        z->next=z->available=0.;
        z->velocity={};
    }
    for (int k=0;k<n*n;++k) {
        auto *z=p.sites[k];
        const auto &s=p.solver->cells()[k];
        if (!z || !s.h) continue;
        return_column(z->next,z->available,z->velocity,area*p.solver->sections()[k].stored_depth(s.h),s);
    }
    for (auto *z:p.owners) {
        z->volume=z->next;
        z->level=z->bed->storage.level(z->volume);
    }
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
    const auto project=[&](int origin,const Zone &q) {
        if (q.shape) {
            double v=0.,err=0.;
            const double vx=q.velocity.vx(),vz=q.velocity.vz();
            const auto delta=q.shape->shift(q.volume,vx,vz);
            for (const auto &point:q.shape->points) {
                const int site=origin+point.offset/ratio*n+point.offset%ratio;
                water[site]=q.shape->projected(point,delta);
                accumulate_volume(v,err,area*fine.sections_[site].stored_depth(water[site].h));
            }
            return std::abs(v-q.volume);
        }
        Column columns[count];
        auto *end=columns;
        const auto *datum=q.bed->datum.get();
        const double eta=q.level.stage_m;
        const double factor=datum ? datum->weight(eta) : 0.;
        const double vx=q.velocity.vx(),vz=q.velocity.vz();
        const double floor=q.bed->storage.floor();

        for (int r=0;r<ratio;++r) for (int c=0;c<ratio;++c) {
            const int offset=r*n+c,k=origin+offset;
            if (p.sites[k]!=&q) continue;
            const auto &bed=fine.bed_[k];
            const double y=bed.bed_y;
            const auto dir=datum ? datum->points[r*ratio+c] : ZoneDatum::Point{0,bed.river_tx,bed.river_tz};
            const double local=eta+factor*dir.delta;
            if (y>=local && y>floor+factor*dir.delta) continue;
            const auto &sec=fine.sections_[k];
            const double h=local-y;
            // 给定 V 与 P，统一矢量速度 P/(ρV) 是动能凸泛函的唯一极小点。
            // 弯曲、剪切或水头扰动不能由该极小点表达时走精确子格矩或保护区。
            *end++={k,h,vx,vz,sec.bank_m,sec.hi-sec.lo};
        }
        if (end==columns) throw std::domain_error("SWE: wet zone without columns");
        const double error=balance(columns,end,q.volume,water);
        if (!q.bed->river || !q.shear || !q.compiled) return error;
        // 纵向平均动量不能替代两端的过水流量。由真实端口 Q/A 恢复端面速度头，
        // 水位差在每一段内部等量归还，剩余动量由内柱均分。没有足够能量则保留均速解。
        const auto &river=*q.bed->river;
        const bool x=std::abs(river.tx)>=std::abs(river.tz);
        const double normal=x?vx:vz;
        double flux[2]{},wet[2]{};
        const auto side=[&](int id){
            const int offset=id-origin;
            const int j=x?offset%n:offset/n;
            return j==0?0:j==ratio-1?1:-1;
        };
        for (auto i:q.incident) {
            const auto &f=faces[i];
            if (!f.a || !f.b || f.link->along_x!=x) continue;
            const int k=&q==f.a?f.link->profile.bands().front().a:f.link->profile.bands().front().b;
            const int edge=side(origin+(k/n%ratio)*n+k%ratio);
            if (edge>=0) flux[edge]+=f.q;
        }
        int inner=0;
        for (auto c=columns;c<end;++c) {
            if (c->bank) return error;
            const int edge=side(c->id);
            if (water[c->id].h>0.) {
                if (edge<0) ++inner;
                else wet[edge]+=dx*water[c->id].h;
            }
        }
        if (!inner || (!wet[0] && !wet[1]) || (!wet[0] && flux[0]) || (!wet[1] && flux[1])) return error;
        State proposed[count];
        double delta=0.,cross[2]{};
        for (auto c=columns;c<end;++c) {
            const int edge=side(c->id);
            auto &h=proposed[c-columns].h;
            h=water[c->id].h;
            if (edge<0 || !h) continue;
            const double u=flux[edge]/wet[edge];
            const double shift=.5*(normal*normal-u*u)/gravity;
            if (h+shift<=0.) return error;
            h+=shift;delta+=shift;cross[edge]+=dx*h;
        }
        const double inner_v=q.volume-dx*(cross[0]+cross[1]);
        if (inner_v<=0.) return error;
        const double mean=(q.volume*normal-dx*(flux[0]+flux[1]))/inner_v;
        double extra=0.,transfer=0.;
        for (auto c=columns;c<end;++c) {
            const int edge=side(c->id);
            auto &s=proposed[c-columns];
            const double old=water[c->id].h;
            if (!old) continue;
            if (edge<0) s.h-=delta/inner;
            if (s.h<=0.) return error;
            const double u=edge<0?mean:flux[edge]/cross[edge];
            s.hu=s.h*(x?u:vx);s.hv=s.h*(x?vz:u);
            const double dz=fine.bed_[c->id].bed_y-eta+.5*(old+s.h);
            extra+=area*(.5*s.h*(u-normal)*(u-normal)+gravity*(s.h-old)*dz);
            transfer+=area*(s.h-old);
        }
        if (extra>q.shear || std::abs(transfer)>mass_tolerance*std::max(1.,q.volume)) return error;
        for (auto c=columns;c<end;++c) water[c->id]=proposed[c-columns];
        return error+std::abs(transfer);
    };
    for (int j=0;j<cells;++j) for (int i=0;i<cells;++i) {
        const double x=p.grid.west_m+i*cell_m,z=p.grid.north_m+j*cell_m;
        const int origin=(j*n+i)*ratio;
        const int old=patch ? patch->index(x,z) : -1;
        const auto &block=blocks.at(TileKey::at(x,z));
        const int cell=int((z-block.tile->grid().north_m)/cell_m)*cells+int((x-block.tile->grid().west_m)/cell_m);
        const bool cached=old<0 && p.hot[j*cells+i];
        const auto range=block.tile->zone_range(cell);
        bool pending=false;
        for (int zone=range.first;zone<range.second;++zone) {
            const auto &q=block.zones[zone];
            if (q.volume<=0) continue;
            if (cached) ++transfer.cached_zones;
            if (old<0 && (q.shape || !natural(q))) {
                if (q.shape) ++transfer.exact_zones;
                if (!cached) ++transfer.slope_zones;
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
                    s=terrain.initial_column ? terrain.initial_column(px,pz,native,nullptr) :
                        State{terrain.initial_depth(px,pz,native)};
                }
                accumulate_volume(storage,roundoff,area*fine.sections_[k].stored_depth(s.h));
            }
            transfer.max_error_m3=std::max(transfer.max_error_m3,std::abs(q.volume-storage));
        }
        if (pending) slopes[queued++]={origin,block.zones.data()+range.first,block.zones.data()+range.second,0.};
    }
    if (queued) {
        // 同刻精确水柱与斜坡重建共用互不重叠的 32 m 作业，整批计时并逐区核对库存。
        const auto start=std::chrono::steady_clock::now();
        parallel_ranges(queued>24 ? &pool : nullptr,queued,[&](int begin,int end) {
            for (int k=begin;k<end;++k) {
                auto &job=slopes[k];
                for (auto *q=job.begin;q!=job.end;++q) if (q->volume>0 && (q->shape || !natural(*q)))
                    job.error=std::max(job.error,project(job.origin,*q));
            }
        });
        for (int k=0;k<queued;++k) transfer.max_error_m3=std::max(transfer.max_error_m3,slopes[k].error);
        transfer.slope_ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    }
    double total=0,error=0;
    for (size_t k=0;k<water.size();++k) {
        Solver::check_state(water[k]);
        accumulate_volume(total,error,area*fine.sections_[k].stored_depth(water[k].h));
    }
    fine.audit_.current_m3=fine.audit_.initial_m3=total;
}
} // namespace swe
