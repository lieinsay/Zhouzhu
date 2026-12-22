#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace human::building {

// 统一建造构件空间晶格常量（玩家沙盒搭建与 NPC 建筑群生长共用同一套 2 m 模数）
constexpr double CELL_M = 2.0;
constexpr double STORY_H_M = 2.8;
constexpr int CHUNK_CELLS = 16; // 16 × 2 m = 32 m 脏块粒度（与地表留痕及经济摘要对齐）
constexpr double CHUNK_M = CELL_M * CHUNK_CELLS;

struct GridCell3 {
    int32_t gx = 0;
    int32_t gz = 0;
    int16_t story = 0;

    bool operator==(const GridCell3 &o) const noexcept { return gx == o.gx && gz == o.gz && story == o.story; }
    bool operator!=(const GridCell3 &o) const noexcept { return !(*this == o); }
    bool operator<(const GridCell3 &o) const noexcept {
        if (story != o.story) return story < o.story;
        if (gz != o.gz) return gz < o.gz;
        return gx < o.gx;
    }
};

struct Chunk2 {
    int32_t cx = 0;
    int32_t cz = 0;

    bool operator==(const Chunk2 &o) const noexcept { return cx == o.cx && cz == o.cz; }
    bool operator<(const Chunk2 &o) const noexcept { return cx != o.cx ? cx < o.cx : cz < o.cz; }
};

inline int32_t floor_div_i32(int32_t a, int32_t b) noexcept {
    int32_t q = a / b;
    int32_t r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) {
        --q;
    }
    return q;
}

inline Chunk2 chunk_of_cell(int32_t p_gx, int32_t p_gz) noexcept {
    return Chunk2{ floor_div_i32(p_gx, CHUNK_CELLS), floor_div_i32(p_gz, CHUNK_CELLS) };
}

inline Chunk2 chunk_of_world(double p_x, double p_z) noexcept {
    return Chunk2{
        static_cast<int32_t>(std::floor(p_x / CHUNK_M)),
        static_cast<int32_t>(std::floor(p_z / CHUNK_M))
    };
}

inline int32_t world_to_cell(double p_coord) noexcept {
    return static_cast<int32_t>(std::floor(p_coord / CELL_M));
}

inline double cell_center_x(int32_t p_gx) noexcept { return (static_cast<double>(p_gx) + 0.5) * CELL_M; }
inline double cell_center_z(int32_t p_gz) noexcept { return (static_cast<double>(p_gz) + 0.5) * CELL_M; }

// 结构材质（决定保温系数、耐久上限与外观色调，并支撑火灾/攻城损毁）
enum class BuildMaterial : uint8_t {
    ThatchWood = 0,  // 茅草细木（轻便、保温一般）
    Timber = 1,      // 榫卯木构（吊脚楼与林区常用）
    RammedEarth = 2, // 夯土版筑（厚重保温好）
    BrickStone = 3,  // 砖石砌体（高耐久、防潮防火）
};

inline float material_thermal_factor(BuildMaterial p_mat) noexcept {
    switch (p_mat) {
        case BuildMaterial::ThatchWood: return 0.72f;
        case BuildMaterial::Timber: return 0.80f;
        case BuildMaterial::RammedEarth: return 0.90f;
        case BuildMaterial::BrickStone: return 0.94f;
    }
    return 0.75f;
}

// 基础接地方式：支持 0 改地吊脚木桩架空（StiltPiers）与台基接地（PlinthBase）
enum class FoundationKind : uint8_t {
    None = 0,       // 无独立下部基础（如二层楼板或直接铺地）
    StiltPiers = 1, // 吊脚木桩架空：四角立柱顺原始斜坡插地，0 土方挖填即可在陡坡架平地板
    PlinthBase = 2, // 实心台基接地：石砌或夯土基座向下接顺原地面
};

enum class RoofKind : uint8_t {
    None = 0,
    Flat = 1,       // 平顶 / 晒台顶
    GableNS = 2,    // 南北坡双坡屋顶（脊沿东西）
    GableEW = 3,    // 东西坡双坡屋顶（脊沿南北）
    LeanToN = 4,    // 单坡披水（向北落水）
    LeanToE = 5,    // 单坡披水（向东落水）
    LeanToS = 6,    // 单坡披水（向南落水）
    LeanToW = 7,    // 单坡披水（向西落水）
    ThatchShed = 8, // 简易草棚顶（廊棚/柴棚）
};

enum class StairKind : uint8_t {
    None = 0,
    Ladder = 1, // 垂直木梯（连通本层 story 与上层 story + 1）
    StairN = 2, // 斜向木梯/石阶（向北升入 story + 1）
    StairE = 3,
    StairS = 4,
    StairW = 5,
};

// 2 m 格水平单元结构件（地板、基础、屋顶、楼梯/梯子）
// base_y_m 为该岛/聚落基准高程，层地板世界高程 = base_y_m + story * STORY_H_M。
struct CellPiece {
    GridCell3 cell{};
    double base_y_m = 0.0;
    bool has_floor = true;
    FoundationKind foundation = FoundationKind::None;
    RoofKind roof = RoofKind::None;
    StairKind stair = StairKind::None;
    BuildMaterial material = BuildMaterial::Timber;
    float floor_health = 1.0f;
    float roof_health = 1.0f;

    double floor_y() const noexcept { return base_y_m + static_cast<double>(cell.story) * STORY_H_M; }
    double ceiling_y() const noexcept { return floor_y() + STORY_H_M; }
    bool intact_floor() const noexcept { return has_floor && floor_health > 0.15f; }
    bool intact_roof() const noexcept { return roof != RoofKind::None && roof_health > 0.25f; }
};

// 格边墙体轴向：每格权威拥有北边墙（NorthEdge: z = gz * 2m）与西边墙（WestEdge: x = gx * 2m），
// 南边墙即 (gx, gz + 1) 的 NorthEdge，东边墙即 (gx + 1, gz) 的 WestEdge，杜绝双墙重叠。
enum class WallAxis : uint8_t {
    NorthEdge = 0, // 分隔 (gx, gz - 1) 与 (gx, gz)
    WestEdge = 1,  // 分隔 (gx - 1, gz) 与 (gx, gz)
};

// 四个罗盘朝向（0=北 -Z, 1=东 +X, 2=南 +Z, 3=西 -X）
enum class CardinalDir : uint8_t {
    North = 0,
    East = 1,
    South = 2,
    West = 3,
};

struct WallEdgeKey {
    int32_t gx = 0;
    int32_t gz = 0;
    int16_t story = 0;
    WallAxis axis = WallAxis::NorthEdge;

    bool operator==(const WallEdgeKey &o) const noexcept {
        return gx == o.gx && gz == o.gz && story == o.story && axis == o.axis;
    }
    bool operator<(const WallEdgeKey &o) const noexcept {
        if (story != o.story) return story < o.story;
        if (gz != o.gz) return gz < o.gz;
        if (gx != o.gx) return gx < o.gx;
        return static_cast<uint8_t>(axis) < static_cast<uint8_t>(o.axis);
    }
};

inline WallEdgeKey edge_of_cell_side(GridCell3 p_cell, CardinalDir p_side) noexcept {
    switch (p_side) {
        case CardinalDir::North: return WallEdgeKey{ p_cell.gx, p_cell.gz, p_cell.story, WallAxis::NorthEdge };
        case CardinalDir::West: return WallEdgeKey{ p_cell.gx, p_cell.gz, p_cell.story, WallAxis::WestEdge };
        case CardinalDir::South: return WallEdgeKey{ p_cell.gx, p_cell.gz + 1, p_cell.story, WallAxis::NorthEdge };
        case CardinalDir::East: return WallEdgeKey{ p_cell.gx + 1, p_cell.gz, p_cell.story, WallAxis::WestEdge };
    }
    return WallEdgeKey{ p_cell.gx, p_cell.gz, p_cell.story, WallAxis::NorthEdge };
}

enum class WallKind : uint8_t {
    None = 0,
    SolidWall = 1,           // 实心承重/围护墙
    Doorway = 2,             // 门洞（含门扇与动态门锁状态，锁门不改物理连通图拓扑）
    Window = 3,              // 窗洞（挡人通行，保持遮雨围合）
    Fence = 4,               // 院墙/矮篱笆（围合露天院坪 OpenCourtyard，不遮雨）
    BreachHole = 5,          // 破墙洞（砸墙/爆炸/腐朽坍塌缺口：人可穿行、护盾失格、散装仓外泄）
    FacilityPassThrough = 6, // 远期工业/水力预留穿墙槽位（传动轴孔/溜槽口/流体管口，挡人通行但维持房间围合）
};

// 远期水力机械与管网穿墙子类型槽位（当前仅存枚举值，不耦合水系统内部实现）
enum class PassThroughSlot : uint8_t {
    None = 0,
    WaterwheelShaft = 1, // 水轮机械传动轴穿墙孔
    ChuteSlide = 2,      // 矿石/谷物溜槽滑道口
    FluidPipe = 3,       // 给排水/酿造管线穿墙口
};

// 动态门锁策略：锁门与昼夜打烊绝不触发 PortalGraph 重建或远方折叠展开
enum class DoorLockMode : uint8_t {
    Open = 0,           // 敞开
    ClosedUnlocked = 1, // 关门未上锁（任何人可推门通行，挡风雨保温）
    SuitePrivate = 2,   // 仅本套间（Suite）住户/授权成员可通行
    NightCurfew = 3,    // 日间开放（如 06:00–20:00），夜间打烊只许套间住户进出
    HardLocked = 4,     // 非周期硬锁死（如货栈封仓或战时落闸，所有人不可通行直至解锁）
};

struct EdgeWallPiece {
    WallEdgeKey key{};
    double base_y_m = 0.0;
    WallKind kind = WallKind::SolidWall;
    BuildMaterial material = BuildMaterial::Timber;
    float health = 1.0f;
    DoorLockMode lock_mode = DoorLockMode::ClosedUnlocked;
    PassThroughSlot pass_slot = PassThroughSlot::None;
    uint32_t owner_faction_or_household = 0; // 可选显式归属号（0 表示跟随自动识别的 SuiteId）

    // 健康度耗尽的墙/门/窗自动表现为物理破墙洞（BreachHole）
    WallKind effective_kind() const noexcept {
        if (kind == WallKind::None) {
            return WallKind::None;
        }
        if (health <= 0.0f) {
            return WallKind::BreachHole;
        }
        return kind;
    }

    // 物理上是否阻断人通行（完全不看门锁状态！）
    bool blocks_physical_walk() const noexcept {
        switch (effective_kind()) {
            case WallKind::None:
            case WallKind::Doorway:
            case WallKind::BreachHole:
                return false;
            case WallKind::SolidWall:
            case WallKind::Window:
            case WallKind::Fence:
            case WallKind::FacilityPassThrough:
                return true;
        }
        return true;
    }

    // 是否作为室内闭合围护墙（实墙、完好门窗、穿墙设施孔均构成室内墙界；篱笆与破墙洞不构成全封闭室内边）
    bool encloses_indoor() const noexcept {
        switch (effective_kind()) {
            case WallKind::SolidWall:
            case WallKind::Doorway:
            case WallKind::Window:
            case WallKind::FacilityPassThrough:
                return true;
            default:
                return false;
        }
    }

    // 是否构成院落边界（实墙、门、窗、篱笆均可围合院落）
    bool encloses_courtyard() const noexcept {
        switch (effective_kind()) {
            case WallKind::SolidWall:
            case WallKind::Doorway:
            case WallKind::Window:
            case WallKind::Fence:
            case WallKind::FacilityPassThrough:
                return true;
            default:
                return false;
        }
    }
};

} // namespace human::building
