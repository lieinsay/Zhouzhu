#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "building_piece.h"
#include "facility_shell.h"

namespace human::building {

enum class BuildingCommandKind : uint8_t {
    SetCellPiece = 0,        // 放置或更新 2 m 格结构件（地板/吊脚桩/台基/屋顶/楼梯）
    RemoveCellPiece = 1,     // 拆除 2 m 格结构件
    SetWallPiece = 2,        // 放置或更新格边墙体（实墙/门/窗/篱笆/破墙洞/设施穿墙口）
    RemoveWallPiece = 3,     // 拆除格边墙体
    DamageWall = 4,          // 墙体受损（健康度扣至 <= 0 自动变为 BreachHole）
    DamageCell = 5,          // 屋顶或楼板受损（破坏遮雨护盾）
    SetDoorLock = 6,         // 动态切换门锁/夜间打烊模式（0 拓扑重建！）
    UpsertFacility = 7,      // 放置或更新三形态统一设施
    RemoveFacility = 8,      // 拆除设施（内部存量就地转为 DebrisPile，不凭空蒸发）
    AdjustFacilityStock = 9, // 增减设施内某项物资库存（带容积夹紧或溢出）
    ClearDebrisPile = 10,    // 拾取/清理废墟物资堆
    ClearAll = 11,           // 清空全部建筑构件、设施与废墟堆
};

struct BuildingCommand {
    BuildingCommandKind kind = BuildingCommandKind::SetCellPiece;
    CellPiece cell_piece{};
    GridCell3 target_cell{};
    EdgeWallPiece wall_piece{};
    WallEdgeKey target_wall{};
    DoorLockMode lock_mode = DoorLockMode::ClosedUnlocked;
    float damage_amount = 0.0f;
    bool damage_roof = true;
    Facility facility{};
    FacilityId target_facility_id = 0;
    std::string stock_item;
    double stock_delta = 0.0;
    DebrisId target_debris_id = 0;

    static BuildingCommand set_cell(CellPiece p) {
        BuildingCommand c;
        c.kind = BuildingCommandKind::SetCellPiece;
        c.target_cell = p.cell;
        c.cell_piece = p;
        return c;
    }

    static BuildingCommand remove_cell(GridCell3 p_cell) {
        BuildingCommand c;
        c.kind = BuildingCommandKind::RemoveCellPiece;
        c.target_cell = p_cell;
        return c;
    }

    static BuildingCommand set_wall(EdgeWallPiece p) {
        BuildingCommand c;
        c.kind = BuildingCommandKind::SetWallPiece;
        c.target_wall = p.key;
        c.wall_piece = p;
        return c;
    }

    static BuildingCommand remove_wall(WallEdgeKey p_key) {
        BuildingCommand c;
        c.kind = BuildingCommandKind::RemoveWallPiece;
        c.target_wall = p_key;
        return c;
    }

    static BuildingCommand damage_wall(WallEdgeKey p_key, float p_damage) {
        BuildingCommand c;
        c.kind = BuildingCommandKind::DamageWall;
        c.target_wall = p_key;
        c.damage_amount = p_damage;
        return c;
    }

    static BuildingCommand damage_cell(GridCell3 p_cell, float p_damage, bool p_roof = true) {
        BuildingCommand c;
        c.kind = BuildingCommandKind::DamageCell;
        c.target_cell = p_cell;
        c.damage_amount = p_damage;
        c.damage_roof = p_roof;
        return c;
    }

    static BuildingCommand set_door_lock(WallEdgeKey p_key, DoorLockMode p_mode) {
        BuildingCommand c;
        c.kind = BuildingCommandKind::SetDoorLock;
        c.target_wall = p_key;
        c.lock_mode = p_mode;
        return c;
    }

    static BuildingCommand upsert_facility(Facility p_fac) {
        BuildingCommand c;
        c.kind = BuildingCommandKind::UpsertFacility;
        c.target_facility_id = p_fac.id;
        c.facility = std::move(p_fac);
        return c;
    }

    static BuildingCommand remove_facility(FacilityId p_id) {
        BuildingCommand c;
        c.kind = BuildingCommandKind::RemoveFacility;
        c.target_facility_id = p_id;
        return c;
    }

    static BuildingCommand adjust_stock(FacilityId p_id, std::string p_item, double p_delta) {
        BuildingCommand c;
        c.kind = BuildingCommandKind::AdjustFacilityStock;
        c.target_facility_id = p_id;
        c.stock_item = std::move(p_item);
        c.stock_delta = p_delta;
        return c;
    }

    static BuildingCommand clear_debris(DebrisId p_id) {
        BuildingCommand c;
        c.kind = BuildingCommandKind::ClearDebrisPile;
        c.target_debris_id = p_id;
        return c;
    }

    static BuildingCommand clear_all() {
        BuildingCommand c;
        c.kind = BuildingCommandKind::ClearAll;
        return c;
    }
};

struct BuildingDeltaRecord {
    uint64_t revision = 0;
    BuildingCommand command;
};

struct BuildingDeltaBatch {
    uint64_t base_revision = 0;
    uint64_t end_revision = 0;
    std::vector<BuildingDeltaRecord> records;
};

std::vector<uint8_t> encode_building_delta_batch(const BuildingDeltaBatch &p_batch);
bool decode_building_delta_batch(const uint8_t *p_data, size_t p_size, BuildingDeltaBatch &r_batch, std::string &r_error);

} // namespace human::building
