#pragma once

#include "sim/sim_ports.h"
#include <array>
#include <functional>
#include <map>
#include <vector>

class JobPool;

namespace swe {

struct FlightVector {
    double x=0,y=0,z=0;
    FlightVector operator+(FlightVector b) const {return {x+b.x,y+b.y,z+b.z};}
    FlightVector operator-(FlightVector b) const {return {x-b.x,y-b.y,z-b.z};}
    FlightVector operator*(double f) const {return {x*f,y*f,z*f};}
    double dot(FlightVector b) const {return x*b.x+y*b.y+z*b.z;}
    double norm() const {return std::sqrt(dot(*this));}
};

enum class ImpactKind : uint8_t { Air, Water, Ground, Wall, Cloud };
struct FlightSite {
    bool land=false;
    double bed=0,depth=0,bottom=-1.e20;
    FlightVector velocity,normal{0,1,0};
    uint64_t version=0;
};
using FlightWind=std::function<FlightVector(FlightVector,double)>;
struct FlightScene {
    double cloud_y=0;
    std::function<FlightSite(int,int)> site; // 世界 2 m 列，空格与贯通孔均无支撑
    FlightWind wind;
    uint64_t bed_revision=0;
};

struct WaterImpact {
    ImpactKind kind=ImpactKind::Air;
    FlightVector point,velocity,normal,outgoing;
    sim::WaterParcel water;
    sim::SpatialLoad load;
    double power_w=0,work_j=0;
    uint64_t emitter=0;
    bool shaft=false;
    int cell_i=0,cell_j=0;
};

struct FlightGroup {
    double volume=0,diameter=0;
    FlightVector point,velocity;
    // 前端抵达后按剩余发射时长结算，尾端抵达才释放最后一份水。
    double arrival=-1.e30;
    ImpactKind contact=ImpactKind::Air;
    FlightVector normal;
    int cell_i=0,cell_j=0;
};

struct FlightSource {
    uint64_t id=0;
    FlightVector point,velocity;
    double width=0; // 水幕用实际宽度，圆射流为 0
    double turbulence=.05,air=0;
    bool shaft=false;
    // 格边键的高 32 位是有符号世界米坐标。保留物理世界范围外的两个值，
    // 让 ZHWS 原有 source.id 能无损区分未接管天然口和接管后的历史尾水。
    static constexpr uint64_t remote = 0x7fffffff00000000ULL;
    static constexpr uint64_t history = 0x7ffffffe00000000ULL;
    bool folded_mouth() const { return !shaft && (id>>32)==(remote>>32); }
    bool natural() const { return folded_mouth() || (!shaft && (id>>32)==(history>>32)); }
};

struct FlightPacket {
    FlightSource source;
    double begin=0,end=0,rate=0,area=0;
    sim::WaterParcel water;
    std::array<FlightGroup,3> groups; // 连续液核、液丝/大滴、雾滴。分量是 water 的分解，不能重复入账
    double k=0,alpha=0;
    FlightVector tail(double now) const;
    bool delay_segment=false;
    FlightVector sampled_wind;
    uint64_t bed_revision=0;
};

// 刚失去支撑的柱塞。独立于窗口和孔周水力网格，封孔也不能抹去离床水。
struct VerticalStock {
    FlightSource source;
    sim::WaterParcel water;
    double area=0,down_speed=0,original=0;
};

struct Foam {
    double energy=0,air=0; // ∫hk dA、∫hα dA
    void add(Foam q,double weight=1.) {energy+=q.energy*weight; air+=q.air*weight;}
};
using FlightCell=std::pair<int,int>;
struct FlightWater {
    std::vector<FlightPacket> packets;
    std::vector<VerticalStock> columns;
    std::vector<WaterImpact> impacts;
    std::map<FlightCell,Foam> foam;
    std::map<FlightCell,double> wet_wall;
    void emit(const FlightSource &from,double begin,double end,sim::WaterParcel water);
    void advance(double start,double dt,const FlightScene &scene);
    void advance_stripes(double start,double dt,const FlightScene *scenes,int count,JobPool *pool);
    void transport(double dt,const FlightScene &scene);
    double volume() const;
    double vertical_volume() const;
    void shift_clock(double dt);
};

// 质量损失率 1/s。局部 A=Q/v，幕厚 A/W；圆柱的毛细时间按半径计算。
double breakup_rate(double area,double width,double speed,double relative_speed,double turbulence);
double flight_time(double height,double down_speed=0.);

} // namespace swe
