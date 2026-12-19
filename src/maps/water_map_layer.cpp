#include "water_map_layer.h"
#include "terrain/dynamic_water_runtime.h"
#include "terrain/island_body_view.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/time.hpp>

using namespace godot;

namespace {
using Layer=WaterMapLayer;
using Clock=std::chrono::steady_clock;
constexpr int n=64, step=512/n;
constexpr double wet=ISLAND_BODY_WET_DEPTH_M;
double elapsed(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
}

// 每个 8 m 样点缓存对应控制体的实床和纵剖面偏移。每区只重读一次水位参数与拉平权重。
struct WaterMapLayer::Bed {
    std::array<double,n*n> y{};
    std::array<float,n*n> delta{};
    std::array<int16_t,n*n> owner;
    std::vector<int> representatives;
    size_t bytes() const { return sizeof(Bed)+representatives.capacity()*sizeof(int); }
};

namespace {
struct Tile {
    double x,z;
    std::shared_ptr<const Layer::Bed> bed;
    std::vector<uint8_t> pixels;
};
struct Result : JobResult {
    uint64_t revision=0;
    std::map<int64_t,Tile> tiles;
    std::vector<Layer::Flow> flows;
    int wet_count=0,partial=0,built=0,reused=0;
    double ms=0;
};

void color(uint8_t *p,double h,bool heat,double coverage=1.) {
    if (heat) {
        int band=0;
        while (band<4 && h>=Layer::depth_edges[band+1]) ++band;
        for (int k=0;k<3;++k) p[k]=uint8_t(Layer::heat_colors[band][k]);
        p[3]=255;
    } else {
        // 浅水偏河青，深水渐向静态湖蓝。深度和岸缘覆盖率连续变化。
        const double f=h/(h+1.5);
        p[0]=uint8_t(58+25*f);
        p[1]=uint8_t(186-44*f);
        p[2]=uint8_t(196+33*f);
        p[3]=uint8_t(239*coverage+.5);
    }
}

void upload(Layer::Page &page,int size,const PackedByteArray &bytes) {
    auto image=Image::create_from_data(size,size,false,Image::FORMAT_RGBA8,bytes);
    if (page.texture.is_valid()) page.texture->update(image);
    else page.texture=ImageTexture::create_from_image(image);
    page.pixels=bytes;
}

std::unique_ptr<JobResult> raster(const Layer::Frame &s,bool heat,
        const std::map<int64_t,std::shared_ptr<const Layer::Bed>> &cache,const std::atomic_bool &stop) {
    auto result=std::make_unique<Result>();
    const auto begin=Clock::now();
    for (const auto key:s->macro.keys()) {
        if (stop.load()) return result;
        const auto id=RiverChunkKey{key.tx,key.tz}.packed();
        auto &tile=result->tiles[id];
        tile.x=key.west();tile.z=key.north();
        const auto x=[&](int k){ return tile.x+step*(k%n)+5.; };
        const auto z=[&](int k){ return tile.z+step*(k/n)+5.; };
        const auto it=cache.find(id);
        if (it!=cache.end()) {
            tile.bed=it->second;
            ++result->reused;
        } else {
            auto b=std::make_shared<Layer::Bed>();
            b->owner.fill(-1);
            std::unordered_map<int,int> zones;
            for (int k=0;k<n*n;++k) {
                if (k%n==0 && stop.load()) return result;
                if (s->index_at(x(k),z(k))>=0) continue;
                const auto q=s->macro.read(x(k),z(k));
                if (!q) continue;
                const auto p=zones.emplace(q->zone,int(zones.size()));
                const int slot=p.first->second;
                b->y[k]=q->bed_m;
                b->delta[k]=float(q->delta);
                b->owner[k]=int16_t(slot);
                if (p.second) b->representatives.push_back(k);
                else if (b->y[k]<b->y[b->representatives[slot]]) b->representatives[slot]=k;
            }
            tile.bed=std::move(b);
            ++result->built;
        }
        const auto &b=*tile.bed;
        std::vector<swe::MacroReading> readings;
        for (int k:b.representatives) {
            const auto q=s->macro.read(x(k),z(k));
            if (!q) return result; // 不提交不完整的跨版本页
            readings.push_back(*q);
        }
        tile.pixels.resize(n*n*4);
        if (heat) {
            // 窗外 8 m 宏观水页两遍扫描：过滤陡坡孤立单像素噪点，保留连续河道、跨块河段与深潭。
            std::array<float,n*n> depths{};
            for (int k=0;k<n*n;++k) {
                const int slot=b.owner[k];
                if (slot<0) continue;
                const double d=readings[slot].stage_at(b.delta[k])-b.y[k];
                if (d>=wet) depths[k]=float(d);
            }
            const auto neighbor_wet=[&](int ix,int iz) -> bool {
                if (ix>=0 && ix<n && iz>=0 && iz<n) {
                    const int j=iz*n+ix;
                    if (b.owner[j]>=0) return depths[j]>=wet;
                    const int f=s->index_at(x(j),z(j));
                    return f>=0 && s->land[f] && s->depth_m[f]>=wet;
                }
                const double wx=tile.x+step*ix+5.,wz=tile.z+step*iz+5.;
                const int f=s->index_at(wx,wz);
                if (f>=0) return s->land[f] && s->depth_m[f]>=wet;
                const auto q=s->macro.read(wx,wz);
                return q && (q->stage_m-q->bed_m)>=wet;
            };
            for (int k=0;k<n*n;++k) {
                if (depths[k]<wet) continue;
                const int ix=k%n,iz=k/n;
                int n4=0,n8=0;
                for (int dz=-1;dz<=1;++dz) for (int dx=-1;dx<=1;++dx) {
                    if (!dx && !dz) continue;
                    if (!neighbor_wet(ix+dx,iz+dz)) continue;
                    ++n8;
                    if (!dx || !dz) ++n4;
                }
                if ((n4==0 && n8==0) || (n8<=1 && depths[k]<.50f)) continue;
                ++result->wet_count;
                color(tile.pixels.data()+4*k,depths[k],true);
                const auto &q=readings[b.owner[k]];
                if (std::hypot(q.vx_m_s,q.vz_m_s)>=Layer::min_speed)
                    result->flows.push_back({float(x(k)),float(z(k)),float(q.vx_m_s),float(q.vz_m_s),depths[k]});
            }
            continue;
        }
        for (int k=0;k<n*n;++k) {
            const int slot=b.owner[k];
            if (slot<0) {
                // 舆图裁掉细窗所占的整块区域，但线性过滤仍需读取裁线内侧的样点。
                // 取内侧第一排真实细格做边缘延拓，避免两层之间夹一条透明缝。
                const int f=s->index_at(x(k),z(k));
                if (f<0) continue;
                int u=f%256,v=f/256;
                if (std::min({u,v,255-u,255-v})>=4) continue;
                if (u<4 || u>251) u=u<4 ? 0 : 255;
                if (v<4 || v>251) v=v<4 ? 0 : 255;
                const double h=s->depth_m[v*256+u];
                if (h>=wet) color(tile.pixels.data()+4*k,h,false,std::min(1.,h/(2*wet)));
                continue;
            }
            const auto &q=readings[slot];
            const double stage=q.stage_at(b.delta[k]);
            const double depth=stage-b.y[k];
            if (depth<wet) continue;
            ++result->wet_count;
            auto *out=tile.pixels.data()+4*k;
            // 仅在相邻水柱有共同湿断面时平滑水头，高岸另一侧不会被插值淹没。
            // 靠近精细窗时沿用同一帧内侧水柱。岸缘按相邻干面和浅水厚度抗锯齿。
            double head=4*stage;
            int weight=4,dry=0;
            const auto tap=[&](int j) {
                double h,y;
                if (b.owner[j]>=0) {
                    y=b.y[j];
                    h=readings[b.owner[j]].stage_at(b.delta[j]);
                } else {
                    const int f=s->index_at(x(j),z(j));
                    if (f<0 || !s->land[f]) {++dry;return;}
                    y=s->bed_y[f];
                    h=y+s->depth_m[f];
                }
                if (h-y<wet) {++dry;return;}
                if (std::min(h,stage)-std::max(y,b.y[k])>=wet) {head+=h;++weight;}
            };
            if (k%n) tap(k-1);
            if (k%n+1<n) tap(k+1);
            if (k>=n) tap(k-n);
            if (k<n*(n-1)) tap(k+n);
            const double h=head/weight-b.y[k];
            const double coverage=(1.-dry/8.)*std::min(1.,h/(2*wet));
            color(out,h,false,coverage);
            result->partial+=out[3]<239;
        }
    }
    result->revision=s->revision;
    result->ms=elapsed(begin);
    return result;
}
} // namespace

WaterMapLayer::~WaterMapLayer() { suspend(); }

void WaterMapLayer::suspend() {
    if (cancel) cancel->store(true);
    if (jobs) jobs->cancel_kind(JobKind::WATERSHED);
    cancel.reset();
    source.reset();
    force=true;
}

void WaterMapLayer::clear() {
    suspend();
    jobs.reset();
    macro.clear();
    beds.clear();
    fine={};
    flows.clear();
    revision=window=bed=works=last_usec=refreshes=completed=0;
    newly_wet=newly_dry=macro_changes=builds=reuses=bed_bytes=0;
    wet_fine=wet_macro=partial=0;
    worker_ms=first_ms=peak_ms=main_ms=max_main_ms=0;
}

bool WaterMapLayer::refresh(const Frame &frame) {
    if (!frame || !frame->error.empty()) {
        if (!revision) return false;
        clear();
        return true;
    }
    const auto begin=Clock::now();
    const auto &s=*frame;
    const auto now=Time::get_singleton()->get_ticks_usec();
    const bool geometry=window!=s.window_id || bed!=s.bed_version;
    const bool changed=force || geometry || works!=s.works_revision;
    bool updated=false;
    if (!jobs) {
        jobs=std::make_unique<JobPool>();
        jobs->start(1,true);
    }
    std::vector<JobPool::Done> done;
    jobs->collect(JobKind::WATERSHED,done);
    for (auto &job:done) {
        auto &out=static_cast<Result &>(*job.result);
        if (changed || !cancel || job.key!=JobPool::key(JobKind::WATERSHED,refreshes)) continue;
        cancel.reset();
        if (out.revision!=revision) {force=true;continue;}
        auto last=std::move(macro);
        macro.clear();
        beds.clear();
        bed_bytes=0;
        for (const auto &[id,t]:out.tiles) {
            auto &page=macro[id];
            auto old=last.find(id);
            if (old!=last.end()) page=std::move(old->second);
            page.x=t.x;page.z=t.z;
            if (!page.pixels.is_empty()) {
                const auto *prior=page.pixels.ptr();
                for (int k=0;k<n*n;++k)
                    macro_changes+=t.bed->owner[k]>=0 && std::memcmp(prior+4*k,t.pixels.data()+4*k,4)!=0;
            }
            PackedByteArray bytes;
            bytes.resize(n*n*4);
            std::copy(t.pixels.begin(),t.pixels.end(),bytes.ptrw());
            upload(page,n,bytes);
            beds.emplace(id,t.bed);
            bed_bytes+=t.bed->bytes();
        }
        wet_macro=out.wet_count;
        partial=out.partial;
        flows=std::move(out.flows);
        worker_ms=out.ms;
        if (!completed) first_ms=worker_ms;
        peak_ms=std::max(peak_ms,worker_ms);
        builds+=out.built;
        reuses+=out.reused;
        completed=revision;
        updated=true;
    }
    if (changed || (!cancel && s.revision!=revision && now-last_usec>=uint64_t(interval_s*1.e6))) {
        if (cancel) cancel->store(true);
        if (geometry) {
            // 同一地形版本下只有新旧精细窗相交的宏页需要重取分区归属。
            for (auto it=beds.begin();it!=beds.end();) {
                const auto &p=macro.at(it->first);
                const auto overlaps=[&](double x,double z) {
                    return p.x+512>x && p.x<x+512 && p.z+512>z && p.z<z+512;
                };
                if (bed!=s.bed_version || works!=s.works_revision ||
                    overlaps(fine.x,fine.z) || overlaps(s.grid.west_m,s.grid.north_m))
                    it=beds.erase(it);
                else ++it;
            }
            flows.clear();
        }
        const bool heat=style==Style::Depth;
        PackedByteArray bytes;
        bytes.resize(256*256*4);
        bytes.fill(0);
        auto *pixels=bytes.ptrw();
        const auto *old=!geometry && !fine.pixels.is_empty() ? fine.pixels.ptr() : nullptr;
        wet_fine=0;
        for (int k=0;k<256*256;++k) {
            const double h=s.depth_m[k];
            const bool water=s.land[k] && h>=wet;
            if (water) {
                ++wet_fine;
                color(pixels+4*k,h,heat,heat?1.:std::min(1.,h/(2*wet)));
            }
            if (old) {
                newly_wet+=!old[4*k+3] && water;
                newly_dry+=old[4*k+3] && !water;
            }
        }
        fine.x=s.grid.west_m;fine.z=s.grid.north_m;
        upload(fine,256,bytes);
        source=frame;
        revision=s.revision;
        window=s.window_id;bed=s.bed_version;works=s.works_revision;
        last_usec=now;
        ++refreshes;
        force=false;
        cancel=std::make_shared<std::atomic_bool>(false);
        jobs->submit(JobPool::key(JobKind::WATERSHED,refreshes),0.,
            [frame,heat,cache=beds,stop=cancel](){return raster(frame,heat,cache,*stop);});
        updated=true;
    }
    if (updated) {
        main_ms=elapsed(begin);
        max_main_ms=std::max(main_ms,max_main_ms);
    }
    return updated;
}

Dictionary WaterMapLayer::stats() const {
    Dictionary d;
    d["refreshes"]=int64_t(refreshes);
    d["covered_tiles"]=int64_t(macro.size());
    d["dynamic_revision"]=int64_t(completed);
    d["fine_revision"]=int64_t(revision);
    d["window_id"]=int64_t(window);
    d["bed_version"]=int64_t(bed);
    d["works_revision"]=int64_t(works);
    d["fine_wet_cells"]=wet_fine;
    d["macro_wet_cells"]=wet_macro;
    d["wet_transitions"]=int64_t(newly_wet);
    d["dry_transitions"]=int64_t(newly_dry);
    d["macro_changed_pixels"]=int64_t(macro_changes);
    d["macro_partial_pixels"]=partial;
    d["macro_page_side"]=n;
    d["bed_cache_bytes"]=int64_t(bed_bytes);
    d["pixel_bytes"]=int64_t(macro.size()*n*n*4+fine.pixels.size());
    d["flow_bytes"]=int64_t(flows.capacity()*sizeof(Flow));
    d["bed_builds"]=int64_t(builds);
    d["bed_reuses"]=int64_t(reuses);
    d["macro_pending"]=bool(cancel);
    d["macro_first_ms"]=first_ms;
    d["macro_last_ms"]=worker_ms;
    d["macro_peak_ms"]=peak_ms;
    d["main_last_ms"]=main_ms;
    d["main_peak_ms"]=max_main_ms;
    d["min_interval_s"]=interval_s;
    return d;
}
