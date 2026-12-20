#pragma once
#include "sim/water_parcel.h"
#include <array>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <type_traits>
#include <cstring>
#include <cmath>

struct IslandBodySnapshot;
namespace skyisle::island { class IslandBody3D; }
namespace swe {
struct DynamicWaterSnapshot;
struct RimOutlet;

enum class StreamKind : uint8_t { CliffMouth, RimSpill, SpillwayJet, CircularJet };
enum class LandingKind : uint8_t { Pending, CloudSea, WaterSurface, Ground, Wall };

struct Landing {
    LandingKind kind=LandingKind::Pending;
    double x=0,y=0,z=0;
};

struct StreamLipPoint {
    double x=0,z=0,y=0,nx=0,nz=0;
    double depth_m=0,speed_m_s=0,max_reach_m=0; // 抛距为 0 表示未遇到对壁
    double flow_m3s=0, slope=0; // 实测面流量及顺流方向的上游水面坡度
};

// 同一连续发射时段的在途包络。上下端均从库存读取，断流间隙单独成带。
struct FlightRange {
    bool tracked=false,detached=false;
    double top=0,front=0,dx=0,dz=0,tail_x=0,tail_z=0;
    double core=0,drops=0,mist=0,volume=0;
    double spray_top=0,spray_front=0,spray_x=0,spray_z=0,spray_tail_x=0,spray_tail_z=0;
    std::array<float,9> broken{};
    float breakup(double fraction) const {
        const double u=std::clamp(fraction,0.,1.)*(broken.size()-1);
        const int row=std::min(int(broken.size()-2),int(u));
        return float(broken[row]+(broken[row+1]-broken[row])*(u-row));
    }
    bool visible() const {return !tracked || (volume>0 && front>top);}
    bool matches(const FlightRange &b) const {
        if (tracked!=b.tracked || visible()!=b.visible() || (core>0)!=(b.core>0)) return false;
        if (!tracked) return true;
        // 沿用过唇断面的几何精度。首段、断开的尾端及短段始终按实际端点重建。
        if (top!=b.top || tail_x!=b.tail_x || tail_z!=b.tail_z) return false;
        const double tolerance=top>0. || front<1. || b.front<1. ? 0. : .02;
        return std::abs(front-b.front)<=tolerance && std::abs(dx-b.dx)<=tolerance &&
            std::abs(dz-b.dz)<=tolerance && std::abs(spray_front-b.spray_front)<=tolerance &&
            std::abs(spray_top-b.spray_top)<=tolerance && std::abs(spray_x-b.spray_x)<=tolerance &&
            std::abs(spray_z-b.spray_z)<=tolerance && std::abs(spray_tail_x-b.spray_tail_x)<=tolerance &&
            std::abs(spray_tail_z-b.spray_tail_z)<=tolerance;
    }
};

struct FreeFallStream {
    int island=-1, reach=-1; // 新溢口没有天然河段号
    double x=0,z=0,y=0,nx=0,nz=0,width=0,reference=0;
    double flow=0,strength=0,lift=0;
    bool measured=false;
    double drop=0,speed=0;
    StreamKind kind=StreamKind::CliffMouth;
    std::vector<StreamLipPoint> lip;
    bool closed_loop=false;
    double radius_m=0;
    sim::WaterFlux flux{};
    Landing landing{};
    double max_reach_m=0;
    double liquid_end_frac=1;
    bool shaft_jet=false;
    uint64_t shaft_id=0;
    FlightRange flight;
};
using Waterfall=FreeFallStream;

struct Breakup {
    double thickness_m, onset_m, break_m, end_fraction, end_m;
    double progress(double down) const;
};
Breakup waterfall_breakup(const FreeFallStream &f);

// 两条上传路径共用 CPU 顶点布局及同一套 16 位索引签名。
constexpr uint64_t waterfall_hash_seed=14695981039346656037ull;
inline uint64_t waterfall_hash_index(uint64_t hash,uint16_t index) {
    constexpr uint64_t prime=1099511628211ull;
    return ((hash^(index&255))*prime^(index>>8))*prime;
}

struct StripRange {
    size_t stream_index=0;
    size_t vertex_offset=0,vertex_count=0;
    size_t index_offset=0,index_count=0;
};

struct WaterfallMesh {
    using Point=std::array<float,3>;
    using UV=std::array<float,2>;
    using Attribute=std::array<float,4>; // 横向坐标、破碎进度、强度、顶缘水位差
    std::vector<Point> positions,normals;
    // 无风时的平面位置、起裂后积分得到的受风秒数。只在 CPU 建网使用。
    struct WindOrigin { float x,z,seconds,nx,nz,shore_x,shore_z; };
    std::vector<WindOrigin> wind_origin;
    void apply_wind(double vx,double vz);
    std::vector<Attribute> tangents; // 沿 U 的单位切线及 V 手性
    std::vector<Attribute> attributes;
    std::vector<UV> uvs,uv2s;
    std::vector<int32_t> indices;
    std::vector<StripRange> strips;
    int vertices_per_strip=0;
    size_t dirty_first=0, dirty_end=0;
    void build(const std::vector<Waterfall> &falls);
    void build(std::vector<Waterfall> &falls);
    void update_attributes(const std::vector<Waterfall> &falls);
};

struct MistBuildParams {
    double wind_x=0,wind_z=0;
    double min_drop_m=12.,min_flow_m3s=.08;
    int max_triangles=1600;
    double eye_x=0,eye_z=0;
    bool has_eye=false;
    bool accepts(const FreeFallStream &f) const;
};

struct WaterfallMistMesh {
    std::vector<WaterfallMesh::Point> positions,normals;
    std::vector<WaterfallMesh::Attribute> tangents;
    std::vector<WaterfallMesh::UV> uvs;
    std::vector<WaterfallMesh::Attribute> attributes; // 开链负宽度（闭环 u）、垂降份额、强度、密度
    std::vector<int32_t> indices;
    std::vector<StripRange> strips;
    size_t dirty_first=0,dirty_end=0;
    void build(const std::vector<FreeFallStream> &streams,const MistBuildParams &params={});
    void update_attributes(const std::vector<FreeFallStream> &streams);
};

struct WaterfallLayout {
    uint64_t packed_format=0;
    uint32_t stride=0,uv=0,uv2=0,custom=0;
    bool valid(bool liquid) const {
        return uv==0 && (!liquid || uv2==8) && custom==(liquid ? 16u : 8u) && stride==custom+16;
    }
};
template<class Data>
void pack_waterfall_attribute(uint8_t *dst,const WaterfallLayout &layout,const Data &m,size_t i) {
    std::memcpy(dst+layout.uv,m.uvs.data()+i,sizeof(m.uvs[0]));
    if constexpr (std::is_same_v<Data,swe::WaterfallMesh>)
        std::memcpy(dst+layout.uv2,m.uv2s.data()+i,sizeof(m.uv2s[0]));
    std::memcpy(dst+layout.custom,m.attributes.data()+i,sizeof(m.attributes[0]));
}

struct WaterfallTopology {
    int vertex_count=0,index_count=0;
    uint64_t index_hash=0;
    bool matches(const WaterfallTopology &other) const {
        return index_count>0 && vertex_count==other.vertex_count && index_count==other.index_count &&
               index_hash==other.index_hash;
    }
};

// 只消费已发布的外排断面。水幕没有体积、碰撞体或自己的物理时钟。
struct WaterfallFlow {
    std::vector<Waterfall> falls;
    void add_island(const IslandBodySnapshot &snapshot);
    void track_flight(int island,const struct FlightWater &water,double now);
    void retain_outlets(const std::vector<RimOutlet> &outlets);
    void update(int island,const std::vector<RimOutlet> &outlets,double time_s,
                const DynamicWaterSnapshot *fine=nullptr,
                const skyisle::island::IslandBody3D *body=nullptr);

private:
    struct Spill { Waterfall fall; double age=0; };
    std::vector<Spill> spills;
    // 仅在精细窗接管天然口期间保存被覆盖的岸线，移窗后恢复原断面。
    std::vector<Waterfall> coast_profiles;
    double last_s=0;
};

struct WaterfallBatch {
    WaterfallFlow field;
    WaterfallMesh mesh;
    WaterfallMistMesh mist_mesh;
    void build_mist(const MistBuildParams &params={}) { mist_mesh.build(field.falls,params); }
    enum class Change { none, attributes, topology };
    Change accept(int island,const WaterfallFlow &published);
    // 断面一致时只同步已由发布帧汇总好的可变属性。
    bool same_sections(const WaterfallFlow &published,bool &unchanged) const;
    Change refresh_attributes(const WaterfallFlow &published);
};
} // namespace swe
