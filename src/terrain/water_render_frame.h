#pragma once

#include "dynamic_water_mesh.h"
#include "flight_water.h"
#include <memory>

namespace swe {
struct WaterProfile;

// 与 Godot 解耦。四类面共用一个局部原点、米制坐标和同一份流动光学属性。
enum class WaterLayer { Bed, Core, Droplets, Mist, Splash, Well };
enum class LiquidProfile : uint8_t { Sheet, Pulse, Lip, Throat, Pool };

struct WaterRenderVertex {
    using V3=std::array<float,3>;
    V3 position{},normal{},velocity{};
    float thickness=0,alpha=0,k=0;
    float across=0,age=0,weight=1,density=0;
    float longitudinal=0; // 水幕的落距份额，滴和雾的弧长份额
    float lateral=0; // 水幕有符号横距 / 半宽，脉冲水团的截面坐标
    LiquidProfile profile=LiquidProfile::Sheet;
    float front_age=0; // 自由水幕的在途前锋年龄，零表示有下一段接续或已触地
    WaterLayer layer=WaterLayer::Bed;
    bool lining=false; // 闭壳背面和侧边。与外表面共用光程、批次及 GPU 布局。
};
struct WaterTriangles {
    std::vector<WaterRenderVertex> points; // 三点一面，固定 GPU 索引顺序
    int triangles() const { return int(points.size()/3); }
    void triangle(const WaterRenderVertex &a,const WaterRenderVertex &b,const WaterRenderVertex &c);
};

struct WaterAtlas {
    // 第 0 项为湖数、河段数，随后依湖号存水头增量，依河号存链距表的首地址和长度。
    using Texel=std::array<float,4>;
    static constexpr int width=256;
    std::vector<Texel> texels;
    void build(const std::vector<WaterProfile> &profiles);
    Texel sample(int lake,int reach,double station) const;
};
struct WaterFieldCache {
    uint64_t version=0;
    double x=0,z=0;
    std::vector<double> bed;
    SolidSamples solid;
    std::vector<uint8_t> barrier;
    std::vector<float> moisture;
    double time=0;
};

struct WaterRenderFrame {
    static constexpr bool casts_shadows=false;
    static constexpr int bed_limit=21600, outer_limit=7000, fall_limit=3456, mist_limit=1536;
    static constexpr int margin=80,side=256+2*margin;
    uint64_t revision=0;
    std::vector<uint8_t> shore; // RG 湿痕及淹没度，B 实际覆盖权重，A 岩壁接触
    WaterFieldCache cache;
    double x=0,y=0,z=0;
    WaterTriangles bed,outer,liquid,mist;
    WaterAtlas atlas;
    struct Joint { WaterRenderVertex bed,core; };
    std::vector<Joint> joints;
    std::array<double,3> mass{};
    struct Contact { FlightVector point; double radius,wet; };
    std::vector<Contact> contacts;
    double impact_power=0;
    int flight_runs=0,rock_stops=0,curtains=0,closed_slugs=0,pulses=0;
    int triangles() const {return bed.triangles()+outer.triangles()+liquid.triangles()+mist.triangles();}
    void build(const DynamicWaterSnapshot &s,const FlightWater &flight,const WaterFieldCache *old=nullptr,
               double focus_x=NAN,double focus_z=NAN,const DynamicBedSampler *local_bed=nullptr);
    void build_flight(const DynamicWaterSnapshot &s,const FlightWater &flight,const DynamicWaterMesh &surface);
};

// 顶点区为 float3 + 两个八面体编码，属性区依次为 UV、UV2、CUSTOM0、CUSTOM1。
struct WaterUpload {
    static constexpr size_t attribute_size=48;
    std::vector<uint8_t> vertices,attributes;
    int count=0;
    static int capacity_for(int used,int previous,int target,bool fixed);
    std::vector<uint8_t> indices() const;
    void pack(const WaterTriangles &mesh,int capacity=0);
    struct Range { size_t offset=0,size=0; };
    static Range dirty(const uint8_t *prior,const uint8_t *next,size_t bytes,size_t align);
};
} // namespace swe
