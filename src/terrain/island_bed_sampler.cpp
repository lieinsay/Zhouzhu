#include "island_bed_sampler.h"

#include "island_body_view.h"
#include <stdexcept>

namespace swe {
namespace isl = skyisle::island;

IslandBedSampler::IslandBedSampler(std::string_view bytes, int node, int island) {
    std::string error;
    if (!parse_island_body_zib1(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size(),
                                node, island, body_, error))
        throw std::invalid_argument(error);
    version_ = archive_version(bytes);
}

IslandBedSampler::IslandBedSampler(std::shared_ptr<const isl::IslandBody3D> body, uint64_t version)
        : body_(std::move(body)), version_(version) {
    if (!body_) throw std::invalid_argument("SWE: missing island body");
}

uint64_t IslandBedSampler::archive_version(std::string_view bytes) {
    // 用整份档案标记快照版本，不用文件时间或对象地址。格式与 CRC 校验由原读包器负责。
    uint64_t version = 14695981039346656037ULL;
    for (unsigned char c : bytes) version = (version ^ c) * 1099511628211ULL;
    return version;
}

DynamicBedSample IslandBedSampler::sample(double x, double z) const {
    const auto sf = body_->sample_surface(x,z);
    DynamicBedSample result;
    result.valid_land = sf.land;
    result.bed_y = sf.ground_y;
    result.surface_mat = sf.surface_mat;
    if (!sf.land) return result;
    result.infiltration_m_s = isl::subsurface_mat_ksat_m_day(sf.surface_mat) / 86400.0;

    // 无实测糙率与植被阻力图，采用床面先验。参考 TxDOT Hydraulic Design Manual
    // 表 4-7 的裸地、砾石山溪及大块石范围。河槽用岛体 channel_roughness 的下限，
    // 冲积层取现有 hydro.reach_manning_n。Ksat 只是外露材料参数，不重复扣产流。
    if (sf.surface_mat == isl::SUB_TALUS) result.manning_n = 0.055;
    else if (sf.zone == 1) result.manning_n = 0.040;
    else if (sf.surface_mat == isl::SUB_ALLUVIUM) result.manning_n = 0.035;
    else if (sf.surface_mat == isl::SUB_REGOLITH) result.manning_n = 0.030;
    else result.manning_n = 0.040; // 裸露的不规则岩床
    // 实床已含连续河槽切深。没有独立未解析的槽宽/方向证据，不叠加矩形槽。
    return result;
}

} // namespace swe
