#include "surface_command.h"

#include <cmath>

#include "human/shared/binary_codec.h"

namespace human::surface {

namespace {

constexpr uint32_t MARK_MAGIC = 0x314D5348u;  // "HSM1"
constexpr uint32_t DELTA_MAGIC = 0x31445348u; // "HSD1"
constexpr size_t MAX_POLYLINE_POINTS = 16384;
constexpr size_t MAX_DELTA_RECORDS = 262144;

void write_mark_body(ByteWriter &w, const SurfaceMark &m) {
    w.u64(m.id);
    w.u8(static_cast<uint8_t>(m.kind));
    w.f64(m.x);
    w.f64(m.z);
    w.f64(m.half_length_m);
    w.f64(m.half_width_m);
    w.f64(m.yaw_rad);
    w.b8(m.circular);
    w.f64(m.target_y);
    w.f64(m.blend_m);
    w.f64(m.slope_grade);
    w.u32(static_cast<uint32_t>(m.polyline.size()));
    for (const auto &pt : m.polyline) {
        w.f64(pt.first);
        w.f64(pt.second);
    }
    w.f32(m.intensity);
    w.f32(m.paving_grade);
    w.b8(m.terrace_cover);
    w.b8(m.yield_to_river);
    w.b8(m.exclude_water);
    w.b8(m.clear_trees);
    w.u8(m.zone_flags);
    w.b8(m.abandoned);
    w.f64(m.abandoned_days);
}

bool read_mark_body(ByteReader &r, SurfaceMark &m, std::string &r_error) {
    SurfaceMark local;
    uint8_t kind_raw = 0;
    if (!r.u64(local.id) || !r.u8(kind_raw) || kind_raw > static_cast<uint8_t>(MarkKind::PlatformGrading)) {
        r_error = "地表留痕头或类型无效";
        return false;
    }
    local.kind = static_cast<MarkKind>(kind_raw);
    uint32_t poly_count = 0;
    if (!r.f64(local.x) || !r.f64(local.z) || !r.f64(local.half_length_m) || !r.f64(local.half_width_m) ||
            !r.f64(local.yaw_rad) || !r.b8(local.circular) || !r.f64(local.target_y) || !r.f64(local.blend_m) ||
            !r.f64(local.slope_grade) || !r.u32(poly_count) || poly_count > MAX_POLYLINE_POINTS) {
        r_error = "地表留痕几何参数损坏";
        return false;
    }
    local.polyline.resize(poly_count);
    for (uint32_t i = 0; i < poly_count; ++i) {
        if (!r.f64(local.polyline[i].first) || !r.f64(local.polyline[i].second) ||
                !std::isfinite(local.polyline[i].first) || !std::isfinite(local.polyline[i].second)) {
            r_error = "地表留痕折线顶点无效";
            return false;
        }
    }
    if (!r.f32(local.intensity) || !r.f32(local.paving_grade) || !r.b8(local.terrace_cover) ||
            !r.b8(local.yield_to_river) || !r.b8(local.exclude_water) || !r.b8(local.clear_trees) ||
            !r.u8(local.zone_flags) || !r.b8(local.abandoned) || !r.f64(local.abandoned_days)) {
        r_error = "地表留痕属性字段截断";
        return false;
    }
    if (!std::isfinite(local.x) || !std::isfinite(local.z) || !std::isfinite(local.half_length_m) ||
            !std::isfinite(local.half_width_m) || !std::isfinite(local.yaw_rad) || !std::isfinite(local.target_y) ||
            !std::isfinite(local.blend_m) || !std::isfinite(local.slope_grade) || !std::isfinite(local.intensity) ||
            !std::isfinite(local.paving_grade) || !std::isfinite(local.abandoned_days) || local.abandoned_days < 0.0) {
        r_error = "地表留痕包含非有限数值或负荒废天数";
        return false;
    }
    m = std::move(local);
    return true;
}

} // namespace

void encode_surface_mark(const SurfaceMark &p_mark, std::vector<uint8_t> &r_out) {
    ByteWriter w;
    w.u32(MARK_MAGIC);
    write_mark_body(w, p_mark);
    r_out = w.take();
}

bool decode_surface_mark(const uint8_t *p_data, size_t p_size, SurfaceMark &r_mark, std::string &r_error) {
    ByteReader r(p_data, p_size);
    uint32_t magic = 0;
    if (!r.u32(magic) || magic != MARK_MAGIC) {
        r_error = "地表留痕魔数不匹配";
        return false;
    }
    SurfaceMark parsed;
    if (!read_mark_body(r, parsed, r_error)) {
        return false;
    }
    if (!r.eof()) {
        r_error = "地表留痕存在多余尾字节";
        return false;
    }
    r_mark = std::move(parsed);
    return true;
}

std::vector<uint8_t> encode_surface_delta_batch(const SurfaceDeltaBatch &p_batch) {
    ByteWriter w;
    w.u32(DELTA_MAGIC);
    w.u64(p_batch.base_revision);
    w.u64(p_batch.end_revision);
    w.u32(static_cast<uint32_t>(p_batch.records.size()));
    for (const SurfaceDeltaRecord &rec : p_batch.records) {
        w.u64(rec.revision);
        w.u8(static_cast<uint8_t>(rec.command.kind));
        w.u64(rec.command.target_id);
        switch (rec.command.kind) {
            case SurfaceCommandKind::UpsertMark:
                write_mark_body(w, rec.command.mark);
                break;
            case SurfaceCommandKind::SetAbandoned:
                w.b8(rec.command.abandoned);
                w.f64(rec.command.initial_abandoned_days);
                break;
            case SurfaceCommandKind::RemoveMark:
            case SurfaceCommandKind::ClearAll:
                break;
        }
    }
    return w.take();
}

bool decode_surface_delta_batch(const uint8_t *p_data, size_t p_size, SurfaceDeltaBatch &r_batch, std::string &r_error) {
    ByteReader r(p_data, p_size);
    uint32_t magic = 0;
    if (!r.u32(magic) || magic != DELTA_MAGIC) {
        r_error = "地表留痕增量包魔数不匹配";
        return false;
    }
    SurfaceDeltaBatch out;
    uint32_t count = 0;
    if (!r.u64(out.base_revision) || !r.u64(out.end_revision) || !r.u32(count) || count > MAX_DELTA_RECORDS ||
            out.end_revision < out.base_revision) {
        r_error = "地表留痕增量包头部版本号或条数无效";
        return false;
    }
    out.records.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        SurfaceDeltaRecord &rec = out.records[i];
        uint8_t kind_raw = 0;
        if (!r.u64(rec.revision) || !r.u8(kind_raw) || kind_raw > static_cast<uint8_t>(SurfaceCommandKind::ClearAll) ||
                !r.u64(rec.command.target_id)) {
            r_error = "地表留痕增量指令头损坏";
            return false;
        }
        rec.command.kind = static_cast<SurfaceCommandKind>(kind_raw);
        if (rec.command.kind == SurfaceCommandKind::UpsertMark) {
            if (!read_mark_body(r, rec.command.mark, r_error)) {
                return false;
            }
            rec.command.target_id = rec.command.mark.id;
        } else if (rec.command.kind == SurfaceCommandKind::SetAbandoned) {
            if (!r.b8(rec.command.abandoned) || !r.f64(rec.command.initial_abandoned_days) ||
                    !std::isfinite(rec.command.initial_abandoned_days) || rec.command.initial_abandoned_days < 0.0) {
                r_error = "地表留痕荒废指令参数无效";
                return false;
            }
        }
    }
    if (!r.eof()) {
        r_error = "地表留痕增量包存在未解析尾字节";
        return false;
    }
    r_batch = std::move(out);
    return true;
}

} // namespace human::surface
