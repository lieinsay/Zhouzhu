#pragma once

#include <algorithm>
#include <cmath>
#include <vector>
#include "island_body_geometry.hpp"

namespace skyisle::island {

// 岸距控制值经过三次样条平滑后，零线仍是岸线，绝对值在狭窄孔洞内却可能偏小。
// 每个偏导都是相邻控制点差分的凸组合。用这个上界对整个圆盘做保守包围，
// 只有圆盘中所有子块都严格位于负侧才能通过。达到细分上限仍不确定时拒绝。
class OutletDisk {
    const std::vector<float>& field;
    int rows,cols;
    double x0,z0,step,slope=0;
    bool covers(double x,double z,double dx,double dz,double h,double radius,double margin,int depth) const {
        const double u=std::max(0.,std::abs(dx)-h),v=std::max(0.,std::abs(dz)-h);
        if(u*u+v*v>radius*radius)return true;
        const double d=body_geometry::eval_bspline(field,rows,cols,(x+dx-x0)/step,(z+dz-z0)/step,step);
        if(d+slope*h*std::sqrt(2.) < -margin)return true;
        if(!depth || (dx*dx+dz*dz<=radius*radius && d>=-margin))return false;
        h*=.5;
        for(double i:{-h,h})for(double j:{-h,h})
            if(!covers(x,z,dx+i,dz+j,h,radius,margin,depth-1))return false;
        return true;
    }
public:
    template<class Body> explicit OutletDisk(const Body& b)
        :field(b.ctrl_coast_m),rows(b.rows),cols(b.cols),x0(b.x0_m),z0(b.z0_m),step(b.spacing_m) {
        double sx=0.,sz=0.;
        for(size_t i=0;i<field.size();++i) {
            if(i%cols)sx=std::max(sx,std::abs(double(field[i])-field[i-1]));
            if(i>=size_t(cols))sz=std::max(sz,std::abs(double(field[i])-field[i-cols]));
        }
        slope=std::hypot(sx,sz)/step;
    }
    bool clear(double x,double z,double radius,double margin=0.) const {
        return radius>0 && covers(x,z,0.,0.,radius,radius,margin,10);
    }
};

// 湾内的负岸距有局部极小值，逐站沿负梯度可能绕圈。只在这种构建失败时从原末站
// 展望各个出海方位。各候选仍按原曲率和步长延展；过岸后禁止穿回陆地。
// 取最先能容下完整端盖的候选，同长度先选转角最小的方向。
template<class Coast>
std::vector<double> outlet_headings(double x, double z, double initial, double step, double turn,
                                    double clearance, size_t budget, const Coast &coast,const OutletDisk *disk=nullptr) {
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
            if (cd <= -clearance || (disk && cd<0. && disk->clear(px,pz,clearance+.01,.03))) {
                best = candidate;
                break;
            }
        }
    }
    return best;
}

} // namespace skyisle::island
