namespace swe_d2_checks {
using namespace swe;
using Key=swe::TileKey;
constexpr size_t budget=384ull<<20;
constexpr double half_pi=1.5707963267948966;

struct Bed : DynamicBedSampler {
    uint64_t terrain_version() const override {return 27;}
    DynamicBedSample sample(double x,double z) const override {
        auto b=swe_a3_checks::Terrain::land(z>=480 && z<512 ? 0.0 : 12.0);
        b.blocked={x<=1,x>=1535,z<=1,z>=1023};
        return b;
    }
};

struct Audit {
    double worst=0;
    void accept(const TiledMacroWater &m) {
        const auto &q=m.audit();
        const double rel=q.residual_m3()/std::max(1.0,q.initial_m3+q.artificial_in_m3+q.hydro_supply_m3+q.pumped_m3+q.rim_outflow_m3);
        if (!(rel<=1.e-8) || q.nan_inf_events || q.negative_volume_events || q.clamped_volume_m3 ||
            !(q.fine_current_m3>=0 && q.macro_current_m3>=0)) throw std::runtime_error("D2 global budget");
        worst=std::max(worst,rel);
    }
    void run(TiledMacroWater &m,double seconds) {
        const double end=m.audit().elapsed_s+seconds;
        while (m.audit().elapsed_s<end) {
            auto step=m.step(std::min(0.125,end-m.audit().elapsed_s));
            accept(m);
            if (step.waiting_for_tiles) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
};

void split() {
    JobPool pool;
    pool.start(4);
    auto bed=std::make_shared<Bed>();
    TiledMacroWater m({bed},pool,budget);
    m.activate(256,256);
    WaterWorks w;
    w.sources.emplace(1,WaterWorkSource{768,496,0.3,16,12,40,1,0.5});
    w.next_id=2;
    w.revision=1;
    m.install(w);
    Audit a;
    a.run(m,1.25);
    const auto first=m.audit();
    const double fine=m.fine_artificial_in();
    check(std::abs(first.artificial_in_m3-40)<1.e-10 && std::abs(fine-20)<1.e-10,
          "旋转矩形跨窗一半，斜坡只结算一次");
    m.activate(128,256);
    a.run(m,1);
    check(m.fine_artificial_in()==0 && std::abs(m.audit().artificial_in_m3-80)<1.e-9,"移窗后窗外源继续供水");
    m.sleep();
    m.catchup_macro(1.5);
    a.accept(m);
    check(!m.fine() && std::abs(m.audit().artificial_in_m3-140)<1.e-9,"纯宏观阶段源持续工作");
    w.sources.clear();
    w.sources.emplace(2,WaterWorkSource{768,496,0,128,32,-5000});
    w.next_id=3;
    ++w.revision;
    m.install(w);
    m.catchup_macro(1);
    a.accept(m);
    check(m.audit().pumped_m3>0 && m.audit().pumped_m3<=140.000000001 && m.audit().current_m3>=0,
          "纯宏观抽排按实际分区库存封顶");
    std::printf("split fine=%.12g total=%.12g offscreen=%.12g pumped=%.12g retained=%.12g rel=%.12g\n",
                fine,first.artificial_in_m3,m.audit().artificial_in_m3,m.audit().pumped_m3,m.audit().current_m3,a.worst);
}

void barrier() {
    JobPool pool;
    pool.start(4);
    auto bed=std::make_shared<Bed>();
    TiledMacroWater m({bed,{},[](double x,double,const DynamicBedSample &b){
        return x<480 && b.bed_y==0 ? 0.5 : 0.0;
    }},pool,budget);
    m.activate(256,256);
    WaterWorks w;
    w.sources.emplace(1,WaterWorkSource{416,496,0,16,16,240,2});
    w.dams.emplace(2,TemporaryDam{512,480,half_pi,64,4,2.0,0,16,{}});
    w.revision=1; w.next_id=3; w.bed_version=2;
    const auto before=m.audit().current_m3;
    auto clean=m.tile({0,1});
    m.install(w);
    check(m.rebuilt_tiles()==2 && m.tile({0,1})==clean && m.audit().current_m3==before &&
            m.fine()->bed()[120*256+127].bed_y==2.0,"跨块筑坝只替换两个块，精细水柱不丢");
    m.activate(896,256);
    Audit audit;
    audit.run(m,20);
    const double away=m.read(463,497)->depth_m;
    check(m.read(511,497)->bed_m==2 && m.read(529,497)->depth_m==0 && away>0,
          "移窗走远后宏观坝体持续隔水");
    m.sleep();
    const auto volume=m.audit().current_m3;
    const auto sum=[&]() {
        double total=0.0,correction=0.0;
        for (auto k:m.loaded()) for (int i=0;i<int(m.tile(k)->zones().size());++i)
            accumulate_volume(total,correction,m.volume(k,i));
        return total;
    };
    const auto scanned=sum();
    const auto rebuilt=m.rebuilt_tiles();
    w.dams.at(2).crest_y_m=2.25;
    ++w.bed_version; ++w.revision;
    m.install(w);
    const double error=std::max({m.migration_error(),std::abs(volume-m.audit().current_m3),std::abs(scanned-sum())});
    check(error<=1.e-12 && m.rebuilt_tiles()==rebuilt+2,"宏观带水重采样守恒且刷新范围局限");
    double leak=0,over=0,head=0;
    while(m.audit().elapsed_s<210) {
        const double h=m.read(509,497)->stage_m;
        const auto step=m.step(0.25);
        if (step.waiting_for_tiles) throw std::runtime_error("unexpected boundary");
        audit.accept(m);
        if (!over && h<=2.25) leak=std::max(leak,m.read(529,497)->depth_m);
        if (!over && m.read(529,497)->depth_m>0) {over=m.audit().elapsed_s; head=h;}
    }
    check(leak==0 && over>20 && head>2.25 && m.read(529,497)->depth_m>0,"离岛后未越顶零泄漏，蓄满自然溢流");
    const double held=m.audit().current_m3;
    w.dams.at(2).gate_open=1;
    ++w.bed_version; ++w.revision;
    m.install(w);
    check(m.read(511,485)->bed_m==0 && m.read(511,497)->bed_m==2.25 && held==m.audit().current_m3,
          "开闸仅降低覆盖格且库存守恒");
    w.dams.clear();
    ++w.bed_version; ++w.revision;
    m.install(w);
    check(m.read(511,497)->bed_m==0 && held==m.audit().current_m3 && m.tile({0,1})==clean,"拆坝归还原床且未重建远块");
    std::printf("dam rebuilt=%zu per_change=2 away_h=%.9g error=%.12g leak=%.9g over=%.6f crest=2.25 head=%.9f rel=%.12g\n",
                m.rebuilt_tiles(),away,error,leak,over,head,audit.worst);
    std::fflush(stdout);
}

void rejection(const std::string &raw,const WaterIdentity &id,TiledMacroWater &live) {
    const auto before=live.snapshot();
    const double total=live.audit().current_m3;
    const auto state=before.export_state(id,true);
    int rejected=0;
    auto attempt=[&](const std::string &data,const char *label) {
        bool failed=false;
        try {
            auto decoded=decode_water_state(data,id);
            live.import_state(decoded,id,false);
        } catch (const std::exception &) {failed=true;}
        if (failed) ++rejected;
        DynamicWaterState result;
        result.calendar_day=-1;
        std::string reason;
        const bool parsed=try_read_water_state(data,id,result,reason);
        check((parsed || (!reason.empty() && result.calendar_day==-1)) && failed &&
               live.audit().current_m3==total && encode_water_state(live.snapshot().export_state(id,true))==
               encode_water_state(state),std::string("拒绝非法档且保留原域 ")+label);
    };
    auto seal=[](std::string &b) {
        const auto crc=water_crc32(std::string_view(b).substr(0,b.size()-4));
        for (int k=0;k<4;++k) b[b.size()-4+k]=char(crc>>(k*8));
    };
    auto flip=[&](size_t pos,const char *label) {
        auto data=raw;
        data.at(pos)^=1;
        seal(data);
        attempt(data,label);
    };
    flip(0,"magic"); flip(4,"version");
    auto bad=raw; bad.back()^=1; attempt(bad,"CRC");
    attempt(raw.substr(0,raw.size()-3),"truncated");
    bad=raw+"Z"; seal(bad); attempt(bad,"extra");
    flip(8,"seed"); flip(16,"node"); flip(24,"island"); flip(28,"terrain"); flip(36,"hydro");
    flip(52,"calendar");
    auto set_number=[&](size_t offset,double value,const char *why) {
        auto b=raw;
        std::memcpy(&b.at(offset),&value,8);
        seal(b); attempt(b,why);
    };
    set_number(79,-1.,"negative clock");
    // ZHWS v1 固定头至 next_id/bed_version，再依次越过本用例的两个源和一座无闸底覆盖的坝。
    const size_t source=303+4, dam=source+2*97+4, first=dam+73+4;
    set_number(source+8+5*8,6000,"source");
    set_number(dam+8+6*8,2,"gate");
    const auto verified=decode_water_state(raw,id);
    const auto &pages=verified.pages;
    size_t offset=first,section=0;
    for (auto &p:pages) {
        if (!p.changes.empty() && !section) section=offset+16;
        offset+=16+p.changes.size()*46;
    }
    const size_t second=first+16+pages.front().changes.size()*46;
    bad=raw; bad.replace(second,8,bad,first,8); seal(bad); attempt(bad,"duplicate tile");
    flip(first+8,"partition count");
    set_number(section+4,-1.0,"negative storage");
    set_number(section+4,std::numeric_limits<double>::quiet_NaN(),"NaN");
    set_number(section+12,std::numeric_limits<double>::infinity(),"infinity");
    bad=raw; bad.replace(section,4,4,char(255)); seal(bad); attempt(bad,"zone index");
    bad=raw; bad.replace(offset+8,4,4,char(255)); seal(bad); attempt(bad,"face index");
    check(!verified.flows.empty() && rejected>=20,"含合法 CRC 的拓扑、身份和数值篡改全部拒绝");
    std::printf("malformed rejected=%d unchanged=%.12f\n",rejected,live.audit().current_m3);
}

void real() {
    swe_c1_checks::Island a;
    auto [x,z]=swe_c2_checks::station(1);
    const auto terrain=MacroTerrain::island(a.opening,a.input,a.bed->terrain_version());
    const auto &input=a.input->identity();
    const auto bytes=a.input->encode();
    const WaterIdentity id{input.seed,input.node,input.island,a.bed->terrain_version(),
        IslandBedSampler::archive_version({reinterpret_cast<const char*>(bytes.data()),bytes.size()}),a.opening->calendar_day};
    JobPool pool;
    pool.start(8);
    TiledMacroWater m(terrain,pool,budget);
    m.activate(std::round(x/32)*32-256,std::round(z/32)*32-256);
    WaterWorks w;
    const auto q=m.read(x,z).value();
    const double yaw=std::atan2(q.vz_m_s,q.vx_m_s);
    w.sources.emplace(1,WaterWorkSource{x,z,yaw,40,24,2000,6,0.5});
    w.sources.emplace(2,WaterWorkSource{x,z,yaw,8,8,-12});
    const double px=x+std::cos(yaw)*28,pz=z+std::sin(yaw)*28;
    w.dams.emplace(3,TemporaryDam{px,pz,yaw+half_pi,120,4,q.stage_m+8,0,12,{}});
    w.revision=3; w.bed_version=2; w.next_id=4;
    m.install(w);
    Audit audit;
    audit.run(m,8);
    const auto image=m.snapshot().export_state(id,true);
    const auto encoded=encode_water_state(image);
    DynamicWaterState checked;
    std::string duplicate,reason;
    check(try_export_water_state(m.snapshot(),id,true,checked,&duplicate,reason) && duplicate==encoded &&
          try_read_water_state(duplicate,id,checked,reason) && checked.budget.current_m3==image.budget.current_m3,
          "宿主边界编解码成功后才交接完整结果");
    const auto saved=decode_water_state(encoded,id);
    TiledMacroWater copy(terrain,pool,budget);
    copy.import_state(saved,id,true);
    const auto h=m.read(x,z).value();
    check(std::abs(copy.read(x,z)->stage_m-h.stage_m)<1.e-9 && copy.audit().current_m3==m.audit().current_m3 &&
          copy.fine() && copy.snapshot().works()->dams.size()==1,"同刻重访细格水柱与原状态一致");
    m.sleep();
    copy.import_state(saved,id,false);
    double max_delta=0;
    for (auto k:m.loaded()) {
        const auto *tile=m.tile(k);
        for (int i=0;i<int(tile->zones().size());++i)
            max_delta=std::max(max_delta,std::abs(m.volume(k,i)-copy.volume(k,i)));
    }
    check(max_delta==0.0 && copy.audit().current_m3==m.audit().current_m3 && !copy.fine(),"离岛单一所有权逐分区完全一致");
    const auto roundtrip=copy.snapshot().export_state(id,true);
    bool flows=roundtrip.flows.size()==saved.flows.size();
    for (size_t i=0;flows && i<saved.flows.size();++i)
        flows=roundtrip.flows[i].index==saved.flows[i].index && roundtrip.flows[i].value==saved.flows[i].value;
    check(flows && !roundtrip.has_shape && roundtrip.shape.empty(),"休眠只持有宏观库存并精确恢复全部非零面流量");
    std::printf("real save bytes=%zu blocks=%zu zones_delta=%.12g shapes=%zu current=%.12f\n",
                encoded.size(),saved.pages.size(),max_delta,saved.shape.size(),copy.audit().current_m3);
    std::fflush(stdout);
    rejection(encoded,id,copy);
    const auto begin=copy.audit();
    const auto start=std::chrono::steady_clock::now();
    for (int i=0;i<120;++i) {
        copy.catchup_macro(1.);
        audit.accept(copy);
        if (i%20==19) {
            std::printf("catchup t=%.6f tiles=%zu elapsed=%.3fs current=%.8f rel=%.12g\n",copy.audit().elapsed_s,
                copy.loaded().size(),swe_c2_checks::elapsed(start),copy.audit().current_m3,audit.worst);
            std::fflush(stdout);
        }
    }
    const auto &end=copy.audit();
    check(end.elapsed_s==begin.elapsed_s+120 && end.hydro_supply_m3>begin.hydro_supply_m3 &&
          std::abs(end.artificial_in_m3-begin.artificial_in_m3-240000)<1.e-7 && end.pumped_m3>begin.pumped_m3 &&
          !end.negative_volume_events && !end.nan_inf_events && end.clamped_volume_m3==0,"实岛离岛 120 s 天然与水工都在续算");
    std::printf("D2 real elapsed=%.6f init=%.12g current=%.12g hydro=%.12g input=%.12g pump=%.12g rim=%.12g "
        "negative=%llu nonfinite=%llu clamp=%.12g rel=%.12g\n",end.elapsed_s,end.initial_m3,end.current_m3,end.hydro_supply_m3,
        end.artificial_in_m3,end.pumped_m3,end.rim_outflow_m3,end.negative_volume_events,end.nan_inf_events,end.clamped_volume_m3,audit.worst);
}
} // namespace swe_d2_checks

void test_swe_d2() {
    try {
        swe_d2_checks::split();
        swe_d2_checks::barrier();
        swe_d2_checks::real();
    } catch(const std::exception &e) { check(false,std::string("swe_d2: ")+e.what()); }
}
