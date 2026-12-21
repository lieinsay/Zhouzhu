#pragma once

#include "shallow_water.h"
#include <limits>
#include <memory>

namespace swe {

// 折叠水位参数与真实水面之间可逆。静水区不分配任何逐格偏移。
struct DatumRange {
    double flat=0.,span=0.;
    double weight(double eta) const {
        if (span==0. || eta>=flat+span) return 0.;
        return eta<=flat ? 1. : 1.-(eta-flat)/span;
    }
    double parameter(double y,double delta) const {
        if (span==0. || y>=flat+span) return y;
        if (y<=flat+delta) return y-delta;
        return flat+(y-flat-delta)/(1.-delta/span);
    }
};

struct ZoneDatum : DatumRange {
    struct Point { float delta=0; int16_t tx=0,tz=0; };
    std::array<Point,256> points{};
    static int index(int site,int width=256) {return (site/width%16)*16+site%16;}
};

// 每层记录累积有效面积。拐点之间 V 为严格递增线段。
class StorageCurve {
public:
    double volume(double stage_m) const;
    double stage(double volume_m3) const;
    double surface(double stage_m) const; // V 的右导数，最低点包含首层面积
    double floor() const;
    bool empty() const { return levels_.empty(); }
    const auto &levels() const { return levels_; }

private:
    friend struct ControlStorage;
    friend class HydraulicTable;
    friend class MacroTile;
    struct Level { double y, area, volume; };
    std::vector<Level> levels_;
    void add(double y, double area);
    void finish();
    void add_profile(double y,double area,const DatumRange &range,double offset);
};

struct FaceProperty {
    double area_m2 = 0.0, width_m = 0.0, radius_m = 0.0, manning_n = 0.0;
    double perimeter_m=0.,critical_area=0.;
    double wet_a_m2=0.,wet_b_m2=0.;
    double max_ha=0.,max_hb=0.;
};

struct HydraulicSite;

class FaceProfile {
public:
    struct Band {
        int a, b; // 两侧 2 m 单元的全域编号，域外为 -1
        double sill_m, width_m, n_squared;
        double step_m; // 本条带与前一相邻条带之间的竖直床阶
        float da=0.,db=0.;
    };
    double sill() const { return sill_; }
    FaceProperty at(double stage_m) const;
    FaceProperty at(double left,double right) const;
    void attach(const ZoneDatum *left,const ZoneDatum *right);
    double opening(bool left) const {return left?open_a_:open_b_;}
    bool profiled() const {return left_.span>0 || right_.span>0;}
    double local(bool left,const Band &band,double eta) const {
        return eta+(left?left_.weight(eta)*band.da:right_.weight(eta)*band.db);
    }
    // 固定 2 m 面只保存不可推导的数值，床阶由相邻带的双精度槛高恢复。
    struct Bands {
        const FaceProfile &face;
        size_t size() const {return face.bands_.size();}
        bool empty() const {return !size();}
        Band operator[](size_t i) const {return face.band(i);}
        Band front() const {return face.band(0);}
        struct Iterator {
            const FaceProfile &face;
            size_t index;
            mutable Band value{};
            const Band &operator*() const {value=face.band(index);return value;}
            void operator++() {++index;}
            bool operator!=(const Iterator &other) const {return index!=other.index;}
        };
        Iterator begin() const {return {face,0};}
        Iterator end() const {return {face,size()};}
    };
    Bands bands() const {return {*this};}
    size_t payload_bytes() const {
        return bands_.capacity()*sizeof(Base)+resistance_.capacity()*sizeof(Drag)+
            widths_.capacity()*sizeof(double)+offsets_.capacity()*sizeof(Offset);
    }
    const auto &resistance() const {return resistance_;}
    void compact() {bands_.shrink_to_fit();resistance_.shrink_to_fit();}
    // 整表、跨块接缝及岛缘共用相同的阻水、槽肩切分和底质合成。
    void connect(const HydraulicSite &left, const HydraulicSite &right, bool along_x,
                 int a, int b, int stride);

private:
    friend class HydraulicTable;
    double sill_ = std::numeric_limits<double>::infinity();
    // 没有颗粒和深潭附加阻力的普通面无需常驻两套满岸参数。
    using Drag=std::pair<HydraulicDrag,HydraulicDrag>;
    std::vector<Drag> resistance_;
    double resistance_squared(size_t k,const Band &b,double radius) const {
        const auto &p=resistance_[k];
        return b.n_squared+.5*(p.first.extra_n2(radius)+p.second.extra_n2(radius));
    }
    double open_a_=0.,open_b_=0.;
    DatumRange left_,right_;
    struct Base {int a,b;double sill_m,n_squared;};
    struct Offset {float a,b;};
    int stride_=0;
    std::vector<Base> bands_;
    std::vector<double> widths_;
    std::vector<Offset> offsets_;
    Band band(size_t i) const {
        const auto &b=bands_[i];
        double step=0.;
        if (i) {
            const auto &p=bands_[i-1];
            const int d=b.a>=0?b.a-p.a:b.b-p.b;
            if (!d || d==stride_) step=p.sill_m-b.sill_m;
        }
        const auto offset=offsets_.empty()?Offset{}:offsets_[i];
        return {b.a,b.b,b.sill_m,widths_.empty()?2.:widths_[i],b.n_squared,step,offset.a,offset.b};
    }
    void append(Band band,int stride,const HydraulicDrag &a,const HydraulicDrag &b);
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
    friend class MacroTile;
    void split_backwaters(const std::vector<double> &depth);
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
