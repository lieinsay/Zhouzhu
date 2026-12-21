#include "dynamic_water_mesh.h"

#include "dynamic_water_runtime.h"
#include "island_body_view.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace swe {
namespace {
constexpr int n=256;
constexpr double dx=2.;
// 几何起画门槛放宽至 2 cm，配合着色器浅水区间 ALPHA 淡入，消除 8 cm 硬开关引起的岸缘冒片。
constexpr double render_wet_depth_m=0.02;

bool complete(const DynamicWaterSnapshot &s) {
    return s.error.empty() && s.grid.columns==n && s.grid.rows==n && s.grid.cell_m==dx &&
        s.depth_m.size()==n*n && s.bed_y.size()==n*n && s.land.size()==n*n &&
        s.vx_m_s.size()==n*n && s.vz_m_s.size()==n*n;
}

struct Builder {
    const int n;
    int cell(int i,int j) const {return std::min(j,n-1)*n+std::min(i,n-1);}
    bool world_grid=false;
    const DynamicWaterSnapshot &s;
    DynamicWaterMesh mesh;
    std::vector<int32_t> lookup;
    std::vector<uint8_t> wet;

    explicit Builder(const DynamicWaterSnapshot &frame)
        :n(frame.grid.columns),s(frame),lookup((n+1)*(n+1),-1),wet(n*n) {
        mesh.west_m=s.grid.west_m;
        mesh.north_m=s.grid.north_m;
        // 整米原点可由 Godot 的单精度节点平移精确表达。抬坝、停钟不改变它。
        const auto &bed=s.natural_bed_y.size()==n*n ? s.natural_bed_y : s.bed_y;
        mesh.base_y=std::round(bed[cell(128,128)]);
        for (int k=0;k<n*n;++k)
            wet[k]=s.land[k] && s.depth_m[k]>=render_wet_depth_m;
    }

    struct Opening {
        const DrainShaftState *state;
        std::vector<int> rim;
    };
    std::vector<Opening> openings;
    std::vector<uint8_t> hole,anchor;

    void locate_shafts() {
        if (s.drain_shafts.empty() && s.waterfalls.falls.empty() && !world_grid) return;
        hole.resize(n*n);
        anchor.resize(n*n);
        // 贴崖列和湿岸采用相同的 2 m 控制体，粗环和过渡边一起细分。
        if (world_grid) for (const auto &o:s.macro.rim_outlets()) if (o.flow_m3s>0.) {
            const int k=s.index_at(o.x-o.nx,o.z-o.nz);
            if (k>=0 && wet[k]) anchor[k]=1;
        }
        for (const auto &fall:s.waterfalls.falls) for (const auto &p:fall.lip) {
            const int k=s.index_at(p.x,p.z);
            if (k>=0 && wet[k]) anchor[k]=1;
        }
        // 以相邻湿面的有向端点串湿周。只在完整闭环上向心建网，不跨过干岸或窗外缺页。
        for (const auto &shaft:s.drain_shafts) {
            using Edge=std::pair<int,int>;
            std::map<int,Edge> edges;
            std::vector<int> inside;
            for (const auto &p:shaft.wet_rim) {
                const int k=s.index_at(p.x,p.z);
                const int v=s.index_at(p.x+dx*p.nx,p.z+dx*p.nz);
                if (k<0 || v<0 || !wet[k] || s.land[v]) break;
                const int x=2*(k%n)+1+p.nx,z=2*(k/n)+1+p.nz;
                const auto key=[this](int a,int b){return b*(2*n+1)+a;};
                edges.emplace(key(x-p.nz,z+p.nx),Edge{key(x+p.nz,z-p.nx),k});
                inside.push_back(v);
            }
            if (edges.size()<4 || edges.size()!=shaft.wet_rim.size()) continue;
            const int first=edges.begin()->first;
            int next=first;
            Opening opening{&shaft,{}};
            while (!edges.empty()) {
                const auto it=edges.find(next);
                if (it==edges.end()) break;
                const int k=it->second.second;
                if (opening.rim.empty() || opening.rim.back()!=k) opening.rim.push_back(k);
                next=it->second.first;
                edges.erase(it);
            }
            if (!edges.empty() || next!=first || opening.rim.size()<4) continue;
            if (opening.rim.front()==opening.rim.back()) opening.rim.pop_back();
            for (int k:opening.rim) anchor[k]=1;
            for (int k:inside) hole[k]=1;
            openings.push_back(std::move(opening));
        }
    }

    // U 形等非星形湿周的质心可能落在岩壁上。按孔内实格铺接到距质心最近
    // 的贯穿格，只在该格四邻形成的菱形内下卷，避免径向三角形横跨陆地。
    void inset_shaft(const DrainShaftState &d,double &cx,double &cz,std::vector<int> &outer) {
        const auto &p=d.wet_rim.front();
        const int first=s.index_at(p.x+dx*p.nx,p.z+dx*p.nz);
        std::map<int,int> cells{{first,-1}};
        std::vector<int> queue{first};
        std::set<int> tiles;
        double nearest=std::numeric_limits<double>::infinity();
        int center=first;
        for (size_t i=0;i<queue.size();++i) {
            const int k=queue[i];
            if (k<n || k>=n*(n-1) || k%n==0 || k%n==n-1) {outer.clear(); return;}
            const double x=(k%n+.5)*dx,z=(k/n+.5)*dx;
            const double dist=std::hypot(x-cx,z-cz);
            if (dist<nearest) { center=k; nearest=dist; }
            for (int t:{k,k-1,k-n,k-n-1}) tiles.insert(t);
            for (int b:{k-1,k+1,k-n,k+n})
                if (!s.land[b] && cells.emplace(b,-1).second) queue.push_back(b);
        }
        cx=(center%n+.5)*dx; cz=(center/n+.5)*dx;
        const auto point=[&](int k) {
            const auto it=cells.find(k);
            if (it==cells.end()) return corner(k%n,k/n);
            if (it->second<0) {
                it->second=int(mesh.vertices.size());
                mesh.vertices.push_back({float((k%n+.5)*dx),float(d.surface_y-mesh.base_y),
                    float((k/n+.5)*dx),0,0,0,0,float(d.mean_depth_m)});
            }
            return it->second;
        };
        for (int k:tiles) {
            const int v[]={k,k+1,k+n+1,k+n};
            int count=0,a=0;
            for (int j=0;j<4;++j) if (cells.count(v[j])) {
                if (!count || v[j]==center) a=j;
                ++count;
            }
            // 单个空角的另一半三角形已由 shaft_tile 覆盖。
            const int b=point(v[(a+1)%4]),c=point(v[(a+3)%4]);
            if (v[a]!=center) tri(point(v[a]),b,c);
            if (count>1) tri(b,point(v[(a+2)%4]),c);
        }
        outer={point(center-n),point(center+1),point(center+n),point(center-1)};
    }

    void shaft_surfaces() {
        const auto before=mesh.indices.size();
        for (const auto &opening:openings) {
            const auto &d=*opening.state;
            if (d.regime==DrainRegime::FreeFallShaft) {
                auto &mouth=mesh.mouths.emplace_back();
                mouth.shaft=d.id;
                for (int k:opening.rim) mouth.rim.push_back(corner(k%n,k/n));
                continue;
            }
            const bool funnel=d.air_core>0.;
            double cx=d.x-mesh.west_m,cz=d.z-mesh.north_m;
            const double radius=.5*d.equiv_diameter_m;
            const double drop=std::min(d.mean_depth_m,d.depression);
            const int rings=funnel ? 8 : 3;
            // 同一索引流上直接引用外圈湿格心，封盖不与原水面重叠。
            std::vector<int> outer,prev;
            for (int k:opening.rim) outer.push_back(corner(k%n,k/n));
            double min_rim_length=std::numeric_limits<double>::infinity(),clearance=min_rim_length;
            for (size_t i=0;i<outer.size();++i) {
                const auto &a=mesh.vertices[outer[i]],&b=mesh.vertices[outer[(i+1)%outer.size()]];
                const double x=b.x-a.x,z=b.z-a.z;
                min_rim_length=std::min(min_rim_length,std::hypot(a.x-cx,a.z-cz));
                clearance=std::min(clearance,(x*(cz-a.z)-z*(cx-a.x))/std::max(1.e-6,std::hypot(x,z)));
            }
            if (clearance<=.5*dx) {
                inset_shaft(d,cx,cz,outer);
                if (outer.empty()) continue;
                min_rim_length=dx;
                clearance=dx/std::sqrt(2.);
            }
            // 等效半径不能代表细槽短轴。留出格心到实际孔壁的半格，再给内环保留余量。
            const double eye=std::min({radius*std::sqrt(d.air_core),.8*min_rim_length,.9*(clearance-.5*dx)});
            const int count=int(outer.size());
            prev=outer;
            for (int row=1;row<=rings;++row) {
                const double a=double(row)/rings;
                const bool center=!funnel && row==rings;
                std::vector<int> curr;
                for (int i=0;i<count;++i) {
                    if (center && i) { curr.push_back(curr.front()); continue; }
                    const auto p=mesh.vertices[outer[i]];
                    const double length=std::max(1.e-6,std::hypot(p.x-cx,p.z-cz));
                    const double nx=(p.x-cx)/length,nz=(p.z-cz)/length;
                    const double r=length+(eye-length)*a;
                    // Rankine 涡外区压降与 1/r² 成正比，核心内以固体旋转的抛物面延拓。
                    const double core=std::max({1.e-6,eye,d.core_radius});
                    const auto potential=[&](double u) {
                        return u>core ? (core/u)*(core/u) : 2.-(u/core)*(u/core);
                    };
                    // 等势线在实际湿周内取圆，不能把方孔到质心的分数直接当半径。
                    const double outer_radius=std::min(min_rim_length,clearance);
                    const double u=std::clamp(1.-r/outer_radius,0.,1.);
                    const double scale=std::max(1.e-9,potential(eye)-potential(outer_radius));
                    const double q=d.circulation!=0. ? std::clamp((potential(r)-potential(outer_radius))/scale,0.,1.) : u*u*(3.-2.*u);
                    const double slope=r>=outer_radius ? 0. : d.circulation!=0. ?
                            drop*2.*potential(std::max(core,r))*std::min(1.,r/core)/(std::max(core,r)*scale) :
                            drop*6.*u*(1.-u)/outer_radius;
                    const double h=d.mean_depth_m+(p.depth-d.mean_depth_m)*(1.-a);
                    const double y=p.y+(d.surface_y-mesh.base_y-p.y)*a-drop*q;
                    const double radial=d.flow_m3s/(6.28318530718*std::max(.05,h)*std::max(core,r))*std::min(1.,r/core);
                    const double swirl=d.swirl(r);
                    // 气眼是通风面积，不是白沫。只有湿周实测标量能沿流线带入。
                    const float air=p.aeration*float(1.-a),energy=p.turbulence*float(1.-a);
                    curr.push_back(int(mesh.vertices.size()));
                    mesh.vertices.push_back({float(cx+nx*r),float(y),float(cz+nz*r),float(slope*nx),float(slope*nz),
                        float(-radial*nx-swirl*nz),float(-radial*nz+swirl*nx),float(h),air,energy,funnel ? float(q) : 0.f});
                }
                for (int i=0;i<count;++i) {
                    const int j=(i+1)%count;
                    tri(prev[i],prev[j],curr[i]);
                    if (!center) tri(curr[i],prev[j],curr[j]);
                }
                prev.swap(curr);
            }
            if (funnel) mesh.eyes.push_back(std::move(prev));
        }
        mesh.shaft_triangles=int((mesh.indices.size()-before)/3);
    }

    double level(int k) const { return s.bed_y[k]+s.depth_m[k]; }

    float gradient(int k,int stride,int coord) const {
        const int a=coord>0 && wet[k-stride] ? k-stride : k;
        const int b=coord<n-1 && wet[k+stride] ? k+stride : k;
        return a==b ? 0.f : float((level(b)-level(a))/(a!=k && b!=k ? 2.*dx : dx));
    }

    int32_t vertex(double x,double z,int k) {
        const auto id=int32_t(mesh.vertices.size());
        mesh.vertices.push_back({float(x),float(level(k)-mesh.base_y),float(z),
            gradient(k,1,k%n),gradient(k,n,k/n),float(s.vx_m_s[k]),float(s.vz_m_s[k]),float(s.depth_m[k]),
            s.air_fraction.empty()?0.f:s.air_fraction[k],s.turbulence.empty()?0.f:s.turbulence[k]});
        return id;
    }

    int32_t corner(int i,int j) {
        auto &id=lookup[j*(n+1)+i];
        if (id>=0) return id;
        const int k=cell(i,j);
        if (world_grid) {
            if (!s.land[k]) return -1;
            return id=vertex((i+.5)*dx,(j+.5)*dx,k);
        }
        // 共角的任一侧通向岛外时，角点本身未必在陆上。落到确实采过的陆格心，
        // 不沿矩形 LOD 边伸入空中。干岸和岛外必须分开处理。
        const bool rim=!s.land[k] || (i && !s.land[cell(i-1,j)]) || (j && !s.land[cell(i,j-1)]) ||
                       (i && j && !s.land[cell(i-1,j-1)]);
        if (wet[k]) {
            const bool center=rim || (!anchor.empty() && anchor[k]) || shore_center(i,j);
            return id=center ? vertex((k%n+.5)*dx,(k/n+.5)*dx,k) : vertex(i*dx,j*dx,k);
        }
        // 干侧顶点收至岸缘，深度渐隐到零。陡岸、坝顶的干格不得把水面拉上岸。
        // 最远只看相接的 8 m 绘制单元，不从远处另一片水体借水位。
        int nearest=-1, distance=100;
        for (int y=std::max(0,j-4);y<std::min(n,j+4);++y)
            for (int x=std::max(0,i-4);x<std::min(n,i+4);++x) {
                const int d=(x-i)*(x-i)+(y-j)*(y-j);
                if (wet[y*n+x] && d<distance) { nearest=y*n+x; distance=d; }
            }
        if (!s.land[k] && nearest<0) return -1;
        // 临空紧邻的湿边与离床水流共用格心和整根水柱，远空角仍按干边收口。
        if (!s.land[k] && distance<=2)
            return id=vertex((nearest%n+.5)*dx,(nearest/n+.5)*dx,nearest);
        const int land=s.land[k] ? k : nearest;
        const double x=rim ? (land%n+.5)*dx : i*dx;
        const double z=rim ? (land/n+.5)*dx : j*dx;
        if (nearest<0) return -1;
        const double y=level(nearest);
        id=int32_t(mesh.vertices.size());
        mesh.vertices.push_back({float(x),float(y-mesh.base_y),float(z),0,0,0,0,0});
        return id;
    }

    void tri(int32_t a,int32_t b,int32_t c) {
        if (a<0 || b<0 || c<0) return;
        const auto &u=mesh.vertices[a],&v=mesh.vertices[b],&w=mesh.vertices[c];
        if (std::max({u.depth,v.depth,w.depth})<float(render_wet_depth_m)) return;
        const auto finite=[](const DynamicWaterVertex &p) {
            return std::isfinite(p.x+p.y+p.z+p.gx+p.gz+p.vx+p.vz+p.depth+p.aeration+p.turbulence+p.well);
        };
        if (!finite(u) || !finite(v) || !finite(w)) return;
        const double area=double(v.x-u.x)*(w.z-u.z)-double(v.z-u.z)*(w.x-u.x);
        if (!(area>0.)) return;
        mesh.indices.push_back(a);
        mesh.indices.push_back(b);
        mesh.indices.push_back(c);
    }

    // 高程样本位于格心。仅将切岸带及其共用的湿角对齐到样本位置，
    // 全湿区仍沿原来的 2:1 格边取点。跨边只计算一次，邻格沿用同一索引。
    std::map<std::pair<int,int>,int> shore;
    bool shore_center(int i,int j) const {
        if (i<=0 || j<=0 || i>=n-1 || j>=n-1) return false;
        for (int z=j-1;z<=j+1;++z) for (int x=i-1;x<=i+1;++x)
            if (!wet[z*n+x] && s.land[z*n+x]) return true;
        return false;
    }

    int shore_point(int u,int v) {
        if (!wet[u]) std::swap(u,v);
        const auto pair=std::make_pair(u,v);
        auto it=shore.find(pair);
        if (it!=shore.end()) return it->second;
        // 陡岸沿实床与湿侧自由面求交，绝不钳制交点再反推高度。
        // 低干床尚未接受水柱，波前只延展到本湿控制体的面，厚度收敛到零。
        const double rise=s.bed_y[v]-s.bed_y[u];
        const bool film=rise>0. && rise<s.depth_m[u] && s.depth_m[u]-rise<=render_wet_depth_m;
        const double t=rise>=s.depth_m[u]?s.depth_m[u]/rise:film?1.:.5;
        const double bed=film?s.bed_y[v]:level(u);
        const double x=(u%n+.5+t*(v%n-u%n))*dx;
        const double z=(u/n+.5+t*(v/n-u/n))*dx;
        const double speed=1.-t;
        const int id=int(mesh.vertices.size());
        mesh.vertices.push_back({float(x),float(bed-mesh.base_y),float(z),0,0,
                float(s.vx_m_s[u]*speed),float(s.vz_m_s[u]*speed),0});
        shore.emplace(pair,id);
        return id;
    }

    // 床阶和刚改地形成的涌波在格心之间可能没有连续水柱。此时按控制体
    // 重建四个半格，贴床面止于公共面。只让两边确有重叠的水柱共用水头。
    bool front(int i,int j) {
        const int k=j*n+i;
        const int v[]={k,k+1,k+n+1,k+n};
        double low=1.e30,high=-1.e30,floor=1.e30,crest=-1.e30,thin=1.e30;
        for (int a:v) {
            if (!s.land[a]) return false;
            floor=std::min(floor,s.bed_y[a]);
            crest=std::max(crest,s.bed_y[a]);
            if (!wet[a]) continue;
            thin=std::min(thin,s.depth_m[a]);
            low=std::min(low,level(a));high=std::max(high,level(a));
        }
        // 等水头连续湿槽完全沿实床截岸，坡度本身不是断开的水舌。
        const bool step=std::any_of(v,v+4,[&](int a){return !wet[a] && s.bed_y[a]<high-.5;});
        if (high-low<=.5*dx && (thin>=.24 || crest-floor<=.5 || (!step && high-low<=render_wet_depth_m)))
            return false;
        for (int a=0;a<4;++a) if (wet[v[a]]) {
            const int u=v[a];
            const int id=corner(u%n,u/n);
            const auto face=[&](int b) {
                if (!wet[b]) return shore_point(u,b);
                const double x=.5*(u%n+b%n+1)*dx,z=.5*(u/n+b/n+1)*dx;
                const double sill=std::max(s.bed_y[u],s.bed_y[b]);
                const bool attached=sill+render_wet_depth_m<std::min(level(u),level(b)) &&
                    std::abs(level(u)-level(b))<=.5*dx && thin>=.24;
                // 读回水柱以半开格为准。共面点和中心点必须使用实际持有格的
                // 全部属性，不可把两格均值伪装成另一根真实水柱。
                const int pt=vertex(x,z,attached?std::max(u,b):u);
                if (!attached) mesh.vertices[pt].depth=0.f;
                return pt;
            };
            const int b=face(v[(a+1)%4]),d=face(v[(a+3)%4]);
            const auto &q=mesh.vertices[b],&r=mesh.vertices[d];
            const double x=q.x+r.x-mesh.vertices[id].x,z=q.z+r.z-mesh.vertices[id].z;
            const int owner=int(z/dx)*n+int(x/dx);
            const bool continuous=q.depth>0 && r.depth>0 && wet[owner] &&
                std::max({level(owner),level(u),mesh.base_y+q.y,mesh.base_y+r.y})-
                std::min({level(owner),level(u),mesh.base_y+q.y,mesh.base_y+r.y})<=.5*dx;
            const int center=vertex(x,z,continuous?owner:u);
            if (!continuous) mesh.vertices[center].depth=0.f;
            tri(id,b,center);
            tri(id,center,d);
        }
        return true;
    }

    bool clip_land(int i,int j,int step=1) {
        const int k=j*n+i;
        const int v[]={k,k+step,k+(n+1)*step,k+n*step};
        int count=0;
        double ref=0.;
        for (int a:v) {
            if (!s.land[a]) {
                if (!world_grid) return false;
                // 空列的外排面由离床幕接管。只连接实际存在的三个相邻湿格心。
                int ids[4],used=0;
                for (int k0:v) if (wet[k0]) ids[used++]=corner(k0%n,k0/n);
                if (used==3) tri(ids[0],ids[1],ids[2]);
                return true;
            }
            if (wet[a]) { ++count; ref+=level(a); }
        }
        if (!count) return true;
        if (count==4) return false;
        ref/=count;
        double sum=0.;
        for (int a:v) sum+=wet[a] ? s.depth_m[a] : std::min(0.,ref-s.bed_y[a]);
        const bool split=count==2 && wet[v[0]]==wet[v[2]] && sum<0.;
        int ids[6],size=0;
        for (int a=0;a<4;++a) {
            const int u=v[a],b=v[(a+1)%4];
            if (wet[u]) {
                const int id=corner(u%n,u/n);
                if (split) tri(id,shore_point(u,b),shore_point(u,v[(a+3)%4]));
                else ids[size++]=id;
            }
            if (!split && wet[u]!=wet[b]) ids[size++]=shore_point(u,b);
        }
        // 从湿角扇出，避免两条切岸边构成零水深耳片。
        if (size && mesh.vertices[ids[0]].depth==0.f) std::rotate(ids,ids+1,ids+size);
        for (int a=2;a<size;++a) tri(ids[0],ids[a-1],ids[a]);
        return true;
    }

    void seam(int a,int b,int c,int u,int v) {
        if (wet[u]!=wet[v]) {
            const auto it=shore.find(wet[u] ? std::make_pair(u,v) : std::make_pair(v,u));
            if (it!=shore.end()) {
                tri(a,it->second,c); tri(it->second,b,c);
                return;
            }
        }
        tri(a,b,c);
    }

    // 粗格包含天窗时只在当地细化。相邻粗格沿同一边插入 2 m 格点，避免 T 接头。
    bool touches(int i,int j,int step) const {
        if (hole.empty() || i<0 || j<0 || i+step>=n || j+step>=n) return false;
        for (int z=j;z<=j+step;++z) for (int x=i;x<=i+step;++x)
            if (hole[z*n+x] || (step>1 && anchor[z*n+x])) return true;
        return false;
    }

    bool shaft_tile(int i,int j,int step,int side) {
        if (touches(i,j,step)) {
            if (step>1) {
                for (int z=j;z<j+step;++z) for (int x=i;x<i+step;++x) tile(x,z,1,0,0,0,0);
            } else {
                int ids[4],count=0;
                for (int k:{j*n+i,j*n+i+1,(j+1)*n+i+1,(j+1)*n+i})
                    if (s.land[k]) ids[count++]=corner(k%n,k/n);
                if (count==3) tri(ids[0],ids[1],ids[2]);
            }
            return true;
        }
        if (step==1) return false;
        const int x[]={i,i+step,i+step,i},z[]={j,j,j+step,j+step};
        const bool refine[]={touches(i,j-step,step),touches(i+step,j,step),
                             touches(i,j+step,step),touches(i-step,j,step)};
        if (std::none_of(refine,refine+4,[](bool r){return r;})) return false;
        const int center=corner(i+step/2,j+step/2);
        for (int a=0;a<4;++a) {
            const int b=(a+1)%4,parts=refine[a] ? step : a==side ? 2 : 1;
            int last=corner(x[a],z[a]);
            for (int r=1;r<=parts;++r) {
                const int id=corner(x[a]+(x[b]-x[a])*r/parts,z[a]+(z[b]-z[a])*r/parts);
                tri(last,id,center);
                last=id;
            }
        }
        return true;
    }

    void tile(int i,int j,int step,int ix0,int iz0,int ix1,int iz1) {
        int water=-1;
        for (int y=j;y<j+step && water<0;++y) for (int x=i;x<i+step;++x)
            if (wet[y*n+x]) {water=y*n+x;break;}
        int side=-1;
        if (ix1>ix0) {
            if (i>=ix0 && i<ix1 && j==iz1) side=0;
            if (j>=iz0 && j<iz1 && i+step==ix0) side=1;
            if (i>=ix0 && i<ix1 && j+step==iz0) side=2;
            if (j>=iz0 && j<iz1 && i==ix1) side=3;
        }
        // 沿东、南半开边界至多借相邻一格。过渡边中点也参与岸缘判定。
        const int mx=i+(side==1 ? step : side==3 ? 0 : step/2);
        const int mz=j+(side==0 ? 0 : side==2 ? step : step/2);
        if (water<0 && !wet[cell(i+step,j)] && !wet[cell(i,j+step)] && !wet[cell(i+step,j+step)] &&
                (side<0 || !wet[cell(mx,mz)])) return;
        // 孔内纯空的格不能为邻格细分而借用别处的湿格心。
        if (!hole.empty() && shaft_tile(i,j,step,side)) return;
        if (step==1 && (front(i,j) || clip_land(i,j))) return;
        // 从上向下看，西北、东北、东南、西南是 Godot 的顺时针正面。
        const int32_t p[]={corner(i,j),corner(i+step,j),corner(i+step,j+step),corner(i,j+step)};
        const int32_t mid=side<0 ? -1 : corner(mx,mz);
        if (water>=0 && std::all_of(p,p+4,[&](int k){return k<0 || mesh.vertices[k].depth==0;}) &&
                (mid<0 || mesh.vertices[mid].depth==0)) {
            // 窄水带藏在粗格内部，四角全干时保留一个真实湿格心，避免整片被透明度剔掉。
            const int center=vertex((water%n+0.5)*dx,(water/n+0.5)*dx,water);
            for (int a=0;a<4;++a) {
                const int b=(a+1)%4;
                if (a==side) {tri(p[a],mid,center); tri(mid,p[b],center);}
                else tri(p[a],p[b],center);
            }
        } else if (side<0) {
            if (step>1 && wet[cell(i+step,j)]==wet[cell(i,j+step)] && wet[cell(i,j)]!=wet[cell(i+step,j+step)]) {
                tri(p[0],p[1],p[3]); tri(p[1],p[2],p[3]);
            } else {
                tri(p[0],p[1],p[2]); tri(p[0],p[2],p[3]);
            }
        } else {
            const int a=p[side], b=p[(side+1)%4], c=p[(side+2)%4], d=p[(side+3)%4];
            const int cells[]={cell(i,j),cell(i+step,j),cell(i+step,j+step),cell(i,j+step)};
            seam(a,mid,d,cells[side],cell(mx,mz));
            seam(mid,b,c,cell(mx,mz),cells[(side+1)%4]);
            tri(mid,c,d);
        }
    }

    // 先求叶块，再统一处理边上的全部分割点，邻块可以有不同深度。
    // 湿岸交点按无向格边复用；孔、出口以及无支撑边不借用粗格近似。
    struct Leaf { int i,j,size; bool mixed; };
    std::vector<Leaf> leaves;
    std::vector<uint8_t> cuts;
    double eye_x=0,eye_z=0;

    void partition(int i,int j,int size,int pass) {
        const double x=(i+.5*size+.5)*dx,z=(j+.5*size+.5)*dx;
        if (std::hypot(x-n,z-n)>400.+1.5*size) return;
        bool any=false,all=true,edge=false,air=false;
        double high=-1.e30,low=1.e30,bed_low=1.e30,thin=1.e30;
        for (int v=j;v<=j+size;++v) for (int u=i;u<=i+size;++u) {
            const int k=v*n+u;
            any|=bool(wet[k]);all&=bool(wet[k]);
            air|=!s.land[k];
            edge|=bool(anchor[k] || hole[k]);
            if (s.land[k]) bed_low=std::min(bed_low,s.bed_y[k]);
            if (wet[k]) {
                high=std::max(high,level(k));low=std::min(low,level(k));
                thin=std::min(thin,s.depth_m[k]);
            }
        }
        if (!any) return;
        const double distance=std::hypot(x-eye_x,z-eye_z);
        const double factor=1./(1.+pass*.5);
        const int detail=distance<48*factor ? 1 : distance<108*factor ? 2 : distance<220*factor ? 4 : 8;
        const int bank=pass<2 || distance<144. ? 1 : pass==2 ? 2 : 4;
        // 粗叶的四角不足以描述中间的陡岸或窄槽，先细分再求交。
        const bool narrow=(!all || thin<.24) && high-bed_low>.5;
        if (size>1 && (size>detail || edge || air || narrow || high-low>dx*.5 || (!all && size>bank))) {
            const int h=size/2;
            partition(i,j,h,pass); partition(i+h,j,h,pass);
            partition(i,j+h,h,pass); partition(i+h,j+h,h,pass);
            return;
        }
        leaves.push_back({i,j,size,!all});
        for (int k:{j*n+i,j*n+i+size,(j+size)*n+i,(j+size)*n+i+size}) cuts[k]=1;
    }

    void leaf(Leaf l) {
        const int i=l.i,j=l.j,size=l.size;
        if (size==1 && front(i,j)) return;
        if (l.mixed) {
            clip_land(i,j,size);
            return;
        }
        const int x[]={i,i+size,i+size,i},z[]={j,j,j+size,j+size};
        int ids[32],count=0;
        for (int a=0;a<4;++a) {
            const int b=(a+1)%4;
            for (int r=0;r<size;++r) {
                const int u=x[a]+(x[b]-x[a])*r/size,v=z[a]+(z[b]-z[a])*r/size;
                if (cuts[v*n+u] && wet[v*n+u]) ids[count++]=corner(u,v);
            }
        }
        if (count==3) tri(ids[0],ids[1],ids[2]);
        if (count==4) {
            tri(ids[0],ids[1],ids[2]);tri(ids[0],ids[2],ids[3]);
        }
        if (count>4) {
            if (!wet[(j+size/2)*n+i+size/2]) return;
            const int mid=corner(i+size/2,j+size/2);
            for (int k=0;k<count;++k) tri(ids[k],ids[(k+1)%count],mid);
        }
    }

    void ring(int index,int bx0,int bz0,int bx1,int bz1,int ix0,int iz0,int ix1,int iz1,int step) {
        const size_t before=mesh.indices.size();
        for (int j=bz0;j<bz1;j+=step) for (int i=bx0;i<bx1;i+=step) {
            if (ix1>ix0 && i>=ix0 && i<ix1 && j>=iz0 && j<iz1) continue;
            tile(i,j,step,ix0,iz0,ix1,iz1);
        }
        mesh.triangles[index]=int((mesh.indices.size()-before)/3);
    }
};
} // namespace

DynamicWaterMesh build_dynamic_water_mesh(const DynamicWaterSnapshot &s,double focus_x,double focus_z) {
    if (!complete(s)) return {};
    Builder b(s);
    if (std::find(b.wet.begin(),b.wet.end(),uint8_t(1))!=b.wet.end()) {
        int r1x0=64,r1z0=64,r0x0=96,r0z0=96;
        if (std::isfinite(focus_x+focus_z)) {
            // 中圈按 8 m（4 格）对齐，细圈按 4 m（2 格）对齐，并始终保留外圈至少一格用于严格 2:1 封边。
            const double fx=(focus_x-s.grid.west_m)/dx;
            const double fz=(focus_z-s.grid.north_m)/dx;
            r1x0=std::clamp(int(std::llround((fx-64.)/4.))*4,4,124);
            r1z0=std::clamp(int(std::llround((fz-64.)/4.))*4,4,124);
            r0x0=std::clamp(int(std::llround((fx-32.)/2.))*2,r1x0+2,r1x0+62);
            r0z0=std::clamp(int(std::llround((fz-32.)/2.))*2,r1z0+2,r1z0+62);
        }
        b.locate_shafts();
        b.mesh.vertices.reserve(11000);
        b.mesh.indices.reserve(20736*3);
        // 密集鞍点可能使一个格从两面变为四面。优先缩中圈，仍超限才缩细圈，
        // 始终用完整的 2:1 接缝覆盖 512 m，不能截掉索引尾部留下方洞。
        for (int size:{128,80,64,32}) {
            const int fine=size>=80 ? 64 : size/2;
            const int ix=r0x0+(64-fine)/2,iz=r0z0+(64-fine)/2;
            const auto middle=[&](int x,int mid) {
                const int first=std::max(4,(x+fine-size+5)/4*4);
                const int last=std::min(n-size-4,(x-2)/4*4);
                return std::clamp(mid+(128-size)/2,first,last);
            };
            const int mx=middle(ix,r1x0),mz=middle(iz,r1z0);
            if (size<128) {
                std::fill(b.lookup.begin(),b.lookup.end(),-1);
                b.mesh.indices.clear(); b.mesh.vertices.clear();
                b.shore.clear(); b.mesh.eyes.clear(); b.mesh.mouths.clear();
            }
            b.ring(0,ix,iz,ix+fine,iz+fine,0,0,0,0,1);
            b.ring(1,mx,mz,mx+size,mz+size,ix,iz,ix+fine,iz+fine,2);
            b.ring(2,0,0,n,n,mx,mz,mx+size,mz+size,4);
            b.shaft_surfaces();
            if (b.mesh.indices.size()/3<=(s.macro.state ? 21600 : 25000)) break;
        }
    }
    return std::move(b.mesh);
}

DynamicWaterMesh build_water_field_mesh(const DynamicWaterSnapshot &s,int margin,
        double focus_x,double focus_z,int near_limit,int outer_limit) {
    const int size=s.grid.columns;
    if (size!=256+2*margin || size!=s.grid.rows || s.grid.cell_m!=dx ||
        size_t(size)*size!=s.depth_m.size() || s.bed_y.size()!=s.depth_m.size() ||
        s.land.size()!=s.depth_m.size() || s.vx_m_s.size()!=s.depth_m.size() || s.vz_m_s.size()!=s.depth_m.size())
        throw std::invalid_argument("incomplete water render field");
    Builder b(s);
    b.world_grid=true;
    b.mesh.base_y=std::round(s.bed_y[b.cell(b.n/2,b.n/2)]);
    const auto eye=[&](double coordinate) {
        return std::isfinite(coordinate) ? std::clamp(coordinate,double(b.n-168),double(b.n+168)) : double(b.n);
    };
    b.eye_x=eye(focus_x-b.mesh.west_m);b.eye_z=eye(focus_z-b.mesh.north_m);
    b.locate_shafts();
    b.cuts.resize(b.wet.size());
    b.mesh.vertices.reserve(13000);b.mesh.indices.reserve(72000);
    const float lo=float(margin*dx),hi=float((b.n-margin)*dx);
    for (int pass=0;pass<=3;++pass) {
        b.leaves.clear();b.shore.clear();
        b.mesh.vertices.clear();b.mesh.indices.clear();b.mesh.mouths.clear();b.mesh.eyes.clear();
        std::fill(b.cuts.begin(),b.cuts.end(),uint8_t(0));
        std::fill(b.lookup.begin(),b.lookup.end(),-1);
        for (int j=0;j+8<b.n;j+=8) for (int i=0;i+8<b.n;i+=8) b.partition(i,j,8,pass);
        for (auto l:b.leaves) b.leaf(l);
        b.shaft_surfaces();
        int inner=0,outer=0;
        for (size_t i=0;i<b.mesh.indices.size();i+=3) {
            bool inside=true;
            for (int j=0;j<3;++j) {
                const auto &p=b.mesh.vertices[b.mesh.indices[i+j]];
                inside&=p.x>=lo && p.z>=lo && p.x<hi && p.z<hi;
            }
            ++(inside ? inner:outer);
        }
        if (inner<=near_limit && outer<=outer_limit) break;
    }
    for (auto &p:b.mesh.vertices) {p.x-=lo;p.z-=lo;}
    b.mesh.west_m+=lo; b.mesh.north_m+=lo;
    return std::move(b.mesh);
}

DynamicDamMesh build_dynamic_dam_mesh(const DynamicWaterSnapshot &s, const WaterWorks &works, double base_y) {
    DynamicDamMesh mesh;
    if (!complete(s) || s.natural_bed_y.size()!=n*n) return mesh;
    for (const auto &item:works.dams) {
        const auto &d=item.second;
        const double u=std::cos(d.yaw_rad),v=std::sin(d.yaw_rad);
        const double x=d.x-s.grid.west_m, z=d.z-s.grid.north_m;
        const double end=d.length_m*0.5, gate=d.gate_width_m*0.5, half=d.thickness_m*0.5;
        // 每段的基础埋到覆盖格中的最低原床。中闸按实际闸口中心的原床和 B2 底槛升降。
        const auto segment=[&](double lo,double hi,bool is_gate) {
            if (hi<=lo) return;
            const auto column=[](double a) { return int(std::clamp(a/dx,0.,double(n-1))); };
            const double ax=x+u*lo,bx=x+u*hi,az=z+v*lo,bz=z+v*hi;
            double bottom=std::numeric_limits<double>::infinity();
            int center=-1;
            double closest=std::numeric_limits<double>::infinity();
            for (int j=column(std::min(az,bz)-half);j<=column(std::max(az,bz)+half);++j)
                for (int i=column(std::min(ax,bx)-half);i<=column(std::max(ax,bx)+half);++i) {
                    const double a=(i+0.5)*dx-x,b=(j+0.5)*dx-z;
                    const double along=a*u+b*v,across=b*u-a*v;
                    if (!s.land[j*n+i] || along<lo || along>=hi || across < -half || across>=half) continue;
                    bottom=std::min(bottom,s.natural_bed_y[j*n+i]);
                    if (a*a+b*b<closest) { closest=a*a+b*b; center=j*n+i; }
                }
            if (center<0) return;
            const int k=s.index_at(d.x,d.z);
            const double native=s.natural_bed_y[k>=0 && s.land[k] ? k : center];
            const double top=is_gate ? d.gate_height(native) : d.crest_y_m;
            if (top<=bottom || (is_gate && d.gate_open==1. && !d.gate_sill_y_m)) return;
            const double along[]={lo,hi,hi,lo},across[]={-half,-half,half,half};
            const auto point=[&](int i,double y,double nx,double ny,double nz) {
                return DamVertex{float(x+along[i]*u-across[i]*v),float(y-base_y),float(z+along[i]*v+across[i]*u),
                                 float(nx),float(ny),float(nz)};
            };
            const auto quad=[&](DamVertex a,DamVertex b,DamVertex c,DamVertex e) {
                const int32_t k0=int32_t(mesh.vertices.size());
                mesh.vertices.insert(mesh.vertices.end(),{a,b,c,e});
                mesh.indices.insert(mesh.indices.end(),{k0,k0+1,k0+2,k0,k0+2,k0+3});
            };
            quad(point(0,top,0,1,0),point(1,top,0,1,0),point(2,top,0,1,0),point(3,top,0,1,0));
            const double nx[]={v,u,-v,-u},nz[]={-u,v,u,-v};
            for (int a=0;a<4;++a) {
                const int b=(a+1)%4;
                quad(point(b,top,nx[a],0,nz[a]),point(a,top,nx[a],0,nz[a]),
                     point(a,bottom,nx[a],0,nz[a]),point(b,bottom,nx[a],0,nz[a]));
            }
        };
        if (gate==0.) segment(-end,end,false);
        else {
            segment(-end,-gate,false);
            segment(gate,end,false);
            segment(-gate,gate,true);
        }
    }
    return mesh;
}
} // namespace swe
