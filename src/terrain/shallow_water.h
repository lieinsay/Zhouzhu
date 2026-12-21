#pragma once

#include "dynamic_bed_sampler.h"
#include "drain_shaft.h"
#include "sim/sim_ports.h"

#include <array>
#include <cstddef>
#include <functional>
#include <vector>

class JobPool;

namespace swe {

enum class Boundary { wall, open, periodic };

struct Grid {
    int columns = 0, rows = 0;
    double cell_m = 0.0;
    double west_m = 0.0, north_m = 0.0;
    Boundary west = Boundary::wall, east = Boundary::wall;
    Boundary north = Boundary::wall, south = Boundary::wall;
    double gravity_m_s2 = 9.81;
    double cfl = 0.45;
    // 周期配对时，跨一个完整域的床面落差。状态和通量周期，绝对高程可有落差。
    double period_drop_x_m = 0.0, period_drop_z_m = 0.0;
};

// 对外 h 为自床底量起的真实水深 (m)，hu、hv 为水深乘 +X、+Z 速度 (m²/s)。
// 内部按单位平面面积的体积及其动量更新，亚格槽的 h 不等于体积除以格面积。
struct State {
    double h = 0.0, hu = 0.0, hv = 0.0;
};

struct Section {
    // 槽底在该格横断面上的归一化区间。无槽时整格连通。
    double lo = 0.0, hi = 1.0, bank_m = 0.0, full_width_m = 0.0;
    bool along_x = false, crosses_low = true, crosses_high = true;
    double stored_depth(double h) const; // V / dx²，也即纵向 A / dx
    double depth(double stored) const;
    double hydraulic_radius(double h, double dx) const;
    static Section at(const DynamicBedSample &bed, double x, double z, double dx);
};

// 两侧共用同一组槽底和岸肩切分，偏移量分别相对两侧床底。
struct FaceStrips {
    struct Strip { double lo, hi, left_m, right_m; };
    std::array<Strip, 5> strips;
    int count = 0;
    FaceStrips(const Section &a, const Section &b, bool along_x);
};

// 外侧状态只借用一个子步。volume_m3 为该接受步两次通量的时间积分，流入为正。
struct ExchangePort : sim::FluxPort {
    bool active = false;
    DynamicBedSample bed;
    Section section;
    State state;
    double max_in_m3s = 0.0;
    double rates[2]{};
    double normal[2]{},tangent[2]{};
    double rim_m3 = 0.0; // 外侧为云海或贯穿洞时，只记外排，不进入 Reflux
};

struct ExchangeBoundary {
    std::vector<ExchangePort> west, east, north, south;
};

// 点隐式求解二次阻力。动量方向不变，质量不参与此步。
void apply_manning(State &state, double radius_m, double manning_n, double gravity_m_s2, double dt_s);

struct Source {
    struct Cell {
        int column = -1, row = -1;
        double weight = 1.0; // 覆盖面积或相对权重，每个源独立归一化
    };
    double flow_m3s = 0.0; // 正注入，负抽排。抽排按各格分配额封顶，缺额不转嫁。
    std::vector<Cell> cells;
    double vx_m_s = 0.0, vz_m_s = 0.0; // 注入水流的水平速度
};

struct Audit {
    double initial_m3 = 0.0, current_m3 = 0.0;
    double injected_m3 = 0.0, pumped_m3 = 0.0, boundary_out_m3 = 0.0;
    double exchange_m3 = 0.0; // 仅精细子域的有符号内部交换。全域账不计新增。
    double clamped_volume_m3 = 0.0;
    uint64_t negative_depth_events = 0, nan_inf_events = 0;
    uint64_t steps = 0;
    double elapsed_s = 0.0;
    double injected_roundoff = 0.0; // 随审计账回滚的注水求和误差补偿
    double out_m3() const { return pumped_m3 + boundary_out_m3; }
    double residual_m3() const;
};

// 同步累计细格微量产流与大流量注水时保留被舍入的低位。
inline void accumulate_volume(double &sum, double &roundoff, double volume) {
    const double term=volume-roundoff;
    const double next=sum+term;
    roundoff=(next-sum)-term;
    sum=next;
}

// 非分裂定床清水有限体积模型。入渗参数仍只随床面保存。
class Solver {
public:
    using Initial = std::function<State(double x, double z, const DynamicBedSample &)>;
    // 以候选步长重新计算时变源的区间平均流量。试步不允许在外部记账。
    using TimedSources = std::function<const std::vector<Source> &(double)>;
    Solver(Grid grid, const DynamicBedSampler &sampler, const Initial &initial = {});

    // 推进一个 CFL 子步，返回实际经过秒数，不跨过调用方指定的时段末尾。
    // 湿格连续注入参与通量预测，干格首次注入和按库存封顶的抽排在步末结算。
    // pool 只借用到本步结束。默认单线程，两轴依次扫描，条带之间没有共享写入。
    double step(double max_dt_s, const std::vector<Source> &sources = {}, ExchangeBoundary *boundary = nullptr,
                JobPool *pool = nullptr, const TimedSources &timed = {});

    const Grid &grid() const { return grid_; }
    uint64_t terrain_version() const { return terrain_version_; }
    const std::vector<DynamicBedSample> &bed() const { return bed_; }
    const std::vector<Section> &sections() const { return sections_; }
    const std::vector<State> &cells() const { return cells_; } // 行优先
    const Audit &audit() const { return audit_; }
    // 上一接受步的东面、南面平均体积流量 (m³/s)，正号指向 +X、+Z。
    struct Discharge { double east = 0.0, south = 0.0; };
    const std::vector<Discharge> &discharges() const { return discharges_; }
    const auto &drain_shafts() const {return shafts_;}

    // 诊断只累计指定单元的接受步。东、南均为有符号过面体积，阻力冲量除以密度。
    struct Meter {
        int site;
        double east=0, south=0, supply=0, drag_x=0, drag_z=0, dissipation=0;
    };
    const auto &meters() const { return meters_; }

private:
    friend class MacroWater; // 宏步回滚仅保存已发布的水柱、面通量与审计账
    friend class TiledMacroWater;
    friend struct TiledPatch;
    friend class DynamicWaterRuntime; // 换站或停钟使在途批次失效时恢复上个已发布步
    friend class DamBedSampler; // 仅替换有效床高与版本，不重建水柱或审计账
    struct Change {
        double in = 0.0, out = 0.0; // 四面的入流和出流分别求和，单位 m²/s
        double hu = 0.0, hv = 0.0;
        Discharge faces;
    };
    struct Forcing {
        State supply; // 注入水深与动量的每秒增量
        double pump = 0.0; // 请求抽排深度 m/s
        double taken = 0.0; // 接受步的实际抽水深度
    };
    Grid grid_;
    uint64_t terrain_version_;
    std::vector<DynamicBedSample> bed_;
    std::vector<Section> sections_;
    std::vector<State> cells_, predictor_, next_;
    std::vector<Change> changes_;
    // 1 为解码块，2 为与之共享通量的单格缓冲带。每个扫向只访问合并后的区间。
    std::vector<uint8_t> decoded_;
    std::vector<int> active_;
    struct Run {int begin,end;};
    std::vector<std::vector<Run>> rows_,columns_;
    double volume_roundoff_=0.;
    std::vector<Forcing> forcing_;
    std::vector<Discharge> discharges_, stage_faces_;
    std::vector<Meter> meters_;
    struct Line { double speed, escaped; };
    std::vector<Line> lines_;
    std::vector<DrainShaft> shafts_;
    std::vector<std::array<int,4>> shaft_at_;
    void index_shafts();
    void build_shafts();
    void limit_shafts(const std::vector<State> &field,int stage);
    Audit audit_;

    void distribute(const std::vector<Source> &sources);
    double transport(const std::vector<State> &field, double max_dt_s, double &escape_rate,
            ExchangeBoundary *boundary, int stage, JobPool *pool);
    State euler(size_t i, const State &stored, double ratio);
    State friction(size_t i, const State &stored, double dt);
    static void check_state(const State &state);
};

} // namespace swe
