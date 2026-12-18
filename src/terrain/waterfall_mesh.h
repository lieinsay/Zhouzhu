#pragma once
#include <array>
#include <cstdint>
#include <vector>

struct IslandBodySnapshot;
namespace skyisle::island { class IslandBody3D; }
namespace swe {
struct DynamicWaterSnapshot;
struct RimOutlet;

struct Waterfall {
    int island=-1, reach=-1; // 新溢口没有天然河段号
    double x=0,z=0,y=0,nx=0,nz=0,width=0,reference=0;
    double flow=0,strength=0,lift=0;
    bool measured=false;
    double drop=0,speed=0;
};

struct WaterfallMesh {
    using Point=std::array<float,3>;
    using Attribute=std::array<float,4>; // 横向坐标、下落时间份额、强度、顶缘水位差
    std::vector<Point> positions,normals;
    std::vector<Attribute> attributes;
    std::vector<int32_t> indices;
    int vertices_per_strip=0;
    size_t dirty_first=0, dirty_end=0;
    void build(const std::vector<Waterfall> &falls);
    void update_attributes(const std::vector<Waterfall> &falls);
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
    double last_s=0;
};

struct WaterfallBatch {
    WaterfallFlow field;
    WaterfallMesh mesh;
    enum class Change { none, attributes, topology };
    Change accept(int island,const WaterfallFlow &published);
};
} // namespace swe
