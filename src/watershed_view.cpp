#include "watershed_view.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
using skyisle::island::WatershedGeometry;
using skyisle::island::WaterBedFace;
namespace {
RiverChunkKey chunk_of(const WaterBedFace& f,double chunk) {
    return {int(std::floor((f.v[0].x+f.v[1].x+f.v[2].x)/(3*chunk))),int(std::floor((f.v[0].z+f.v[1].z+f.v[2].z)/(3*chunk)))};
}
}
bool parse_watershed_view(const uint8_t* data,size_t size,const WorldGrid& grid,
    std::shared_ptr<const WatershedGeometry>& out,std::string& error) {
    out.reset();
    if(size<8 || std::memcmp(data,"ZWS1",4)!=0) {error="流域快照头无效";return false;}
    uint32_t count;std::memcpy(&count,data+4,4);
    if(count>16000000 || size!=8+size_t(count)*14*sizeof(double)) {error="流域快照长度无效";return false;}
    auto g=std::make_shared<WatershedGeometry>();g->x0=grid.x0;g->z0=grid.z0;g->res=grid.res;
    g->background=skyisle::GridD(grid.rows,grid.cols);g->islands=skyisle::Grid<int16_t>(grid.rows,grid.cols);
    for(size_t k=0;k<grid.height.size();++k) {g->background.v[k]=grid.height[k];g->islands.v[k]=grid.island[k];}
    g->faces.reserve(count);
    for(size_t k=0;k<count;++k) {
        double a[14];std::memcpy(a,data+8+k*sizeof(a),sizeof(a));
        for(double v:a)if(!std::isfinite(v)) {error="流域快照含非有限数";return false;}
        if(a[0]<0 || a[0]>255 || a[0]!=std::floor(a[0]) || (a[1]!=1 && a[1]!=2)) {error="流域快照岛号或水域类别无效";return false;}
        WaterBedFace f;f.island=int(a[0]);f.kind=int(a[1]);
        for(int j=0;j<3;++j) f.v[j]={a[2+j*4],a[3+j*4],a[4+j*4],a[5+j*4]};
        for(const auto& v:f.v) if(v.x<grid.min_x() || v.x>grid.max_x() || v.z<grid.min_z() || v.z>grid.max_z()) {error="流域快照超出原生栅格";return false;}
        g->faces.push_back(f);
    }
    g->index();out=std::move(g);return true;
}
std::vector<RiverChunkKey> watershed_chunks(const WatershedGeometry& source,double chunk) {
    std::set<std::pair<int,int>> have;std::vector<RiverChunkKey> out;
    for(const auto& f:source.faces) {
        bool wet=false;for(const auto&v:f.v)wet|=v.stage>v.bed;if(!wet)continue;
        const auto key=chunk_of(f,chunk);if(have.insert({key.ix,key.iz}).second)out.push_back(key);
    }
    return out;
}
RiverMesh watershed_river_mesh(const WatershedGeometry& source,const RiverChunkKey& key,double chunk) {
    RiverMesh m;m.key=key;m.origin_x=key.ix*chunk;m.origin_z=key.iz*chunk;
    std::vector<WaterBedFace> selected;
    for(size_t index:source.query_faces(m.origin_x,m.origin_z,m.origin_x+chunk,m.origin_z+chunk)){const auto&f=source.faces[index];if(f.kind==1 && chunk_of(f,chunk).packed()==key.packed())selected.push_back(f);}
    for(const auto& f:skyisle::island::wet_faces(selected)) {
        int base=int(m.positions.size()/3);
        const auto&a=f.v[0];const auto&b=f.v[1];
        const double len=std::max(1e-9,std::hypot(b.x-a.x,b.z-a.z));
        for(const auto& v:f.v) {
            m.positions.insert(m.positions.end(),{float(v.x-m.origin_x),float(v.stage),float(v.z-m.origin_z)});
            m.normals.insert(m.normals.end(),{0,1,0});m.tangents.insert(m.tangents.end(),{float((b.x-a.x)/len),0,float((b.z-a.z)/len),1});
            m.uvs.insert(m.uvs.end(),{float(v.x),float(v.z)});
            m.custom0.insert(m.custom0.end(),{float(v.bed),float(std::max(0.0,v.stage-v.bed)),0,1e12f});
            // Snapshot water has no invented current speed; the surface optical
            // renderer remains shared. A future velocity export can animate it.
            m.custom1.insert(m.custom1.end(),{0,0,0,0});m.custom2.insert(m.custom2.end(),{0,0,0,0});
            if(m.positions.size()==3)m.min_y=m.max_y=v.stage;else {m.min_y=std::min(m.min_y,v.stage);m.max_y=std::max(m.max_y,v.stage);}
        }
        m.indices.insert(m.indices.end(),{base,base+1,base+2});
    }
    return m;
}
LakeMesh watershed_lake_mesh(const WatershedGeometry& source,const RiverChunkKey& key,double chunk) {
    LakeMesh m;std::vector<WaterBedFace> selected;
    const double x0=key.ix*chunk,z0=key.iz*chunk;
    for(size_t index:source.query_faces(x0,z0,x0+chunk,z0+chunk)){const auto&f=source.faces[index];if(f.kind==2 && chunk_of(f,chunk).packed()==key.packed())selected.push_back(f);}
    for(const auto& f:skyisle::island::wet_faces(selected)) {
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
