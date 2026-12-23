#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace zhouzhu::kernel {

// 纯 C++17 生态与天然矿脉点位只读采样结果（零 Godot 头文件）
// landcover_code 与纯自然地表码一致：0 虚空 / 1 崖缘 / 2 裸岩 / 3 高山草甸 / 4 乔木林 / 5 灌丛 / 6 草甸 / 9 湿地 / 10 河 / 11 湖
struct EcologyPointSample {
    bool valid = false;
    uint8_t landcover_code = 0;
    double forest_01 = 0.0;
    double shrub_01 = 0.0;
    double grass_01 = 0.0;

    // 天然矿产六项核心品位（[0, 1]，源自非火山成因地质与水土过程）
    double ore_01 = 0.0;
    double stone_01 = 0.0;
    double clay_01 = 0.0;
    double gravel_01 = 0.0;
    double placer_01 = 0.0;
    double sulfur_01 = 0.0;
    double salt_01 = 0.0;
};

// 天然泉眼、温泉、岩洞及矿体露头/斑块记录
struct NaturalDepositRecord {
    int32_t id = 0;
    std::string kind;      // 如 "spring" / "hotspring" / "saltspring" / "cave" / "timber" / "ore" / "stone" ...
    std::string subtype;   // ASCII 或中文亚类描述
    int32_t island_id = -1;
    double x_m = 0.0;
    double z_m = 0.0;
    double elev_m = 0.0;
    double grade_01 = 0.0;
    std::string grade_key; // "hi" / "mid" / "lo"
    double area_km2 = 0.0;
};

// 给定半径内天然林木与矿石可采储量汇总
struct EcologyReserveSummary {
    double timber_reserve = 0.0;
    double ore_reserve = 0.0;
    double stone_reserve = 0.0;
    double clay_reserve = 0.0;
    double gravel_reserve = 0.0;
    double placer_reserve = 0.0;
    double sulfur_reserve = 0.0;
    double salt_reserve = 0.0;
    int32_t forest_cells = 0;
    int32_t deposit_count = 0;
};

// 生态与天然矿脉服务对外导出的只读抽象契约（CONTRACT_ECOLOGY_RESOURCE，零 Godot 头文件）
class IEcologyResourceView {
public:
    virtual ~IEcologyResourceView() = default;

    virtual EcologyPointSample sample_ecology(double x_m, double z_m) const = 0;
    virtual const std::vector<NaturalDepositRecord> &deposits() const = 0;
    virtual EcologyReserveSummary query_reserves_in_radius(double x_m, double z_m, double radius_m) const = 0;
    virtual std::string view_name() const { return "IEcologyResourceView"; }
};

} // namespace zhouzhu::kernel
