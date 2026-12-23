#pragma once

#include "skyisle/config.hpp"
#include "skyisle/grid.hpp"

// 旧服务与存量调用方使用同一套配置和栅格类型。
namespace zhouzhu::gen_base {
using skyisle::Config;
using skyisle::Grid;
using skyisle::GridD;
using skyisle::GridI;
using skyisle::Mask;
using skyisle::slope_deg;
}
