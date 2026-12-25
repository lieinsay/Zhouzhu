#include "world_compose/entity_registry.h"

#include "world_data/binary_codec.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace zhouzhu::world_compose {
namespace {

constexpr int32_t kMaxGridSpanPerAxis = 512;
constexpr size_t kMaxSerializedEntities = 2000000u;

bool is_finite3(double a, double b, double c) noexcept {
    return std::isfinite(a) && std::isfinite(b) && std::isfinite(c);
}

} // namespace

const char *entity_kind_name(EntityKind kind) noexcept {
    switch (kind) {
        case EntityKind::RiverSegment: return "RiverSegment";
        case EntityKind::LakeBasin: return "LakeBasin";
        case EntityKind::ExcavatedCanal: return "ExcavatedCanal";
        case EntityKind::EarthDam: return "EarthDam";
        case EntityKind::WaterBarrel: return "WaterBarrel";
    }
    return "Unknown";
}

// ---------------------------------------------------------------- RecipeCatalog

RecipeCatalog::RecipeCatalog() {
    dense_ = {
        RecipeDef{
            kRecipeRiverSegment,
            EntityKind::RiverSegment,
            "天然河段",
            4.0,
            0.8,
            0.0,
            0.0,
            false,
            false,
        },
        RecipeDef{
            kRecipeLakeBasin,
            EntityKind::LakeBasin,
            "天然湖盆",
            50.0,
            4.0,
            0.0,
            0.0,
            false,
            false,
        },
        RecipeDef{
            kRecipeExcavatedCanal,
            EntityKind::ExcavatedCanal,
            "开挖水渠",
            3.0,
            1.2,
            0.0,
            0.0,
            false,
            false,
        },
        RecipeDef{
            kRecipeEarthDam,
            EntityKind::EarthDam,
            "夯土拦河坝",
            6.0,
            2.0,
            0.0,
            0.0,
            true,
            false,
        },
        RecipeDef{
            kRecipeWaterBarrel,
            EntityKind::WaterBarrel,
            "露天接雨木桶",
            0.8,
            1.0,
            0.25,
            0.5,
            false,
            true,
        },
    };

    uint32_t max_id = 0;
    for (const auto &r : dense_) {
        max_id = std::max(max_id, r.recipe_id);
    }
    by_recipe_id_.assign(static_cast<size_t>(max_id) + 1u, -1);
    for (size_t i = 0; i < dense_.size(); ++i) {
        const auto &r = dense_[i];
        by_recipe_id_[static_cast<size_t>(r.recipe_id)] = static_cast<int32_t>(i);
        const auto k = static_cast<size_t>(r.kind);
        if (k < 5u) {
            by_kind_[k] = static_cast<int32_t>(i);
        }
    }
}

const RecipeCatalog &RecipeCatalog::instance() noexcept {
    static const RecipeCatalog kCatalog;
    return kCatalog;
}

const RecipeDef *RecipeCatalog::find(uint32_t recipe_id) const noexcept {
    if (static_cast<size_t>(recipe_id) >= by_recipe_id_.size()) return nullptr;
    const int32_t idx = by_recipe_id_[static_cast<size_t>(recipe_id)];
    return (idx >= 0) ? &dense_[static_cast<size_t>(idx)] : nullptr;
}

const RecipeDef &RecipeCatalog::get(uint32_t recipe_id) const noexcept {
    if (const RecipeDef *found = find(recipe_id)) {
        return *found;
    }
    return dense_.front();
}

const RecipeDef &RecipeCatalog::by_kind(EntityKind kind) const noexcept {
    const auto k = static_cast<size_t>(kind);
    if (k < 5u && by_kind_[k] >= 0) {
        return dense_[static_cast<size_t>(by_kind_[k])];
    }
    return dense_.front();
}

uint32_t RecipeCatalog::recipe_id_for_kind(EntityKind kind) const noexcept {
    return by_kind(kind).recipe_id;
}

// ---------------------------------------------------------------- SpatialGrid2D

SpatialGrid2D::SpatialGrid2D(double cell_size_m) noexcept
    : cell_size_m_((std::isfinite(cell_size_m) && cell_size_m >= 1.0) ? cell_size_m : kDefaultCellSizeM) {}

uint64_t SpatialGrid2D::pack_cell(int32_t gx, int32_t gz) noexcept {
    return (static_cast<uint64_t>(static_cast<uint32_t>(gx)) << 32u) |
           static_cast<uint64_t>(static_cast<uint32_t>(gz));
}

int32_t SpatialGrid2D::to_cell(double coord_m) const noexcept {
    const double scaled = std::floor(coord_m / cell_size_m_);
    if (scaled <= static_cast<double>(std::numeric_limits<int32_t>::min() / 2)) {
        return std::numeric_limits<int32_t>::min() / 2;
    }
    if (scaled >= static_cast<double>(std::numeric_limits<int32_t>::max() / 2)) {
        return std::numeric_limits<int32_t>::max() / 2;
    }
    return static_cast<int32_t>(scaled);
}

void SpatialGrid2D::clear() noexcept {
    buckets_.clear();
    items_.clear();
}

void SpatialGrid2D::remove(EntityId id) noexcept {
    if (id == kInvalidEntityId) return;
    const auto it = items_.find(id);
    if (it == items_.end()) return;

    const ItemBounds b = it->second;
    items_.erase(it);

    for (int32_t gz = b.gz0; gz <= b.gz1; ++gz) {
        for (int32_t gx = b.gx0; gx <= b.gx1; ++gx) {
            const uint64_t key = pack_cell(gx, gz);
            auto bit = buckets_.find(key);
            if (bit == buckets_.end()) continue;
            auto &vec = bit->second;
            for (size_t i = 0; i < vec.size(); ++i) {
                if (vec[i] == id) {
                    vec[i] = vec.back();
                    vec.pop_back();
                    break;
                }
            }
            if (vec.empty()) {
                buckets_.erase(bit);
            }
        }
    }
}

void SpatialGrid2D::upsert(EntityId id, double x_m, double z_m, double radius_m) {
    if (id == kInvalidEntityId || !std::isfinite(x_m) || !std::isfinite(z_m)) {
        return;
    }
    remove(id);

    const double r = (std::isfinite(radius_m) && radius_m > 0.0)
            ? std::min(radius_m, cell_size_m_ * static_cast<double>(kMaxGridSpanPerAxis / 2))
            : 0.0;
    const int32_t gx0 = to_cell(x_m - r);
    const int32_t gz0 = to_cell(z_m - r);
    const int32_t gx1 = std::min(gx0 + kMaxGridSpanPerAxis, to_cell(x_m + r));
    const int32_t gz1 = std::min(gz0 + kMaxGridSpanPerAxis, to_cell(z_m + r));

    ItemBounds b;
    b.x_m = x_m;
    b.z_m = z_m;
    b.radius_m = (std::isfinite(radius_m) && radius_m > 0.0) ? radius_m : 0.0;
    b.gx0 = gx0;
    b.gz0 = gz0;
    b.gx1 = gx1;
    b.gz1 = gz1;
    items_.emplace(id, b);

    for (int32_t gz = gz0; gz <= gz1; ++gz) {
        for (int32_t gx = gx0; gx <= gx1; ++gx) {
            buckets_[pack_cell(gx, gz)].push_back(id);
        }
    }
}

void SpatialGrid2D::query_radius(double x_m, double z_m, double radius_m, std::vector<EntityId> &r_out) const {
    r_out.clear();
    if (!std::isfinite(x_m) || !std::isfinite(z_m) || !std::isfinite(radius_m) || radius_m < 0.0) {
        return;
    }

    const double r = std::min(radius_m, cell_size_m_ * static_cast<double>(kMaxGridSpanPerAxis / 2));
    const int32_t gx0 = to_cell(x_m - r);
    const int32_t gz0 = to_cell(z_m - r);
    const int32_t gx1 = std::min(gx0 + kMaxGridSpanPerAxis, to_cell(x_m + r));
    const int32_t gz1 = std::min(gz0 + kMaxGridSpanPerAxis, to_cell(z_m + r));

    for (int32_t gz = gz0; gz <= gz1; ++gz) {
        for (int32_t gx = gx0; gx <= gx1; ++gx) {
            const auto bit = buckets_.find(pack_cell(gx, gz));
            if (bit == buckets_.end()) continue;
            for (const EntityId id : bit->second) {
                r_out.push_back(id);
            }
        }
    }

    if (r_out.empty()) return;

    std::sort(r_out.begin(), r_out.end());
    r_out.erase(std::unique(r_out.begin(), r_out.end()), r_out.end());

    size_t write_idx = 0;
    for (size_t i = 0; i < r_out.size(); ++i) {
        const EntityId id = r_out[i];
        const auto iit = items_.find(id);
        if (iit == items_.end()) continue;
        const double dx = iit->second.x_m - x_m;
        const double dz = iit->second.z_m - z_m;
        const double reach = radius_m + iit->second.radius_m;
        if (dx * dx + dz * dz <= reach * reach + 1e-9) {
            r_out[write_idx++] = id;
        }
    }
    r_out.resize(write_idx);
}

// ---------------------------------------------------------------- EntityRegistry

void EntityRegistry::clear() noexcept {
    next_entity_id_ = 1;
    transforms_.clear();
    water_bindings_.clear();
    terrain_edits_.clear();
    portables_.clear();
    spatial_grid_.clear();
}

EntityId EntityRegistry::create_entity(uint32_t recipe_id, const std::string &scope_key,
        double x_m, double y_m, double z_m, double radius_m) {
    const EntityId id = next_entity_id_++;
    TransformEntry tr;
    tr.entity_id = id;
    tr.recipe_id = recipe_id;
    tr.scope_key = scope_key;
    tr.x_m = x_m;
    tr.y_m = y_m;
    tr.z_m = z_m;
    tr.radius_m = std::max(0.0, radius_m);
    transforms_.upsert(std::move(tr));
    spatial_grid_.upsert(id, x_m, z_m, std::max(0.0, radius_m));
    return id;
}

bool EntityRegistry::upsert_transform(TransformEntry entry) {
    if (entry.entity_id == kInvalidEntityId ||
            RecipeCatalog::instance().find(entry.recipe_id) == nullptr ||
            !is_finite3(entry.x_m, entry.y_m, entry.z_m) ||
            !std::isfinite(entry.radius_m) || entry.radius_m < 0.0) {
        return false;
    }
    const EntityId id = entry.entity_id;
    const double x = entry.x_m;
    const double z = entry.z_m;
    const double r = entry.radius_m;
    if (id >= next_entity_id_) {
        next_entity_id_ = id + 1;
    }
    transforms_.upsert(std::move(entry));
    spatial_grid_.upsert(id, x, z, r);
    return true;
}

bool EntityRegistry::update_transform(EntityId id, double x_m, double y_m, double z_m, double radius_m) {
    TransformEntry *tr = transforms_.find_mut(id);
    if (!tr || !is_finite3(x_m, y_m, z_m) || !std::isfinite(radius_m) || radius_m < 0.0) {
        return false;
    }
    tr->x_m = x_m;
    tr->y_m = y_m;
    tr->z_m = z_m;
    tr->radius_m = radius_m;
    spatial_grid_.upsert(id, x_m, z_m, radius_m);
    return true;
}

bool EntityRegistry::destroy_entity(EntityId id) noexcept {
    if (!transforms_.remove(id)) return false;
    water_bindings_.remove(id);
    terrain_edits_.remove(id);
    portables_.remove(id);
    spatial_grid_.remove(id);
    return true;
}

void EntityRegistry::set_water_binding(WaterBindingEntry entry) {
    if (entry.entity_id == kInvalidEntityId || !transforms_.contains(entry.entity_id)) return;
    water_bindings_.upsert(std::move(entry));
}

void EntityRegistry::set_terrain_edit(TerrainEditEntry entry) {
    if (entry.entity_id == kInvalidEntityId || !transforms_.contains(entry.entity_id)) return;
    terrain_edits_.upsert(std::move(entry));
}

void EntityRegistry::set_portable(PortableEntry entry) {
    if (entry.entity_id == kInvalidEntityId || !transforms_.contains(entry.entity_id)) return;
    portables_.upsert(std::move(entry));
}

const RecipeDef *EntityRegistry::find_recipe_of(EntityId id) const noexcept {
    const TransformEntry *tr = transforms_.find(id);
    if (!tr) return nullptr;
    return RecipeCatalog::instance().find(tr->recipe_id);
}

bool EntityRegistry::try_get_kind(EntityId id, EntityKind &r_kind) const noexcept {
    const RecipeDef *rec = find_recipe_of(id);
    if (!rec) return false;
    r_kind = rec->kind;
    return true;
}

size_t EntityRegistry::count_by_kind(EntityKind kind) const noexcept {
    size_t n = 0;
    const auto &cat = RecipeCatalog::instance();
    for (const auto &tr : transforms_.dense()) {
        const RecipeDef *rec = cat.find(tr.recipe_id);
        if (rec && rec->kind == kind) ++n;
    }
    return n;
}

std::string EntityRegistry::serialize_bytes() const {
    world_data::BinaryWriter w;
    w.reserve(64u + transforms_.size() * 96u);
    w.write_header(kCodecMagic, kCodecVersion, 0u);
    w.u64(next_entity_id_);

    // 按 EntityId 升序序列化全部紧凑表，保证跨运行逐字节确定性
    std::vector<const TransformEntry *> sorted_tr;
    sorted_tr.reserve(transforms_.size());
    for (const auto &e : transforms_.dense()) sorted_tr.push_back(&e);
    std::sort(sorted_tr.begin(), sorted_tr.end(),
            [](const TransformEntry *a, const TransformEntry *b) { return a->entity_id < b->entity_id; });

    w.u32(static_cast<uint32_t>(sorted_tr.size()));
    for (const TransformEntry *e : sorted_tr) {
        w.u64(e->entity_id);
        w.u32(e->recipe_id);
        w.str(e->scope_key, 4096u);
        w.f64(e->x_m);
        w.f64(e->y_m);
        w.f64(e->z_m);
        w.f64(e->radius_m);
    }

    std::vector<const WaterBindingEntry *> sorted_wb;
    sorted_wb.reserve(water_bindings_.size());
    for (const auto &e : water_bindings_.dense()) sorted_wb.push_back(&e);
    std::sort(sorted_wb.begin(), sorted_wb.end(),
            [](const WaterBindingEntry *a, const WaterBindingEntry *b) { return a->entity_id < b->entity_id; });

    w.u32(static_cast<uint32_t>(sorted_wb.size()));
    for (const WaterBindingEntry *e : sorted_wb) {
        w.u64(e->entity_id);
        w.i32(e->container_idx);
        w.i32(e->primary_door_idx);
    }

    std::vector<const TerrainEditEntry *> sorted_te;
    sorted_te.reserve(terrain_edits_.size());
    for (const auto &e : terrain_edits_.dense()) sorted_te.push_back(&e);
    std::sort(sorted_te.begin(), sorted_te.end(),
            [](const TerrainEditEntry *a, const TerrainEditEntry *b) { return a->entity_id < b->entity_id; });

    w.u32(static_cast<uint32_t>(sorted_te.size()));
    for (const TerrainEditEntry *e : sorted_te) {
        w.u64(e->entity_id);
        w.f64(e->x0_m);
        w.f64(e->z0_m);
        w.f64(e->x1_m);
        w.f64(e->z1_m);
        w.f64(e->bed_y_m);
        w.f64(e->width_m);
        w.f64(e->depth_m);
        w.b8(e->is_dam);
        w.f64(e->crest_raise_m);
    }

    std::vector<const PortableEntry *> sorted_pe;
    sorted_pe.reserve(portables_.size());
    for (const auto &e : portables_.dense()) sorted_pe.push_back(&e);
    std::sort(sorted_pe.begin(), sorted_pe.end(),
            [](const PortableEntry *a, const PortableEntry *b) { return a->entity_id < b->entity_id; });

    w.u32(static_cast<uint32_t>(sorted_pe.size()));
    for (const PortableEntry *e : sorted_pe) {
        w.u64(e->entity_id);
        w.b8(e->picked_up);
        w.f64(e->catch_area_m2);
    }

    w.append_crc32();
    return w.take();
}

bool EntityRegistry::deserialize_bytes(std::string_view bytes, std::string &r_error) {
    world_data::BinaryReader rd(bytes);
    if (!rd.verify_trailing_crc32(r_error)) {
        r_error = "EntityRegistry 校验尾 CRC32 失败: " + r_error;
        return false;
    }
    world_data::BinaryHeader hdr;
    if (!rd.read_header(kCodecMagic, hdr, r_error)) {
        r_error = "EntityRegistry 头部校验失败: " + r_error;
        return false;
    }
    if (hdr.format_version != kCodecVersion) {
        r_error = "EntityRegistry 格式版本不支持: " + std::to_string(hdr.format_version);
        return false;
    }

    EntityRegistry cand;
    uint64_t next_id = 0;
    if (!rd.u64(next_id) || next_id == 0) {
        r_error = "EntityRegistry next_entity_id 非法";
        return false;
    }

    uint32_t n_tr = 0;
    if (!rd.u32(n_tr) || n_tr > kMaxSerializedEntities) {
        r_error = "EntityRegistry TransformEntry 数量越界";
        return false;
    }
    EntityId max_seen_id = 0;
    for (uint32_t i = 0; i < n_tr; ++i) {
        TransformEntry e;
        if (!rd.u64(e.entity_id) || e.entity_id == kInvalidEntityId ||
                !rd.u32(e.recipe_id) ||
                !rd.str(e.scope_key, 4096u) ||
                !rd.f64_finite(e.x_m, r_error) ||
                !rd.f64_finite(e.y_m, r_error) ||
                !rd.f64_finite(e.z_m, r_error) ||
                !rd.f64_finite(e.radius_m, r_error)) {
            if (r_error.empty()) r_error = "EntityRegistry TransformEntry 字段损坏";
            return false;
        }
        if (e.radius_m < 0.0) {
            r_error = "EntityRegistry TransformEntry 半径不能为负";
            return false;
        }
        if (RecipeCatalog::instance().find(e.recipe_id) == nullptr) {
            r_error = "EntityRegistry TransformEntry 引用了未知 recipe_id: " + std::to_string(e.recipe_id);
            return false;
        }
        if (cand.transforms_.contains(e.entity_id)) {
            r_error = "EntityRegistry 存在重复 EntityId: " + std::to_string(e.entity_id);
            return false;
        }
        max_seen_id = std::max(max_seen_id, e.entity_id);
        cand.upsert_transform(std::move(e));
    }

    if (next_id <= max_seen_id) {
        r_error = "EntityRegistry next_entity_id 小于或等于已存在的最大 EntityId";
        return false;
    }
    cand.next_entity_id_ = next_id;

    uint32_t n_wb = 0;
    if (!rd.u32(n_wb) || n_wb > n_tr) {
        r_error = "EntityRegistry WaterBindingEntry 数量非法";
        return false;
    }
    for (uint32_t i = 0; i < n_wb; ++i) {
        WaterBindingEntry e;
        if (!rd.u64(e.entity_id) || !rd.i32(e.container_idx) || !rd.i32(e.primary_door_idx)) {
            r_error = "EntityRegistry WaterBindingEntry 字段截断";
            return false;
        }
        if (!cand.transforms_.contains(e.entity_id) || cand.water_bindings_.contains(e.entity_id)) {
            r_error = "EntityRegistry WaterBindingEntry 实体引用非法或重复";
            return false;
        }
        if (e.container_idx < -1 || e.primary_door_idx < -1) {
            r_error = "EntityRegistry WaterBindingEntry 容器或门索引越界";
            return false;
        }
        cand.water_bindings_.upsert(std::move(e));
    }

    uint32_t n_te = 0;
    if (!rd.u32(n_te) || n_te > n_tr) {
        r_error = "EntityRegistry TerrainEditEntry 数量非法";
        return false;
    }
    for (uint32_t i = 0; i < n_te; ++i) {
        TerrainEditEntry e;
        if (!rd.u64(e.entity_id) ||
                !rd.f64_finite(e.x0_m, r_error) ||
                !rd.f64_finite(e.z0_m, r_error) ||
                !rd.f64_finite(e.x1_m, r_error) ||
                !rd.f64_finite(e.z1_m, r_error) ||
                !rd.f64_finite(e.bed_y_m, r_error) ||
                !rd.f64_finite(e.width_m, r_error) ||
                !rd.f64_finite(e.depth_m, r_error) ||
                !rd.b8(e.is_dam) ||
                !rd.f64_finite(e.crest_raise_m, r_error)) {
            if (r_error.empty()) r_error = "EntityRegistry TerrainEditEntry 字段损坏";
            return false;
        }
        if (!cand.transforms_.contains(e.entity_id) || cand.terrain_edits_.contains(e.entity_id)) {
            r_error = "EntityRegistry TerrainEditEntry 实体引用非法或重复";
            return false;
        }
        if (e.width_m < 0.0 || e.depth_m < 0.0 || e.crest_raise_m < 0.0) {
            r_error = "EntityRegistry TerrainEditEntry 几何尺寸不能为负";
            return false;
        }
        cand.terrain_edits_.upsert(std::move(e));
    }

    uint32_t n_pe = 0;
    if (!rd.u32(n_pe) || n_pe > n_tr) {
        r_error = "EntityRegistry PortableEntry 数量非法";
        return false;
    }
    for (uint32_t i = 0; i < n_pe; ++i) {
        PortableEntry e;
        if (!rd.u64(e.entity_id) || !rd.b8(e.picked_up) || !rd.f64_finite(e.catch_area_m2, r_error)) {
            if (r_error.empty()) r_error = "EntityRegistry PortableEntry 字段损坏";
            return false;
        }
        if (!cand.transforms_.contains(e.entity_id) || cand.portables_.contains(e.entity_id)) {
            r_error = "EntityRegistry PortableEntry 实体引用非法或重复";
            return false;
        }
        if (e.catch_area_m2 < 0.0) {
            r_error = "EntityRegistry PortableEntry 集雨面积不能为负";
            return false;
        }
        cand.portables_.upsert(std::move(e));
    }

    if (!rd.expect_eof(r_error)) {
        return false;
    }

    *this = std::move(cand);
    return true;
}

bool EntityRegistry::deserialize_bytes(std::string_view bytes) {
    std::string err;
    return deserialize_bytes(bytes, err);
}

} // namespace zhouzhu::world_compose
