#include "dynamic_water_mesh.h"

#include "dynamic_water_runtime.h"
#include "island_body_view.h"

#include <algorithm>
#include <cmath>
#include <limits>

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

// 用整数格边共享顶点，东、南外边取域内最后一列/行的单侧值。
int cell(int i,int j) {
    return std::min(j,n-1)*n+std::min(i,n-1);
}

struct Builder {
    const DynamicWaterSnapshot &s;
    DynamicWaterMesh mesh;
    std::vector<int32_t> lookup;
    std::vector<uint8_t> wet;

    explicit Builder(const DynamicWaterSnapshot &frame)
        :s(frame),lookup((n+1)*(n+1),-1),wet(n*n) {
        mesh.west_m=s.grid.west_m;
        mesh.north_m=s.grid.north_m;
        // 整米原点可由 Godot 的单精度节点平移精确表达。抬坝、停钟不改变它。
        const auto &bed=s.natural_bed_y.size()==n*n ? s.natural_bed_y : s.bed_y;
        mesh.base_y=std::round(bed[cell(128,128)]);
        for (int k=0;k<n*n;++k)
            wet[k]=s.land[k] && s.depth_m[k]>=render_wet_depth_m;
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
            gradient(k,1,k%n),gradient(k,n,k/n),float(s.vx_m_s[k]),float(s.vz_m_s[k]),float(s.depth_m[k])});
        return id;
    }

    int32_t corner(int i,int j) {
        auto &id=lookup[j*(n+1)+i];
        if (id>=0) return id;
        const int k=cell(i,j);
        // 共角的任一侧通向岛外时，角点本身未必在陆上。落到确实采过的陆格心，
        // 不沿矩形 LOD 边伸入空中。干岸和岛外必须分开处理。
        const bool rim=!s.land[k] || (i && !s.land[cell(i-1,j)]) || (j && !s.land[cell(i,j-1)]) ||
                       (i && j && !s.land[cell(i-1,j-1)]);
        if (wet[k]) return id=rim ? vertex((k%n+.5)*dx,(k/n+.5)*dx,k) : vertex(i*dx,j*dx,k);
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
        const double y=nearest>=0 ? std::min(s.bed_y[land],level(nearest)) : s.bed_y[land];
        id=int32_t(mesh.vertices.size());
        mesh.vertices.push_back({float(x),float(y-mesh.base_y),float(z),0,0,0,0,0});
        return id;
    }

    void tri(int32_t a,int32_t b,int32_t c) {
        if (a<0 || b<0 || c<0) return;
        const auto &u=mesh.vertices[a],&v=mesh.vertices[b],&w=mesh.vertices[c];
        if ((v.x-u.x)*(w.z-u.z)<=(v.z-u.z)*(w.x-u.x)) return;
        mesh.indices.push_back(a);
        mesh.indices.push_back(b);
        mesh.indices.push_back(c);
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
            tri(p[0],p[1],p[2]); tri(p[0],p[2],p[3]);
        } else {
            const int a=p[side], b=p[(side+1)%4], c=p[(side+2)%4], d=p[(side+3)%4];
            tri(a,mid,d); tri(mid,b,c); tri(mid,c,d);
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
        b.mesh.vertices.reserve(11000);
        b.mesh.indices.reserve(20736*3);
        b.ring(0,r0x0,r0z0,r0x0+64,r0z0+64,0,0,0,0,1);
        b.ring(1,r1x0,r1z0,r1x0+128,r1z0+128,r0x0,r0z0,r0x0+64,r0z0+64,2);
        b.ring(2,0,0,n,n,r1x0,r1z0,r1x0+128,r1z0+128,4);
    }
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
