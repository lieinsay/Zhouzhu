#pragma once

#include "dynamic_water_state.h"
#include "steady_water.h"
#include "wet_shore.h"
#include "waterfall_mesh.h"
#include "sim/fold_contract.h"
#include "sim/fold_observability.h"
#include "skyisle/island/hydro_input.hpp"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

struct IslandBodySnapshot;
class MacroTerrainEdits;

namespace swe {

// 引擎适配可在候选帧上准备只读绘制数据，不向数值层引入场景对象。
// 驳回、换床或换窗时与所属快照一起失效。
struct WaterRenderPayload {
    virtual ~WaterRenderPayload() = default;
};
using PrepareWaterRender=std::function<std::shared_ptr<const WaterRenderPayload>(
        const DynamicWaterSnapshot &,const WaterRenderPayload *)>;

// sim_time_s 从伴生档开局时刻计数。island 为跨窗总账，audit 保留精细窗自 window_start_s 起的独立审计。
struct DynamicWaterSnapshot {
    uint64_t revision = 0, window_id = 0;
    uint64_t bed_version = 0, works_revision = 0;
    size_t source_count = 0, dam_count = 0;
    double sim_time_s = 0.0, calendar_day = 0.0, window_start_s = 0.0;
    Grid grid;
    std::vector<double> natural_bed_y, bed_y, depth_m, vx_m_s, vz_m_s;
    std::vector<uint8_t> land;
    std::vector<float> turbulence,air_fraction; // m²/s²，体积分数。无冲击时为空
    double flight_m3=0,initial_flight_m3=0;
    WetShore shore;
    MacroBudget island;
    WindowTransfer transfer;
    FoldReport fold;
    sim::FoldState fold_state=sim::FoldState::Unfolded;
    size_t sloped_macro_zones=0,flat_macro_zones=0;
    RiverAudit river_audit;
    int island_node_id = -1, island_id = -1;
    uint64_t fine_substeps_last_step = 0, active_fine_cells = 0;
    double physics_solve_ms = 0.0, fold_transition_ms = 0.0;
    double snapshot_capture_ms = 0.0, render_prep_ms = 0.0;
    bool backlog_capped = false;
    double pending_s=0,solve_rate=0,accepted_s=0,requested_s=0,displayed_s=0,debt_s=0,recovery_s=0;
    uint64_t render_errors=0,rejected=0;
    std::string render_error;
    std::vector<DrainShaftState> drain_shafts;
    WaterfallFlow waterfalls;
    std::shared_ptr<const WaterRenderPayload> render;
    MacroFrame macro;
    bool macro_coupled = false, waiting_for_tiles = false, macro_cache_pressure = false;
    size_t missing_tile_count = 0, macro_tiles_loaded = 0, macro_cache_bytes = 0;
    uint64_t waiting_steps = 0;
    double seam_max_m = 0.0, window_exchange_m3 = 0.0;
    double coupled_step_ms = 0.0, coupled_total_ms = 0.0;
    size_t rebuilt_tiles = 0;
    double migration_error_m3 = 0.0;
    SteadyStats steady;
    bool steady_cache_enabled=false, steady_reference=false, steady_dormant=false;
    uint64_t steady_wake_count=0;
    // 下列审计、天然量和水工量维持逐窗口径，宿主统一对外发布 island 的全岛收支。
    Audit audit;
    double hydro_supply_m3 = 0.0, supply_area_m2 = 0.0;
    double artificial_in_m3 = 0.0, artificial_pump_m3 = 0.0;
    double last_step_ms = 0.0, actual_rate = 0.0, target_rate = 0.0;
    std::string error;
    // 取包含该点的 2 m 半开控制体。负值表示不在有效窗口内。
    int index_at(double x, double z) const;
};

// 每次调用只消费这一帧新取得的授权。历史积压只影响可供消费的库存，
// 不能增加授权量。取消未求解工作另记，不把旧债折入新倍率。
struct WaterPace {
    double requested=0,solved=0,accepted=0,displayed=0,cancelled=0;
    double target=0,actual=0,wall=0,consumed=0,peak_debt=0,recovery=0,transient=0;
    double debt() const {return std::max(0.,requested-cancelled-accepted);}
    void cancel() {
        cancelled+=std::max(0.,requested-cancelled-accepted);
        wall=consumed=actual=0.;
    }
    void restore(double t) { *this={}; requested=solved=accepted=displayed=t; }
    double advance(double seconds,double rate,double complete,bool waiting=false) {
        if (target!=rate) {
            target=rate;
            wall=consumed=actual=0.;
        }
        solved=std::max(solved,complete);
        if (!(seconds>0 && rate>0.) || waiting) {actual=0.;return 0.;}
        const double budget=seconds*rate;
        const double dt=std::min(budget,std::max(0.,std::min(complete,requested-cancelled)-accepted));
        accepted+=dt;
        if (wall>=.5) {wall*=.5;consumed*=.5;}
        wall+=seconds;
        consumed+=dt;
        actual=consumed/wall;
        peak_debt=std::max(peak_debt,debt());
        return dt;
    }
    double grant(double seconds) {
        const double dt=std::min(seconds*target,std::max(0.,std::max(2.,target*.12)-debt()));
        requested+=dt;
        return dt;
    }
};

struct WaterDiagnostics {
    WaterPace clock;
    uint64_t render_errors=0,rejected=0;
    std::string render_error;
    bool failed=false;
};

class DynamicWaterRuntime {
public:
    using Snapshot = std::shared_ptr<const DynamicWaterSnapshot>;
    DynamicWaterRuntime(std::shared_ptr<const IslandBodySnapshot> opening,
            std::shared_ptr<const skyisle::island::HydroInput> input,
            skyisle::island::LocalWaterForcing weather, uint64_t terrain_version, unsigned threads = 0,
            std::optional<CalendarRules> calendar = {}, PrepareWaterRender render = {});
    ~DynamicWaterRuntime();
    DynamicWaterRuntime(const DynamicWaterRuntime &) = delete;
    DynamicWaterRuntime &operator=(const DynamicWaterRuntime &) = delete;

    // 宿主切站传入与它的时钟一起验收的上一帧。省略时沿用本运行时最新完成的帧。
    uint64_t set_center(double x, double z, Snapshot accepted = {});
    uint64_t set_steady_cache(bool enabled,uint64_t hydro_version);
    bool steady_building() const;
    bool wake_steady();
    // 只在尚未启动首窗的候选运行时调用。验证、纯宏观补算和激活全部在工作线程完成。
    uint64_t resume_macro(DynamicWaterState state,const WaterIdentity &expected,double elapsed_s,
                          uint64_t previous_window,uint64_t previous_revision,Snapshot accepted = {});
    void set_flight_wind(FlightWind wind);
    bool set_target_rate(double rate);
    void set_paused(bool paused);
    void request_advance_wall_dt(double wall_dt_s);
    Snapshot poll_snapshot() const;
    WaterDiagnostics diagnostics() const;
    double accept_wall(double wall,double rate,double displayed,bool waiting);
    void inject_for_test(bool render,bool reject);
    Snapshot align(Snapshot frame,double until);
    Snapshot poll_physics() const; // 最新已求解水账，渲染包由 poll_snapshot 整帧交付
    // 返回的是已登记命令。快照的 works_revision 与之相同时，床面、应用计数和水账才一起可见。
    std::shared_ptr<const WaterWorks> works() const;
    std::string last_work_error() const;
    uint64_t add_source(WaterWorkSource value, Snapshot accepted = {});
    bool update_source(uint64_t id, WaterWorkSource value, Snapshot accepted = {});
    bool remove_source(uint64_t id, Snapshot accepted = {});
    uint64_t add_dam(TemporaryDam value, Snapshot accepted = {});
    bool update_dam(uint64_t id, TemporaryDam value, Snapshot accepted = {});
    bool remove_dam(uint64_t id, Snapshot accepted = {});
    bool clear_works(Snapshot accepted = {});
    // 主线程提交后等待同一物理时刻的新接受帧，失败保留旧域。
    Snapshot replace_bed(std::shared_ptr<const MacroTerrainEdits> edits,std::set<TileKey> changed,Snapshot accepted);
    unsigned threads() const { return threads_; }
    void bind_fold_registry(sim::FoldRegistry *registry);
    std::string fold_provider_id() const;
    // 离岛快照也走同一只读 Provider。调用者在物理线程完成拷贝，查询端不借用求解域。
    static std::shared_ptr<const sim::IFoldProvider> observe_domain(const TiledMacroWater &water,int node,int island);
    void stop();

    // 仍由后台线程运行。测试独占请求队列，传 0 仅等待指定中心就绪。
    Snapshot advance_sync_for_test(double seconds);

private:
    std::shared_ptr<const IslandBodySnapshot> opening_;
    std::shared_ptr<const skyisle::island::HydroInput> input_;
    skyisle::island::LocalWaterForcing weather_;
    uint64_t version_;
    std::optional<CalendarRules> calendar_;
    unsigned threads_;
    FlightWind wind_;
    const PrepareWaterRender prepare_render_;
    Snapshot published_,solved_;
    struct RenderJob {
        Snapshot frame,inherit;
        std::shared_ptr<const std::vector<DynamicBedSample>> bed;
        uint64_t epoch=0;
        bool replace_bed=false,resume=false,advance=false;
    };
    RenderJob render_job_;
    uint64_t command_frame_=0;
    std::condition_variable render_ready_;
    std::thread renderer_;
    double render_ms_=0;
    WaterDiagnostics diagnostics_;
    bool reject_trial_=false,fail_render_=false;
    uint64_t render_attempted_=0;
    Snapshot align_from_;
    double align_until_=0.;
    void render_loop();
    void fail(const char *message);

    mutable std::mutex control_;
    std::mutex join_;
    std::condition_variable changed_;
    Snapshot relocate_from_;
    Snapshot edit_from_;
    std::shared_ptr<const DynamicBedSampler> pending_bed_;
    std::set<TileKey> changed_tiles_;
    std::shared_ptr<const DynamicWaterState> resume_;
    WaterIdentity resume_identity_;
    double absence_ = 0.0;
    uint64_t resume_revision_ = 0;
    bool steady_enabled_=false, steady_building_=false, pristine_=true;
    uint64_t hydro_version_=0, steady_command_=0, steady_applied_=0;
    std::shared_ptr<const WaterWorks> works_ = std::make_shared<WaterWorks>();
    uint64_t applied_ = 0;
    std::string work_error_;
    std::chrono::steady_clock::time_point rate_changed_;
    uint64_t requested_ = 0, ready_ = 0, epoch_ = 0;
    double west_ = 0.0, north_ = 0.0, rate_ = 1.0, pending_s_ = 0.0;
    double sim_time_ = 0.0, sync_until_ = 0.0;
    bool paused_ = false, stopping_ = false, failed_ = false, backlog_capped_ = false;
    struct FoldTelemetrySlot;
    std::shared_ptr<FoldTelemetrySlot> fold_slot_;
    sim::FoldRegistration fold_registration_;
    std::thread worker_;

    void cancel_pending();
    uint64_t edit(Snapshot accepted, const std::function<uint64_t(WaterWorks &, const DynamicWaterSnapshot &)> &change);
    void run();
};

} // namespace swe
