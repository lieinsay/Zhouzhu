#pragma once

#include "tiled_macro_water.h"
#include <string_view>

namespace swe {

struct WaterIdentity {
    uint64_t seed = 0;
    int64_t node = 0;
    int32_t island = 0;
    uint64_t terrain_version = 0, hydro_version = 0;
    double opening_day = 0.0;
};

struct DynamicWaterState {
    struct Zone {
        uint32_t index;
        double volume, vx, vz, signal, distance;
        bool awake, opened;
    };
    struct Page {
        TileKey key;
        uint32_t zone_count;
        std::vector<Zone> changes;
    };
    struct Flow { uint32_t index; double value; };
    struct Outlet { uint32_t index; double flow, volume; };
    // 库存只有分区一份。同刻回访用无量纲格内分配比例重现未消散的波形。
    struct Shape { uint32_t site; double fraction, vx, vz; };

    WaterIdentity id;
    double calendar_day = 0.0, center_x = 0.0, center_z = 0.0;
    bool follow = true, sparse = false, has_shape = false;
    bool event_clock=false,settled=false;
    std::bitset<256> disturbed;
    WaterWorks works;
    MacroBudget budget;
    FlightWater flight;
    std::vector<DrainShaftState> drains;
    ColumnState columns;
    ConduitState conduits;
    std::array<double,7> corrections{};
    std::vector<Page> pages; // 接管顺序确定跨块共享面的编号
    uint32_t face_count = 0, outlet_count = 0;
    std::vector<Flow> flows;
    std::vector<Outlet> outlets;
    std::vector<Shape> shape;
    // 可选 W2F1。分区库存与比例不变，保留除法往返会损失的原始位以及保护区的子格状态。
    struct Detail { uint32_t page,site; State water; };
    std::vector<State> exact;
    std::vector<Detail> detail;
    std::vector<std::pair<double,double>> protected_windows;
};

constexpr size_t water_file_limit = 256ull<<20;
uint32_t water_crc32(std::string_view bytes);
void validate_water_state(const DynamicWaterState &state,const WaterIdentity &expected);
std::string encode_water_state(const DynamicWaterState &state);
DynamicWaterState decode_water_state(std::string_view bytes,const WaterIdentity &expected);

// Godot 扩展与数值核使用不同的 MSVC 异常基类配置。所有可能抛出的
// 二进制校验和库存折算在本模块内结束，只交接已经完成的值或错误消息。
bool try_read_water_state(std::string_view bytes,const WaterIdentity &expected,
                          DynamicWaterState &out,std::string &error);
bool try_export_water_state(const MacroFrame &frame,const WaterIdentity &id,bool follow,
                            DynamicWaterState &out,std::string *encoded,std::string &error);

} // namespace swe
