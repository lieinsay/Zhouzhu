#include "hydraulic_graph.h"
#include "swe_parallel.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <tuple>
#include <set>
#include <queue>

namespace swe {
namespace {
constexpr double g=9.81;
constexpr auto outside=HydraulicPort::outside;
struct Sum {
    double value=0,roundoff=0;
    void add(double x) {accumulate_volume(value,roundoff,x);}
};
}

void ControlStorage::add(double bed,const Section &s,double area,double reference,double gap) {
    // 岸上已湿但尚未与河槽水头相接的柱，保留实测体积。涨至本柱水面前
    // 不分摊主槽来水，退水仍可排空。开口及漫肩两层与 Column::depth 同步。
    const auto layer=[&](double y,double a) {
        if (!gap || y>=reference) {curve.add(y+gap,a);return;}
        curve.add(y,a);
        curve.levels_.push_back({reference,-a,0.});
        curve.add(reference+gap,a);
    };
    const double bottom=s.bank_m?area*(s.hi-s.lo):area;
    layer(bed,bottom);
    if (area>bottom) layer(bed+s.bank_m,area-bottom);
}

void ControlStorage::merge(const MacroCurve &s) {
    double prior=0.;
    for (size_t i=0;i<s.count();++i) {
        const double area=s.area(i);
        curve.levels_.push_back({s.height(i),area-prior,0.});
        prior=area;
    }
}

// 将已接管列和窗外库区的分段 V(H) 作并联叠加。先还原面积增量，
// 余库面积允许随高程减小，合成库容依然严格单调。
void ControlStorage::extend(const std::map<double,double> &storage) {
    if (compact) {
        merge(*compact);
        compact=nullptr;
    } else {
        for (size_t i=curve.levels_.size();i>1;--i)
            curve.levels_[i-1].area-=curve.levels_[i-2].area;
    }
    double previous=0.;
    for (auto a=storage.begin(),b=std::next(a);b!=storage.end();a=b++) {
        const double area=(b->second-a->second)/(b->first-a->first);
        curve.levels_.push_back({a->first,area-previous,0.});
        previous=area;
    }
    finish();
}

void ControlStorage::finish() {if (!compact) curve.finish();}
double ControlStorage::stored(double h) const {return compact?compact->volume(h):curve.volume(h);}
MacroCurve::Level ControlStorage::level(double v) const {
    if (compact) return compact->level(v);
    const double h=curve.stage(v);
    return {h,curve.surface(h)};
}

PortEvaluation HydraulicPort::evaluate(double hu,double hd,double mobile) const {
    PortEvaluation e;
    e.mobile_volume_m3=mobile;
    const double h=hu-sill;
    if (kind==Shaft) {
        const auto &s=*shaft;
        const double radius=.5*s.equiv_diameter_m;
        double wet=0.,span_m=0.,supply=0.,depth=0.,ds=0.;
        const auto band=[&](double bed,double span,double u) {
            span_m+=span;
            const double d=(hu-bed)*head_ratio;
            if (!(d>0.)) return;
            wet+=span;
            depth+=span*d;
            const double c=std::sqrt(g*d),speed=std::max({0.,u,(u+2.*c)/3.});
            supply+=span*d*speed;
            ds+=span*(speed+(speed>std::max(0.,u)?c/3.:0.))*head_ratio;
        };
        if (rim.empty()) band(sill,width,normal);
        else for (const auto &r:rim) band(r.sill,r.width,r.normal);
        // 干边也属于同一孔口周长。若仅以湿周为分母，最后一条带露床
        // 时会产生有限水头跳变，无法定位供流与孔口容量的连续交点。
        const double mean=span_m?depth/span_m:0.;
        const double head=mean-s.back_pressure_pa/(1000.*g);
        const double spin=s.drawdown(0.,g);
        e.guard={mean-.5*radius,0.,spin-head,head,s.stock_m3};
        if (!(head>0. && wet>0.)) return e;
        double air=0.,slope=0.;
        if (s.ventilated && spin>head) {
            const double f=head/spin,r=s.core_radius/radius;
            air=r*r*(f>.5?2.*(1.-f):.5/f);
            slope=r*r*(f>.5?2.:.5/(f*f))/spin;
            if (air>=1.) {air=1.;slope=0.;}
        }
        const double k=.62*s.area_m2*share*std::sqrt(2.*g*head);
        const double capacity=k*(1.-air);
        e.guard[1]=supply-capacity;
        e.q=std::min(supply,capacity);
        e.du=supply<=capacity?ds:head_ratio*(wet/span_m)*k*(slope+.5*(1.-air)/head);
    } else if (kind==Pump) {
        e.q=flow;
    } else if (h>0.) {
        // 顺向活动集。反向过水由反向槛登记，实测河流保留稳态压差和动量。
        const double depth=h-std::max(0.,hd-sill);
        if (kind==River || kind==Conduit) {
            const double q=flow+gain*(hu-reference-(to==outside?0.:hd-tail));
            if (q>0.) {
                e.q=q;e.du=gain;e.dd=to==outside?0.:-gain;
                // 尾水下降时，旧动量不能在干槛处造成有限流量跃变。上游
                // 稀疏波极限和过水宽度给出连续、具有右导数的供流活动集。
                const double c=std::sqrt(g*h);
                const double speed=std::max({0.,normal,(normal+2.*c)/3.});
                const double supply=width*h*speed;
                if (width>0. && supply<q) {
                    e.q=supply;
                    e.du=width*(speed+(speed>std::max(0.,normal)?c/3.:0.));
                    e.dd=0.;
                }
            }
        } else if (depth>0.) {
            const double c=opening*width*(2./3.)*std::sqrt(g*depth);
            e.q=c*depth;
            e.du=1.5*c;
            e.dd=hd>sill?-e.du:0.;
        }
    }
    if (e.q>0.) e.next_event_s=mobile/e.q;
    return e;
}

void HydraulicGraph::compile() {
    components_.clear();
    component_of_.clear();
    compiled_ports_=0;
    compile_appended();
}

void HydraulicGraph::compile_appended() {
    // 越槛唤醒只会把新端口连接到其两端的旧分量。其余分量的主元和
    // Schur 补位置仍有效，保留它们可以避免一次局部漫流重排全部已接管页。
    component_of_.resize(nodes.size(),outside);
    std::set<size_t> changed;
    std::vector<size_t> rebuild;
    for (size_t j=compiled_ports_;j<ports.size();++j) {
        rebuild.push_back(j);
        for (auto k:{ports[j].from,ports[j].to})
            if (k!=outside && component_of_[k]!=outside) changed.insert(component_of_[k]);
    }
    if (rebuild.empty()) return;
    for (auto it=changed.rbegin();it!=changed.rend();++it) {
        auto &c=components_[*it];
        for (const auto &e:c.edges) rebuild.push_back(e.id);
        if (*it+1<components_.size()) {
            c=std::move(components_.back());
            for (auto k:c.ids) component_of_[k]=*it;
        }
        components_.pop_back();
    }
    if (!changed.empty()) std::sort(rebuild.begin(),rebuild.end());
    const size_t retained=components_.size();
    compiled_ports_=ports.size();
    std::vector<size_t> parent(nodes.size()),index(nodes.size(),outside);
    std::iota(parent.begin(),parent.end(),0);
    auto root=[&](size_t i) {
        while (parent[i]!=i) {parent[i]=parent[parent[i]];i=parent[i];}
        return i;
    };
    for (auto i:rebuild) {
        const auto &p=ports[i];
        if (p.to!=outside) parent[root(p.to)]=root(p.from);
    }
    std::map<size_t,size_t> parts;
    for (auto i:rebuild) {
        const auto &p=ports[i];
        auto [it,added]=parts.emplace(root(p.from),retained+parts.size());
        if (added) components_.emplace_back();
        auto &c=components_[it->second];
        auto local=[&](size_t k) {
            if (k==outside) return outside;
            if (index[k]==outside) {
                component_of_[k]=it->second;
                index[k]=c.ids.size();c.ids.push_back(k);
            }
            return index[k];
        };
        c.edges.push_back({i,local(p.from),local(p.to),nodes[p.from].storage.stored(p.sill)});
    }
    // 从最高堰到最低堰依次扣除已分配的可动量，同槛按需求等比例仲裁。
    for (size_t k=retained;k<components_.size();++k) {
        auto &c=components_[k];
        std::sort(c.edges.begin(),c.edges.end(),[&](auto a,auto b) {
            const auto &u=ports[a.id],&v=ports[b.id];
            return std::tie(u.from,a.held,u.to,u.kind,u.width,u.flow,u.sill)>
                   std::tie(v.from,b.held,v.to,v.kind,v.width,v.flow,v.sill);
        });
    }
    std::vector<size_t> ordered(ports.size()),partner(ports.size(),outside);
    for (size_t i=0;i+1<ports.size();++i) {
        const auto &p=ports[i],&q=ports[i+1];
        if (!(p.upstream || p.downstream) || p.from!=q.to || p.to!=q.from ||
                p.upstream!=q.downstream || p.downstream!=q.upstream) continue;
        partner[i]=i+1;partner[i+1]=i;
        ++i;
    }
    for (size_t k=retained;k<components_.size();++k) {
        auto &c=components_[k];
        c.order();
        for (size_t j=0;j<c.edges.size();++j) ordered[c.edges[j].id]=j;
        for (size_t j=0;j<c.edges.size();++j) {
            const auto &e=c.edges[j];
            const auto &p=ports[e.id];
            const auto back=partner[e.id];
            if (back==outside) break;
            if (e.id>back) continue;
            if (ports[back].retained!=e.held || c.edges[ordered[back]].held!=p.retained) break;
            c.branches.push_back({e.a,e.b,j,ordered[back],p.upstream,p.downstream,e.held,p.retained});
        }
        if (2*c.branches.size()!=c.edges.size()) c.branches.clear();
    }
}

void HydraulicGraph::Component::order() {
    const auto n=ids.size();
    using Key=std::pair<size_t,size_t>;
    std::vector<std::set<size_t>> adjacency(n);
    for (const auto &e:edges) if (e.b!=outside && e.a!=e.b) {
        adjacency[e.a].insert(e.b);
        adjacency[e.b].insert(e.a);
    }
    // 每次取剩余图最小度节点。对称稀疏结构下这也是最小 Markowitz 代价。
    std::priority_queue<Key,std::vector<Key>,std::greater<Key>> queue;
    for (size_t i=0;i<n;++i) queue.emplace(adjacency[i].size(),i);
    std::vector<size_t> rank(n,outside);
    elimination.reserve(n);
    while (!queue.empty()) {
        const auto [degree,i]=queue.top();queue.pop();
        if (rank[i]!=outside || degree!=adjacency[i].size()) continue;
        // 狭长河网即使很长也只需线性空间。仅在超大漫滩出现宽消元前沿时
        // 放弃符号填充，避免为每个主元缓存二次增长的 Schur 补位置。
        if (n>2048 && degree>64) {
            elimination.clear();
            return;
        }
        rank[i]=elimination.size();
        auto &row=elimination.emplace_back();
        row.pivot=i;
        row.later.reserve(degree);
        for (const auto j:adjacency[i]) {
            row.later.push_back({j,entries++});
            auto &neighbors=adjacency[j];
            neighbors.erase(i);
            for (const auto k:adjacency[i]) if (j!=k) neighbors.insert(k);
            queue.emplace(neighbors.size(),j);
        }
    }
    const auto position=[&](size_t a,size_t b) {
        const auto &row=elimination[rank[a]<rank[b]?rank[a]:rank[b]];
        const size_t key=rank[a]<rank[b]?b:a;
        const auto it=std::lower_bound(row.later.begin(),row.later.end(),key,
            [](const Arc &x,size_t column){return x.node<column;});
        return 2*it->slot+size_t(row.pivot!=a);
    };
    // 低位标记方向。前 m 项为原始非零项，后面是每个 Schur 补的非对角写回位置。
    for (const auto &e:edges) slots.push_back(e.b==outside || e.a==e.b?outside:position(e.a,e.b));
    for (const auto &row:elimination) for (const auto &l:row.later)
        for (const auto &r:row.later) if (l.node!=r.node) slots.push_back(position(l.node,r.node));
}

bool HydraulicGraph::Component::factor(std::vector<double> &diag,std::vector<double> &x,
        const std::vector<double> &au,const std::vector<double> &ad,
        std::vector<double> &lower,std::vector<double> &upper) const {
    // 雅可比为 I 加列守恒的 M 矩阵，正主元。失败交给步长控制，不扰动对角元。
    if (elimination.empty()) return solve_large(diag,x,au,ad);
    lower.assign(entries,0.);upper.assign(entries,0.);
    for (size_t j=0;j<edges.size();++j) {
        const size_t k=slots[j];
        if (k==outside) {
            if (edges[j].b==edges[j].a) diag[edges[j].a]-=au[j]+ad[j];
            continue;
        }
        upper[k/2]-=(k&1)?au[j]:ad[j];
        lower[k/2]-=(k&1)?ad[j]:au[j];
    }
    size_t write=edges.size();
    for (const auto &row:elimination) {
        const auto i=row.pivot;
        if (!(diag[i]>0.) || !std::isfinite(diag[i])) return false;
        const double inv=1./diag[i];
        x[i]*=inv;
        for (auto a:row.later) upper[a.slot]*=inv;
        for (auto a:row.later) {
            const double l=lower[a.slot];
            x[a.node]-=l*x[i];
            for (auto b:row.later) {
                const double term=l*upper[b.slot];
                if (a.node==b.node) diag[a.node]-=term;
                else {
                    const size_t k=slots[write++];
                    ((k&1)?lower:upper)[k/2]-=term;
                }
            }
        }
    }
    for (size_t i=elimination.size();i--;) {
        const auto &row=elimination[i];
        for (auto a:row.later) x[row.pivot]-=upper[a.slot]*x[a.node];
    }
    return true;
}

// 超大宽分量使用右 Jacobi 预处理 BiCGSTAB。只有原方程残差通过才返回，
// 迭代停滞或发生分解失效时，拒绝这次牛顿候选并由上层控制时间步。
bool HydraulicGraph::Component::solve_large(const std::vector<double> &diag,std::vector<double> &rhs,
        const std::vector<double> &au,const std::vector<double> &ad) const {
    const size_t n=ids.size();
    std::vector<double> x(n),r(rhs),p(n),v(n),s(n),t(n),y(n),z(n);
    const auto product=[&](const auto &u,auto &out) {
        for (size_t i=0;i<n;++i) out[i]=diag[i]*u[i];
        for (size_t j=0;j<edges.size();++j) {
            const auto &e=edges[j];
            if (e.b==outside) continue;
            out[e.b]-=au[j]*u[e.a];
            out[e.a]-=ad[j]*u[e.b];
        }
    };
    const auto dot=[](const auto &a,const auto &b) {
        return std::inner_product(a.begin(),a.end(),b.begin(),0.);
    };
    const double tol=1.e-26*std::max(1.,dot(rhs,rhs));
    double rho=1.,alpha=1.,omega=1.;
    for (int it=0;it<512;++it) {
        if (dot(r,r)<=tol) {
            product(x,t);
            for (size_t i=0;i<n;++i) t[i]-=rhs[i];
            if (!(dot(t,t)<=tol)) return false;
            rhs.swap(x);
            return true;
        }
        const double next=dot(rhs,r);
        if (!next || !omega || !std::isfinite(next)) return false;
        const double beta=(next/rho)*(alpha/omega);
        rho=next;
        for (size_t i=0;i<n;++i) {
            p[i]=r[i]+beta*(p[i]-omega*v[i]);
            y[i]=p[i]/diag[i];
        }
        product(y,v);
        const double denom=dot(rhs,v);
        if (!denom) return false;
        alpha=rho/denom;
        for (size_t i=0;i<n;++i) {
            x[i]+=alpha*y[i];
            s[i]=r[i]-alpha*v[i];
            z[i]=s[i]/diag[i];
        }
        if (dot(s,s)<=tol) {r.swap(s);continue;}
        product(z,t);
        const double norm=dot(t,t);
        if (!(norm>0.)) return false;
        omega=dot(s,t)/norm;
        for (size_t i=0;i<n;++i) {
            x[i]+=omega*z[i];
            r[i]=s[i]-omega*t[i];
        }
    }
    return false;
}

bool HydraulicGraph::mix(const Result &result,std::vector<Motion> &v,JobPool *pool) const {
    for (const auto &tx:result.transfers) if (tx.to!=outside) v[tx.to].weight+=tx.volume;
    for (auto &a:v) if (a.weight>0.) {
        a.u=a.x/a.weight;
        a.w=a.z/a.weight;
    }
    // (V初+V注+Σ入)u - Σ(V入 u供) = P初+P注。复用水量图的排序和填充，
    // 既允许一个区间流过多个库容，也不受潮汐双向流形成的循环依赖影响。
    std::atomic<bool> valid{true};
    parallel_ranges(ports.size()>=4096?pool:nullptr,int(components_.size()),[&](int begin,int end) {
        std::vector<double> diag,rhs,au,ad,lower,upper;
        for (int k=begin;k<end;++k) {
            const auto &c=components_[k];
            const auto n=c.ids.size(),m=c.edges.size();
            diag.resize(n);rhs.resize(n);
            au.resize(m);ad.assign(m,0.);
            for (size_t j=0;j<m;++j) au[j]=result.transfers[c.edges[j].id].volume;
            for (bool x:{true,false}) {
                bool moving=false;
                for (size_t i=0;i<n;++i) {
                    const auto &a=v[c.ids[i]];
                    diag[i]=a.weight>0.?a.weight:1.;
                    rhs[i]=x?a.x:a.z;
                    moving|=rhs[i]!=0.;
                }
                if (!moving) continue;
                if (!c.factor(diag,rhs,au,ad,lower,upper)) {valid=false;return;}
                for (size_t i=0;i<n;++i) {
                    auto &a=v[c.ids[i]];
                    if (!std::isfinite(rhs[i])) {valid=false;return;}
                    (x?a.u:a.w)=rhs[i];
                }
            }
        }
    });
    return valid;
}

bool HydraulicGraph::Component::integrate(const HydraulicGraph &graph,double seconds,Result &out,Accuracy &error) const {
    const auto n=ids.size(),m=edges.size();
    const auto node=[&](size_t j)->const Node& {return graph.nodes[ids[j]];};
    // 干支路在本区间没有足以越槛的库存。仍保留全部入流和零通量回执。
    if (std::all_of(edges.begin(),edges.end(),[&](const Edge &e) {
        return node(e.a).volume+node(e.a).input<=e.held;
    })) {
        for (const auto &e:edges) out.transfers[e.id]=graph.ports[e.id].commit(0.);
        return true;
    }
    struct Step {
        std::vector<double> v,q;
        Step(size_t n,size_t m):v(n),q(m) {}
    };
    Step full(n,m),half(n,m),pair(n,m);
    std::vector<double> v(n),base(n),diag(n),rhs(n),ulp(n),au(m),ad(m);
    std::vector<MacroCurve::Level> level(n);
    std::vector<PortEvaluation> eval(m);
    std::vector<double> lower,upper;
    std::vector<Sum> net(n),sent(m);
    for (size_t i=0;i<n;++i) v[i]=node(i).volume;
    // 未收敛、越过活动集或超出局部误差时丢弃这份工作区。节点和端口均为只读借用。
    // 线性特征段在库容坐标直接组装。只在整步/双半步对拍时恢复水头。
    const bool linear=!branches.empty();
    const auto channel=[&](double dt,Step &step) {
        for (int iteration=0;iteration<32;++iteration) {
            for (size_t i=0;i<n;++i) {
                diag[i]=1.;
                rhs[i]=base[i]-step.v[i];
            }
            // 先解带符号的净交换，方向翻转不改变雅可比。只有露槛/没槛才重组。
            for (const auto &e:branches) {
                const double x=step.v[e.a]-e.ha,y=step.v[e.b]-e.hb;
                const double qa=x>=0.?dt*e.ca:0.,qb=y>=0.?dt*e.cb:0.;
                au[e.positive]=qa;ad[e.positive]=qb;
                diag[e.a]+=qa;diag[e.b]+=qb;
                const double volume=qa*x-qb*y;
                rhs[e.a]-=volume;rhs[e.b]+=volume;
            }
            if (!factor(diag,rhs,au,ad,lower,upper)) return false;
            bool stable=true;
            for (size_t i=0;i<n;++i) {
                if (!std::isfinite(rhs[i])) return false;
                if (rhs[i]<-step.v[i]) stable=false;
                step.v[i]+=std::max(-step.v[i],rhs[i]);
            }
            for (const auto &e:branches) {
                const double x=step.v[e.a]-e.ha,y=step.v[e.b]-e.hb;
                if ((e.ca && (x>=0.)!=(au[e.positive]>0.)) ||
                        (e.cb && (y>=0.)!=(ad[e.positive]>0.))) {stable=false;break;}
                const double q=au[e.positive]*x-ad[e.positive]*y;
                step.q[e.positive]=std::max(0.,q);
                step.q[e.negative]=std::max(0.,-q);
            }
            if (stable) return true;
        }
        return false;
    };
    auto trial=[&](const std::vector<double> &start,double dt,Step &step) {
        for (size_t i=0;i<n;++i) {
            base[i]=start[i]+node(i).input*(dt/seconds);
            step.v[i]=start[i]>0.?start[i]:base[i];
            if (base[i]<0.) return false;
        }
        if (linear) return channel(dt,step);
        for (int iteration=0;iteration<48;++iteration) {
            for (size_t i=0;i<n;++i) {
                level[i]=node(i).storage.level(step.v[i]);
                diag[i]=1.;
                ulp[i]=std::abs(level[i].stage_m)*level[i].surface_m2;
                net[i]={};
            }
            double reserved=0.;
            for (size_t j=0;j<m;) {
                const size_t a=edges[j].a;
                if (!j || edges[j-1].a!=a) reserved=0.;
                const double room=std::max(0.,base[a]-edges[j].held-reserved);
                size_t k=j;
                Sum demand;
                bool pump=false;
                do {
                    pump|=graph.ports[edges[k].id].kind==HydraulicPort::Pump;
                    const auto &p=edges[k];
                    auto &rate=eval[k];
                    const auto &port=graph.ports[p.id];
                    if (port.upstream || port.downstream) {
                        const double u=std::max(0.,step.v[a]-p.held);
                        const double d=std::max(0.,step.v[p.b]-port.retained);
                        const double q=u*port.upstream-d*port.downstream;
                        rate.q=std::max(0.,q);
                        const bool active=q>0. || (q==0. && p.a<p.b);
                        rate.du=active && step.v[a]>=p.held?port.upstream*level[a].surface_m2:0.;
                        rate.dd=active && step.v[p.b]>=port.retained?-port.downstream*level[p.b].surface_m2:0.;
                    } else {
                        rate=port.evaluate(level[a].stage_m,p.b==outside?-sim::GuardSet::never:level[p.b].stage_m,room);
                    }
                    if (rate.q>0. && port.kind!=HydraulicPort::Pump && !port.upstream && !port.downstream) {
                        const double mobile=std::max(0.,step.v[a]-p.held);
                        const double h=std::max(0.,level[a].stage_m-port.sill);
                        const double c=std::sqrt(g*h);
                        const double speed=std::abs(port.normal)+2.*c;
                        const double limit=mobile*speed/HydraulicTable::fine_m;
                        if (rate.q>limit) {
                            rate.q=limit;
                            rate.du=(speed*level[a].surface_m2+(h?mobile*c/h:0.))/HydraulicTable::fine_m;
                            rate.dd=0.;
                        }
                    }
                    demand.add(rate.q*dt);
                    ++k;
                } while (k<m && edges[k].a==a && edges[k].held==edges[j].held);
                // 对被动口先解末水头。过早截断牛顿候选会在满库和空库间反复
                // 切换。末态正流意味着末水头仍高于该槛；定流泵才需显式活动集。
                const bool constrained=pump && demand.value>=room;
                const double scale=constrained && demand.value>0.?room/demand.value:1.;
                double left=constrained?room:sim::GuardSet::never;
                for (;j<k;++j) {
                    const auto b=edges[j].b;
                    const auto &e=eval[j];
                    const double amount=std::min(left,dt*e.q*scale);
                    left-=amount;
                    reserved+=amount;
                    step.q[j]=amount;
                    net[a].add(-amount);
                    if (b!=outside) net[b].add(amount);
                    au[j]=constrained?0.:dt*e.du/level[a].surface_m2;
                    ad[j]=constrained || b==outside?0.:-dt*e.dd/level[b].surface_m2;
                    const double rounding=dt*(std::abs(e.du*level[a].stage_m)
                        +(b==outside?0.:std::abs(e.dd*level[b].stage_m)));
                    ulp[a]+=rounding;
                    if (b!=outside) ulp[b]+=rounding;
                    diag[a]+=au[j];
                    if (b!=outside) diag[b]+=ad[j];
                }
            }
            double residual=0.;
            for (size_t i=0;i<n;++i) {
                rhs[i]=(base[i]-step.v[i])+net[i].value;
                // 水头恢复到世界高程时的半个 ulp，经水面面积和通量导数放大。
                // 用对应的可分辨体积判断牛顿停滞，最终收支仍逐笔重新相加核验。
                const double precision=4.*std::numeric_limits<double>::epsilon()*ulp[i];
                residual=std::max(residual,(std::abs(rhs[i])-precision)/std::max(1.,base[i]));
            }
            if (residual<2.e-13) {
                for (size_t i=0;i<n;++i) {
                    const double balance=base[i]+net[i].value;
                    if (!std::isfinite(balance)) return false;
                    // 槛上可动库存排空到亚 ulp 时，保留已解的非负隐式水量。
                    // 不能用巨大往返流量相减的负尾数覆盖它。交割阶段还要复核总账。
                    if (balance>=0.) step.v[i]=balance;
                    else if (std::abs(balance-step.v[i])>1.e-12*std::max(1.,base[i])) {return false;}
                }
                // 按槛从高到低复核可动量，供方不得把低槛额度另借给高槛。
                size_t previous=outside;
                double used=0.;
                for (size_t j=0;j<m;++j) {
                    const auto &edge=edges[j];
                    if (previous!=edge.a) {used=0.;previous=edge.a;}
                    used+=step.q[j];
                    if (step.q[j]>0. && step.v[edge.a]<edge.held &&
                            used>base[edge.a]-edge.held+1.e-12) {
                        return false;
                    }
                }
                return true;
            }
            if (!factor(diag,rhs,au,ad,lower,upper)) return false;
            // 牛顿方向落在干区外的未知量先固定在活动集边界，重装雅可比。
            // 这不是接受量，只有上面的原始端口净量重新归约通过才会提交。
            for (size_t i=0;i<n;++i) step.v[i]+=std::max(-step.v[i],rhs[i]);
        }
        return false;
    };
    bool second_order=std::none_of(edges.begin(),edges.end(),[&](const Edge &e) {
        return graph.ports[e.id].kind==HydraulicPort::Pump;
    });
    Step stage(n,m);
    std::vector<double> offset(n);
    const auto advance=[&](const std::vector<double> &begin,double span,Step &end) {
        // L 稳定二阶 SDIRK 两级复用同一个隐式方程。级间外推越出可行域时
        // 回退保正后向欧拉，仍对所用方法执行同一整步/半步对拍。
        constexpr double gamma=.2928932188134524756;
        constexpr double scale=(1.-gamma)/gamma;
        if (!second_order) return trial(begin,span,end);
        if (!trial(begin,gamma*span,stage)) return false;
        for (size_t i=0;i<n;++i) {
            offset[i]=begin[i]+scale*(stage.v[i]-begin[i]);
            if (offset[i]<0.) return trial(begin,span,end);
        }
        if (!trial(offset,gamma*span,end)) return false;
        for (size_t j=0;j<m;++j) end.q[j]+=scale*stage.q[j];
        return true;
    };
    const bool accurate=second_order;
    const bool stiff=seconds>3600. && std::none_of(edges.begin(),edges.end(),[&](const Edge &e) {
        return graph.ports[e.id].kind==HydraulicPort::Shaft;
    });
    if (stiff) second_order=false;
    double time=0.,dt=seconds;
    for (int count=0;time<seconds;++count) {
        // 对齐末步，在真正积分前吸收时间加法留下的尾数，避免把整个已收敛区间退回。
        if (seconds-time-dt<=1.e-13*seconds) dt=seconds-time;
        if (count>4096 || time+dt==time || dt<1.e-13*seconds) {
            return false;
        }
        if (!advance(v,dt,full) || !advance(v,dt*.5,half) || !advance(half.v,dt*.5,pair)) {
            ++error.retries;second_order=accurate;dt*=.5;continue;
        }
        double eh=0.,eq=0.,fraction=1.;
        for (size_t i=0;i<n;++i) {
            const auto &curve=node(i).storage;
            eh=std::max(eh,std::abs(curve.level(full.v[i]).stage_m-curve.level(pair.v[i]).stage_m));
        }
        int event=-1;
        for (size_t j=0;j<m;++j) {
            const auto &e=edges[j];
            const auto &p=graph.ports[e.id];
            eq=std::max(eq,std::abs(full.q[j]-half.q[j]-pair.q[j])/
                std::max({dt,full.q[j],half.q[j]+pair.q[j]}));
            if (p.kind!=HydraulicPort::Shaft) continue;
            const auto &curve=node(e.a).storage;
            const double b=curve.level(pair.v[e.a]).stage_m;
            const double a=curve.level(v[e.a]).stage_m;
            const auto before=p.evaluate(a,0.,v[e.a]),after=p.evaluate(b,0.,pair.v[e.a]);
            for (int k=0;k<4;++k) {
                const double x=before.guard[k],y=after.guard[k];
                if (x*y>=0. || std::abs(x)<1.e-9 || std::abs(y)<1.e-9) continue;
                double lo=0.,hi=1.;
                for (int it=0;it<48;++it) {
                    const double mid=.5*(lo+hi);
                    if (p.evaluate(a+(b-a)*mid,0.,0.).guard[k]*x>0) lo=mid;
                    else hi=mid;
                }
                if (hi<fraction) {fraction=hi;event=k;}
            }
        }
        if (eh>.002 || eq>.003) {++error.retries;second_order=accurate;dt*=.5;continue;}
        if (event>=0 && fraction<1.-1.e-9 && dt>1.e-8) {
            ++error.retries;dt*=std::max(.01,fraction);continue;
        }
        error.head_error=std::max(error.head_error,eh);
        error.flow_error=std::max(error.flow_error,eq);
        for (size_t j=0;j<m;++j) {
            sent[j].add(half.q[j]);sent[j].add(pair.q[j]);
            const auto &e=edges[j];
            const auto &p=graph.ports[e.id];
            if (p.kind!=HydraulicPort::Shaft) continue;
            const auto &curve=node(e.a).storage;
            const auto a=p.evaluate(curve.level(v[e.a]).stage_m,0.,v[e.a]);
            const auto b=p.evaluate(curve.level(pair.v[e.a]).stage_m,0.,pair.v[e.a]);
            for (int k=0;k<4;++k) if (std::abs(a.guard[k])>1.e-9 &&
                    (a.guard[k]*b.guard[k]<=0 || std::abs(b.guard[k])<=1.e-9)) {
                error.events|=1u<<k;
                if (!error.crossing[k]) error.crossing[k]=time+dt;
            }
        }
        v.swap(pair.v);
        time+=dt;
        const double norm=std::max(eh/.002,eq/.003);
        dt=std::min(seconds-time,dt*(norm>.12?.85/std::sqrt(norm):2.));
    }
    for (size_t i=0;i<n;++i) out.volume[ids[i]]=v[i];
    for (size_t j=0;j<m;++j) {
        const auto id=edges[j].id;
        out.transfers[id]=graph.ports[id].commit(sent[j].value);
    }
    return true;
}

bool HydraulicGraph::solve(double seconds,Result &result,JobPool *pool) const {
    Result trial;
    trial.transfers.resize(ports.size());
    trial.volume.resize(nodes.size());
    // 连通分量的节点和端口互不重叠。线程只写各自的接受量，误差与事件按
    // 固定分量顺序归约。小图不另行调度，单个大湖仍用同一稀疏消元。
    if (pool && ports.size()>=4096 && components_.size()>1) {
        std::vector<Accuracy> stats(components_.size());
        std::atomic<bool> valid{true};
        parallel_ranges(pool,int(components_.size()),[&](int begin,int end) {
            for (int k=begin;k<end;++k)
                if (!components_[k].integrate(*this,seconds,trial,stats[k])) {valid=false;return;}
        });
        if (!valid) return false;
        for (const auto &s:stats) {
            trial.head_error=std::max(trial.head_error,s.head_error);
            trial.flow_error=std::max(trial.flow_error,s.flow_error);
            trial.events|=s.events;trial.retries+=s.retries;
            for (size_t k=0;k<s.crossing.size();++k) if (!trial.crossing[k]) trial.crossing[k]=s.crossing[k];
        }
    } else for (const auto &c:components_) if (!c.integrate(*this,seconds,trial,trial)) return false;
    std::vector<Sum> net(nodes.size());
    // 牛顿活动集确认排空时，用整段剩余可动量结算最后一笔泵量。
    // 这样不会将很多小步的舍入余量当作新水柱，泵仍不得超出请求量。
    std::vector<size_t> final_pumps;
    for (size_t j=0;j<trial.transfers.size();++j) {
        const auto &tx=trial.transfers[j];
        if (ports[j].kind==HydraulicPort::Pump && tx.to==outside && !trial.volume[tx.from] && tx.volume>0.) {
            final_pumps.push_back(j);
            continue;
        }
        net[tx.from].add(-tx.volume);
        if (tx.to!=outside) net[tx.to].add(tx.volume);
    }
    for (size_t j:final_pumps) {
        auto &tx=trial.transfers[j];
        const auto &node=nodes[tx.from];
        const double amount=(node.volume+node.input)+net[tx.from].value;
        if (amount<0. || std::abs(amount-tx.volume)>1.e-12*std::max(1.,node.volume+node.input)) return false;
        tx=ports[j].commit(std::min(amount,ports[j].flow*seconds));
        net[tx.from].add(-tx.volume);
    }
    for (size_t i=0;i<nodes.size();++i) {
        const double v=(nodes[i].volume+nodes[i].input)+net[i].value;
        if (!std::isfinite(v)) return false;
        if (v>=0.) trial.volume[i]=v;
        else if (std::abs(v-trial.volume[i])>=1.e-12*std::max(1.,nodes[i].volume+nodes[i].input)) return false;
    }
    result=std::move(trial);
    return true;
}
} // namespace swe
