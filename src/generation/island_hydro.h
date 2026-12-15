#pragma once

#include "skyisle/island/hydro_input.hpp"
#include <memory>

namespace gen_export {

// 调用者从 FileAccess 或内存传入原始文件字节。身份及开局时刻取自外部世界配置。
// 校验失败抛出异常，所有权只在三个文件核验完成后交给调用者。
skyisle::island::HydroSource read_hydro_source(const skyisle::island::HydroIdentity &expected,
        std::string_view zib, std::string_view weather);
skyisle::island::HydroInput read_island_hydro(const skyisle::island::HydroIdentity &expected,
        std::string_view zib, std::string_view weather, std::string_view hydro,
        std::shared_ptr<const skyisle::island::IslandBody3D> *validated_body = nullptr);

} // namespace gen_export
