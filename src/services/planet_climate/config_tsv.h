#pragma once

#include <string>

#include "services/gen_base/config.h"

namespace zhouzhu::services::climate {

// 展平配置包 config.tsv 的纯 C++17 解析结果（脱离旧 generation/gen_config.h）
struct ClimateConfigBundle {
    gen_base::Config planet;
    gen_base::Config island;
    gen_base::Config engine;
    std::string text;
};

bool parse_climate_config_tsv(const std::string &raw_text, ClimateConfigBundle &r_out, std::string &r_error);
bool load_climate_config_tsv_file(const std::string &file_path, ClimateConfigBundle &r_out, std::string &r_error);

} // namespace zhouzhu::services::climate
