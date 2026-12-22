#pragma once

#include "tiled_macro_water.h"
#include "hydraulic_graph.h"
#include "sim/fold_contract.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_map>

namespace swe {
namespace tiled {
constexpr Side sides[] = {Side::west,Side::east,Side::north,Side::south};
constexpr double gravity = Grid{}.gravity_m_s2, cfl = Grid{}.cfl;
constexpr double cell_m = HydraulicTable::coarse_m, dx = HydraulicTable::fine_m;
constexpr int cells = MacroTile::cells, n = MacroTile::sites;
constexpr double span = n*dx;

struct Motion {
    double qx = 0.0, qz = 0.0, ax = 0.0, az = 0.0;
    double vx() const { return ax > 0 ? qx/ax : 0.0; }
    double vz() const { return az > 0 ? qz/az : 0.0; }
    void add(bool x,double q,double a) {
        (x ? qx : qz) += q;
        (x ? ax : az) += a;
    }
};

inline void return_column(double &volume,double &roundoff,Motion &motion,double v,const State &s) {
    accumulate_volume(volume,roundoff,v);
    if (v>0) {
        motion.add(true,v*(s.hu/s.h),v);
        motion.add(false,v*(s.hv/s.h),v);
    }
}

// 只在投影不能表达原水柱时携带子格矩。分区体积始终是唯一库存。
struct FoldShape {
    struct Point {int offset;State water;double head_slope=1.;};
    // 已收敛的非均匀剖面只保存分布，库存和平均速度始终取自当前 L0 分区。
    double volume=0.,vx=0.,vz=0.;
    std::vector<Section> sections; // 有亚格槽肩时才需要逐柱截面
    std::vector<Point> points;
    double energy=0, kinetic=0;
    bool exact_mean=true;
    // 保留的波形给出局部水头偏移。库存变化时只移动一个公共水头，
    // 按新湿面积重算平均速度以保持分区总动量。零时间往返仍逐位还原。
    ControlStorage profile;
    struct Offset {double h=0.,u=0.,w=0.;};
    Offset shift(double current,double u,double w) const {
        if (!volume) return {};
        if (current==volume) return {0.,u-vx,w-vz};
        const double dh=profile.level(current).stage_m;
        double mx=0.,mz=0.,cx=0.,cz=0.;
        for (size_t i=0;i<points.size();++i) {
            const auto &q=points[i].water;
            const double h=std::max(0.,q.h+points[i].head_slope*dh);
            const double v=dx*dx*(sections.empty()?h:sections[i].stored_depth(h));
            accumulate_volume(mx,cx,v*(q.hu/q.h));
            accumulate_volume(mz,cz,v*(q.hv/q.h));
        }
        return {dh,current?u-mx/current:0.,current?w-mz/current:0.};
    }
    static State projected(const Point &p,Offset delta) {
        const auto &q=p.water;
        if (!delta.h && !delta.u && !delta.w) return q;
        const double h=std::max(0.,q.h+p.head_slope*delta.h);
        return {h,h*(q.hu/q.h+delta.u),h*(q.hv/q.h+delta.w)};
    }
    State at(int offset,double current,double u,double w) const {
        auto it=std::lower_bound(points.begin(),points.end(),offset,
            [](const auto &p,int k){return p.offset<k;});
        return it!=points.end() && it->offset==offset ? projected(*it,shift(current,u,w)) : State{};
    }
};

struct Zone {
    const MacroZone *bed;
    double volume;
    MacroCurve::Level level;
    Motion velocity;
    std::vector<size_t> incident;
    TileKey key;
    bool listed = false, opened = false, fine = false, awake = true, evolved = false, shape_listed=false;
    double shear=0.; // 撤窗时相对于分区平均流速的动能余量（除以密度）
    bool compiled=false; // 稳态剖面仍持有库存，只有实际抵达的波前使其重解动量
    double signal_m = 0.0, distance_m = 0.0;
    double available = 0.0, wet_area = 0.0, stage = 0.0;
    double supply = 0.0, pump = 0.0;
    double stiffness = 0.0, demand = 0.0, scale = 1.0, next = 0.0, net_flow=0.;
    double mx=0,mz=0,signal_rate=0,basin_exchange=0;
    std::shared_ptr<FoldShape> shape;
    int basin=-1;
    TiledPatch *guarded=nullptr;
    size_t fold_index=0;
    bool detailed() const {return fine || guarded;}
};

struct Block {
    const MacroTile *tile;
    std::vector<Zone> zones;
    std::array<double,4> sills;
    std::bitset<4> connected;
    std::bitset<cells*cells> owned_by_fine;
    explicit Block(const MacroTile &t) : tile(&t) {
        zones.reserve(t.zones().size());
        for (const auto &z : t.zones()) zones.push_back({&z,z.initial_m3,z.storage.level(z.initial_m3),
                                                        {z.initial_vx,z.initial_vz,1.,1.}});
        sills.fill(std::numeric_limits<double>::infinity());
        for (const auto &f : t.fronts()) sills[size_t(f.side)] = std::min(sills[size_t(f.side)],f.sill_m);
    }
};

struct Face {
    const HydraulicLink *link;
    Zone *a, *b;
    double q = 0.0;
    double held_a = 0.0, held_b = 0.0; // 槛下不可用库存
    size_t outlet = 0;
    bool listed = false, shaft = false;
    FaceProperty p;
    double trial = 0.0, head = 0.0, exit_vx=0,exit_vz=0;
    bool dynamic=false;
    RiverFlux flux;
    BankPort bank;
    void solve_river();
    void transport(double dt);
};

struct LakeBasin {
    LakeBuffer buffer;
    bool disturbed=false;
    std::vector<Zone *> members;
    double stable_s=0.,idle_s=0.,recovery_s=0.;
    sim::GuardBound residual{.05,.025,-.05,-.025,3.};
    ControlStorage storage;
    void project(double dt);
};

struct Totals {
    double initial = 0.0, current = 0.0, hydro = 0.0, artificial = 0.0, pump = 0.0, rim = 0.0, reflux = 0.0;
};

// 仅缓存床面归属索引，不存水位、动量、时间戳衰减或任何物理量。
struct WindowStencil {
    struct Slot {
        double west=0,north=0;
        uint64_t stamp=0;
        std::vector<int> indices;
    };
    std::array<Slot,16> slots;
    size_t capacity=16;
    uint64_t clock=0;
    void remember(const TiledPatch &patch);
    const int *lookup(double west,double north);
};
} // namespace tiled

// 相邻两个物理时间窗的逐项均值。采样时只累加已经接受的柱、面与口门。
struct WaveHistory {
    struct Sample { double sum=0.,prior=0.; };
    struct Column { Sample h,hu,hv,east,south; };
    struct Port { Sample h,q; };
    std::vector<Column> column;
    std::vector<Sample> face,rim,stage;
    std::vector<Port> drain;
    double span=0.,prior=0.,travel=0.;
};

struct TiledPatch {
    TiledMacroWater::Gauge gauge;
    struct Departure {
        WaveHistory history;
        sim::GuardBound residual{1.,.8,-1.,-.8,3.};
        double quiet_s=0.;
    } departure;
    double protected_s=0.;
    bool forced(double now) const;
    // 仅记录扰动起点，供传播时间估算及旧存档往返。整窗共享唯一求解状态。
    std::bitset<256> disturbed;
    static int partition(int site) {return (site/4096)*16+(site%256)/16;}
    void disturb(double x,double z);
    double last_cfl_s=0.,substep_ms=0.;
    bool settled(double dt,double now,const std::vector<RimOutlet> &outlets,const std::vector<tiled::Face> &faces);
    // 平湖证书只在换床、换窗、端口变化或收到撞击时失效。
    bool level_checked=false,still=false;
    double plane=0;
    sim::FieldGuard field;
    sim::GuardBound quiet_guard{1.e-10,1.e-12,-1.e-10,-1.e-12,3.};
    bool stationary(double dt,const std::vector<tiled::Face> &faces,
                    const std::vector<TileInterface> &interfaces);
    using Zone = tiled::Zone;
    struct Contact {
        size_t iface, begin, end;
        ExchangePort *port;
        Zone *outer;
        int inside;
        double area;
    };
    struct Interior { size_t face; int site; };
    struct Release { size_t outlet; double width,h,vx,vz,t,dt,volume; };
    std::vector<Release> releases;
    std::vector<Solver::Discharge> integrated;
    struct Rim {
        size_t face, first, end;
        int site;
        const ExchangePort *port;
        double volume;
    };
    struct Part { size_t index; double area; bool lake; };
    Grid grid;
    std::unique_ptr<Solver> solver;
    std::bitset<tiled::cells*tiled::cells> hot;
    std::vector<int> indices;
    std::vector<Zone *> sites; // 只在精细窗中常驻，逐格指向唯一的交回分区
    std::vector<double> natural_y;
    std::vector<uint8_t> land;
    std::vector<Part> parts;
    std::vector<Source> sources;
    WaterWorkForcing forcing;
    ExchangeBoundary boundary;
    std::vector<Contact> contacts;
    std::vector<Zone *> neighbors;
    std::vector<Zone *> owners;
    std::vector<TileInterface> edges;
    std::vector<Interior> interior;
    std::vector<Rim> rims;
    std::shared_ptr<const WaterWorks> works;
    size_t natural_count = 0;
    double supply_area = 0.0, hydro = 0.0, artificial = 0.0, roundoff = 0.0;
    int index(double x,double z) const;
    void map_supply(const MacroTerrain &terrain);
    void add(double x,double z,double flow);
    void plan_sources(struct SourcePlan &plan);
    double planned_hydro=0.,planned_in=0.;
    void subcycle(double dt,JobPool &pool,std::vector<tiled::Face> &faces,
                  std::vector<TileInterface> &interfaces,std::vector<RimOutlet> &outlets,
                  MacroBudget &next,tiled::Totals &sums);
};

// 一份试算计划只属于一个半开区间。控制列和外部源在接受前不触及运行库存。
struct SourcePlan {
    struct Receipt {
        double supplied=0,distributed=0,error=0,land=0,lake=0,expected_land=0,expected_lake=0;
        unsigned owners=0;
    };
    const MacroTerrain &terrain;
    const double start,dt;
    double runoff=0.,rain=0.;
    std::map<uint32_t,ColumnFlux> flux;
    struct Footprint {
        uint32_t index;
        double expected=0.,macro=0.,factor=0.;
        bool lake=false;
    };
    const std::vector<Footprint> *natural=nullptr;
    std::unordered_map<uint32_t,Receipt> receipts;
    std::optional<ColumnState> columns;
    std::map<uint64_t,double> works;
    SourcePlan(const MacroTerrain &,const ColumnState &,const WaterWorks &,double start,double dt);
    double claim(uint32_t index,double land,double lake,unsigned owner);
    double supply(const tiled::Zone &z);
    void verify() const;
};

struct TiledMacroWater::Domain {
    using Block = tiled::Block;
    using Face = tiled::Face;
    using Totals = tiled::Totals;
    using Zone = tiled::Zone;
    MacroTileCache cache;
    JobPool &pool;
    std::unique_ptr<TiledPatch> patch;
    tiled::WindowStencil memory;
    // 两个离窗求解区的硬预算，容纳相邻两次不同方向的瞬移。
    std::vector<std::unique_ptr<TiledPatch>> guards;
    void release_guard(size_t index,bool settled=false);
    void release_guards();
    void restore_guard(Grid grid,const std::vector<State> &water);
    void restrict_guard(TiledPatch &p);
    void preserve(TiledPatch &p,bool retain=false);
    void expire_shapes();
    bool needs_detail(const TiledPatch &p) const;
    void bind_edges(TiledPatch &p,std::vector<TileInterface> &edges,bool retained);
    void clear_shapes();
    std::vector<Zone *> shaped;
    void list_shape(Zone &z) {
        if (!z.shape_listed) {
            shaped.push_back(&z);
            z.shape_listed=true;
        }
    }
    WindowTransfer transfer;
    void expand(TiledPatch &next);
    std::vector<TileKey> order;
    bool sparse = false;
    bool dormant = false;
    bool passive = false;
    // 显式 step 对拍轨保持所有尚未观测的剖面；运行时用 prime_falls 或
    // advance_time 选用事件时钟。两条轨的几何和守恒状态完全相同。
    bool event_clock=false;
    uint64_t wakes = 0;
    std::shared_ptr<const WaterWorks> works = std::make_shared<WaterWorks>();
    struct WorkShare { Zone *zone; uint64_t id; double fraction; };
    std::vector<WorkShare> shares;
    size_t rebuilt = 0;
    double migration_error = 0.0;
    Grid last_grid;
    void distribute_works();
    double control_span(double limit) const;
    SourcePlan plan_sources(double dt);
    void accept_sources(SourcePlan &&plan);
    using ProtectedWater=std::vector<std::pair<Grid,std::vector<State>>>;
    void change_dams(const WaterWorks &next,ProtectedWater &retained);
    void reset_links(const std::vector<TileKey> &keys);
    void assign_sites(TiledPatch &p);
    void bind(bool sites_ready=false);
    void return_water(bool retain=false);
    void activate(double west,double north,bool settled);
    void seed(Zone &z);
    void reconcile(double fine);
    double horizon;
    MacroBudget audit;
    FlightWater flight;
    FlightWind wind;
    using FlightBed=std::unordered_map<uint64_t,FlightSite>;
    FlightBed flight_bed;
    FlightSite flight_site(FlightBed &samples,int i,int j) const;
    void advance_flight(double dt);
    struct RimFlux {
        FlightSource source;
        double volume=0.,begin=0.,end=0.;
        int nx=0,nz=0;
        bool measured=false;
    };
    std::map<uint64_t,RimFlux> rim_flux;
    void flush_rim(double start);
    void accept_impact(const WaterImpact &impact);
    void emit_rim(const RimOutlet &o,double width,double h,double vx,double vz,double t,double dt,double volume);
    void drain_stock(double dt);
    void restore_drains(const std::vector<DrainShaftState> &saved);
    ColumnState columns;
    ConduitNetwork conduits;
    void exchange_conduits(double dt,MacroBudget &next);
    std::map<uint32_t,ColumnFlux> local_flux;
    std::set<TileKey> column_tiles;
    Totals correction;
    // map 节点和已接管表不迁移。分区数组只在建块时一次分配，面只借用这些稳定地址。
    std::map<TileKey,Block> blocks;
    std::map<std::pair<TileKey,bool>,std::vector<HydraulicLink>> seams;
    std::vector<Face> faces;
    std::vector<Zone *> active;
    std::vector<size_t> watched,bank_faces;
    std::vector<Face *> wet_faces; // 仅单步内有效，接纳新块后重新收集
    std::vector<RimOutlet> outlets;
    std::vector<TileInterface> interfaces;
    std::vector<tiled::LakeBasin> lakes;
    std::vector<SourcePlan::Footprint> source_areas;
    void compile_areas();
    bool lakes_dirty=true,equilibrium_lakes=false;
    void group_lakes(bool equilibrium);

    // 折叠缓存仅由此域独占。面和柱都用本代索引，换床、切窗、恢复时重测。
    struct TimeModel {
        FoldReport report;
        sim::GuardBound error{1.,.8,-1.,-.8,3.};
        bool restored_steady=false;
        double observed=0.,elapsed=0.;
        WaveHistory history;
        HydraulicGraph graph;
        struct Column {
            int k;
            double datum,reference,gap;
            double depth(double h) const {
                return std::max(0.,h-datum-std::clamp(h-reference,0.,gap));
            }
        };
        struct Owner {
            std::vector<Zone *> macro;
            std::vector<Column> fine;
            TiledPatch *window=nullptr;
            double compensation=0.;
            int basin=-1,remote_lake=-1;
            bool forced=false;
            double runoff_area=0.,film=0.;
            size_t shared=HydraulicPort::outside,first=HydraulicPort::outside;
        };
        std::vector<Owner> owners;
        std::map<int,ControlStorage> unclaimed;
        struct Link {
            size_t face,outlet=HydraulicPort::outside;
            double sign=1.;
            struct Band {size_t face,outlet;double sign;};
            std::vector<Band> rim;
        };
        std::vector<Link> links;
        // 按供方索引干面。试算中只需检查有可动水的节点，已唤醒的面不再清零。
        struct Sentry { size_t face,next; double held; };
        std::vector<Sentry> dry;
        std::vector<uint8_t> activated;
        size_t cleared=0;
        void watch(size_t face,size_t id,double held) {
            auto &first=owners[id].first;
            dry.push_back({face,first,held});
            first=dry.size()-1;
        }
        struct Allocation {size_t source,node;double weight;TiledPatch *window;};
        std::vector<Allocation> allocation;
        std::vector<Allocation> work;
        std::vector<double> reference;
    } time_model;
    std::map<double,WaterWorks> controls;
    std::optional<PeriodicPort> periodic;
    double port_x=0,port_z=0;
    void invalidate_time(bool trip=true);
    void observe(double dt);
    void compile_routes();
    void connect_lake_stock(const std::vector<size_t> &basins);
    double solve_graph(double limit);
    bool needs_observation() const;
    void compile_window();

    struct Drain {
        struct Band {size_t face,outlet;};
        DrainShaft geometry;
        std::vector<Band> bands;
        int fine=-1;
        double accepted=0;
        std::vector<DrainRimPoint> inflow;
    };
    std::vector<Drain> drains;
    std::set<TileKey> shaft_tiles;
    bool drains_dirty=false;
    void rebuild_drains();
    void prepare_drains(double dt);
    void settle_drains(double dt);
    void propose_drains(double dt);

    Domain(MacroTerrain t,JobPool &p,size_t bytes,double seconds,unsigned limit)
        : cache(std::move(t),p,bytes,limit),pool(p),horizon(seconds) {
        if (!(seconds >= 0.0 && std::isfinite(seconds))) throw std::invalid_argument("SWE: invalid lookahead");
    }

    // 一个初始无水、无源且从未受水的洼地不可能主动越槛。只在接触湿面时
    // 将它加入步长及库存结算；首次接水即展开全部相邻面，不能延后下一步传播。
    void include(Zone &z) {
        if (z.listed) return;
        active.push_back(&z);
        z.listed = true;
    }
    void watch(size_t index) {
        if (faces[index].listed) return;
        watched.push_back(index);
        faces[index].listed = true;
    }
    void open(Zone &z) {
        if (z.opened) return;
        include(z);
        for (size_t i : z.incident) watch(i);
        z.opened = true;
    }
    void connect(Block &left,Block &right,const std::vector<HydraulicLink> &links);
    void load(TileKey key);
    MacroStep prepare(const std::vector<WaterPoint> &points,const std::vector<WaterRegion> &regions);
    void sources(const std::vector<WaterPoint> &points,const std::vector<WaterRegion> &regions);
    void prefetch(double dt);
    double advance(double limit);
    void commit(double dt,MacroBudget next,Totals sums);
};

} // namespace swe
