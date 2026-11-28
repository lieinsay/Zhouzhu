#include "world_lakes.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <sstream>

namespace {

RiverChunkKey chunk_at(double p_x, double p_z, double p_chunk_m) {
    return RiverChunkKey{ int(std::floor(p_x / p_chunk_m)), int(std::floor(p_z / p_chunk_m)) };
}

} // namespace

bool parse_lakes(const std::string &p_text, double p_cell_m, WorldLakes &r_lakes, std::string &r_error) {
    r_lakes = WorldLakes();
    r_lakes.cell_m = p_cell_m;
    std::istringstream in(p_text);
    std::string line;
    bool header = false;
    WorldLake *open = nullptr;
    int line_no = 0;
    auto fail = [&](const std::string &p_what) {
        r_error = "lakes.tsv 第 " + std::to_string(line_no) + " 行：" + p_what;
        r_lakes = WorldLakes();
        return false;
    };
    while (std::getline(in, line)) {
        line_no++;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::istringstream row(line);
        std::string tag;
        if (!(row >> tag)) {
            continue;
        }
        if (tag == "lakes") {
            int version = 0;
            if (!(row >> version) || version != 1) {
                return fail("只认 v1");
            }
            header = true;
        } else if (!header) {
            return fail("缺 lakes 版本行");
        } else if (tag == "cycles_cut") {
            row >> r_lakes.cycles_cut;
        } else if (tag == "lake") {
            WorldLake L;
            std::string status;
            if (!(row >> L.id >> L.island >> status >> L.down >> L.channel_cells >> L.spill_z >> L.bottom_z >> L.level_z >> L.area_full_m2 >> L.volume_full_m3 >> L.area_m2 >>
                        L.volume_m3 >> L.catchment_km2 >> L.q_catch >> L.q_up >> L.q_shore >> L.p_lake >> L.e_lake >> L.q_out)) {
                return fail("湖的字段不全");
            }
            if (status == "dry") {
                L.status = LAKE_DRY;
            } else if (status == "closed") {
                L.status = LAKE_CLOSED;
            } else if (status == "full") {
                L.status = LAKE_FULL;
            } else {
                return fail("不认识的状态 " + status);
            }
            if (L.id != int(r_lakes.lakes.size()) || !(L.level_z >= L.bottom_z - 1e-9) || !(L.level_z <= L.spill_z + 1e-9)) {
                return fail("湖号不连续或水位不在湖底与溢口之间");
            }
            r_lakes.lakes.push_back(L);
            open = &r_lakes.lakes.back();
        } else if (tag == "cells") {
            if (!open || !open->cell_x.empty()) {
                return fail("cells 行不跟在 lake 行后面");
            }
            double x, z, h;
            while (row >> x >> z >> h) {
                open->cell_x.push_back(x);
                open->cell_z.push_back(z);
                open->cell_h.push_back(h);
            }
            if (open->cell_x.empty()) {
                return fail("湖没有范围格");
            }
            const auto [x0, x1] = std::minmax_element(open->cell_x.begin(), open->cell_x.end());
            const auto [z0, z1] = std::minmax_element(open->cell_z.begin(), open->cell_z.end());
            open->min_x = *x0;
            open->max_x = *x1;
            open->min_z = *z0;
            open->max_z = *z1;
        }
        // basis 等说明行：只给人看
    }
    for (const WorldLake &L : r_lakes.lakes) {
        if (L.cell_x.empty()) {
            return fail("湖 " + std::to_string(L.id) + " 没有范围格");
        }
    }
    return true;
}

std::vector<RiverChunkKey> lake_chunks(const WorldLakes &p_lakes, double p_chunk_m) {
    std::set<std::pair<int, int>> seen;
    std::vector<RiverChunkKey> out;
    for (const WorldLake &L : p_lakes.lakes) {
        if (!L.drawn()) {
            continue;
        }
        const RiverChunkKey key = chunk_at(L.center_x(), L.center_z(), p_chunk_m);
        if (seen.insert({ key.ix, key.iz }).second) {
            out.push_back(key);
        }
    }
    return out;
}

std::shared_ptr<const std::vector<uint8_t>> lake_ground_mask(const WorldGrid& grid,const WorldLakes& lakes) {
    if(lakes.empty())return {};
    auto calm=std::make_shared<std::vector<uint8_t>>(grid.height.size(),0);
    for(const auto& lake:lakes.lakes) {
        if(!lake.drawn())continue;
        for(size_t i=0;i<lake.cell_x.size();++i) {
            const size_t cell=grid.nearest_cell(lake.cell_x[i],lake.cell_z[i]);
            const int row=int(cell/size_t(grid.cols)),col=int(cell%size_t(grid.cols));
            for(int r=std::max(0,row-1);r<=std::min(grid.rows-1,row+1);++r)
                for(int c=std::max(0,col-1);c<=std::min(grid.cols-1,col+1);++c) {
                    const auto k=grid.index(r,c);
                    if(grid.island[k]!=lake.island)continue;
                    auto& value=(*calm)[k];
                    if(k==cell)value=WorldTerrain::CALM_POND;
                    else if(value!=WorldTerrain::CALM_POND)value=WorldTerrain::CALM_RIM;
                }
        }
    }
    return calm;
}

LakeMesh build_lake_mesh(const WorldTerrain &p_terrain, const WorldLakes &p_lakes, const RiverChunkKey &p_key, double p_chunk_m, const LakeMeshRules &p_rules) {
    LakeMesh mesh;
    const double ox = p_key.ix * p_chunk_m, oz = p_key.iz * p_chunk_m;
    const double cell = p_lakes.cell_m, step = p_rules.step_m;
    bool first = true;
    std::vector<uint8_t> allowed, below, wet;
    std::vector<int32_t> vertex_of;
    std::vector<size_t> stack;
    for (const WorldLake &L : p_lakes.lakes) {
        if (!L.drawn()) {
            continue;
        }
        const RiverChunkKey key = chunk_at(L.center_x(), L.center_z(), p_chunk_m);
        if (key.ix != p_key.ix || key.iz != p_key.iz) {
            continue;
        }
        // 取样格：范围格心的外框各往外一格
        const double x0 = L.min_x - cell, z0 = L.min_z - cell;
        const int nx = int(std::ceil((L.max_x - L.min_x + 2.0 * cell) / step)) + 1;
        const int nz = int(std::ceil((L.max_z - L.min_z + 2.0 * cell) / step)) + 1;
        const size_t n = size_t(nx) * size_t(nz);
        allowed.assign(n, 0);
        below.assign(n, 0);
        wet.assign(n, 0);
        // 范围格心一格以内（地面在格心之间按插值连着，再远就是别的格的事）
        for (size_t c = 0; c < L.cell_x.size(); c++) {
            const int a0 = std::max(0, int(std::ceil((L.cell_x[c] - cell - x0) / step + 1e-9)));
            const int a1 = std::min(nx - 1, int(std::floor((L.cell_x[c] + cell - x0) / step - 1e-9)));
            const int b0 = std::max(0, int(std::ceil((L.cell_z[c] - cell - z0) / step + 1e-9)));
            const int b1 = std::min(nz - 1, int(std::floor((L.cell_z[c] + cell - z0) / step - 1e-9)));
            for (int b = b0; b <= b1; b++) {
                for (int a = a0; a <= a1; a++) {
                    allowed[size_t(b) * nx + a] = 1;
                }
            }
        }
        const auto& grid=p_terrain.get_grid();
        const double precision=2.*std::numeric_limits<float>::epsilon()*std::max({1.,std::abs(L.level_z),
            std::abs(x0),std::abs(z0),std::abs(x0+(nx-1)*step),std::abs(z0+(nz-1)*step)});
        auto below_level=[&](double x,double z) {
            double y;
            return grid.island[grid.nearest_cell(x,z)]==L.island && p_terrain.surface(x,z,y) && y<L.level_z-precision;
        };
        auto underwater=[&](double x,double z) {
            // A rounded shoreline point can cross an abrupt bank or dock cut.
            // Test the point actually carried by the mesh and its GPU transform.
            const double mx=ox+float(x-ox),mz=oz+float(z-oz);
            const double gx=float(mx),gz=float(mz);
            return below_level(mx,mz) && ((mx==gx && mz==gz) || below_level(gx,gz));
        };
        auto in_support=[&](double x,double z) {
            for(size_t k=0;k<L.cell_x.size();++k)
                if(std::abs(x-L.cell_x[k])<cell && std::abs(z-L.cell_z[k])<cell)return true;
            return false;
        };
        for (int b = 0; b < nz; b++) {
            for (int a = 0; a < nx; a++) {
                const size_t k = size_t(b) * nx + a;
                below[k] = allowed[k] && underwater(x0+a*step,z0+b*step);
            }
        }
        // 从各范围格心起四连通地淹：低于水位却隔着溢口的地（出口外的下坡）不算
        stack.clear();
        for (size_t c = 0; c < L.cell_x.size(); c++) {
            const int a = int(std::lround((L.cell_x[c] - x0) / step)), b = int(std::lround((L.cell_z[c] - z0) / step));
            if (a >= 0 && b >= 0 && a < nx && b < nz) {
                const size_t k = size_t(b) * nx + a;
                if (below[k] && !wet[k]) {
                    wet[k] = 1;
                    stack.push_back(k);
                }
            }
        }
        while (!stack.empty()) {
            const size_t k = stack.back();
            stack.pop_back();
            const int a = int(k % size_t(nx)), b = int(k / size_t(nx));
            const int nb[4][2] = { { a - 1, b }, { a + 1, b }, { a, b - 1 }, { a, b + 1 } };
            for (const auto &p : nb) {
                if (p[0] < 0 || p[1] < 0 || p[0] >= nx || p[1] >= nz) {
                    continue;
                }
                const size_t q = size_t(p[1]) * nx + p[0];
                if (below[q] && !wet[q]) {
                    wet[q] = 1;
                    stack.push_back(q);
                }
            }
        }
        // Trace the level crossing on the actual terrain. A wet corner alone
        // cannot license the whole square. Both adjacent faces reuse each cut.
        struct Sample { size_t id; double x,z; bool wet,supported; };
        vertex_of.assign(n+size_t(nx-1)*(nz-1), -1);
        auto add_vertex = [&](double x,double z) {
            const auto id=int32_t(mesh.positions.size()/3);
            mesh.positions.insert(mesh.positions.end(), { float(x - ox), float(L.level_z), float(z - oz) });
            mesh.uvs.insert(mesh.uvs.end(), { float(x), float(z) });
            if (first) {
                mesh.min_x = mesh.max_x = x - ox;
                mesh.min_z = mesh.max_z = z - oz;
                mesh.min_y = mesh.max_y = L.level_z;
                first = false;
            } else {
                mesh.min_x = std::min(mesh.min_x, x - ox);
                mesh.max_x = std::max(mesh.max_x, x - ox);
                mesh.min_z = std::min(mesh.min_z, z - oz);
                mesh.max_z = std::max(mesh.max_z, z - oz);
                mesh.min_y = std::min(mesh.min_y, L.level_z);
                mesh.max_y = std::max(mesh.max_y, L.level_z);
            }
            return id;
        };
        auto vertex=[&](const Sample& p) {
            auto& i=vertex_of[p.id];
            if(i<0)i=add_vertex(p.x,p.z);
            return i;
        };
        std::map<std::pair<size_t,size_t>,int32_t> cuts;
        auto cut=[&](const Sample& in,const Sample& out) {
            const std::pair<size_t,size_t> edge=std::minmax(in.id,out.id);
            auto found=cuts.find(edge);if(found!=cuts.end())return found->second;
            if(out.supported && underwater(out.x,out.z))return vertex(in); // separate unseeded pool
            double x=in.x,z=in.z,ex=out.x,ez=out.z;
            for(int j=0;j<18;++j) {
                const double mx=.5*(x+ex),mz=.5*(z+ez);
                if((out.supported || in_support(mx,mz)) && underwater(mx,mz)){x=mx;z=mz;}
                else {ex=mx;ez=mz;}
            }
            const auto index=add_vertex(x,z);cuts.emplace(edge,index);return index;
        };
        auto triangle=[&](const Sample& a,const Sample& b,const Sample& c) {
            const Sample* rim[]={&a,&b,&c};int32_t poly[4];int count=0;
            for(int i=0;i<3;++i) {
                const auto& p=*rim[i];const auto& q=*rim[(i+1)%3];
                if(p.wet)poly[count++]=vertex(p);
                if(p.wet!=q.wet)poly[count++]=p.wet?cut(p,q):cut(q,p);
            }
            for(int i=1;i+1<count;++i)
                if(poly[0]!=poly[i] && poly[i]!=poly[i+1] && poly[0]!=poly[i+1])
                    mesh.indices.insert(mesh.indices.end(),{poly[0],poly[i],poly[i+1]});
        };
        auto sample=[&](int a,int b) {
            const size_t id=size_t(b)*nx+a;
            return Sample{id,x0+a*step,z0+b*step,wet[id]!=0,allowed[id]!=0};
        };
        const size_t previous_indices=mesh.indices.size();
        for (int b = 0; b + 1 < nz; b++) {
            for (int a = 0; a + 1 < nx; a++) {
                const size_t k = size_t(b) * nx + a;
                if (!(wet[k] || wet[k + 1] || wet[k + size_t(nx)] || wet[k + size_t(nx) + 1])) {
                    continue;
                }
                const Sample rim[]={sample(a,b),sample(a+1,b),sample(a+1,b+1),sample(a,b+1)};
                const double mx=x0+(a+.5)*step,mz=z0+(b+.5)*step;
                const bool supported=(rim[0].supported && rim[1].supported && rim[2].supported && rim[3].supported) || in_support(mx,mz);
                const Sample mid{n+size_t(b)*(nx-1)+a,mx,mz,supported&&underwater(mx,mz),supported};
                if(mid.wet && rim[0].wet && rim[1].wet && rim[2].wet && rim[3].wet) {
                    const auto v0=vertex(rim[0]),v1=vertex(rim[1]),v2=vertex(rim[2]),v3=vertex(rim[3]);
                    mesh.indices.insert(mesh.indices.end(),{v0,v1,v2,v0,v2,v3});
                } else {
                    for(int e=0;e<4;++e)triangle(mid,rim[e],rim[(e+1)%4]);
                }
            }
        }
        mesh.lakes += mesh.indices.size()>previous_indices ? 1 : 0;
    }
    return mesh;
}
