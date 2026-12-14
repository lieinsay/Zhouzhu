#pragma once

#include "dynamic_bed_sampler.h"

#include <cstddef>
#include <functional>
#include <vector>

namespace swe {

enum class Boundary { wall, open };

struct Grid {
    int columns = 0, rows = 0;
    double cell_m = 0.0;
    double west_m = 0.0, north_m = 0.0;
    Boundary west = Boundary::wall, east = Boundary::wall;
    Boundary north = Boundary::wall, south = Boundary::wall;
    double gravity_m_s2 = 9.81;
    double cfl = 0.45;
};

// h 为水深 (m)，hu、hv 为单宽流量 (m²/s)，分别沿 +X、+Z。
struct State {
    double h = 0.0, hu = 0.0, hv = 0.0;
};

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
    double clamped_volume_m3 = 0.0;
    uint64_t negative_depth_events = 0, nan_inf_events = 0;
    uint64_t steps = 0;
    double elapsed_s = 0.0;
    double out_m3() const { return pumped_m3 + boundary_out_m3; }
    double residual_m3() const;
};

// 一阶非分裂有限体积定床清水模型。A1 仅保存糙率和入渗参数，不施加这些源项。
class Solver {
public:
    using Initial = std::function<State(double x, double z, const DynamicBedSample &)>;
    Solver(Grid grid, const DynamicBedSampler &sampler, const Initial &initial = {});

    // 推进一个 CFL 子步，返回实际经过秒数，不跨过调用方指定的时段末尾。
    // 源汇在通量结算后施加，调用方可在下一步更换覆盖、速率或方向。
    double step(double max_dt_s, const std::vector<Source> &sources = {});

    const Grid &grid() const { return grid_; }
    uint64_t terrain_version() const { return terrain_version_; }
    const std::vector<DynamicBedSample> &bed() const { return bed_; }
    const std::vector<State> &cells() const { return cells_; } // 行优先
    const Audit &audit() const { return audit_; }

private:
    struct Change {
        double in = 0.0, out = 0.0; // 四面的入流和出流分别求和，单位 m²/s
        double hu = 0.0, hv = 0.0;
        State supply; // 注入水深与动量的每秒增量
        double pump = 0.0; // 请求抽排深度 m/s
    };
    Grid grid_;
    uint64_t terrain_version_;
    std::vector<DynamicBedSample> bed_;
    std::vector<State> cells_, next_;
    std::vector<Change> changes_;
    Audit audit_;

    void distribute(const std::vector<Source> &sources);
    void check_state(const State &state);
};

} // namespace swe
