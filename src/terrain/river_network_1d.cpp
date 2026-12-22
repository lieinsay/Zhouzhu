#include "tiled_macro_state.h"
#include "island_body_view.h"
#include "skyisle/island/island_body_survey.hpp"

namespace swe {

// 按实床满岸范围切开主槽与左右漫滩。主槽每 16 m 链距再切一次，
// 跨格、跨页、支流接合均保留实际相接的面，绝不跨越无陆地的断口。
void MacroTile::partition_rivers(HydraulicTable &t,const MacroTerrain &terrain,
        const std::vector<double> &depth,std::vector<RiverSite> &tags) {
    constexpr int n=sites;
    tags.resize(n*n);
    std::array<bool,cells*cells> invalid{};
    for (int k=0;k<n*n;++k) {
        const auto &s=t.sites_[k];
        if (s.bed.dam || s.bed.edited || s.bed.through_void)
            invalid[k/n/16*cells+k%n/16]=true;
    }
    bool any=false;
    for (int k=0;k<n*n;++k) {
        const auto &s=t.sites_[k];
        if (s.zone<0) continue;
        // 改地使旧河轴分区失效。凿穿格周围仍有支撑的湖床保留湖号，
        // 实际是否共库由新床湿槛和水头连通性判定。
        if (invalid[t.zones_[s.zone].cell]) {
            if (terrain.opening && depth[k]>0. && !s.bed.edited && !s.bed.dam) {
                const double x=grid_.west_m+2*(k%n)+1,z=grid_.north_m+2*(k/n)+1;
                const auto &o=*terrain.opening;
                tags[k].lake=island_body_water_at(o,x,z,o.body->sample_surface(x,z),s.bed.bed_y).lake;
            }
            continue;
        }
        const double x=grid_.west_m+2*(k%n)+1,z=grid_.north_m+2*(k/n)+1;
        auto &tag=tags[k];
        if (terrain.river_site) tag=terrain.river_site(x,z);
        else if (depth[k]>0 || s.bed.river_tx || s.bed.river_tz) {
            const auto &o=*terrain.opening;
            const auto sf=o.body->sample_surface(x,z);
            if (depth[k]>0.) tag.lake=island_body_water_at(o,x,z,sf,s.bed.bed_y).lake;
            if (tag.lake<0 && sf.reach_id>=0) {
                const auto &r=o.body->reaches.at(sf.reach_id);
                const auto a=skyisle::island::sample_river_axis(r,sf.reach_s_m);
                const auto &l=r.stations[a.next-1],&h=r.stations[a.next];
                const double width=l.w_bf_m+(h.w_bf_m-l.w_bf_m)*a.fraction;
                if (std::abs(sf.reach_n_m)<=.5*width || s.bed.subcell)
                    tag={sf.reach_id,sf.reach_s_m,a.nz,-a.nx};
            }
        }
        any|=tag.reach>=0;
    }
    if (!any) return;
    std::vector<HydraulicZone> parts;
    std::vector<int> owner(n*n,-1);
    for (int c=0;c<cells*cells;++c) {
        auto &cell=t.cells_[c];
        cell.first_zone=int(parts.size());
        cell.east={}; cell.south={};
        const int origin=(c/cells*n+c%cells)*16;
        for (int j=0;j<256;++j) {
            const int seed=origin+j/16*n+j%16;
            const auto &a=tags[seed];
            if (owner[seed]>=0 || t.sites_[seed].zone<0) continue;
            const int id=int(parts.size());
            parts.push_back({c,{}});
            auto &curve=parts.back().storage;
            int queue[256]={seed},end=1;
            owner[seed]=id;
            for (int head=0;head<end;++head) {
                const int k=queue[head];
                const auto &s=t.sites_[k];
                const double w=s.section.hi-s.section.lo;
                curve.add(s.bed.bed_y,4*w);
                curve.add(s.bed.bed_y+s.section.bank_m,4*(1.-w));
                const auto join=[&](int l,bool closed) {
                    if (closed || owner[l]>=0 || t.sites_[l].zone<0) return;
                    const auto &b=tags[l];
                    if (a.reach!=b.reach) return;
                    if (a.reach<0) {
                        if (t.sites_[seed].zone!=t.sites_[l].zone) return;
                    } else if (std::floor(a.station_m/16.)!=std::floor(b.station_m/16.)) return;
                    queue[end++]=l;
                    owner[l]=id;
                };
                const auto &wall=s.bed.blocked;
                if (k%16) join(k-1,wall.west || t.sites_[k-1].bed.blocked.east);
                if (k%16!=15) join(k+1,wall.east || t.sites_[k+1].bed.blocked.west);
                if (k/n%16) join(k-n,wall.north || t.sites_[k-n].bed.blocked.south);
                if (k/n%16!=15) join(k+n,wall.south || t.sites_[k+n].bed.blocked.north);
            }
            curve.finish();
        }
        cell.end_zone=int(parts.size());
    }
    for (int k=0;k<n*n;++k) t.sites_[k].zone=owner[k];
    t.zones_=std::move(parts);
    t.links_.clear();
    t.build_links();
}

void RiverSection::add(RiverSite tag,const HydraulicSite &s,double offset) {
    reach=tag.reach;
    tx+=tag.tx; tz+=tag.tz; center+=tag.station_m;
    if (!sections.empty() || s.section.bank_m>0.) {
        if (sections.empty()) sections.resize(strips.size());
        sections.push_back(s.section);
    }
    strips.push_back({s.bed.bed_y,offset,s.bed.manning_n,tag.station_m,s.bed.exposed_drag()});
}

void RiverSection::finish() {
    strips.shrink_to_fit();
    sections.shrink_to_fit();
    const double norm=std::hypot(tx,tz);
    if (!(norm>0)) throw std::domain_error("SWE: invalid reach tangent");
    tx/=norm; tz/=norm;
    center/=strips.size();
    double lo=center,hi=center,xx=0,xy=0;
    for (const auto &s:strips) {
        lo=std::min(lo,s.station);
        hi=std::max(hi,s.station);
        const double d=s.station-center;
        xx+=d*d; xy+=d*s.offset;
    }
    length=hi-lo+2.;
    // 端点以格心取样。两端各半格的压差已由过面 HLL 积分，段内
    // 水头落差只能计入首末格心之间的长度，避免把 2 m 的纵降计算两次。
    if (xx>0 && hi-lo>=2.) slope=-xy/xx*((hi-lo)/length);
}

void RiverSection::resist(State &p,double eta,double weight,double g,double dt) const {
    if (p.h<=0 || (!p.hu && !p.hv)) return;
    double area=0,perimeter=0,k=0;
    for (const auto &s:strips) {
        const double h=eta+weight*s.offset-s.bed;
        if (h<=0) continue;
        const double radius=sections.empty()?h:sections[&s-strips.data()].hydraulic_radius(h,2.);
        const double a=4.*(sections.empty()?h:sections[&s-strips.data()].stored_depth(h))/length;
        const double n=std::sqrt(s.n*s.n+s.drag.extra_n2(radius));
        if (!n) return;
        area+=a;
        perimeter+=a/radius;
        k+=a*std::cbrt(radius*radius)/n;
    }
    if (k>0) {
        const double r=area/perimeter;
        apply_manning(p,r,area*std::cbrt(r*r)/k,g,dt);
    }
}

// HLL 的两个特征界。动量通量以截面平均速度闭合（β=1）。
// 通过平移两侧静压，gI2 与 gAS0 的几何部分和常水位压力严格抵消。
RiverFlux saint_venant(double al,double ar,double ul,double ur,double vl,double vr,
                       double cl,double cr,double dp) {
    if (!(al>0 || ar>0)) return {};
    double sl=std::min(ul-cl,ur-cr),sr=std::max(ul+cl,ur+cr);
    if (!ar) {sl=ul-cl;sr=ul+2.*cl;}
    if (!al) {sr=ur+cr;sl=ur-2.*cr;}
    // 超临界入射且对岸稀疏波无法追上时，只有上游特征进入断面。
    if (al && ar) {
        const double l=std::sqrt(al),r=std::sqrt(ar);
        const double u=(l*ul+r*ur)/(l+r),c=std::sqrt(.5*(cl*cl+cr*cr));
        if (ul>=cl && u>=c) sl=0;
        if (ur<=-cr && u<=-c) sr=0;
    }
    sl=std::min(0.,sl); sr=std::max(0.,sr);
    const double wl=sr/(sr-sl),wr=-sl/(sr-sl);
    const double left=al*(ul-sl),right=ar*(sr-ur);
    const double ql=wl*left,qr=-wr*right;
    const double adv=ql*ul+qr*ur;
    // 扇内 Q*/A*=(sr·left+sl·right)/(left+right)，天然在两条特征线之间。
    // 扇外取对应的完整入射态，绝不把另一侧快干的湿带面积用作分母。
    const double area=sl==0?al:sr==0?ar:(left+right)/(sr-sl);
    return {ql+qr,adv+wr*dp,adv-wl*dp,ql*vl+qr*vr,std::max(-sl,sr),area};
}

namespace tiled {
void Face::solve_river() {
    const auto &profile=link->profile;
    const bool x=link->along_x;
    if (bank.side) {
        const bool left=bool(a->bed->river);
        const auto *river=left?a:b;
        const auto *plain=left?b:a;
        if (!bank.crest.triggered(river->level.stage_m) &&
                plain->level.stage_m<=profile.opening(!left)) {
            flux={};
            return;
        }
    }
    const auto speed=[&](Zone *z,bool normal) {
        if (!z || !z->volume) return 0.;
        return x==normal ? z->velocity.vx() : z->velocity.vz();
    };
    double al=0,ar=0,wl=0,wr=0,dp=0;
    // 两侧任一湿润即参加特征波传播，重叠部分只算一遍。
    // CFL 与 HLL 用同一实测条带，不能把斜穿格角的窄开口统一放大到整格。
    p.width_m=0.;
    for (const auto &band:profile.bands()) {
        const double l=a && a->volume>0?std::max(0.,profile.local(true,band,a->level.stage_m)-band.sill_m):0.;
        const double r=b && b->volume>0?std::max(0.,profile.local(false,band,b->level.stage_m)-band.sill_m):0.;
        if (l>0. || r>0.) p.width_m+=band.width_m;
        al+=band.width_m*l; ar+=band.width_m*r;
        if (l>0) wl+=band.width_m;
        if (r>0) wr+=band.width_m;
        dp+=.5*gravity*band.width_m*(r-l)*(r+l);
    }
    flux=saint_venant(al,ar,speed(a,true),speed(b,true),speed(a,false),speed(b,false),
        wl?std::sqrt(gravity*al/wl):0.,wr?std::sqrt(gravity*ar/wr):0.,dp);
    if (!a || !b) {
        // 自由跌水用向外稀疏波。湿口门的切向动量也随水离开。
        if ((a && flux.discharge<0) || (b && flux.discharge>0)) flux={};
    }
}

void Face::transport(double dt) {
    const double q=flux.discharge;
    const auto *donor=q>0?a:b;
    const double scale=q!=0 ? trial/q : dt;
    if (q!=0 && !donor) throw std::logic_error("SWE: missing river donor");
    for (auto *z:{a,b}) if (z && z->bed->river) {
        const double sign=z==a ? -scale : scale;
        const double normal=z==a?flux.left:flux.right;
        z->mx+=sign*(link->along_x?normal:flux.tangent);
        z->mz+=sign*(link->along_x?flux.tangent:normal);
    }
    if (bank.side) bank.accept(a->bed->river ? trial : -trial);
}
} // namespace tiled
} // namespace swe
