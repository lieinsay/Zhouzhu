#pragma once
#include "dynamic_water_runtime.h"
#include "water_render_frame.h"

// 可重放的 SI 制边界条件。只造输入，不造水面、在途曲线或着色参数。
namespace swe::review {
struct Scene final : DynamicBedSampler {
    int course;
    uint64_t terrain_version() const override {return 1;}
    // 水柱、亚格交点、审图地表共用同一个米制剖面，避免用相邻四个格心
    // 的平均高程把斜坡或陡崖盖到水舌上。
    double terrain(double x,double z) const {
        if (course==1) {
            const double axis=8.*std::sin(z*.113);
            const double u=std::clamp((z+22.)/23.,0.,1.);
            const double depth=.06+1.44*u*u*(3.-2.*u);
            return -.018*z-depth+std::max(0.,std::abs(x-axis)-(1.7+3.*u))*1.8;
        }
        const double w=course==3?.5*width:12.;
        const double depth=course==3?flow/(width*speed):1.;
        return -depth+std::max(0.,std::abs(x-(width==2.?1.:0.))-w)*1.4;
    }
    DynamicBedSample sample(double x,double z) const override {
        DynamicBedSample b;
        b.valid_land=course==1 || z<=0.;
        b.bed_y=terrain(x,z);
        return b;
    }
    const DynamicBedSampler *support() const {return course==1 || course==3 ? this:nullptr;}

    DynamicWaterSnapshot field;
    FlightWater flight;
    double drop=0.,flow=0.,width=0.,speed=0.;
    int banks=0;

    void hole(int x,int z,int size,bool spin=false) {
        auto &s=field;
        std::vector<DrainShaft::Cell> cells;
        for (int j=z-size/2;j<z+size/2;j+=2) for (int i=x-size/2;i<x+size/2;i+=2) {
            const int k=s.index_at(i+1.,j+1.);
            cells.emplace_back(k%256,k/256);s.land[k]=0;s.depth_m[k]=0.;
        }
        auto groups=DrainShaft::cluster(cells,2.,-256.,-256.,[&](int i,int j) {
            return bool(s.land[j*256+i]);
        },DrainShaft::Outlets::All);
        auto d=groups.at(0).state;
        for (auto p:d.polygon) {
            const auto k=s.index_at(p.x,p.z);
            if (s.depth_m[k]<.02) continue;
            p.bed_y=s.bed_y[k];p.depth_m=s.depth_m[k];
            p.vx=1.4*p.nx;p.vz=1.4*p.nz;
            p.flow=2.*p.depth_m*1.4;
            d.wet_rim.push_back(p);
        }
        if (spin) d.circulation=6.283185307179586*.125*d.equiv_diameter_m*std::sqrt(9.81*16.);
        double q=0.;
        for (const auto &p:d.wet_rim) q+=p.flow;
        d.limit(q,9.81);
        banks+=int(d.wet_rim.size());
        s.drain_shafts.push_back(d);
        FlightScene scene;scene.cloud_y=-std::max(drop,56.);
        flight.prime({d.id,{d.x,d.bed_y,d.z},{0,-d.jet_speed_m_s,0},groups[0].open_width_m,.05,d.air_core,true},
            d.flow_m3s,s.sim_time_s,scene);
    }

    explicit Scene(int course,int grade=0) : course(course) {
        auto &s=field;
        s.grid={256,256,2.,-256.,-256.};
        s.revision=1;s.sim_time_s=16.;
        // 非空阻隔表使非宏观输入同样走实岛用的共格剖分。
        s.shore.barrier.resize(65536);
        const double rates[]={.3,4.,30.},heights[]={100.,150.,450.},widths[]={2.,4.,8.};
        if (course==3) {
            flow=rates[grade];drop=heights[grade];width=widths[grade];
            speed=std::cbrt(9.81*flow/width);
        }
        if (course==4) drop=80.;
        for (int j=0;j<256;++j) for (int i=0;i<256;++i) {
            const double x=2.*i-255.,z=2.*j-255.;
            double h=0.,bed=0.,vx=0.,vz=0.;
            bool land=true;
            if (course==1) {
                const double u=std::clamp((z+22.)/23.,0.,1.);
                const double slope=.904*std::cos(z*.113);
                bed=terrain(x,z);
                h=std::max(0.,-.018*z-bed);
                vz=1.3/(1.+u);vx=slope*vz;
            } else if (course==2) {
                const double shelf=std::clamp((x-16.)/6.,0.,1.);
                bed=-14.+13.*shelf+std::max(0.,std::hypot(x*.62,z)-40.);
                h=std::max(0.,-bed);
            } else {
                land=z<0.;
                bed=terrain(x,z);
                h=land?std::max(0.,-bed):0.;vz=course==3?speed:1.4;
            }
            s.land.push_back(land);s.bed_y.push_back(bed);s.depth_m.push_back(h);
            s.vx_m_s.push_back(h?vx:0.);s.vz_m_s.push_back(h?vz:0.);
        }
        if (course==2) {
            hole(-28,0,4);hole(0,0,12,true);hole(32,0,16);
        } else if (course==3) {
            FlightScene scene;scene.cloud_y=-drop;
            for (int j=0;j<int(width/2);++j) {
                const double x=width==2.?1.:2.*j+1.-.5*width;
                flight.prime({uint64_t(j+1),{x,0.,0.},{0.,0.,speed},2.},2.*flow/width,s.sim_time_s,scene);
            }
        } else if (course==4) {
            hole(0,-8,16);
            FlightWater pulses;
            // 两个时间相接但位置不同的出口，随后同一位置停发再开。中间竖一块真实阻挡列。
            for (auto q:{std::array<double,3>{-21.,13.,14.}, {21.,14.,14.5}, {21.,15.5,16.}}) {
                pulses.emit({77,{q[0],0.,0.},{0.,0.,3.},2.},q[1],q[2],
                    sim::WaterParcel::from_volume(2.*(q[2]-q[1])));
            }
            FlightScene scene;scene.cloud_y=-drop;
            pulses.advance(13.,3.,scene);
            flight.packets.insert(flight.packets.end(),pulses.packets.begin(),pulses.packets.end());
            const int k=s.index_at(-21.,7.);
            s.land[k]=1;s.bed_y[k]=-24.;
        }
        s.waterfalls.update(0,{},s.sim_time_s,&s);
        s.waterfalls.track_flight(0,flight,s.sim_time_s);
    }
};
} // namespace swe::review
