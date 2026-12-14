#pragma once

#include "hydraulic_table.h"
#include <memory>

namespace swe {

struct MacroRect {
    int column, row, columns, rows;
};

struct WaterPoint {
    double x, z, flow_m3s; // 世界坐标定位到实际接收洼地，由当前所有者结算
};

struct Reflux {
    int link;
    bool fine_on_positive_side;
    // 与 HydraulicLink 同向。一个宏步的净体积、激活以来两向累计体积和实际子步峰值。
    double step_m3 = 0.0, positive_m3 = 0.0, negative_m3 = 0.0;
    double peak_abs_m3s = 0.0, peak_fine_face_m3s = 0.0;
    double net_m3() const { return positive_m3 - negative_m3; }
};

class MacroWater {
public:
    explicit MacroWater(HydraulicTable table, std::optional<double> initial_stage_m = {});
    ~MacroWater();
    MacroWater(const MacroWater &) = delete;
    MacroWater &operator=(const MacroWater &) = delete;

    // 一次仅持有一个矩形精细窗口，交接不改变外部水账。
    void activate(MacroRect rect);
    void sleep();
    double step(double max_dt_s, const std::vector<WaterPoint> &sources = {}, JobPool *pool = nullptr);

    const HydraulicTable &table() const { return table_; }
    const Audit &audit() const { return audit_; }
    const Solver *fine() const;
    const std::vector<Reflux> &interfaces() const;
    uint64_t fine_substeps() const { return fine_substeps_; }
    bool owned_by_fine(int cell) const;
    const std::vector<double> &volumes() const { return volumes_; } // 分区库存 m³
    const std::vector<double> &flows() const { return flows_; } // 各有向面上一接受步的 m³/s

private:
    struct Patch;
    struct Step;
    HydraulicTable table_;
    std::vector<double> volumes_, flows_;
    Audit audit_;
    uint64_t fine_substeps_ = 0;
    std::unique_ptr<Patch> patch_;
    std::unique_ptr<Step> workspace_;

    void advance_macro(Step &step);
    void subcycle(Step &step, Solver &fine, std::vector<Reflux> &registers, JobPool *pool);
    void verify(const std::vector<double> &volumes, const Solver *fine, Audit &next);
};

} // namespace swe
