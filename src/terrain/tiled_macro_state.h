#pragma once

#include "tiled_macro_water.h"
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
    struct Point { int offset; State water; };
    // 已收敛的非均匀剖面只保存分布，库存和平均速度始终取自当前 L0 分区。
    double volume=0.,vx=0.,vz=0.;
    std::vector<Section> sections; // 有亚格槽肩时才需要逐柱截面
    std::vector<Point> points;
    double energy=0, kinetic=0;
    bool exact_mean=true;
    // 逐柱按当前库存还原，快照共用不可变剖面，避免每步改写全部离窗水柱。
    State projected(const Point &p,double current,double u,double w) const {
        const auto &a=p.water;
        if (!volume || (volume==current && vx==u && vz==w)) return a;
        const double ratio=current/volume;
        double h=a.h*ratio;
        if (!sections.empty()) {
            const auto &section=sections[&p-points.data()];
            h=section.depth(section.stored_depth(a.h)*ratio);
        }
        return {h,h*(a.hu/a.h+(u-vx)),h*(a.hv/a.h+(w-vz))};
    }
    State at(int offset,double current,double u,double w) const {
        auto it=std::lower_bound(points.begin(),points.end(),offset,
            [](const auto &p,int k){return p.offset<k;});
        return it!=points.end() && it->offset==offset ? projected(*it,current,u,w) : State{};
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
    void settle(double dt);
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

struct TiledPatch {
    TiledMacroWater::Gauge gauge;
    struct Departure {
        std::vector<State> previous;
        sim::GuardBound residual{1.,.8,-1.,-.8,3.};
        double quiet_s=0.;
    } departure;
    double protected_s=0.;
    bool forced(double now) const;
    // 16×16 个 32 m 分区。解码集合由编辑足迹和实际湿连通传播决定。
    std::bitset<256> disturbed;
    static int partition(int site) {return (site/4096)*16+(site%256)/16;}
    void disturb(double x,double z);
    void decode();
    double round_trip() const;
    bool settled(double dt,double now);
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
    struct Rim {
        size_t face, first, end;
        int site;
        const ExchangePort *port;
        double volume;
    };
    struct Part { size_t index; double fraction; double local_area=0.; bool lake=false; };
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
    void subcycle(double dt,JobPool &pool,const MacroTerrain &terrain,std::vector<tiled::Face> &faces,
                  std::vector<TileInterface> &interfaces,std::vector<RimOutlet> &outlets,
                  MacroBudget &next,tiled::Totals &sums,const std::map<uint32_t,ColumnFlux> &local,double &distributed);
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
    struct WorkShare { Zone *zone; const WaterWorkSource *source; double fraction; };
    std::vector<WorkShare> shares;
    size_t rebuilt = 0;
    double migration_error = 0.0;
    Grid last_grid;
    void distribute_works();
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
    std::vector<size_t> watched;
    std::vector<Face *> wet_faces; // 仅单步内有效，接纳新块后重新收集
    std::vector<RimOutlet> outlets;
    std::vector<TileInterface> interfaces;
    std::vector<tiled::LakeBasin> lakes;
    bool lakes_dirty=true;
    void group_lakes();

    // 折叠缓存仅由此域独占。面和柱都用本代索引，换床、切窗、恢复时重测。
    struct TimeModel {
        FoldReport report;
        sim::GuardBound error{1.,.8,-1.,-.8,3.};
        bool equilibrium=false,local=false,remeasure=false,restored_steady=false,refresh_macro=false;
        double drain_area=0.,drain_head=0.;
        double observed=0,anchor=0,elapsed=0;
        std::vector<double> outer_stage;
        std::vector<size_t> inside;
        std::vector<size_t> wet_edges;
        std::vector<std::vector<std::pair<size_t,double>>> fractions;
        std::vector<State> previous;
        std::vector<double> discharge;
        struct Node {
            double base_out=0,response=0,scale=1.;
            double initial=0,held=0,out=0,area=0,crest=sim::GuardSet::never;
            double volume=0,delta=0,in=0,send=0,supply=0,pump=0;
            int low=-1;
            bool remote=false;
            double head_reference=0.,quiet_s=0.,reference_vx=0.,reference_vz=0.;
            double wave_extent_m=0.,quiet_volume=0.;
            bool routed=false;
        };
        std::vector<Node> nodes;
        struct Edge {size_t face; double q;};
        std::vector<Edge> edges;
        // 真实外排与内部路由共享供水者，出口另保留每列的发射数据。
        struct Exit {size_t face,port,node;double q,width,head,vx,vz;};
        std::vector<Exit> exits;
        struct Spill {size_t face; int from,to; double sill,width,held;};
        std::vector<Spill> spills;
        struct Wet {int site; size_t node;};
        std::vector<Wet> wet;
    } time_model;
    std::map<double,WaterWorks> controls;
    std::optional<PeriodicPort> periodic;
    double port_x=0,port_z=0;
    void invalidate_time(bool trip=true);
    void observe(double dt);
    void compile_routes();
    double jump(double seconds,bool away);
    double advance_periodic(double limit);
    bool measure_orifice(double dt);
    double advance_orifice(double limit);
    bool needs_observation() const;
    bool coupled_macro() const;
    void compile_window();
    void route_l0(double dt);
    bool local_step(double dt,MacroBudget &next,Totals &sums);
    double apply_columns();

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
