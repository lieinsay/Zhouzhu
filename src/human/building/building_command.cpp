#include "building_command.h"

#include <cmath>

#include "human/shared/binary_codec.h"

namespace human::building {

namespace {

constexpr uint32_t BUILDING_DELTA_MAGIC = 0x31444248u; // "HBD1"
constexpr size_t MAX_FACILITY_STOCKS = 4096;
constexpr size_t MAX_FACILITY_PORTS = 256;
constexpr size_t MAX_RECIPE_IO = 128;
constexpr size_t MAX_DELTA_RECORDS = 262144;

void write_grid_cell(ByteWriter &w, const GridCell3 &c) {
    w.i32(c.gx);
    w.i32(c.gz);
    w.i32(c.story);
}

bool read_grid_cell(ByteReader &r, GridCell3 &c) {
    int32_t story = 0;
    if (!r.i32(c.gx) || !r.i32(c.gz) || !r.i32(story) || story < -64 || story > 256) {
        return false;
    }
    c.story = static_cast<int16_t>(story);
    return true;
}

void write_wall_key(ByteWriter &w, const WallEdgeKey &k) {
    w.i32(k.gx);
    w.i32(k.gz);
    w.i32(k.story);
    w.u8(static_cast<uint8_t>(k.axis));
}

bool read_wall_key(ByteReader &r, WallEdgeKey &k) {
    int32_t story = 0;
    uint8_t axis = 0;
    if (!r.i32(k.gx) || !r.i32(k.gz) || !r.i32(story) || !r.u8(axis) ||
            story < -64 || story > 256 || axis > static_cast<uint8_t>(WallAxis::WestEdge)) {
        return false;
    }
    k.story = static_cast<int16_t>(story);
    k.axis = static_cast<WallAxis>(axis);
    return true;
}

void write_cell_piece(ByteWriter &w, const CellPiece &p) {
    write_grid_cell(w, p.cell);
    w.f64(p.base_y_m);
    w.b8(p.has_floor);
    w.u8(static_cast<uint8_t>(p.foundation));
    w.u8(static_cast<uint8_t>(p.roof));
    w.u8(static_cast<uint8_t>(p.stair));
    w.u8(static_cast<uint8_t>(p.material));
    w.f32(p.floor_health);
    w.f32(p.roof_health);
}

bool read_cell_piece(ByteReader &r, CellPiece &p) {
    uint8_t fnd = 0, roof = 0, stair = 0, mat = 0;
    if (!read_grid_cell(r, p.cell) || !r.f64(p.base_y_m) || !r.b8(p.has_floor) ||
            !r.u8(fnd) || !r.u8(roof) || !r.u8(stair) || !r.u8(mat) ||
            !r.f32(p.floor_health) || !r.f32(p.roof_health)) {
        return false;
    }
    if (!std::isfinite(p.base_y_m) || !std::isfinite(p.floor_health) || !std::isfinite(p.roof_health) ||
            fnd > static_cast<uint8_t>(FoundationKind::PlinthBase) ||
            roof > static_cast<uint8_t>(RoofKind::ThatchShed) ||
            stair > static_cast<uint8_t>(StairKind::StairW) ||
            mat > static_cast<uint8_t>(BuildMaterial::BrickStone)) {
        return false;
    }
    p.foundation = static_cast<FoundationKind>(fnd);
    p.roof = static_cast<RoofKind>(roof);
    p.stair = static_cast<StairKind>(stair);
    p.material = static_cast<BuildMaterial>(mat);
    return true;
}

void write_wall_piece(ByteWriter &w, const EdgeWallPiece &p) {
    write_wall_key(w, p.key);
    w.f64(p.base_y_m);
    w.u8(static_cast<uint8_t>(p.kind));
    w.u8(static_cast<uint8_t>(p.material));
    w.f32(p.health);
    w.u8(static_cast<uint8_t>(p.lock_mode));
    w.u8(static_cast<uint8_t>(p.pass_slot));
    w.u32(p.owner_faction_or_household);
}

bool read_wall_piece(ByteReader &r, EdgeWallPiece &p) {
    uint8_t kind = 0, mat = 0, lock = 0, slot = 0;
    if (!read_wall_key(r, p.key) || !r.f64(p.base_y_m) || !r.u8(kind) || !r.u8(mat) ||
            !r.f32(p.health) || !r.u8(lock) || !r.u8(slot) || !r.u32(p.owner_faction_or_household)) {
        return false;
    }
    if (!std::isfinite(p.base_y_m) || !std::isfinite(p.health) ||
            kind > static_cast<uint8_t>(WallKind::FacilityPassThrough) ||
            mat > static_cast<uint8_t>(BuildMaterial::BrickStone) ||
            lock > static_cast<uint8_t>(DoorLockMode::HardLocked) ||
            slot > static_cast<uint8_t>(PassThroughSlot::FluidPipe)) {
        return false;
    }
    p.kind = static_cast<WallKind>(kind);
    p.material = static_cast<BuildMaterial>(mat);
    p.lock_mode = static_cast<DoorLockMode>(lock);
    p.pass_slot = static_cast<PassThroughSlot>(slot);
    return true;
}

void write_facility(ByteWriter &w, const Facility &f) {
    w.u64(f.id);
    w.str(f.kind_key);
    w.u8(static_cast<uint8_t>(f.form));
    write_grid_cell(w, f.anchor_cell);
    w.i32(f.span_x);
    w.i32(f.span_z);
    w.i32(f.stories_high);
    w.f64(f.base_y_m);
    write_wall_key(w, f.gate_edge);
    w.u8(static_cast<uint8_t>(f.material));
    w.f32(f.health);
    w.f64(f.base_capacity);

    w.u32(static_cast<uint32_t>(f.stocks.size()));
    for (const auto &kv : f.stocks) {
        w.str(kv.first);
        w.f64(kv.second);
    }

    w.u32(static_cast<uint32_t>(f.ports.size()));
    for (const FacilityPort &pt : f.ports) {
        w.u32(pt.port_index);
        w.u8(static_cast<uint8_t>(pt.kind));
        write_grid_cell(w, pt.access_cell);
        w.u8(static_cast<uint8_t>(pt.facing));
    }

    w.str(f.process.recipe_tag);
    w.u32(static_cast<uint32_t>(f.process.inputs.size()));
    for (const ItemAmount &ia : f.process.inputs) {
        w.str(ia.item);
        w.f64(ia.amount);
    }
    w.u32(static_cast<uint32_t>(f.process.outputs.size()));
    for (const ItemAmount &ia : f.process.outputs) {
        w.str(ia.item);
        w.f64(ia.amount);
    }
    w.f64(f.process.cycle_seconds);
    w.b8(f.process.requires_operator);
    w.f64(f.process.power_kw_required);
    w.f64(f.process.heat_output_kw);
    w.f64(f.process.rain_spoilage_per_day);
    w.str(f.process.spoiled_item);

    w.f32(f.built_in_shield.rain_shield);
    w.f32(f.built_in_shield.thermal_shield);
    w.f32(f.built_in_shield.security_shield);
}

bool read_facility(ByteReader &r, Facility &f) {
    Facility local;
    uint8_t form = 0, mat = 0;
    int32_t sx = 1, sz = 1, sh = 1;
    if (!r.u64(local.id) || !r.str(local.kind_key) || !r.u8(form) || !read_grid_cell(r, local.anchor_cell) ||
            !r.i32(sx) || !r.i32(sz) || !r.i32(sh) || !r.f64(local.base_y_m) || !read_wall_key(r, local.gate_edge) ||
            !r.u8(mat) || !r.f32(local.health) || !r.f64(local.base_capacity)) {
        return false;
    }
    if (form > static_cast<uint8_t>(FacilityForm::EnclosedVolume) ||
            mat > static_cast<uint8_t>(BuildMaterial::BrickStone) ||
            sx < 1 || sx > 64 || sz < 1 || sz > 64 || sh < 1 || sh > 32 ||
            !std::isfinite(local.base_y_m) || !std::isfinite(local.health) ||
            !std::isfinite(local.base_capacity) || local.base_capacity < 0.0) {
        return false;
    }
    local.form = static_cast<FacilityForm>(form);
    local.material = static_cast<BuildMaterial>(mat);
    local.span_x = static_cast<int16_t>(sx);
    local.span_z = static_cast<int16_t>(sz);
    local.stories_high = static_cast<int16_t>(sh);

    uint32_t stock_count = 0;
    if (!r.u32(stock_count) || stock_count > MAX_FACILITY_STOCKS) {
        return false;
    }
    for (uint32_t i = 0; i < stock_count; ++i) {
        std::string item;
        double amt = 0.0;
        if (!r.str(item) || !r.f64(amt) || item.empty() || !std::isfinite(amt) || amt < 0.0) {
            return false;
        }
        local.stocks[item] = amt;
    }

    uint32_t port_count = 0;
    if (!r.u32(port_count) || port_count > MAX_FACILITY_PORTS) {
        return false;
    }
    local.ports.resize(port_count);
    for (uint32_t i = 0; i < port_count; ++i) {
        uint8_t pkind = 0, pface = 0;
        if (!r.u32(local.ports[i].port_index) || !r.u8(pkind) ||
                !read_grid_cell(r, local.ports[i].access_cell) || !r.u8(pface) ||
                pkind > static_cast<uint8_t>(FacilityPortKind::MechanicalPower) ||
                pface > static_cast<uint8_t>(CardinalDir::West)) {
            return false;
        }
        local.ports[i].kind = static_cast<FacilityPortKind>(pkind);
        local.ports[i].facing = static_cast<CardinalDir>(pface);
    }

    uint32_t in_count = 0, out_count = 0;
    if (!r.str(local.process.recipe_tag) || !r.u32(in_count) || in_count > MAX_RECIPE_IO) {
        return false;
    }
    local.process.inputs.resize(in_count);
    for (uint32_t i = 0; i < in_count; ++i) {
        if (!r.str(local.process.inputs[i].item) || !r.f64(local.process.inputs[i].amount) ||
                !std::isfinite(local.process.inputs[i].amount) || local.process.inputs[i].amount < 0.0) {
            return false;
        }
    }
    if (!r.u32(out_count) || out_count > MAX_RECIPE_IO) {
        return false;
    }
    local.process.outputs.resize(out_count);
    for (uint32_t i = 0; i < out_count; ++i) {
        if (!r.str(local.process.outputs[i].item) || !r.f64(local.process.outputs[i].amount) ||
                !std::isfinite(local.process.outputs[i].amount) || local.process.outputs[i].amount < 0.0) {
            return false;
        }
    }
    if (!r.f64(local.process.cycle_seconds) || !r.b8(local.process.requires_operator) ||
            !r.f64(local.process.power_kw_required) || !r.f64(local.process.heat_output_kw) ||
            !r.f64(local.process.rain_spoilage_per_day) || !r.str(local.process.spoiled_item) ||
            !r.f32(local.built_in_shield.rain_shield) || !r.f32(local.built_in_shield.thermal_shield) ||
            !r.f32(local.built_in_shield.security_shield)) {
        return false;
    }
    if (!std::isfinite(local.process.cycle_seconds) || local.process.cycle_seconds < 0.0 ||
            !std::isfinite(local.process.power_kw_required) || !std::isfinite(local.process.heat_output_kw) ||
            !std::isfinite(local.process.rain_spoilage_per_day)) {
        return false;
    }
    f = std::move(local);
    return true;
}

} // namespace

std::vector<uint8_t> encode_building_delta_batch(const BuildingDeltaBatch &p_batch) {
    ByteWriter w;
    w.u32(BUILDING_DELTA_MAGIC);
    w.u64(p_batch.base_revision);
    w.u64(p_batch.end_revision);
    w.u32(static_cast<uint32_t>(p_batch.records.size()));
    for (const BuildingDeltaRecord &rec : p_batch.records) {
        w.u64(rec.revision);
        w.u8(static_cast<uint8_t>(rec.command.kind));
        switch (rec.command.kind) {
            case BuildingCommandKind::SetCellPiece:
                write_cell_piece(w, rec.command.cell_piece);
                break;
            case BuildingCommandKind::RemoveCellPiece:
                write_grid_cell(w, rec.command.target_cell);
                break;
            case BuildingCommandKind::SetWallPiece:
                write_wall_piece(w, rec.command.wall_piece);
                break;
            case BuildingCommandKind::RemoveWallPiece:
                write_wall_key(w, rec.command.target_wall);
                break;
            case BuildingCommandKind::DamageWall:
                write_wall_key(w, rec.command.target_wall);
                w.f32(rec.command.damage_amount);
                break;
            case BuildingCommandKind::DamageCell:
                write_grid_cell(w, rec.command.target_cell);
                w.f32(rec.command.damage_amount);
                w.b8(rec.command.damage_roof);
                break;
            case BuildingCommandKind::SetDoorLock:
                write_wall_key(w, rec.command.target_wall);
                w.u8(static_cast<uint8_t>(rec.command.lock_mode));
                break;
            case BuildingCommandKind::UpsertFacility:
                write_facility(w, rec.command.facility);
                break;
            case BuildingCommandKind::RemoveFacility:
                w.u64(rec.command.target_facility_id);
                break;
            case BuildingCommandKind::AdjustFacilityStock:
                w.u64(rec.command.target_facility_id);
                w.str(rec.command.stock_item);
                w.f64(rec.command.stock_delta);
                break;
            case BuildingCommandKind::ClearDebrisPile:
                w.u64(rec.command.target_debris_id);
                break;
            case BuildingCommandKind::ClearAll:
                break;
        }
    }
    return w.take();
}

bool decode_building_delta_batch(const uint8_t *p_data, size_t p_size, BuildingDeltaBatch &r_batch, std::string &r_error) {
    ByteReader r(p_data, p_size);
    uint32_t magic = 0;
    if (!r.u32(magic) || magic != BUILDING_DELTA_MAGIC) {
        r_error = "建筑增量指令包魔数不匹配";
        return false;
    }
    BuildingDeltaBatch out;
    uint32_t count = 0;
    if (!r.u64(out.base_revision) || !r.u64(out.end_revision) || !r.u32(count) ||
            count > MAX_DELTA_RECORDS || out.end_revision < out.base_revision) {
        r_error = "建筑增量指令包头部版本无效";
        return false;
    }
    out.records.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        BuildingDeltaRecord &rec = out.records[i];
        uint8_t k = 0;
        if (!r.u64(rec.revision) || !r.u8(k) || k > static_cast<uint8_t>(BuildingCommandKind::ClearAll)) {
            r_error = "建筑增量指令类型损坏";
            return false;
        }
        rec.command.kind = static_cast<BuildingCommandKind>(k);
        bool ok = true;
        switch (rec.command.kind) {
            case BuildingCommandKind::SetCellPiece:
                ok = read_cell_piece(r, rec.command.cell_piece);
                rec.command.target_cell = rec.command.cell_piece.cell;
                break;
            case BuildingCommandKind::RemoveCellPiece:
                ok = read_grid_cell(r, rec.command.target_cell);
                break;
            case BuildingCommandKind::SetWallPiece:
                ok = read_wall_piece(r, rec.command.wall_piece);
                rec.command.target_wall = rec.command.wall_piece.key;
                break;
            case BuildingCommandKind::RemoveWallPiece:
                ok = read_wall_key(r, rec.command.target_wall);
                break;
            case BuildingCommandKind::DamageWall:
                ok = read_wall_key(r, rec.command.target_wall) && r.f32(rec.command.damage_amount) &&
                        std::isfinite(rec.command.damage_amount);
                break;
            case BuildingCommandKind::DamageCell:
                ok = read_grid_cell(r, rec.command.target_cell) && r.f32(rec.command.damage_amount) &&
                        r.b8(rec.command.damage_roof) && std::isfinite(rec.command.damage_amount);
                break;
            case BuildingCommandKind::SetDoorLock: {
                uint8_t lm = 0;
                ok = read_wall_key(r, rec.command.target_wall) && r.u8(lm) &&
                        lm <= static_cast<uint8_t>(DoorLockMode::HardLocked);
                rec.command.lock_mode = static_cast<DoorLockMode>(lm);
                break;
            }
            case BuildingCommandKind::UpsertFacility:
                ok = read_facility(r, rec.command.facility);
                rec.command.target_facility_id = rec.command.facility.id;
                break;
            case BuildingCommandKind::RemoveFacility:
                ok = r.u64(rec.command.target_facility_id);
                break;
            case BuildingCommandKind::AdjustFacilityStock:
                ok = r.u64(rec.command.target_facility_id) && r.str(rec.command.stock_item) &&
                        r.f64(rec.command.stock_delta) && std::isfinite(rec.command.stock_delta);
                break;
            case BuildingCommandKind::ClearDebrisPile:
                ok = r.u64(rec.command.target_debris_id);
                break;
            case BuildingCommandKind::ClearAll:
                break;
        }
        if (!ok) {
            r_error = "建筑增量指令负载字段损坏";
            return false;
        }
    }
    if (!r.eof()) {
        r_error = "建筑增量指令包存在多余尾字节";
        return false;
    }
    r_batch = std::move(out);
    return true;
}

} // namespace human::building
