#pragma once

#include "macro_tile.h"
#include "sim/fold_contract.h"
#include <map>

class JobPool;

namespace swe {

// 复合库只在拓扑变化时合并一次拐点，单个 L0 分区直接引用已有的紧凑表。
struct ControlStorage {
    const MacroCurve *compact=nullptr;
    StorageCurve curve;
    void add(double bed,const Section &section,double area,double reference=0.,double gap=0.);
    void merge(const MacroCurve &storage);
    void finish();
    void extend(const std::map<double,double> &storage);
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
    // 顺逆两支以各自真实槛上可动库容为自变量，系数单位 1/s。
    double upstream=0.,downstream=0.,retained=0.;
    PortEvaluation evaluate(double hu,double hd,double mobile) const;
    AcceptedTransfer commit(double amount) const {return {from,to,amount};}
};

struct HydraulicGraph {
    struct Node {
        ControlStorage storage;
        double volume=0,input=0;
    };
    struct Accuracy {
        double head_error=0,flow_error=0;
        unsigned retries=0,events=0;
        std::array<double,5> crossing{};
    };
    struct Result : Accuracy {
        std::vector<double> volume;
        std::vector<AcceptedTransfer> transfers;
    };
    std::vector<Node> nodes;
    std::vector<HydraulicPort> ports;
    struct Motion {
        double x=0.,z=0.,weight=0.,u=0.,w=0.;
    };
    // x,z 为入流前总动量，weight 为入流前混合质量（以体积计）。
    bool mix(const Result &,std::vector<Motion> &,JobPool *pool=nullptr) const;
    void compile();
    // 仅允许向旧有节点和端口尾部追加，旧拓扑、库容与端口参数必须保持不变。
    void compile_appended();
    bool solve(double seconds,Result &result,JobPool *pool=nullptr) const;
private:
    struct Edge {size_t id,a,b;double held;};
    struct Component {
        std::vector<size_t> ids;
        std::vector<Edge> edges;
        struct Branch {
            size_t a,b,positive,negative;
            double ca,cb,ha,hb;
        };
        std::vector<Branch> branches;
        // 对称结构、非对称数值。只在图拓扑改变时排主元并建立填充位置。
        struct Arc {size_t node,slot;};
        struct Factor {size_t pivot;std::vector<Arc> later;};
        std::vector<Factor> elimination;
        std::vector<size_t> slots;
        size_t entries=0;
        void order();
        bool solve_large(const std::vector<double> &diag,std::vector<double> &rhs,
                         const std::vector<double> &au,const std::vector<double> &ad) const;
        bool factor(std::vector<double> &diagonal,std::vector<double> &rhs,
                    const std::vector<double> &au,const std::vector<double> &ad,
                    std::vector<double> &lower,std::vector<double> &upper) const;
        bool integrate(const HydraulicGraph &,double,Result &,Accuracy &) const;
    };
    std::vector<Component> components_;
    std::vector<size_t> component_of_;
    size_t compiled_ports_=0;
};

} // namespace swe
