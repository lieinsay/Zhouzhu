#pragma once

#include "macro_tile.h"
#include "sim/fold_contract.h"

namespace swe {

// 复合库只在拓扑变化时合并一次拐点，单个 L0 分区直接引用已有的紧凑表。
struct ControlStorage {
    const MacroCurve *compact=nullptr;
    StorageCurve curve;
    void add(double bed,const Section &section,double area);
    void merge(const MacroCurve &storage);
    void finish();
    double stored(double head) const;
    MacroCurve::Level level(double volume) const;
};

struct PortEvaluation {
    double q=0,du=0,dd=0,mobile_volume_m3=0,next_event_s=sim::GuardSet::never;
    std::array<double,5> guard{};
};

struct AcceptedTransfer {
    size_t from,to;
    double volume;
};

struct HydraulicPort {
    static constexpr size_t outside=size_t(-1);
    enum Kind { River, Gate, Shaft, Bank, Pump, Conduit } kind=River;
    size_t from=0,to=outside;
    double sill=0,width=0,reference=0,tail=0,flow=0,gain=0,opening=1;
    // 孔口局部状态不持有第二份库存。多个湿周条带共享同一竖向控制体。
    const DrainShaftState *shaft=nullptr;
    struct Rim {double sill,width,normal;};
    std::vector<Rim> rim;
    double share=1,normal=0,head_ratio=1.;
    bool characteristic=false;
    PortEvaluation evaluate(double hu,double hd,double mobile) const;
    AcceptedTransfer commit(double amount) const {return {from,to,amount};}
};

struct HydraulicGraph {
    struct Node {
        ControlStorage storage;
        double volume=0,input=0;
    };
    struct Result {
        std::vector<double> volume;
        std::vector<AcceptedTransfer> transfers;
        double head_error=0,flow_error=0;
        unsigned retries=0,events=0;
        std::array<double,5> crossing{};
    };
    std::vector<Node> nodes;
    std::vector<HydraulicPort> ports;
    void compile();
    bool solve(double seconds,Result &result) const;
private:
    struct Edge {size_t id,a,b;double held;};
    struct Component {
        std::vector<size_t> ids;
        std::vector<Edge> edges;
        bool integrate(const HydraulicGraph &,double,Result &) const;
    };
    std::vector<Component> components_;
};

} // namespace swe
