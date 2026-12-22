#include "dynamic_water_mesh.h"

#include "dynamic_water_runtime.h"
#include "island_body_view.h"

#include <algorithm>
#include <cmath>
#include <cstring>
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

} // namespace

std::vector<HoleRing> hole_rings(const std::vector<int> &cells,int width) {
    std::set<int> mask(cells.begin(),cells.end());
    using Point=std::pair<int,int>;
    std::multimap<Point,HoleRing::Edge> edges;
    for (int k:mask) {
        const int i=k%width,j=k/width;
        const auto add=[&](int x,int z,int tx,int tz,int a) {
            if (!mask.count(a)) edges.emplace(Point{x,z},HoleRing::Edge{x,z,tx,tz,a});
        };
        add(i,j,1,0,j?k-width:-1);
        add(i+1,j,0,1,i+1<width?k+1:-1);
        add(i+1,j+1,-1,0,j+1<width?k+width:-1);
        add(i,j+1,0,-1,i?k-1:-1);
    }
    std::vector<HoleRing> result;
    while (!edges.empty()) {
        auto &loop=result.emplace_back();
        const Point start=edges.begin()->first;
        auto it=edges.begin();
        for (;;) {
            const auto e=it->second;
            loop.edges.push_back(e);
            loop.twice_area+=e.x*e.tz-e.z*e.tx;
            edges.erase(it);
            const Point next{e.x+e.tx,e.z+e.tz};
            if (next==start) break;
            auto [first,last]=edges.equal_range(next);
            if (first==last) throw std::logic_error("open shaft boundary");
            it=first;
            // 两格只在角点相触时各自向右拐，不能把两圈串成自交八字。
            for (;first!=last;++first)
                if (e.tx*first->second.tz-e.tz*first->second.tx>0) it=first;
        }
    }
    return result;
}

static HydraulicFace cell_face(const DynamicWaterSnapshot &s,int a,int b) {
    using F=HydraulicFace;
    if (a<0 || b<0 || a>=int(s.land.size()) || b>=int(s.land.size())) return F::MissingData;
    if (!s.land[a] || !s.land[b]) {
        if (!s.land[a]) std::swap(a,b);
        for (const auto &shaft:s.drain_shafts) for (const auto &p:shaft.polygon)
            if (s.index_at(p.x,p.z)==a && s.index_at(p.x+dx*p.nx,p.z+dx*p.nz)==b) return F::ShaftOpening;
        return std::isfinite(s.bed_y[b])?F::Unsupported:F::MissingData;
    }
    if (!std::isfinite(s.bed_y[a]+s.bed_y[b])) return F::MissingData;
    if (b<a) std::swap(a,b);
    const auto &mask=s.shore.barrier;
    if (!mask.empty()) {
        const int side=b==a+1?1:4;
        if ((mask[a]&(side*2)) || (mask[b]&side)) {
            const bool crest=mask[a]==15 || mask[b]==15;
            if (crest && std::min(s.bed_y[a]+s.depth_m[a],s.bed_y[b]+s.depth_m[b])>
                    std::max(s.bed_y[a],s.bed_y[b]) && std::min(s.depth_m[a],s.depth_m[b])>=render_wet_depth_m)
                return F::Overtopping;
            return F::SolidBarrier;
        }
    }
    if (std::min(s.depth_m[a],s.depth_m[b])<render_wet_depth_m) return F::DryShore;
    return F::Connected;
}

// 不能把亚格等效槽的埋深当作地表的可见水深。共边上的真实隆起
// 与剖分时的线性自由面作同一过零判定，阻水时两侧各自求交。
template<class Sample>
static HydraulicFace classify(const DynamicWaterSnapshot &s,int a,int b,const Sample &ground) {
    const auto f=cell_face(s,a,b);
    if (f!=HydraulicFace::Connected || !s.macro.solid_bed()) return f;
    const int n=s.grid.columns;
    const double x=dx*(a%n+.5),z=dx*(a/n+.5);
    const double u=dx*(b%n+.5),v=dx*(b/n+.5);
    const double h=s.bed_y[a]+s.depth_m[a],q=s.bed_y[b]+s.depth_m[b];
    if (ground(x,z)>=h || ground(u,v)>=q) return HydraulicFace::DryShore;
    const double sill=ground((x+u)*.5,(z+v)*.5);
    if (std::max(s.bed_y[a],s.bed_y[b])>=std::min(h,q)) {
        const double px=(x+u)*.5,pz=(z+v)*.5;
        const double left=ground(std::nextafter(float(px),float(x)),std::nextafter(float(pz),float(z)));
        const double right=ground(std::nextafter(float(px),float(u)),std::nextafter(float(pz),float(v)));
        if (std::abs(left-right)>render_wet_depth_m && std::max(left,right)>=std::min(h,q))
            return HydraulicFace::SolidBarrier;
    }
    if (!std::isfinite(sill)) return HydraulicFace::Unsupported;
    return sill>=(h+q)*.5 ? HydraulicFace::SolidBarrier : f;
}

HydraulicFace hydraulic_face(const DynamicWaterSnapshot &s,int a,int b) {
    return classify(s,a,b,[&](double x,double z) {
        const auto bed=s.macro.solid_bed()->sample(s.grid.west_m+x,s.grid.north_m+z);
        return bed.holds_water()?bed.bed_y:-std::numeric_limits<double>::infinity();
    });
}

namespace {
bool connected(HydraulicFace face) {
    return face==HydraulicFace::Connected || face==HydraulicFace::Overtopping;
}

struct Builder {
    const int n;
    int cell(int i,int j) const {return std::min(j,n-1)*n+std::min(i,n-1);}
    bool world_grid=false,full_extent=false,wet_extent=false;
    const DynamicWaterSnapshot &s;
    DynamicWaterMesh mesh;
    std::vector<int32_t> lookup;
    std::vector<uint8_t> wet;

    SolidSamples *samples=nullptr;
    const SolidSamples *prior=nullptr;
    const DynamicBedSampler *solid=nullptr;
    std::vector<uint8_t> step;

    double ground(double x,double z) const {
        const float coords[]={float(x),float(z)};
        uint64_t bits;
        std::memcpy(&bits,coords,sizeof(bits));
        if (samples) {
            const auto it=samples->find(bits);
            if (it!=samples->end()) return it->second;
            if (prior) {
                const auto last=prior->find(bits);
                if (last!=prior->end()) return samples->emplace(bits,last->second).first->second;
            }
        }
        const auto bed=solid->sample(mesh.west_m+coords[0],mesh.north_m+coords[1]);
        const double y=bed.holds_water()?bed.bed_y:-std::numeric_limits<double>::infinity();
        if (samples) samples->emplace(bits,y);
        return y;
    }

    explicit Builder(const DynamicWaterSnapshot &frame)
        :n(frame.grid.columns),s(frame),lookup((n+1)*(n+1),-1),wet(n*n) {
        mesh.west_m=s.grid.west_m;
        mesh.north_m=s.grid.north_m;
        // 整米原点可由 Godot 的单精度节点平移精确表达。抬坝、停钟不改变它。
        const auto &bed=s.natural_bed_y.size()==n*n ? s.natural_bed_y : s.bed_y;
        mesh.base_y=std::round(bed[cell(128,128)]);
        for (int k=0;k<n*n;++k)
            wet[k]=s.land[k] && s.depth_m[k]>=render_wet_depth_m && std::isfinite(s.bed_y[k]);
    }

    struct Opening {
        const DrainShaftState *state;
        std::vector<int> cells;
        std::vector<HoleRing> loops;
        std::map<int,int> points;
    };
    std::vector<Opening> openings;
    std::vector<uint8_t> hole,anchor;
    std::map<int,int> lips;
    int key(int x,int z) const {return z*(n+1)+x;}

    void locate_shafts() {
        hole.assign(n*n,0);
        anchor.assign(n*n,0);
        if (world_grid) for (const auto &o:s.macro.rim_outlets()) if (o.flow_m3s>0.) {
            const int k=s.index_at(o.x-o.nx,o.z-o.nz);
            if (k>=0 && wet[k]) anchor[k]=1;
        }
        for (const auto &fall:s.waterfalls.falls) for (const auto &p:fall.lip) {
            const int k=s.index_at(p.x,p.z);
            if (k>=0 && wet[k]) anchor[k]=1;
        }
        for (const auto &d:s.drain_shafts) {
            // 物理孔周只用来确定种子和缺页边界。按实格行扫描，不把外海、干岸或内岛吞进孔。
            Opening op{&d};
            std::map<int,std::vector<int>> rows;
            for (const auto *edges:{&d.polygon,&d.open_edges}) for (const auto &p:*edges) if (p.nx) {
                const int z=int(std::floor((p.z-mesh.north_m)/dx));
                if (z>=0 && z<n) rows[z].push_back(int(std::llround((p.x+p.nx-mesh.west_m)/dx)));
            }
            for (auto &[z,x]:rows) {
                std::sort(x.begin(),x.end());
                for (size_t i=1;i<x.size();i+=2) for (int u=std::max(0,x[i-1]);u<std::min(x[i],n);++u) {
                    const int k=z*n+u;
                    if (!s.land[k]) {op.cells.push_back(k);hole[k]=1;}
                }
            }
            if (d.polygon.empty()) {
                for (const auto &p:d.wet_rim) {
                    const int k=s.index_at(p.x+dx*p.nx,p.z+dx*p.nz);
                    if (k>=0 && !s.land[k] && !hole[k]) {op.cells.push_back(k);hole[k]=1;}
                }
                for (size_t i=0;i<op.cells.size();++i) {
                    const int k=op.cells[i];
                    for (int b:{k-n,k+n,k-1,k+1})
                        if (b>=0 && b<n*n && std::abs(b%n-k%n)<=1 && !s.land[b] && !hole[b] && std::isfinite(s.bed_y[b])) {
                            hole[b]=1;op.cells.push_back(b);
                        }
                }
            }
            if (op.cells.empty()) continue;
            op.loops=hole_rings(op.cells,n);
            for (auto &ring:op.loops) for (auto &e:ring.edges) if (e.bank>=0) anchor[e.bank]=1;
            // 捕捉区独立于岩孔和相机 LOD。沿用共格采样以保留真实水位、内岛和湿岸。
            if (d.regime!=DrainRegime::FreeFallShaft) {
                const double x=d.x-mesh.west_m,z=d.z-mesh.north_m,r=d.capture_radius()+dx;
                for (int j=std::max(0,int((z-r)/dx));j<std::min(n,int((z+r)/dx)+1);++j)
                    for (int i=std::max(0,int((x-r)/dx));i<std::min(n,int((x+r)/dx)+1);++i)
                        if (std::hypot((i+.5)*dx-x,(j+.5)*dx-z)<r) anchor[j*n+i]=1;
            }
            openings.push_back(std::move(op));
        }
    }

    // 孤立浅柱只有在下坡侧没有围床、没有通水邻格且不属于真实出口时才失去支撑。
    // 保留凹地积水、窄槽和对角转弯，不借下一根低干柱的面积把水画到空中。
    void supported_shore() {
        for (int k=0;k<n*n;++k) {
            if (!wet[k] || anchor[k] || s.depth_m[k]>=.24) continue;
            bool flow=false,drop=false;
            for (int j:{k-1,k+1,k-n,k+n}) {
                if (j<0 || j>=n*n || std::abs(k%n-j%n)>1) continue;
                if (wet[j] && connected(cell_face(s,k,j))) {flow=true;break;}
                drop|=!s.land[j] || level(k)-s.bed_y[j]>.5;
            }
            if (!flow && drop) wet[k]=0;
        }
    }

    void prepare_lips() {
        lips.clear();
        for (auto &op:openings) {
            op.points.clear();
            std::map<int,std::vector<int>> neighbors;
            for (const auto &ring:op.loops) for (const auto &e:ring.edges) {
                if (e.bank<0 || !wet[e.bank]) continue;
                neighbors[key(e.x,e.z)].push_back(e.bank);
                neighbors[key(e.x+e.tx,e.z+e.tz)].push_back(e.bank);
            }
            for (auto &[k,banks]:neighbors) {
                const int x=k%(n+1),z=k/(n+1);
                const auto id=vertex(dx*x,dx*z,banks.front());
                if (banks.size()>1) {
                    double h=0,depth=0,vx=0,vz=0;
                    for (int a:banks) {
                        h+=level(a);depth+=s.depth_m[a];vx+=s.vx_m_s[a];vz+=s.vz_m_s[a];
                    }
                    auto &p=mesh.vertices[id];
                    p.y=float(h/banks.size()-mesh.base_y);p.depth=float(depth/banks.size());
                    p.vx=float(vx/banks.size());p.vz=float(vz/banks.size());
                }
                lips[k]=op.points[k]=id;
            }
        }
    }

    // 贴床域的对偶格止于孔缘。每个实心格心对其完整湿边只发射一面，
    // 相邻两格心到公共端点的三角形补齐直线与凸角，凹角没有多余的半格。
    bool shaft_tile(int i,int j) {
        const int k=j*n+i;
        const int cells[]={k,k+1,k+1+n,k+n};
        if (std::none_of(cells,cells+4,[&](int a){return hole[a]!=0;})) return false;
        const auto at=lips.find(key(i+1,j+1));
        if (at==lips.end()) return true;
        for (int r=0;r<4;++r) {
            const int a=cells[r],b=cells[(r+1)%4];
            if (!s.land[a] || !s.land[b] || (!wet[a] && !wet[b])) continue;
            const int u=wet[a]?corner(a%n,a/n):shore_point(b,a);
            const int v=wet[b]?corner(b%n,b/n):shore_point(a,b);
            tri(u,v,at->second);
        }
        return true;
    }

    void shaft_banks() {
        for (const auto &op:openings) for (const auto &ring:op.loops) for (const auto &e:ring.edges) {
            if (e.bank<0 || !wet[e.bank]) continue;
            tri(op.points.at(key(e.x+e.tx,e.z+e.tz)),op.points.at(key(e.x,e.z)),corner(e.bank%n,e.bank/n));
        }
    }

    void wet_runs(const Opening &op,const HoleRing &ring) {
        const int length=int(ring.edges.size());
        const auto flowing=[&](const auto &e){return e.bank>=0 && wet[e.bank];};
        int first=0;
        while (first<length && flowing(ring.edges[first])) ++first;
        DynamicWaterMesh::Mouth *run=nullptr;
        for (int r=0;r<length;++r) {
            const auto &e=ring.edges[(r+first)%length];
            if (!flowing(e)) {run=nullptr;continue;}
            if (!run) {
                run=&mesh.mouths.emplace_back();
                run->shaft=op.state->id;run->closed=first==length;
                run->rim.push_back(op.points.at(key(e.x,e.z)));
            }
            run->inward.push_back({-double(e.tz),double(e.tx)});
            if (!run->closed || r+1<length)
                run->rim.push_back(op.points.at(key(e.x+e.tx,e.z+e.tz)));
        }
    }

    // 非星形孔和内岛不允许向全孔质心扇出。先在贯穿域找包含涡心的
    // 最大内接格矩形，再按孔内单元铺满其余部分，公共边仍复用同一端点。
    void inset_shaft(Opening &op,double &cx,double &cz,std::vector<int> &outer) {
        const auto &d=*op.state;
        int center=-1;
        double best=1.e30;
        std::set<int> cells(op.cells.begin(),op.cells.end());
        for (int k:op.cells) {
            const double dist=std::hypot((k%n+.5)*dx-cx,(k/n+.5)*dx-cz);
            if (dist<best) {best=dist;center=k;}
        }
        int x0=center%n,x1=x0+1,z0=center/n,z1=z0+1;
        const auto inside=[&](int a,int b,int c,int e){
            if (a<0 || c<0 || b>n || e>n) return false;
            for (int j=c;j<e;++j) for (int i=a;i<b;++i) if (!cells.count(j*n+i)) return false;
            return true;
        };
        for (;;) {
            const int before=x1-x0+z1-z0;
            if (inside(x0-1,x0,z0,z1)) --x0;
            if (inside(x1,x1+1,z0,z1)) ++x1;
            if (inside(x0,x1,z0-1,z0)) --z0;
            if (inside(x0,x1,z1,z1+1)) ++z1;
            if (x1-x0+z1-z0==before) break;
        }
        // 极狭长孔的远端仍由格网承载，避免从长槽端部跨过圆环切线。
        const int short_side=std::min(x1-x0,z1-z0);
        while (x1-x0>short_side+1) {++x0;--x1;}
        while (z1-z0>short_side+1) {++z0;--z1;}
        cx=dx*.5*(x0+x1);cz=dx*.5*(z0+z1);
        const auto point=[&](int i,int j) {
            auto [it,add]=op.points.try_emplace(key(i,j),int(mesh.vertices.size()));
            if (add) mesh.vertices.push_back({float(i*dx),float(d.surface_y-mesh.base_y),float(j*dx),
                0,0,float(d.vx),float(d.vz),float(d.mean_depth_m)});
            return it->second;
        };
        for (int k:op.cells) {
            const int i=k%n,j=k/n;
            if (i>=x0 && i<x1 && j>=z0 && j<z1) continue;
            const int a=point(i,j),b=point(i+1,j),c=point(i+1,j+1),e=point(i,j+1);
            tri(a,b,c);tri(a,c,e);
        }
        outer.clear();
        for (int i=x0;i<x1;++i) outer.push_back(point(i,z0));
        for (int j=z0;j<z1;++j) outer.push_back(point(x1,j));
        for (int i=x1;i>x0;--i) outer.push_back(point(i,z1));
        for (int j=z1;j>z0;--j) outer.push_back(point(x0,j));
    }

    // 内接矩形只提供拓扑缝合边。内圈等角度布点，逐边拉链连接两个不同采样率的环。
    // 此处尚未做任何压降，外部真实水面和孔内补片将在同一次变形中共享每一个顶点。
    void stitch(const std::vector<int> &outer,const std::vector<int> &inner,double cx,double cz) {
        constexpr double tau=6.283185307179586;
        const auto angle=[&](int id) {
            const auto &p=mesh.vertices[id];
            return std::atan2(p.z-cz,p.x-cx);
        };
        const double start=angle(outer[0]);
        size_t first=0;
        for (size_t j=1;j<inner.size();++j)
            if (std::abs(std::remainder(angle(inner[j])-start,tau))<
                std::abs(std::remainder(angle(inner[first])-start,tau))) first=j;
        const auto phase=[&](int id) {
            const double a=angle(id)-start;
            return a<0?a+tau:a;
        };
        size_t i=0,j=0;
        while (i<outer.size() || j<inner.size()) {
            const int a=outer[i%outer.size()],b=inner[(j+first)%inner.size()];
            const int c=outer[(i+1)%outer.size()],d=inner[(j+1+first)%inner.size()];
            const double x=i+1==outer.size()?tau:phase(c);
            const double z=j+1==inner.size()?tau+std::remainder(angle(d)-start,tau):phase(d);
            const double mid=i?(.5*(phase(a)+x)):.5*x;
            if (j==inner.size() || (i<outer.size() && mid<=z)) {tri(a,c,b);++i;}
            else {tri(a,d,b);++j;}
        }
    }

    struct Bowl {
        const DrainShaftState *state;
        double x,z,eye;
    };
    std::vector<Bowl> bowls;
    void basin(Opening &op) {
        const auto &d=*op.state;
        double cx=d.x-mesh.west_m,cz=d.z-mesh.north_m;
        std::vector<int> outer;
        inset_shaft(op,cx,cz,outer);
        double clearance=1.e30;
        for (size_t i=0;i<outer.size();++i) {
            const auto &a=mesh.vertices[outer[i]],&b=mesh.vertices[outer[(i+1)%outer.size()]];
            clearance=std::min(clearance,std::abs(a.x==b.x?a.x-cx:a.z-cz));
        }
        const double eye=std::min(.62*clearance,.5*d.equiv_diameter_m*std::sqrt(d.air_core));
        bowls.push_back({&d,cx,cz,eye});
        const auto sample=[&](double x,double z) {
            return add({float(cx+x),float(d.surface_y-mesh.base_y),float(cz+z),
                0,0,float(d.vx),float(d.vz),float(d.mean_depth_m)});
        };
        const double outer_r=.72*clearance;
        const double inner_r=eye>0.?eye:std::min(.22,.15*outer_r);
        const int sectors=eye>0.?48:32;
        const auto ring=[&](double r) {
            std::vector<int> result;
            for (int j=0;j<sectors;++j) {
                const double a=6.283185307179586*j/sectors;
                result.push_back(sample(r*std::cos(a),r*std::sin(a)));
            }
            return result;
        };
        auto current=ring(outer_r);
        stitch(outer,current,cx,cz);
        // 同时限制径向步长和每圈高差。窄而深的气眼处自适应加密，不拉出十余米高的斜面。
        double r=outer_r;
        while (r>inner_r) {
            double next=std::max(inner_r,r-std::min(.8,.22*r));
            const double y=d.capture(r,eye).drop;
            while (d.capture(next,eye).drop-y>.86 && r-next>.0001) next=.5*(r+next);
            auto inner=ring(next);
            for (int j=0;j<sectors;++j) {
                const int k=(j+1)%sectors;
                tri(current[j],current[k],inner[j]);tri(inner[j],current[k],inner[k]);
            }
            current.swap(inner);
            r=next;
        }
        if (eye>0.) {
            auto &mouth=mesh.mouths.emplace_back();
            mouth.shaft=d.id;mouth.eye=true;mouth.rim=current;
            for (int v:current) {
                const auto &p=mesh.vertices[v];
                mouth.inward.push_back({(cx-p.x)/eye,(cz-p.z)/eye});
            }
            mesh.eyes.push_back(std::move(current));
        } else {
            // 连续抛物顶以规则四边形网格过轴，禁止所有射线收敛到一点。
            mesh.throats.push_back({d.id,cx,cz,clearance});
            int patch[5][5];
            for (int j=0;j<5;++j) for (int i=0;i<5;++i)
                patch[j][i]=sample((i-2)*.30*r,(j-2)*.30*r);
            std::vector<int> rim;
            for (int i=0;i<4;++i) rim.push_back(patch[0][i]);
            for (int j=0;j<4;++j) rim.push_back(patch[j][4]);
            for (int i=4;i>0;--i) rim.push_back(patch[4][i]);
            for (int j=4;j>0;--j) rim.push_back(patch[j][0]);
            stitch(current,rim,cx,cz);
            for (int j=0;j<4;++j) for (int i=0;i<4;++i) {
                tri(patch[j][i],patch[j][i+1],patch[j+1][i+1]);
                tri(patch[j][i],patch[j+1][i+1],patch[j+1][i]);
            }
        }
    }

    void deform() {
        for (const auto &b:bowls) {
            const auto &d=*b.state;
            const double radius=d.capture_radius();
            for (auto &p:mesh.vertices) {
                const double x=p.x-b.x,z=p.z-b.z,r=std::hypot(x,z);
                if (r>=radius || p.depth<=0.) continue;
                const bool eye=b.eye>0 && std::abs(r-b.eye)<.00008;
                const auto c=d.capture(eye?b.eye:r,b.eye);
                const double w=c.weight*std::min(1.,p.depth/std::max(.02,d.mean_depth_m*.5));
                // 岸坡和分层水头只允许向下形变，绝不把干岸抬到湖面。实测床高是下界。
                const double level=d.surface_y-mesh.base_y;
                const double target=p.y+w*(level-p.y)-c.drop;
                const double bed=solid?ground(p.x,p.z)-mesh.base_y:level-d.mean_depth_m;
                p.y=float(std::max(std::min(bed,double(p.y)),target));
                const double width=std::max(d.core_radius,r);
                const double radial=d.flow_m3s/(6.283185307179586*std::max(.05,d.mean_depth_m)*width*width);
                const double spin=d.swirl(r)/std::max(1.e-12,r);
                p.vx=float(p.vx+w*(-radial*x-spin*z-p.vx));
                p.vz=float(p.vz+w*(-radial*z+spin*x-p.vz));
                p.well=std::max(p.well,float(eye?1.:std::min(.999,c.drop/d.mean_depth_m)));
                p.column=false;
            }
        }
    }

    // 临界淹没比附近，柱心读数会随方孔直边跳变。仅用真实全湿外环水头与
    // 实测湿周拟合平顺来流坡面。遇岸、内岛和浅孔时保留原支撑。
    void approach(const Opening &op) {
        const auto &d=*op.state;
        if (op.loops.size()!=1 || !d.open_edges.empty() || d.mean_depth_m<=1.5 ||
                d.regime!=DrainRegime::FreeFallShaft || d.area_m2<64.) return;
        for (const auto &e:op.loops.front().edges) if (e.bank<0 || !wet[e.bank]) return;
        const double cx=d.x-mesh.west_m,cz=d.z-mesh.north_m;
        const double lip=.42*d.equiv_diameter_m,outer=d.capture_radius();
        double level_sum=0.;
        int count=0;
        for (int i=0;i<48;++i) {
            const double a=i*6.283185307179586/48.;
            const int k=s.index_at(d.x+outer*std::cos(a),d.z+outer*std::sin(a));
            if (k<0 || !wet[k]) return;
            level_sum+=level(k);++count;
        }
        const double upstream=level_sum/count;
        const auto smooth=[](double t){t=std::clamp(t,0.,1.);return t*t*(3.-2.*t);};
        const double gain=smooth((d.mean_depth_m-1.5)/4.)*smooth((upstream-d.surface_y)/2.);
        if (!(gain>0.)) return;
        for (auto &p:mesh.vertices) {
            const double r=std::hypot(p.x-cx,p.z-cz);
            if (r>=outer || p.depth<=.2f) continue;
            const double u=smooth((r-lip)/(outer-lip));
            const double target=d.surface_y+u*(upstream-d.surface_y);
            const double depth=std::min(double(p.depth),clearance(p));
            const double correction=std::clamp(target-mesh.base_y-p.y,-.65*std::max(0.,depth),0.);
            const float dy=float(correction*gain*(1.-u));
            p.y+=dy;p.depth+=dy;
            p.well=std::max(p.well,float(.38*gain*(1.-u)));
        }
    }

    void shaft_surfaces() {
        shaft_banks();
        for (const auto &op:openings) approach(op);
        constrain();
        const auto before=mesh.indices.size();
        bowls.clear();
        for (auto &op:openings) {
            const auto &d=*op.state;
            bool full=d.open_edges.empty();
            for (const auto &loop:op.loops) for (const auto &e:loop.edges)
                full&=e.bank>=0 && wet[e.bank];
            if (!full || d.regime==DrainRegime::FreeFallShaft) {
                for (const auto &loop:op.loops) wet_runs(op,loop);
            } else basin(op);
        }
        mesh.shaft_triangles=int((mesh.indices.size()-before)/3);
        deform();
    }

    double level(int k) const { return s.bed_y[k]+s.depth_m[k]; }

    HydraulicFace face(int k,int b) const {
        return classify(s,k,b,[this](double x,double z){return ground(x,z);});
    }

    float gradient(int k,int stride,int coord) const {
        const int a=coord>0 && wet[k-stride] && connected(face(k-stride,k)) ? k-stride : k;
        const int b=coord<n-1 && wet[k+stride] && connected(face(k,k+stride)) ? k+stride : k;
        if (a==k || b==k) return float((level(b)-level(a))/dx);
        const double left=level(k)-level(a),right=level(b)-level(k);
        return left*right>0 ? float(std::copysign(std::min(std::abs(left),std::abs(right))/dx,left)) : 0.f;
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
            if (!s.land[k] || !wet[k]) return -1;
            const auto axis=[&](int u){return full_extent && (u==0 || u==n-1)?(u?dx*n:0.):(u+.5)*dx;};
            id=vertex(axis(i),axis(j),k);
            mesh.vertices[id].column=true;
            return id;
        }
        // 共角的任一侧通向岛外时，角点本身未必在陆上。落到确实采过的陆格心，
        // 不沿矩形 LOD 边伸入空中。干岸和岛外必须分开处理。
        const bool rim=!s.land[k] || (i && !s.land[cell(i-1,j)]) || (j && !s.land[cell(i,j-1)]) ||
                       (i && j && !s.land[cell(i-1,j-1)]);
        if (wet[k]) {
            const bool center=rim || (!anchor.empty() && anchor[k]) || shore_center(i,j);
            id=center ? vertex((k%n+.5)*dx,(k/n+.5)*dx,k) : vertex(i*dx,j*dx,k);
            // 只有整窗湿面在外边界继续外推斜率。裁到岸线的页仍用最后一根实测水柱。
            if (wet_extent && !center && (i==n || j==n)) {
                auto &p=mesh.vertices[id];
                const float extra=float(dx*((i==n?p.gx:0.f)+(j==n?p.gz:0.f)));
                if (p.depth+extra>=render_wet_depth_m) {p.y+=extra;p.depth+=extra;}
            }
            return id;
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
        double t=rise>=s.depth_m[u]?s.depth_m[u]/rise:film?1.:.5;
        double bed=film?s.bed_y[v]:level(u);
        if (solid) {
            // 在陡岸上延续相邻受支撑水柱测得的缓坡，避免每个格边都锁到不同的水平面。
            const int upstream=u+(u-v);
            double delta=0.;
            if (rise>=s.depth_m[u] && upstream>=0 && upstream<n*n &&
                std::abs(upstream%n-u%n)<=1 && wet[upstream] && connected(face(u,upstream))) {
                delta=std::clamp(level(u)-level(upstream),-.12,.12);
                delta=std::clamp(delta,-.5*s.depth_m[u],.5*s.depth_m[u]);
            }
            // 高岸从湿侧向外寻找第一次过零。低干床只让到控制面，不延伸到坑底格心。
            const double stop=rise>=s.depth_m[u] || film?1.:.5;
            const auto above=[&](double f) {
                return ground((u%n+.5+f*(v%n-u%n))*dx,(u/n+.5+f*(v/n-u/n))*dx)>level(u)+delta*f;
            };
            double lo=0.,hi=stop;
            if (above(.5)) hi=.5;
            if (above(hi)) {
                for (int r=0;r<15;++r) {
                    const double m=.5*(lo+hi);
                    if (above(m)) hi=m; else lo=m;
                }
                t=lo;
            } else t=stop;
            bed=level(u)+t*delta;
        }
        // 向低干岸延伸的接触线不能越过落差突变。按实测地表或格间线性床收回。
        if (world_grid && level(u)-s.bed_y[v]>.5 && s.depth_m[u]<.24) {
            if (solid) {
                double lo=0.,hi=t;
                for (int i=0;i<12;++i) {
                    const double a=.5*(lo+hi);
                    const double y=ground((u%n+.5+a*(v%n-u%n))*dx,(u/n+.5+a*(v/n-u/n))*dx);
                    if (level(u)-y>.48) hi=a; else lo=a;
                }
                t=lo;
            } else if (rise<0) t=std::min(t,(.48-s.depth_m[u])/-rise);
        }
        const double x=(u%n+.5+t*(v%n-u%n))*dx;
        const double z=(u/n+.5+t*(v/n-u/n))*dx;
        const double speed=1.-t;
        const int id=int(mesh.vertices.size());
        // 直立挡墙从湿侧看仍有真实水柱。只有连续岸坡在床面交点收敛为零深。
        const double gap=solid && rise>=s.depth_m[u]?bed-ground(x,z):0.;
        const float depth=gap>render_wet_depth_m && std::isfinite(gap)?float(gap):0.f;
        mesh.vertices.push_back({float(x),float(bed-mesh.base_y),float(z),0,0,
                float(s.vx_m_s[u]*speed),float(s.vz_m_s[u]*speed),depth});
        shore.emplace(pair,id);
        return id;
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
        // 陡坡的两岸交线各自属于一个断面。若纵降超过整根较浅的水柱，
        // 先从共面水头再求一个真实岸点，两半分别向自己的湿格心扇出。
        // 分割同时登记到湿侧相邻叶，避免在湿边中段留下 T 接头。
        if (solid && count==2 && size==4) for (int r=0;r<4;++r) {
            const int a=ids[r],b=ids[(r+1)%4];
            const auto u=mesh.vertices[a],w=mesh.vertices[b];
            if (!u.column || !w.column || std::abs(u.y-w.y)<=std::min(u.depth,w.depth)) continue;
            const int c=ids[(r+2)%4],d=ids[(r+3)%4];
            auto mid=mix(u,w,.5f);
            if (!reconstruct_section(mid)) break;
            auto [it,created]=sections.try_emplace(std::minmax(a,b),-1);
            if (created) it->second=add(mid);
            const int center=it->second;
            auto end=mix(mesh.vertices[c],mesh.vertices[d],.5f);
            end.y=mid.y;
            end.depth=0.f;
            const int target=add(end);
            const int tip=clearance(end)<0?contact(center,target):target;
            tri(a,center,tip);tri(a,tip,d);
            tri(center,b,tip);tri(b,c,tip);
            return true;
        }
        // 缓坡优先让深槽支撑两条切岸边。
        if (size) std::rotate(ids,std::max_element(ids,ids+size,[&](int a,int b) {
            return mesh.vertices[a].depth<mesh.vertices[b].depth;
        }),ids+size);
        for (int a=2;a<size;++a) tri(ids[0],ids[a-1],ids[a]);
        return true;
    }

    // 两个叶块在共享边使用同一位置、同一插值和同一剖分。陡降只增加
    // 沿程采样密度，不会把湿边变成透明岸线。非线性实床隆起按真实交点裁剪。
    static DynamicWaterVertex mix(const DynamicWaterVertex &a,const DynamicWaterVertex &b,float t) {
        const auto f=[&](float u,float v){return u+(v-u)*t;};
        return {f(a.x,b.x),f(a.y,b.y),f(a.z,b.z),f(a.gx,b.gx),f(a.gz,b.gz),f(a.vx,b.vx),f(a.vz,b.vz),
                f(a.depth,b.depth),f(a.aeration,b.aeration),f(a.turbulence,b.turbulence),f(a.well,b.well)};
    }

    std::map<std::pair<int,int>,int> middle,crossing,sections;
    int add(DynamicWaterVertex p) {
        mesh.vertices.push_back(p);
        return int(mesh.vertices.size())-1;
    }
    double clearance(const DynamicWaterVertex &p) const {
        return solid ? mesh.base_y+p.y-ground(p.x,p.z) : p.depth;
    }
    // 格心间的床形并非直线。浅流经过凸床时优先维持内插厚度，
    // 以两端最高真实水头限幅；凹床保留原水面。任何超出供水头的
    // 实体仍按岸线裁切。仅在同一连通格心线段上使用这一重建。
    bool reconstruct_section(DynamicWaterVertex &point) const {
        if (!solid || !(point.depth>0)) return false;
        const bool vertical=std::fmod(point.x,2.f)==1.f;
        const bool horizontal=std::fmod(point.z,2.f)==1.f;
        if (vertical==horizontal || point.x<1 || point.z<1 ||
                point.x>2*n-1 || point.z>2*n-1) return false;
        const int a=int((point.z-1.f)/2)*n+int((point.x-1.f)/2),b=a+(vertical?n:1);
        if (!wet[a] || !wet[b] || !connected(face(a,b))) return false;
        const double y=ground(point.x,point.z);
        const double ceiling=std::max(level(a),level(b));
        if (!(std::isfinite(y) && y<ceiling)) return false;
        const float head=float(std::min(ceiling,std::max(mesh.base_y+point.y,y+point.depth))-mesh.base_y);
        if (mesh.base_y+head<=y) return false;
        point.y=head;
        point.depth=float(mesh.base_y+head-y);
        return true;
    }

    int contact(int wet_id,int dry_id) {
        auto [it,created]=crossing.try_emplace({wet_id,dry_id},-1);
        if (!created) return it->second;
        const auto a=mesh.vertices[wet_id],b=mesh.vertices[dry_id];
        float lo=0.f,hi=1.f;
        for (int i=0;i<16;++i) {
            const float u=.5f*(lo+hi);
            if (clearance(mix(a,b,u))>=0.) lo=u; else hi=u;
        }
        if (lo==0) return it->second=wet_id;
        auto v=mix(a,b,lo);
        v.depth=0.f;
        return it->second=add(v);
    }
    void conform(int a,int b,int c,int depth=0) {
        const auto pa=mesh.vertices[a],pb=mesh.vertices[b],pc=mesh.vertices[c];
        const double det=(pb.x-pa.x)*double(pc.z-pa.z)-(pb.z-pa.z)*double(pc.x-pa.x);
        if (det<=0 || std::max({pa.depth,pb.depth,pc.depth})<float(render_wet_depth_m)) return;
        if (depth) {
            // 浮点投影已无法区分两条切线时，不把舍入方向不确定的边继续反复剖分。
            const auto ulp=[](float x){return std::nextafter(x,INFINITY)-x;};
            const double w=std::max({pa.x,pb.x,pc.x})-std::min({pa.x,pb.x,pc.x});
            const double h=std::max({pa.z,pb.z,pc.z})-std::min({pa.z,pb.z,pc.z});
            if (det<=w*ulp(std::max({pa.z,pb.z,pc.z}))+h*ulp(std::max({pa.x,pb.x,pc.x}))) return;
        }
        // 交点求解与网格二分交替进行，每个方向最多消耗一个 float 尾数。
        // 超限说明不再是可表示的收敛剖分，报告备料错误，不能发布缺面结果。
        if (depth>3*std::numeric_limits<float>::digits)
            throw std::runtime_error("water contact refinement did not converge");
        const int ids[]={a,b,c};
        if (!sections.empty()) for (int i=0;i<3;++i) {
            const int u=ids[i],v=ids[(i+1)%3],w=ids[(i+2)%3];
            const auto section=sections.find(std::minmax(u,v));
            if (section==sections.end()) continue;
            conform(u,section->second,w,depth+1);
            conform(section->second,v,w,depth+1);
            return;
        }
        int clipped[6],used=0;
        bool keep[3];
        for (int i=0;i<3;++i) keep[i]=clearance(mesh.vertices[ids[i]])>=-1.e-4;
        if (!keep[0] || !keep[1] || !keep[2]) {
            for (int i=0;i<3;++i) {
                const int j=(i+1)%3;
                if (keep[i]) clipped[used++]=ids[i];
                if (keep[i]!=keep[j]) clipped[used++]=keep[i]?contact(ids[i],ids[j]):contact(ids[j],ids[i]);
            }
            for (int i=2;i<used;++i) conform(clipped[0],clipped[i-1],clipped[i],depth+1);
            return;
        }
        const auto &u=pa,&v=pb,&w=pc;
        int longest=-1;
        float length=-1.f;
        for (int i=0;i<3;++i) {
            const auto &p=mesh.vertices[ids[i]],&q=mesh.vertices[ids[(i+1)%3]];
            const float span=(p.x-q.x)*(p.x-q.x)+(p.z-q.z)*(p.z-q.z);
            if (span>length && (std::abs(p.y-q.y)>1.f || (solid && clearance(mix(p,q,.5f))<-.002))) {
                longest=i;length=span;
            }
        }
        // 两个交点之间的直弦在凹岸可能退到实床交线以内。只对同一段有支撑的岸线
        // 沿外法向求亚格零点，补足短弧，不外推到干格中心或越过阻隔。
        if (solid && longest<0 && depth<4) for (int i=0;i<3;++i) {
            const int j=ids[i],k=ids[(i+1)%3],tip=ids[(i+2)%3];
            const auto p=mesh.vertices[j],q=mesh.vertices[k];
            if (p.depth || q.depth || std::abs(p.y-q.y)>.15f) continue;
            const double length=std::hypot(double(q.x-p.x),double(q.z-p.z));
            if (length<.33 || length>3. || std::abs(clearance(p))>.003 || std::abs(clearance(q))>.003) continue;
            const auto mid=mix(p,q,.5f);
            if (!(clearance(mid)>.006 && clearance(mid)<.35)) continue;
            auto end=mid;
            const double reach=std::min(.20,.15*length);
            end.x+=float((q.z-p.z)*reach/length);end.z-=float((q.x-p.x)*reach/length);
            if (!(clearance(end)<0.)) continue;
            const int contact_id=contact(add(mid),add(end));
            conform(j,contact_id,tip,depth+1);conform(contact_id,k,tip,depth+1);
            return;
        }
        const auto center=mix(mix(u,v,.5f),w,1.f/3);
        const bool cut_interior=longest<0 && solid && clearance(center)<-.002;
        if (cut_interior) for (int i=0;i<3;++i) {
            if (mesh.vertices[ids[i]].depth==0 && mesh.vertices[ids[(i+1)%3]].depth==0)
                longest=i;
        }
        if (longest>=0) {
            const int i=longest;
            const int j=ids[i],k=ids[(i+1)%3],last=ids[(i+2)%3];
            const auto &p=mesh.vertices[j],&q=mesh.vertices[k];
            const auto m=cut_interior?center:mix(p,q,.5f);
            auto [it,created]=middle.try_emplace(std::minmax(j,k),-1);
            if (created) {
                const bool bank=p.depth==0 && q.depth==0 && solid && clearance(m)<0.;
                auto sampled=m;
                const double real=clearance(m);
                const bool wet_edge=p.depth>0 && q.depth>0 && (p.x==q.x || p.z==q.z);
                if ((!wet_edge || !reconstruct_section(sampled)) && solid && m.depth>0 && std::isfinite(real) && real>0.)
                    sampled.depth=float(real);
                const int sample=add(sampled);
                // 两个零深岸点之间的弦切入弯岸时，从本面的湿角重新求交。
                // 沿干弦反复二分既不能收敛，也会留下无水的耳片。
                it->second=bank?contact(last,sample):sample;
                if (bank) {
                    // 极窄切线相交在 float 网格上可能回到同一端点。此时只有从湿角到该
                    // 交点的一条线可见，两侧均无可表示的剩余湿面积。
                    const auto &tip=mesh.vertices[last];
                    const auto side=[&](int a,int b) {
                        const auto &v=mesh.vertices[a],&w=mesh.vertices[b];
                        return (v.x-tip.x)*double(w.z-tip.z)-(v.z-tip.z)*double(w.x-tip.x);
                    };
                    // 只接纳在两条射线之间可表示的交点。若实床切线与外边重合，
                    // 湿侧在 float 网格内只剩一个线段，不能反向生成更宽的三角形。
                    if (!(side(j,it->second)>0 && side(it->second,k)>0)) it->second=last;
                }
            }
            const int mid=it->second;
            if (mid==last) return;
            conform(j,mid,last,depth+1);conform(mid,k,last,depth+1);
            return;
        }
        if (cut_interior) {
            const int mid=add(center);
            conform(a,b,mid,depth+1);conform(b,c,mid,depth+1);conform(c,a,mid,depth+1);
            return;
        }
        // 非仿射实床会在两条浅岸之间形成真槽。以地表交线和真实水头的差补
        // 内部控制点，避免把整段实水柱误作一片只有岸端薄膜的透明面。
        if (solid && depth<3 && clearance(center)>std::max({u.depth,v.depth,w.depth})+
                std::max(.08,double(center.depth)) && std::isfinite(clearance(center))) {
            auto p=center;
            p.depth=float(clearance(center));
            const int mid=add(p);
            conform(a,b,mid,depth+1);conform(b,c,mid,depth+1);conform(c,a,mid,depth+1);
            return;
        }
        if (solid && center.depth<.08f && clearance(center)>.5) return;
        tri(a,b,c);
    }
    // 实床裁切可能把一个插值区域分成两个不连通的多边形。仅从实测湿柱沿完整
    // 共边传播水体归属。没有任何供水柱的离散耳片不是独立积水，不能发布。
    void supported_components() {
        auto &ids=mesh.indices;
        const int count=int(ids.size()/3);
        std::vector<int> parent(count);
        const auto root=[&](int a) {
            while (parent[a]!=a) { parent[a]=parent[parent[a]];a=parent[a]; }
            return a;
        };
        std::unordered_map<uint64_t,int> edges;
        const auto key=[&](int t,int j) {
            const int a=ids[3*t+j],b=ids[3*t+(j+1)%3];
            return (uint64_t(std::min(a,b))<<32)|uint32_t(std::max(a,b));
        };
        for (int t=0;t<count;++t) {
            parent[t]=t;
            bool measured=false;
            for (int j=0;j<3;++j) measured|=mesh.vertices[ids[t*3+j]].column;
            if (measured) continue;
            for (int j=0;j<3;++j) {
                const auto [it,added]=edges.emplace(key(t,j),t);
                if (!added) parent[root(t)]=root(it->second);
            }
        }
        if (edges.empty()) return;
        std::vector<uint8_t> active(count);
        for (int t=0;t<count;++t) {
            bool measured=false;
            for (int j=0;j<3;++j) measured|=mesh.vertices[ids[t*3+j]].column;
            if (!measured) continue;
            active[t]=1;
            for (int j=0;j<3;++j) {
                const auto it=edges.find(key(t,j));
                if (it!=edges.end()) active[root(it->second)]=1;
            }
        }
        size_t dest=0;
        for (int t=0;t<count;++t) if (active[root(t)])
            for (int j=0;j<3;++j) ids[dest++]=ids[3*t+j];
        ids.resize(dest);
    }

    void constrain() {
        std::vector<int32_t> source;
        source.swap(mesh.indices);
        mesh.indices.reserve(source.size());
        middle.clear();
        for (size_t i=0;i<source.size();i+=3) conform(source[i],source[i+1],source[i+2]);
        if (solid) supported_components();
    }

    void finish(float origin_shift=0.f) {
        // 孔周形变可能使原来近水平的边变陡。按边二分且复用同一索引，保持两侧剖分一致。
        auto &ids=mesh.indices;
        if (!bowls.empty()) {
            std::vector<int32_t> original;
            original.swap(ids);ids.reserve(original.size());
            middle.clear();
            const size_t end=original.size()-3*mesh.shaft_triangles;
            size_t start=0;
            for (size_t i=0;i<original.size();i+=3) {
                if (i==end) start=ids.size();
                refine_drop(original[i],original[i+1],original[i+2],origin_shift);
            }
            mesh.shaft_triangles=int((ids.size()-start)/3);
        }
        // Godot 正面 (c-a) × (b-a)。累加未归一化的面积矢量，所有权、LOD 和孔口均共享。
        struct Sum { double x=0,y=0,z=0; };
        std::vector<Sum> sums(mesh.vertices.size());
        size_t count=0;
        for (size_t i=0;i<ids.size();i+=3) {
            const int u=ids[i],v=ids[i+1],w=ids[i+2];
            const auto &a=mesh.vertices[u],&b=mesh.vertices[v],&c=mesh.vertices[w];
            const float y=(b.x-a.x)*(c.z-a.z)-(b.z-a.z)*(c.x-a.x);
            if (!(y>0) || std::max({a.depth,b.depth,c.depth})<render_wet_depth_m) continue;
            const double x=(b.y-a.y)*double(c.z-a.z)-(b.z-a.z)*double(c.y-a.y);
            const double z=(b.x-a.x)*double(c.y-a.y)-(b.y-a.y)*double(c.x-a.x);
            for (int id:{u,v,w}) {
                ids[count++]=id;
                auto &q=sums[id];q.x+=x;q.y+=y;q.z+=z;
            }
        }
        ids.resize(count);
        for (size_t i=0;i<sums.size();++i) {
            const auto &q=sums[i];
            if (!(q.y>0.)) continue;
            auto &p=mesh.vertices[i];
            p.gx=float(q.x/q.y);p.gz=float(q.z/q.y);
            for (const auto &b:bowls) {
                const double x=p.x-b.x,z=p.z-b.z,r=std::hypot(x,z);
                if (r>=b.state->capture_radius()) continue;
                const auto f=b.state->capture(p.well==1.f?b.eye:r,b.eye);
                if (std::abs(mesh.base_y+p.y-b.state->surface_y+f.drop)<.0001) {
                    // 在未被实床或非平坦来流裁切的区域使用同一解析面的导数。
                    const double slope=f.slope/std::max(1.e-9,r);
                    p.gx=float(x*slope);p.gz=float(z*slope);
                }
            }
        }
    }

    void refine_drop(int a,int b,int c,float origin_shift) {
        const int v[]={a,b,c};
        int longest=-1;
        float dy=1.f;
        for (int i=0;i<3;++i) {
            const float h=std::abs(mesh.vertices[v[i]].y-mesh.vertices[v[(i+1)%3]].y);
            if (h>dy) {dy=h;longest=i;}
        }
        if (longest<0) {tri(a,b,c);return;}
        const int u=v[longest],w=v[(longest+1)%3],tip=v[(longest+2)%3];
        auto [it,created]=middle.try_emplace(std::minmax(u,w),-1);
        if (created) {
            const auto &a=mesh.vertices[u],&b=mesh.vertices[w];
            auto p=mix(a,b,.5f);
            for (const auto &q:bowls) {
                const auto &d=*q.state;
                const auto pressure=[&](const DynamicWaterVertex &v) {
                    return d.capture(std::max(q.eye,std::hypot(v.x-q.x,v.z-q.z)),q.eye).drop;
                };
                const double new_drop=pressure(p);
                if (!(new_drop>0.)) continue;
                const double head=p.y+.5*(pressure(a)+pressure(b));
                const double floor=solid?ground(p.x+origin_shift,p.z+origin_shift)-mesh.base_y:
                    d.bed_y-mesh.base_y;
                const float height=float(std::max(floor,head-new_drop));
                if (height>std::min(a.y,b.y) && height<std::max(a.y,b.y)) p.y=height;
                p.well=float(std::min(.999,new_drop/d.mean_depth_m));
            }
            it->second=add(p);
        }
        const int mid=it->second;
        refine_drop(u,mid,tip,origin_shift);refine_drop(mid,w,tip,origin_shift);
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
        if (step==1 && clip_land(i,j)) return;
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
        if (i+size>=n || j+size>=n) {
            if (i>=n-1 || j>=n-1) return;
            const int h=size/2;
            partition(i,j,h,pass); partition(i+h,j,h,pass);
            partition(i,j+h,h,pass); partition(i+h,j+h,h,pass);
            return;
        }
        if (!full_extent && std::hypot(x-n,z-n)>400.+1.5*size) return;
        bool any=false,all=true,edge=false,air=false;
        double high=-1.e30,low=1.e30,bed_low=1.e30,thin=1.e30;
        for (int v=j;v<=j+size;++v) for (int u=i;u<=i+size;++u) {
            const int k=v*n+u;
            any|=bool(wet[k]);all&=bool(wet[k]);
            air|=!s.land[k];
            edge|=bool(anchor[k] || hole[k] || (!s.shore.barrier.empty() && s.shore.barrier[k]) ||
                    (!step.empty() && step[k]));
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
        // 粗叶的四角不足以描述中间的陡岸或窄槽，先细分再求交。
        const bool narrow=(!all || thin<.24) && high-bed_low>.5;
        if (size>1 && (size>detail || edge || air || narrow || high-low>dx*.5 || !all)) {
            const int h=size/2;
            partition(i,j,h,pass); partition(i+h,j,h,pass);
            partition(i,j+h,h,pass); partition(i+h,j+h,h,pass);
            return;
        }
        leaves.push_back({i,j,size,!all});
        for (int k:{j*n+i,j*n+i+size,(j+size)*n+i,(j+size)*n+i+size}) cuts[k]=1;
    }

    // 垂直切壁上两侧的床高是单侧极限。仅在实体阻隔处按分量断开，
    // 每个连通扇区有唯一角点，相邻格心间的湿边整条保留。
    bool terrace(int i,int j) {
        const int k=j*n+i;
        const int v[]={k,k+1,k+n+1,k+n};
        bool cut[4]={};
        int owner[]={0,1,2,3};
        bool any=false;
        for (int a=0;a<4;++a) {
            const int u=v[a],b=v[(a+1)%4];
            if (!s.land[u]) return false;
            if (!wet[u] || !wet[b]) continue;
            if (!connected(cell_face(s,u,b)) || (!step.empty() && (step[u] || step[b]) &&
                    face(u,b)==HydraulicFace::SolidBarrier)) {
                cut[a]=true;any=true;
            } else {
                const int prev=owner[(a+1)%4];
                for (int &p:owner) if (p==prev) p=owner[a];
            }
        }
        if (!any) return false;
        const auto inner=[](float x,float toward){return std::nextafter(x,toward);};
        const float x=float((i+1)*dx),z=float((j+1)*dx);
        int tips[4]={-1,-1,-1,-1};
        for (int a=0;a<4;++a) if (wet[v[a]]) {
            const int u=v[a];
            auto &tip=tips[owner[a]];
            if (tip<0) {
                const auto id=corner(u%n,u/n);
                const auto p=mesh.vertices[id];
                tip=vertex(inner(x,p.x),inner(z,p.z),u);
                double h=0,t=0,vx=0,vz=0;
                int count=0;
                for (int r=0;r<4;++r) if (owner[r]==owner[a]) {
                    h+=level(v[r]);t+=s.depth_m[v[r]];
                    vx+=s.vx_m_s[v[r]];vz+=s.vz_m_s[v[r]];++count;
                }
                auto &point=mesh.vertices[tip];
                point.y=float(h/count-mesh.base_y);point.depth=float(t/count);
                const double depth=clearance(point);
                if (depth>0. && std::isfinite(depth)) point.depth=float(depth);
                point.vx=float(vx/count);point.vz=float(vz/count);
            }
        }
        for (int a=0;a<4;++a) {
            const int b=(a+1)%4,u=v[a],w=v[b];
            if (!wet[u] && !wet[w]) continue;
            if (!cut[a]) {
                const int first=wet[u]?corner(u%n,u/n):shore_point(w,u);
                const int last=wet[w]?corner(w%n,w/n):shore_point(u,w);
                tri(first,last,tips[owner[wet[u]?a:b]]);
                continue;
            }
            for (int r:{a,b}) {
                const int id=corner(v[r]%n,v[r]/n);
                const auto p=mesh.vertices[id];
                const int end=vertex(a%2?p.x:inner(x,p.x),a%2?inner(z,p.z):p.z,v[r]);
                if (r==a) tri(id,end,tips[owner[r]]);
                else tri(end,id,tips[owner[r]]);
            }
        }
        return true;
    }

    void leaf(Leaf l) {
        const int i=l.i,j=l.j,size=l.size;
        if (size==1 && !openings.empty() && shaft_tile(i,j)) return;
        if (size==1 && (!s.shore.barrier.empty() || !step.empty()) && terrace(i,j)) return;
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
    if (!s.drain_shafts.empty() || !s.shore.barrier.empty())
        return build_water_field_mesh(s,0,focus_x,focus_z,21600,7000);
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
        b.supported_shore();
        b.wet_extent=std::all_of(b.wet.begin(),b.wet.end(),[](auto k){return k!=0;});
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
            if (b.mesh.indices.size()/3<=(s.macro.state ? 21600 : 25000)) break;
        }
    }
    b.finish();
    return std::move(b.mesh);
}

DynamicWaterMesh build_water_field_mesh(const DynamicWaterSnapshot &s,int margin,
        double focus_x,double focus_z,int near_limit,int outer_limit,SolidSamples *samples,const SolidSamples *prior,
        const DynamicBedSampler *local_bed) {
    const int size=s.grid.columns;
    if (size!=256+2*margin || size!=s.grid.rows || s.grid.cell_m!=dx ||
        size_t(size)*size!=s.depth_m.size() || s.bed_y.size()!=s.depth_m.size() ||
        s.land.size()!=s.depth_m.size() || s.vx_m_s.size()!=s.depth_m.size() || s.vz_m_s.size()!=s.depth_m.size())
        throw std::invalid_argument("incomplete water render field");
    Builder b(s);
    b.world_grid=true;b.full_extent=margin==0;
    b.solid=s.macro.solid_bed()?s.macro.solid_bed():local_bed;
    SolidSamples local;
    b.samples=samples?samples:&local;
    b.prior=prior;
    if (b.solid) {
        b.samples->reserve(prior ? prior->size() : 32768);
        b.step.resize(b.n*b.n);
        for (int k=0;k<b.n*b.n;++k) if (b.wet[k]) {
            // 亚格槽的守恒等效床可能低于地表。未抵达地表的水柱仍留在求解器中。
            const double y=b.ground((k%b.n+.5)*dx,(k/b.n+.5)*dx);
            if (y>=b.level(k)) b.wet[k]=0;
            if (s.macro.opening()) {
                for (int j:{k-1,k+1,k-b.n,k+b.n}) {
                    if (j<0 || j>=b.n*b.n || std::abs(k%b.n-j%b.n)>1 || !b.wet[j]) continue;
                    if (std::max(s.bed_y[j],s.bed_y[k])>=std::min(b.level(k),b.level(j)) &&
                            b.face(k,j)==HydraulicFace::SolidBarrier) b.step[k]=1;
                }
            }
        }
    }
    const double center=s.bed_y[b.cell(b.n/2,b.n/2)];
    if (std::isfinite(center)) b.mesh.base_y=std::round(center);
    else {
        // 窗心可能在真实空洞内。选同一页有效床高，防止非有限原点污染所有上传顶点。
        auto valid=std::find_if(s.bed_y.begin(),s.bed_y.end(),[](double h){return std::isfinite(h);});
        b.mesh.base_y=valid==s.bed_y.end()?0.:std::round(*valid);
    }
    const auto eye=[&](double coordinate) {
        return std::isfinite(coordinate) ? std::clamp(coordinate,double(b.n-168),double(b.n+168)) : double(b.n);
    };
    b.eye_x=eye(focus_x-b.mesh.west_m);b.eye_z=eye(focus_z-b.mesh.north_m);
    b.locate_shafts();
    b.supported_shore();
    b.cuts.resize(b.wet.size());
    b.mesh.vertices.reserve(13000);b.mesh.indices.reserve(72000);
    const float lo=float(margin*dx),hi=float((b.n-margin)*dx);
    for (int pass=0;pass<=3;++pass) {
        b.leaves.clear();b.shore.clear();b.sections.clear();b.crossing.clear();
        b.mesh.vertices.clear();b.mesh.indices.clear();b.mesh.mouths.clear();b.mesh.eyes.clear();b.mesh.throats.clear();
        std::fill(b.cuts.begin(),b.cuts.end(),uint8_t(0));
        std::fill(b.lookup.begin(),b.lookup.end(),-1);
        b.prepare_lips();
        for (int j=0;j<b.n;j+=8) for (int i=0;i<b.n;i+=8) b.partition(i,j,8,pass);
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
    for (auto &c:b.bowls) {c.x-=lo;c.z-=lo;}
    for (auto &p:b.mesh.vertices) {p.x-=lo;p.z-=lo;}
    b.finish(lo);
    for (auto &p:b.mesh.throats) {p.x-=lo;p.z-=lo;}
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
