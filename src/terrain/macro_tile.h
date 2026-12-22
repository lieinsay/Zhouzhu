#pragma once

#include "hydraulic_table.h"
#include "river_network_1d.h"
#include "hydro_recalc.h"
#include <atomic>
#include <bitset>
#include <memory>
#include <set>
#include <tuple>

struct IslandBodySnapshot;
namespace skyisle::island { class HydroInput; }

namespace swe {

struct TileKey {
    int tx = 0, tz = 0;
    static TileKey at(double x, double z);
    bool operator<(TileKey b) const { return std::tie(tz,tx) < std::tie(b.tz,b.tx); }
    bool operator==(TileKey b) const { return tx == b.tx && tz == b.tz; }
    double west() const { return tx*512.0; }
    double north() const { return tz*512.0; }
};

enum class Side { west, east, north, south };
TileKey neighbor(TileKey key, Side side);

// 建表线程只读。天然初态与区间产流独立，可分别用于静湖、对照及真实开局。
struct MacroTerrain {
    std::shared_ptr<const DynamicBedSampler> bed;
    std::shared_ptr<const skyisle::island::HydroInput> hydro;
    std::function<double(double,double,const DynamicBedSample &)> initial_depth;
    // 默认全部已接管陆地。区域产流试验可只指定降水/产流足迹，不裁剪床面、初态或交换。
    std::set<TileKey> supply_tiles;
    std::shared_ptr<const IslandBodySnapshot> opening; // 只在零时刻恢复天然流向
    // 弛豫时冻结天然参考时刻，实际推进时按接受时钟取 A0。
    std::optional<double> reference_s;
    std::optional<CalendarRules> calendar;
    std::shared_ptr<const HydroOverlay> overlay;
    // 仅首载。参考库存与运行时库存分别按相同实床面积积分，稳态差额不是运行期源项。
    std::function<State(double,double,const DynamicBedSample &,double *)> initial_column;
    // 无 ZIB1 的实测渠道可直接提供断面归属和链距，床高和湿宽仍取样于 2 m 床。
    std::function<RiverSite(double,double)> river_site;
    double cloud_y=-100.; // 无岛体的独立试验床
    void recalculate();
    static std::shared_ptr<const IslandBodySnapshot> calibrated_opening(
            std::shared_ptr<const IslandBodySnapshot> opening,
            std::shared_ptr<const skyisle::island::HydroInput> input,uint64_t version);
    static MacroTerrain island(std::shared_ptr<const IslandBodySnapshot> opening,
                               std::shared_ptr<const skyisle::island::HydroInput> input, uint64_t version,
                               const std::optional<CalendarRules> &calendar={});
};

// 高程保留 double。每 16 个拐点存一份前缀库容，中间按 A3 同顺序恢复。
// 普通整格每层增加 4 m²，只有带亚格槽肩的分区需另存实际累积面积。
class MacroCurve {
public:
    explicit MacroCurve(const StorageCurve &curve);
    struct Level { double stage_m, surface_m2; };
    Level level(double volume_m3) const;
    double volume(double stage_m) const;
    double floor() const { return height(0); }
    double footprint_m2() const { return area(count()-1); }
    size_t payload_bytes() const;

private:
    friend struct ControlStorage;
    static constexpr size_t stride = 16;
    // 同一分区通常只需 48 位差量即可无损表示双精度高程的位模式。
    // 跨符号或大落差时逐项保留全部 64 位。
    uint64_t origin_=0;
    size_t words_=4;
    std::vector<uint16_t> heights_;
    std::vector<double> prefix_,area_;
    size_t count() const {return heights_.size()/words_;}
    double height(size_t i) const;
    double area(size_t index) const { return area_.empty() ? (index+1)*4.0 : area_[index]; }
};

struct MacroZone {
    int cell;
    MacroCurve storage;
    double initial_m3 = 0.0;
    double effective_m2 = 0.0, lake_m2 = 0.0; // 仅未编辑列的 A0 产流当量面积与直落湖面
    struct Footprint { uint32_t index; double land=0, lake=0; };
    std::vector<Footprint> local;
    std::shared_ptr<const ZoneDatum> datum;
    double initial_vx=0.,initial_vz=0.;
    std::shared_ptr<const RiverSection> river;
    int lake=-1;
    bool modified=false;
    double stage(double eta,int site) const {
        return datum ? eta+datum->weight(eta)*datum->points[ZoneDatum::index(site)].delta : eta;
    }
    double parameter(double y,int site) const {
        return datum ? datum->parameter(y,datum->points[ZoneDatum::index(site)].delta) : y;
    }
    bool receives() const { return effective_m2>0 || lake_m2>0 || !local.empty(); }
};

struct MacroFront {
    int zone;
    Side side;
    double sill_m; // 含相邻陆地的真实 2 m 门槛。空洞与海岸已作为内部外排面结算。
};

struct TileMemory {
    size_t curves, links, edges, index;
    size_t total() const { return curves+links+edges+index; }
};

class MacroTile {
public:
    static constexpr int cells = 16, sites = 256;
    MacroTile(const MacroTerrain &terrain, TileKey key, const std::atomic_bool *cancel = nullptr);
    // 用同一压缩路径核对以地物居中的既有整表样本。缓存只使用全局对齐构造。
    MacroTile(const MacroTerrain &terrain, Grid grid, const std::atomic_bool *cancel = nullptr,JobPool *pool=nullptr);

    uint64_t terrain_version() const { return version_; }
    const Grid &grid() const { return grid_; }
    const auto &zones() const { return zones_; }
    const auto &holes() const {return holes_;}
    const auto &links() const { return links_; }
    const auto &fronts() const { return fronts_; }
    const auto &stats() const { return stats_; }
    int zone_at(double x, double z) const;
    int site_at(double x,double z) const {
        return int((z-grid_.north_m)/2.)*sites+int((x-grid_.west_m)/2.);
    }
    std::pair<int,int> zone_range(int cell) const {
        return {cells_[cell].first,cell+1<cells*cells ? cells_[cell+1].first : int(zones_.size())};
    }
    double initial_m3() const { return initial_m3_; }
    double reference_m3() const { return reference_m3_; }
    struct SupplyPart {uint32_t index,zone;double area;};
    const auto &natural_parts() const {return natural_parts_;}
    double supply_area_m2() const { return supply_area_m2_; }
    TileMemory memory() const;
    size_t resident_bytes() const { return memory().total(); }
    // 当前块在西/北，a 与 b 各自用所在块的局部编号，条带也用各自 2 m 局部编号。
    std::vector<HydraulicLink> stitch(const MacroTile &positive, bool along_x) const;

private:
    friend class TiledMacroWater;
    struct Cell { int first, offset; };
    Grid grid_;
    uint64_t version_;
    SamplingStats stats_;
    std::array<Cell,cells*cells> cells_;
    std::bitset<sites*sites> land_;
    std::vector<uint8_t> subzones_; // 仅多洼地格需要 0..255 局部编号
    std::vector<MacroZone> zones_;
    std::vector<SupplyPart> natural_parts_;
    std::vector<uint16_t> holes_;
    std::vector<HydraulicLink> links_;
    std::vector<MacroFront> fronts_;
    struct EdgeSite {
        double bed,n;
        int zone,extra;
    };
    std::array<std::vector<EdgeSite>,4> edges_;
    std::vector<HydraulicSite> special_edges_;
    HydraulicSite edge_site(Side side,int i) const;
    double initial_m3_ = 0.0, reference_m3_=0., supply_area_m2_ = 0.0;

    void build_edges(const HydraulicTable &table, const DynamicBedSampler &sampler);
    void build_profiles(const HydraulicTable &table,const MacroTerrain &terrain,const std::vector<double> &depth);
    void partition_rivers(HydraulicTable &table,const MacroTerrain &terrain,const std::vector<double> &depth,
                          std::vector<RiverSite> &tags);
    void build_supply(const HydraulicTable &table, const MacroTerrain &terrain);
};

} // namespace swe
