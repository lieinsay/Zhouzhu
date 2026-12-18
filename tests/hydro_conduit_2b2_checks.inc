namespace conduit_checks {
using namespace swe;
using Field=hydro_recalc_checks::Field;
namespace ib=skyisle::island;
using Key=swe::TileKey;
using Edits=MacroTerrainEdits;
double center(double x) {return std::floor(x/2.)*2+1;}
struct Breach {
    int lake=-1,sign=1;
    bool along_x=true;
    double west,north,lip,bottom,section,meter_x,meter_z;
    double outlet_x=0,outlet_z=0;
    MacroBounds slot;
    Breach(const Field &f) {
        const auto &b=*f.body;
        double best=0;
        for (const auto &l:b.lakes) {
            if (l.out_reach<0 || f.opening->water.lake_volume_m3[l.id]<=0) continue;
            const auto &r=b.reaches.at(l.out_reach);
            if (r.length_m<512) continue;
            const double stage=f.opening->water.lake_stage_m[l.id];
            double score=0;
            for (const auto &p:r.stations) {
                const double arc=p.s_m-l.outlet_crest_s_m;
                if (arc<16 || arc>144) continue;
                const double gx=center(p.x),gz=center(p.z);
                const auto valley=b.sample_surface(gx,gz);
                const auto tail=island_body_water_at(*f.opening,gx,gz,valley,valley.ground_y);
                const double drop=stage-(valley.ground_y+tail.depth);
                if (drop<1.) continue;
                for (int axis=0;axis<2;++axis) for (int dir:{-1,1}) {
                    for (int d=8;d<=160;d+=4) {
                        const double x=gx-(axis?0:dir*d),z=gz-(axis?dir*d:0);
                        const auto sf=b.sample_surface(x,z);
                        if (sf.lake_id!=l.id || sf.ground_y>stage-1.) continue;
                        const auto q=island_body_water_at(*f.opening,x,z,sf,sf.ground_y);
                        if (q.lake!=l.id || q.depth<1 || std::abs(q.stage-stage)>.1) continue;
                        const double gradient=std::min(drop,q.depth)/d;
                        score=std::max(score,gradient);
                        if (gradient<=best) continue;
                        best=gradient;
                        lake=l.id; sign=dir; along_x=!axis;
                        bottom=std::max(sf.ground_y,valley.ground_y);
                        lip=l.spill_m;
                        const double width=std::max(16.,std::ceil(p.w_fp_m/4)*2.);
                        slot={std::min(x,gx)-(axis?width:1.),std::min(z,gz)-(axis?1.:width),
                              std::max(x,gx)+(axis?width:1.),std::max(z,gz)+(axis?1.:width)};
                        outlet_x=gx;outlet_z=gz;
                        section=(axis?gz:gx)-dir*3.;
                        west=32.*std::round(((l.cx+gx)*.5)/32.)-256.;
                        north=32.*std::round(((l.cz+gz)*.5)/32.)-256.;
                    }
                }
            }
            std::printf("  ridge id=%d gradient=%.6f\n",l.id,score);
        }
        if (lake<0) throw std::runtime_error("missing valley");
        const auto &l=b.lakes[lake];
        const auto &river=b.reaches.at(l.out_reach);
        const auto meter=std::find_if(river.stations.begin(),river.stations.end(),[&](const auto &p) {
            return sign*(along_x?p.x-outlet_x:p.z-outlet_z)>=12.;
        });
        if (meter==river.stations.end()) throw std::runtime_error("missing downstream gauge");
        meter_x=center(meter->x);meter_z=center(meter->z);
        std::printf("  lake=%d reach=%d volume=%.4f area=%.3f lip=%.8f level=%.8f w=%.1f n=%.1f e=%.1f s=%.1f section=%.1f gx=%.1f gz=%.1f west=%.1f north=%.1f axis=%d sign=%d\n",
            lake,l.out_reach,f.opening->water.lake_volume_m3[lake],f.opening->water.lake_area_m2[lake],lip,bottom,
            slot.west,slot.north,slot.east,slot.south,section,meter_x,meter_z,west,north,along_x,sign);
    }
};

struct Measurements {
    double volume=0,level=0,stage=0,speed=0,peak=0,sum=0,worst=0;
    double start_volume=0,start_level=0,start_stage=0;
    bool falling=true;
    int wet=0;
};
constexpr size_t budget=384ull<<20;
void inspect(const TiledMacroWater &m,double &worst) {
    const auto &a=m.audit();
    const auto &u=a.conduit;
    const double rel=std::max(a.residual_m3()/std::max(1.,a.initial_m3+u.initial_m3+a.hydro_supply_m3),
                              u.residual_m3()/std::max(1.,u.initial_m3+u.in_m3));
    if (m.fine()) {
        const auto &v=m.fine()->audit();
        if (v.negative_depth_events || v.nan_inf_events || v.clamped_volume_m3)
            throw std::runtime_error("invalid fine cells");
    }
    worst=std::max(worst,rel);
    if (!(rel<=1.e-8) || a.clamped_volume_m3 || a.negative_volume_events || a.nan_inf_events || a.artificial_in_m3)
        throw std::runtime_error("invalid island budget");
}

Measurements flood(const Field &f,const Breach &b,bool cut) {
    JobPool pool;pool.start(8);
    auto m=std::make_unique<TiledMacroWater>(f.bed(),pool,budget);
    m->activate(b.west,b.north);
    const auto &l=f.body->lakes.at(b.lake);
    std::vector<int> basin,deep,floodplain;
    // 固定原湖湿足迹，排除挖去的槽体，精细窗外按实际接管分区的 V(H) 还原。
    std::map<std::pair<Key,int>,std::vector<double>> outer;
    for (double z=center(l.north);z<l.south;z+=2) for (double x=center(l.west);x<l.east;x+=2) {
        if (x>=b.west && x<b.west+512 && z>=b.north && z<b.north+512) continue;
        const auto sf=f.body->sample_surface(x,z);
        if (sf.lake_id!=b.lake) continue;
        const auto water=island_body_water_at(*f.opening,x,z,sf,sf.ground_y);
        if (water.lake!=l.id || water.depth<=0) continue;
        auto key=Key::at(x,z);
        if (!m->tile(key)) m->load(key);
        outer[{key,m->tile(key)->zone_at(x,z)}].push_back(sf.ground_y);
    }
    for (int i=0;i<65536;++i) {
        const double x=b.west+(i%256)*2+1,z=b.north+(i/256)*2+1;
        const auto sf=f.body->sample_surface(x,z);
        const double h=m->fine()->cells()[i].h;
        if (sf.lake_id==b.lake && h>0 && !b.slot.contains(x,z) &&
            island_body_water_at(*f.opening,x,z,sf,sf.ground_y).lake==l.id) {
            basin.push_back(i);
            if (h>=(l.spill_m-l.floor_m)*.5) deep.push_back(i);
        }
        if ((b.along_x ? b.sign*(x-b.meter_x) : b.sign*(z-b.meter_z))>2 && std::abs(b.along_x?z-b.meter_z:x-b.meter_x)<64.) floodplain.push_back(i);
    }
    if (cut) {
        const auto edits=std::make_shared<const Edits>(Edits{}.cut_top(*f.body,b.slot,b.bottom));
        std::set<Key> keys;
        edits->visit(b.slot,[&](double x,double z,const auto &) {
            for (double offset:{-2.,2.}) {
                keys.insert(Key::at(x+offset,z)); keys.insert(Key::at(x,z+offset));
            }
        });
        m=m->with_bed(f.bed(edits),keys);
    }
    const int gauge=int((b.meter_z-b.north)/2)*256+int((b.meter_x-b.west)/2);
    const int cross=int((b.section-(b.along_x?b.west:b.north))/2)-1;
    const int line=int((b.along_x?b.meter_z-b.north:b.meter_x-b.west)/2);
    m->watch_section(cross,std::max(0,line-32),std::min(256,line+33),b.along_x);
    Measurements a;
    for (int sec=0;sec<=60;sec+=10) {
        while (m->audit().elapsed_s<sec) {
            const auto r=m->step(std::min(.1,sec-m->audit().elapsed_s));
            if (r.waiting_for_tiles) {std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;}
            inspect(*m,a.worst);
            a.sum=b.sign*m->section().volume_m3;
            a.peak=b.sign*m->section().peak_m3s;
            const auto &v=m->fine()->cells()[gauge];
            if (v.h>0) a.speed=std::max(a.speed,std::hypot(v.hu,v.hv)/v.h);
        }
        const auto &h=m->fine()->cells();
        double volume=0,head=0;
        int wet=0;
        for (int k:basin) volume+=h[k].h*4.;
        for (auto &[key,heights]:outer) {
            const double stage=m->tile(key.first)->zones()[key.second].storage.level(m->volume(key.first,key.second)).stage_m;
            for (double y:heights) volume+=4.*std::max(0.,stage-y);
        }
        for (int k:deep) head+=m->fine()->bed()[k].bed_y+h[k].h;
        for (int k:floodplain) if (h[k].h>=.08) ++wet;
        if (sec==0) {
            a.start_volume=volume; a.start_level=head/deep.size();
            a.start_stage=h[gauge].h+m->fine()->bed()[gauge].bed_y;
        } else if (volume>=a.volume || head/deep.size()>=a.level) a.falling=false;
        a.volume=volume; a.level=head/deep.size(); a.wet=std::max(a.wet,wet);
        a.stage=std::max(a.stage,h[gauge].h+m->fine()->bed()[gauge].bed_y);
        std::printf("  breach=%d t=%d V=%.4f H=%.7f downstream=%.7f speed=%.6f peak=%.6f out=%.4f wet=%d tiles=%zu rel=%.10g\n",
            cut,sec,volume,a.level,h[gauge].h+m->fine()->bed()[gauge].bed_y,a.speed,a.peak,a.sum,wet,m->loaded().size(),a.worst);
    }
    return a;
}
void lake(const Field &f) {
    Breach b(f);
    const auto natural=flood(f,b,false),cut=flood(f,b,true);
    check(cut.peak>1.5*natural.peak && cut.sum>2*natural.sum,"泄槽断面实测下泄峰值与总量显著上升");
    check(cut.stage>natural.stage+.2 && cut.speed>1.25*natural.speed && cut.wet>natural.wet,"下游水位、流速与湿区上升");
    check(cut.falling,"原湖固定足迹库存和深水区水位每十秒下降");
}

struct Cut {
    int id=-1;
    double x=0,z=0,y=0;
    MacroBounds box() const {return {x-1,z-1,x+1,z+1};}
    std::shared_ptr<const Edits> apply(const Field &f) const {
        return std::make_shared<const Edits>(Edits{}.cut_top(*f.body,box(),y));
    }
};
Cut select_cut(const Field &f,int kind) {
    // 按天然参考流量降序，在主轴中三分之一从中点向两侧选最靠近中心的实际开口。
    const auto &b=*f.body;
    std::vector<const ib::SubsurfaceCavity *> sources;
    for (const auto &cv:b.cavities) if (cv.kind==kind) sources.push_back(&cv);
    std::stable_sort(sources.begin(),sources.end(),[](auto a,auto b){return a->flow_mean_m3s>b->flow_mean_m3s;});
    for (const auto *cv:sources) {
        auto path=ConduitNetwork::make(*cv).path;
        double offset=INFINITY;
        Cut selected;
        for (size_t i=1;i+1<cv->nodes.size();++i) {
            const auto &node=cv->nodes[i];
            const double t=path->at(i).arc_m/path->back().arc_m;
            if (std::abs(t-.5)>=offset || (kind==0 && std::abs(t-.5)>1./6.)) continue;
            Cut p{cv->id,center(node.x),center(node.z),node.y};
            if (b.sample_geology_3d(p.x,p.y,p.z).cavity_id!=p.id) continue;
            auto edit=p.apply(f);
            auto q=MacroGeology::resolve(b,edit.get(),p.x,p.z);
            if (!q.valid_land || !q.exposed_cavity || q.cavity_id!=p.id || q.top_y>p.y-.1) continue;
            if (kind==0 && q.top_y<cv->nodes.back().y+cv->nodes.back().ry_m) continue;
            selected=p;offset=std::abs(t-.5);
        }
        if (selected.id>=0) return selected;
    }
    throw std::runtime_error("missing exposed cavity");
}
const ConduitPortal &port(const Conduit &c,PortalType type) {
    for (auto &p:c.portals) if (p.type==type) return p;
    throw std::runtime_error("missing portal");
}
void finite_stores(const Field &f) {
    auto dry=select_cut(f,2),closed=select_cut(f,1);
    const auto &b=*f.body;
    int wetted=0;
    for (const auto &cv:b.cavities) if (cv.kind!=0) cv.each_path([&](const auto &path) {
        for (auto &pt:path) wetted+=pt.water_depth_m>0;
    });
    std::printf("  nonkarst_wet_nodes=%d dry_id=%d dry_x=%.1f dry_z=%.1f dry_y=%.9f pocket=%d\n",
        wetted,dry.id,dry.x,dry.z,dry.y,closed.id);
    // 一个有限蓄水容器，进出都对同一水账。实际晶洞初始无水，先由地表高水位保守充水再撤蓄。
    for (int mode=0;mode<3;++mode) {
        const auto p=mode==0?dry:closed;
        auto terrain=f.bed(p.apply(f));
        ConduitNetwork pipes;
        pipes.configure(terrain);
        auto &c=pipes.state.active.at(p.id);
        if (mode==2) {
            ib::SubsurfaceCavity fixture;
            fixture.kind=1;
            fixture.nodes={{0,1,0,1,1,1},{2,1,0,1,1,0}};
            c=ConduitNetwork::make(fixture);
            c.portals.push_back({0,PortalType::cut,0.,0.,0.});
        }
        const auto s=c.path->at(c.portals.front().section);
        const double low=c.portals.front().bed;
        double tank=mode==1 ? s.capacity_m3 : 0.;
        const double total=tank+c.initial_m3;
        bool impounded=mode==1;
        const auto read=[&](const ConduitPortal &,double) {
            return SurfacePort{low,impounded?s.crown:low,impounded?tank:0.};
        };
        const auto write=[&](const ConduitPortal &,double delta) {tank+=delta;};
        if (impounded) {
            ConduitNetwork::advance(c,1.,read,write);
            impounded=false;
            // 恢复原岩盖住含水晶洞，再次切开时只允许取回此前实际蓄入的库存。
            ConduitNetwork sealed,reopened;
            sealed.configure(f.bed());
            sealed.inherit(pipes.state);
            const auto &trapped=sealed.state.active.at(p.id);
            check(trapped.portals.empty() && trapped.current_m3()>0 && trapped.current_m3()==c.current_m3(),
                  "真实断层晶洞回填封闭后保留有限库存");
            reopened.configure(terrain);
            reopened.inherit(sealed.state);
            c=reopened.state.active.at(p.id);
        }
        const auto &mouth=c.portals.front();
        const double filled=c.current_m3();
        double first=0,last=0;
        bool falling=true;
        for (int i=0;i<600;++i) {
            ConduitNetwork::advance(c,.05,read,write);
            const auto q=-mouth.flow_m3s;
            if (!i) first=q;
            else falling&=q<=last+1.e-10;
            last=q;
        }
        std::printf("  pocket mode=%d initial=%.10g filled=%.10g first=%.10g last=%.10g out=%.10g remaining=%.10g rel=%.10g\n",
            mode,c.initial_m3,filled,first,last,c.out_m3,c.current_m3(),c.residual_m3()/std::max(1.,total));
        check(falling && (mode==0?c.out_m3==0:first>0 && last<first && c.current_m3()<1.e-8) &&
            c.out_m3<=filled+1.e-9 && c.residual_m3()<1.e-8 && std::abs(tank+c.current_m3()-total)<1.e-8,
            "干洞无水，含水囊先涌后衰且无无限水源");
    }
}

void intermittent() {
    ib::SubsurfaceCavity pipe;
    pipe.open_outlet=true;
    pipe.nodes={{0,1,0,1,1,1},{4,1,0,1,1,0},{8,1,0,1,1,0}};
    auto c=ConduitNetwork::make(pipe);
    double collected=0.;
    const auto read=[](const ConduitPortal &,double){return SurfacePort{};};
    const auto write=[&](const ConduitPortal &,double v){collected+=v;};
    for (int k=0;k<200;++k) ConduitNetwork::advance(c,.1,read,write);
    std::printf("  intermittent initial=%.12g release=%.12g stock=%.12g residual=%.12g\n",
                c.initial_m3,collected,c.current_m3(),c.residual_m3());
    check(collected>0 && collected<=c.initial_m3 && c.residual_m3()<=1.e-8 &&
          *std::min_element(c.volumes.begin(),c.volumes.end())>=0,"无补给管道跨干段顺坡输送有限湿段库存");
}

void advance(TiledMacroWater &water,double seconds,double &worst) {
    const double until=water.audit().elapsed_s+seconds;
    while (water.audit().elapsed_s<until) {
        const auto s=water.step(std::min(.1,until-water.audit().elapsed_s));
        if (s.waiting_for_tiles) {std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;}
        inspect(water,worst);
    }
}

void reverse(Conduit c) {
    // 对同一条实岛管道施加两座有限蓄水池。先按天然水头过流，再把高位备用水池接到返泉端。
    const auto &sink=port(c,PortalType::sink),&spring=port(c,PortalType::spring);
    const double upstream=sink.surface_head,downstream=spring.surface_head;
    double left=4.*(upstream-sink.bed),right=4.*(downstream-spring.bed);
    double reserve=4.*(upstream-downstream+1.);
    const double total=left+right+reserve+c.current_m3();
    const auto read=[&](const ConduitPortal &p,double bottom) {
        const double v=p.type==PortalType::sink?left:right;
        return SurfacePort{p.bed,p.bed+v/4.,std::max(0.,v-4.*std::max(0.,bottom-p.bed))};
    };
    const auto write=[&](const ConduitPortal &p,double v){(p.type==PortalType::sink?left:right)+=v;};
    ConduitNetwork::advance(c,.1,read,write);
    const double initial=spring.flow_m3s;
    right+=reserve;
    reserve=0;
    const double before=right;
    ConduitNetwork::advance(c,.1,read,write);
    const double err=std::abs(left+right+c.current_m3()-total);
    std::printf("  reversal forward=%.12g reverse=%.12g Hsurf=%.12g Hpipe=%.12g supply=%.12g delta=%.10g\n",
        initial,spring.flow_m3s,spring.surface_head,spring.pipe_head,before-right,err);
    check(initial<0 && spring.flow_m3s>0 && spring.surface_head>spring.pipe_head && before>right &&
          sink.flow_m3s<0 && left>=0 && right>=0 && c.residual_m3()<1.e-8 && err<1.e-8,
          "有限蓄池抬高返泉水头后，原返泉倒灌并向低端出水");
}

void archive(const Field &f,TiledMacroWater &m,JobPool &pool,const Cut &cut,double &worst) {
    const auto id=f.identity(m);
    const auto bytes=encode_water_state(m.snapshot().export_state(id,false));
    const auto state=decode_water_state(bytes,id);
    const auto tag=bytes.rfind("CND1");
    if (tag==std::string::npos || bytes.find("COL1")>=tag) throw std::runtime_error("missing COL1+CND1");
    check(bytes.at(4)==2 && encode_water_state(state)==bytes,"ZHWS v2 两个可选扩展逐位往返");
    int rejected=0;
    auto candidate=state;
    auto bad=[&](std::string raw,bool seal=true) {
        if (seal) {
            const auto crc=water_crc32(std::string_view(raw).substr(0,raw.size()-4));
            for (int i=0;i<4;++i) raw[raw.size()-4+i]=char(crc>>(8*i));
        }
        std::string error;
        if (!try_read_water_state(raw,id,candidate,error) && !error.empty() && encode_water_state(candidate)==bytes)
            ++rejected;
    };
    auto broken=bytes;
    broken[tag]^=1; bad(broken);
    broken=bytes; broken[28]^=1; bad(broken);
    broken=bytes; broken.back()^=1; bad(broken,false);
    bad(bytes.substr(0,bytes.size()-1));
    broken=bytes; broken[tag+7]=char(0xff); bad(broken);
    for (double v:{-1.,std::numeric_limits<double>::quiet_NaN(),state.conduits.active.begin()->second.volumes[0]+1.}) {
        broken=bytes;
        std::memcpy(&broken[tag+49],&v,sizeof(v));
        bad(broken);
    }
    check(rejected==8,"坏 CND1、错地形、CRC、截断、超长、负库、NaN、失衡均拒绝且不改旧态");
    TiledMacroWater copy(m.cache().terrain(),pool,budget,0.);
    copy.import_state(state,id,true);
    double delta=0;
    auto compare=[&]() {
        delta=std::max(delta,std::abs(m.audit().current_m3-copy.audit().current_m3));
        for (const auto &[cid,a]:m.conduits().active) {
            const auto &b=copy.conduits().active.at(cid);
            delta=std::max({delta,std::abs(a.in_m3-b.in_m3),std::abs(a.out_m3-b.out_m3)});
            for (size_t k=0;k<a.volumes.size();++k) delta=std::max(delta,std::abs(a.volumes[k]-b.volumes.at(k)));
        }
    };
    compare();
    advance(m,.25,worst); advance(copy,.25,worst);
    compare();
    check(delta<=1.e-8,"恢复时和续跑后逐段管库、交换量、地表库存一致");
    auto before=copy.audit();
    const double west=state.center_x-256,north=state.center_z-256;
    copy.sleep();
    auto jump=[&](const MacroBudget &a) {
        return std::max({std::abs(copy.audit().current_m3-a.current_m3),
            std::abs(copy.audit().conduit.current_m3-a.conduit.current_m3),
            std::abs(copy.audit().conduit.in_m3-a.conduit.in_m3),std::abs(copy.audit().conduit.out_m3-a.conduit.out_m3)});
    };
    const double leave=jump(before);
    copy.catchup_macro(2.);
    inspect(copy,worst);
    const auto away=copy.audit();
    copy.activate(west,north);
    const double enter=jump(away);
    std::printf("  CND1 bytes=%zu rejected=%d delta=%.10g leave=%.10g enter=%.10g catchup_in=%.10g catchup_out=%.10g worst=%.10g\n",
        bytes.size(),rejected,delta,leave,enter,away.conduit.in_m3-before.conduit.in_m3,away.conduit.out_m3-before.conduit.out_m3,worst);
    check(leave==0 && enter==0 && away.conduit.in_m3>before.conduit.in_m3 && away.conduit.out_m3>before.conduit.out_m3,
          "撤窗交回宏观续算再开窗，管库和地表零跳变");
    auto hole=std::make_shared<const Edits>(cut.apply(f)->punch(*f.body,cut.box()));
    auto punched=copy.with_bed(f.bed(hole),{Key::at(cut.x,cut.z)});
    const double lost=punched->audit().conduit.removed_m3;
    advance(*punched,.25,worst);
    const auto &u=punched->audit().conduit;
    std::printf("  drain local=%.12g continued=%.12g residual=%.10g combined=%.10g\n",
        lost,u.removed_m3-lost,u.residual_m3(),worst);
    check(lost>0 && u.removed_m3>lost && port(punched->conduits().active.at(cut.id),PortalType::cut).drain,
          "贯穿移除本段库存且两侧继续向云海外排");
}

void karst(const Field &f) {
    const auto cut=select_cut(f,0);
    const auto &cv=f.body->cavities[cut.id];
    const auto &a=cv.nodes.front(),&z=cv.nodes.back();
    const auto align=[](double v) {return 32.*std::round(v/32.)-256;};
    const double west=align(cut.x),north=align(cut.z);
    std::printf("  karst id=%d x=%.1f z=%.1f y=%.10f sx=%.4f sz=%.4f ex=%.4f ez=%.4f west=%.0f north=%.0f\n",
        cut.id,cut.x,cut.z,cut.y,a.x,a.z,z.x,z.z,west,north);
    JobPool pool;pool.start(8);
    {
        const auto [x,z]=swe_c2_checks::station(1);
        TiledMacroWater opening(f.bed(),pool,budget,0.);
        opening.activate(align(x),align(z));
        const auto bytes=encode_water_state(opening.snapshot().export_state(f.identity(opening),false));
        std::printf("  opening blocks=%zu active=%zu version=%d\n",opening.loaded().size(),opening.conduits().active.size(),int(bytes[4]));
        check(opening.loaded().size()==4 && opening.conduits().active.empty() && bytes[4]==1,"首站四块无天然口，未改地保持 v1");
    }
    TiledMacroWater original(f.bed(),pool,budget,0.);
    original.activate(west,north);
    original.load(Key::at(a.x,a.z));
    double worst=0;
    advance(original,.2,worst);
    const auto pre=original.conduits().active.at(cut.id);
    const auto plain=encode_water_state(original.snapshot().export_state(f.identity(original),false));
    reverse(pre);
    check(plain.find("CND1")!=std::string::npos && plain.find("COL1")==std::string::npos &&
          encode_water_state(decode_water_state(plain,f.identity(original)))==plain,
          "天然口激活独立 CND1，不依赖改地产流");
    const auto edits=cut.apply(f);
    auto changed=original.with_bed(f.bed(edits),{Key::at(cut.x,cut.z)});
    advance(original,1.,worst);
    advance(*changed,1.,worst);
    const auto &c=changed->conduits().active.at(cut.id);
    const auto &control=port(original.conduits().active.at(cut.id),PortalType::spring);
    const auto &spring=port(c,PortalType::spring),&branch=port(c,PortalType::cut);
    const double baseline=port(pre,PortalType::spring).out_m3;
    std::printf("  karst initial=%.12g current=%.12g spring_before=%.12g spring_after=%.12g control_Q=%.12g spring_Q=%.12g cut_out=%.12g sink_in=%.12g residual=%.11g combined=%.11g\n",
        c.initial_m3,c.current_m3(),control.out_m3-baseline,spring.out_m3-baseline,-control.flow_m3s,-spring.flow_m3s,
        branch.out_m3,port(c,PortalType::sink).in_m3,c.residual_m3(),worst);
    check(c.initial_m3>0 && branch.out_m3>0 && control.out_m3>spring.out_m3 && control.flow_m3s<spring.flow_m3s &&
          c.residual_m3()<1.e-8,"真实暗河中段切露后返泉流量和累计出流同步下降");
    archive(f,*changed,pool,cut,worst);
}

} // namespace conduit_checks
void test_hydro_conduit_2b2() try {
    using namespace conduit_checks;
    Field f;
    intermittent();
    finite_stores(f);
    karst(f);
    lake(f);
} catch(const std::exception &e) {check(false,e.what());}
