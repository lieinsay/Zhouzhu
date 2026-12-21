#pragma once

#include "shallow_water.h"

#include <map>

namespace swe {

// 约定 yaw=0 沿 +X，正角转向 +Z。源的长轴沿出流方向，坝的长轴沿坝线。
struct WaterWorkSource {
    double x = 0, z = 0, yaw_rad = 0, length_m = 0, width_m = 0;
    double flow_m3s = 0, speed_m_s = 0, ramp_s = 0;
    bool enabled = true;
    // 登记时从上条曲线的瞬时值接续，停钟、换窗都不重置起点。
    double start_s = 0, start_flow_m3s = 0, area_m2 = 0;

    double flow_at(double time_s) const;
    double volume(double time_s, double dt) const;
    void prepare(const Grid &grid, const std::vector<uint8_t> &land, double time_s,
                 const WaterWorkSource *previous = nullptr);
};

struct TemporaryDam {
    double x = 0, z = 0, yaw_rad = 0, length_m = 0, thickness_m = 2;
    double crest_y_m = 0, gate_open = 0, gate_width_m = 0;
    std::optional<double> gate_sill_y_m;
    double gate_height(double natural_y) const;
    void validate(const Grid &grid, const std::vector<uint8_t> &land, const TemporaryDam *previous = nullptr) const;
};

struct WaterWorks {
    uint64_t revision = 0, bed_version = 1, next_id = 1;
    std::map<uint64_t, WaterWorkSource> sources;
    std::map<uint64_t, TemporaryDam> dams;
};

// 在世界 2 m 格网上裁出全部有效足迹。跨窗和休眠共用同一面积分母。
struct WorkFootprint {
    struct Site { double x,z,area; };
    std::vector<Site> sites;
    double area = 0;
};
WorkFootprint work_footprint(const DynamicBedSampler &bed,const WaterWorkSource &source);
WorkFootprint work_footprint(const DynamicBedSampler &bed,const TemporaryDam &dam);

// 原生床面只读。换坝只重新映射高程，保持格心材质、糙率、存水截面及所有守恒量。
class DamBedSampler final : public DynamicBedSampler {
public:
    DamBedSampler(const DynamicBedSampler &natural, const WaterWorks &works);
    uint64_t terrain_version() const override { return version_; }
    DynamicBedSample sample(double x, double z) const override;
    DynamicBedSample sample_cell(double x,double z,double span) const override;
    void apply(Solver &solver, const std::vector<double> &natural_y) const;
private:
    struct Segment { TemporaryDam dam; double dx, dz; };
    const DynamicBedSampler &natural_;
    uint64_t version_;
    std::vector<Segment> segments_;
    double height(double x, double z, double bed) const;
};

// 只在换窗或变更登记表时裁剪。超出窗口的有效面积不向窗内转嫁。
class WaterWorkForcing {
public:
    // 仅供旧档源强校验与固定采样的精细参考轨，不限制运行时调度。
    static constexpr double max_batch_s = 0.125;
    WaterWorkForcing() = default;
    bool active(double now) const {
        for (const auto &e:entries_)
            if (e.source.flow_at(now)!=0. || (e.source.enabled && e.source.flow_m3s!=0.)) return true;
        return false;
    }
    WaterWorkForcing(const WaterWorks &works, const Grid &g, const std::vector<uint8_t> &land);
    double step(Solver &solver, double time_s, double limit, const std::vector<Source> &natural,
                JobPool *pool, double &artificial_in_m3, ExchangeBoundary *boundary = nullptr);
private:
    friend struct TiledPatch;
    struct Entry { WaterWorkSource source; double fraction; uint64_t id; };
    std::vector<Entry> entries_;
    std::vector<Source> rates_;
};

} // namespace swe
