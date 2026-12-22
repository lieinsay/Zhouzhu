#pragma once

#include "macro_tile_cache.h"
#include <map>
#include "conduit.h"
#include "flight_water.h"
#include "macro_water.h"
#include "water_works.h"
#include "water_time_folding.h"
#include "sim/fold_contract.h"

namespace swe {

constexpr size_t max_protected_windows=2;

struct LakeBuffer {
    int id=-1;
    double stage=0,volume=0,surface=0,margin=0,initial_stage=0;
    sim::FoldState state=sim::FoldState::Unfolded;
    uint64_t key=0;
    double discharge=0.,next_event=sim::GuardSet::never,cooldown=0.;
    bool decoupled(double delta_m3,double tolerance_m) const {
        return surface>0 && std::abs(delta_m3)<surface*std::min(margin,tolerance_m);
    }
};

struct WaterUnit {
    enum Type : uint8_t { Reach, Floodplain, Partition, Flight, Drain } type;
    uint64_t id;
    sim::FoldState state=sim::FoldState::Dormant;
    uint64_t count=0;
    double volume=0.,flow=0.,margin=sim::GuardSet::never,event=sim::GuardSet::never;
};

struct RiverAudit {
    std::vector<WaterUnit> units;
    sim::FoldState macro_state=sim::FoldState::Dormant;
    size_t segments=0, bank_ports=0, guarded_zones=0;
    double bank_out_m3[2]{}, bank_in_m3[2]{};
    std::vector<LakeBuffer> basins;
};

struct DynamicWaterState;
struct WaterIdentity;
class SteadyWaterCache;

struct WindowTransfer {
    int initial_zones=0, slope_zones=0, cached_zones=0, slots=0;
    int exact_zones=0;
    bool refused=false;
    size_t bytes=0;
    double max_error_m3=0, slope_ms=0,revisit_max_stage_jump_m=0;
};

inline constexpr double mass_tolerance=1.e-12;

struct MacroBudget {
    ConduitAudit conduit;
    double initial_m3 = 0.0, loaded_initial_m3 = 0.0, current_m3 = 0.0;
    double hydro_supply_m3 = 0.0, artificial_in_m3 = 0.0, pumped_m3 = 0.0, rim_outflow_m3 = 0.0;
    double elapsed_s = 0.0, clamped_volume_m3 = 0.0;
    double terrain_removed_m3 = 0.0; // 兼容历史存档。贯穿原水柱交给 flight
    double flight_m3=0,initial_flight_m3=0,dislodged_m3=0,landed_m3=0;
    // 未接管区经稳态口的等量输入与外排。开局在途库存另列，交接时无需补水。
    double remote_through_m3=0;
    // 未接管湖区单列。名义库存来自开局档，接管新页时扣除同一片的初始及现有水量。
    // exchange 为窗外余库给已接管页的有符号净量，不能重复算入降水或人工源。
    struct LakeStock {
        double claimed=0.,exchange=0.,stage=0.,vx=0.,vz=0.;
    };
    std::map<uint64_t,LakeStock> lake_stock;
    double lake_exchange_m3() const;
    uint64_t catchup_jumps=0;
    double catchup_ms=0.;
    double emitted_m3() const {return flight_m3+landed_m3+rim_outflow_m3-initial_flight_m3-dislodged_m3;}
    double retired_rim_m3 = 0.0; // 已封闭出口的历史量，已含在 rim_outflow_m3 内
    double initial_bed_delta_m3 = 0.0; // 原开局库存减去新拓扑的参考开局库存，供读档验算
    uint64_t steps = 0, negative_volume_events = 0, nan_inf_events = 0, waiting_steps = 0;
    double macro_current_m3 = 0.0, fine_current_m3 = 0.0, reflux_net_m3 = 0.0;
    double reflux_in_m3 = 0.0, reflux_out_m3 = 0.0; // 以流入精细窗为正
    double residual_m3() const;
    double relative_mass(const ColumnAudit &columns,double *difference=nullptr) const;
    std::string inventory(const ColumnAudit &columns) const;
};

struct MacroReading {
    TileKey tile;
    int zone, cell;
    double bed_m, stage_m, depth_m, vx_m_s, vz_m_s;
    // 地图低频缓存地形偏移，动态帧仅需按分区读取一次 eta 和拉平权重。
    double eta=0.,profile_weight=0.,delta=0.;
    double stage_at(double offset) const {return eta+profile_weight*offset;}
};

struct RimOutlet {
    double x, z, sill_m;
    double flow_m3s = 0.0, volume_m3 = 0.0;
    int8_t nx=0,nz=0; // 外排面的陆侧指向空侧
    int shaft=-1;
    bool measured=false; // 本次接受区间有真实供方，包含零出流
};

struct WaterRegion {
    double west, north, east, south, flow_m3s; // 半开矩形，按有效陆地交集分配
};

struct MacroStep {
    double dt = 0.0;
    bool waiting_for_tiles = false;
    std::vector<TileKey> missing;
    bool dormant = false; // 无强迫封闭稳态只接受时间，未运行任何通量步
};

// C2 的面编号需同时指明所属块，正向共享面只登记一次。
struct TileInterface {
    TileKey negative, positive;
    Reflux exchange;
};

// 渲染只读通道。湖按实际连通库容反解，河段按 16 m 链距和真实断面合并。
struct WaterProfile {
    int lake=-1,reach=-1;
    double station=0,stage=std::numeric_limits<double>::quiet_NaN(),vx=0,vz=0,area=0;
    bool wet=false;
    double initial_stage=0.; // 与 stage 同断面、同权重，入图集前做双精度差
};

struct MacroFrame {
    struct State;
    std::shared_ptr<const State> state;
    std::optional<MacroReading> read(double x,double z) const;
    std::vector<TileKey> keys() const;
    std::vector<WaterProfile> render_profiles() const;
    const IslandBodySnapshot *opening() const;
    const DynamicBedSampler *solid_bed() const;
    // 缓存只属于一个床面版本的渲染器。水位、动量和形貌一律从本帧读取。
    std::optional<MacroReading> render_sample(double x,double z,double &cached_bed,uint8_t &barrier) const;
    FlightVector render_wind(FlightVector point) const;
    std::shared_ptr<const WaterWorks> works() const;
    const std::vector<swe::State> &columns() const;
    const std::vector<Solver::Discharge> &fine_discharge() const;
    const std::vector<RimOutlet> &rim_outlets() const;
    const std::vector<DrainShaftState> &drain_shafts() const;
    const FlightWater &flight() const;
    size_t sloped_zones() const;
    size_t flat_zones() const;
    const ColumnState &hydro_columns() const;
    const ConduitState &conduits() const;
    std::shared_ptr<const HydroOverlay> hydro_overlay() const;
    size_t resident_bytes() const;
    DynamicWaterState export_state(const WaterIdentity &id,bool follow) const;
    // 无头对拍。复制同一接受帧，保留原窗至目标物理时刻，不影响宿主。
    bool reference_samples(double until,const std::vector<std::pair<double,double>> &points,
                           std::vector<MacroReading> &samples) const;
};

class TiledMacroWater {
public:
    TiledMacroWater(MacroTerrain terrain, JobPool &pool, size_t budget_bytes,
                    double lookahead_s = 30.0, unsigned concurrency = 2);
    ~TiledMacroWater();
    TiledMacroWater(const TiledMacroWater &) = delete;
    TiledMacroWater &operator=(const TiledMacroWater &) = delete;

    void load(TileKey key);
    // prepare_window 仅调度并收取周边表，不改变现有所有权；可在停钟时反复调用。
    MacroStep prepare_window(double west,double north);
    void activate(double west,double north);
    void sleep();
    // 保留 Solver 的稳态休眠不同于撤窗交回库存的 sleep()。
    bool dormant() const;
    uint64_t wake_count() const;
    bool wake();
    bool notify_boundary(double stage_change_m,double flux_change_m3s);
    const Solver *fine() const;
    // 当前窗口的细面断面。按子步累计有向实测通量，切换窗口即失效。
    struct Gauge { int edge=-1,begin=0,end=0; bool along_x=true; double volume_m3=0,peak_m3s=0; };
    void watch_section(int edge,int begin,int end,bool along_x);
    Gauge section() const;
    // 仅限诊断。换窗后按新所有权重挂，未挂表时无逐格记录成本。
    void watch_cells(const std::vector<int> &sites);
    struct ZoneMeter {
        double volume=0, in=0, out=0, rim=0, local=0;
        double drag_x=0, drag_z=0, dissipation=0;
    };
    ZoneMeter measure_zone(double x,double z,double dt) const;
    // 穿过整条 32 m 网格线的有向实测总流量，包括各个独立槽口。
    double macro_discharge(double coordinate,bool along_x) const;
    const std::vector<double> &natural_bed() const;
    void install(const WaterWorks &works);
    std::unique_ptr<TiledMacroWater> with_bed(MacroTerrain terrain,const std::set<TileKey> &changed) const;
    // 控制事件采用水系统绝对秒。离岛和在线步进共享守卫、结算和观测窗。
    void schedule_works(double time_s,WaterWorks works);
    void set_periodic_port(double x,double z,std::vector<WaterPhase> phases);
    MacroStep advance_time(double requested_s,bool away=false,double wall_budget_ms=0.);
    // 拒绝整个未发布区间后，重测波前和折叠证书。
    void discard_prediction();
    void inject_inventory_fault_for_test() { inject_fault_=true; }
    FoldReport fold_report() const;
    sim::FoldState partition_state(size_t i) const;
    void catchup_macro(double elapsed_s,const std::function<bool()> &cancel = {});
    void import_state(const DynamicWaterState &state,const WaterIdentity &expected,bool activate_window,
                      const std::function<bool()> &cancel = {},const MacroFrame *geometry=nullptr);
    size_t rebuilt_tiles() const;
    double migration_error() const;
    WindowTransfer transfer() const;
    RiverAudit river_audit() const;
    void set_window_memory_slots(size_t capacity);
    double fine_supply_area() const;
    double fine_hydro_supply() const;
    double fine_artificial_in() const;
    double seam_difference() const;
    // 同一窗口的不可变发布帧。仅宿主驳回在途进度时回到最后接受的时间点。
    MacroFrame snapshot() const;
    void restore(const MacroFrame &frame);
    MacroStep step(double max_dt_s, const std::vector<WaterPoint> &points = {},
                   const std::vector<WaterRegion> &regions = {});
    const MacroBudget &audit() const;
    const FlightWater &flight() const;
    void set_wind(FlightWind wind);
    void prime_falls(const struct WaterfallFlow &natural);
    const ConduitState &conduits() const;
    const ColumnState &hydro_columns() const;
    std::vector<TileKey> loaded() const;
    const MacroTile *tile(TileKey key) const;
    double volume(TileKey key,int zone) const;
    std::optional<MacroReading> read(double x,double z) const;
    const std::vector<RimOutlet> &outlets() const;
    bool owned_by_fine(TileKey key,int cell) const;
    const std::vector<TileInterface> &interfaces() const;
    const MacroTileCache &cache() const;
    void cancel_prefetch();
    void set_budget(size_t bytes);

private:
    bool inject_fault_=false;
    friend class SteadyWaterCache;
    MacroFrame capture_frame(bool include_bed) const;
    void finish_relaxation(bool converged);
    struct Domain;
    std::unique_ptr<Domain> domain_;
};

} // namespace swe
