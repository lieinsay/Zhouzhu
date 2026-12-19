#pragma once
#include "sim/water_parcel.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

struct IslandBodySnapshot;
namespace skyisle::island { class IslandBody3D; }
namespace swe {
struct DynamicWaterSnapshot;
struct RimOutlet;

enum class StreamKind : uint8_t { CliffMouth, RimSpill, SpillwayJet, CircularJet };
enum class LandingKind : uint8_t { Pending, CloudSea, WaterSurface, Ground };

struct Landing {
    LandingKind kind=LandingKind::Pending;
    double x=0,y=0,z=0;
};

struct StreamLipPoint {
    double x=0,z=0,y=0,nx=0,nz=0;
    double depth_m=0,speed_m_s=0,max_reach_m=0; // 抛距为 0 表示未遇到对壁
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
};
using Waterfall=FreeFallStream;

struct StripRange {
    size_t stream_index=0;
    size_t vertex_offset=0,vertex_count=0;
    size_t index_offset=0,index_count=0;
};

struct WaterfallMesh {
    using Point=std::array<float,3>;
    using UV=std::array<float,2>;
    using Attribute=std::array<float,4>; // 横向坐标、下落时间份额、强度、顶缘水位差
    std::vector<Point> positions,normals;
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
    double min_drop_m=25.,min_flow_m3s=.5;
    int max_triangles=1600;
    double min_power_m4s=0.; // 落差 × 流量，0 表示只用原流量门槛
    bool accepts(const FreeFallStream &f) const {
        return f.drop>=min_drop_m && f.flow>0. && (f.flow>=min_flow_m3s ||
                (min_power_m4s>0. && f.drop*f.flow>=min_power_m4s)) &&
                (f.strength>0. || (!f.measured && f.kind==StreamKind::CliffMouth));
    }
};

struct WaterfallMistMesh {
    std::vector<WaterfallMesh::Point> positions,normals;
    std::vector<WaterfallMesh::UV> uvs;
    std::vector<WaterfallMesh::Attribute> attributes; // u、v 份额，强度，透明度提示
    std::vector<int32_t> indices;
    std::vector<StripRange> strips;
    size_t dirty_first=0,dirty_end=0;
    void build(const std::vector<FreeFallStream> &streams,const MistBuildParams &params={});
    void update_attributes(const std::vector<FreeFallStream> &streams);
};

// 只消费已发布的外排断面。水幕没有体积、碰撞体或自己的物理时钟。
struct WaterfallFlow {
    std::vector<Waterfall> falls;
    void add_island(const IslandBodySnapshot &snapshot);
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
};
} // namespace swe
