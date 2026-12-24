#pragma once

#include "skyisle/island/types.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace skyisle::island::detail {

// 岛体和行星缩略图共用同一裁窗、坐标和控制点。岸距只在交付精度下量化一次。
struct CoastGrid {
    int r0,c0,rows,cols;
    double spacing_m,x0_m,z0_m;
    CoastGrid(const Group& g,int id) {
        int rmin=g.H,rmax=-1,cmin=g.W,cmax=-1;
        for(int r=0;r<g.H;++r)for(int c=0;c<g.W;++c)if(g.island_id(r,c)==id) {
            rmin=std::min(rmin,r);rmax=std::max(rmax,r);
            cmin=std::min(cmin,c);cmax=std::max(cmax,c);
        }
        if(rmax<rmin)throw std::invalid_argument("IslandBody3D: target island has no land cells");
        constexpr int pad=4;
        r0=std::max(0,rmin-pad);c0=std::max(0,cmin-pad);
        rows=std::min(g.H-1,rmax+pad)-r0+1;
        cols=std::min(g.W-1,cmax+pad)-c0+1;
        spacing_m=g.res_km*1000.;
        x0_m=g.x0*1000.+(double(c0)+.5)*spacing_m;
        z0_m=-g.y0*1000.+(double(r0)+.5)*spacing_m;
    }
    static float control(const Group& g,size_t k,bool own) {
        if(g.coast_dist.size()!=g.height.size())return own?80.f:-80.f;
        const double d=g.coast_dist.v[k];
        return float(own?std::max(5.,d):-std::max(15.,std::abs(d)));
    }
};
} // namespace skyisle::island::detail
