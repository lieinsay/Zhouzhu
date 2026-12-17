#include "island_bed_sampler.h"

#include "island_body_view.h"
#include "macro_geology.h"
#include <stdexcept>

namespace swe {
namespace isl = skyisle::island;

namespace {
uint64_t bed_version(uint64_t archive, const MacroTerrainEdits *edits) {
    if (!edits || edits->empty()) return archive;
    const uint64_t delta = edits->revision() * 0x9e3779b97f4a7c15ULL + edits->fingerprint();
    return archive ^ (delta ? delta : 1);
}
} // namespace

IslandBedSampler::IslandBedSampler(std::string_view bytes, int node, int island,
                                   std::shared_ptr<const MacroTerrainEdits> edits) : edits_(std::move(edits)) {
    std::string error;
    if (!parse_island_body_zib1(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size(),
                                node, island, body_, error))
        throw std::invalid_argument(error);
    version_ = bed_version(archive_version(bytes), edits_.get());
}

IslandBedSampler::IslandBedSampler(std::shared_ptr<const isl::IslandBody3D> body, uint64_t version,
                                   std::shared_ptr<const MacroTerrainEdits> edits)
        : body_(std::move(body)), edits_(std::move(edits)), version_(bed_version(version, edits_.get())) {
    if (!body_) throw std::invalid_argument("SWE: missing island body");
}

uint64_t IslandBedSampler::archive_version(std::string_view bytes) {
    // 用整份档案标记快照版本，不用文件时间或对象地址。格式与 CRC 校验由原读包器负责。
    uint64_t version = 14695981039346656037ULL;
    for (unsigned char c : bytes) version = (version ^ c) * 1099511628211ULL;
    return version;
}

DynamicBedSample IslandBedSampler::sample(double x, double z) const {
    const auto col = MacroGeology::resolve(*body_, edits_.get(), x, z);
    DynamicBedSample result;
    result.valid_land = col.valid_land;
    result.through_void = col.through_void;
    result.bed_y = col.top_y;
    result.surface_mat = col.surface_mat;
    result.manning_n = col.manning_n;
    result.infiltration_m_s = col.ksat_m_day / 86400.0; // 材料属性，不重复扣产流
    return result;
}

} // namespace swe
