#pragma once

#include "hydraulic_table.h"
#include "sim/sim_ports.h"

namespace swe {

struct RiverSite {
    int reach=-1;
    double station_m=0, tx=0, tz=0;
    int lake=-1;
};

// 有限体积纵段。网格线截断链距区间时两侧各自积分，不重复使用同一整断面。
struct RiverSection {
    struct Strip {
        double bed, offset, n, station;
        HydraulicDrag drag;
    };
    int reach=-1;
    double tx=0,tz=0,center=0,length=0,slope=0;
    std::vector<Strip> strips;
    std::vector<Section> sections;
    void add(RiverSite tag,const HydraulicSite &site,double offset);
    void finish();
    // 水力半径与等效阻力，与 HydraulicTable 共用湿带并联输水口径。
    void resist(State &momentum,double eta,double weight,double g,double dt) const;
};

struct RiverFlux {
    double discharge=0, left=0, right=0, tangent=0, wave=0;
    double area=0; // 与质量通量同一黎曼解的过水面积
};

// 水静力重构后的断面量。两侧法向通量已扣各自静水压力。
RiverFlux saint_venant(double al,double ar,double ul,double ur,double vl,double vr,
                       double cl,double cr,double pressure_jump);

struct BankPort {
    sim::FieldGuard crest;
    int side=0;
    double outward_m3=0, inward_m3=0;
    void accept(double volume) {
        if (volume>0) outward_m3+=volume;
        else inward_m3-=volume;
    }
};

} // namespace swe
