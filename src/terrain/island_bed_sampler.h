#pragma once

#include "dynamic_bed_sampler.h"
#include <memory>
#include <string_view>

namespace skyisle::island { class IslandBody3D; }
class MacroTerrainEdits;
struct IslandBodySnapshot;

namespace swe {

// 只读岛体。解析后持有底档及其按需解码页，允许同时采样不同位置。
class IslandBedSampler final : public DynamicBedSampler {
public:
    IslandBedSampler(std::string_view bytes, int node, int island,
                     std::shared_ptr<const MacroTerrainEdits> edits = {});
    IslandBedSampler(std::shared_ptr<const skyisle::island::IslandBody3D> body, uint64_t version,
                     std::shared_ptr<const MacroTerrainEdits> edits = {});
    static uint64_t archive_version(std::string_view bytes);
    uint64_t terrain_version() const override { return version_; }
    DynamicBedSample sample(double x, double z) const override;
    DynamicBedSample sample_cell(double x,double z,double cell_m) const override;
    const skyisle::island::IslandBody3D &body() const { return *body_; }
    const MacroTerrainEdits *edits() const { return edits_.get(); }
    // 样条与切槽叠加后无法从角点证明整片均匀，保留基类的 false。

private:
    friend struct MacroTerrain;
    std::shared_ptr<const IslandBodySnapshot> opening_;
    void cut_section(double x,double z,DynamicBedSample &b) const;
    std::shared_ptr<const skyisle::island::IslandBody3D> body_;
    std::shared_ptr<const MacroTerrainEdits> edits_;
    uint64_t version_;
};

} // namespace swe
