// 全节点共同的容量压力；候选邻域仅加速，全部节点对决定最终可用域。
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <vector>
#include "skyisle/island/territory.hpp"

namespace skyisle::island::detail {
using Point=std::array<double,2>;
using Polygon=std::vector<Point>;
inline void clip_into(const Polygon& p,double ux,double uy,double b,Polygon& out) {
    out.clear();if(p.empty())return;
    auto a=p.back();double fa=a[0]*ux+a[1]*uy-b;
    for(const auto& c:p) {
        const double fc=c[0]*ux+c[1]*uy-b;
        if((fa<=0)!=(fc<=0)) {const double t=fa/(fa-fc);out.push_back({a[0]+t*(c[0]-a[0]),a[1]+t*(c[1]-a[1])});}
        if(fc<=0)out.push_back(c);a=c;fa=fc;
    }
}

inline Polygon clip_polygon(const Polygon& p,double ux,double uy,double b) {
    Polygon out;
    clip_into(p,ux,uy,b,out);
    return out;
}
inline double polygon_area(const Polygon& p) {
    double sum=0;if(p.empty())return 0;auto a=p.back();
    for(const auto& b:p){sum+=a[0]*b[1]-a[1]*b[0];a=b;}return .5*std::fabs(sum);
}
inline double polygon_radius(const Polygon& p) {double r=0;for(const auto& q:p)r=std::max(r,std::hypot(q[0],q[1]));return r;}
inline double spherical_bound(double t,double distance,double gap,double radius,double extent) {
    const double plain=t-.5*gap;
    if(extent<=0)return plain;
    if(!(extent<.5*PI*radius))throw std::runtime_error("群界容量：球面包络超过局部半球");
    const double half=distance/(2*radius),ct=std::cos(half);
    // 共同分界的小圆：N=(up_j-up_i)/|差|，N·p=sin((t-d/2)/R)。
    // 两侧在 asin(N·p) 上各退半 gap；界值用 sec(B/R) 作保守内近似。
    const double alpha=std::clamp((t-.5*distance)/radius,-.5*PI+.5*gap/radius,.5*PI-.5*gap/radius);
    // 整个半径 B 球冠的最大有向角为 B/R-d/(2R)。远面若已在域外，
    // 无须施加 GN 内近似（近对跖时该近似会无谓地把整片安全域排除）。
    if(radius*(alpha+half)-.5*gap>=extent)return plain;
    if(ct<=1e-12)throw std::runtime_error("群界容量：精确对跖的活跃群界需独立球面处理");
    const double threshold=std::sin(alpha-.5*gap/radius);
    const double scale=threshold<0?1./std::cos(extent/radius):1.;
    const double gnomonic=radius*(std::sin(half)+threshold*scale)/ct;
    const double factor=extent/(radius*std::tan(extent/radius));
    return std::min(plain,gnomonic*(gnomonic>=0?factor:1.));
}
std::vector<Limit> exclusion_limits(const PlanetView& pv,size_t node,double extent_km);

// 保留 40 次二分的离散网格。割线只定位子区间，区间两端必须用真实面积验证，
// 最后若干步沿用二分，防止贴近目标时浮点舍入改变收敛轨迹。
template<class Area>
inline double pressure_for_area(double lo,double hi,double low_area,double high_area,double target,const Area& area) {
    constexpr int finish=6;
    constexpr double units=0x1p40; // 2^40，基准二分的网格数
    const double span=hi-lo;
    int remaining=40;
    // 压力从零开始，扩区从 1 km 逐次加倍。仅在全部网格点能用 double
    // 精确表示时预测。否则以及退化、未能夹住目标时，都从原始区间开始。
    // 2^13 × 2^40 = 2^53，恰好是 double 可连续表示的整数上界。
    if(lo>=0. && hi<=0x1p13 && std::floor(lo*units)==lo*units && span>=1. && std::floor(span)==span) {
        const double cell=span*(1<<finish)/units;
        double left=lo,right=hi,x0=lo,x1=hi,y0=low_area,y1=high_area;
        for(int i=0;i<8;++i) {
            if(!((y1-y0)*(x1-x0)>0.))break;
            const double predicted=x1+(target-y1)*(x1-x0)/(y1-y0);
            if(!(predicted>=left-cell && predicted<=right+cell))break;
            const double x=std::clamp(lo+cell*std::round((predicted-lo)/cell),left+cell,right-cell);
            const double y=area(x);
            if(y<target)left=x;else right=x;
            if(right-left==cell) {
                lo=left;hi=right;remaining=finish;
                break;
            }
            x0=x1;y0=y1;x1=x;y1=y;
        }
    }
    for(int k=0;k<remaining;++k) {
        const double mid=.5*(lo+hi);
        if(area(mid)<target)lo=mid;else hi=mid;
    }
    return hi;
}

class CapacitySolver {
    const PlanetView& pv_;double R_,gap_,reach_,reach_km_,box_;
    size_t n_;
    std::vector<double> lat_,lon_,sl_,cl_,r_,x_,y_;
    // 弦长 <= 大圆距离。界值附近留出远大于 acos 在两极的双精度误差带，
    // 近对、重合点及退化输入仍走原精确判定。此处只作排除，不代替距离或限界。
    bool farther(size_t i,size_t j,double km) const {
        const double dx=x_[i]-x_[j],dy=y_[i]-y_[j],dz=sl_[i]-sl_[j];
        const double limit=km/R_+1e-6;
        return km>=0 && dx*dx+dy*dy+dz*dz>limit*limit;
    }
    std::vector<std::vector<Limit>> edges_,exclusions_,active_;
    // 只用于构造裁剪加速表的压力包络，不限制求解。超过包络后回到全边表。
    static constexpr double pressure_window=128.;
    void reduce_prefixes() {
        active_.resize(n_);
        for(size_t i=0;i<n_;++i) {
            Polygon outside={{-box_,-box_},{box_,-box_},{box_,box_},{-box_,box_}},next;
            double radius=polygon_radius(outside);
            for(const auto& e:edges_[i]) {
                // 0 <= 双方压力 <= P。前缀各面外放 P 给出所有候选多边形的外包络。
                // 即使本面内收 P 仍远于该包络，球面修正也不会激活它。按原次序保留其余面。
                const double base=e.limit_km-.5*gap_;
                if(base-pressure_window>radius+1e-6)continue;
                active_[i].push_back(e);
                clip_into(outside,e.ux,e.uy,base+pressure_window,next);
                outside.swap(next);
                radius=polygon_radius(outside);
            }
        }
    }
    // 单位球上分箱。箱内保留原群号，只排除两侧边界都不可能触及的整箱。
    struct Bin {
        std::vector<size_t> ids,changed;
        double x,y,z,radius=0,min_r=0,max_r=0,max_pressure=0,max_reach=0;
    };
    std::vector<Bin> bins_;
    std::vector<Polygon> previous_;
    std::vector<double> previous_pressure_,previous_radius_;
    // 缓存当前压力下的投影。试探压力的多边形单独计算，不能写入这里。
    struct Region {
        bool flat_valid=false, surface_valid=false;
        double extent=0,area=0;
        Polygon surface;
        void invalidate(){flat_valid=surface_valid=false;}
    };
    std::vector<Region> regions_;
    CapacityModel result_;
    Limit pair(size_t i,size_t j,double d) const {
        const double dl=lon_[j]-lon_[i];
        const double az=std::atan2(std::sin(dl)*cl_[j],cl_[i]*sl_[j]-sl_[i]*cl_[j]*std::cos(dl));
        return {int64_t(j),d,std::sin(az),std::cos(az),d*r_[i]/(r_[i]+r_[j])};
    }
    double distance(size_t i,size_t j) const {
        return R_*std::acos(clip(sl_[i]*sl_[j]+cl_[i]*cl_[j]*std::cos(lon_[j]-lon_[i]),-1.,1.));
    }
    bool add(size_t i,const Limit& L) {
        for(const auto& e:edges_[i])if(e.node==L.node)return false;
        if(!regions_.empty())regions_[i].invalidate();
        edges_[i].push_back(L);
        if(!active_.empty())active_[i].push_back(L);
        return true;
    }
    double bound(size_t i,const Limit& L,double own,bool spherical) const {
        return spherical_bound(L.limit_km+own-result_.pressure_km[L.node],L.dist_km,gap_,R_,spherical?result_.radius_bound_km[i]:0.);
    }
    void clip_region(size_t i,double own,bool spherical,Polygon& p,Polygon& next) const {
        p={{-box_,-box_},{box_,-box_},{box_,box_},{-box_,box_}};
        const auto& candidates=active_.empty()||own>pressure_window?edges_[i]:active_[i];
        for(const auto& e:candidates){
            clip_into(p,e.ux,e.uy,bound(i,e,own,spherical),next);
            p.swap(next);
        }
        // 有效面积必须扣除禁区。无压力的固定边不参与邻群索引，也不向对侧转移压力。
        // 平面外包络仍按完整邻域更新，保证球冠支撑线覆盖所有可达位置。
        if(spherical && !exclusions_.empty())for(const auto& e:exclusions_[i]){
            clip_into(p,e.ux,e.uy,e.limit_km,next);
            p.swap(next);
        }
    }
    Polygon polygon(size_t i,double own,bool spherical) const {
        Polygon p,next;
        clip_region(i,own,spherical,p,next);
        return p;
    }
    double planar_extent(size_t i) {
        auto& r=regions_[i];
        if(!r.flat_valid) {
            r.extent=polygon_radius(polygon(i,result_.pressure_km[i],false));
            r.flat_valid=true;
        }
        return r.extent;
    }
    const Region& surface(size_t i) {
        auto& r=regions_[i];
        if(!r.surface_valid) {
            r.surface=polygon(i,result_.pressure_km[i],true);
            r.area=polygon_area(r.surface);
            r.surface_valid=true;
        }
        return r;
    }
    // 全 pair 证书：新压力或剪裁后原 reach 以外的面若能切到当前域，双方同时加入。
    int certify(bool spherical) {
        std::vector<Polygon> polys(n_);std::vector<double> extents(n_);
        for(size_t i=0;i<n_;++i){polys[i]=spherical?surface(i).surface:polygon(i,result_.pressure_km[i],false);extents[i]=polygon_radius(polys[i]);}
        // 一对群的判定只取决于双方多边形、压力和球冠包络。与上轮结束时逐项相同才复用。
        std::vector<uint8_t> changed(n_,1);
        if(spherical && !previous_.empty())for(size_t i=0;i<n_;++i)
            changed[i]=result_.pressure_km[i]!=previous_pressure_[i] ||
                       result_.radius_bound_km[i]!=previous_radius_[i] || polys[i]!=previous_[i];
        const auto reach0=[&](size_t i){
            const double a=std::max(extents[i]+1e-8,spherical?result_.radius_bound_km[i]:0.);
            return a+.5*gap_-result_.pressure_km[i];
        };
        // 本轮中平面只会继续裁小，初始外包络始终是上界。压力只在轮间更新。
        for(auto& b:bins_) {
            b.max_pressure=0.;b.max_reach=0.;
            b.changed.clear();
            for(size_t j:b.ids) {
                if(changed[j])b.changed.push_back(j);
                b.max_pressure=std::max(b.max_pressure,result_.pressure_km[j]);
                b.max_reach=std::max(b.max_reach,reach0(j));
            }
        }
        int added=0;
        auto cuts=[&](size_t i,const Limit& e) {
            const double b=bound(i,e,result_.pressure_km[i],spherical);
            if(b>=extents[i]+1e-8)return false;
            for(const auto& p:polys[i])if(p[0]*e.ux+p[1]*e.uy>b+1e-8)return true;
            return false;
        };
        std::vector<size_t> candidates;
        for(size_t i=0;i<n_;++i) {
          candidates.clear();
          // 第一轮大量域仍然敞开，分箱往往收集几乎所有节点。直接按序访问，
          // 后续各轮再使用收紧后的球冠和变动筛选。
          if(!result_.certificates) {
              for(size_t j=i+1;j<n_;++j)candidates.push_back(j);
          } else for(const auto& b:bins_) {
            const auto& ids=changed[i]?b.ids:b.changed;
            if(ids.empty()||ids.back()<=i)continue;
            if(gap_>=0 && r_[i]>0 && b.min_r>0) {
                // 对下方逐对 reach 的两项各取箱内上界。弦长下界也超过上界才跳过。
                const double a=(1.+b.max_r/r_[i])*(reach0(i)+b.max_pressure);
                const double c=(1.+r_[i]/b.min_r)*(b.max_reach+result_.pressure_km[i]);
                const double limit=std::max(a,c)/R_+b.radius+2e-6;
                const double x=x_[i]-b.x,y=y_[i]-b.y,z=sl_[i]-b.z;
                if(x*x+y*y+z*z>limit*limit)continue;
            }
            for(const size_t j:ids)if(j>i)candidates.push_back(j);
          }
          // 与全量遍历的裁剪顺序一致。
          if(result_.certificates)std::sort(candidates.begin(),candidates.end());
          for(const size_t j:candidates) {
            // 两侧的平面界都在当前多边形和球冠之外时，spherical_bound 也只返回
            // 平面界。反解两侧的最远可能切入距离，保留所有未能排除的原始节点对。
            if (r_[i]>0 && r_[j]>0 && gap_>=0) {
                const double offset=result_.pressure_km[i]-result_.pressure_km[j];
                const double ai=std::max(extents[i]+1e-8,spherical?result_.radius_bound_km[i]:0.);
                const double aj=std::max(extents[j]+1e-8,spherical?result_.radius_bound_km[j]:0.);
                const double reach=(r_[i]+r_[j])*std::max((ai+.5*gap_-offset)/r_[i],(aj+.5*gap_+offset)/r_[j]);
                if(farther(i,j,reach))continue;
            }
            const double d=distance(i,j);if(d<1e-8)throw std::runtime_error("群界容量：重复群中心");
            // 先按最小可能 plane 距离排除，不计算无关远方的方位角。
            const double t=d*r_[i]/(r_[i]+r_[j]);
            const double a=spherical_bound(t+result_.pressure_km[i]-result_.pressure_km[j],d,gap_,R_,spherical?result_.radius_bound_km[i]:0.);
            const double b=spherical_bound(d-t+result_.pressure_km[j]-result_.pressure_km[i],d,gap_,R_,spherical?result_.radius_bound_km[j]:0.);
            if(a>=extents[i]+1e-8&&b>=extents[j]+1e-8)continue;
            const auto li=pair(i,j,d),lj=pair(j,i,d);
            if(cuts(i,li)||cuts(j,lj)) {
                const bool ai=add(i,li),aj=add(j,lj);if(ai||aj)++added;
                // 证书本身只收紧域；立刻更新，不能继续对未闭合的旧 box
                // 加入数千个已被刚加入近面排除的远面。
                if(ai){polys[i]=clip_polygon(polys[i],li.ux,li.uy,bound(i,li,result_.pressure_km[i],spherical));extents[i]=polygon_radius(polys[i]);}
                if(aj){polys[j]=clip_polygon(polys[j],lj.ux,lj.uy,bound(j,lj,result_.pressure_km[j],spherical));extents[j]=polygon_radius(polys[j]);}
            }
        }
        }
        if(spherical) {
            previous_=std::move(polys);
            previous_pressure_=result_.pressure_km;
            previous_radius_=result_.radius_bound_km;
        }
        ++result_.certificates;result_.added_pairs+=added;return added;
    }
    double required(size_t i) const {
        const double th=result_.radius_bound_km[i]/R_;
        const double jac=th>0?std::sin(th)/th:1.;
        return pv_.isl_area[i]/pv_.land_frac_cap/jac;
    }
public:
    CapacitySolver(const PlanetView& pv,double gap,double reach,double reach_km)
      :pv_(pv),R_(pv.surface_radius_km>0?pv.surface_radius_km:pv.radius_km),gap_(gap),reach_(reach),reach_km_(reach_km),box_(.5*PI*R_),n_(pv.isl_lat.size()) {
        if(!(pv.land_frac_cap>0&&pv.land_frac_cap<1))throw std::invalid_argument("群界容量：land_frac_cap 须在(0,1)内");
        lat_.resize(n_);lon_.resize(n_);sl_.resize(n_);cl_.resize(n_);r_.resize(n_);edges_.resize(n_);
        result_.pressure_km.assign(n_,0);result_.radius_bound_km.assign(n_,0);
        for(size_t i=0;i<n_;++i){lat_[i]=pv.isl_lat[i]*PI/180.;lon_[i]=pv.isl_lon[i]*PI/180.;sl_[i]=std::sin(lat_[i]);cl_[i]=std::cos(lat_[i]);r_[i]=std::sqrt(pv.isl_area[i]/PI);}
        x_.resize(n_);y_.resize(n_);
        for(size_t i=0;i<n_;++i){x_[i]=cl_[i]*std::cos(lon_[i]);y_[i]=cl_[i]*std::sin(lon_[i]);}
        std::map<std::array<int,3>,size_t> lookup;
        for(size_t i=0;i<n_;++i) {
            const std::array<int,3> k={int(std::floor(4*x_[i])),int(std::floor(4*y_[i])),int(std::floor(4*sl_[i]))};
            const auto [it,fresh]=lookup.emplace(k,bins_.size());
            if(fresh)bins_.push_back({{},{},(k[0]+.5)/4.,(k[1]+.5)/4.,(k[2]+.5)/4.,0.,r_[i],r_[i]});
            auto& b=bins_[it->second];b.ids.push_back(i);
            b.min_r=std::min(b.min_r,r_[i]);b.max_r=std::max(b.max_r,r_[i]);
            b.radius=std::max(b.radius,std::hypot(x_[i]-b.x,y_[i]-b.y,sl_[i]-b.z));
        }
        for(size_t i=0;i<n_;++i)for(size_t j=i+1;j<n_;++j) {
            if(farther(i,j,reach_*(r_[i]+r_[j])+reach_km_))continue;
            const double d=distance(i,j);
            if(d<=reach_*(r_[i]+r_[j])+reach_km_){add(i,pair(i,j,d));add(j,pair(j,i,d));}
        }
        for(auto& es:edges_)std::stable_sort(es.begin(),es.end(),[](const auto& a,const auto& b){return a.dist_km<b.dist_km;});
    }
    CapacityModel solve() {
        const bool trace=std::getenv("SKYISLE_CAPACITY_TRACE")!=nullptr;
        while(true){const int added=certify(false);if(trace)std::fprintf(stderr,"capacity initial added=%d\n",added);if(!added)break;}
        // 人口稀少的独立 probe 可以是不闭合的域；完整行星须在局部半球内闭合。
        if(n_<4){
            result_.boundaries=edges_;
            for(size_t i=0;i<n_;++i) {
                auto& es=result_.boundaries[i];
                for(auto& e:es)e.limit_km-=gap_*.5;
                const auto caps=exclusion_limits(pv_,i,0.);
                es.insert(es.end(),caps.begin(),caps.end());
            }
            return result_;
        }
        if(!pv_.exclusion_caps.empty())exclusions_.resize(n_);
        if(gap_>=0.)reduce_prefixes();
        regions_.resize(n_);
        // 二分试探时只取面积，复用两块裁剪缓冲区。缓存和最终结果独立持有各自的顶点。
        Polygon trial,scratch;
        for(int outer=0;outer<64;++outer) {
            if(trace){size_t count=0;for(const auto& e:edges_)count+=e.size();std::fprintf(stderr,"capacity outer=%d edges=%zu\n",outer,count);}
            for(size_t i=0;i<n_;++i) {
                const double extent=planar_extent(i);
                if(extent>=box_*.999)throw std::runtime_error("群界容量：全节点域未在局部半球闭合");
                if(extent>result_.radius_bound_km[i]+1e-8 || !outer) {
                    if(extent>result_.radius_bound_km[i]+1e-8)result_.radius_bound_km[i]=extent;
                    regions_[i].surface_valid=false;
                    if(!exclusions_.empty())exclusions_[i]=exclusion_limits(pv_,i,result_.radius_bound_km[i]);
                }
            }
            const auto area=[&](size_t i){return surface(i).area;};
            bool converged=false;
            for(int turn=0;turn<512;++turn) {
                for(size_t i=0;i<n_;++i) {
                    const double target=required(i);
                    const double have=area(i);
                    if(have>=target*(1.-1e-10))continue;
                    const auto measure=[&](double pressure) {
                        clip_region(i,pressure,true,trial,scratch);
                        return polygon_area(trial);
                    };
                    double lo=result_.pressure_km[i],hi=lo+1.,available=measure(hi);
                    while(available<target) {
                        hi=lo+2*(hi-lo);
                        if(hi-lo>R_)throw std::runtime_error("群界容量：可用域面积不能收敛");
                        available=measure(hi);
                    }
                    hi=pressure_for_area(lo,hi,have,available,target,measure);
                    result_.pressure_km[i]=hi;
                    if(hi>pressure_window)active_.clear();
                    regions_[i].invalidate();
                    for(const auto& e:edges_[i])regions_[e.node].invalidate();
                }
                ++result_.sweeps;double worst=0;
                for(size_t i=0;i<n_;++i)worst=std::min(worst,area(i)/required(i)-1.);
                result_.worst_relative=worst;
                if(trace&&turn%16==0)std::fprintf(stderr,"capacity turn=%d residual=%.12g pressure=%.6f\n",turn,worst,*std::max_element(result_.pressure_km.begin(),result_.pressure_km.end()));
                if(worst>=-1e-9){converged=true;break;}
            }
            if(!converged)throw std::runtime_error("群界容量：共享压力残差未收敛");
            const int new_faces=certify(true);
            if(new_faces)continue;
            bool enclosed=true;
            for(size_t i=0;i<n_;++i)if(planar_extent(i)>result_.radius_bound_km[i]+1e-8)enclosed=false;
            if(!enclosed)continue;
            active_.clear();
            for(auto& es:edges_)std::stable_sort(es.begin(),es.end(),[](const auto& a,const auto& b){return a.dist_km!=b.dist_km?a.dist_km<b.dist_km:a.node<b.node;});
            result_.boundaries=edges_;result_.usable_area_km2.resize(n_);
            for(size_t i=0;i<n_;++i) {
                const double th=result_.radius_bound_km[i]/R_,jac=th>0?std::sin(th)/th:1.;
                const auto poly=polygon(i,result_.pressure_km[i],true);
                result_.usable_area_km2[i]=polygon_area(poly)*jac;
                for(auto& e:result_.boundaries[i])e.limit_km=bound(i,e,result_.pressure_km[i],true);
                auto& out=result_.boundaries[i];
                out.erase(std::remove_if(out.begin(),out.end(),[&](const Limit& e){
                    for(const auto& p:poly)if(std::fabs(p[0]*e.ux+p[1]*e.uy-e.limit_km)<=1e-7)return false;return true;
                }),out.end());
                if(!exclusions_.empty())out.insert(out.end(),exclusions_[i].begin(),exclusions_[i].end());
                out.shrink_to_fit();
            }
            // 所有式仅依赖λ差，固定 minλ=0 的规范，不改变任何共享边。
            const double gauge=*std::min_element(result_.pressure_km.begin(),result_.pressure_km.end());
            for(auto& x:result_.pressure_km)x-=gauge;
            result_.max_pressure_km=*std::max_element(result_.pressure_km.begin(),result_.pressure_km.end());
            return std::move(result_);
        }
        throw std::runtime_error("群界容量：新活跃面与球面包络未稳定");
    }
};
} // namespace skyisle::island::detail
