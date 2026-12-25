#pragma once

// 纯 C++17 数据导向（DOD）世界组合注册表（零 Godot 头文件）。
// 设计红线：
//   1. 全宇宙静态共享唯一一份只读 RecipeCatalog，按 recipe_id O(1) 查表；
//   2. 各能力表使用紧凑连续数组（Dense std::vector）+ 稀疏下标哈希（O(1) 查表，swap-and-pop 删除）；
//   3. WaterBindingEntry 仅记录容器/接触门下标，严禁缓存任何水量或水位副本；
//   4. SpatialGrid2D 提供 64.0m 均匀空间哈希，返回确定性去重升序结果。

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace zhouzhu::world_compose {

using EntityId = uint64_t;
constexpr EntityId kInvalidEntityId = 0;

enum class EntityKind : uint8_t {
    RiverSegment = 0,
    LakeBasin = 1,
    ExcavatedCanal = 2,
    EarthDam = 3,
    WaterBarrel = 4,
};

const char *entity_kind_name(EntityKind kind) noexcept;

enum BuiltinRecipeId : uint32_t {
    kRecipeRiverSegment = 1,
    kRecipeLakeBasin = 2,
    kRecipeExcavatedCanal = 3,
    kRecipeEarthDam = 4,
    kRecipeWaterBarrel = 5,
};

struct RecipeDef {
    uint32_t recipe_id = 0;
    EntityKind kind = EntityKind::RiverSegment;
    std::string name;
    double default_width_m = 0.0;
    double default_depth_m = 0.0;
    double default_capacity_m3 = 0.0;
    double catch_area_m2 = 0.0;
    bool erodible = false;
    bool portable = false;
};

// 全宇宙唯一静态只读配方表（O(1) 按 recipe_id 或 EntityKind 索引）
class RecipeCatalog {
public:
    static const RecipeCatalog &instance() noexcept;

    const RecipeDef *find(uint32_t recipe_id) const noexcept;
    const RecipeDef &get(uint32_t recipe_id) const noexcept;
    const RecipeDef &by_kind(EntityKind kind) const noexcept;
    uint32_t recipe_id_for_kind(EntityKind kind) const noexcept;

    size_t count() const noexcept { return dense_.size(); }
    const std::vector<RecipeDef> &all() const noexcept { return dense_; }

private:
    RecipeCatalog();

    std::vector<RecipeDef> dense_;
    std::vector<int32_t> by_recipe_id_;
    int32_t by_kind_[5]{-1, -1, -1, -1, -1};
};

struct TransformEntry {
    EntityId entity_id = kInvalidEntityId;
    uint32_t recipe_id = 0;
    std::string scope_key;
    double x_m = 0.0;
    double y_m = 0.0;
    double z_m = 0.0;
    double radius_m = 0.0;
};

// 严格只绑定纯容器水求解器下标，绝不保存任何水量或水位副本
struct WaterBindingEntry {
    EntityId entity_id = kInvalidEntityId;
    int32_t container_idx = -1;
    int32_t primary_door_idx = -1;
};

struct TerrainEditEntry {
    EntityId entity_id = kInvalidEntityId;
    double x0_m = 0.0;
    double z0_m = 0.0;
    double x1_m = 0.0;
    double z1_m = 0.0;
    double bed_y_m = 0.0;
    double width_m = 0.0;
    double depth_m = 0.0;
    bool is_dam = false;
    double crest_raise_m = 0.0;
};

struct PortableEntry {
    EntityId entity_id = kInvalidEntityId;
    bool picked_up = false;
    double catch_area_m2 = 0.0;
};

// 通用紧凑能力表（Dense Array + Sparse Index Map，O(1) 查增删）
template <typename Entry>
class DenseCapabilityTable {
public:
    void clear() noexcept {
        entries_.clear();
        index_by_id_.clear();
    }

    size_t size() const noexcept { return entries_.size(); }
    bool empty() const noexcept { return entries_.empty(); }
    const std::vector<Entry> &dense() const noexcept { return entries_; }
    std::vector<Entry> &dense_mut() noexcept { return entries_; }

    bool contains(EntityId id) const noexcept {
        return id != kInvalidEntityId && index_by_id_.find(id) != index_by_id_.end();
    }

    const Entry *find(EntityId id) const noexcept {
        if (id == kInvalidEntityId) return nullptr;
        const auto it = index_by_id_.find(id);
        if (it == index_by_id_.end()) return nullptr;
        return &entries_[static_cast<size_t>(it->second)];
    }

    Entry *find_mut(EntityId id) noexcept {
        if (id == kInvalidEntityId) return nullptr;
        const auto it = index_by_id_.find(id);
        if (it == index_by_id_.end()) return nullptr;
        return &entries_[static_cast<size_t>(it->second)];
    }

    Entry &upsert(Entry entry) {
        const EntityId id = entry.entity_id;
        auto it = index_by_id_.find(id);
        if (it != index_by_id_.end()) {
            Entry &slot = entries_[static_cast<size_t>(it->second)];
            slot = std::move(entry);
            return slot;
        }
        const uint32_t idx = static_cast<uint32_t>(entries_.size());
        entries_.push_back(std::move(entry));
        index_by_id_.emplace(id, idx);
        return entries_.back();
    }

    bool remove(EntityId id) noexcept {
        if (id == kInvalidEntityId) return false;
        const auto it = index_by_id_.find(id);
        if (it == index_by_id_.end()) return false;
        const uint32_t idx = it->second;
        const uint32_t last_idx = static_cast<uint32_t>(entries_.size() - 1);
        if (idx != last_idx) {
            entries_[static_cast<size_t>(idx)] = std::move(entries_[static_cast<size_t>(last_idx)]);
            index_by_id_[entries_[static_cast<size_t>(idx)].entity_id] = idx;
        }
        entries_.pop_back();
        index_by_id_.erase(it);
        return true;
    }

private:
    std::vector<Entry> entries_;
    std::unordered_map<EntityId, uint32_t> index_by_id_;
};

// 64.0m 均匀平面网格空间哈希
class SpatialGrid2D {
public:
    static constexpr double kDefaultCellSizeM = 64.0;

    explicit SpatialGrid2D(double cell_size_m = kDefaultCellSizeM) noexcept;

    double cell_size_m() const noexcept { return cell_size_m_; }
    size_t tracked_count() const noexcept { return items_.size(); }

    void clear() noexcept;
    void upsert(EntityId id, double x_m, double z_m, double radius_m);
    void remove(EntityId id) noexcept;
    void query_radius(double x_m, double z_m, double radius_m, std::vector<EntityId> &r_out) const;

private:
    struct ItemBounds {
        double x_m = 0.0;
        double z_m = 0.0;
        double radius_m = 0.0;
        int32_t gx0 = 0;
        int32_t gz0 = 0;
        int32_t gx1 = 0;
        int32_t gz1 = 0;
    };

    static uint64_t pack_cell(int32_t gx, int32_t gz) noexcept;
    int32_t to_cell(double coord_m) const noexcept;

    double cell_size_m_ = kDefaultCellSizeM;
    std::unordered_map<uint64_t, std::vector<EntityId>> buckets_;
    std::unordered_map<EntityId, ItemBounds> items_;
};

class EntityRegistry {
public:
    static constexpr char kCodecMagic[4] = {'Z', 'Z', 'E', 'C'};
    static constexpr uint32_t kCodecVersion = 1;

    EntityRegistry() = default;

    void clear() noexcept;

    EntityId allocate_id() noexcept { return next_entity_id_++; }
    EntityId next_entity_id() const noexcept { return next_entity_id_; }

    EntityId create_entity(uint32_t recipe_id, const std::string &scope_key,
            double x_m, double y_m, double z_m, double radius_m);

    bool upsert_transform(TransformEntry entry);
    bool update_transform(EntityId id, double x_m, double y_m, double z_m, double radius_m);
    bool destroy_entity(EntityId id) noexcept;

    void set_water_binding(WaterBindingEntry entry);
    void set_terrain_edit(TerrainEditEntry entry);
    void set_portable(PortableEntry entry);

    bool exists(EntityId id) const noexcept { return transforms_.contains(id); }
    const TransformEntry *find_transform(EntityId id) const noexcept { return transforms_.find(id); }
    TransformEntry *find_transform_mut(EntityId id) noexcept { return transforms_.find_mut(id); }
    const WaterBindingEntry *find_water_binding(EntityId id) const noexcept { return water_bindings_.find(id); }
    WaterBindingEntry *find_water_binding_mut(EntityId id) noexcept { return water_bindings_.find_mut(id); }
    const TerrainEditEntry *find_terrain_edit(EntityId id) const noexcept { return terrain_edits_.find(id); }
    TerrainEditEntry *find_terrain_edit_mut(EntityId id) noexcept { return terrain_edits_.find_mut(id); }
    const PortableEntry *find_portable(EntityId id) const noexcept { return portables_.find(id); }
    PortableEntry *find_portable_mut(EntityId id) noexcept { return portables_.find_mut(id); }

    const RecipeDef *find_recipe_of(EntityId id) const noexcept;
    bool try_get_kind(EntityId id, EntityKind &r_kind) const noexcept;

    size_t entity_count() const noexcept { return transforms_.size(); }
    size_t count_by_kind(EntityKind kind) const noexcept;

    const DenseCapabilityTable<TransformEntry> &transforms() const noexcept { return transforms_; }
    const DenseCapabilityTable<WaterBindingEntry> &water_bindings() const noexcept { return water_bindings_; }
    const DenseCapabilityTable<TerrainEditEntry> &terrain_edits() const noexcept { return terrain_edits_; }
    const DenseCapabilityTable<PortableEntry> &portables() const noexcept { return portables_; }
    const SpatialGrid2D &spatial_grid() const noexcept { return spatial_grid_; }

    void query_radius(double x_m, double z_m, double radius_m, std::vector<EntityId> &r_out) const {
        spatial_grid_.query_radius(x_m, z_m, radius_m, r_out);
    }

    // 二进制序列化与事务式反序列化（魔数 "ZZEC"、版本 1、末尾 CRC32；失败绝不污染原对象）
    std::string serialize_bytes() const;
    bool deserialize_bytes(std::string_view bytes, std::string &r_error);
    bool deserialize_bytes(std::string_view bytes);

private:
    EntityId next_entity_id_ = 1;
    DenseCapabilityTable<TransformEntry> transforms_;
    DenseCapabilityTable<WaterBindingEntry> water_bindings_;
    DenseCapabilityTable<TerrainEditEntry> terrain_edits_;
    DenseCapabilityTable<PortableEntry> portables_;
    SpatialGrid2D spatial_grid_;
};

} // namespace zhouzhu::world_compose
