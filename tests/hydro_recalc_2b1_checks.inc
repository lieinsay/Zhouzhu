namespace hydro_recalc_checks {
namespace ib=skyisle::island;
using namespace swe;
using Edits=MacroTerrainEdits;
constexpr double day=ib::HydroInput::day_seconds;
struct Field {
    std::shared_ptr<const ib::HydroInput> input;
    std::shared_ptr<const ib::IslandBody3D> body;
    std::shared_ptr<const IslandBodySnapshot> opening;
    uint64_t version,hydro_version;
    CalendarRules calendar;
    double start;
    explicit Field(const std::string &root=std::string(ZHOUZHU_SOURCE_DIR)+"/build/island-body-6068-hydro2/game/groups/6068/") {
        const auto path=root+"watershed/";
        auto raw=read_bytes(path+"island-1.hydro"),zib=read_bytes(path+"island-1.zib"),w=read_bytes(path+"weather.bin");
        std::string err;
        GenConfig cfg;
        Climate climate;
        if (!parse_gen_config(read_bytes(path+"config.tsv"),cfg,err) || !parse_climate(read_bytes(root+"weather.tsv"),climate,err))
            throw std::runtime_error(err);
        calendar=climate.calendar;
        const ib::HydroIdentity id{42,6068,1,cfg.island_sha1,85,27000.};
        input=std::make_shared<const ib::HydroInput>(gen_export::read_island_hydro(id,zib,w,raw,&body));
        version=IslandBedSampler::archive_version(zib);
        hydro_version=IslandBedSampler::archive_version(raw);
        start=id.start_day*day+id.start_seconds;
        const auto wx=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t*>(w.data()),w.size(),id.node,cfg);
        opening=solve_island_body_snapshot(body,wx,start/day);
        std::printf("  ZHY1 cells=%zu days=%zu reaches=%d lakes=%d rim=%.5f ref=%.5f lapse=%.5f rain=%.6f lat=%.5f\n",
            input->cells().size(),input->days().size(),input->reaches(),input->lakes(),
            body->rim_m,body->ref_height_m,body->lapse_c_km,body->mean_rain_mm,calendar.latitude_deg);
    }
    MacroTerrain bed(std::shared_ptr<const Edits> edit={}) const {
        auto t=MacroTerrain::island(opening,input,version,calendar);
        if (edit) t.bed=std::make_shared<IslandBedSampler>(body,version,std::move(edit));
        return t;
    }
    WaterIdentity identity(const TiledMacroWater &w) const {
        return {body->seed,body->node_id,body->island_id,w.cache().terrain().bed->terrain_version(),
                hydro_version,start/day};
    }
};

void baseline(const Field &f) {
    const auto &h=*f.input;
    Edits none;
    const auto blank=HydroOverlay::build(*f.body,h,&none,f.calendar);
    const auto map=recalculate_catchments(*f.body,h,blank.get());
    int mismatch=0;
    for (size_t i=0;i<map.areas.size();++i) {
        const auto &a=h.areas()[i],&b=map.areas[i];
        mismatch+=a.land_m2!=b.land_m2 || a.lake_m2!=b.lake_m2 || a.effective_m2!=b.effective_m2;
    }
    for (size_t i=0;i<h.cells().size();++i)
        mismatch+=map.owner[i]!=h.cells()[i].owner || map.station[i]!=h.cells()[i].station;
    const auto total=h.integrate(f.start,f.start+day);
    ReceiverSupply routing(h,map,nullptr);
    const auto q=routing.volumes(h,f.start,f.start+day,{},nullptr);
    const double delta=std::abs(std::accumulate(q.begin(),q.end(),0.)-total.supply_m3())/total.supply_m3();
    double worst=0;
    for (size_t i=0;i<h.cells().size();i+=97) {
        const auto &c=h.cells()[i];
        const double expected=c.lake_surface?total.rain_mm*.001*c.area_m2:
            total.runoff_m3()/h.area().effective_m2*c.runoff_ratio*c.area_m2;
        worst=std::max(worst,std::abs(expected-h.integrate_cell(i,f.start,f.start+day).supply_m3())/std::max(1.,expected));
    }
    std::printf("  baseline mismatch=%d total_rel=%.12g cell_rel=%.12g area=%.0f effective=%.6f\n",
        mismatch,delta,worst,h.area().land_m2+h.area().lake_m2,h.area().effective_m2);
    check(!blank && !mismatch && delta<=1.e-12 && worst<=1.e-12,"空改地 A0 全岛、单格、逐归属原值");
}

// 32 m 宏观单元的 2 m 实床子域。只把这 1024 m² 足迹的实际产流交给表面，
// 从外排和剩余水量反算输入，独立于陆面库的闭账。
struct SurfaceLedger {
    MacroWater surface;
    std::vector<swe::WaterPoint> inlet;
    double worst=0.;
    SurfaceLedger(const IslandBedSampler &bed,double x,double z)
        :surface(HydraulicTable(bed,{1,1,32.,x-16,z-16,Boundary::open,Boundary::open,Boundary::open,Boundary::open})),
         inlet{{x,z,0.}} {}
    void receive(double duration,double runoff_mm,double expected_mm) {
        const auto &audit=surface.audit();
        const double end=audit.elapsed_s+duration;
        inlet[0].flow_m3s=runoff_mm*1.024/duration;
        while (audit.elapsed_s<end) {
            surface.step(std::min(300.,end-audit.elapsed_s),inlet);
            worst=std::max(worst,audit.residual_m3()/std::max(1.,audit.injected_m3));
        }
        const double volume=expected_mm*1.024;
        worst=std::max(worst,std::abs(volume-audit.boundary_out_m3-audit.current_m3)/std::max(1.,volume));
    }
    bool clean() const {
        const auto &a=surface.audit();
        return worst<=1.e-8 && !a.nan_inf_events && !a.negative_depth_events && !a.clamped_volume_m3;
    }
};

void pulse(const Field &f) {
    const auto &p=f.input->parameters();
    // 取开局首个完整暖雨日的原始雨型，随后无雨，三组外界条件完全相同。
    auto rain=f.input->days().at(size_t(f.start/day)+1);
    const ib::HydroDay dry{0.,rain.temp_c,{0.,0.,0.}};
    const auto flat=macro_geo_checks::flat_body();
    const IslandBedSampler bed(flat,1);
    std::array<double,3> peaks{},tails{},base{};
    int i=0;
    for (auto mat:{ib::SUB_MARL,ib::SUB_REGOLITH,ib::SUB_PUMICE}) {
        const auto k=p.ksat_m_day[mat];
        base[i]=adjusted_baseflow(p.bfi,k,p.ksat_m_day[ib::SUB_REGOLITH]);
        const HydroClimate c{f.body->ref_height_m,0.,1.,f.input->reference_runoff_ratio(),base[i]};
        SurfaceLedger surface(bed,256,256);
        ib::HydroStores stores{};
        double supply=0,loss=0,worst=0,gross=0;
        for (int hour=0;hour<21*24;++hour) {
            auto v=advance_storm(hour<24?rain:dry,p,c,stores,(hour%24)*3600.,(hour%24+1)*3600.);
            supply+=v.runoff_mm(); loss+=v.loss_mm;
            peaks[i]=std::max(peaks[i],v.runoff_mm()*24.);
            tails[i]=v.runoff_mm()*24.;
            gross+=v.rain_mm;
            surface.receive(3600.,v.runoff_mm(),gross-loss-stores.fast_mm-stores.slow_mm);
            worst=std::max(worst,std::abs(gross-supply-loss-stores.fast_mm-stores.slow_mm)/rain.rain_mm);
        }
        std::printf("  pulse mat=%d ksat=%.6f bfi=%.10f rain=%.7f peak_mm_d=%.9f tail_mm_d=%.9f slow_mm=%.7f rel=%.12g\n",
            int(mat),k,base[i],rain.rain_mm,peaks[i],tails[i],stores.slow_mm,worst);
        std::printf("  pulse_surface mat=%d joint_rel=%.12g peak_to_tail=%.10g\n",int(mat),surface.worst,tails[i]/peaks[i]);
        check(surface.clean() && std::abs(gross-rain.rain_mm)<1.e-10 && worst<1.e-12 && stores.snow_mm==0 &&
              stores.slow_mm>=0 && stores.fast_mm>=0,"等雨脉冲库存非负、陆地与地表联合闭合");
        ++i;
    }
    check(base[0]<base[1] && base[1]==p.bfi && base[1]<base[2] && peaks[0]>peaks[1] && peaks[1]>peaks[2] &&
          tails[0]<tails[1] && tails[1]<tails[2],"同温同雨下泥灰岩峰高尾低，浮石峰低尾长");
}

void lake_edge(const Field &f) {
    const auto &h=*f.input;
    const auto &g=h.grid();
    for (uint32_t i=0;i<h.cells().size();++i) {
        const auto &site=h.cells()[i];
        if (!site.lake_surface) continue;
        const double x=g.x0_m+g.spacing_m*(site.grid%g.cols),z=g.z0_m+g.spacing_m*(site.grid/g.cols);
        const auto edit=std::make_shared<const Edits>(Edits{}.punch(*f.body,{x-8,z-8,x+8,z+8}));
        auto t=f.bed(edit);
        t.recalculate();
        const auto &col=t.overlay->cells.at(i);
        if (col.lake_m2<4 || col.land_m2<4) continue;
        // 同一控制格的湖面可能跨页。各水力分区的实际接收足迹须精确拼回原格。
        double lake=0.,land=0.;
        t.initial_depth={};
        for (int tz=int(std::floor((z-50.)/512.));tz*512.<z+50.;++tz)
            for (int tx=int(std::floor((x-50.)/512.));tx*512.<x+50.;++tx) {
                MacroTile tile(t,swe::TileKey{tx,tz});
                for (const auto &zone:tile.zones()) for (const auto &part:zone.local) if (part.index==i) {
                    lake+=part.lake;
                    land+=part.land;
                }
            }
        ColumnState state;
        state.replace(h,f.start,nullptr,t.overlay.get());
        std::map<uint32_t,ColumnFlux> flux;
        state.advance(h,*t.overlay,f.start,f.start+day,flux);
        const auto &q=flux.at(i);
        const double direct=q.volume(lake,true),runoff=q.volume(land,false);
        std::printf("  lake_edge index=%u lake=%.6f land=%.6f hole=%.6f direct=%.9f runoff=%.9f rel=%.12g\n",
            i,lake,land,col.missing_m2,direct,runoff,state.audit.relative());
        check(std::abs(lake-col.lake_m2)+std::abs(land-col.land_m2)<1.e-7 && col.missing_m2==256. &&
              std::abs(direct+runoff-state.audit.supplied_m3)<1.e-7 && direct>0 && state.audit.relative()<=1.e-8,
              "湖陆混合控格逐分区拼接，湖面直雨和陆地产流都避开天窗");
        return;
    }
    check(false,"实岛缺少湖陆混合格");
}

void peak(const Field &f) {
    const auto &h=*f.input;
    const auto &g=h.grid();
    const auto it=std::max_element(h.cells().begin(),h.cells().end(),[](const auto &a,const auto &b) {
        return a.elevation_m<b.elevation_m;
    });
    const double x=g.x0_m+it->grid%g.cols*g.spacing_m,z=g.z0_m+it->grid/g.cols*g.spacing_m;
    const double radius=g.spacing_m*.5,level=it->elevation_m-500.;
    const auto edits=Edits{}.cut_top(*f.body,{x-radius,z-radius,x+radius,z+radius},level);
    const IslandBedSampler summit(f.body,f.version,std::make_shared<const Edits>(edits));
    SurfaceLedger surface(summit,x,z);
    const auto map=HydroOverlay::build(*f.body,h,&edits,f.calendar);
    const auto &col=map->cells.at(uint32_t(it-h.cells().begin()));
    const auto &a=col.original,&b=col.current;
    const double drop=a.elevation_m-b.elevation_m;
    const double start=h.year_days*day;
    ColumnState cut;
    cut.replace(h,start,nullptr,map.get());
    auto stock=column_history(h,a,start);
    const auto initial=stock;
    auto split=stock;
    auto all=advance_column(h,a,split,start,start+h.year_days*day);
    double rain=0,evap=0,out=0,worst=0,cut_runoff=0,cut_rain=0;
    double peaks[]={stock.snow_mm,0.};
    int last_snow[]={-1,-1};
    int melt[]={-1,-1};
    std::map<uint32_t,ColumnFlux> flux;
    std::printf("  summit cells=%zu land=%.3f lake=%.3f original_land=%.3f original_mat=%d exposed_mat=%d\n",
        map->cells.size(),col.land_m2,col.lake_m2,col.old_land_m2,int(it->material),col.material);
    std::printf("  summit x=%.3f z=%.3f level=%.10f old=%.8f new=%.8f drop=%.6f scale=%.9f warming=%.9f r0=%.10f r1=%.10f k=%.6f bfi=%.8f snow_removed=%.9f sub_removed=%.9f\n",
        x,z,level,a.elevation_m,b.elevation_m,drop,b.precipitation_scale,b.offset_c-a.offset_c,a.runoff_ratio,b.runoff_ratio,
        col.ksat_m_day,b.bfi,cut.audit.terrain_removed_snow_m3,cut.audit.terrain_removed_subsurface_m3);
    check(drop>=400 && drop<=600 && b.precipitation_scale<1 && b.runoff_ratio<a.runoff_ratio &&
          std::abs((b.offset_c-a.offset_c)-drop*f.body->lapse_c_km*.001)<1.e-12 &&
          cut.audit.terrain_removed_snow_m3>0 && cut.audit.terrain_removed_subsurface_m3>0,
          "最高控制格削峰后升温、减雨、径流率下降，雪和地下水分账移除");
    for (int d=0;d<h.year_days;++d) {
        const double t=start+d*day;
        const auto q=advance_column(h,a,stock,t,t+day);
        cut.advance(h,*map,t,t+day,flux);
        const auto &s=cut.entries.front().stores;
        cut_runoff+=flux.begin()->second.runoff_mm();
        cut_rain+=flux.begin()->second.rain_mm;
        const auto &ledger=cut.audit;
        const double available=ledger.initial_m3+ledger.rain_m3-ledger.loss_m3-ledger.current_m3-
            ledger.terrain_removed_snow_m3-ledger.terrain_removed_subsurface_m3;
        surface.receive(day,flux.begin()->second.runoff_mm(),available*1000./col.land_m2);
        rain+=q.rain_mm;out+=q.runoff_mm();evap+=q.loss_mm;
        const double balance=initial.snow_mm+initial.fast_mm+initial.slow_mm+rain-out-evap-stock.fast_mm-stock.slow_mm-stock.snow_mm;
        worst=std::max({worst,std::abs(balance)/std::max(1.,rain),cut.audit.relative()});
        // 冷季至热季间最后有雪的日号。另记首个确有积雪被融化的日号。
        if (d<h.year_days/2) {
            peaks[0]=std::max(peaks[0],stock.snow_mm); peaks[1]=std::max(peaks[1],s.snow_mm);
            if (stock.snow_mm>0) last_snow[0]=d;
            if (s.snow_mm>0) last_snow[1]=d;
            if (melt[0]<0 && q.melt_mm>0) melt[0]=d;
            if (melt[1]<0 && flux.begin()->second.melt_mm>0) melt[1]=d;
        }
        if (d%28==27) std::printf("  month=%d natural_snow=%.6f cut_snow=%.6f natural_runoff=%.6f cut_runoff=%.6f\n",
            d/28+1,stock.snow_mm,s.snow_mm,out,cut_runoff);
    }
    const double control_supply=.001*(col.old_land_m2*out+col.lake_m2*rain);
    const double new_supply=.001*(col.land_m2*cut_runoff+col.lake_m2*cut_rain);
    std::printf("  summit combined_m3=%.8f/%.8f lake_direct_m3=%.8f/%.8f actual=%.8f\n",
        control_supply,new_supply,.001*col.lake_m2*rain,.001*col.lake_m2*cut_rain,cut.audit.supplied_m3);
    std::printf("  summit_surface joint_rel=%.12g out=%.7f current=%.7f\n",surface.worst,
        surface.surface.audit().boundary_out_m3,surface.surface.audit().current_m3);
    check(surface.clean() && map->cells.size()==1 && col.old_land_m2==col.land_m2 && new_supply<control_supply &&
          std::abs(new_supply-cut.audit.supplied_m3)<1.e-8,"分开积分湖面直雨与陆地产流，两组按相同面积闭合");
    std::printf("  winter peak=%.9f/%.9f melt_start=%d/%d last_snow=%d/%d annual=%.8f/%.8f rain=%.8f/%.8f rel=%.11g split_mm=%.12g\n",
        peaks[0],peaks[1],melt[0],melt[1],last_snow[0],last_snow[1],out,cut_runoff,rain,cut_rain,
        worst,std::abs(all.runoff_mm()-out));
    check(peaks[1]<peaks[0] && last_snow[1]<last_snow[0] && melt[1]>=0 && melt[1]<melt[0] && cut_runoff<out &&
          worst<1.e-8 && std::abs(all.runoff_mm()-out)<1.e-9,"冷季积雪峰降低、融尽提前、全年产流下降及整段分段同解");
}

// 实际 2 m 床面上的局部二维断面。外域按 ZHY1 的首受水端零时滞口径汇流，
// 仅使用区间解析水量，不用累计河站 Q，不开启 WaterWorks，也不在子域重复施雨。
struct SectionRun {
    MacroWater water;
    double worst=0;
    int site;
    std::vector<swe::WaterPoint> boundary;
    SectionRun(const IslandBedSampler &bed,Grid grid,double x,double z,double stage)
        :water(HydraulicTable(bed,grid),stage),site(water.table().site_at(x,z)),boundary{{x,z,0.}} {}
    double depth() const {
        const auto &s=water.table().sites().at(site);
        return std::max(0.,water.table().zones().at(s.zone).storage.stage(water.volumes().at(s.zone))-s.bed.bed_y);
    }
    void hour(double volume) {
        auto &a=water.audit();
        const double end=a.elapsed_s+3600.;
        boundary.front().flow_m3s=volume/3600.;
        while (a.elapsed_s<end) {
            water.step(std::min(30.,end-a.elapsed_s),boundary);
            worst=std::max(worst,a.residual_m3()/std::max(1.,a.initial_m3+a.injected_m3));
        }
    }
    bool clean() const {
        const auto &a=water.audit();
        return worst<=1.e-8 && !a.negative_depth_events && !a.nan_inf_events && a.clamped_volume_m3==0;
    }
};

void resumable(const Field &f,const std::shared_ptr<const Edits> &edit,double x,double z) {
    JobPool pool;
    pool.start(6);
    const auto terrain=f.bed();
    constexpr size_t memory=256ull<<20;
    TiledMacroWater plain(terrain,pool,memory,0.);
    // 把断口放到精细窗边界，强制一个 100 m 控格同时交给宏观分区和 2 m 精细柱。
    const double west=32.*std::floor(x/32.),north=32.*std::floor(z/32.)-256.;
    plain.activate(west,north);
    const auto first=encode_water_state(plain.snapshot().export_state(f.identity(plain),false));
    check(first[4]==1,"未改地仍写 ZHWS v1");
    auto changed=f.bed(edit);
    std::set<swe::TileKey> keys;
    for (double u:{x-10.,x+10.}) for (double v:{z-10.,z+10.}) keys.insert(swe::TileKey::at(u,v));
    auto running=plain.with_bed(changed,keys);
    const auto &t=running->cache().terrain();
    if (!t.overlay) throw std::runtime_error("missing hydro overlay");
    auto advance=[](TiledMacroWater &water,double seconds) {
        const double end=water.audit().elapsed_s+seconds;
        while (water.audit().elapsed_s<end) {
            const auto step=water.step(end-water.audit().elapsed_s);
            if (step.waiting_for_tiles) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    advance(*running,.25);
    const auto id=f.identity(*running);
    const auto frame=running->snapshot();
    const auto saved=encode_water_state(frame.export_state(id,false));
    const auto verified=decode_water_state(saved,id);
    const auto &entries=running->hydro_columns().entries;
    check(saved[4]==2 && !entries.empty() && verified.columns.entries.size()==entries.size() &&
          encode_water_state(verified)==saved && !running->read(x,z),"ZHWS v2 紧凑列往返逐位一致且天窗不接收供水");
    int rejected=0;
    auto guard=verified;
    auto bad=[&](std::string raw,bool reseal) {
        if (reseal) {
            auto crc=water_crc32(std::string_view(raw).substr(0,raw.size()-4));
            for (int i=0;i<4;++i) raw[raw.size()-4+i]=char(crc>>(8*i));
        }
        std::string error;
        if (!try_read_water_state(raw,id,guard,error) && !error.empty() && encode_water_state(guard)==saved) ++rejected;
    };
    auto broken=saved;
    broken[4]=9; bad(broken,true);
    broken=saved; broken.back()^=1; bad(broken,false);
    broken=saved; broken[9]^=1; bad(broken,true);
    bad(saved.substr(0,saved.size()-1),true);
    broken=saved; broken[broken.size()-5]=char(0x7f); broken[broken.size()-6]=char(0xf8); bad(broken,true);
    broken=saved; broken[broken.size()-5]=char(0xbf); bad(broken,true);
    check(rejected==6,"坏版本、CRC、身份、截断、非有限与负库存均拒绝且不污染旧档");
    TiledMacroWater loaded(t,pool,memory,0.);
    loaded.import_state(verified,id,true);
    advance(*running,.25);
    advance(loaded,.25);
    double diff=0;
    for (size_t k=0;k<entries.size();++k) {
        const auto &a=entries[k].stores,&b=loaded.hydro_columns().entries.at(k).stores;
        diff=std::max({diff,std::abs(a.snow_mm-b.snow_mm),std::abs(a.fast_mm-b.fast_mm),std::abs(a.slow_mm-b.slow_mm)});
    }
    const auto &a=running->audit(),&b=loaded.audit();
    const auto &s=running->hydro_columns().audit;
    std::printf("  resume v1=%zu v2=%zu cols=%zu rejected=%d stocks_delta=%.12g water_delta=%.12g local=%.9g all=%.9g snow_removed=%.12g sub_removed=%.12g land_rel=%.12g surface_rel=%.12g\n",
        first.size(),saved.size(),entries.size(),rejected,diff,std::abs(a.current_m3-b.current_m3),
        s.supplied_m3,a.hydro_supply_m3,s.terrain_removed_snow_m3,s.terrain_removed_subsurface_m3,s.relative(),
        a.residual_m3()/std::max(1.,a.initial_m3));
    check(diff<=1.e-10 && std::abs(a.current_m3-b.current_m3)<=1.e-8*std::max(1.,a.current_m3) &&
          s.supplied_m3>0 && s.terrain_removed_subsurface_m3>0 && s.relative()<=1.e-8 &&
          a.residual_m3()<=1.e-8*std::max(1.,a.initial_m3) && !a.negative_volume_events && !a.nan_inf_events &&
          !a.clamped_volume_m3,"改地粗细交界恢复后按同一时钟续算，陆面与水面双账闭合");
    const auto old=loaded.hydro_columns().audit;
    loaded.catchup_macro(2.);
    check(loaded.hydro_columns().audit.supplied_m3>old.supplied_m3 && loaded.hydro_columns().audit.relative()<1.e-8,
          "离岛纯宏观续算接手原精细窗的局地供水");
}

void tributary(const Field &f) {
    const auto &h=*f.input;
    const auto &b=*f.body;
    std::vector<std::map<int,double>> station_area(h.reaches());
    std::set<int> downstream;
    for (const auto &t:h.transfers()) if (t.cavity<0) downstream.insert(t.to);
    for (const auto &c:h.cells()) if (c.owner<h.reaches()) station_area[c.owner][c.station]+=c.area_m2*double(c.runoff_ratio);
    int reach=-1,station=-1;
    double best=0;
    // 单一上游、无湖泊和暗河旁路的常流支流。按上半段最大直接集水面积选定断口。
    for (int i=0;i<h.reaches();++i) {
        const auto &r=b.reaches[i];
        if (r.is_main_stem || r.is_ephemeral || r.into_cavity>=0 || r.from_lake>=0 ||
            r.down_reach<0 || downstream.count(i) || r.length_m<300.) continue;
        for (auto [j,area]:station_area[i]) if (j>=0 && r.stations.at(j).s_m<.5*r.length_m && area>best) {
            reach=i;station=j;best=area;
        }
    }
    if (reach<0) throw std::runtime_error("missing headwater tributary");
    const auto &r=b.reaches[reach];
    const auto &up=r.stations.at(station);
    const double x=std::round(up.x/2.)*2.,z=std::round(up.z/2.)*2.;
    const auto edit=std::make_shared<const Edits>(Edits{}.punch(b,{x-8,z-8,x+8,z+8}));
    const auto overlay=HydroOverlay::build(b,h,edit.get(),f.calendar);
    const auto before=recalculate_catchments(b,h,nullptr);
    const auto after=recalculate_catchments(b,h,overlay.get());
    const auto &a=before.areas.at(reach),&c=after.areas.at(reach);
    const int hole=after.rim+1;
    const auto &v=after.areas.at(hole);
    double area=after.removed_m2,captured=0,lost=0,effective=0;
    for (size_t i=0;i<after.areas.size();++i) {
        area+=after.areas[i].land_m2+after.areas[i].lake_m2;
        effective+=after.areas[i].effective_m2;
        captured+=after.captured_m2[i]; lost+=after.lost_m2[i];
    }
    std::printf("  river=%d station=%d x=%.0f z=%.0f length=%.3f area=%.3f/%.3f effective=%.4f/%.4f captured=%.3f hole_eff=%.4f lost=%.3f missing=%.3f area_err=%.12g effective_err=%.12g\n",
        reach,station,x,z,r.length_m,a.land_m2,c.land_m2,a.effective_m2,c.effective_m2,after.captured_m2[hole],
        v.effective_m2,after.lost_m2[reach],after.removed_m2,area-h.area().land_m2-h.area().lake_m2,
        effective-h.area().effective_m2-overlay->effective_delta_m2);
    check(c.effective_m2<a.effective_m2 && after.lost_m2[reach]>0 && v.effective_m2>0 &&
          area==h.area().land_m2+h.area().lake_m2 && captured==lost &&
          std::abs(effective-h.area().effective_m2-overlay->effective_delta_m2)<1.e-5,
          "上游 16 米开孔改变受水端，全岛有效面积只因实际面积与产流率变化");
    const auto &s=r.stations.at(r.stations.size()*9/10);
    const auto sf=b.sample_surface(s.x,s.z);
    const auto reading=island_body_water_at(*f.opening,s.x,s.z,sf,sf.ground_y);
    Grid gauge{3,3,32.,s.x-48,s.z-48};
    if (std::abs(s.tx)>std::abs(s.tz)) (s.tx>0?gauge.east:gauge.west)=Boundary::open;
    else (s.tz>0?gauge.south:gauge.north)=Boundary::open;
    IslandBedSampler orig(f.body,f.version),cut(f.body,f.version,edit);
    const double stage=sf.ground_y+reading.depth;
    SectionRun control(orig,gauge,s.x,s.z,stage),changed(cut,gauge,s.x,s.z,stage);
    // 来水在测点上游的真实泓线上进入子域，读数取下一宏格的河站，出流积分取下游开放断面。
    const ib::RiverStation *inlet=nullptr;
    for (const auto &p:r.stations) {
        const double distance=std::max(std::abs(p.x-s.x),std::abs(p.z-s.z));
        if (p.s_m<s.s_m && distance>16 && distance<48) { inlet=&p; break; }
    }
    if (!inlet) throw std::runtime_error("missing upstream station inside gauge domain");
    control.boundary.front()=changed.boundary.front()={inlet->x,inlet->z,0.};
    std::printf("  section_upstream x=%.6f z=%.6f distance=%.6f\n",inlet->x,inlet->z,s.s_m-inlet->s_m);
    // 截夺区落在真实洞唇最低有效格，32 m 子域只有中央 16 m 天窗开放。
    double low=INFINITY,px=0,pz=0;
    for (int i=-9;i<=9;i+=2) for (int j=-9;j<=9;j+=2) {
        if ((std::abs(i)==9)==(std::abs(j)==9)) continue;
        const auto lip=cut.sample(x+i,z+j);
        if (lip.holds_water() && lip.bed_y<low) {low=lip.bed_y;px=x+i;pz=z+j;}
    }
    SectionRun drain(cut,Grid{1,1,32.,x-16,z-16},px,pz,low);
    ReceiverSupply old_route(h,before,nullptr),new_route(h,after,overlay.get());
    ColumnState state;
    state.replace(h,f.start,nullptr,overlay.get());
    std::map<uint32_t,ColumnFlux> flux;
    std::printf("  gauge x=%.6f z=%.6f stage=%.7f h0=%.6f inlet=%.0f,%.0f\n",s.x,s.z,stage,control.depth(),px,pz);
    double routed=0,all_error=0;
    int smaller=0;
    for (int d=0;d<5;++d) {
        double sent0=0,sent1=0,into=0;
        const auto a0=control.water.audit(),a1=changed.water.audit(),a2=drain.water.audit();
        for (int hour=0;hour<24;++hour) {
            const double t=f.start+(d*24+hour)*3600.;
            state.advance(h,*overlay,t,t+3600.,flux);
            const auto q0=old_route.volumes(h,t,t+3600.,{},nullptr);
            const auto q1=new_route.volumes(h,t,t+3600.,flux,overlay.get());
            control.hour(q0[reach]); changed.hour(q1[reach]); drain.hour(q1[hole]);
            sent0+=q0[reach]; sent1+=q1[reach]; into+=q1[hole]; routed+=q1[hole];
            double expect=h.integrate(t,t+3600.).supply_m3();
            for (const auto &[k,col]:overlay->cells)
                expect+=flux[k].volume(col.land_m2,false)+flux[k].volume(col.lake_m2,true)-
                        h.integrate_cell(k,t,t+3600.).supply_m3();
            all_error=std::max(all_error,std::abs(expect-std::accumulate(q1.begin(),q1.end(),0.))/std::max(1.,expect));
        }
        const double q0=(control.water.audit().boundary_out_m3-a0.boundary_out_m3)/day;
        const double q1=(changed.water.audit().boundary_out_m3-a1.boundary_out_m3)/day;
        const double rim=drain.water.audit().boundary_out_m3-a2.boundary_out_m3;
        if (q1<q0 && sent1<sent0 && changed.depth()<control.depth()) ++smaller;
        std::printf("  day=%d incoming=%.8f/%.8f depth=%.9f/%.9f Q=%.9f/%.9f captured=%.8f rim=%.8f\n",
            d+1,sent0,sent1,control.depth(),changed.depth(),q0,q1,into,rim);
    }
    const auto &exit=drain.water.audit();
    const double closure=std::abs(routed+exit.initial_m3-exit.current_m3-exit.boundary_out_m3)/routed;
    std::printf("  river days=5 steps=%llu/%llu/%llu shrink_days=%d incoming_hole=%.9f out=%.9f retained=%.8f rel=%.12g/%.12g/%.12g column_rel=%.12g island_rel=%.12g hole_rel=%.12g\n",
        control.water.audit().steps,changed.water.audit().steps,exit.steps,smaller,routed,exit.boundary_out_m3,
        exit.current_m3-exit.initial_m3,control.worst,changed.worst,drain.worst,state.audit.relative(),all_error,closure);
    check(smaller==5 && exit.boundary_out_m3>0 && control.clean() && changed.clean() && drain.clean() &&
          closure<1.e-8 && all_error<1.e-8 && state.audit.relative()<1.e-8,"五日支流持续萎缩，截夺口与二维水账闭合");
    resumable(f,edit,x,z);
}
} // namespace hydro_recalc_checks

void test_hydro_recalc_2b1() try {
    using namespace hydro_recalc_checks;
    std::puts("hydro_recalc_2b1");
    Field f;
    baseline(f);
    pulse(f);
    peak(f);
    lake_edge(f);
    tributary(f);
} catch (const std::exception &e) {
    check(false,std::string("hydro_recalc_2b1 ")+e.what());
}
