// 只读、无引擎的水动力基准。所有计时均在这里，核心验收不依赖机器速度。
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <intrin.h>
#else
#include <sys/resource.h>
#include <unistd.h>
#endif
#include "generation/py_format.h"
#include "terrain/swe_parallel.h"
#include "terrain/island_bed_sampler.h"
#include "terrain/macro_water.h"
#include "skyisle/island/island_body_3d.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <tuple>
#include <map>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace {
using namespace swe;
using skyisle::Json;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;
const fs::path root = fs::u8path(ZHOUZHU_SOURCE_DIR);
const fs::path output = root / "build/swe-a4-verification";
const fs::path source = root / "build/island-body-6068-hydro1/game/groups/6068/watershed/island-1.zib";
constexpr int side = 256, warm = 4, measured = 80;
constexpr double dx = 2.0, span = side*dx, limit_s = 0.25;
const MacroRect patch{1,1,16,16};

double seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now()-start).count();
}
void require(bool ok, const std::string &msg) { if (!ok) throw std::runtime_error(msg); }
std::string read(const fs::path &path) {
    std::ifstream f(path,std::ios::binary);
    require(f.good(), "cannot read "+path.u8string());
    return {std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>()};
}
void write(const fs::path &path, const std::string &text) {
    std::ofstream f(path,std::ios::binary);
    f << text << '\n';
    f.close();
    require(f.good(),"cannot write "+path.u8string());
}

struct Memory { uint64_t rss, peak; };
Memory memory() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS p{};
    require(GetProcessMemoryInfo(GetCurrentProcess(),&p,sizeof(p))!=0,"working set unavailable");
    return {p.WorkingSetSize,p.PeakWorkingSetSize};
#else
    rusage r{};
    getrusage(RUSAGE_SELF,&r);
    long pages = 0, resident = 0;
    std::ifstream("/proc/self/statm") >> pages >> resident;
    return {uint64_t(resident)*uint64_t(sysconf(_SC_PAGESIZE)),uint64_t(r.ru_maxrss)*1024};
#endif
}

std::string hex(uint64_t v) {
    std::ostringstream os;
    os << std::hex << std::setfill('0') << std::setw(16) << v;
    return os.str();
}

struct Hash {
    uint64_t bits = 14695981039346656037ULL;
    void add(double x) {
        uint64_t word;
        std::memcpy(&word,&x,sizeof(word));
        bits = (bits ^ word) * 1099511628211ULL;
    }
    void add(const Solver &s) {
        for (const auto &q : s.cells()) { add(q.h); add(q.hu); add(q.hv); }
    }
};

void verify(const Audit &a) {
    require(!a.negative_depth_events && !a.nan_inf_events && a.clamped_volume_m3 == 0.0 &&
            a.residual_m3() <= 1.e-8*std::max(1.0,a.initial_m3+a.injected_m3+a.out_m3()),"water audit failed");
}

struct Timings {
    std::vector<double> ms;
    double simulated = 0.0, wall = 0.0, worst = 0.0;
    size_t realtime = 0;
    void add(double elapsed, double dt) {
        ms.push_back(elapsed*1000);
        simulated += dt;
        wall += elapsed;
        if (elapsed <= dt) ++realtime;
        worst = std::max(worst,elapsed/dt);
    }
    Json result() const {
        auto sorted=ms;
        std::sort(sorted.begin(),sorted.end());
        auto percentile=[&](double p){return sorted[size_t(std::ceil(p*sorted.size()))-1];};
        Json j=Json::obj();
        j.set("steps",ms.size());
        j.set("p50_ms",percentile(0.5));
        j.set("p95_ms",percentile(0.95));
        j.set("max_ms",sorted.back());
        j.set("wall_s",wall);
        j.set("hydro_s",simulated);
        j.set("mean_dt_s",simulated/ms.size());
        j.set("hydro_s_per_wall_s",simulated/wall);
        j.set("realtime_steps",realtime);
        j.set("slowest_step_rate",1.0/worst);
        return j;
    }
};

struct WetBed : DynamicBedSampler {
    uint64_t terrain_version() const override { return 1; }
    DynamicBedSample sample(double x,double z) const override {
        DynamicBedSample b;
        b.valid_land = true;
        b.bed_y = 0.20*std::sin(x/47.0)*std::cos(z/53.0) + 0.12*std::sin((x+z)/28.0);
        b.manning_n = 0.035;
        return b;
    }
};

struct Window {
    double west, north, level;
    Grid grid(bool coupled) const {
        const double margin = coupled ? 32.0 : 0.0;
        const int n = coupled ? 18 : side;
        return {n,n,coupled ? 32.0 : dx,west-margin,north-margin};
    }
};

// 按所有入湖河段末站的多年平均流量排序，仅用于选取地形位置。
// 初始面使用受水湖的天然溢槛高程。试验外源不使用累计河站流量。
Window mouth(const IslandBedSampler &bed) {
    const auto &b = bed.body();
    const skyisle::island::ContinuousReach *best = nullptr;
    for (const auto &r : b.reaches) if (r.into_lake >= 0 && !r.stations.empty() &&
            (!best || r.stations.back().q_mean_m3s > best->stations.back().q_mean_m3s)) best = &r;
    require(best != nullptr,"no river inlet");
    const auto &s = best->stations.back();
    return {std::floor(s.x/dx)*dx-span/2, std::floor(s.z/dx)*dx-span/2, b.lakes.at(best->into_lake).spill_m};
}

struct Pulse {
    Source fine;
    std::vector<swe::WaterPoint> macro;
    explicit Pulse(Window w) {
        // 8 m × 8 m 的受控脉冲，16 格等面积分摊，总流量随物理时间作三角波。
        for (int z = side/2-2; z < side/2+2; ++z) for (int x = side/2-2; x < side/2+2; ++x) {
            fine.cells.push_back({x,z});
            macro.push_back({w.west+dx*(x+0.5),w.north+dx*(z+0.5),0.0});
        }
    }
    void set(double t) {
        fine.flow_m3s = 24.0*(1.0-std::abs(std::fmod(t,6.0)-3.0)/3.0);
        for (auto &p : macro) p.flow_m3s = fine.flow_m3s/macro.size();
    }
};

struct Run {
    std::unique_ptr<Solver> single;
    std::unique_ptr<MacroWater> coarse;
    Pulse pulse;
    std::vector<Source> sources;
    JobPool *pool;
    Run(const DynamicBedSampler &bed,Window w,bool coupled,JobPool *jobs)
        : pulse(w),sources{pulse.fine},pool(jobs) {
        if (coupled) {
            coarse=std::make_unique<MacroWater>(HydraulicTable(bed,w.grid(true),pool),w.level);
            coarse->activate(patch);
        } else {
            single=std::make_unique<Solver>(w.grid(false),bed,[w](double,double,const DynamicBedSample &b){
                return State{std::max(0.0,w.level-b.bed_y)};
            });
        }
        require(active().cells().size()==65536,"fine grid size");
    }
    const Solver &active() const {return single ? *single : *coarse->fine();}
    const Audit &audit() const {return single ? single->audit() : coarse->audit();}
    double step(double limit = limit_s) {
        pulse.set(audit().elapsed_s);
        sources[0].flow_m3s = pulse.fine.flow_m3s;
        return single ? single->step(limit,sources,nullptr,pool) : coarse->step(limit,pulse.macro,pool);
    }
    std::string hash() const {
        Hash h;
        h.add(active());
        if (coarse) {
            for (double v : coarse->volumes()) h.add(v);
            for (double q : coarse->flows()) h.add(q);
        }
        return hex(h.bits);
    }
};

Json measure(const DynamicBedSampler &bed,Window w,bool coupled,int threads) {
    JobPool jobs;
    if (threads>1) jobs.start(threads);
    Run run(bed,w,coupled,threads>1?&jobs:nullptr);
    const auto ready = memory();
    size_t wet = 0;
    for (const auto &q : run.active().cells()) wet += q.h>0;
    for (int i = 0; i < warm; ++i) { run.step(); verify(run.audit()); }
    const auto first = run.active().audit().steps;
    Timings stats;
    double max_residual = 0.0;
    for (int i = 0; i < measured; ++i) {
        const auto start=Clock::now();
        const double dt=run.step();
        stats.add(seconds(start),dt);
        const auto &a = run.audit();
        verify(a);
        max_residual=std::max(max_residual,a.residual_m3()/std::max(1.0,a.initial_m3+a.injected_m3+a.out_m3()));
    }
    const auto mem=memory();
    const auto substeps=run.active().audit().steps-first;
    auto j=stats.result();
    j.set("threads",threads);
    j.set("completed_pool_jobs",jobs.get_ran());
    j.set("negative_depth_events",run.audit().negative_depth_events);
    j.set("nan_inf_events",run.audit().nan_inf_events);
    j.set("clamped_volume_m3",run.audit().clamped_volume_m3);
    j.set("coupled",coupled);
    j.set("x0",w.west); j.set("z0",w.north); j.set("initial_stage_m",w.level);
    j.set("cells",side*side);
    j.set("wet_initial",wet);
    j.set("fine_steps",substeps);
    j.set("mean_cfl_dt_s",stats.simulated/substeps);
    j.set("ms_per_fine_step",stats.wall*1000/substeps);
    j.set("setup_rss_bytes",ready.rss); j.set("rss_bytes",mem.rss); j.set("peak_bytes",mem.peak);
    j.set("max_normalized_residual",max_residual);
    j.set("hash",run.hash());
    j.set("injected_m3",run.audit().injected_m3);
    j.set("current_m3",run.audit().current_m3);
    return j;
}

Json sample(bool island,bool coupled,int threads) {
    std::unique_ptr<IslandBedSampler> terrain;
    if (island) terrain=std::make_unique<IslandBedSampler>(read(source),6068,1);
    auto j=island ? measure(*terrain,mouth(*terrain),coupled,threads) :
                    measure(WetBed{},Window{0,0,1.0},coupled,threads);
    j.set("case", island ? "inlet" : "wet");
    if (island) j.set("terrain_version",hex(terrain->terrain_version()));
    char line[512];
    std::snprintf(line,sizeof(line),"%-7s %-8s %2d p50=%.4f p95=%.4f max=%.4f ms cfl_dt=%.6f rate=%.3f peak=%.2f MiB hash=%s\n",
        island?"inlet":"wet",coupled?"coupled":"solver",threads,j.at("p50_ms").as_num(),j.at("p95_ms").as_num(),
        j.at("max_ms").as_num(),j.at("mean_cfl_dt_s").as_num(),j.at("hydro_s_per_wall_s").as_num(),
        j.at("peak_bytes").as_num()/1048576.0,j.at("hash").as_str().c_str());
    j.set("line",line);
    return j;
}

struct Selection {
    std::map<std::string,Window> blocks;
    size_t touching = 0, probes = 0, land = 0, inland = 0;
    double low_rms = std::numeric_limits<double>::infinity(), shore_fraction = 0.0;
};

// 64 m 探针仅用于选块和面积外推。真正建表仍逐个求值全部 65,536 个 2 m 格。
Selection select_blocks(const IslandBedSampler &bed) {
    const auto &b=bed.body();
    Selection result;
    result.blocks["inlet"]=mouth(bed);
    const skyisle::island::ContinuousLake *outlet=nullptr;
    for (const auto &lake : b.lakes) if (lake.out_reach>=0 &&
            (!outlet || lake.mean_inflow_m3s>outlet->mean_inflow_m3s)) outlet=&lake;
    require(outlet!=nullptr,"no lake outlet");
    result.blocks["outlet"]={dx*std::floor(outlet->outlet_x/dx)-span/2,
                             dx*std::floor(outlet->outlet_z/dx)-span/2,outlet->spill_m};
    int imbalance = 65;
    const int west=int(std::floor(b.x0_m/span)), north=int(std::floor(b.z0_m/span));
    const int east=int(std::ceil((b.x0_m+(b.cols-1)*b.spacing_m)/span));
    const int south=int(std::ceil((b.z0_m+(b.rows-1)*b.spacing_m)/span));
    for (int j=north; j<south; ++j) for (int i=west; i<east; ++i) {
        Window w{i*span,j*span,0.0};
        int count=0;
        bool feature=false;
        double slopes=0.0;
        for (int r=0; r<8; ++r) for (int c=0; c<8; ++c) {
            const auto sf=b.sample_surface(w.west+(c+0.5)*64,w.north+(r+0.5)*64);
            ++result.probes;
            if (!sf.land) continue;
            ++count;
            slopes += sf.slope_deg*sf.slope_deg;
            feature |= sf.reach_id>=0 || sf.lake_id>=0 || sf.zone!=0;
        }
        if (!count) continue;
        ++result.touching;
        result.land+=count;
        result.inland+=count==64;
        if (count==64 && !feature && std::sqrt(slopes/64.0)<result.low_rms) {
            result.low_rms=std::sqrt(slopes/64.0);
            result.blocks["upland"]=w;
        }
        if (count<64 && std::abs(count-32)<imbalance) {
            imbalance=std::abs(count-32);
            result.shore_fraction=count/64.0;
            result.blocks["coast"]=w;
        }
    }
    require(result.blocks.size()==4,"missing representative terrain class");
    return result;
}

double quantile(std::vector<double> values,double p) {
    std::sort(values.begin(),values.end());
    return values.at(size_t(std::ceil(p*values.size()))-1);
}

// 清空表和岛体分页缓存再建。输入字节已在内存，解析索引另记耗时。
Json table_case(const std::string &name,Window w,int threads) {
    const auto bytes=read(source);
    JobPool jobs;
    if (threads>1) jobs.start(threads);
    std::vector<double> cold, parse, hot;
    std::optional<HydraulicTable> cached;
    size_t grid_reads=0,lake_reads=0;
    for (int trial=0; trial<3; ++trial) {
        cached.reset();
        const auto started=Clock::now();
        const IslandBedSampler bed(bytes,6068,1);
        parse.push_back(seconds(started)*1000);
        const auto start=Clock::now();
        cached.emplace(bed,Grid{16,16,32.0,w.west,w.north},threads>1?&jobs:nullptr);
        cold.push_back(seconds(start)*1000);
        grid_reads=bed.body().page_stats().grid_reads;
        lake_reads=bed.body().page_stats().lake_reads;
    }
    const auto &t=*cached;
    const auto mem=memory();
    size_t land=0;
    for (const auto &p : t.sites()) land+=p.bed.holds_water();
    require(t.stats().sampled_sites==65536 && t.stats().uniform_patches==0 && land>0,"bad real terrain table");
    double checksum=0.0;
    int curves=0,profiles=0;
    for (int pass=0; pass<64; ++pass) {
        const double h=0.1+0.02*pass;
        const auto start=Clock::now();
        for (const auto &cell : t.cells()) {
            if (!cell.storage.empty()) {
                const double v=cell.storage.volume(cell.storage.floor()+h);
                const double stage=cell.storage.stage(v);
                checksum += v+stage+cell.storage.surface(stage);
                ++curves;
            }
            for (auto face : {&cell.east,&cell.south}) if (!face->bands().empty()) {
                const auto q=face->at(face->sill()+h);
                checksum += q.area_m2+q.radius_m+q.manning_n;
                ++profiles;
            }
        }
        hot.push_back(seconds(start)*1.e6);
    }
    require(std::isfinite(checksum),"nonfinite table probe");
    Json j=Json::obj();
    j.set("case",name); j.set("x0",w.west); j.set("z0",w.north); j.set("threads",threads);
    j.set("cold_ms",Json::arr_of(cold)); j.set("parse_ms",Json::arr_of(parse));
    j.set("cold_median_ms",quantile(cold,0.5)); j.set("hot_median_us",quantile(hot,0.5));
    j.set("hot_p95_us",quantile(hot,0.95)); j.set("hot_passes",hot.size());
    j.set("curve_triplets_per_pass",curves/64); j.set("profiles_per_pass",profiles/64);
    j.set("land_sites",land); j.set("samples",t.stats().sampled_sites);
    j.set("uniform_patches",t.stats().uniform_patches); j.set("refined_cells",t.stats().refined_cells);
    j.set("zones",t.zones().size()); j.set("links",t.links().size());
    j.set("grid_pages",grid_reads); j.set("lake_pages",lake_reads);
    j.set("resident_bytes",t.resident_bytes()); j.set("rss_bytes",mem.rss); j.set("peak_bytes",mem.peak);
    Hash h; h.add(checksum); h.add(double(t.links().size())); h.add(double(t.zones().size()));
    for (const auto &cell : t.cells()) for (const auto &level : cell.storage.levels()) {
        h.add(level.y); h.add(level.area); h.add(level.volume);
    }
    j.set("hash",hex(h.bits));
    char line[512];
    std::snprintf(line,sizeof(line),"%-7s %2d cold=%.3f ms hot=%.3f us sites=%zu zones=%zu links=%zu "
                  "owned=%.2f peak=%.2f MiB\n",name.c_str(),threads,quantile(cold,0.5),quantile(hot,0.5),
                  land,t.zones().size(),t.links().size(),t.resident_bytes()/1048576.0,mem.peak/1048576.0);
    j.set("line",line);
    return j;
}

Json size_projection(const Selection &s, size_t smallest,size_t largest) {
    Json j=Json::obj();
    const double area=s.land*64.0*64.0;
    const auto min_blocks=size_t(std::ceil(area/(span*span)));
    j.set("area_probe_m2",area); j.set("probe_count",s.probes);
    j.set("blocks_area_only",min_blocks); j.set("blocks_with_land_probe",s.touching);
    j.set("fully_inland_probes",s.inland);
    j.set("upland_probe_rms_slope_deg",s.low_rms); j.set("coast_probe_land_fraction",s.shore_fraction);
    j.set("min_observed_bytes",smallest); j.set("max_observed_bytes",largest);
    j.set("four_cached_bytes_low",4*smallest); j.set("four_cached_bytes_high",4*largest);
    j.set("all_touching_bytes_low",s.touching*smallest); j.set("all_touching_bytes_high",s.touching*largest);
    j.set("basis","64 m occupancy estimate and observed capacity range, not a guaranteed upper bound. Excludes allocator overhead, ZIB pages and live solvers.");
    std::printf("Island estimate %.3f km2, %zu area equivalents, %zu sampled blocks, %.2f..%.2f GiB tables\n",
                area/1.e6,min_blocks,s.touching,s.touching*smallest/1073741824.0,s.touching*largest/1073741824.0);
    return j;
}

// 固定两秒的现实时间预算。达到目标后等待到期；算不完也必须完成在途步，
// 超出的时间留在分母中。多区以共同完成的时间计，绝不把各区秒数相加。
template<class Tick>
Json rate(const char *mode,int areas,int target,Tick tick) {
    constexpr double budget = 2.0;
    const double goal=budget*target;
    double done=0.0, max_cost=0.0;
    size_t steps=0;
    const auto start=Clock::now();
    while (done+1.e-10 < goal && seconds(start)<budget) {
        const auto begin=Clock::now();
        const double dt=tick(std::min(limit_s,goal-done));
        require(dt>0 && done+dt>done && dt<=limit_s,"invalid accepted time");
        done+=dt;
        max_cost=std::max(max_cost,seconds(begin));
        ++steps;
    }
    const double active=seconds(start);
    if (active<budget) std::this_thread::sleep_until(start+std::chrono::seconds(2));
    const double wall=seconds(start);
    Json j=Json::obj();
    j.set("mode",mode); j.set("areas",areas); j.set("target",target); j.set("wall_s",wall);
    j.set("busy_s",active); j.set("hydro_s",done); j.set("rate",done/wall); j.set("steps",steps);
    j.set("max_tick_ms",max_cost*1000.0); j.set("met",done+1.e-10>=goal && active<=budget);
    std::printf("  %-12s %d zones target=%3d achieved=%8.3f busy=%6.3fs ticks=%zu\n",
                mode,areas,target,done/wall,active,steps);
    return j;
}

Json rates(const IslandBedSampler &bed,Window inlet,int total_threads) {
    Json rows=Json::arr();
    const int targets[]={1,5,10,36,100};
    {
        // 3×2 个实岛块，统一水平初态和同等总流量的人工洪峰。域内不覆盖精细区。
        Grid g{48,32,32.0,inlet.west-span,inlet.north-span/2};
        JobPool build;
        build.start(total_threads);
        const HydraulicTable table(bed,g,&build);
        build.stop();
        std::printf("Macro representative: %d x %d cells, %zu zones %zu links\n",
                    g.columns,g.rows,table.zones().size(),table.links().size());
        for (int target : targets) {
            MacroWater m(table,inlet.level);
            Pulse pulse(inlet);
            auto tick=[&](double max_dt) {
                pulse.set(m.audit().elapsed_s);
                const double dt=m.step(max_dt,pulse.macro);
                verify(m.audit());
                return dt;
            };
            for (int k=0;k<warm;++k) tick(limit_s);
            auto r=rate("macro-inlet",0,target,tick);
            r.set("cells",g.columns*g.rows);
            r.set("zones",table.zones().size()); r.set("links",table.links().size());
            r.set("resident_bytes",table.resident_bytes());
            r.set("residual_m3",m.audit().residual_m3());
            rows.push(std::move(r));
        }
    }
    // 每个区域有独立库存和边界缓冲。总计算并发预算相同，外层和内层均用 JobPool。
    for (int group : {0,1,2,4}) {
        const bool real=group==0;
        const int n=std::max(1,group);
        const int lanes=std::max(1,total_threads/n);
        const WetBed wet;
        const DynamicBedSampler &terrain=real ? static_cast<const DynamicBedSampler&>(bed) : wet;
        const Window w=real ? inlet : Window{0,0,1};
        JobPool outer;
        if (n>1) outer.start(n);
        std::vector<JobPool> pools(n);
        if (lanes>1) for (auto &p : pools) p.start(lanes);
        for (int target : targets) {
            std::vector<std::unique_ptr<Run>> instances;
            for (int i=0;i<n;++i)
                instances.emplace_back(std::make_unique<Run>(terrain,w,true,lanes>1?&pools[i]:nullptr));
            std::vector<double> intervals(n);
            auto tick=[&](double max_dt) {
                parallel_ranges(n>1?&outer:nullptr,n,[&](int first,int end) {
                    for (int i=first;i<end;++i) {
                        intervals[i]=instances[i]->step(max_dt);
                        verify(instances[i]->audit());
                    }
                });
                for (double dt:intervals) require(dt==intervals[0],"synchronized zones diverged");
                return intervals[0];
            };
            for (int k=0;k<warm;++k) tick(limit_s);
            const auto first=instances.front()->active().audit().steps;
            auto r=rate(real?"inlet":"wet",n,target,tick);
            const auto hash=instances.front()->hash();
            for (const auto &instance:instances) require(instance->hash()==hash,"concurrent state mismatch");
            r.set("threads_per_area",lanes);
            r.set("fine_steps_per_area",instances.front()->active().audit().steps-first);
            r.set("hash",hash);
            r.set("rss_bytes",memory().rss);
            r.set("residual_m3",instances.front()->audit().residual_m3());
            rows.push(std::move(r));
        }
    }
    return rows;
}

Json repeat() {
    Json rows=Json::arr();
    std::string reference;
    for (int threads : {1,2,4}) {
        JobPool jobs;
        if (threads>1) jobs.start(threads);
        for (int k=0;k<3;++k) {
            Run trial(WetBed{},Window{0,0,1},true,threads>1?&jobs:nullptr);
            for (int i=0;i<4;++i) { trial.step(); verify(trial.audit()); }
            const auto hash=trial.hash();
            if (reference.empty()) reference=hash;
            require(reference==hash,"repeat run drift");
            Json r=Json::obj();
            r.set("threads",threads); r.set("repeat",k+1); r.set("hash",hash);
            rows.push(std::move(r));
        }
    }
    std::printf("Repeated 512 m coupled states: 1/2/4 x 3 hash=%s\n",reference.c_str());
    return rows;
}

Json environment() {
    Json j=Json::obj();
    j.set("logical_cpus",std::thread::hardware_concurrency());
#ifdef _WIN32
    int regs[4]{};
    char brand[49]{};
    __cpuid(regs,int(0x80000000u));
    if (unsigned(regs[0])>=0x80000004u) for (int i=0;i<3;++i) {
        __cpuid(regs,int(0x80000002u+i));
        std::memcpy(brand+16*i,regs,16);
    }
    j.set("cpu",std::string(brand));
    MEMORYSTATUSEX m{};
    m.dwLength=sizeof(m);
    require(GlobalMemoryStatusEx(&m)!=0,"physical memory unavailable");
    j.set("ram_bytes",m.ullTotalPhys);
    j.set("compiler_msvc",_MSC_FULL_VER);
    j.set("memory_metric","WorkingSetSize / PeakWorkingSetSize, fresh process per table or step case");
#else
    j.set("memory_metric","process lifetime peak RSS, Linux");
#endif
    return j;
}

struct Record {
    std::string line, hash, json;
    size_t bytes;
};

Record record(const Json &j) {
    return {j.at("line").as_str(), j.at("hash").as_str(),pyfmt::json_dumps(j,2),
            j.has("resident_bytes") ? size_t(j.at("resident_bytes").as_int()) : 0};
}

Json one(const std::string &name,int mode,int threads,Window w) {
    if (mode==2) return table_case(name,w,threads);
    return sample(name=="inlet",mode==1,threads);
}

// 每份峰值从独立新进程开始累计，避免前面的岛体查询或活跃区留下峰值。
Record isolated(const std::string &name,int mode,int threads,Window w = {}) {
#ifdef _WIN32
    const auto path=output/"worker-result.txt";
    std::wstring exe(32768,L'\0');
    const auto length=GetModuleFileNameW(nullptr,exe.data(),DWORD(exe.size()));
    require(length && length<exe.size(),"missing executable path");
    exe.resize(length);
    std::wstring args=L"\""+exe+L"\" --worker "+std::wstring(name.begin(),name.end())+L" "+
        std::to_wstring(mode)+L" "+std::to_wstring(threads)+L" "+std::to_wstring(w.west)+L" "+std::to_wstring(w.north);
    STARTUPINFOW si{};
    si.cb=sizeof(si);
    PROCESS_INFORMATION pi{};
    require(CreateProcessW(exe.c_str(),args.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi)!=0,
            "benchmark child creation failed");
    CloseHandle(pi.hThread);
    DWORD status=1;
    const bool ok=WaitForSingleObject(pi.hProcess,INFINITE)==WAIT_OBJECT_0 && GetExitCodeProcess(pi.hProcess,&status);
    CloseHandle(pi.hProcess);
    require(ok && status==0,"worker failed: "+name+" (see worker-error.txt)");
    std::ifstream in(path,std::ios::binary);
    Record r{};
    in >> r.hash >> r.bytes;
    in.ignore(std::numeric_limits<std::streamsize>::max(),'\n');
    std::getline(in,r.line);
    r.line+='\n';
    r.json.assign(std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>());
    require(!r.hash.empty() && !r.json.empty(),"incomplete worker response");
    return r;
#else
    return record(one(name,mode,threads,w));
#endif
}

struct List {
    std::string body;
    void append(const std::string &json) {
        if (!body.empty()) body+=",\n";
        body+=json;
    }
    std::string dump() const { return "[\n"+body+"\n]"; }
};

void benchmark() {
    const auto machine=environment();
    std::cout<<pyfmt::json_dumps(machine,2)<<'\n';
    const int concurrency=std::min(8,std::max(1,int(std::thread::hardware_concurrency())));
    const IslandBedSampler bed(read(source),6068,1);
    const auto layout=select_blocks(bed);
    const auto inlet=layout.blocks.at("inlet");
    List steps,tables,original,reuse;
    for (const std::string name : {"wet","inlet"}) for (int mode : {0,1}) {
        const auto key=name+(mode?"-coupled":"-solver");
        std::string expected;
        for (int threads : {1,2,4,8}) {
            if (threads>concurrency) continue;
            const auto r=isolated(name,mode,threads);
            std::cout<<r.line<<std::flush;
            if (expected.empty()) expected=r.hash;
            require(expected==r.hash,"step state mismatch: "+key);
            steps.append(r.json);
        }
        // 可选的本机 A3 实测文件只作前后对照，缺失时保持空数组。
        for (std::string tag : {"a3","reuse"}) {
            const auto path=output/(tag+"-"+key+".json");
            if (!fs::exists(path)) continue;
            const auto data=read(path);
            require(data.find("\"hash\": \""+expected+"\"")!=std::string::npos,"reference state mismatch: "+key);
            (tag=="a3"?original:reuse).append(data);
        }
    }
    size_t smallest=SIZE_MAX,largest=0;
    for (const auto &entry : layout.blocks) {
        std::string expected;
        for (int threads : {1,2,4,8}) {
            if (threads>concurrency) continue;
            const auto r=isolated(entry.first,2,threads,entry.second);
            std::cout<<r.line<<std::flush;
            if (expected.empty()) expected=r.hash;
            require(expected==r.hash,"table mismatch: "+entry.first);
            smallest=std::min(smallest,r.bytes);
            largest=std::max(largest,r.bytes);
            tables.append(r.json);
        }
    }
    Json meta=Json::obj();
    meta.set("machine",machine);
    meta.set("terrain_version",hex(bed.terrain_version()));
    meta.set("source",source.lexically_relative(root).generic_u8string());
    meta.set("selection","64 m survey: lowest RMS slope feature-free inland tile, coast nearest 50% land. Highest mean flow incoming reach and highest mean inflow lake with an outlet. Centered on 2 m lattice.");
    meta.set("bed","ZIB sampled ground; Ksat m/day / 86400. n priors: regolith .030, alluvium .035, exposed rock/channel .040, talus .055. No inferred rectangular channel or uniform patch.");
    meta.set("roughness_reference","https://www.txdot.gov/manuals/des/hyd/chapter-4--hydrology/section-11--time-of-concentration/manning-s-roughness-coefficient-values.html");
    meta.set("forcing","8x8 m distributed triangular pulse, peak 24 m3/s every 6 s. Synthetic pool stage 1 m; inlet experimental pool at receiving lake spill elevation. Not a natural calendar replay.");
    meta.set("timing","4 warmup + 80 timed steps. Coupled: 18x18 macro and 16x16 owned, report macro wall time and accepted fine dt separately. Thread budget includes caller.");
    meta.set("cfl",0.45);
    meta.set("max_dt_s",limit_s);
    meta.set("build_method","3 fresh ZIB page caches and tables per case; index parse separate. 64 resident query passes excluding construction.");
    meta.set("projection",size_projection(layout,smallest,largest));
    meta.set("rate_method","2 s paced budget per target, includes waits and final tick overrun. Multiple independent wet coupled windows share a fixed thread budget. Rates count common time once.");
    meta.set("max_parallelism",concurrency);
    meta.set("reproducibility",repeat());
    meta.set("time_trials",rates(bed,inlet,concurrency));
    meta.set("driver_peak_bytes",memory().peak);
    const auto report=output/"swe_a4_bench.json";
    write(report,"{\n\"summary\":"+pyfmt::json_dumps(meta,2)+",\n\"steps\":"+steps.dump()+
        ",\n\"tables\":"+tables.dump()+",\n\"a3_original\":"+original.dump()+",\n\"buffer_reuse_only\":"+reuse.dump()+"\n}");
    std::cout<<report.u8string()<<'\n';
}
} // namespace

int main(int argc,char **argv) try {
    std::cout.setf(std::ios::unitbuf);
    std::setvbuf(stdout,nullptr,_IONBF,0);
    fs::create_directories(output);
    if (argc==7 && std::string(argv[1])=="--worker") {
        const int threads=std::stoi(argv[4]);
        require(threads>=1 && threads<=8,"invalid worker count");
        const auto r=record(one(argv[2],std::stoi(argv[3]),threads,{std::stod(argv[5]),std::stod(argv[6]),0}));
        write(output/"worker-result.txt",r.hash+" "+std::to_string(r.bytes)+"\n"+r.line+r.json);
    } else {
        require(argc==1,"usage: zhouzhu_swe_bench");
        benchmark();
    }
    return 0;
} catch(const std::exception &e) {
    if (argc>1) std::ofstream(output/"worker-error.txt")<<e.what();
    std::fprintf(stderr,"swe bench: %s\n",e.what());
    return 1;
}
