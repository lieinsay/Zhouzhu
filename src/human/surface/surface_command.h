#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "surface_mark.h"

namespace human::surface {

enum class SurfaceCommandKind : uint8_t {
    UpsertMark = 0,   // 新增或覆写一笔地表留痕
    RemoveMark = 1,   // 撤销一笔地表留痕（撤账即恢复 100% 原始自然地貌与山林）
    SetAbandoned = 2, // 切换某笔留痕的荒废/重新维护状态
    ClearAll = 3,     // 清空全部人类地表留痕
};

struct SurfaceCommand {
    SurfaceCommandKind kind = SurfaceCommandKind::UpsertMark;
    MarkId target_id = 0;
    SurfaceMark mark;
    bool abandoned = false;
    double initial_abandoned_days = 0.0;

    static SurfaceCommand upsert(SurfaceMark p_mark) {
        SurfaceCommand cmd;
        cmd.kind = SurfaceCommandKind::UpsertMark;
        cmd.target_id = p_mark.id;
        cmd.mark = std::move(p_mark);
        return cmd;
    }

    static SurfaceCommand remove(MarkId p_id) {
        SurfaceCommand cmd;
        cmd.kind = SurfaceCommandKind::RemoveMark;
        cmd.target_id = p_id;
        return cmd;
    }

    static SurfaceCommand set_abandoned(MarkId p_id, bool p_abandoned, double p_days = 0.0) {
        SurfaceCommand cmd;
        cmd.kind = SurfaceCommandKind::SetAbandoned;
        cmd.target_id = p_id;
        cmd.abandoned = p_abandoned;
        cmd.initial_abandoned_days = p_days;
        return cmd;
    }

    static SurfaceCommand clear_all() {
        SurfaceCommand cmd;
        cmd.kind = SurfaceCommandKind::ClearAll;
        return cmd;
    }
};

// 带单调递增版本号的可序列化增量指令记录（供多人联机同步与增量重放）
struct SurfaceDeltaRecord {
    uint64_t revision = 0;
    SurfaceCommand command;
};

struct SurfaceDeltaBatch {
    uint64_t base_revision = 0;
    uint64_t end_revision = 0;
    std::vector<SurfaceDeltaRecord> records;
};

void encode_surface_mark(const SurfaceMark &p_mark, std::vector<uint8_t> &r_out);
bool decode_surface_mark(const uint8_t *p_data, size_t p_size, SurfaceMark &r_mark, std::string &r_error);

std::vector<uint8_t> encode_surface_delta_batch(const SurfaceDeltaBatch &p_batch);
bool decode_surface_delta_batch(const uint8_t *p_data, size_t p_size, SurfaceDeltaBatch &r_batch, std::string &r_error);

} // namespace human::surface
