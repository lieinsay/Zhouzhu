#pragma once

#include <cstdint>
#include <optional>
#include <cmath>
#include <limits>

// 颗粒相对淹没和深潭过流面积是两种独立的损失。仅前者在浅水时随 R 减小而增大。
struct HydraulicDrag {
    double grain_k=0., pool_n2=0., bankfull_m=0.;
    bool active() const { return grain_k>0. || pool_n2>0.; }
    bool operator==(const HydraulicDrag &b) const {
        return grain_k==b.grain_k && pool_n2==b.pool_n2 && bankfull_m==b.bankfull_m;
    }
    double extra_n2(double radius) const {
        if (radius<=0. || !active()) return 0.;
        const double r=std::cbrt(radius);
        const double power=radius*r*r;
        // 极薄膜只防浮点除零，不对真实水深或速度设限。
        const double grain=grain_k>0. ? grain_k/(power+grain_k/std::sqrt(std::numeric_limits<double>::max())) : 0.;
        if (pool_n2==0. || radius<=bankfull_m) return grain+pool_n2;
        const double ratio=bankfull_m/radius;
        return grain+pool_n2*ratio*std::cbrt(ratio*ratio);
    }
};

// 矩形主槽沿网格轴延伸，bed_y 为槽底。给出整个断面的宽度和横向中心世界坐标，
// 由求解器按单元实际覆盖裁出每格所占部分。相邻格可描述同一物理断面。
struct BedChannel {
    enum class Axis { x, z };
    Axis axis = Axis::x;
    double center_m = 0.0; // 沿 X 的槽填世界 Z，沿 Z 的槽填世界 X
    double width_m = 0.0;
    double bank_height_m = 0.0; // 槽底至岸肩
    // 斜穿格角的实测亚格槽。四个字节依西、东、北、南存六等分条带的首末位置。
    uint32_t apertures=0;
};

// 世界 X/Z 平面，Y 向上，长度单位 m。任一侧标明阻水即封闭该共享面。
struct DynamicBedSample {
    double bed_y = 0.0;
    bool valid_land = false;
    bool through_void = false;
    uint8_t surface_mat = 0;
    double manning_n = 0.0;
    double infiltration_m_s = 0.0;
    struct {
        bool west = false, east = false, north = false, south = false;
    } blocked;
    std::optional<BedChannel> channel;
    bool edited=false,dam=false,subcell=false;
    int16_t river_tx=0,river_tz=0; // 实测河轴单位切向，包括不宜设置水位坡度的短弯
    HydraulicDrag drag;
    // 在最后一列陆地上筑临崖堰，堰顶只约束外排面，列内仍按真实床面蓄水。
    double rim_crest=-std::numeric_limits<double>::infinity();

    // 淹没修正来自裸露的槽底。覆盖它的实体坝面不再具有坝身下的深潭和卵石。
    HydraulicDrag exposed_drag() const { return dam ? HydraulicDrag{} : drag; }
    double resistance(double radius) const {
        if (dam || !drag.active()) return manning_n;
        return std::sqrt(manning_n*manning_n+drag.extra_n2(radius));
    }

    bool holds_water() const { return valid_land && !through_void; }
};

// 版本涵盖床高、开口、材质和边界。定床求解器只在构造时借用采样器，
// 持有同一版本的格心快照。岛缘和贯穿洞均可接收外排，自身不存水。
class DynamicBedSampler {
public:
    virtual ~DynamicBedSampler() = default;
    virtual uint64_t terrain_version() const = 0;
    virtual DynamicBedSample sample(double x, double z) const = 0;
    // 窄槽可能只穿过格子一角。提供足迹宽度供适配器做相交查询。
    virtual DynamicBedSample sample_cell(double x, double z, double /*cell_m*/) const { return sample(x, z); }
    // 仅当整个正方形内所有细格均与返回值相同时才能返回 true。
    // 无法证明均匀性时默认逐级细查，不能从少数等高点推断没有窄堤。
    virtual bool uniform_patch(double /*x*/, double /*z*/, double /*span_m*/, DynamicBedSample &) const {
        return false;
    }
};
