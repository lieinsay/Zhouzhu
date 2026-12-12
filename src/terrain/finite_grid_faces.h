#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <vector>

namespace finite_grid {

struct Point { double x,z; };
struct Segment { Point a,b; };
struct Bounds { double west,north,east,south; };
inline constexpr double EPS=1e-8;

inline Point lerp(Point a,Point b,double t) {return {a.x+(b.x-a.x)*t,a.z+(b.z-a.z)*t};}
inline double cross(Point a,Point b,Point c) {return (b.x-a.x)*(c.z-a.z)-(b.z-a.z)*(c.x-a.x);}
inline bool equal(Point a,Point b) {return std::abs(a.x-b.x)<=EPS && std::abs(a.z-b.z)<=EPS;}

inline bool clip(Segment &s,Bounds b) {
    double lo=0.,hi=1.;
    auto axis=[&](double p,double d,double a,double c){
        if (std::abs(d)<EPS) return p>=a-EPS && p<=c+EPS;
        const double t=(a-p)/d,u=(c-p)/d;
        lo=std::max(lo,std::min(t,u)); hi=std::min(hi,std::max(t,u));
        return lo<=hi+EPS;
    };
    if (!axis(s.a.x,s.b.x-s.a.x,b.west,b.east) || !axis(s.a.z,s.b.z-s.a.z,b.north,b.south)) return false;
    auto snap=[&](Point p){
        if (std::abs(p.x-b.west)<=EPS) p.x=b.west;
        if (std::abs(p.x-b.east)<=EPS) p.x=b.east;
        if (std::abs(p.z-b.north)<=EPS) p.z=b.north;
        if (std::abs(p.z-b.south)<=EPS) p.z=b.south;
        return p;
    };
    s={snap(lerp(s.a,s.b,lo)),snap(lerp(s.a,s.b,hi))};
    return true;
}

struct Faces {
    std::vector<Point> points;
    std::vector<std::array<int,3>> triangles;
};

// Seed the square with its true boundary vertices. Splitting an existing interior edge
// replaces both incident faces. Walking each finite segment embeds its endpoints and
// crossings without creating any extra rectangle-edge vertices.
inline Faces triangulate(Bounds bounds,const std::vector<Segment> &segments,
        const std::vector<Point> &boundary_points={},const std::vector<Point> &interior_points={},bool flip_free_edges=false) {
    Faces result;
    result.points={{bounds.west,bounds.north},{bounds.east,bounds.north},
        {bounds.east,bounds.south},{bounds.west,bounds.south}};
    result.triangles={{0,1,3},{1,2,3}};
    const auto boundary=[&](Point p){
        return p.x==bounds.west || p.x==bounds.east || p.z==bounds.north || p.z==bounds.south;
    };
    auto add=[&](int a,int b,int c) {
        const double det=cross(result.points[a],result.points[b],result.points[c]);
        if (det>EPS*EPS) result.triangles.push_back({a,b,c});
    };
    auto insert=[&](Point p) {
        for (size_t i=0;i<result.points.size();++i) if (equal(result.points[i],p)) return int(i);
        int id=-1;
        // Only the faces present before insertion can contain this point in their interior.
        const size_t before=result.triangles.size();
        for (size_t k=0;k<before;++k) {
            const auto t=result.triangles[k];
            std::array<double,3> edges{};
            for (int i=0;i<3;++i) edges[i]=cross(result.points[t[i]],result.points[t[(i+1)%3]],p);
            if (*std::min_element(edges.begin(),edges.end()) < -EPS) continue;
            if (id<0) {id=int(result.points.size()); result.points.push_back(p);}
            result.triangles[k]={-1,-1,-1};
            for (int i=0;i<3;++i)
                if (edges[i]>EPS) add(t[i],t[(i+1)%3],id);
        }
        result.triangles.erase(std::remove_if(result.triangles.begin(),result.triangles.end(),
            [](const auto &t){return t[0]<0;}),result.triangles.end());
        return id;
    };
    std::vector<Segment> clipped;
    std::vector<Point> edge=boundary_points;
    for (auto s:segments) if (clip(s,bounds)) {
        for (auto p:{s.a,s.b}) if (boundary(p)) edge.push_back(p);
        if (!equal(s.a,s.b)) clipped.push_back(s);
    }
    std::sort(edge.begin(),edge.end(),[](Point a,Point b){return std::pair<double,double>{a.x,a.z}<std::pair<double,double>{b.x,b.z};});
    for (auto p:edge) insert(p);
    for (auto p:interior_points) insert(p);
    for (const auto &s:clipped) {
        int at=insert(s.a),end=insert(s.b);
        if (at<0 || end<0 || at==end) continue;
        // Each step follows one triangle incident to the current vertex.
        const size_t limit=2*result.triangles.size()+1;
        for (size_t walked=0;walked<limit && at!=end;++walked) {
            const Point a=result.points[at],b=result.points[end];
            const double dx=b.x-a.x,dz=b.z-a.z;
            double best=1.+EPS;
            int existing=-1, left=-1, right=-1;
            Point hit{};
            for (const auto &t:result.triangles) for (int i=0;i<3;++i) if (t[i]==at) {
                const int u=t[(i+1)%3],v=t[(i+2)%3];
                for (int id:{u,v}) {
                    const auto p=result.points[id];
                    const double f=((p.x-a.x)*dx+(p.z-a.z)*dz)/(dx*dx+dz*dz);
                    if (std::abs(cross(a,b,p))<=EPS && f>EPS && f<best) {
                        best=f; existing=id;
                    }
                }
                const Point c=result.points[u],d=result.points[v];
                const double ex=d.x-c.x,ez=d.z-c.z,det=dx*ez-dz*ex;
                if (std::abs(det)<=EPS*EPS) continue;
                const double f=((c.x-a.x)*ez-(c.z-a.z)*ex)/det;
                const double g=((c.x-a.x)*dz-(c.z-a.z)*dx)/det;
                if (f>EPS && f<best && f<1.-EPS && g>EPS && g<1.-EPS) {
                    hit=lerp(a,b,f); best=f; existing=-1; left=u; right=v;
                }
            }
            if (best>1.) break;
            // 地面密集平行岸线会反复穿过剖分临时对角线。凸四边形内直接翻边，
            // 只在真交叉或非凸情形插入新床面样点，已嵌入的折线不得翻掉。
            if (flip_free_edges && existing<0 && left>=0) {
                const Point l=result.points[left],r=result.points[right];
                bool locked=false;
                for (const auto &prev:clipped) {
                    if (&prev==&s) break;
                    if (std::abs(cross(prev.a,prev.b,l))<=EPS && std::abs(cross(prev.a,prev.b,r))<=EPS &&
                            (hit.x-prev.a.x)*(hit.x-prev.b.x)+(hit.z-prev.a.z)*(hit.z-prev.b.z)<=EPS) {
                        locked=true; break;
                    }
                }
                if (!locked) {
                    std::array<int,3> *first=nullptr,*second=nullptr;
                    int opposite=-1;
                    for (auto &t:result.triangles) for (int i=0;i<3;++i) {
                        if (t[i]==left && t[(i+1)%3]==right) first=&t;
                        if (t[i]==right && t[(i+1)%3]==left) {second=&t;opposite=t[(i+2)%3];}
                    }
                    if (first && second && cross(a,l,result.points[opposite])>EPS && cross(a,result.points[opposite],r)>EPS) {
                        *first={at,left,opposite}; *second={at,opposite,right};
                        continue;
                    }
                }
            }
            const int next=existing>=0 ? existing : insert(hit);
            if (next<0 || next==at) break;
            at=next;
        }
    }
    return result;
}
}
