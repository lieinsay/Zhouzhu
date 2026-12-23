#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "building_piece.h"

namespace human::building {

using FacilityId = uint64_t;
using DebrisId = uint64_t;
using RoomId = uint32_t;
using SuiteId = uint32_t;

// 房间物理环境护盾（房间本身无任何固有经济功能，仅提供环境屏蔽与协同作用域）
struct RoomShield {
    float rain_shield = 0.0f;     // [0, 1] 遮雨防潮度（< 0.5 且下雨时触发怕潮物资霉变）
    float thermal_shield = 0.0f;  // [0, 1] 保温隔热度
    float security_shield = 0.0f; // [0, 1] 防盗与领地封闭度（出现 BreachHole 时骤降）
};

// 三种统一空间形态共用同一个 Facility 控制体模型：
//   ΔStock = Flux_in - Flux_out + Reaction_internal
enum class FacilityForm : uint8_t {
    IndoorPlaced = 0,        // 室内/露天小摆件（木箱、铁砧、床铺、火塘、酿酒缸；借用所在 Room 的护盾）
    StandaloneStructure = 1, // 独立大型构筑物即设施本身（高脚大圆粮囤、大砖窑、炼铁高炉、水井、水塔；自带外壳护盾与外部交互口）
    EnclosedVolume = 2,      // 封闭体容积仓（在严实封闭房间门洞/槽位装上溜粮闸口或水池阀门，激活整间三维净空为巨型散装容器）
};

enum class FacilityPortKind : uint8_t {
    HumanAccess = 0,     // 人力存取/操作交互口（站位点在室外或相邻格）
    BulkSluice = 1,      // 散装溜粮闸口 / 卸料口
    FluidPipe = 2,       // 流体管口（合并回 main 后对接 sim::WaterParcel）
    MechanicalPower = 3, // 机械传动动力口（合并回 main 后对接 sim::PowerTransfer）
};

struct FacilityPort {
    uint32_t port_index = 0;
    FacilityPortKind kind = FacilityPortKind::HumanAccess;
    GridCell3 access_cell{}; // 操作者站立或管线接入的 2 m 格
    CardinalDir facing = CardinalDir::South;
};

struct ItemAmount {
    std::string item;
    double amount = 0.0;
};

// 设施内部变化规则（好箱子/短水管无化学变化，inputs/outputs 均为空；熔炉/窑为原料转成品；床/火塘输出恢复或热量）
struct FacilityProcessSpec {
    std::string recipe_tag;             // 工艺标识（如 "storage_only", "smelt_iron", "bake_brick", "hearth_heat", "sleep_rest", "draw_well"）
    std::vector<ItemAmount> inputs;     // 单周期消耗原料
    std::vector<ItemAmount> outputs;    // 单周期产出成品
    double cycle_seconds = 60.0;        // 单周期基准耗时（已含站位微操作折算）
    bool requires_operator = false;     // 是否需要人员值守/操作
    double power_kw_required = 0.0;     // 所需机械功率（0 表示无需外部动力，预留对接水轮）
    double heat_output_kw = 0.0;        // 对所在房间释放的热功率（火塘/窑炉）
    double rain_spoilage_per_day = 0.0; // 失去遮雨护盾且遇雨时的日损耗率（如干粮 -> spoiled_organic）
    std::string spoiled_item = "spoiled_organic";
};

struct Facility {
    FacilityId id = 0;
    std::string kind_key; // 例如 "chest", "anvil", "bed", "hearth", "granary_silo", "brick_kiln", "stone_well", "bulk_sluice_gate"
    FacilityForm form = FacilityForm::IndoorPlaced;

    // 空间锚定：
    // - IndoorPlaced: anchor_cell，span_x = span_z = 1
    // - StandaloneStructure: anchor_cell 为西北角，占据 [gx..gx+span_x-1] × [gz..gz+span_z-1]，高 stories_high 层
    // - EnclosedVolume: anchor_cell 为闸口外侧交互格，gate_edge 为安装闸口的墙边，绑定 gate 内侧的封闭 RoomId
    GridCell3 anchor_cell{};
    int16_t span_x = 1;
    int16_t span_z = 1;
    int16_t stories_high = 1;
    double base_y_m = 0.0;
    WallEdgeKey gate_edge{}; // 仅 EnclosedVolume 使用

    BuildMaterial material = BuildMaterial::Timber;
    float health = 1.0f;

    // 1. 肚子容积（Capacity）：base_capacity 为固有容积；EnclosedVolume 按绑定房间净空动态派生 effective_capacity
    double base_capacity = 20.0;
    double derived_volume_capacity = 0.0;
    bool volume_containment_intact = false; // EnclosedVolume 所绑定房间是否严实无破洞
    std::map<std::string, double> stocks;   // 当前真实库存（无全村虚空总库，一切物资皆在具体设施盒子里）

    // 2. 进出端口（Ports）
    std::vector<FacilityPort> ports;

    // 3. 内部变化规则（Process）
    FacilityProcessSpec process;

    // 独立构筑物自带护盾（StandaloneStructure 自身防雨防潮，无需外包房间）
    RoomShield built_in_shield{ 1.0f, 0.85f, 0.90f };

    // 内存瞬时派生关联（0 字节落盘）：当前所在的 RoomId 与有效环境护盾
    RoomId bound_room_id = 0; // 0 = 室外荒野或未绑定
    RoomShield effective_shield{};

    double effective_capacity() const noexcept {
        if (form == FacilityForm::EnclosedVolume) {
            return volume_containment_intact ? derived_volume_capacity : 0.0;
        }
        return std::max(0.0, base_capacity);
    }

    double total_stock() const noexcept {
        double sum = 0.0;
        for (const auto &kv : stocks) {
            if (kv.second > 0.0) {
                sum += kv.second;
            }
        }
        return sum;
    }

    double free_capacity() const noexcept {
        return std::max(0.0, effective_capacity() - total_stock());
    }

    double stock_of(const std::string &p_item) const noexcept {
        const auto it = stocks.find(p_item);
        return it != stocks.end() ? std::max(0.0, it->second) : 0.0;
    }

    bool occupies_cell(GridCell3 p_cell) const noexcept {
        if (form == FacilityForm::EnclosedVolume) {
            return false;
        }
        return p_cell.story >= anchor_cell.story &&
                p_cell.story < anchor_cell.story + std::max<int16_t>(1, stories_high) &&
                p_cell.gx >= anchor_cell.gx && p_cell.gx < anchor_cell.gx + std::max<int16_t>(1, span_x) &&
                p_cell.gz >= anchor_cell.gz && p_cell.gz < anchor_cell.gz + std::max<int16_t>(1, span_z);
    }
};

// 灾害/攻城/砸墙导致粮仓或储物设施损毁破壁时，就地按真实存量生成的混杂废墟物资堆（DebrisPile）
struct DebrisPile {
    DebrisId id = 0;
    GridCell3 cell{};
    double base_y_m = 0.0;
    std::map<std::string, double> items;

    double total_amount() const noexcept {
        double s = 0.0;
        for (const auto &kv : items) {
            if (kv.second > 0.0) {
                s += kv.second;
            }
        }
        return s;
    }
};

} // namespace human::building
