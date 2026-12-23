#include "human_surface.h"

#include <algorithm>
#include <cmath>

#include "human/shared/binary_codec.h"

namespace human::surface {

namespace {

constexpr uint32_t LEDGER_MAGIC = 0x314C5348u; // "HSL1"
constexpr size_t MAX_LEDGER_MARKS = 524288;

// WorldGrid::landcover / CoverMix 标准地表类别下标
constexpr int LC_ROCK = 2;
constexpr int LC_FOREST = 4;
constexpr int LC_SCRUB = 5;
constexpr int LC_GRASS = 6;
constexpr int LC_ARABLE = 7;
constexpr int LC_TERRACE = 8;

void blend_towards_class(CoverMix &r_mix, int p_target_class, float p_weight) noexcept {
    const float w = std::clamp(p_weight, 0.0f, 1.0f);
    if (w <= 0.0f || p_target_class < 0 || p_target_class >= COVER_CLASSES) {
        return;
    }
    const float keep = 1.0f - w;
    for (int k = 0; k < COVER_CLASSES; ++k) {
        r_mix.w[k] *= keep;
    }
    r_mix.w[p_target_class] += w;
}

// 不可变线程安全快照：供 WorldTerrain / ResourceScatter / RiverMesh 后台网格线程无锁并发采样。
class HumanSurfaceOverlaySnapshot final : public TerrainSurfaceOverlay {
    uint64_t revision_ = 0;
    SuccessionRules succession_;
    std::vector<SurfaceMark> marks_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> buckets_;
    double min_x_ = 1.0, min_z_ = 1.0, max_x_ = -1.0, max_z_ = -1.0;

    static uint64_t pack_key(int32_t cx, int32_t cz) noexcept {
        return (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) |
                static_cast<uint64_t>(static_cast<uint32_t>(cz));
    }

    const std::vector<uint32_t> *bucket_at(double p_x, double p_z) const noexcept {
        if (p_x < min_x_ || p_x > max_x_ || p_z < min_z_ || p_z > max_z_) {
            return nullptr;
        }
        const auto cx = static_cast<int32_t>(std::floor(p_x / HumanSurface::CHUNK_M));
        const auto cz = static_cast<int32_t>(std::floor(p_z / HumanSurface::CHUNK_M));
        const auto it = buckets_.find(pack_key(cx, cz));
        return it != buckets_.end() ? &it->second : nullptr;
    }

    template <typename Visitor>
    bool visit_box(double p_x0, double p_z0, double p_x1, double p_z1, Visitor &&p_fn) const noexcept {
        if (p_x1 < min_x_ || p_x0 > max_x_ || p_z1 < min_z_ || p_z0 > max_z_) {
            return false;
        }
        const auto cx0 = static_cast<int32_t>(std::floor(p_x0 / HumanSurface::CHUNK_M));
        const auto cx1 = static_cast<int32_t>(std::floor(p_x1 / HumanSurface::CHUNK_M));
        const auto cz0 = static_cast<int32_t>(std::floor(p_z0 / HumanSurface::CHUNK_M));
        const auto cz1 = static_cast<int32_t>(std::floor(p_z1 / HumanSurface::CHUNK_M));
        for (int32_t cz = cz0; cz <= cz1; ++cz) {
            for (int32_t cx = cx0; cx <= cx1; ++cx) {
                const auto it = buckets_.find(pack_key(cx, cz));
                if (it == buckets_.end()) {
                    continue;
                }
                for (uint32_t idx : it->second) {
                    if (p_fn(marks_[idx])) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

public:
    HumanSurfaceOverlaySnapshot(uint64_t p_rev, const SuccessionRules &p_rules, std::vector<SurfaceMark> p_marks) :
            revision_(p_rev), succession_(p_rules), marks_(std::move(p_marks)) {
        for (uint32_t idx = 0; idx < static_cast<uint32_t>(marks_.size()); ++idx) {
            double bx0 = 0.0, bz0 = 0.0, bx1 = 0.0, bz1 = 0.0;
            marks_[idx].bounds(bx0, bz0, bx1, bz1);
            if (min_x_ > max_x_) {
                min_x_ = bx0;
                min_z_ = bz0;
                max_x_ = bx1;
                max_z_ = bz1;
            } else {
                min_x_ = std::min(min_x_, bx0);
                min_z_ = std::min(min_z_, bz0);
                max_x_ = std::max(max_x_, bx1);
                max_z_ = std::max(max_z_, bz1);
            }
            const auto cx0 = static_cast<int32_t>(std::floor(bx0 / HumanSurface::CHUNK_M));
            const auto cx1 = static_cast<int32_t>(std::floor(bx1 / HumanSurface::CHUNK_M));
            const auto cz0 = static_cast<int32_t>(std::floor(bz0 / HumanSurface::CHUNK_M));
            const auto cz1 = static_cast<int32_t>(std::floor(bz1 / HumanSurface::CHUNK_M));
            for (int32_t cz = cz0; cz <= cz1; ++cz) {
                for (int32_t cx = cx0; cx <= cx1; ++cx) {
                    buckets_[pack_key(cx, cz)].push_back(idx);
                }
            }
        }
    }

    uint64_t revision() const noexcept override { return revision_; }

    bool active_near(double p_x, double p_z, double p_margin) const noexcept override {
        const double m = std::max(0.0, p_margin);
        if (m == 0.0) {
            return bucket_at(p_x, p_z) != nullptr;
        }
        return visit_box(p_x - m, p_z - m, p_x + m, p_z + m, [&](const SurfaceMark &mark) {
            return mark.outside_distance(p_x, p_z) <= mark.outer_reach_m() + m;
        });
    }

    double shape_height(double p_x, double p_z, double p_natural_top, float p_river_bank) const noexcept override {
        const auto *list = bucket_at(p_x, p_z);
        if (!list) {
            return p_natural_top;
        }
        double y = p_natural_top;
        for (uint32_t idx : *list) {
            const SurfaceMark &mark = marks_[idx];
            if (mark.kind == MarkKind::PlatformGrading) {
                y = mark.shape_height(p_x, p_z, y, p_river_bank);
            }
        }
        return y;
    }

    bool excludes_water(double p_x, double p_z, double p_margin) const noexcept override {
        const double m = std::max(0.0, p_margin);
        return visit_box(p_x - m, p_z - m, p_x + m, p_z + m, [&](const SurfaceMark &mark) {
            return mark.kind == MarkKind::PlatformGrading && mark.exclude_water &&
                    mark.outside_distance(p_x, p_z) <= m;
        });
    }

    bool excludes_water_box(double p_x0, double p_z0, double p_x1, double p_z1, double p_margin) const noexcept override {
        const double m = std::max(0.0, p_margin);
        return visit_box(p_x0 - m, p_z0 - m, p_x1 + m, p_z1 + m, [&](const SurfaceMark &mark) {
            if (mark.kind != MarkKind::PlatformGrading || !mark.exclude_water) {
                return false;
            }
            double bx0 = 0.0, bz0 = 0.0, bx1 = 0.0, bz1 = 0.0;
            const double half_diag = std::hypot(mark.half_length_m, mark.half_width_m) + m;
            bx0 = mark.x - half_diag;
            bx1 = mark.x + half_diag;
            bz0 = mark.z - half_diag;
            bz1 = mark.z + half_diag;
            return !(p_x1 < bx0 || p_x0 > bx1 || p_z1 < bz0 || p_z0 > bz1);
        });
    }

    uint8_t zone_mask(double p_x, double p_z, double p_margin) const noexcept override {
        const double m = std::max(0.0, p_margin);
        uint8_t mask = 0;
        visit_box(p_x - m, p_z - m, p_x + m, p_z + m, [&](const SurfaceMark &mark) {
            if (mark.zone_flags != 0 && mark.outside_distance(p_x, p_z) <= m) {
                mask |= mark.zone_flags;
            }
            return false;
        });
        return mask;
    }

    void shape_cover(double p_x, double p_z, double p_footprint, CoverMix &r_mix) const noexcept override {
        const auto *list = bucket_at(p_x, p_z);
        if (!list) {
            return;
        }
        // 远景粗网格采样时平滑降低极窄小径对比度，避免几十米顶点距下闪烁
        const double lod_atten = p_footprint > 4.0 ? std::clamp(8.0 / p_footprint, 0.2, 1.0) : 1.0;
        for (uint32_t idx : *list) {
            const SurfaceMark &mark = marks_[idx];
            if (mark.kind == MarkKind::ClearMask) {
                continue; // 纯清树掩码 0 地皮染色，保留原始森林林下草木地皮
            }
            const float eff = mark.effective_intensity(succession_);
            if (eff <= 0.0f) {
                continue;
            }
            const double sw = mark.spatial_weight(p_x, p_z);
            if (sw <= 0.0) {
                continue;
            }
            const SuccessionStage st = mark.stage(succession_);
            if (mark.kind == MarkKind::CultivatedCover) {
                const float w = static_cast<float>(sw * eff);
                const int target = mark.terrace_cover ? LC_TERRACE : LC_ARABLE;
                if (st == SuccessionStage::Active) {
                    blend_towards_class(r_mix, target, w);
                } else if (st == SuccessionStage::EarlyHerb) {
                    blend_towards_class(r_mix, LC_GRASS, w * 0.85f);
                } else if (st == SuccessionStage::MidShrub) {
                    blend_towards_class(r_mix, LC_SCRUB, w * 0.65f);
                }
            } else if (mark.kind == MarkKind::PathTrace) {
                const float w = static_cast<float>(sw * eff * lod_atten);
                if (st == SuccessionStage::Active) {
                    // 踩踏土路混向耕土裸地色与砾石岩色（paving_grade 越高越偏石板/砂砾路）
                    const float gravel = std::clamp(mark.paving_grade, 0.0f, 1.0f);
                    blend_towards_class(r_mix, LC_ARABLE, w * (1.0f - 0.65f * gravel));
                    if (gravel > 0.0f) {
                        blend_towards_class(r_mix, LC_ROCK, w * 0.65f * gravel);
                    }
                } else if (st == SuccessionStage::EarlyHerb) {
                    blend_towards_class(r_mix, LC_GRASS, w * 0.7f);
                } else if (st == SuccessionStage::MidShrub) {
                    blend_towards_class(r_mix, LC_SCRUB, w * 0.45f);
                }
            } else if (mark.kind == MarkKind::PlatformGrading) {
                // 台基若未荒废，坪面轻度压实为平整草土/砂石；荒废后演替回野草灌丛直至林冠回归
                const float w = static_cast<float>(sw * std::clamp(mark.intensity, 0.0f, 1.0f));
                if (!mark.abandoned || st == SuccessionStage::Active) {
                    blend_towards_class(r_mix, LC_ROCK, w * 0.35f);
                    blend_towards_class(r_mix, LC_GRASS, w * 0.45f);
                } else if (st == SuccessionStage::EarlyHerb) {
                    blend_towards_class(r_mix, LC_GRASS, w * 0.75f);
                } else if (st == SuccessionStage::MidShrub) {
                    blend_towards_class(r_mix, LC_SCRUB, w * 0.55f);
                }
            }
        }
    }

    bool clears_scatter(double p_x, double p_z, double p_margin) const noexcept override {
        const double m = std::max(0.0, p_margin);
        return visit_box(p_x - m, p_z - m, p_x + m, p_z + m, [&](const SurfaceMark &mark) {
            if (!mark.clear_trees) {
                return false;
            }
            // 彻底荒废恢复为森林阶段后，不再抑制天然树木散布，山林自然复生
            if (mark.stage(succession_) == SuccessionStage::RestoredForest) {
                return false;
            }
            if (mark.effective_intensity(succession_) <= 0.0f) {
                return false;
            }
            // 小径仅清路心与紧贴路肩的树干，不按大停机坪半径剃秃两侧树冠
            const double extra = mark.kind == MarkKind::PathTrace ? std::min(m, 1.0) : m;
            return mark.outside_distance(p_x, p_z) <= extra;
        });
    }
};

} // namespace

HumanSurface::HumanSurface(const SuccessionRules &p_succession, const FocusRules &p_focus_rules) :
        succession_rules_(p_succession), fold_gate_(p_focus_rules) {
    refresh_fold_guards(86400.0);
}

ChunkCoord32 HumanSurface::chunk_of(double p_x, double p_z) noexcept {
    return { static_cast<int32_t>(std::floor(p_x / CHUNK_M)), static_cast<int32_t>(std::floor(p_z / CHUNK_M)) };
}

const SurfaceMark *HumanSurface::find_mark(MarkId p_id) const noexcept {
    const auto it = marks_.find(p_id);
    return it != marks_.end() ? &it->second : nullptr;
}

std::vector<MarkId> HumanSurface::marks_in_chunk(int32_t p_cx, int32_t p_cz) const {
    const auto it = chunk_buckets_.find(pack_chunk(p_cx, p_cz));
    return it != chunk_buckets_.end() ? it->second : std::vector<MarkId>{};
}

void HumanSurface::add_dirty_box(const SurfaceMark &p_mark, std::vector<ChunkCoord32> &r_chunks, ApplyReport &r_report) {
    double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
    p_mark.bounds(x0, z0, x1, z1);
    if (!r_report.has_dirty_bounds()) {
        r_report.dirty_min_x = x0;
        r_report.dirty_min_z = z0;
        r_report.dirty_max_x = x1;
        r_report.dirty_max_z = z1;
    } else {
        r_report.dirty_min_x = std::min(r_report.dirty_min_x, x0);
        r_report.dirty_min_z = std::min(r_report.dirty_min_z, z0);
        r_report.dirty_max_x = std::max(r_report.dirty_max_x, x1);
        r_report.dirty_max_z = std::max(r_report.dirty_max_z, z1);
    }
    const auto cx0 = static_cast<int32_t>(std::floor(x0 / CHUNK_M));
    const auto cx1 = static_cast<int32_t>(std::floor(x1 / CHUNK_M));
    const auto cz0 = static_cast<int32_t>(std::floor(z0 / CHUNK_M));
    const auto cz1 = static_cast<int32_t>(std::floor(z1 / CHUNK_M));
    for (int32_t cz = cz0; cz <= cz1; ++cz) {
        for (int32_t cx = cx0; cx <= cx1; ++cx) {
            r_chunks.push_back({ cx, cz });
        }
    }
}

void HumanSurface::rebuild_derived_index() {
    chunk_buckets_.clear();
    bounds_min_x_ = 1.0;
    bounds_min_z_ = 1.0;
    bounds_max_x_ = -1.0;
    bounds_max_z_ = -1.0;
    for (const auto &kv : marks_) {
        const SurfaceMark &m = kv.second;
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        m.bounds(x0, z0, x1, z1);
        if (bounds_min_x_ > bounds_max_x_) {
            bounds_min_x_ = x0;
            bounds_min_z_ = z0;
            bounds_max_x_ = x1;
            bounds_max_z_ = z1;
        } else {
            bounds_min_x_ = std::min(bounds_min_x_, x0);
            bounds_min_z_ = std::min(bounds_min_z_, z0);
            bounds_max_x_ = std::max(bounds_max_x_, x1);
            bounds_max_z_ = std::max(bounds_max_z_, z1);
        }
        const auto cx0 = static_cast<int32_t>(std::floor(x0 / CHUNK_M));
        const auto cx1 = static_cast<int32_t>(std::floor(x1 / CHUNK_M));
        const auto cz0 = static_cast<int32_t>(std::floor(z0 / CHUNK_M));
        const auto cz1 = static_cast<int32_t>(std::floor(z1 / CHUNK_M));
        for (int32_t cz = cz0; cz <= cz1; ++cz) {
            for (int32_t cx = cx0; cx <= cx1; ++cx) {
                chunk_buckets_[pack_chunk(cx, cz)].push_back(kv.first);
            }
        }
    }
    cached_snapshot_.reset();
    snapshot_revision_ = ~uint64_t(0);
}

void HumanSurface::refresh_fold_guards(double p_day_seconds) noexcept {
    guards_ = sim::GuardSet{};
    if (marks_.empty()) {
        fold_state_ = fold_gate_.unfolded() ? sim::FoldState::Unfolded : sim::FoldState::Dormant;
        return;
    }
    double next_stage_s = sim::GuardSet::never;
    bool any_evolving = false;
    for (const auto &kv : marks_) {
        if (kv.second.is_evolving(succession_rules_)) {
            any_evolving = true;
            next_stage_s = std::min(next_stage_s, kv.second.seconds_to_next_stage(p_day_seconds, succession_rules_));
        }
    }
    guards_.threshold = next_stage_s;
    if (fold_gate_.unfolded()) {
        fold_state_ = sim::FoldState::Unfolded;
    } else if (any_evolving) {
        fold_state_ = sim::FoldState::Periodic;
    } else {
        fold_state_ = sim::FoldState::Steady;
    }
}

bool HumanSurface::apply_one_no_rebuild(const SurfaceCommand &p_cmd, ApplyReport &r_report) {
    switch (p_cmd.kind) {
        case SurfaceCommandKind::UpsertMark: {
            SurfaceMark incoming = p_cmd.mark;
            if (incoming.id == 0) {
                incoming.id = p_cmd.target_id;
            }
            if (incoming.id == 0) {
                return false;
            }
            const auto existing = marks_.find(incoming.id);
            if (existing != marks_.end()) {
                add_dirty_box(existing->second, r_report.dirty_chunks_32m, r_report);
                existing->second = std::move(incoming);
                add_dirty_box(existing->second, r_report.dirty_chunks_32m, r_report);
            } else {
                auto inserted = marks_.emplace(incoming.id, std::move(incoming));
                add_dirty_box(inserted.first->second, r_report.dirty_chunks_32m, r_report);
            }
            return true;
        }
        case SurfaceCommandKind::RemoveMark: {
            const auto existing = marks_.find(p_cmd.target_id);
            if (existing == marks_.end()) {
                return false;
            }
            add_dirty_box(existing->second, r_report.dirty_chunks_32m, r_report);
            marks_.erase(existing);
            return true;
        }
        case SurfaceCommandKind::SetAbandoned: {
            const auto existing = marks_.find(p_cmd.target_id);
            if (existing == marks_.end()) {
                return false;
            }
            SurfaceMark &m = existing->second;
            const double days = p_cmd.abandoned ? std::max(0.0, p_cmd.initial_abandoned_days) : 0.0;
            if (m.abandoned == p_cmd.abandoned && std::abs(m.abandoned_days - days) < 1e-9) {
                return false;
            }
            m.abandoned = p_cmd.abandoned;
            m.abandoned_days = days;
            add_dirty_box(m, r_report.dirty_chunks_32m, r_report);
            return true;
        }
        case SurfaceCommandKind::ClearAll: {
            if (marks_.empty()) {
                return false;
            }
            for (const auto &kv : marks_) {
                add_dirty_box(kv.second, r_report.dirty_chunks_32m, r_report);
            }
            marks_.clear();
            return true;
        }
    }
    return false;
}

ApplyReport HumanSurface::apply(const SurfaceCommand &p_cmd) {
    return apply_batch({ p_cmd });
}

ApplyReport HumanSurface::apply_batch(const std::vector<SurfaceCommand> &p_cmds) {
    ApplyReport report;
    for (const SurfaceCommand &cmd : p_cmds) {
        if (apply_one_no_rebuild(cmd, report)) {
            if (pending_deltas_.empty()) {
                pending_base_revision_ = revision_;
            }
            ++revision_;
            pending_deltas_.push_back(SurfaceDeltaRecord{ revision_, cmd });
            report.changed = true;
        }
    }
    report.revision = revision_;
    if (report.changed) {
        std::sort(report.dirty_chunks_32m.begin(), report.dirty_chunks_32m.end());
        report.dirty_chunks_32m.erase(
                std::unique(report.dirty_chunks_32m.begin(), report.dirty_chunks_32m.end()),
                report.dirty_chunks_32m.end());
        rebuild_derived_index();
        refresh_fold_guards(86400.0);
    }
    return report;
}

bool HumanSurface::apply_delta_batch(const SurfaceDeltaBatch &p_batch, ApplyReport &r_report, std::string &r_error) {
    if (p_batch.base_revision != revision_) {
        r_error = "地表留痕增量包起始版本号与当前账本不匹配";
        return false;
    }
    // 事务式更新：先在副本上验证整批指令版本号严格递增且全部成功，再一次性交换提交
    HumanSurface staging = *this;
    ApplyReport local_report;
    for (const SurfaceDeltaRecord &rec : p_batch.records) {
        if (rec.revision != staging.revision_ + 1) {
            r_error = "地表留痕增量包内部版本号不连续";
            return false;
        }
        if (!staging.apply_one_no_rebuild(rec.command, local_report)) {
            r_error = "地表留痕增量包指令目标不存在或未生效";
            return false;
        }
        staging.revision_ = rec.revision;
        local_report.changed = true;
    }
    if (staging.revision_ != p_batch.end_revision) {
        r_error = "地表留痕增量包结束版本号与记录不一致";
        return false;
    }
    if (local_report.changed) {
        std::sort(local_report.dirty_chunks_32m.begin(), local_report.dirty_chunks_32m.end());
        local_report.dirty_chunks_32m.erase(
                std::unique(local_report.dirty_chunks_32m.begin(), local_report.dirty_chunks_32m.end()),
                local_report.dirty_chunks_32m.end());
        staging.rebuild_derived_index();
        staging.refresh_fold_guards(86400.0);
    }
    local_report.revision = staging.revision_;
    *this = std::move(staging);
    r_report = std::move(local_report);
    return true;
}

SurfaceDeltaBatch HumanSurface::take_pending_deltas() {
    SurfaceDeltaBatch out;
    out.base_revision = pending_deltas_.empty() ? revision_ : pending_base_revision_;
    out.end_revision = revision_;
    out.records = std::move(pending_deltas_);
    pending_deltas_.clear();
    pending_base_revision_ = revision_;
    return out;
}

ApplyReport HumanSurface::advance(double p_dt_seconds, const FocusWindows &p_focus, double p_day_seconds) {
    ApplyReport report;
    report.revision = revision_;
    const double dt_s = std::isfinite(p_dt_seconds) && p_dt_seconds > 0.0 ? p_dt_seconds : 0.0;
    const double day_s = std::isfinite(p_day_seconds) && p_day_seconds > 0.0 ? p_day_seconds : 86400.0;

    // 结合所有非飞掠玩家观察窗更新空间回滞门控
    double cx = 0.0, cz = 0.0, extent = 0.0;
    if (bounds_min_x_ <= bounds_max_x_) {
        cx = 0.5 * (bounds_min_x_ + bounds_max_x_);
        cz = 0.5 * (bounds_min_z_ + bounds_max_z_);
        extent = 0.5 * std::hypot(bounds_max_x_ - bounds_min_x_, bounds_max_z_ - bounds_min_z_);
    }
    fold_gate_.update(cx, cz, extent, p_focus, dt_s);

    if (dt_s > 0.0 && !marks_.empty()) {
        const double delta_days = dt_s / day_s;
        for (auto &kv : marks_) {
            SurfaceMark &m = kv.second;
            if (!m.is_evolving(succession_rules_)) {
                continue;
            }
            const SuccessionStage before_stage = m.stage(succession_rules_);
            const float before_eff = m.effective_intensity(succession_rules_);
            m.abandoned_days = std::min(succession_rules_.forest_days, m.abandoned_days + delta_days);
            const SuccessionStage after_stage = m.stage(succession_rules_);
            const float after_eff = m.effective_intensity(succession_rules_);
            // 折叠态下仅在跨过演替阶段阈值（或展开态下强度显著变化）时才标脏刷新渲染网格
            const bool visual_shift = after_stage != before_stage ||
                    (fold_gate_.unfolded() && std::abs(after_eff - before_eff) >= 0.02f);
            if (visual_shift) {
                add_dirty_box(m, report.dirty_chunks_32m, report);
                report.changed = true;
            }
        }
    }

    if (report.changed) {
        ++revision_;
        report.revision = revision_;
        std::sort(report.dirty_chunks_32m.begin(), report.dirty_chunks_32m.end());
        report.dirty_chunks_32m.erase(
                std::unique(report.dirty_chunks_32m.begin(), report.dirty_chunks_32m.end()),
                report.dirty_chunks_32m.end());
        cached_snapshot_.reset();
        snapshot_revision_ = ~uint64_t(0);
    }
    refresh_fold_guards(day_s);
    return report;
}

std::shared_ptr<const TerrainSurfaceOverlay> HumanSurface::snapshot() const {
    if (marks_.empty()) {
        return nullptr;
    }
    if (snapshot_revision_ == revision_ && cached_snapshot_) {
        return cached_snapshot_;
    }
    std::vector<SurfaceMark> active;
    active.reserve(marks_.size());
    for (const auto &kv : marks_) {
        const SurfaceMark &m = kv.second;
        if (m.effective_intensity(succession_rules_) > 0.0f ||
                (m.kind == MarkKind::PlatformGrading && (m.exclude_water || m.zone_flags != 0))) {
            active.push_back(m);
        }
    }
    if (active.empty()) {
        cached_snapshot_.reset();
        snapshot_revision_ = revision_;
        return nullptr;
    }
    cached_snapshot_ = std::make_shared<const HumanSurfaceOverlaySnapshot>(
            revision_, succession_rules_, std::move(active));
    snapshot_revision_ = revision_;
    return cached_snapshot_;
}

std::vector<uint8_t> HumanSurface::encode_ledger() const {
    ByteWriter w;
    w.u32(LEDGER_MAGIC);
    w.u32(1u); // version 1：仅持久化权威真相记录，派生 32 m 空间桶 0 字节落盘
    w.u64(revision_);
    w.f64(succession_rules_.herb_days);
    w.f64(succession_rules_.shrub_days);
    w.f64(succession_rules_.forest_days);
    w.u32(static_cast<uint32_t>(marks_.size()));
    for (const auto &kv : marks_) {
        std::vector<uint8_t> mark_bytes;
        encode_surface_mark(kv.second, mark_bytes);
        w.u32(static_cast<uint32_t>(mark_bytes.size()));
        w.raw(mark_bytes.data(), mark_bytes.size());
    }
    return w.take();
}

bool HumanSurface::decode_ledger(const uint8_t *p_data, size_t p_size, HumanSurface &r_out, std::string &r_error) {
    ByteReader r(p_data, p_size);
    uint32_t magic = 0, version = 0;
    if (!r.u32(magic) || magic != LEDGER_MAGIC || !r.u32(version) || version != 1u) {
        r_error = "人类地表留痕账本魔数或版本不支持";
        return false;
    }
    uint64_t rev = 0;
    SuccessionRules rules;
    uint32_t count = 0;
    if (!r.u64(rev) || !r.f64(rules.herb_days) || !r.f64(rules.shrub_days) || !r.f64(rules.forest_days) ||
            !r.u32(count) || count > MAX_LEDGER_MARKS ||
            !(rules.herb_days > 0.0 && rules.shrub_days >= rules.herb_days && rules.forest_days >= rules.shrub_days)) {
        r_error = "人类地表留痕账本头部参数损坏";
        return false;
    }
    HumanSurface staging(rules, r_out.focus_rules());
    staging.revision_ = rev;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t blob_len = 0;
        if (!r.u32(blob_len) || blob_len == 0 || blob_len > r.remaining()) {
            r_error = "人类地表留痕记录字节长度越界";
            return false;
        }
        std::vector<uint8_t> blob(blob_len);
        if (!r.raw(blob.data(), blob_len)) {
            r_error = "人类地表留痕记录读取失败";
            return false;
        }
        SurfaceMark mark;
        if (!decode_surface_mark(blob.data(), blob.size(), mark, r_error)) {
            return false;
        }
        if (mark.id == 0 || staging.marks_.count(mark.id) != 0) {
            r_error = "人类地表留痕记录 ID 为零或重复";
            return false;
        }
        staging.marks_.emplace(mark.id, std::move(mark));
    }
    if (!r.eof()) {
        r_error = "人类地表留痕账本存在多余尾字节";
        return false;
    }
    staging.rebuild_derived_index();
    staging.refresh_fold_guards(86400.0);
    r_out = std::move(staging);
    return true;
}

} // namespace human::surface
