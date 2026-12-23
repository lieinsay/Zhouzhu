#include "services/planet_climate/config_tsv.h"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace zhouzhu::services::climate {

bool load_climate_config_tsv_file(const std::string &file_path, ClimateConfigBundle &r_out, std::string &r_error) {
    r_error.clear();
    std::ifstream ifs(std::filesystem::u8path(file_path), std::ios::binary);
    if (!ifs) {
        r_error = "无法打开 config.tsv 文件: " + file_path;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return parse_climate_config_tsv(oss.str(), r_out, r_error);
}

} // namespace zhouzhu::services::climate
