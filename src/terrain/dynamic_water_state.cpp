#include "dynamic_water_state.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <type_traits>

namespace swe {
namespace {
constexpr uint32_t version=1;
constexpr uint32_t max_records=1u<<24;
void require(bool ok,const char *message) {
    if (!ok) throw std::invalid_argument(message);
}

struct Writer {
    static constexpr bool reading=false;
    std::string data;
    template<class T> void operator()(const T &v) {
        if constexpr (std::is_same_v<T,bool>) (*this)(uint8_t(v));
        else {
            uint64_t bits=0;
            if constexpr (std::is_same_v<T,double>) std::memcpy(&bits,&v,8);
            else bits=uint64_t(v);
            for (size_t i=0;i<sizeof(T);++i) data.push_back(char((bits>>(8*i))&255));
        }
    }
    uint32_t count(size_t n,size_t) { require(n<=max_records,"ZHWS record count"); (*this)(uint32_t(n)); return uint32_t(n); }
};

struct Reader {
    static constexpr bool reading=true;
    std::string_view data;
    template<class T> void operator()(T &v) {
        require(data.size()>=sizeof(T),"ZHWS truncated field");
        uint64_t bits=0;
        for (size_t i=0;i<sizeof(T);++i) bits|=uint64_t(uint8_t(data[i]))<<(i*8);
        data.remove_prefix(sizeof(T));
        if constexpr (std::is_same_v<T,double>) {
            std::memcpy(&v,&bits,8);
            require(std::isfinite(v),"ZHWS non-finite value");
        } else if constexpr (std::is_same_v<T,bool>) {
            require(bits<=1,"ZHWS invalid flag");
            v=bits!=0;
        } else v=T(bits);
    }
    uint32_t count(size_t,size_t minimum) {
        uint32_t n;
        (*this)(n);
        require(n<=max_records && n<=data.size()/minimum,"ZHWS invalid count");
        return n;
    }
};

template<class IO,class Vec,class Field>
void list(IO &io,Vec &items,size_t bytes,Field field) {
    const auto n=io.count(items.size(),bytes);
    if constexpr (IO::reading) items.resize(n);
    for (auto &item:items) field(item);
}

template<class IO,class Map,class Field>
void registry(IO &io,Map &items,size_t bytes,Field field) {
    const auto n=io.count(items.size(),bytes);
    if constexpr (IO::reading) {
        for (uint32_t i=0;i<n;++i) {
            uint64_t id;
            io(id);
            const auto r=items.try_emplace(id);
            require(r.second,"ZHWS duplicate work");
            field(r.first->second);
        }
    } else for (auto &[id,v]:items) { io(id); field(v); }
}

template<class IO,class State>
void fields(IO &io,State &s) {
    auto &id=s.id;
    io(id.seed); io(id.node); io(id.island); io(id.terrain_version); io(id.hydro_version); io(id.opening_day);
    io(s.calendar_day); io(s.center_x); io(s.center_z); io(s.follow); io(s.sparse); io(s.has_shape);
    auto &a=s.budget;
    io(a.elapsed_s); io(a.initial_m3); io(a.loaded_initial_m3); io(a.current_m3); io(a.hydro_supply_m3);
    io(a.artificial_in_m3); io(a.pumped_m3); io(a.rim_outflow_m3); io(a.clamped_volume_m3);
    io(a.steps); io(a.negative_volume_events); io(a.nan_inf_events); io(a.waiting_steps);
    io(a.macro_current_m3); io(a.fine_current_m3); io(a.reflux_net_m3); io(a.reflux_in_m3); io(a.reflux_out_m3);
    for (auto &c:s.corrections) io(c);
    auto &w=s.works;
    io(w.revision); io(w.next_id); io(w.bed_version);
    registry(io,w.sources,97,[&](auto &p) {
        io(p.x); io(p.z); io(p.yaw_rad); io(p.length_m); io(p.width_m); io(p.flow_m3s); io(p.speed_m_s);
        io(p.ramp_s); io(p.enabled); io(p.start_s); io(p.start_flow_m3s); io(p.area_m2);
    });
    registry(io,w.dams,73,[&](auto &p) {
        io(p.x); io(p.z); io(p.yaw_rad); io(p.length_m); io(p.thickness_m); io(p.crest_y_m);
        io(p.gate_open); io(p.gate_width_m);
        bool present=p.gate_sill_y_m.has_value();
        io(present);
        if (present) {
            if constexpr (IO::reading) p.gate_sill_y_m.emplace();
            io(*p.gate_sill_y_m);
        }
    });
    list(io,s.pages,16,[&](auto &page) {
        io(page.key.tx); io(page.key.tz); io(page.zone_count);
        list(io,page.changes,46,[&](auto &q) {
            io(q.index); io(q.volume); io(q.vx); io(q.vz); io(q.signal); io(q.distance); io(q.awake); io(q.opened);
        });
    });
    io(s.face_count);
    list(io,s.flows,12,[&](auto &v){io(v.index); io(v.value);});
    io(s.outlet_count);
    list(io,s.outlets,20,[&](auto &v){io(v.index); io(v.flow); io(v.volume);});
    list(io,s.shape,28,[&](auto &v){io(v.site); io(v.fraction); io(v.vx); io(v.vz);});
}

// v1 和 A2 v2 的前缀保持原样。只有存在局地库或历史移除/交还账时才追加陆面记录。
template<class IO,class Data>
void fold_fields(IO &io,Data &s) {
    uint32_t tag=0x31463257; // W2F1
    io(tag);
    require(tag==0x31463257,"ZHWS missing W2F1");
    list(io,s.protected_windows,16,[&](auto &p){io(p.first);io(p.second);});
    list(io,s.exact,24,[&](auto &q) {io(q.h);io(q.hu);io(q.hv);});
    list(io,s.detail,32,[&](auto &p) {
        io(p.page); io(p.site); io(p.water.h); io(p.water.hu); io(p.water.hv);
    });
}

template<class IO,class State>
void flight_fields(IO &io,State &s) {
    uint32_t tag=0x31463357; // W3F1
    io(tag);
    require(tag==0x31463357,"ZHWS flight marker");
    auto &a=s.budget;
    io(a.flight_m3);io(a.initial_flight_m3);io(a.dislodged_m3);io(a.landed_m3);
    auto &f=s.flight;
    const auto xyz=[&](auto &v){io(v.x);io(v.y);io(v.z);};
    const auto source=[&](auto &v) {
        io(v.id);xyz(v.point);xyz(v.velocity);io(v.width);io(v.turbulence);io(v.air);io(v.shaft);
    };
    const auto parcel=[&](auto &v) {
        io(v.volume_m3);io(v.enthalpy_m3_c);io(v.sediment_m3);io(v.solutes.raw);
    };
    list(io,f.packets,420,[&](auto &p){
        source(p.source);io(p.begin);io(p.end);io(p.rate);io(p.area);parcel(p.water);
        for (auto &q:p.groups) {
            io(q.volume);io(q.diameter);xyz(q.point);xyz(q.velocity);io(q.arrival);io(q.contact);xyz(q.normal);io(q.cell_i);io(q.cell_j);
        }
        io(p.k);io(p.alpha);
    });
    list(io,f.columns,133,[&](auto &c){
        source(c.source);parcel(c.water);io(c.area);io(c.down_speed);io(c.original);
    });
    const auto map=[&](auto &m,size_t size,auto value) {
        const auto n=io.count(m.size(),size);
        if constexpr (IO::reading) {
            for (uint32_t i=0;i<n;++i) {
                FlightCell cell;
                io(cell.first);io(cell.second);
                auto r=m.try_emplace(cell);
                require(r.second,"ZHWS duplicate aeration cell");
                value(r.first->second);
            }
        } else for (auto &[cell,v]:m) {io(cell.first);io(cell.second);value(v);}
    };
    map(f.foam,24,[&](auto &q){io(q.energy);io(q.air);});
    map(f.wet_wall,16,[&](auto &w){io(w);});
    list(io,s.drains,200,[&](auto &d) {
        io(d.id);io(d.x);io(d.z);io(d.bed_y);io(d.surface_y);io(d.mean_depth_m);io(d.area_m2);
        io(d.equiv_diameter_m);io(d.submergence_ratio);io(d.regime);
        io(d.flow_m3s);io(d.jet_speed_m_s);io(d.jet_radius_m);io(d.raw_flow_m3s);
        io(d.head_m);io(d.effective_area_m2);io(d.back_pressure_pa);io(d.circulation);io(d.core_radius);
        io(d.air_core);io(d.depression);io(d.stock_m3);io(d.vertical_momentum);io(d.vx);io(d.vz);io(d.ventilated);
        const auto rim=[&](auto &r) {
            io(r.x);io(r.z);io(r.bed_y);io(r.depth_m);io(r.nx);io(r.nz);io(r.flow);io(r.vx);io(r.vz);
        };
        list(io,d.wet_rim,64,rim);list(io,d.polygon,64,rim);
    });
}

// 可选 WG01。重建图只借用守恒态和几何，不能重复发射已在飞行的时段。
template<class IO,class Data>
void graph_fields(IO &io,Data &s) {
    uint32_t tag=0x31304757;
    io(tag);
    require(tag==0x31304757,"ZHWS graph marker");
    io(s.settled);
    io(s.budget.remote_through_m3);
    io(s.budget.catchup_jumps);
    for (size_t i=0;i<256;i+=8) {
        uint8_t bits=0;
        if constexpr (!IO::reading) for (int j=0;j<8;++j) if (s.disturbed[i+j]) bits|=uint8_t(1u<<j);
        io(bits);
        if constexpr (IO::reading) for (int j=0;j<8;++j) s.disturbed[i+j]=bool(bits&(1u<<j));
    }
    for (auto &p:s.flight.packets) {
        io(p.delay_segment);io(p.bed_revision);
        io(p.sampled_wind.x);io(p.sampled_wind.y);io(p.sampled_wind.z);
    }
}

template<class IO,class State>
void lake_fields(IO &io,State &s) {
    uint32_t tag=0x31564b4c; // LKV1
    io(tag);
    require(tag==0x31564b4c,"ZHWS lake inventory marker");
    registry(io,s.budget.lake_stock,48,[&](auto &l) {
        io(l.claimed);io(l.exchange);io(l.stage);io(l.vx);io(l.vz);
    });
}

template<class IO,class Columns>
void land_fields(IO &io,Columns &columns) {
    uint32_t tag=0x314c4f43; // COL1
    io(tag);
    require(tag==0x314c4f43,"ZHWS missing column marker");
    auto &a=columns.audit;
    io(a.initial_m3); io(a.rain_m3); io(a.loss_m3); io(a.supplied_m3); io(a.current_m3);
    io(a.terrain_removed_snow_m3); io(a.terrain_removed_subsurface_m3); io(a.returned_m3);
    list(io,columns.entries,28,[&](auto &e) {
        io(e.index); io(e.stores.snow_mm); io(e.stores.fast_mm); io(e.stores.slow_mm);
    });
}

// CND1 只写库存和连接口历史，弧长、断面、阻力由身份匹配的 ZIB1 重建。
template<class IO,class Network>
void conduit_fields(IO &io,Network &network) {
    uint32_t tag=0x31444e43;
    io(tag);
    require(tag==0x31444e43,"ZHWS missing CND1");
    const auto n=io.count(network.active.size(),53);
    require(n>0 && n<=65536,"CND1 invalid count");
    const auto record=[&](auto &c) {
        io(c.kind);
        io(c.initial_m3); io(c.in_m3); io(c.out_m3); io(c.removed_m3);
        list(io,c.volumes,8,[&](auto &v){io(v);});
        list(io,c.portals,78,[&](auto &p) {
            io(p.section);io(p.type);io(p.drain);
            io(p.x);io(p.z);io(p.bed);io(p.surface_head);io(p.pipe_head);io(p.flow_m3s);
            io(p.in_m3);io(p.out_m3);io(p.removed_m3);
        });
    };
    if constexpr (IO::reading) {
        int previous=-1;
        for (uint32_t i=0;i<n;++i) {
            int id;
            io(id);
            require(id>previous,"CND1 unordered id");
            auto &c=network.active[id];
            c.id=previous=id;
            record(c);
        }
    } else for (auto &[id,c]:network.active) {io(id);record(c);}
}

bool finite(std::initializer_list<double> values) {
    for (double v:values) if (!std::isfinite(v)) return false;
    return true;
}

void extent(double x,double z,double yaw,double length,double width) {
    require(finite({x,z,yaw,length,width}) && length>0 && length<=1024 && width>0 && width<=1024,
            "ZHWS invalid geometry");
    (void)TileKey::at(x,z);
}

void index(uint32_t id,uint32_t count,uint32_t &next) {
    require(id>=next && id<count,"ZHWS unordered, duplicate or out-of-bounds index");
    next=id+1;
}
} // namespace

uint32_t water_crc32(std::string_view data) {
    static const auto table=[] {
        std::array<uint32_t,256> values{};
        for (uint32_t i=0;i<256;++i) {
            uint32_t v=i;
            for (int j=0;j<8;++j) v=(v>>1)^((v&1)?0xedb88320u:0u);
            values[i]=v;
        }
        return values;
    }();
    uint32_t crc=0xffffffff;
    for (unsigned char c:data) crc=table[(crc^c)&255]^(crc>>8);
    return ~crc;
}

void validate_water_state(const DynamicWaterState &s,const WaterIdentity &expected) {
    s.conduits.validate();
    const auto summary=s.conduits.audit();
    const auto &account=s.budget.conduit;
    require(account.initial_m3==summary.initial_m3 && account.current_m3==summary.current_m3 &&
            account.in_m3==summary.in_m3 && account.out_m3==summary.out_m3 &&
            account.removed_m3==summary.removed_m3,"CND1 inconsistent ledger");
    const auto &land=s.columns.audit;
    for (double v:{land.initial_m3,land.rain_m3,land.loss_m3,land.supplied_m3,land.current_m3,
                   land.terrain_removed_snow_m3,land.terrain_removed_subsurface_m3,land.returned_m3})
        require(std::isfinite(v) && v>=0,"ZHWS invalid land ledger");
    require(land.relative()<=1.e-8 && (!s.columns.entries.empty() || land.current_m3==0),"ZHWS land budget mismatch");
    uint32_t column_index=0;
    for (const auto &e:s.columns.entries) {
        index(e.index,max_records,column_index);
        const auto &w=e.stores;
        require(finite({w.snow_mm,w.fast_mm,w.slow_mm}) && w.snow_mm>=0 && w.fast_mm>=0 && w.slow_mm>=0,
                "ZHWS invalid column stock");
    }
    const auto &id=s.id;
    require(id.seed==expected.seed && id.node==expected.node && id.island==expected.island &&
        id.terrain_version==expected.terrain_version && id.hydro_version==expected.hydro_version &&
        id.opening_day==expected.opening_day,"ZHWS island, terrain or hydro mismatch");
    const auto &a=s.budget;
    require(std::isfinite(s.calendar_day) && s.calendar_day==id.opening_day+a.elapsed_s/86400. &&
        std::fmod(s.center_x,32.)==0 && std::fmod(s.center_z,32.)==0,"ZHWS clock or center");
    for (double v:{a.elapsed_s,a.initial_m3,a.loaded_initial_m3,a.current_m3,a.hydro_supply_m3,a.artificial_in_m3,
                   a.pumped_m3,a.rim_outflow_m3,a.reflux_in_m3,a.reflux_out_m3,a.terrain_removed_m3,a.retired_rim_m3})
        require(std::isfinite(v) && v>=0,"ZHWS invalid budget field");
    for (const auto &[key,l]:a.lake_stock)
        require(key<=INT32_MAX && finite({l.claimed,l.exchange,l.stage,l.vx,l.vz}) && l.claimed>=0.,"ZHWS invalid lake account");
    require(a.loaded_initial_m3==a.initial_m3 && a.macro_current_m3==a.current_m3 && a.fine_current_m3==0 &&
        !a.negative_volume_events && !a.nan_inf_events && a.clamped_volume_m3==0 &&
        std::abs(a.reflux_in_m3-a.reflux_out_m3-a.reflux_net_m3)<=1.e-8*std::max(1.,a.reflux_in_m3+a.reflux_out_m3) &&
        a.residual_m3()<=1.e-8*std::max(1.,a.initial_m3+a.conduit.initial_m3+a.hydro_supply_m3+a.artificial_in_m3),
        "ZHWS inconsistent ledger");
    for (double c:s.corrections) require(std::isfinite(c) && std::abs(c)<=1.e-10*std::max(1.,a.current_m3+a.initial_m3+
        a.artificial_in_m3+a.hydro_supply_m3+a.reflux_in_m3+a.reflux_out_m3),"ZHWS invalid summation correction");
    const auto &w=s.works;
    require(w.next_id>0 && w.next_id<INT64_MAX && w.revision<INT64_MAX && w.bed_version>0 &&
            w.bed_version<INT64_MAX,"ZHWS invalid sequence");
    for (auto &[key,p]:w.sources) {
        extent(p.x,p.z,p.yaw_rad,p.length_m,p.width_m);
        require(key>0 && key<w.next_id && !w.dams.count(key) && finite({p.flow_m3s,p.start_s,p.start_flow_m3s,
                    p.speed_m_s,p.ramp_s,p.area_m2,p.speed_m_s*p.flow_m3s,p.start_s+p.ramp_s}) &&
                p.start_s>=0 && p.start_s<=a.elapsed_s && p.flow_m3s!=0 && p.flow_m3s<=5000 && p.start_flow_m3s<=5000 &&
                p.ramp_s>=0 && p.speed_m_s>=0 && p.area_m2>0 && p.area_m2<=p.length_m*p.width_m*(1.+1.e-9) &&
                std::max(p.flow_m3s,p.ramp_s>0 ? p.start_flow_m3s : 0.)*WaterWorkForcing::max_batch_s<=2*p.area_m2,
                "ZHWS invalid source");
    }
    for (auto &[key,p]:w.dams) {
        extent(p.x,p.z,p.yaw_rad,p.length_m,p.thickness_m);
        require(key>0 && key<w.next_id && finite({p.crest_y_m,p.gate_open,p.gate_width_m}) && p.thickness_m>=2 &&
            p.gate_open>=0 && p.gate_open<=1 && p.gate_width_m>=0 && p.gate_width_m<=p.length_m &&
            (!p.gate_sill_y_m || (std::isfinite(*p.gate_sill_y_m) && *p.gate_sill_y_m<=p.crest_y_m)),
            "ZHWS invalid dam");
    }
    std::set<TileKey> keys;
    for (auto &p:s.pages) {
        require(keys.insert(p.key).second && p.zone_count<=65536 && TileKey::at(p.key.west(),p.key.north())==p.key,
                "ZHWS invalid tile");
        uint32_t next=0;
        for (auto &q:p.changes) {
            index(q.index,p.zone_count,next);
            require(finite({q.volume,q.vx,q.vz,q.signal,q.distance}) && q.volume>=0 && q.signal>=0 && q.distance>=0 &&
                    (!q.opened || q.awake),"ZHWS invalid storage");
        }
    }
    require(!keys.empty() && (!s.has_shape || keys.count(TileKey::at(s.center_x,s.center_z))),"ZHWS missing domain");
    uint32_t next=0;
    for (const auto &f:s.flows) { index(f.index,s.face_count,next); require(std::isfinite(f.value),"ZHWS invalid face"); }
    double total=0,roundoff=0;
    next=0;
    for (const auto &o:s.outlets) {
        index(o.index,s.outlet_count,next);
        require(finite({o.flow,o.volume}) && o.flow>=0 && o.volume>=0,"ZHWS invalid rim");
        accumulate_volume(total,roundoff,o.volume);
    }
    require(std::isfinite(a.initial_bed_delta_m3) && std::abs(total+a.retired_rim_m3-a.emitted_m3())
            <=1.e-8*std::max(1.,total+a.retired_rim_m3),"ZHWS rim budget mismatch");
    const auto &flight=s.flight;
    for (double v:{a.flight_m3,a.initial_flight_m3,a.landed_m3,a.dislodged_m3})
        require(v>=0 && std::isfinite(v),"ZHWS flight ledger");
    require(std::isfinite(a.remote_through_m3) && a.remote_through_m3>=0. &&
            !(s.settled && s.disturbed.any()),"ZHWS invalid event clock");
    require(flight.volume()==a.flight_m3,"ZHWS flight inventory mismatch");
    const auto source=[](const FlightSource &v,const sim::WaterParcel &p) {
        require(finite({v.point.x,v.point.y,v.point.z,v.velocity.x,v.velocity.y,v.velocity.z,
                   v.turbulence,v.width,p.enthalpy_m3_c,p.volume_m3}) &&
                v.width>=0 && v.turbulence>=0 && v.air>=0 && v.air<=1 &&
                p.volume_m3>0 && p.sediment_m3>=0 && p.sediment_m3<=p.volume_m3,"ZHWS invalid jet");
    };
    for (const auto &p:flight.packets) {
        source(p.source,p.water);
        require(p.begin<p.end && p.end<=a.elapsed_s+1.e-8 && p.rate>0 && p.area>=0 &&
                p.alpha>=0 && p.alpha<=1 && p.k>=0,"ZHWS flight clock");
        double mass=0.;
        for (const auto &g:p.groups) {
            require(g.volume>=0 && g.diameter>=0 && g.contact<=ImpactKind::Cloud &&
                    finite({g.point.x,g.point.y,g.point.z,g.velocity.x,g.velocity.y,g.velocity.z}) &&
                    std::abs(g.point.x)<1.e9 && std::abs(g.point.z)<1.e9,"ZHWS invalid flight group");
            mass+=g.volume;
        }
        require(std::abs(mass-p.water.volume_m3)<=1.e-12*p.water.volume_m3,"ZHWS invalid group mass");
    }
    for (const auto &c:flight.columns) {
        source(c.source,c.water);
        require(c.area>0 && c.down_speed>=0 && c.original>=0 && c.original<=c.water.volume_m3,
                "ZHWS invalid vertical stock");
    }
    for (auto &[key,v]:flight.foam) require(v.energy>=0 && v.air>=0,"ZHWS invalid foam");
    for (auto &[key,w]:flight.wet_wall) require(w>=0 && w<=1,"ZHWS invalid wall wetness");
    std::set<uint64_t> drains;
    for (const auto &d:s.drains) {
        require(drains.insert(d.id).second && d.area_m2>0 && d.flow_m3s>=0 && d.stock_m3>=0 &&
            d.air_core>=0 && d.air_core<=1 && d.regime<=DrainRegime::SubmergedOrifice &&
            std::isfinite(d.circulation),"ZHWS invalid drain");
        double stock=0.;
        for (const auto &c:flight.columns) if (c.source.id==d.id) stock+=c.water.volume_m3;
        require(std::abs(d.stock_m3-stock)<1.e-12*std::max(1.,stock),"ZHWS duplicate or missing vertical owner");
        for (const auto &r:d.wet_rim)
            require(std::abs(double(r.nx))+std::abs(double(r.nz))==1 && r.depth_m>0,"ZHWS drain rim");
    }
    next=0;
    require(s.exact.empty() || s.exact.size()==s.shape.size(),"ZHWS invalid W2F1 shape");
    require(s.protected_windows.size()<=max_protected_windows,"ZHWS protected budget");
    std::vector<std::pair<double,double>> used{{s.center_x-256.,s.center_z-256.}};
    for (const auto &[x,z]:s.protected_windows) {
        require(s.has_shape && std::fmod(x,32.)==0. && std::fmod(z,32.)==0.,"ZHWS invalid protected extent");
        for (const auto &[i,j]:used)
            require(std::max(std::abs(i-x),std::abs(j-z))>=544.,"ZHWS overlapping windows");
        used.emplace_back(x,z);
        for (int j=0;j<16;++j) for (int i=0;i<16;++i)
            require(keys.count(TileKey::at(x+i*32.,z+j*32.))!=0,"ZHWS missing protected tile");
    }
    for (const auto &q:s.exact)
        require(q.h>0 && finite({q.h,q.hu,q.hv}),"ZHWS invalid exact column");
    uint64_t previous=0;
    for (const auto &p:s.detail) {
        const uint64_t code=uint64_t(p.page)*65536+p.site+1;
        require(p.page<s.pages.size() && p.site<65536 && code>previous && p.water.h>0 &&
                finite({p.water.h,p.water.hu,p.water.hv}),"ZHWS invalid detail column");
        previous=code;
    }
    for (const auto &h:s.shape) {
        index(h.site,65536,next);
        require(s.has_shape && finite({h.fraction,h.vx,h.vz}) && h.fraction>0 && h.fraction<=1.0,
                "ZHWS invalid fine shape");
    }
}

std::string encode_water_state(const DynamicWaterState &s) {
    validate_water_state(s,s.id);
    Writer out;
    out.data="ZHWS";
    const auto &a=s.budget;
    const bool land=!s.columns.entries.empty() || s.columns.audit.initial_m3>0 || s.columns.audit.rain_m3>0;
    const bool extended=land || !s.conduits.active.empty() || a.terrain_removed_m3!=0 || a.retired_rim_m3!=0 || a.initial_bed_delta_m3!=0;
    out(extended ? 2u : version);
    fields(out,s);
    if (extended) { out(a.terrain_removed_m3); out(a.retired_rim_m3); out(a.initial_bed_delta_m3); }
    if (!s.protected_windows.empty() || !s.exact.empty() || !s.detail.empty()) fold_fields(out,s);
    if (a.flight_m3 || a.initial_flight_m3 || a.landed_m3 || a.dislodged_m3 ||
            !s.drains.empty() || !s.flight.foam.empty() || !s.flight.wet_wall.empty()) flight_fields(out,s);
    if (s.event_clock) graph_fields(out,s);
    if (!a.lake_stock.empty()) lake_fields(out,s);
    if (land) land_fields(out,s.columns);
    if (!s.conduits.active.empty()) conduit_fields(out,s.conduits);
    out(water_crc32(out.data));
    require(out.data.size()<=water_file_limit,"ZHWS file too large");
    return std::move(out.data);
}

DynamicWaterState decode_water_state(std::string_view bytes,const WaterIdentity &expected) {
    require(bytes.size()>=12 && bytes.size()<=water_file_limit && bytes.substr(0,4)=="ZHWS","ZHWS magic or length");
    Reader in{bytes.substr(4,bytes.size()-8)},tail{bytes.substr(bytes.size()-4)};
    uint32_t v,crc;
    in(v);
    require(v==version || v==2,"ZHWS unsupported version");
    tail(crc);
    require(crc==water_crc32(bytes.substr(0,bytes.size()-4)),"ZHWS CRC mismatch");
    DynamicWaterState state;
    fields(in,state);
    if (v==2) {
        auto &a=state.budget;
        in(a.terrain_removed_m3); in(a.retired_rim_m3); in(a.initial_bed_delta_m3);
    }
    if (in.data.substr(0,4)=="W2F1") fold_fields(in,state);
    if (in.data.substr(0,4)=="W3F1") flight_fields(in,state);
    if (in.data.substr(0,4)=="WG01") {
        state.event_clock=true;
        graph_fields(in,state);
    }
    if (in.data.substr(0,4)=="LKV1") lake_fields(in,state);
    if (v==2) {
        if (in.data.substr(0,4)=="COL1") land_fields(in,state.columns);
        if (!in.data.empty()) {
            conduit_fields(in,state.conduits);
            state.budget.conduit=state.conduits.audit();
        }
    }
    require(in.data.empty(),"ZHWS trailing bytes");
    validate_water_state(state,expected);
    return state;
}

bool try_read_water_state(std::string_view bytes,const WaterIdentity &expected,
                          DynamicWaterState &out,std::string &error) try {
    auto parsed=decode_water_state(bytes,expected);
    out=std::move(parsed);
    error.clear();
    return true;
} catch (const std::exception &e) {
    error=e.what();
    return false;
}

bool try_export_water_state(const MacroFrame &frame,const WaterIdentity &id,bool follow,
                            DynamicWaterState &out,std::string *encoded,std::string &error) try {
    auto state=frame.export_state(id,follow);
    if (encoded) *encoded=encode_water_state(state);
    out=std::move(state);
    error.clear();
    return true;
} catch (const std::exception &e) {
    error=e.what();
    return false;
}

} // namespace swe
