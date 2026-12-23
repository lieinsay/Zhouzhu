#include "island_hydro.h"

#include "watershed_archive.h"
#include "support/inflate.h"
#include <stdexcept>

namespace gen_export {
namespace isl = skyisle::island;

static std::vector<uint8_t> inflate_weather(const uint8_t *data, size_t size, size_t raw_size) {
    std::vector<uint8_t> raw;
    std::string error;
    if (!zlib_inflate(data, size, raw, raw_size, error)) throw std::invalid_argument("weather.bin " + error);
    return raw;
}

isl::LocalWaterForcing read_watershed_weather(const uint8_t *data, size_t size, int64_t group, const GenConfig &config) {
    if (!data) throw std::invalid_argument("weather.bin 为空");
    return isl::decode_water_forcing({reinterpret_cast<const char *>(data), size}, group, config.island_sha1, inflate_weather);
}

isl::HydroSource read_hydro_source(const isl::HydroIdentity &expected, std::string_view zib, std::string_view weather) {
    return isl::HydroSource(expected, zib, weather, inflate_weather);
}

isl::HydroInput read_island_hydro(const isl::HydroIdentity &expected,
        std::string_view zib, std::string_view weather, std::string_view hydro,
        std::shared_ptr<const isl::IslandBody3D> *validated_body) {
    auto source = read_hydro_source(expected, zib, weather);
    auto input = isl::HydroInput::decode(hydro, source);
    // A0 已验证整岛控制场、湖盆和归属。把这份已解码的岛体交给宿主复用。
    if (validated_body) *validated_body = std::make_shared<const isl::IslandBody3D>(std::move(source.body));
    return input;
}

} // namespace gen_export
