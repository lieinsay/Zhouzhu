#include "island_hydro.h"

#include "support/inflate.h"
#include <stdexcept>

namespace gen_export {
namespace isl = skyisle::island;

isl::HydroSource read_hydro_source(const isl::HydroIdentity &expected, std::string_view zib, std::string_view weather) {
    return isl::HydroSource(expected, zib, weather, [](const uint8_t *data, size_t size, size_t raw_size) {
        std::vector<uint8_t> raw;
        std::string error;
        if (!zlib_inflate(data, size, raw, raw_size, error)) throw std::invalid_argument("weather.bin " + error);
        return raw;
    });
}

isl::HydroInput read_island_hydro(const isl::HydroIdentity &expected,
        std::string_view zib, std::string_view weather, std::string_view hydro) {
    return isl::HydroInput::decode(hydro, read_hydro_source(expected, zib, weather));
}

} // namespace gen_export
