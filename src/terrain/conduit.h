#pragma once
#include "macro_tile.h"
#include <functional>
#include <map>

namespace swe {

enum class PortalType : uint8_t { sink, spring, cut };

struct ConduitSection {
    double x=0,z=0,arc_m=0,length_m=0,invert=0,crown=0;
    double area_m2=0,capacity_m3=0,initial_m3=0,resistance=0;
    bool column=false; // 顶底由三维晶洞实际截露量得，截面积恒为一个格
};

struct ConduitPortal {
    uint32_t section=0;
    PortalType type=PortalType::cut;
    double x=0,z=0,bed=0;
    bool drain=false;
    double surface_head=0,pipe_head=0,flow_m3s=0; // 正号为地表入管
    double in_m3=0,out_m3=0,removed_m3=0;
};

struct Conduit {
    int id=-1;
    uint8_t kind=0;
    std::shared_ptr<const std::vector<ConduitSection>> path;
    std::vector<double> volumes;
    std::vector<ConduitPortal> portals;
    double initial_m3=0,in_m3=0,out_m3=0,removed_m3=0;
    double current_m3() const;
    double residual_m3() const;
};

struct ConduitAudit {
    double initial_m3=0,current_m3=0,in_m3=0,out_m3=0,removed_m3=0,exchange_m3s=0;
    double residual_m3() const;
};

struct ConduitState {
    std::map<int,Conduit> active;
    ConduitAudit audit() const;
    void validate() const;
};

// 可动量始终按当前唯一的地表所有者计算，宏观用 V(H)-V(槛)，精细用 4 m² 水柱。
struct SurfacePort {
    double bed=0,head=0,mobile_m3=0;
};
using PortRead=std::function<SurfacePort(const ConduitPortal &,double)>;
using PortWrite=std::function<void(const ConduitPortal &,double)>; // 正号为加给地表的体积

class ConduitNetwork {
    std::shared_ptr<const skyisle::island::IslandBody3D> body_;
    std::map<TileKey,std::vector<int>> endpoints_;
    std::map<int,std::vector<ConduitPortal>> cuts_;
    std::set<TileKey> required_;
    void activate(int id,const Conduit *prior=nullptr);
public:
    ConduitState state;
    void configure(const MacroTerrain &terrain);
    void visit(TileKey key);
    void inherit(const ConduitState &old);
    void restore(const ConduitState &saved);
    const auto &required() const { return required_; }
    void step(double dt,const PortRead &read,const PortWrite &write);
    static Conduit make(const skyisle::island::SubsurfaceCavity &cavity);
    static void advance(Conduit &c,double dt,const PortRead &read,const PortWrite &write);
};
} // namespace swe
