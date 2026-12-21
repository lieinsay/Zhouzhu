#pragma once

#include "environment/almanac.h"
#include "skyisle/island/hydro_input.hpp"
#include <map>
#include <memory>
#include <optional>
#include <set>

class MacroTerrainEdits;

namespace swe {

// 只在世界坐标上求交，避免减去不同页原点后在整格边界多分配一条窄带。
struct HydroFootprint {
    double x,z,r,tolerance;
    HydroFootprint(const skyisle::island::HydroInput::Grid &grid,uint32_t cell);
    double area(double world_x,double world_z) const;
};

// ZHY1 的参数和日界不变。局地快慢库直接存实际水深，不再乘第二遍径流率。
struct HydroClimate {
    double elevation_m=0, offset_c=0, precipitation_scale=1, runoff_ratio=0, bfi=0;
};

struct ColumnFlux {
    double rain_mm=0, melt_mm=0, fast_mm=0, slow_mm=0, loss_mm=0;
    double runoff_mm() const { return fast_mm+slow_mm; }
    double volume(double area_m2,bool lake) const { return .001*area_m2*(lake ? rain_mm : runoff_mm()); }
};

double adjusted_baseflow(double bfi,double ksat,double original_ksat);
ColumnFlux advance_column(const skyisle::island::HydroInput &input,const HydroClimate &climate,
                          skyisle::island::HydroStores &stores,double from_s,double until_s);
ColumnFlux advance_storm(const skyisle::island::HydroDay &day,const skyisle::island::HydroParameters &params,
                         const HydroClimate &climate,skyisle::island::HydroStores &stores,double from_s,double until_s);
skyisle::island::HydroStores column_history(const skyisle::island::HydroInput &input,
                                            const HydroClimate &climate,double time_s);

struct HydroColumn {
    HydroClimate original, current;
    double old_land_m2=0, land_m2=0, lake_m2=0, ksat_m_day=0, lowest_m=0, missing_m2=0;
    uint8_t material=0;
    // 仅改过的控制格保留 2 m 足迹。贯穿和湖面不持有土岩库存。
    struct Sample { double y,natural_y,area; bool land,voided,natural_land; };
    std::vector<Sample> mask;
    int x0=0,z0=0,width=0;
    const Sample &at(double x,double z) const;
    double stored(const skyisle::island::HydroStores &s) const {
        return (s.snow_mm+s.fast_mm+s.slow_mm)*land_m2*.001;
    }
};

// 键是 HydroInput::cells() 的紧凑下标。地形/参数随采样器发布，库存随接受帧发布。
struct HydroOverlay {
    std::map<uint32_t,HydroColumn> cells;
    double effective_delta_m2=0;
    static std::shared_ptr<const HydroOverlay> build(const skyisle::island::IslandBody3D &body,
        const skyisle::island::HydroInput &input,const MacroTerrainEdits *edits,
        const std::optional<CalendarRules> &calendar={});
};

struct ColumnAudit {
    double initial_m3=0, rain_m3=0, loss_m3=0, supplied_m3=0, current_m3=0;
    double terrain_removed_snow_m3=0, terrain_removed_subsurface_m3=0, returned_m3=0;
    double residual_m3() const;
    double relative() const;
};

struct ColumnState {
    struct Entry {
        uint32_t index=0;
        skyisle::island::HydroStores stores{};
    };
    std::vector<Entry> entries;
    ColumnAudit audit;
    void replace(const skyisle::island::HydroInput &input,double time_s,const HydroOverlay *before,
                 const HydroOverlay *after);
    double advance(const skyisle::island::HydroInput &input,const HydroOverlay &overlay,
                   double from_s,double until_s,std::map<uint32_t,ColumnFlux> &flux);
    void validate(const HydroOverlay *overlay) const;
};

struct CatchmentSummary {
    std::vector<skyisle::island::HydroArea> areas;
    std::vector<int> owner,station;
    std::vector<double> captured_m2,lost_m2;
    double removed_m2=0;
    int rim=0;
};

// 和 A0 一样只追踪到第一个受水端。天窗号接在原岛缘之后，按连通分量编号。
CatchmentSummary recalculate_catchments(const skyisle::island::IslandBody3D &body,
    const skyisle::island::HydroInput &input,const HydroOverlay *overlay);

// 对调查区外的上游陆面按第一受水端汇总。只用于有边界的子域，不能再叠加到原位供水。
class ReceiverSupply {
    std::vector<skyisle::island::HydroArea> unedited_;
    std::map<uint32_t,int> local_;
public:
    ReceiverSupply(const skyisle::island::HydroInput &input,const CatchmentSummary &routing,
                   const HydroOverlay *overlay);
    std::vector<double> volumes(const skyisle::island::HydroInput &input,double from_s,double until_s,
                               const std::map<uint32_t,ColumnFlux> &local,const HydroOverlay *overlay) const;
};

} // namespace swe
