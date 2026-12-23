// 供地表风化演替窗口（surface_window）使用的洼地与岩溶路由辅助函数（不含完整水动力与河网模块）。
#include "services/terrain_geology/basin_routing.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "services/gen_base/flow.h"

namespace zhouzhu::services::terrain {

namespace {

using zhouzhu::gen_base::priority_fill;

LakeSet find_lakes(const GridD &height, const Mask &land, double tolerance, std::vector<int32_t> &lab) {
    const size_t N = height.size();
    const int W = height.W;
    const GridD hf = priority_fill(height, land, 0.0);

    lab.assign(N, -1);
    LakeSet out;
    std::vector<size_t> stack;
    for (size_t k = 0; k < N; ++k) {
        if (!land.v[k] || lab[k] >= 0 || !(hf.v[k] - height.v[k] > tolerance)) continue;
        LakeRec L;
        L.id = static_cast<int>(out.lakes.size());
        L.spill_z = hf.v[k];
        lab[k] = L.id;
        stack.assign(1, k);
        while (!stack.empty()) {
            const size_t q = stack.back();
            stack.pop_back();
            L.cells.push_back(static_cast<int32_t>(q));
            const int i = static_cast<int>(q / W), j = static_cast<int>(q % W);
            for (const auto &d : N8) {
                const int a = i + d[0], b = j + d[1];
                if (!land.in(a, b)) continue;
                const size_t p = static_cast<size_t>(a) * W + b;
                if (!land.v[p] || lab[p] >= 0 || !(hf.v[p] - height.v[p] > tolerance) || hf.v[p] != L.spill_z) continue;
                lab[p] = L.id;
                stack.push_back(p);
            }
        }
        std::sort(L.cells.begin(), L.cells.end());
        out.lakes.push_back(std::move(L));
    }
    return out;
}

void balance_lake(LakeRec &L, const GridD &height, const GridD &runoff,
                  const GridD &rain, const GridD &pet, double cell_m2, std::vector<size_t> &cells) {
    cells.assign(L.cells.begin(), L.cells.end());
    std::stable_sort(cells.begin(), cells.end(), [&](size_t a, size_t b) { return height.v[a] < height.v[b]; });
    const size_t n = cells.size();
    std::vector<double> z(n + 1);
    for (size_t j = 0; j < n; ++j) z[j] = height.v[cells[j]];
    z[n] = L.spill_z;
    L.bottom_z = z[0];
    double r_d = 0.0;
    for (size_t q : cells) r_d += std::max(0.0, runoff.v[q]) / 1000.0 * cell_m2;
    L.area_full_m2 = static_cast<double>(n) * cell_m2;
    for (size_t j = 0; j < n; ++j) L.volume_full_m3 += (z[n] - z[j + 1]) * cell_m2 + 0.5 * (z[j + 1] - z[j]) * cell_m2;
    const double base = L.q_catch + L.q_up + r_d;
    double cum = base, wet_r = 0.0, wet_p = 0.0, wet_e = 0.0;
    size_t j_end = n;
    double phi_end = 0.0;
    if (!(base > 0.0)) {
        L.status = LAKE_DRY;
        L.level_z = L.bottom_z;
        j_end = 0;
    } else {
        L.status = LAKE_FULL;
        for (size_t j = 0; j < n; ++j) {
            const size_t q = cells[j];
            const double P = std::max(0.0, rain.v[q]) / 1000.0 * cell_m2;
            const double E = std::max(0.0, pet.v[q]) / 1000.0 * cell_m2;
            const double R = std::max(0.0, runoff.v[q]) / 1000.0 * cell_m2;
            const double d = P - E - R;
            if (cum + d <= 0.0) {
                const double phi = std::clamp(cum / -d, 0.0, 1.0);
                L.status = LAKE_CLOSED;
                L.level_z = z[j] + phi * (z[j + 1] - z[j]);
                wet_r += phi * R;
                wet_p += phi * P;
                wet_e += phi * E;
                cum += phi * d;
                j_end = j;
                phi_end = phi;
                break;
            }
            cum += d;
            wet_r += R;
            wet_p += P;
            wet_e += E;
        }
        if (L.status == LAKE_FULL) {
            L.level_z = L.spill_z;
            L.q_out = cum;
        }
    }
    double area = 0.0, vol = 0.0;
    for (size_t j = 0; j < j_end; ++j) {
        vol += (L.level_z - z[j + 1]) * cell_m2 + 0.5 * (z[j + 1] - z[j]) * cell_m2;
        area += cell_m2;
    }
    if (j_end < n && phi_end > 0.0) {
        vol += 0.5 * phi_end * phi_end * (z[j_end + 1] - z[j_end]) * cell_m2;
        area += phi_end * cell_m2;
    }
    L.area_m2 = area;
    L.volume_m3 = vol;
    L.q_shore = r_d - wet_r;
    L.p_lake = wet_p;
    L.e_lake = wet_e;
}

} // namespace

std::vector<int64_t> karst_routes(const std::vector<int64_t> &recv,
                                  const std::vector<int32_t> &downstream,
                                  const std::vector<uint8_t> &sinks) {
    std::vector<int64_t> underground(recv.size(), -1);
    for (int32_t k : downstream) {
        if (!sinks[k]) continue;
        const int64_t r = recv[k];
        underground[k] = r < 0 ? -2 : (sinks[r] ? underground[r] : r);
    }
    return underground;
}

AnnualWater route_annual_water(const GridD &height, const Mask &land, const GridD &runoff,
                               const GridD &rain, const GridD &pet, double cell_m2, double tolerance_m,
                               const std::vector<int64_t> &recv, const std::vector<int64_t> &underground,
                               const std::vector<int32_t> &downstream) {
    AnnualWater water;
    const size_t n = height.size();
    auto &lab = water.basin_at;
    LakeSet candidates = find_lakes(height, land, tolerance_m, lab);
    auto &lakes = water.basins.lakes;
    for (LakeRec &basin : candidates.lakes) {
        const bool drains = std::any_of(basin.cells.begin(), basin.cells.end(),
                                        [&](int32_t k) { return underground[k] != -1; });
        const int id = drains ? -1 : static_cast<int>(lakes.size());
        for (int32_t k : basin.cells) lab[k] = id;
        if (!drains) {
            basin.id = id;
            lakes.push_back(std::move(basin));
        }
    }
    water.outlet.assign(lakes.size(), -1);
    std::vector<int32_t> next_basin(n, -1);
    for (int32_t k : downstream) {
        const int64_t r = underground[k] == -1 ? recv[k] : underground[k];
        const int id = lab[k];
        next_basin[k] = id >= 0 ? id : (r >= 0 ? next_basin[r] : -1);
        if (id >= 0 && water.outlet[id] < 0) {
            water.outlet[id] = k;
            lakes[id].down = r >= 0 ? next_basin[r] : -1;
        }
    }
    water.flow.assign(n, 0.0);
    water.sunk.assign(n, 0.0);
    std::vector<double> from_lakes(n, 0.0), catch_cells(n, 0.0);
    std::vector<size_t> cells;
    double input = 0.0, output = 0.0;
    for (auto it = downstream.rbegin(); it != downstream.rend(); ++it) {
        const int32_t k = *it;
        const double local = std::max(0.0, runoff.v[k]) * (cell_m2 / 1000.0);
        input += local;
        double q = water.flow[k] + local;
        double upstream = from_lakes[k], area = catch_cells[k] + 1;
        water.flow[k] = q;
        const int id = lab[k];
        if (id >= 0) {
            LakeRec &basin = lakes[id];
            basin.q_catch += water.flow[k] - local - upstream;
            basin.q_up += upstream;
            basin.catchment_km2 += area * (cell_m2 / 1e6);
            if (water.outlet[id] != k) continue;
            balance_lake(basin, height, runoff, rain, pet, cell_m2, cells);
            input += basin.p_lake;
            const double basin_runoff = basin.q_catch + basin.q_up + basin.q_shore;
            double full_land_runoff = basin.q_catch + basin.q_up;
            for (int32_t p : basin.cells) full_land_runoff += std::max(0.0, runoff.v[p]) * (cell_m2 / 1000.0);
            output += basin.e_lake + (full_land_runoff - basin_runoff);
            water.runoff_adjustment_m3_yr += basin.p_lake - basin.e_lake - (full_land_runoff - basin_runoff);
            water.flow[k] = q = upstream = basin.q_out;
            area = 0;
        }
        const int64_t r = underground[k] == -1 ? recv[k] : underground[k];
        if (underground[k] != -1) {
            water.sunk[k] = q;
            water.flow[k] = 0.0;
        }
        if (r >= 0) {
            water.flow[r] += q;
            from_lakes[r] += upstream;
            catch_cells[r] += area;
        } else {
            output += q;
        }
    }
    water.residual_m3_yr = input - output;
    if (!std::isfinite(water.residual_m3_yr) || std::fabs(water.residual_m3_yr) > 1e-8 * std::max(1.0, input)) {
        throw std::runtime_error("surface: routed annual water budget does not close");
    }
    return water;
}

} // namespace zhouzhu::services::terrain
