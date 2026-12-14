// 独立制包后运行 zhouzhu_core_tests hydro_a0。所有文件访问只在测试夹具内。
void test_island_hydro() try {
    namespace ib=skyisle::island;
    const std::string root=std::string(ZHOUZHU_SOURCE_DIR)+"/build/island-body-6068-hydro1/";
    const auto base=root+"game/groups/6068/watershed/";
    const auto raw=read_bytes(base+"island-1.hydro");
    const auto zib=read_bytes(base+"island-1.zib");
    const auto weather=read_bytes(base+"weather.bin");
    GenConfig cfg;
    std::string error;
    if (raw.empty() || !parse_gen_config(read_bytes(base+"config.tsv"),cfg,error)) {
        check(false,"请先运行 prepare_hydro1.py。"+error);
        return;
    }
    const ib::HydroIdentity id{42,6068,1,cfg.island_sha1,85,27000.};
    const auto h=gen_export::read_island_hydro(id,zib,weather,raw);
    const auto src=gen_export::read_hydro_source(id,zib,weather);
    const auto& b=src.body;
    check(src.zib_sha256=="14b9798f531bd9078e286e3ecc59e6a9d88f398931e6bdb224f9d145967d159e" &&
          cfg.island_sha1=="3cdf401fa9fcd039cbd3ec23219017596e6ed310" &&
          src.weather_sha256=="1a26da48d0162612608a4f1ecf93a77865b86d6f7dc9a0713b2ec7b331311d4f",
          "实际地形、配置和天气指纹与封存源一致");
    const auto encoded=h.encode();
    check(encoded.size()==raw.size() && !std::memcmp(encoded.data(),raw.data(),raw.size()),"跨端逐字节往返");
    const auto w=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t*>(weather.data()),weather.size(),6068,cfg);
    const double D=h.day_seconds;
    check(h.version==1 && D==w.day_seconds && D==86400. && h.year_days==336 &&
          h.days().size()==2016 && w.rain_mm.size()==h.days().size(),"日历与包内天气一致");
    double worst=0.,rain=0.;
    int dry=0,melt=-1,storm=0;
    bool profiles=true;
    for (size_t i=0; i<w.rain_mm.size(); ++i) {
        const auto& d=h.days().at(i);
        const double p=w.rain_mm[i];
        const auto q=h.integrate(i*D,(i+1)*D);
        worst=std::max(worst,std::abs(p-q.rain_mm));
        rain+=p;
        if (!p) ++dry;
        if (q.melt_mm>0. && melt<0) melt=int(i);
        if (p>w.rain_mm[storm]) storm=int(i);
        for (double v:d.rate) profiles &= v>=0. && (p>0. || v==0.);
        profiles &= d.temp_c==w.temp_c[i] && std::abs(.25*(d.rate[0]+2*d.rate[1]+d.rate[2])-p)<1.e-10;
    }
    const double six=std::abs(h.integrate(0.,2016*D).rain_mm-rain);
    check(worst<=.001 && six<=.001 && dry>0 && melt>=0 && profiles,"全部日内积分与原始逐日天气一致");
    if (melt<0) return;
    double absolute=0.,relative=0.;
    for (int day:{72,85,melt,storm}) {
        const double start=day*D+151.375,end=(day+2)*D+7.875;
        const auto all=h.integrate(start,end);
        for (double step:{1.,37.,600.,3600.}) {
            double sum=0.,correction=0.;
            for (double t=start; t<end; t+=step) {
                const auto q=h.integrate(t,std::min(t+step,end));
                const double x=q.supply_m3()-correction, next=sum+x;
                correction=(next-sum)-x;
                sum=next;
            }
            const double diff=std::abs(all.supply_m3()-sum);
            absolute=std::max(absolute,diff);
            relative=std::max(relative,diff/all.supply_m3());
        }
    }
    check(relative<1e-10,"不等长跨日切片累计供水一致");
    check(h.integrate(0.,0.).supply_m3()==0. && h.integrate(2016*D,2016*D).supply_m3()==0.,"零时长不发水");
    std::printf("hydro_a0 bytes=%zu days=%zu dry=%d max_day=%.12g mm six_years=%.12g mm split=%.12g m3 rel=%.12g\n",
                raw.size(),h.days().size(),dry,worst,six,absolute,relative);

    const double t0=85*D+27000.,t1=85*D+35400.;
    double local=0.,catchment=0.;
    std::vector<int> hits(b.rows*b.cols);
    for (size_t i=0; i<h.cells().size(); ++i) {
        ++hits.at(h.cells()[i].grid);
        local+=h.integrate_cell(i,t0,t1).supply_m3();
    }
    for (size_t i=0; i<h.areas().size(); ++i) catchment+=h.integrate_catchment(i,t0,t1).supply_m3();
    int missing=0,extra=0;
    for (int k=0; k<b.rows*b.cols; ++k) {
        const auto sf=b.sample_collision_surface(b.x0_m+(k%b.cols)*b.spacing_m,b.z0_m+(k/b.cols)*b.spacing_m);
        missing+=sf.land && !hits[k];
        extra+=hits[k]>int(sf.land);
    }
    const double total=h.integrate(t0,t1).supply_m3();
    check(!missing && !extra && std::abs(local-total)<1e-9*total && std::abs(catchment-total)<1e-10*total,
          "陆地格心无漏算、重算或海面，单元与流域分别独立汇总");
    const auto& initial=h.initial();
    const auto opening=h.moment(85,27000.);
    check(initial.stores.snow_mm==opening.stores.snow_mm && initial.stores.fast_mm==opening.stores.fast_mm &&
          initial.stores.slow_mm==opening.stores.slow_mm && initial.lake_volume_m3==opening.lake_volume_m3 &&
          initial.lake_stage_m==opening.lake_stage_m && initial.transfer_m3s==opening.transfer_m3s,
          "开局库存与同一时间线一致");
    const int R=h.reaches();
    int rr=0,rl=0,lr=0;
    std::set<int> caves;
    double internal=0.;
    std::vector<double> balance(h.areas().size());
    for (size_t i=0; i<h.transfers().size(); ++i) {
        const auto& e=h.transfers()[i];
        const double v=initial.transfer_m3s.at(i);
        const double debit=-v,credit=v;
        balance.at(e.from)+=debit;
        balance.at(e.to)+=credit;
        internal+=debit+credit;
        check(std::isfinite(v) && v>=0. && e.fraction>0. && e.fraction<=1.,"转移记录有效");
        if (e.cavity>=0) {
            const auto& r=b.reaches.at(e.from);
            check(e.from==e.to && e.from_station==r.sink_station && e.to_station==r.spring_station &&
                  r.into_cavity==e.cavity && r.from_cavity==e.cavity && caves.insert(e.cavity).second,
                  "落水洞返泉口逐笔唯一对应");
        } else if (e.from>=R) {
            ++lr;
            check(b.lakes.at(e.from-R).out_reach==e.to && v==initial.lake_outflow_m3s.at(e.from-R),"湖水只移交流出量");
        } else if (e.to>=R) {
            ++rl;
            check(b.reaches.at(e.from).into_lake==e.to-R,"入湖关系匹配");
        } else {
            ++rr;
            check(b.reaches.at(e.from).down_reach==e.to && b.reaches[e.from].down_station==e.to_station,"汇流站对应");
        }
    }
    double outlets=0.;
    for (int i=0; i<R; ++i) {
        const auto& r=b.reaches[i];
        const double residual=balance[i]+initial.runoff_m3s*h.areas()[i].effective_m2/h.area().effective_m2;
        if (r.down_reach<0 && r.into_lake<0) outlets+=residual;
        else check(std::abs(residual)<1e-10,"非出口河段的内部进出与本地来水平衡");
    }
    check(rr==38 && rl==24 && lr==25 && caves.size()==36 && internal==0. &&
          std::abs(outlets-initial.river_out_m3s)<1e-10 && std::abs(std::accumulate(balance.begin(),balance.end(),0.))<1e-10,
          "河湖与地下连接数、出流水账及净转移");
    std::printf("cells=%zu missing=%d extra=%d cell_err=%.12g m3 catch_err=%.12g m3 links=%d/%d/%d/%zu net=%g m3/s\n",
        h.cells().size(),missing,extra,local-total,catchment-total,rr,rl,lr,caves.size(),internal);

    ib::IslandWaterCalendar calendar(b,w,0);
    double old_sum=0.,new_sum=0.,peak=-1.,max_error=0.;
    int peak_day=-1;
    auto sample=[&](int day,double seconds) {
        const auto x=h.moment(day,seconds);
        const auto y=calendar.solve(day,seconds);
        const double residual=x.runoff_m3s+x.lake_rain_m3s-x.lake_loss_m3s-x.lake_change_m3s-
            x.river_out_m3s-x.rim_out_m3s-x.unlinked_spill_m3s;
        max_error=std::max(max_error,std::abs(residual));
        check(std::isfinite(residual) && x.lake_volume_m3.size()==30 && x.lake_stage_m.size()==30 &&
              std::all_of(x.lake_volume_m3.begin(),x.lake_volume_m3.end(),[](double v){return v>=0. && std::isfinite(v);}),
              "湖库完整且无负库存");
        if (seconds==27000.) {
            old_sum+=y.total_outflow_m3s;
            new_sum+=x.river_out_m3s;
            if (y.total_outflow_m3s>peak) { peak=y.total_outflow_m3s; peak_day=day; }
        }
        if (day==72 || day==85 || day==178) {
            const auto direct=b.solve_water_moment(w,day,seconds);
            check(direct.lake_volume_m3==y.lake_volume_m3 && direct.cavity_flow_m3s==y.cavity_flow_m3s &&
                  direct.total_outflow_m3s==y.total_outflow_m3s,"基准历日缓存与直接回放一致");
            std::printf("day=%d s=%.0f phase6=%.9f hydro1=%.9f m3/s\n",day,seconds,y.total_outflow_m3s,x.river_out_m3s);
        }
    };
    for (int day=0; day<336; ++day) sample(day,27000.);
    sample(85,35400.);
    check(peak_day==178 && std::abs(old_sum/336.-12.837169506423212)<1e-9 && max_error<1e-9,"实岛峰日、基准出流及新账闭合");
    std::printf("mean_0730 phase6=%.10f hydro1=%.10f m3/s peak_day=%d closure=%.12g m3/s\n",
        old_sum/336.,new_sum/336.,peak_day,max_error);

    const auto yearly=h.year_budget(0);
    const auto input=h.integrate(0.,336.*D);
    const double exclusive=yearly.river_m3+yearly.rim_m3+yearly.unlinked_spill_m3+
                           yearly.lake_loss_m3+yearly.lake_storage_change_m3;
    const double balance_error=input.rain_m3-exclusive-yearly.snow_change_m3-yearly.groundwater_change_m3-yearly.land_loss_m3;
    check(std::abs(input.supply_m3()-exclusive)<1.e-10*input.supply_m3() &&
          std::abs(balance_error)<1.e-10*input.rain_m3,"逐秒供水、湖蓄变与整年降雨总账分别闭合");
    std::printf("integrated_river=%.10f m3/s annual_residual=%.12g m3\n",yearly.river_m3/(D*336),balance_error);

    int rejected=0;
    auto reject=[&](const std::string& bad,const char* why) {
        try { (void)ib::HydroInput::decode(bad,src); }
        catch (const std::invalid_argument& e) {
            if (*e.what()) { ++rejected; return; }
        }
        check(false,std::string("应拒绝 ")+why);
    };
    auto corrupt=[&](size_t offset,auto x,const char* why) {
        std::string bad=raw;
        std::memcpy(&bad.at(offset),&x,sizeof(x));
        const auto crc=gen_export::watershed_checksum(reinterpret_cast<const uint8_t*>(bad.data()+16),bad.size()-16);
        std::memcpy(&bad[12],&crc,4);
        reject(bad,why);
    };
    reject(raw.substr(0,raw.size()-1),"截断");
    reject(raw+"x","尾字节");
    auto broken=raw;
    broken.back()^=1;
    reject(broken,"CRC32");
    corrupt(0,'X',"魔数");
    corrupt(4,uint32_t(2),"版本");
    corrupt(16,uint64_t(1),"种子");
    corrupt(24,int64_t(0),"群号");
    corrupt(32,int32_t(0),"岛号");
    for (size_t k:{36,100,140}) corrupt(k,'f',"源指纹");
    corrupt(204,2400.,"游戏日长");
    corrupt(216,uint32_t(0),"总天数");
    const auto days=raw.find("DAYS"),grid=raw.find("GRID"),link=raw.find("LINK"),init=raw.find("INIT");
    corrupt(days,'?',"缺日期段");
    corrupt(days+8,-1.,"负雨");
    corrupt(days+16,std::numeric_limits<double>::quiet_NaN(),"非数");
    corrupt(days+24,std::numeric_limits<double>::infinity(),"无穷值");
    corrupt(grid+48+4,int32_t(1000000),"归属越界");
    corrupt(grid+48+12,-1.f,"负面积");
    corrupt(link+8+8,int32_t(-1),"断链");
    corrupt(init+4,-1.,"负积雪");
    corrupt(init+28,-1.,"负湖库存");
    std::printf("hydro_a0 explicitly rejected=%d\n",rejected);
} catch (const std::exception& e) {
    check(false,std::string("天然水文实岛测试异常 ")+e.what());
}
