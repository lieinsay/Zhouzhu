#include "wet_shore.h"
#include "dynamic_water_runtime.h"
#include "island_body_view.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace swe {
namespace {
double smooth(double t) { return t*t*(3.-2.*t); }
uint8_t encode(double x) { return uint8_t(255.*x+.5); }
} // namespace

uint8_t WetShore::mask(const DynamicBedSample &site) {
    const auto &b=site.blocked;
    return uint8_t(int(b.west)+2*int(b.east)+4*int(b.north)+8*int(b.south));
}

void WetShore::spread(const DynamicWaterSnapshot &s,const std::vector<uint8_t> &barriers,
                      std::vector<float> &target) {
    const int width=s.grid.columns,n=width*s.grid.rows;
    target.resize(n);
    // 满湿表层的参考厚度取 1 cm，毫米薄膜同样参与。先传播归一化余量，
    // 最后统一作平滑映射。只走共享边，不能斜穿两处障碍物的角点。
    const auto permeable=[&](int i) {
        return s.land[i] && barriers[i]!=15;
    };
    const auto direct=[&](int i) {return float(std::min(1.,s.depth_m[i]/film_m));};
    std::vector<int> queue;
    queue.reserve(n);
    for (int i=0;i<n;++i) {
        const float p=s.land[i] ? direct(i) : 0.f;
        target[i]=p;
        if (p>cell_m/reach_m && permeable(i)) queue.push_back(i);
    }
    // 每条边至少消耗 2/6 的水平预算（岸线外有效毛细润湿约 3～4 m），同时支付上坡代价，下降不返还。
    // 只有本格真实水柱的首跳可从 H 出发。传来的余量一律从床面算，
    // 故任一路径的最高床面都不得超过原水头 + 45 cm，湿痕不能二次供湿。
    for (size_t k=0;k<queue.size();++k) {
        const int i=queue[k];
        const double bed=s.bed_y[i], h=s.depth_m[i], local=direct(i);
        const double p=target[i];
        constexpr double cost=cell_m/reach_m;
        const auto offer=[&](int j) {
            if (target[j]>=p-cost || !permeable(j)) return;
            const double rise=s.bed_y[j]-bed;
            const auto incoming=float(std::max(p-std::max(cost,rise/lift_m),
                                                local-std::max(cost,(rise-h)/lift_m)));
            if (incoming<=target[j]+1.e-6f) return;
            target[j]=incoming;
            if (incoming>cost+1.e-6) queue.push_back(j);
        };
        const auto b=barriers[i];
        if (i%width>0 && !(b&1) && !(barriers[i-1]&2)) offer(i-1);
        if (i%width+1<width && !(b&2) && !(barriers[i+1]&1)) offer(i+1);
        if (i>=width && !(b&4) && !(barriers[i-width]&8)) offer(i-width);
        if (i<n-width && !(b&8) && !(barriers[i+width]&4)) offer(i+width);
    }
}

void WetShore::update(const DynamicWaterSnapshot &s,const WetShore *old,double dt,
                      const std::vector<DynamicBedSample> &sites) {
    const auto start=std::chrono::steady_clock::now();
    constexpr int n=side*side;
    if (old==this || !(dt>=0 && std::isfinite(dt)) || s.grid.columns!=side || s.grid.rows!=side ||
        s.grid.cell_m!=cell_m || s.depth_m.size()!=n || s.bed_y.size()!=n || s.land.size()!=n || sites.size()!=n ||
        (!s.natural_bed_y.empty() && s.natural_bed_y.size()!=n))
        throw std::invalid_argument("invalid wet shore frame");
    west=s.grid.west_m;
    north=s.grid.north_m;
    wet_cells=receding_cells=0;
    moisture.resize(n);
    rg.resize(2*n);

    barrier.resize(n);
    for (int i=0;i<n;++i)
        barrier[i]=!s.natural_bed_y.empty() && s.bed_y[i]>s.natural_bed_y[i] ? 15 : mask(sites[i]);
    spread(s,barrier,target);

    // 以下标平移保留重叠格。风干使用接受的物理秒数，不受后台弛豫、墙钟或帧率影响。
    const bool overlap=old && old->moisture.size()==n &&
        std::abs(west-old->west)<side*cell_m && std::abs(north-old->north)<side*cell_m;
    const int dx=overlap ? int((west-old->west)/cell_m) : side;
    const int dz=overlap ? int((north-old->north)/cell_m) : side;
    const double decay=std::exp(-dt/drying_s);
    for (int i=0;i<n;++i) {
        const int x=i%side+dx,z=i/side+dz;
        const double now=target[i]=float(smooth(target[i]));
        double m=now;
        if (s.land[i] && x>=0 && x<side && z>=0 && z<side) {
            const double prev=old->moisture[z*side+x];
            if (prev>now) m=dt==0 ? prev : now+(prev-now)*decay;
        }
        moisture[i]=m;
        wet_cells+=now>0;
        receding_cells+=m>now;
        rg[2*i]=encode(m);
        rg[2*i+1]=s.land[i] ? encode(smooth(std::min(1.,s.depth_m[i]/ISLAND_BODY_WET_DEPTH_M))) : 0;
    }
    compute_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
}

double WetShore::sample(double x,double z,int channel) const {
    if (rg.empty() || !std::isfinite(x+z) || channel<0 || channel>1) return 0;
    const double u=std::clamp((x-west)/cell_m-.5,0.,double(side-1));
    const double v=std::clamp((z-north)/cell_m-.5,0.,double(side-1));
    const int a=int(u),b=int(v);
    const auto row=[&](int y) {
        const auto pixel=[&](int i) {return rg[2*(y*side+i)+channel];};
        return pixel(a)+(pixel(std::min(side-1,a+1))-pixel(a))*(u-a);
    };
    return (row(b)+(row(std::min(side-1,b+1))-row(b))*(v-b))/255.;
}

} // namespace swe
