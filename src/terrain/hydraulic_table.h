#pragma once

#include "shallow_water.h"
#include <limits>

namespace swe {

// 每层由若干同高的水平面积组成。拐点之间 V 为严格递增线段。
class StorageCurve {
public:
    double volume(double stage_m) const;
    double stage(double volume_m3) const;
    double surface(double stage_m) const; // V 的右导数，最低点包含首层面积
    double floor() const;
    bool empty() const { return levels_.empty(); }
    const auto &levels() const { return levels_; }

private:
    friend class HydraulicTable;
    struct Level { double y, area, volume; };
    std::vector<Level> levels_;
    void add(double y, double area);
    void finish();
};

struct FaceProperty {
    double area_m2 = 0.0, width_m = 0.0, radius_m = 0.0, manning_n = 0.0;
};

struct HydraulicSite;

class FaceProfile {
public:
    struct Band {
        int a, b; // 两侧 2 m 单元的全域编号，域外为 -1
        double sill_m, width_m, n_squared;
        double step_m; // 本条带与前一相邻条带之间的竖直床阶
    };
    double sill() const { return sill_; }
    FaceProperty at(double stage_m) const;
    const std::vector<Band> &bands() const { return bands_; }
    // 整表、跨块接缝及岛缘共用相同的阻水、槽肩切分和底质合成。
    void connect(const HydraulicSite &left, const HydraulicSite &right, bool along_x,
                 int a, int b, int stride);

private:
    friend class HydraulicTable;
    double sill_ = std::numeric_limits<double>::infinity();
    std::vector<Band> bands_;
    void append(Band band, int stride);
};

struct HydraulicCell {
    StorageCurve storage; // 给定统一水面时的全格曲线。独立洼地分别持有库存。
    FaceProfile east, south;
    int first_zone = 0, end_zone = 0;
};

struct HydraulicZone {
    int cell;
    StorageCurve storage;
};

// 有向面正号为向东或向南。格内控制槛与格间面使用相同的水力属性。
struct HydraulicLink {
    int a, b; // 两侧分区，-1 为开放边界或贯穿洞
    bool along_x;
    double distance_m;
    FaceProfile profile;
};

struct HydraulicSite {
    DynamicBedSample bed;
    Section section;
    int zone = -1;
};

struct SamplingStats {
    size_t uniform_patches = 0, sampled_sites = 0, refined_cells = 0;
};

// 一次请求一块。持有同版本细床面快照，不借用采样器，不参与磁盘存档。
class HydraulicTable {
public:
    static constexpr int ratio = 16;
    static constexpr double coarse_m = 32.0, fine_m = 2.0;
    // 传入线程池时，采样器必须允许并发只读查询。
    explicit HydraulicTable(const DynamicBedSampler &sampler, Grid grid = Grid{16, 16, coarse_m},
                            JobPool *pool = nullptr);

    const Grid &grid() const { return grid_; }
    uint64_t terrain_version() const { return version_; }
    int width() const { return grid_.columns * ratio; }
    int height() const { return grid_.rows * ratio; }
    const auto &cells() const { return cells_; }
    const auto &sites() const { return sites_; }
    const auto &zones() const { return zones_; }
    const auto &links() const { return links_; }
    const auto &stats() const { return stats_; }
    int site_at(double x, double z) const;
    size_t resident_bytes() const; // 对象及所有持有的 vector 容量，排除分配器和共享岛体

private:
    Grid grid_;
    uint64_t version_;
    SamplingStats stats_;
    std::vector<HydraulicSite> sites_;
    std::vector<HydraulicCell> cells_;
    std::vector<HydraulicZone> zones_;
    std::vector<HydraulicLink> links_;

    void sample(const DynamicBedSampler &sampler, int x, int z, int count, SamplingStats &stats);
    void partition(int cell, std::vector<HydraulicZone> &local);
    void build_links();
};

} // namespace swe
