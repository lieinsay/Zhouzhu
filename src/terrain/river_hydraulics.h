#pragma once
#include "skyisle/island/hydro_input.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <numeric>

namespace swe {

// 第一个接收站只收本汇水格的快慢库；湖、支流和暗河只搬运同一份 LINK。
// 仅用于初始水力估计和对照读数，不向任何接受步添加源项。
inline std::vector<std::vector<double>> opening_discharges(
        const skyisle::island::IslandBody3D &body,const skyisle::island::HydroInput &input) {
    const auto &m=input.initial();
    std::vector<std::vector<double>> q;
    for (const auto &r:body.reaches) q.emplace_back(r.stations.size());
    const double yield=input.area().effective_m2>0. ? m.runoff_m3s/input.area().effective_m2 : 0.;
    for (const auto &c:input.cells()) if (c.owner<input.reaches() && !c.lake_surface)
        q.at(c.owner).at(c.station)+=yield*c.area_m2*c.runoff_ratio;
    for (size_t i=0;i<input.transfers().size();++i) {
        const auto &edge=input.transfers()[i];
        const double value=m.transfer_m3s.at(i);
        if (edge.to<input.reaches()) q.at(edge.to).at(edge.to_station)+=value;
        if (edge.cavity>=0) q.at(edge.from).at(edge.from_station)-=value;
    }
    for (auto &reach:q) {
        std::partial_sum(reach.begin(),reach.end(),reach.begin());
        for (double &v:reach) {
            if (v< -1.e-10 || !std::isfinite(v)) throw std::domain_error("invalid initial river discharge");
            v=std::max(0.,v);
        }
    }
    return q;
}
} // namespace swe
