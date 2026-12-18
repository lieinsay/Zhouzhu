#pragma once

#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>

#include <atomic>
#include <map>
#include <memory>
#include <vector>
#include "support/job_pool.h"

namespace swe { struct DynamicWaterSnapshot; }

// 每个可见面板独立计时。工作线程只持有发布帧和只读床面页，不借用场景或纹理。
class WaterMapLayer {
public:
    using Frame=std::shared_ptr<const swe::DynamicWaterSnapshot>;
    struct Flow { float x,z,vx,vz,depth; };
    struct Page {
        double x=0,z=0;
        godot::Ref<godot::ImageTexture> texture;
        godot::PackedByteArray pixels;
    };
    struct Bed;
    enum class Style { Geography, Depth };
    explicit WaterMapLayer(Style mode):style(mode) {}
    ~WaterMapLayer();
    void clear();
    void suspend();
    bool refresh(const Frame &frame);
    godot::Dictionary stats() const;
    const std::map<int64_t,Page> &pages() const { return macro; }
    const Page &patch() const { return fine; }
    const Frame &sample() const { return source; }
    const std::vector<Flow> &currents() const { return flows; }
    static constexpr double interval_s=.30;
    static constexpr double min_speed=.05;
    static constexpr int heat_colors[][3]={{144,219,226},{54,185,206},{31,132,197},{54,85,179},{99,60,156}};
    static constexpr double depth_edges[]={.08,.25,1.,3.,6.};

private:
    const Style style;
    Frame source;
    Page fine;
    std::map<int64_t,Page> macro;
    std::map<int64_t,std::shared_ptr<const Bed>> beds;
    std::vector<Flow> flows;
    std::unique_ptr<JobPool> jobs;
    std::shared_ptr<std::atomic_bool> cancel;
    uint64_t revision=0,window=0,bed=0,works=0,last_usec=0,refreshes=0,completed=0;
    uint64_t newly_wet=0,newly_dry=0,macro_changes=0,builds=0,reuses=0;
    int wet_fine=0,wet_macro=0,partial=0;
    size_t bed_bytes=0;
    double worker_ms=0,first_ms=0,peak_ms=0,main_ms=0,max_main_ms=0;
    bool force=true;
};
