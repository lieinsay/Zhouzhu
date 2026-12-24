#pragma once

#include "body_group.h"
#include "generator/src/island/outlet_path.hpp"
#include <array>
#include <fstream>
#include <cstring>
#include <map>
#include <limits>

namespace nature {
using Body = isl::IslandBody3D;
using Water = isl::WaterMomentState;

// N3D1 的索引始终引用同一份地面。湿面只在有正深度的三角形内裁剪。
// x y z / 法线 / 材料 覆土 带符号水深 岛号。全为群坐标米。
struct Mesh {
    using Vertex=std::array<float,10>;
    std::vector<Vertex> v;
    std::vector<uint32_t> ground,wet;
    Json meta=Json::obj();

    uint32_t add(double x,double y,double z,double nx,double ny,double nz,int mat,double soil,double depth,int id) {
        Vertex vertex{float(x),float(y),float(z),float(nx),float(ny),float(nz),float(mat),float(soil),float(depth),float(id)};
        for (float n:vertex) if (!std::isfinite(n)) throw std::runtime_error("场景包含非有限值");
        v.push_back(vertex);
        return uint32_t(v.size()-1);
    }

    void save(const std::string& out) {
        if (v.empty() || ground.empty()) throw std::runtime_error("视野内没有岛体");
        meta.set("vertices",v.size());
        meta.set("ground",ground.size());
        meta.set("wet",wet.size());
        auto json=pyfmt::json_dumps(meta,0);
        while (json.size()%4) json.push_back(' ');
        const uint32_t size=uint32_t(json.size());
        const auto file=fs::u8path(out);
        if (fs::exists(file)) throw std::runtime_error("场景输出已存在");
        std::ofstream stream(file,std::ios::binary);
        stream.write("N3D1",4);
        stream.write(reinterpret_cast<const char*>(&size),4);
        stream.write(json.data(),size);
        stream.write(reinterpret_cast<const char*>(v.data()),v.size()*sizeof(Vertex));
        stream.write(reinterpret_cast<const char*>(ground.data()),ground.size()*4);
        if (!wet.empty()) stream.write(reinterpret_cast<const char*>(wet.data()),wet.size()*4);
        stream.close();
        if (!stream) throw std::runtime_error("场景写入失败");
    }
};

inline Json point(const Body &body,const Water &water,double x,double z) {
    const auto surf=body.sample_surface(x,z);
    int lake=-1;
    const auto depth=body.evaluate_continuous_water(x,z,surf,water,&lake);
    return object({{"x",x},{"z",z},{"y",surf.ground_y},{"land",surf.land},{"depth",std::max(0.,depth.second)},
        {"stage",depth.second>0 ? Json(depth.first) : Json()},{"bottom",surf.bottom_y},{"material",surf.surface_mat},
        {"soil",surf.soil_m},{"rock",surf.rock_y},{"lake",lake},{"reach",surf.reach_id}});
}

// 观察点只从当前连续体选取。固定档的历史相机另按 ZIB 校验值登记。
inline Json features(const Body &b,const Water &water) {
    Json targets=Json::arr();
    auto add=[&](const std::string &kind,double x,double z,double span,int id,double quantity) {
        targets.push(object({{"kind",kind},{"x",x},{"z",z},{"span",span},{"id",id},{"value",quantity}}));
    };
    double best=-1., junction=-1.;
    int first=-1,join=-1;
    for (const auto &r:b.reaches) {
        if (r.stations.size()<2) continue;
        const double score=r.length_m*water.reach_wet_width_m[r.id][r.stations.size()/2];
        if (score>best) { best=score;first=r.id; }
        if (r.down_reach>=0 && water.reach_flow_m3s[r.id].back()>junction) {
            junction=water.reach_flow_m3s[r.id].back();
            join=r.id;
        }
    }
    if (first>=0) {
        const auto &r=b.reaches.at(first);
        const auto &s=r.stations;
        size_t best_station=s.size()/2;
        double curvature=-1.;
        for (size_t i=1;i+1<s.size();++i) {
            if (s[i].s_m<.15*r.length_m || s[i].s_m>.85*r.length_m) continue;
            const double score=std::abs(s[i].curvature)*water.reach_wet_width_m[first][i];
            if (score>curvature) { curvature=score; best_station=i; }
        }
        const auto &p=s[best_station];
        add("bend",p.x,p.z,std::clamp(p.w_bf_m*18.,160.,1000.),first,water.reach_wet_width_m[first][best_station]);
    }
    if (join>=0) {
        const auto &r=b.reaches.at(join);
        const auto &s=b.reaches.at(r.down_reach).stations.at(r.down_station);
        add("join",s.x,s.z,std::clamp(12.*s.w_bf_m,165.,840.),join,junction);
    }
    double largest=-1.;
    int lake=-1;
    for (const auto &l:b.lakes)
        if (water.lake_area_m2.at(l.id)>largest) {lake=l.id;largest=water.lake_area_m2.at(l.id);}
    if (lake>=0) {
        const auto &l=b.lakes.at(lake);
        add("lake",l.cx,l.cz,std::clamp(1.35*std::max(l.east-l.west,l.south-l.north),145.,1600.),lake,largest);
        add("spill",l.outlet_x,l.outlet_z,220.,lake,water.lake_outflow_m3s[lake]);
        targets.push(object({{"kind","basin"},{"id",lake},{"x",.5*(l.west+l.east)},{"z",.5*(l.north+l.south)},
            {"level",water.lake_stage_m[lake]},{"span",1.28*std::max(l.east-l.west,l.south-l.north)}}));
    }
    for (const auto& c:b.cavities) if (!c.nodes.empty()) {
        const auto &p=c.nodes[c.nodes.size()/2];
        add("cave",p.x,p.z,340.,c.id,p.y);
        break;
    }
    for (const auto& r:b.reaches) if (r.exits_island()) {
        const auto& p=r.stations.back();
        add("rim",p.x,p.z,280.,r.id,water.reach_flow_m3s.at(r.id).back());
        break;
    }
    return targets;
}

inline Json summary(const zhouzhu::island_data::IslandPackage &pkg,const Water &water) {
    const auto &b=*pkg.body;
    size_t stations=0;
    Json outlets=Json::arr();
    for (const auto &r:b.reaches) {
        stations+=r.stations.size();
        if (!r.exits_island()) continue;
        const auto &p=r.stations.back();
        const auto end=b.sample_surface(p.x,p.z);
        const double required=std::max(24.,p.w_bf_m);
        const double field=-end.coast_dist_m;
        if(field>=required) {
            outlets.push(object({{"reach",r.id},{"clearance",field},{"required",required}}));
        } else {
            // 对交付档独立复核。保留原读数，另记保守验证通过的圆盘半径。
            const isl::OutletDisk disk(b);
            if(!disk.clear(p.x,p.z,required))throw std::runtime_error("读回后河口净距不足，岛 #"+
                    std::to_string(b.island_id)+" 河段 #"+std::to_string(r.id));
            double lo=required,hi=2.*required;
            for(int i=0;i<12;++i) {
                const double mid=(lo+hi)*.5;
                if(disk.clear(p.x,p.z,mid))lo=mid;
                else hi=mid;
            }
            outlets.push(object({{"reach",r.id},{"clearance",lo},{"required",required},
                    {"fieldClearance",field},{"method","disk"}}));
        }
    }
    auto result=object({{"id",b.island_id},{"terrain",std::to_string(pkg.terrain_version)},{"hydro",std::to_string(pkg.hydro_version)},
        {"rivers",b.reaches.size()},{"stations",stations},{"lakes",b.lakes.size()},{"caves",b.cavities.size()},
        {"age",b.island_age},{"rim",b.rim_m},{"area",pkg.hydro->area().land_m2/1.e6},{"outflow",pkg.hydro->initial().river_out_m3s},
        {"outlets",outlets},{"rain",pkg.hydro->parameters().mean_rain_mm},{"spots",features(b,water)}});
    if(b.sculpted_rim) result.set("rimProfile","RIM1");
    return result;
}

inline void window_mesh(Mesh &mesh,const Body &b,const Water &water,double x,double z,double span) {
    if (!(span>=40 && span<=2000 && x>=b.x0_m && z>=b.z0_m && x<=b.x0_m+b.cols*b.spacing_m && z<=b.z0_m+b.rows*b.spacing_m))
        throw std::invalid_argument("近景位置或尺度越界");
    mesh.meta.set("probe",point(b,water,x,z));
    const auto part=b.build_window_mesh(x-span,z-span,x+span,z+span,&water,.55);
    for (size_t i=0;i<part.mat.size();++i) {
        const auto *p=part.xyz.data()+i*3;
        const auto *n=part.normals.data()+i*3;
        mesh.add(p[0],p[1],p[2],n[0],n[1],n[2],part.mat[i],part.soil_m[i],part.signed_depth_m[i],b.island_id);
    }
    // 在两种符号的共边上直接向连续床面和天然水面二分求交。干湿两侧共同使用这一个
    // 实测交点，避免沿大三角形从无水哨值线性外推岸线，或水片浮在地表上。
    std::map<std::pair<uint32_t,uint32_t>,uint32_t> shores;
    auto shore=[&](uint32_t a,uint32_t c) {
        if (mesh.v[a][8]<=0) std::swap(a,c);
        const auto key=std::make_pair(a,c);
        const auto found=shores.find(key);
        if (found!=shores.end()) return found->second;
        const auto &v=part.xyz;
        double wet=0,dry=1;
        for(int k=0;k<8;++k) {
            const double t=(wet+dry)*.5;
            const double px=v[3*a]+t*(v[3*c]-v[3*a]),pz=v[3*a+2]+t*(v[3*c+2]-v[3*a+2]);
            const auto s=b.sample_hydraulic_surface(px,pz);
            if (b.evaluate_continuous_water(px,pz,s,water).second>0) wet=t;
            else dry=t;
        }
        const double px=v[3*a]+wet*(v[3*c]-v[3*a]),pz=v[3*a+2]+wet*(v[3*c+2]-v[3*a+2]);
        const auto s=b.sample_surface(px,pz);
        const auto index=mesh.add(px,s.ground_y,pz,s.nx,s.ny,s.nz,s.surface_mat,s.soil_m,0,b.island_id);
        shores.emplace(key,index);
        return index;
    };
    for (size_t i=0;i<part.triangles.size();i+=3) {
        const uint32_t a=part.triangles[i],c=part.triangles[i+1],d=part.triangles[i+2];
        if (!part.mat[a] || !part.mat[c] || !part.mat[d]) continue;
        for (bool waterFace:{false,true}) {
            uint32_t face[4], last=d;
            int n=0;
            for(uint32_t v:{a,c,d}) {
                const bool inside=(mesh.v[v][8]>0)==waterFace;
                if(inside!=((mesh.v[last][8]>0)==waterFace)) face[n++]=shore(last,v);
                if(inside) face[n++]=v;
                last=v;
            }
            for(int j=2;j<n;++j) {
                mesh.ground.insert(mesh.ground.end(),{face[0],face[j-1],face[j]});
                if(waterFace) mesh.wet.insert(mesh.wet.end(),{face[0],face[j-1],face[j]});
            }
        }
    }
}

inline void whole_mesh(Mesh &mesh,const Body &b,const Water &water) {
    event("triangulate");
    const auto base=b.build_whole_island_base(6);
    event("water",int(base.vertex_count));
    const auto frame=b.evaluate_water_view_frame(base,water);
    mesh.v.reserve(base.vertex_count+base.bottom_mat_u8.size());
    for (size_t i=0;i<base.vertex_count;++i) {
        const auto *p=base.xyz.data()+3*i;
        const auto *n=base.normals_f32.data()+3*i;
        mesh.add(p[0],p[1],p[2],n[0],n[1],n[2],(base.vertex_meta[i]>>4)&15,base.soil_wt_f32[2*i],-25,b.island_id);
    }
    for (size_t i=0;i<base.bottom_mat_u8.size();++i) {
        const auto *p=base.bottom_rel_xyz_f32.data()+3*i, *n=base.bottom_normals_f32.data()+3*i;
        mesh.add(p[0]+base.origin[0],p[1]+base.origin[1],p[2]+base.origin[2],n[0],n[1],n[2],base.bottom_mat_u8[i],0,-25,b.island_id);
    }
    mesh.ground=base.triangles;
    for (auto index:base.bottom_tris) mesh.ground.push_back(base.vertex_count+index);
    for (size_t j=0;j<frame.water_vertices;++j) {
        uint32_t index;
        float depth;
        const auto *p=frame.surface_payload.data()+j*12;
        std::memcpy(&index,p,4);
        std::memcpy(&depth,p+4,4);
        mesh.v.at(index)[8]=depth;
        mesh.wet.push_back(index);
    }
}

inline void section(const Body &b,const Water &water,double x,double z,double span,const std::string &out) {
    if (!(std::isfinite(x)&&std::isfinite(z)&&span>=40 && span<=500000)) throw std::invalid_argument("剖面范围非法");
    const auto s=b.sample_cross_section(x-span*.5,z,x+span*.5,z,840,380,&water);
    auto j=object({{"nx",s.nx},{"ny",s.ny},{"low",s.y_min},{"high",s.y_max},{"x",x},{"z",z},{"span",span},
        {"ground",Json::arr_of(s.ground_y)},{"bottom",Json::arr_of(s.bottom_y)},{"table",Json::arr_of(s.water_table_y)}});
    std::string bytes=pyfmt::json_dumps(j,0)+"\n";
    // 单行元数据后为按列实采的三维材料切片。
    bytes=std::to_string(bytes.size())+"\n"+bytes;
    bytes.append(reinterpret_cast<const char*>(s.mat_grid.data()),s.mat_grid.size());
    write(out,bytes);
}

inline void view(const GenConfig &cfg,uint64_t seed,int node,int id,const std::string &dir,const std::string &out,
                 const std::string &mode,double x,double z,double span) {
    event("read");
    const auto pkg=load(cfg,seed,node,id,dir);
    const auto &b=*pkg.body;
    if(mode=="interior") {
        Json paths=Json::arr();
        for(const auto &c:b.cavities) {
            const auto append=[&](const auto &nodes) {
                Json points=Json::arr();
                for(const auto &p:nodes) points.push(Json::arr_of(std::vector<double>{p.x,p.y,p.z}));
                paths.push(object({{"kind",c.kind},{"id",c.id},{"points",std::move(points)}}));
            };
            append(c.nodes);
            for(const auto &branch:c.branches) append(branch);
        }
        return write(out,pyfmt::json_dumps(object({{"paths",std::move(paths)}}),0));
    }
    const auto water=b.solve_water_moment(pkg.weather,day,seconds);
    if (mode=="inspect") return write(out,pyfmt::json_dumps(summary(pkg,water),0));
    if (mode=="section") return section(b,water,x,z,span,out);
    Mesh mesh;
    mesh.meta=summary(pkg,water);
    if (mode=="whole") whole_mesh(mesh,b,water);
    else if (mode=="window") window_mesh(mesh,b,water,x,z,span);
    else if (mode=="point") return write(out,pyfmt::json_dumps(point(b,water,x,z),0));
    else throw std::invalid_argument("未知视图");
    mesh.save(out);
    event("saved",int(mesh.v.size()),int(mesh.wet.size()/3));
}
} // namespace nature
