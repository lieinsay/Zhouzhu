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

// Godot 扩展和数据层的 MSVC 异常基类不同。解码异常在数据层转成诊断，
// 两份输出只在整套身份、拓扑和初态校验通过后一起交接。
bool try_read_island_hydro(const skyisle::island::HydroIdentity &expected,
        std::string_view zib, std::string_view weather, std::string_view hydro,
        std::shared_ptr<const skyisle::island::IslandBody3D> &body,
        std::shared_ptr<const skyisle::island::HydroInput> &input, std::string &error);

} // namespace gen_export
