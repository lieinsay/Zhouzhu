#include "terrain_tile.h"
#include "macro_tile.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

// 改地同时标记地形叶块和水力瓦片。这里只计算地址，不构造网格或水力表。
TileKey TileLayout::leaf_at(double p_x, double p_z) const {
    const double s = size(max_level);
    const int n = 1 << max_level;
    return { max_level, std::clamp(int(std::floor((p_x - x0) / s)), 0, n - 1), std::clamp(int(std::floor((p_z - z0) / s)), 0, n - 1) };
}

namespace swe {
TileKey TileKey::at(double x,double z) {
    const auto axis = [](double p) {
        constexpr double span = MacroTile::sites * HydraulicTable::fine_m;
        const double t = std::floor(p/span);
        if (!(t > std::numeric_limits<int>::min() && t < std::numeric_limits<int>::max()))
            throw std::out_of_range("SWE: invalid tile address");
        return int(t);
    };
    return {axis(x),axis(z)};
}
} // namespace swe
