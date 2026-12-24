#pragma once

#include "body_view.h"
#include <future>
#include <unordered_map>

namespace nature {

// 从交付后的连续曲面抽稀，网格锚定岛体控制点。跨岸边在同一个零岸距位置闭合侧壁，
// 上表面和下表面分别读取 ground_y 与 bottom_y。群视图不放大或合并细水面。
inline Mesh silhouette(const zhouzhu::island_data::IslandPackage &pkg) {
    Mesh mesh;
    const auto &b=*pkg.body;
    const int stride=std::max(1,(std::max(b.rows,b.cols)+259)/260);
    const int rows=(b.rows-1+stride-1)/stride+1, cols=(b.cols-1+stride-1)/stride+1;
    const auto w=b.solve_water_moment(pkg.weather,day,seconds);
    mesh.meta=summary(pkg,w);
    mesh.meta.set("step",stride*b.spacing_m);
    mesh.meta.set("bounds",object({{"west",b.x0_m},{"north",b.z0_m},{"east",b.x0_m+b.cols*b.spacing_m},
        {"south",b.z0_m+b.rows*b.spacing_m}}));
    struct Sample { double x,z; bool land; uint32_t top; };
    std::vector<Sample> points(rows*cols);
    auto vertex=[&](double x,double z,const isl::ContinuousSurfaceSample &s) {
        const double depth=b.evaluate_continuous_water(x,z,s,w).second;
        auto top=mesh.add(x,s.ground_y,z,s.nx,s.ny,s.nz,s.surface_mat,s.soil_m,depth,b.island_id);
        mesh.add(x,s.bottom_y,z,0,b.sculpted_rim?0:-1,0,isl::SUB_PUMICE,0,-25,b.island_id);
        return top;
    };
    for(int i=0;i<rows;++i) for(int j=0;j<cols;++j) {
        const double x=b.x0_m+std::min(j*stride,b.cols-1)*b.spacing_m;
        const double z=b.z0_m+std::min(i*stride,b.rows-1)*b.spacing_m;
        const auto s=b.sample_surface(x,z);
        points[i*cols+j]={x,z,s.land,s.land?vertex(x,z,s):0};
    }
    std::unordered_map<uint64_t,uint32_t> cuts;
    auto coast=[&](int a,int c) {
        const uint64_t key=uint64_t(std::min(a,c))<<32 | uint32_t(std::max(a,c));
        auto found=cuts.find(key);
        if(found!=cuts.end()) return found->second;
        auto land=points[a], sea=points[c];
        if (!land.land) std::swap(land,sea);
        for(int n=0;n<10;n++) {
            const double x=.5*(land.x+sea.x),z=.5*(land.z+sea.z);
            auto &p=b.sample_collision_surface(x,z).land?land:sea;
            p.x=x;p.z=z;
        }
        const auto id=vertex(land.x,land.z,b.sample_surface(land.x,land.z));
        cuts.emplace(key,id);
        return id;
    };
    // 群级只交付能分辨的湿面。三个角、边中点和重心均须由同一时刻的连续水面覆盖；
    // 不让处在两段窄河或两片湖泊的顶点跨越中间的干地。
    auto supported=[&](uint32_t ia,uint32_t ib,uint32_t ic) {
        const auto &a=mesh.v[ia], &b0=mesh.v[ib], &c=mesh.v[ic];
        if (std::min({a[8],b0[8],c[8]})<=0) return false;
        auto wet=[&](double x,double z) {
            const auto s=b.sample_hydraulic_surface(x,z);
            return s.land && b.evaluate_continuous_water(x,z,s,w).second>0;
        };
        return wet((a[0]+b0[0]+c[0])/3.,(a[2]+b0[2]+c[2])/3.) &&
            wet((a[0]+b0[0])*.5,(a[2]+b0[2])*.5) && wet((a[0]+c[0])*.5,(a[2]+c[2])*.5) &&
            wet((b0[0]+c[0])*.5,(b0[2]+c[2])*.5);
    };
    auto triangle=[&](int i,int j,int k) {
        std::array<uint32_t,4> roof{};
        uint32_t edge[2]={};
        int n=0,e=0,prev=k;
        for (int id:{i,j,k}) {
            if(points[id].land!=points[prev].land) {
                edge[e++]=coast(prev,id);
                roof[n++]=edge[e-1];
            }
            if(points[id].land) roof[n++]=points[id].top;
            prev=id;
        }
        for(int t=2;t<n;t++) {
            const auto a=roof[0],c=roof[t-1],d=roof[t];
            mesh.ground.insert(mesh.ground.end(),{a,c,d,a+1,d+1,c+1});
            if(b.sculpted_rim) {
                // 按底面真实三角形的面积累加法线，方向与顶面相反。
                const auto &p=mesh.v[a+1], &q=mesh.v[d+1], &r=mesh.v[c+1];
                const double ux=q[0]-p[0],uy=q[1]-p[1],uz=q[2]-p[2];
                const double vx=r[0]-p[0],vy=r[1]-p[1],vz=r[2]-p[2];
                for(auto id:{a+1,c+1,d+1}) {
                    mesh.v[id][3]+=float(uy*vz-uz*vy);
                    mesh.v[id][4]+=float(uz*vx-ux*vz);
                    mesh.v[id][5]+=float(ux*vy-uy*vx);
                }
            }
            if (supported(a,c,d)) mesh.wet.insert(mesh.wet.end(),{a,c,d});
        }
        if(e==2) {
            const auto a=edge[0],c=edge[1];
            mesh.ground.insert(mesh.ground.end(),{a,c,a+1,a+1,c,c+1});
        }
    };
    for(int i=1;i<rows;i++) for(int j=1;j<cols;j++) {
        const int k=i*cols+j;
        triangle(k-cols-1,k-1,k);
        triangle(k-cols-1,k,k-cols);
    }
    if(mesh.ground.empty()) throw std::runtime_error("连续体未检出可显示的岸线，岛号 "+std::to_string(b.island_id));
    if(b.sculpted_rim) for(size_t i=1;i<mesh.v.size();i+=2) {
        auto &p=mesh.v[i];
        const double len=std::hypot(p[3],p[4],p[5]);
        if(len>0.) for(int k=3;k<6;k++) p[k]=float(p[k]/len);
        else p[4]=-1;
    }
    return mesh;
}

inline void overview(const GenConfig &cfg,uint64_t seed,int node,int count,const std::string &dir,const std::string &out) {
    if (count<1 || count>512) throw std::invalid_argument("岛数异常");
    Mesh merged;
    Json list=Json::arr();
    for(int i=0;i<count;i+=4) {
        std::vector<std::future<Mesh>> batch;
        for(int j=i;j<std::min(i+4,count);j++)
            batch.emplace_back(std::async(std::launch::async,[&,j]{return silhouette(load(cfg,seed,node,j,dir));}));
        for(auto &task:batch) {
            auto piece=task.get();
            const uint32_t start=uint32_t(merged.v.size());
            piece.meta.set("first",merged.ground.size());
            piece.meta.set("count",piece.ground.size());
            piece.meta.set("wetFaces",piece.wet.size()/3);
            for(auto index:piece.ground) merged.ground.push_back(start+index);
            for(auto index:piece.wet) merged.wet.push_back(start+index);
            merged.v.insert(merged.v.end(),piece.v.begin(),piece.v.end());
            list.push(std::move(piece.meta));
            event("outline",int(list.size()),count);
        }
    }
    merged.meta=object({{"islands",std::move(list)},{"seed",seed},{"node",node}});
    merged.save(out);
}
} // namespace nature
