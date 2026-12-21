#pragma once

#include "sim/fold_contract.h"
#include "sim/sim_ports.h"

#include <array>
#include <vector>

namespace swe {

struct FoldReport {
    sim::FoldState state=sim::FoldState::Unfolded;
    sim::GuardSet guards;
    double margin=1.,cooldown=0.,stage_error=0.,flux_error=0.;
    uint64_t jumps=0,cycles=0,retries=0;
    unsigned events=0;
    std::array<double,5> crossing_s{};
    bool tripped=false;
    double transition_ms=0.;
};

// 一个端口在一段控制相位内的实测常量，或无补给、定面积的淹没底孔。
// 对带滞回的浮球，stop_m3 是该相位的切换水位对应的库容。
struct WaterPhase {
    double seconds=0,in_m3s=0,out_m3s=0,power_w=0;
    double stop_m3=sim::GuardSet::never;
};

struct PortIntegral {
    double dt=0,in_m3=0,out_m3=0,work_j=0;
    bool hit=false;
};

struct StorageLaw {
    double area_m2=1,capacity_m3=sim::GuardSet::never;
    double orifice_m2=0,cd=.62;
    PortIntegral integrate(double v,const WaterPhase &port,double requested,
                           const sim::GuardSet &guards={}) const;
};

// 相位时长可由定时信号给出，也可由高低水位切换。实测两圈的相位、
// 通量、功和水位包络一致才能锁定。改变输入版本即丢弃旧的周期证书。
class PeriodicPort {
public:
    struct Cycle {
        double seconds=0,in=0,out=0,work=0,start=0,low=0,high=0;
        std::vector<PortIntegral> trace;
    };
    explicit PeriodicPort(std::vector<WaterPhase> phases);
    void invalidate();
    PortIntegral advance(const StorageLaw &storage,double v,double requested,
                         sim::GuardSet guards={},bool fold=true);
    const Cycle &cycle() const { return observed_; }
    double phase_s() const { return current_.seconds; }
    const FoldReport &report() const {return report_;}
private:
    std::vector<WaterPhase> phases_;
    size_t index_=0;
    double expected_=sim::GuardSet::never;
    PortIntegral partial_;
    Cycle current_,observed_;
    FoldReport report_;
    sim::GuardBound excursion_{1.,.8,-1.,-.8,3.};
};

} // namespace swe
