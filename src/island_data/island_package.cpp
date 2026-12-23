#include "island_package.h"

#include "generation/gen_config.h"
#include "generation/island_hydro.h"
#include <stdexcept>
#include <utility>

namespace zhouzhu::island_data {
namespace isl = skyisle::island;

uint64_t archive_version(std::string_view bytes) {
    uint64_t version = 14695981039346656037ULL;
    for (unsigned char c : bytes) version = (version ^ c) * 1099511628211ULL;
    return version;
}

IslandPackage read_island_package(const PackageIdentity &expected, std::string_view config,
        std::string_view zib, std::string_view weather, std::string_view hydro) {
    GenConfig parsed;
    std::string error;
    if (!parse_gen_config(std::string(config), parsed, error)) throw std::invalid_argument(error);
    if (parsed.sha1 != expected.config_sha1 || parsed.island_sha1 != expected.hydro.island_sha1)
        throw std::invalid_argument("config.tsv 与预期行星或岛群配置不匹配");
    auto source = gen_export::read_hydro_source(expected.hydro, zib, weather);
    auto input = isl::HydroInput::decode(hydro, source);
    return {std::make_shared<const isl::IslandBody3D>(std::move(source.body)),
            std::make_shared<const isl::HydroInput>(std::move(input)), std::move(source.weather),
            archive_version(zib), archive_version(hydro)};
}

} // namespace zhouzhu::island_data
