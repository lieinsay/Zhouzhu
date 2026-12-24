#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace skyisle::island {

// 湾内的负岸距有局部极小值，逐站沿负梯度可能绕圈。只在这种构建失败时从原末站
// 展望各个出海方位。各候选仍按原曲率和步长延展；过岸后禁止穿回陆地。
// 取最先能容下完整端盖的候选，同长度先选转角最小的方向。
template<class Coast>
std::vector<double> outlet_headings(double x, double z, double initial, double step, double turn,
                                    double clearance, size_t budget, const Coast &coast) {
    constexpr int divisions = 90;
    constexpr double pi = 3.14159265358979323846;
    std::vector<double> best, candidate;
    for (int n = 0; n < 2*divisions; ++n) {
        const int sector = ((n+1)/2) * ((n%2) ? 1 : -1);
        const double target = initial + pi * sector / divisions;
        double angle = initial, px = x, pz = z;
        const double first = coast(px,pz);
        bool outside = first <= 0.;
        candidate.clear();
        const size_t max_steps = best.empty() ? budget : best.size()-1;
        for (size_t j = 0; j < max_steps; ++j) {
            if (j) angle += std::clamp(target-angle, -turn, turn);
            const double dx = step*std::cos(angle), dz = step*std::sin(angle);
            const double mid = coast(px+.5*dx,pz+.5*dz);
            px += dx;
            pz += dz;
            const double cd = coast(px,pz);
            if ((outside && mid>0.) || ((outside || mid<=0.) && cd>0.) || cd > std::max(first,0.)+step) break;
            candidate.push_back(angle);
            outside = cd <= 0.;
            if (cd <= -clearance) {
                best = candidate;
                break;
            }
        }
    }
    return best;
}

} // namespace skyisle::island
