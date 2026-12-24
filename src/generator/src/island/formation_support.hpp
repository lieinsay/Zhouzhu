// 岛块离床时的准静态承载估算。长度用米，压力用等重岩柱米数，浮石储量按净升力计。
#pragma once
#include "skyisle/island/terrain.hpp"
#include "skyisle/island/strat.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace skyisle::island::detail {

// 对每格的竖向反力作线性分配，同时配平合力和两个水平力矩。
// 载荷分布过偏时，让一部分重量由当地骨架直接承受，避免浮石出现负升力。
struct Bearing {
    double w=0,x=0,y=0,xx=0,xy=0,yy=0,load=0,mx=0,my=0;
    double a=0,b=0,c=0;
    void add(double i,double j,double strength,double weight) {
        w+=strength;x+=strength*i;y+=strength*j;
        xx+=strength*i*i;xy+=strength*i*j;yy+=strength*j*j;
        load+=weight;mx+=weight*i;my+=weight*j;
    }
    bool solve() {
        const double u=xx-x*x/w,v=yy-y*y/w,h=xy-x*y/w;
        const double det=u*v-h*h;
        if(det<=1e-12*w*w)return false;
        const double px=mx-x*load/w,py=my-y*load/w;
        b=(px*v-py*h)/det;c=(py*u-px*h)/det;
        a=(load-b*x-c*y)/w;
        return true;
    }
    double demand(double i,double j) const {return a+b*i+c*j;}
};

inline double support_raft(const Shape& s,Sculpt& rock,double& keel,double age,double cell,const Config& cfg) {
    const double lift=cfg.get("formation.net_lift",0.);
    const double initial=rock.rim-keel;
    if(lift<=0 || !rock.strat.on || initial<=0)return 0.;
    const auto lith=lith_table(cfg);
    const int n=s.mask.H;
    const auto land=[&](int i,int j){return i>=0&&i<n&&j>=0&&j<n&&s.mask(i,j);};
    const auto grade=[&](size_t k){
        return lith.talus_tan[lith_at(rock.h.v[k],rock.top.v[k],rock.skel.v[k],rock.strat)];
    };
    // 四向截线估岸长。2A/P 在圆盘上就是半径，狭长或破碎岩片的有效支承尺度更小。
    double count=0,edges=0,diagonals=0,resistance=0;
    for(int i=0;i<n;++i)for(int j=0;j<n;++j)if(land(i,j)) {
        ++count;resistance+=grade(size_t(i)*n+j);
        edges+=!land(i-1,j)+!land(i+1,j)+!land(i,j-1)+!land(i,j+1);
        diagonals+=!land(i-1,j-1)+!land(i+1,j-1)+!land(i-1,j+1)+!land(i+1,j+1);
    }
    if(count==0)throw std::runtime_error("浮石支承缺少岩块");
    const double radius=2.*count*cell/((PI/8.)*(edges+diagonals/std::sqrt(2.)));
    const double erosion=1.-age*cfg.get("formation.weathering");
    const double limit=radius*resistance/count*erosion;
    const double depth=std::min(initial,std::max(cfg.get("terrain.cliff_min_m"),limit));
    const double ratio=depth/initial;
    const double cover=cfg.get("strat.skel_below_rim_m");
    // 起拔只带走仍能连在骨架上的岩层。保留短轴、岩性、离岸深浅造成的局部差异。
    if(depth<initial) {
        keel=rock.rim-depth;
        for(size_t k=0;k<s.mask.size();++k)if(s.mask.v[k]) {
            const double keep=std::min(1.,ratio*(1.+(1.-ratio)*(s.inside.v[k]-.5)));
            double& z=rock.skel.v[k];
            z=std::max(z,std::min(rock.rim-cover,rock.rim-(rock.rim-z)*keep));
        }
    }
    // 骨架在岛心更厚。逐格汇入岩盖净载荷和支承权重，不消耗地貌随机流。
    const auto each=[&](auto visit) {
        for(int i=0;i<n;++i)for(int j=0;j<n;++j) {
            const size_t k=size_t(i)*n+j;
            if(!s.mask.v[k])continue;
            const double weight=std::max(0.,rock.h.v[k]-rock.skel.v[k]);
            visit(j-.5*(n-1),i-.5*(n-1),.5+s.inside.v[k],weight);
        }
    };
    Bearing f;
    each([&](double x,double y,double w,double p){f.add(x,y,w,p);});
    double local=f.solve()?0.:1.;
    each([&](double x,double y,double w,double p) {
        const double q=f.demand(x,y)*w;
        if(q<0)local=std::max(local,-q/(p-q));
    });
    double peak=0.;
    each([&](double x,double y,double w,double p) {
        peak=std::max(peak,(1.-local)*f.demand(x,y)+local*p/w);
    });
    // 以原浮高为无过载时的平衡位置。假设下沉一个特征高度使净承载力增至 e 倍。
    const double utilization=peak/(lift*radius);
    if(!std::isfinite(utilization))throw std::runtime_error("浮石承载计算异常");
    return cfg.get("formation.lift_scale_m")*std::log(std::max(1.,utilization));
}
} // namespace skyisle::island::detail
