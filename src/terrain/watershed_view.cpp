#include "watershed_view.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>
using skyisle::island::WatershedGeometry;
using skyisle::island::WaterBedFace;
namespace {
RiverChunkKey chunk_of(const WaterBedFace& f,double chunk) {
    return {int(std::floor((f.v[0].x+f.v[1].x+f.v[2].x)/(3*chunk))),int(std::floor((f.v[0].z+f.v[1].z+f.v[2].z)/(3*chunk)))};
}
std::vector<WaterBedFace> drawable_faces(const WatershedGeometry& source,const RiverChunkKey& key,double chunk,bool lakes) {
    const double x=key.ix*chunk,z=key.iz*chunk;
    std::vector<WaterBedFace> out;
    for(size_t i:source.query_faces(x,z,x+chunk,z+chunk)) {
        const auto& f=source.faces[i];
        if(chunk_of(f,chunk).packed()==key.packed())
            skyisle::island::append_water_kind(f,watershed_render_resolution(f),lakes,out);
    }
    return out;
}
}
std::shared_ptr<const WatershedGeometry> watershed_replay_view(const WorldGrid &grid, const skyisle::island::WatershedReplay &state,
        const std::vector<double> &alluvium, double cover_scale, const skyisle::island::LocalBasinSurvey *basins,
        std::shared_ptr<const std::vector<skyisle::island::DrainagePoint>> drainage) {
    namespace isl = skyisle::island;
    const auto &mesh = state.terrain;
    const auto &water = state.water;
    if (mesh.nodes.empty() || grid.empty()) throw std::invalid_argument("流域显示缺少源三角网或岛群栅格");
    auto view = std::make_shared<WatershedGeometry>();
    view->drainage=std::move(drainage);
    view->faces = isl::local_flow_surface(mesh,water.moment_stage,water.moment_volume,water.moment_flow,basins,state.runoff_manning_n);
    if (basins) view->retained_lakes=isl::measure_local_lakes(mesh,*basins,water,view->faces);
    if (view->drainage) isl::mark_local_channel_flow(mesh,*view->drainage,water.moment_flow,view->faces);
    const auto currents = isl::local_surface_current(mesh,water.moment_stage,water.moment_volume,water.moment_flow);
    std::vector<std::array<float,5>> appearance;
    std::vector<std::array<uint32_t,3>> corners;
    if (!alluvium.empty()) {
        appearance = isl::local_terrain_appearance(mesh,alluvium,cover_scale);
        corners.reserve(mesh.triangles.size());
    }
    for (size_t i=0; i<mesh.triangles.size(); ++i) {
        const auto &tri=mesh.triangles[i];
        const auto &flow=currents[tri.cell];
        auto &face=view->faces[i];
        face.flow_x=flow[0]; face.flow_z=flow[1]; face.current_known=flow[2]!=0;
        if (!appearance.empty()) corners.push_back({uint32_t(tri.a),uint32_t(tri.b),uint32_t(tri.c)});
    }
    // 留出原始栅格插值的邻格。岛级视图只需这一块边界延拓。
    int c0=grid.cols-1,c1=0,r0=grid.rows-1,r1=0;
    for (size_t i=0;i<mesh.nodes.size();++i) {
        const auto &v=mesh.nodes[i];
        const double c=grid.col_of(v.x),r=grid.row_of(v.z);
        if (!(c>=-.5 && r>=-.5 && c<=grid.cols-.5 && r<=grid.rows-.5)) throw std::invalid_argument("流域源面越过岛群边界");
        c0=std::min(c0,int(std::floor(c))-2); c1=std::max(c1,int(std::ceil(c))+2);
        r0=std::min(r0,int(std::floor(r))-2); r1=std::max(r1,int(std::ceil(r))+2);
        if (!appearance.empty()) {
            appearance[i][3]=float(v.soil);
            appearance[i][4]=float(std::min(v.soil,alluvium[i]));
        }
    }
    r0=std::max(0,r0); c0=std::max(0,c0); r1=std::min(grid.rows-1,r1); c1=std::min(grid.cols-1,c1);
    view->res=grid.res; view->x0=grid.x0+c0*grid.res; view->z0=grid.z0+r0*grid.res;
    view->background=skyisle::GridD(r1-r0+1,c1-c0+1); view->islands=skyisle::Grid<int16_t>(r1-r0+1,c1-c0+1);
    for (int r=r0;r<=r1;++r) for (int c=c0;c<=c1;++c) {
        const size_t k=grid.index(r,c);
        view->background(r-r0,c-c0)=grid.height[k]; view->islands(r-r0,c-c0)=grid.island[k];
    }
    view->index();
    if (!appearance.empty() && !view->set_terrain_appearance(std::move(appearance),std::move(corners),cover_scale))
        throw std::invalid_argument("源岩土与流域显示三角面不匹配");
    return view;
}
double watershed_render_resolution(const WaterBedFace& f) {
    const auto& a=f.v[0];const auto& b=f.v[1];const auto& c=f.v[2];
    const double dx=b.x-a.x,dz=b.z-a.z,ex=c.x-a.x,ez=c.z-a.z,det=dx*ez-dz*ex;
    if(det==0)return std::numeric_limits<double>::infinity();
    const double gx=std::abs(((b.bed-a.bed)*ez-(c.bed-a.bed)*dz)/det);
    const double gz=std::abs((dx*(c.bed-a.bed)-ex*(b.bed-a.bed))/det);
    double scale=1.;
    for(const auto& v:f.v)scale=std::max(scale,std::max(std::abs(v.bed),std::abs(v.stage))+gx*std::abs(v.x)+gz*std::abs(v.z));
    // Ground and water are transformed separately in 32-bit world space.
    // Horizontal rounding on a sloping bed also contributes a vertical error.
    return 2.*std::numeric_limits<float>::epsilon()*scale;
}
void append_watershed_map_water(const WaterBedFace& face,std::vector<WaterBedFace>& triangles) {
    const bool lake=face.kind==2 || std::isfinite(face.retained_spill);
    if (face.kind==3 && !lake) return;
    if (std::none_of(face.v.begin(),face.v.end(),[](const auto& v){return v.stage>v.bed;})) return;
    const double resolution=watershed_render_resolution(face);
    if (lake) skyisle::island::append_water_kind(face,resolution,true,triangles);
    if (face.kind==1) skyisle::island::append_water_kind(face,resolution,false,triangles);
}
bool parse_watershed_view(const uint8_t* data,size_t size,const WorldGrid& grid,
    std::shared_ptr<const WatershedGeometry>& out,std::string& error) {
    out.reset();
    if(size<8) {error="流域快照头无效";return false;}
    const bool with_thickness=std::memcmp(data,"ZWS4",4)==0;
    const bool with_ground=with_thickness || std::memcmp(data,"ZWS3",4)==0;
    const bool with_current=with_ground || std::memcmp(data,"ZWS2",4)==0;
    if(!with_current && std::memcmp(data,"ZWS1",4)!=0) {error="流域快照头无效";return false;}
    const size_t columns=with_current?17:14, stride=columns*sizeof(double);
    uint32_t count;std::memcpy(&count,data+4,4);
    const size_t header=with_thickness?20:(with_ground?12:8);
    uint32_t node_count=0;
    if(size<header) {error="流域快照头无效";return false;}
    if(with_ground)std::memcpy(&node_count,data+8,4);
    double cover_scale=0.;
    if(with_thickness) {
        std::memcpy(&cover_scale,data+12,sizeof(cover_scale));
        if(!(cover_scale>0 && std::isfinite(cover_scale))){error="流域地表覆盖深度无效";return false;}
    }
    const size_t face_end=header+size_t(count)*stride;
    const size_t index_bytes=with_ground?size_t(count)*3*sizeof(uint32_t):0;
    if(count>16000000 || node_count>48000000 || (with_ground && node_count==0) ||
       size!=face_end+index_bytes+size_t(node_count)*5*sizeof(float)) {error="流域快照长度无效";return false;}
    auto g=std::make_shared<WatershedGeometry>();g->x0=grid.x0;g->z0=grid.z0;g->res=grid.res;
    g->background=skyisle::GridD(grid.rows,grid.cols);g->islands=skyisle::Grid<int16_t>(grid.rows,grid.cols);
    for(size_t k=0;k<grid.height.size();++k) {g->background.v[k]=grid.height[k];g->islands.v[k]=grid.island[k];}
    g->faces.reserve(count);
    for(size_t k=0;k<count;++k) {
        double a[17]{};std::memcpy(a,data+header+k*stride,stride);
        for(double v:a)if(!std::isfinite(v)) {error="流域快照含非有限数";return false;}
        if(a[0]<0 || a[0]>255 || a[0]!=std::floor(a[0]) || (a[1]!=1 && a[1]!=2 && a[1]!=3)) {error="流域快照岛号或水域类别无效";return false;}
        WaterBedFace f;f.island=int(a[0]);f.kind=int(a[1]);
        if(with_current) {
            if((a[16]!=0 && a[16]!=1) || (a[16]==0 && (a[14]!=0 || a[15]!=0)) ||
               !std::isfinite(static_cast<float>(a[14])) || !std::isfinite(static_cast<float>(a[15]))) {
                error="流域快照的流速或有效标志无效";return false;
            }
            f.flow_x=a[14];f.flow_z=a[15];f.current_known=a[16]==1;
        }
        for(int j=0;j<3;++j) f.v[j]={a[2+j*4],a[3+j*4],a[4+j*4],a[5+j*4]};
        for(const auto& v:f.v) if(v.x<grid.min_x() || v.x>grid.max_x() || v.z<grid.min_z() || v.z>grid.max_z()) {error="流域快照超出原生栅格";return false;}
        g->faces.push_back(f);
    }
    g->index();
    if(with_ground) {
        std::vector<std::array<uint32_t,3>> indices(count);
        std::vector<std::array<float,5>> vertices(node_count);
        std::memcpy(indices.data(),data+face_end,index_bytes);
        std::memcpy(vertices.data(),data+face_end+index_bytes,vertices.size()*sizeof(vertices[0]));
        if(!g->set_terrain_appearance(std::move(vertices),std::move(indices),cover_scale)) {
            error="流域地表的岩土份额、法线或顶点索引无效";return false;
        }
    }
    out=std::move(g);error.clear();return true;
}
std::vector<RiverChunkKey> watershed_chunks(const WatershedGeometry& source,double chunk) {
    std::set<std::pair<int,int>> have;std::vector<RiverChunkKey> out;
    for(const auto& f:source.faces) {
        double depth=0.;for(const auto& v:f.v)depth=std::max(depth,v.stage-v.bed);
        if(depth<=0 || depth<=watershed_render_resolution(f))continue;
        const auto key=chunk_of(f,chunk);if(have.insert({key.ix,key.iz}).second)out.push_back(key);
    }
    return out;
}
RiverMesh watershed_river_mesh(const WatershedGeometry& source,const RiverChunkKey& key,double chunk,RiverMesh m) {
    m.key=key;m.origin_x=key.ix*chunk;m.origin_z=key.iz*chunk;
    for(const auto& f:drawable_faces(source,key,chunk,false)) {
        int base=int(m.positions.size()/3);
        const auto &a=f.v[0], &b=f.v[1], &c=f.v[2];
        const double dx1=b.x-a.x,dz1=b.z-a.z,ds1=b.stage-a.stage;
        const double dx2=c.x-a.x,dz2=c.z-a.z,ds2=c.stage-a.stage;
        const double det=dx1*dz2-dx2*dz1;
        if (det==0) continue;
        const double gx=(ds1*dz2-ds2*dz1)/det, gz=(dx1*ds2-dx2*ds1)/det;
        const double normal_scale=1/std::sqrt(1+gx*gx+gz*gz), tangent_scale=1/std::hypot(1.,gx);
        const float resolution=float(watershed_render_resolution(f));
        for(const auto& v:f.v) {
            m.positions.insert(m.positions.end(),{float(v.x-m.origin_x),float(v.stage),float(v.z-m.origin_z)});
            // World x/z UVs share the same basis on a plane, including a sloping sheet.
            m.normals.insert(m.normals.end(),{float(-gx*normal_scale),float(normal_scale),float(-gz*normal_scale)});
            m.tangents.insert(m.tangents.end(),{float(tangent_scale),float(gx*tangent_scale),0,1});
            m.uvs.insert(m.uvs.end(),{float(v.x),float(v.z)});
            m.custom0.insert(m.custom0.end(),{float(v.bed),float(std::max(0.0,v.stage-v.bed)),0,1e12f});
            m.custom1.insert(m.custom1.end(),{0,0,0,f.kind==3?2.f:1.f});
            m.custom2.insert(m.custom2.end(),{float(f.flow_x),float(f.flow_z),f.current_known?1.f:0.f,resolution});
            if(m.positions.size()==3)m.min_y=m.max_y=v.stage;else {m.min_y=std::min(m.min_y,v.stage);m.max_y=std::max(m.max_y,v.stage);}
        }
        m.indices.insert(m.indices.end(),{base,base+1,base+2});
    }
    return m;
}
LakeMesh watershed_lake_mesh(const WatershedGeometry& source,const RiverChunkKey& key,double chunk,LakeMesh m) {
    for(const auto& f:drawable_faces(source,key,chunk,true)) {
        const int base=int(m.positions.size()/3);
        for(const auto& v:f.v) {
            const double x=v.x-key.ix*chunk,z=v.z-key.iz*chunk;
            m.positions.insert(m.positions.end(),{float(x),float(v.stage),float(z)});m.uvs.insert(m.uvs.end(),{float(v.x),float(v.z)});
            if(m.positions.size()==3) {m.min_x=m.max_x=x;m.min_z=m.max_z=z;m.min_y=m.max_y=v.stage;}
            else {m.min_x=std::min(m.min_x,x);m.max_x=std::max(m.max_x,x);m.min_z=std::min(m.min_z,z);m.max_z=std::max(m.max_z,z);m.min_y=std::min(m.min_y,v.stage);m.max_y=std::max(m.max_y,v.stage);}
        }
        m.indices.insert(m.indices.end(),{base,base+1,base+2});
    }
    return m;
}
