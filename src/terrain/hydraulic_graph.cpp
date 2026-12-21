#include "hydraulic_graph.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <tuple>

namespace swe {
namespace {
constexpr double g=9.81;
constexpr auto outside=HydraulicPort::outside;
struct Sum {
    double value=0,roundoff=0;
    void add(double x) {accumulate_volume(value,roundoff,x);}
};
}

void ControlStorage::add(double bed,const Section &s,double area) {
    const double bottom=s.bank_m?area*(s.hi-s.lo):area;
    curve.add(bed,bottom);
    if (area>bottom) curve.add(bed+s.bank_m,area-bottom);
}

void ControlStorage::merge(const MacroCurve &s) {
    double prior=0.;
    for (size_t i=0;i<s.count();++i) {
        const double area=s.area(i);
        curve.levels_.push_back({s.height(i),area-prior,0.});
        prior=area;
    }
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
    std::vector<size_t> parent(nodes.size()),index(nodes.size(),outside);
    std::iota(parent.begin(),parent.end(),0);
    auto root=[&](size_t i) {
        while (parent[i]!=i) {parent[i]=parent[parent[i]];i=parent[i];}
        return i;
    };
    for (const auto &p:ports) if (p.to!=outside) parent[root(p.to)]=root(p.from);
    std::map<size_t,size_t> parts;
    for (size_t i=0;i<ports.size();++i) {
        const auto &p=ports[i];
        auto [it,added]=parts.emplace(root(p.from),parts.size());
        if (added) components_.emplace_back();
        auto &c=components_[it->second];
        auto local=[&](size_t k) {
            if (k==outside) return outside;
            if (index[k]==outside) {index[k]=c.ids.size();c.ids.push_back(k);}
            return index[k];
        };
        c.edges.push_back({i,local(p.from),local(p.to),nodes[p.from].storage.stored(p.sill)});
    }
    // 从最高堰到最低堰依次扣除已分配的可动量，同槛按需求等比例仲裁。
    for (auto &c:components_) std::sort(c.edges.begin(),c.edges.end(),[&](auto a,auto b) {
        const auto &u=ports[a.id],&v=ports[b.id];
        return std::tie(u.from,a.held,u.to,u.kind,u.width,u.flow,u.sill)>
               std::tie(v.from,b.held,v.to,v.kind,v.width,v.flow,v.sill);
    });
}

bool HydraulicGraph::Component::integrate(const HydraulicGraph &graph,double seconds,Result &out) const {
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
    std::vector<double> v(n),base(n),diag(n),rhs(n),delta(n),ulp(n),au(m),ad(m);
    std::vector<MacroCurve::Level> level(n);
    std::vector<PortEvaluation> eval(m);
    // 在本次日界或控制区间内冻结河道特征导纳。主槽路由相对稳态的增量，
    // 漫滩端口在实测湿槛起流，阻抗由断面波速和实际回水高度确定。
    std::vector<double> response(m),held(m);
    for (size_t j=0;j<m;++j) {
        const auto &e=edges[j];
        const auto &p=graph.ports[e.id];
        held[j]=e.held;
        if (!p.characteristic) continue;
        const auto &u=node(e.a),&d=node(e.b);
        const auto h=u.storage.level(u.volume+u.input);
        const auto tail=d.storage.level(d.volume+d.input);
        if (p.kind==HydraulicPort::Bank) {
            const double sill=std::max(p.sill,tail.stage_m);
            held[j]=u.storage.stored(sill);
            response[j]=p.width*(2./3.)*std::sqrt(g*std::max(0.,h.stage_m-sill))/h.surface_m2;
        } else {
            const double back=std::max(0.,tail.stage_m-p.tail);
            held[j]=u.storage.stored(p.sill+back);
            response[j]=p.gain/h.surface_m2;
        }
    }
    // 非对称 M 矩阵。仅分配实际耦合的行，刚性回水块用消元消除迭代谱半径限制。
    struct Entry {size_t col;double value;};
    std::vector<std::vector<Entry>> rows(n);
    const auto insert=[&](size_t i,size_t j,double x) {
        if (!x) return;
        if (i==j) {diag[i]+=x;return;}
        for (auto &entry:rows[i]) if (entry.col==j) {entry.value+=x;return;}
        rows[i].push_back({j,x});
    };
    std::vector<Sum> net(n),sent(m);
    for (size_t i=0;i<n;++i) v[i]=node(i).volume;
    // 未收敛、越过活动集或超出局部误差时丢弃这份工作区。节点和端口均为只读借用。
    auto trial=[&](const std::vector<double> &start,double dt,Step &step) {
        for (size_t i=0;i<n;++i) {
            step.v[i]=base[i]=start[i]+node(i).input*(dt/seconds);
            if (base[i]<0.) return false;
        }
        for (int iteration=0;iteration<24;++iteration) {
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
                    if (graph.ports[p.id].characteristic) {
                        const double excess=step.v[a]-held[k];
                        eval[k]={};
                        if (excess>0.) {
                            eval[k].q=response[k]*excess;
                            eval[k].du=response[k]*level[a].surface_m2;
                        }
                    } else eval[k]=graph.ports[p.id].evaluate(level[a].stage_m,
                        p.b==outside?-sim::GuardSet::never:level[p.b].stage_m,room);
                    demand.add(eval[k].q*dt);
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
                delta[i]=rhs[i]/diag[i];
            }
            if (residual<2.e-13) {
                for (size_t i=0;i<n;++i) {
                    step.v[i]=base[i]+net[i].value;
                    if (!(step.v[i]>=0.) || !std::isfinite(step.v[i])) return false;
                }
                // 按槛从高到低复核可动量，供方不得把低槛额度另借给高槛。
                size_t previous=outside;
                double used=0.;
                for (size_t j=0;j<m;++j) {
                    const auto &edge=edges[j];
                    if (previous!=edge.a) {used=0.;previous=edge.a;}
                    used+=step.q[j];
                    if (step.q[j]>0. && step.v[edge.a]<edge.held &&
                            used>base[edge.a]-edge.held+1.e-12) return false;
                }
                return true;
            }
            for (auto &r:rows) r.clear();
            for (size_t j=0;j<m;++j) {
                const auto &e=edges[j];
                if (e.b==outside) continue;
                insert(e.a,e.b,-ad[j]);
                insert(e.b,e.a,-au[j]);
            }
            for (size_t i=0;i<n;++i) {
                for (size_t k=0;k<rows[i].size();++k) {
                    const auto entry=rows[i][k];
                    if (entry.col>=i || !entry.value) continue;
                    rows[i][k].value=0.;
                    rhs[i]-=entry.value*delta[entry.col];
                    for (auto term:rows[entry.col]) if (term.col>entry.col)
                        insert(i,term.col,-entry.value*term.value);
                    // 新产生的填充元可能位于此前消过的列。
                    k=size_t(-1);
                }
                if (!(diag[i]>0.)) return false;
                delta[i]=rhs[i]/diag[i];
                for (auto &e:rows[i]) e.value/=diag[i];
            }
            for (size_t i=n;i--;) for (auto e:rows[i]) if (e.col>i) delta[i]-=e.value*delta[e.col];
            // 牛顿方向落在干区外的未知量先固定在活动集边界，重装雅可比。
            // 这不是接受量，只有上面的原始端口净量重新归约通过才会提交。
            for (size_t i=0;i<n;++i) step.v[i]+=std::max(-step.v[i],delta[i]);
        }
        return false;
    };
    double time=0.,dt=seconds;
    const bool critical=std::any_of(edges.begin(),edges.end(),[&](auto &e) {
        return !graph.ports[e.id].characteristic;
    });
    for (int count=0;time<seconds;++count) {
        if (count>4096 || time+dt==time) return false;
        if (!critical) {
            if (!trial(v,dt,pair)) {++out.retries;dt*=.5;continue;}
            for (size_t j=0;j<m;++j) sent[j].add(pair.q[j]);
            v.swap(pair.v);
            time+=dt;
            dt=std::min(seconds-time,dt*2.);
            continue;
        }
        if (!trial(v,dt,full) || !trial(v,dt*.5,half) || !trial(half.v,dt*.5,pair)) {
            ++out.retries;dt*=.5;continue;
        }
        double eh=0.,eq=0.,fraction=1.;
        int event=-1;
        for (size_t j=0;j<m;++j) {
            const auto &e=edges[j];
            const auto &p=graph.ports[e.id];
            if (p.characteristic) continue;
            const auto &curve=node(e.a).storage;
            const double b=curve.level(pair.v[e.a]).stage_m;
            eh=std::max(eh,std::abs(curve.level(full.v[e.a]).stage_m-b));
            eq=std::max(eq,std::abs(full.q[j]-half.q[j]-pair.q[j])/
                std::max({dt,full.q[j],half.q[j]+pair.q[j]}));
            if (p.kind!=HydraulicPort::Shaft) continue;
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
        if (eh>.002 || eq>.003) {++out.retries;dt*=.5;continue;}
        if (event>=0 && fraction<1.-1.e-9 && dt>1.e-8) {
            ++out.retries;dt*=std::max(.01,fraction);continue;
        }
        out.head_error=std::max(out.head_error,eh);
        out.flow_error=std::max(out.flow_error,eq);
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
                out.events|=1u<<k;
                if (!out.crossing[k]) out.crossing[k]=time+dt;
            }
        }
        v.swap(pair.v);
        time+=dt;
        dt=std::min(seconds-time,dt*(eh<.0006 && eq<.001?2.:1.));
    }
    for (size_t i=0;i<n;++i) out.volume[ids[i]]=v[i];
    for (size_t j=0;j<m;++j) {
        const auto id=edges[j].id;
        out.transfers[id]=graph.ports[id].commit(sent[j].value);
    }
    return true;
}

bool HydraulicGraph::solve(double seconds,Result &result) const {
    Result trial;
    trial.transfers.resize(ports.size());
    trial.volume.resize(nodes.size());
    for (const auto &c:components_) if (!c.integrate(*this,seconds,trial)) return false;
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
        if (!(v>=0.) || !std::isfinite(v)) return false;
        trial.volume[i]=v;
    }
    result=std::move(trial);
    return true;
}
} // namespace swe
