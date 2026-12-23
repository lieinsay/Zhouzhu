#pragma once

#include "generation/gen_config.h"
#include "services/gen_base/config.h"

namespace zhouzhu::services::climate {

using ClimateConfigBundle = GenConfig;

inline bool parse_climate_config_tsv(const std::string &text, ClimateConfigBundle &out, std::string &error) {
    error.clear();
    return parse_gen_config(text, out, error);
}
bool load_climate_config_tsv_file(const std::string &file_path, ClimateConfigBundle &r_out, std::string &r_error);

} // namespace zhouzhu::services::climate
