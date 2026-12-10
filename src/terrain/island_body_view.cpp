#include "island_body_view.h"
#include "finite_grid_faces.h"
#include "planet/planet_frame.h"
#include "support/job_pool.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <limits>
#include <new>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace isl = skyisle::island;

namespace {
constexpr double STEP_M = 2.0;
constexpr double BANK_MARGIN_M = 6.0;
constexpr double CEILING_CELL_M=64.;

struct Box {
    double x0, z0, x1, z1;
};

// ZIB1 v1 stores controls and feature records in a single LZSS payload.
class ZibReader {
    const std::vector<uint8_t> &bytes;
    size_t pos=0;
public:
    explicit ZibReader(const std::vector<uint8_t> &p_bytes):bytes(p_bytes) {}
    size_t remaining() const {return bytes.size()-pos;}
    void skip(size_t n) {
        if (n>remaining()) throw std::invalid_argument("ZIB1 子记录截断");
        pos+=n;
    }
    template<class T> T read() {
        skip(sizeof(T));
        T out;
        std::memcpy(&out,bytes.data()+pos-sizeof(T),sizeof(T));
        return out;
    }
    template<class T> double number() {
        const double v=read<T>();
        if (!std::isfinite(v) || std::abs(v)>1e16) throw std::invalid_argument("ZIB1 子记录数值越界");
        return v;
    }
    uint64_t varint() {
        uint64_t v=0;
        for (unsigned shift=0;shift<64;shift+=7) {
            const auto b=read<uint8_t>();
            if (shift==63 && b>1) throw std::invalid_argument("ZIB1 变长整数越界");
            v|=uint64_t(b&127)<<shift;
            if (!(b&128)) return v;
        }
        throw std::invalid_argument("ZIB1 变长整数越界");
    }
    size_t count(size_t min_bytes,size_t max_count) {
        const auto n=varint();
        if (n>max_count || n>remaining()/min_bytes) throw std::invalid_argument("ZIB1 子记录计数越过剩余长度");
        return size_t(n);
    }
    int64_t delta() {
        const auto v=varint();
        const auto n=int64_t(v>>1);
        const auto d=(v&1) ? -n-1 : n;
        if (d< -1'000'000'000'000LL || d>1'000'000'000'000LL) throw std::invalid_argument("ZIB1 定点差分越界");
        return d;
    }
};

void preflight_zib1(const uint8_t *data,size_t size,int node,int island) {
    const auto u32=[](const uint8_t *p) {
        return uint32_t(p[0])|(uint32_t(p[1])<<8)|(uint32_t(p[2])<<16)|(uint32_t(p[3])<<24);
    };
    if (size<20 || std::memcmp(data,"ZIB1",4)!=0 || u32(data+4)!=1 || u32(data+8)!=size-16)
        throw std::invalid_argument("ZIB1 外层魔数、版本或长度无效");
    const size_t raw=u32(data+16);
    if (raw<52 || raw>256u*1024u*1024u || raw>(size-20)*9)
        throw std::invalid_argument("ZIB1 解压长度无效");
    std::vector<uint8_t> payload;
    payload.reserve(raw);
    size_t pos=20;
    while (payload.size()<raw) {
        if (pos>=size) throw std::invalid_argument("ZIB1 压缩流截断");
        const auto flags=data[pos++];
        for (unsigned bit=0;bit<8 && payload.size()<raw;++bit) {
            if (flags&(1u<<bit)) {
                if (size-pos<2) throw std::invalid_argument("ZIB1 回引用截断");
                const unsigned token=unsigned(data[pos])|(unsigned(data[pos+1])<<8);
                pos+=2;
                const size_t off=(token>>4)+1,len=(token&15)+3;
                if (off>payload.size() || len>raw-payload.size()) throw std::invalid_argument("ZIB1 回引用越界");
                for (size_t k=0;k<len;++k) payload.push_back(payload[payload.size()-off]);
            } else {
                if (pos>=size) throw std::invalid_argument("ZIB1 字面量截断");
                payload.push_back(data[pos++]);
            }
        }
    }
    if (pos!=size) throw std::invalid_argument("ZIB1 压缩流有多余字节");
    ZibReader r(payload);
    r.read<uint64_t>();
    if (r.read<int64_t>()!=node || r.read<int32_t>()!=island) throw std::invalid_argument("ZIB1 中的群号或岛号与清单不同");
    const size_t rows=r.read<uint32_t>(),cols=r.read<uint32_t>();
    if (rows<4 || cols<4 || rows>8192 || cols>8192 || rows*cols>r.remaining()/8)
        throw std::invalid_argument("ZIB1 控制网尺寸超出归档容量");
    const double x=r.read<double>(),z=r.read<double>(),spacing=r.read<double>(),w=spacing*cols,h=spacing*rows;
    const double bucket=isl::IslandBody3D::CHUNK_SIZE_M;
    if (!(spacing>0. && std::abs(x)+w<1e9 && std::abs(z)+h<1e9 &&
            (std::ceil(w/bucket)+2.)*(std::ceil(h/bucket)+2.)<=1'000'000))
        throw std::invalid_argument("ZIB1 控制网坐标、间距或分桶数量无效");
    for (int k=0;k<10;++k) r.number<double>();
    static_assert(sizeof(isl::StratRec)==72 && offsetof(isl::StratRec,t_cap)==8,"ZIB1 v1 岩层布局");
    if (r.read<uint8_t>()>1) throw std::invalid_argument("ZIB1 岩层开关无效");
    r.skip(7);
    for (int k=0;k<8;++k) r.number<double>();
    std::vector<int64_t> previous(cols),line(cols);
    for (int field=0;field<8;++field) {
        for (size_t i=0;i<rows;++i) {
            for (size_t j=0;j<cols;++j) {
                const int64_t above=i ? previous[j] : 0, left=j ? line[j-1] : 0;
                const int64_t corner=i && j ? previous[j-1] : 0;
                line[j]=above+left-corner+r.delta();
                if (std::abs(line[j])>1'000'000'000'000LL) throw std::invalid_argument("ZIB1 控制点越界");
            }
            previous.swap(line);
        }
    }
    struct ReachRef {int down,station,into_lake,from_lake;size_t count;};
    const auto nr=r.count(26,32768);
    std::vector<ReachRef> refs;
    refs.reserve(nr);
    const auto index=[](int id,size_t n){return id==-1 || (id>=0 && size_t(id)<n);};
    for (size_t i=0;i<nr;++i) {
        if (r.read<int32_t>()!=int(i)) throw std::invalid_argument("ZIB1 河段编号不连续");
        r.read<int32_t>(); r.read<uint8_t>();
        ReachRef ref{r.read<int32_t>(),r.read<int32_t>(),r.read<int32_t>(),r.read<int32_t>(),0};
        r.number<float>();
        ref.count=r.count(15,65536);
        refs.push_back(ref);
        std::array<int64_t,14> station{};
        for (size_t j=0;j<ref.count;++j) {
            for (auto &v:station) {
                v+=r.delta();
                if (std::abs(v)>100'000'000'000LL) throw std::invalid_argument("ZIB1 河段断面坐标或量值越界");
            }
            if (station[7]<0 || station[8]<0 || station[9]<0 || station[10]<0)
                throw std::invalid_argument("ZIB1 河段断面宽深为负");
            r.read<uint8_t>();
        }
    }
    const auto nl=r.count(4+16*8+4+27*8+1,65536);
    for (const auto &ref:refs) {
        if (!index(ref.down,nr) || !index(ref.into_lake,nl) || !index(ref.from_lake,nl) ||
                !index(ref.station,ref.down>=0 ? refs[size_t(ref.down)].count : 0))
            throw std::invalid_argument("ZIB1 河湖引用越界");
    }
    auto coord=[&](double v){
        if (std::abs(v)>=1e9) throw std::invalid_argument("ZIB1 要素坐标越界");
        return v;
    };
    for (size_t i=0;i<nl;++i) {
        if (r.read<int32_t>()!=int(i)) throw std::invalid_argument("ZIB1 湖盆编号不连续");
        for (int k=0;k<2;++k) coord(r.number<double>());
        const double west=coord(r.number<double>()),east=coord(r.number<double>());
        const double north=coord(r.number<double>()),south=coord(r.number<double>());
        if (west>east || north>south || east-west>1e7 || south-north>1e7 ||
                (std::ceil((east-west+64.)/28.)+2.)*(std::ceil((south-north+64.)/28.)+2.)>1'000'000)
            throw std::invalid_argument("ZIB1 湖盆边界越界");
        for (int k=0;k<10;++k) r.number<double>();
        if (!index(r.read<int32_t>(),nr)) throw std::invalid_argument("ZIB1 湖盆流出河段越界");
        for (int k=0;k<27;++k) r.number<double>();
        const auto points=r.count(2*sizeof(float),100'000);
        for (size_t j=0;j<points;++j) for (int k=0;k<2;++k) coord(r.number<float>());
        // shore_loops are derived from these core points by the v1 decoder and are not in the payload.
    }
    const auto nc=r.count(19,32768);
    for (size_t i=0;i<nc;++i) {
        if (r.read<int32_t>()!=int(i)) throw std::invalid_argument("ZIB1 洞腔编号不连续");
        r.read<uint8_t>();r.read<uint8_t>();
        for (int k=0;k<3;++k) r.number<float>();
        static_assert(sizeof(isl::SubsurfaceNode)==6*sizeof(double),"ZIB1 v1 洞腔布局");
        const auto nodes=r.count(sizeof(isl::SubsurfaceNode),100'000);
        for (size_t j=0;j<nodes;++j) for (int k=0;k<6;++k) coord(r.number<double>());
    }
    // into_cavity/from_cavity are not serialized in v1. Both start at -1.
    const auto nb=r.count(2,32768);
    for (size_t i=0;i<nb;++i) {
        r.read<uint8_t>();
        const auto points=r.count(3*sizeof(float),65536);
        for (size_t j=0;j<points;++j) for (int k=0;k<3;++k) coord(r.number<float>());
    }
    if (r.remaining()) throw std::invalid_argument("ZIB1 子记录流有多余字节");
}

bool active_station(const IslandBodySnapshot &s, size_t r, size_t i) {
    return s.water.reach_max_depth_m[r][i] >= ISLAND_BODY_WET_DEPTH_M && s.water.reach_wet_width_m[r][i] > 0.1;
}

bool reach_box(const IslandBodySnapshot &s, size_t r, size_t i, Box &out) {
    if (!active_station(s,r,i) && !active_station(s,r,i+1)) return false;
    const auto &a = s.body->reaches[r].stations[i], &b = s.body->reaches[r].stations[i+1];
    const double w = 0.5 * std::max(s.water.reach_wet_width_m[r][i], s.water.reach_wet_width_m[r][i+1]);
    const double skew = 0.28 * std::max(std::abs(a.asymmetry)*a.w_bf_m, std::abs(b.asymmetry)*b.w_bf_m);
    const double pad = w + skew + BANK_MARGIN_M;
    out = {std::min(a.x,b.x)-pad, std::min(a.z,b.z)-pad, std::max(a.x,b.x)+pad, std::max(a.z,b.z)+pad};
    return true;
}

bool active_lake(const IslandBodySnapshot &s, size_t i) {
    return s.water.lake_stage_m[i] - s.body->lakes[i].floor_m >= ISLAND_BODY_WET_DEPTH_M && s.water.lake_area_m2[i] > 1.0;
}

Box lake_box(const isl::ContinuousLake &l) {
    return {l.west-STEP_M,l.north-STEP_M,l.east+STEP_M,l.south+STEP_M};
}

struct WaterVertex {
    double x = 0, z = 0, bed = 0, depth = -25, stage = 0;
    bool valid = false, lake = false;
    IslandBodyCurrent current;
};

struct WaterSample {
    WaterVertex v;
    double coast=0.,ground=0.,reach_n=0.,reach_s=0.;
    int reach=-1,lake=-1;
    double connected_stage=0.;
    bool checked_connection=false;
};

void emit_water_triangle(const std::array<WaterVertex,3> &tri, double x0, double z0, RiverMesh &river, LakeMesh &lake) {
    const double dx = tri[1].x-tri[0].x, dz = tri[1].z-tri[0].z;
    const double ex = tri[2].x-tri[0].x, ez = tri[2].z-tri[0].z;
    const double det = dx*ez-dz*ex;
    if (det <= 1e-10) return;
    if (tri[0].lake) {
        const int base = int(lake.positions.size()/3);
        for (const auto &v : tri) {
            const double x = v.x-x0, z = v.z-z0;
            if (lake.positions.empty()) {
                lake.min_x=lake.max_x=x; lake.min_y=lake.max_y=v.stage; lake.min_z=lake.max_z=z;
            } else {
                lake.min_x=std::min(lake.min_x,x); lake.max_x=std::max(lake.max_x,x);
                lake.min_y=std::min(lake.min_y,v.stage); lake.max_y=std::max(lake.max_y,v.stage);
                lake.min_z=std::min(lake.min_z,z); lake.max_z=std::max(lake.max_z,z);
            }
            lake.positions.insert(lake.positions.end(), {float(x),float(v.stage),float(z)});
            lake.uvs.insert(lake.uvs.end(),{float(v.x),float(v.z)});
        }
        lake.indices.insert(lake.indices.end(),{base,base+1,base+2});
        return;
    }
    const double ds=tri[1].stage-tri[0].stage, es=tri[2].stage-tri[0].stage;
    const double gx=(ds*ez-es*dz)/det, gz=(dx*es-ex*ds)/det;
    const double normal=1/std::sqrt(1+gx*gx+gz*gz), tangent=1/std::hypot(1.,gx);
    // 只消除 float 水面与地面分开变换的舍入误差，不以 8 cm 再裁一次湿边。
    const float resolution=float(2*std::numeric_limits<float>::epsilon()*std::max(1.,std::abs(tri[0].stage)));
    const int base=int(river.positions.size()/3);
    for (const auto &v : tri) {
        if (river.positions.empty()) river.min_y=river.max_y=v.stage;
        else { river.min_y=std::min(river.min_y,v.stage); river.max_y=std::max(river.max_y,v.stage); }
        river.positions.insert(river.positions.end(),{float(v.x-x0),float(v.stage),float(v.z-z0)});
        river.normals.insert(river.normals.end(),{float(-gx*normal),float(normal),float(-gz*normal)});
        river.tangents.insert(river.tangents.end(),{float(tangent),float(gx*tangent),0,1});
        river.uvs.insert(river.uvs.end(),{float(v.x),float(v.z)});
        river.custom0.insert(river.custom0.end(),{float(v.bed),float(v.depth),0,1e12f});
        river.custom1.insert(river.custom1.end(),{0,0,0,1});
        river.custom2.insert(river.custom2.end(),{float(v.current.vx),float(v.current.vz),v.current.reach>=0 ? 1.f : 0.f,resolution});
    }
    river.indices.insert(river.indices.end(),{base,base+1,base+2});
}
}

bool parse_island_body_zib1(const uint8_t *p_data, size_t p_size, int p_expected_node, int p_expected_island,
        std::shared_ptr<const isl::IslandBody3D> &r_out, std::string &r_error) {
    if (!p_data || p_size == 0) { r_error="ZIB1 岛体数据为空"; return false; }
    try {
        preflight_zib1(p_data,p_size,p_expected_node,p_expected_island);
        auto body=isl::IslandBody3D::deserialize_zib1(p_data,p_size);
        if (body.node_id!=p_expected_node || body.island_id!=p_expected_island) {
            r_error="ZIB1 中的群号或岛号与清单不同";
            return false;
        }
        if (body.rows<=0 || body.cols<=0 || !(body.spacing_m>0) || !std::isfinite(body.spacing_m) ||
                !std::isfinite(body.x0_m) || !std::isfinite(body.z0_m)) {
            r_error="ZIB1 岛体控制网无效";
            return false;
        }
        r_out=std::make_shared<const isl::IslandBody3D>(std::move(body));
        r_error.clear();
        return true;
    } catch (const std::exception &e) {
        r_error=std::string("ZIB1 岛体解码失败：")+e.what();
        return false;
    }
}

std::shared_ptr<const IslandBodySnapshot> solve_island_body_snapshot(std::shared_ptr<const isl::IslandBody3D> p_body,
        const isl::LocalWaterForcing &p_weather, double p_calendar_day,
        std::shared_ptr<const std::vector<isl::HydraulicNodeOverride>> p_overrides, double p_chunk_m) {
    if (!p_body || !(p_calendar_day>=0 && p_calendar_day<std::numeric_limits<int>::max()) ||
            !(p_weather.day_seconds>0 && std::isfinite(p_weather.day_seconds)) ||
            !(p_chunk_m>=STEP_M && std::isfinite(p_chunk_m)))
        throw std::invalid_argument("岛体水情的岛体、历日或分块参数无效");
    auto s=std::make_shared<IslandBodySnapshot>();
    s->island=p_body->island_id;
    s->calendar_day=p_calendar_day;
    s->chunk_m=p_chunk_m;
    s->body=std::move(p_body);
    s->overrides=std::move(p_overrides);
    const int day=int(std::floor(p_calendar_day));
    s->water=s->body->solve_water_moment(p_weather,day,(p_calendar_day-day)*p_weather.day_seconds,s->overrides.get());
    if (!island_body_water_representable(s->water)) throw std::invalid_argument("岛体水位或流量不能用游戏浮点格式表示");
    const auto stage_key=[](double x){return int(std::floor(x/CEILING_CELL_M));};
    const auto &body=*s->body;
    s->stage_x=stage_key(body.x0_m)-4; s->stage_z=stage_key(body.z0_m)-4;
    s->stage_cols=stage_key(body.x0_m+body.cols*body.spacing_m)-s->stage_x+5;
    s->stage_rows=stage_key(body.z0_m+body.rows*body.spacing_m)-s->stage_z+5;
    if (s->stage_cols>0 && s->stage_rows>0 && size_t(s->stage_cols)*s->stage_rows<=2'000'000)
        s->stage_ceiling.assign(size_t(s->stage_cols)*s->stage_rows,-std::numeric_limits<float>::infinity());
    auto ceiling=[&](Box b,double y){
        if (s->stage_ceiling.empty()) return;
        const int x0=std::max(0,stage_key(b.x0)-s->stage_x),x1=std::min(s->stage_cols-1,stage_key(b.x1)-s->stage_x);
        const int z0=std::max(0,stage_key(b.z0)-s->stage_z),z1=std::min(s->stage_rows-1,stage_key(b.z1)-s->stage_z);
        const float up=std::nextafter(float(y),std::numeric_limits<float>::infinity());
        for (int z=z0;z<=z1;++z) {
            float *row=s->stage_ceiling.data()+size_t(z)*s->stage_cols;
            for (int x=x0;x<=x1;++x) row[x]=std::max(row[x],up);
        }
    };
    const auto chunk_coord=[&](double m){return int(std::floor(m/p_chunk_m));};
    const int x0=chunk_coord(s->body->x0_m), z0=chunk_coord(s->body->z0_m);
    const int nx=chunk_coord(s->body->x0_m+s->body->cols*s->body->spacing_m)-x0+1;
    const int nz=chunk_coord(s->body->z0_m+s->body->rows*s->body->spacing_m)-z0+1;
    std::vector<uint8_t> indexed;
    if (nx>0 && nz>0 && size_t(nx)*nz<=1'000'000) indexed.resize(size_t(nx)*nz);
    std::unordered_set<int64_t> outside;
    auto add=[&](const Box &b) {
        for (int iz=chunk_coord(b.z0), south=chunk_coord(b.z1); iz<=south; ++iz)
            for (int ix=chunk_coord(b.x0), east=chunk_coord(b.x1); ix<=east; ++ix) {
                const RiverChunkKey key{ix,iz};
                if (!indexed.empty() && ix>=x0 && ix-x0<nx && iz>=z0 && iz-z0<nz) {
                    auto &used=indexed[size_t(iz-z0)*nx+ix-x0];
                    if (used) continue;
                    used=1;
                } else if (!outside.insert(key.packed()).second) continue;
                s->water_chunks.push_back(key);
            }
    };
    for (size_t r=0;r<s->body->reaches.size();++r) {
        const auto &reach=s->body->reaches[r];
        for (size_t i=0;i+1<reach.stations.size();++i) {
            Box b;
            if (reach_box(*s,r,i,b)) add(b);
            if (std::max(s->water.reach_max_depth_m[r][i],s->water.reach_max_depth_m[r][i+1])>.001) {
                const auto &a=reach.stations[i],&d=reach.stations[i+1];
                const double radius=.5*std::max(a.w_fp_m,d.w_fp_m)+14.001;
                ceiling({std::min(a.x,d.x)-radius,std::min(a.z,d.z)-radius,std::max(a.x,d.x)+radius,std::max(a.z,d.z)+radius},
                    std::max(s->water.reach_stage_m[r][i],s->water.reach_stage_m[r][i+1]));
            }
        }
    }
    for (size_t i=0;i<s->body->lakes.size();++i) if (active_lake(*s,i)) {
        const auto &l=s->body->lakes[i];
        add(lake_box(l));
        s->retained_lakes.push_back({l.id,s->island,0,l.cx,l.cz,s->water.lake_stage_m[i],l.spill_m,l.floor_m,
            s->water.lake_area_m2[i],s->water.lake_volume_m3[i],l.west,l.east,l.north,l.south});
    }
    for (size_t i=0;i<body.lakes.size();++i) if (s->water.lake_volume_m3[i]>1.) {
        const auto &l=body.lakes[i];
        ceiling({l.west-180.001,l.north-180.001,l.east+180.001,l.south+180.001},s->water.lake_stage_m[i]);
    }
    std::sort(s->water_chunks.begin(),s->water_chunks.end(),[](const auto &a,const auto &b){return a.packed()<b.packed();});
    return s;
}

bool island_body_is_lake(const isl::ContinuousSurfaceSample &p_surf) {
    return p_surf.lake_id>=0 && p_surf.lake_basin_w>=p_surf.chan_valley_w;
}

IslandBodyWaterReading island_body_water_at(const IslandBodySnapshot &s,double x,double z,
        const isl::ContinuousSurfaceSample &sf,double bed) {
    if (!sf.land) return {};
    const auto source=s.body->evaluate_continuous_water(x,z,sf,s.water);
    // 无源时 -25 是协议哨兵，不是可被挖掘接触到的水位。
    if (source.second==-25. && source.first==sf.ground_y-25.) return {};
    const double depth=source.first-bed;
    return {source.first,std::max(0.,depth),depth,true};
}

bool island_body_may_be_wet(const IslandBodySnapshot &s,double x,double z,double bed) {
    if (s.stage_ceiling.empty()) return true;
    const int i=int(std::floor(x/CEILING_CELL_M))-s.stage_x,j=int(std::floor(z/CEILING_CELL_M))-s.stage_z;
    if (i<0 || j<0 || i>=s.stage_cols || j>=s.stage_rows) return true;
    return s.stage_ceiling[size_t(j)*s.stage_cols+i]>=bed+ISLAND_BODY_WET_DEPTH_M;
}

bool island_body_hydraulic_range(const isl::IslandBody3D &b,const isl::HydraulicNodeOverride &o) {
    return std::isfinite(o.crest_elev_m) && (o.crest_elev_m==-1e9 ||
        (o.crest_elev_m>=-500. && o.crest_elev_m<=b.peak_m+200.)) &&
        std::isfinite(o.gate_width_m) && o.gate_width_m<=0. &&
        std::isfinite(o.source_sink_m3s) && std::abs(o.source_sink_m3s)<=1e4;
}

bool island_body_water_representable(const isl::WaterMomentState &w) {
    const auto number=[](double v){return std::isfinite(v) && std::abs(v)<=std::numeric_limits<float>::max();};
    const auto list=[&](const auto &v){return std::all_of(v.begin(),v.end(),number);};
    const auto matrix=[&](const auto &v){return std::all_of(v.begin(),v.end(),list);};
    return number(w.total_outflow_m3s) && number(w.topsoil_saturation) && list(w.lake_stage_m) &&
        list(w.lake_outflow_m3s) && matrix(w.reach_stage_m) && matrix(w.reach_flow_m3s) &&
        matrix(w.reach_velocity_ms) && matrix(w.reach_max_depth_m) && matrix(w.reach_wet_width_m);
}

IslandBodyCurrent island_body_current(const IslandBodySnapshot &s, const isl::ContinuousSurfaceSample &sf) {
    const int r=sf.reach_id;
    if (r<0 || size_t(r)>=s.body->reaches.size() || island_body_is_lake(sf)) return {};
    const auto &st=s.body->reaches[r].stations;
    const auto at=std::lower_bound(st.begin(),st.end(),sf.reach_s_m,[](const auto &a,double arc){return a.s_m<arc;});
    if (st.empty()) return {};
    const size_t hi=at==st.end() ? st.size()-1 : size_t(at-st.begin());
    const size_t lo=hi>0 ? hi-1 : hi;
    const size_t first=std::abs(st[lo].s_m-sf.reach_s_m)<=std::abs(st[hi].s_m-sf.reach_s_m) ? lo : hi;
    const size_t second=first==lo ? hi : lo;
    const size_t i=active_station(s,r,first) ? first : second;
    if (!active_station(s,r,i)) return {};
    const double v=s.water.reach_velocity_ms[r][i];
    return {v*st[i].tx,v*st[i].tz,s.water.reach_wet_width_m[r][i],r};
}

float island_body_puddle_weight(const isl::ContinuousSurfaceSample &sf, double depth, double saturation) {
    if (!sf.land || depth>=ISLAND_BODY_WET_DEPTH_M || sf.slope_deg>=2.5 ||
            sf.soil_m<0.25 || sf.ridge_convex_m>0.03 || saturation<=0.42) return 0.f;
    const auto smooth=[](double t) { t=std::clamp(t,0.,1.); return t*t*(3.-2.*t); };
    const double ksat=isl::subsurface_mat_ksat_m_day(sf.surface_mat);
    if (sf.surface_mat==isl::SUB_AIR || ksat>=1.2) return 0.f;
    const double wet=std::pow(std::clamp((saturation-.42)/.39,0.,1.),1.65);
    return float(smooth((2.5-sf.slope_deg)/1.1) * smooth((.03-sf.ridge_convex_m)/.08) *
            (1.-smooth((ksat-.30)/.90))*wet);
}

void island_body_refresh_rain(const IslandBodySnapshot &s,const TerrainRainSite &site,double x,double z,
        float &wetness,float &puddle) {
    const double sat=std::clamp(s.water.topsoil_saturation,0.,1.);
    const double t=std::clamp((sat-.20)/.80,0.,1.);
    wetness=float(t*t*(3.-2.*t)*site.drain);
    puddle=0.f;
    if (site.puddle_capacity<=0.f || sat<=.42) return;
    puddle=site.puddle_capacity*float(std::pow(std::clamp((sat-.42)/.39,0.,1.),1.65));
    // 原生水位只使用地面高程、陆地和断面归属。换历日不再重新求地面样条。
    if (!island_body_may_be_wet(s,x,z,site.natural_top)) return;
    isl::ContinuousSurfaceSample sf;
    sf.land=true; sf.ground_y=site.natural_top; sf.reach_id=site.reach; sf.reach_n_m=site.reach_cross;
    if (island_body_water_at(s,x,z,sf,site.natural_top).depth>=ISLAND_BODY_WET_DEPTH_M) puddle=0.f;
}

double island_body_lower_bound(const isl::IslandBody3D &b) {
    // 源龙骨式的保守下界：满内岸距与负岩棱端点，云海不穿岛底。
    const double wall=std::max(b.cliff_m,28.);
    const double floor=VerticalDatum::ISLAND_BOTTOM_MIN_Y;
    const double natural_keel=25.*std::sqrt(std::max(250.,b.max_shore_m));
    const double keel=b.rim_m-wall-1.07*natural_keel<floor ? std::max(80.,(b.rim_m-wall-floor)/1.07) : natural_keel;
    return std::max(floor,b.rim_m-wall-1.045*keel);
}

namespace {
struct WaterPoly {
    std::array<WaterVertex,16> v{};
    int n=0;
};
WaterVertex lerp_water(const WaterVertex &a,const WaterVertex &b,double f) {
    auto mix=[&](double u,double v){return u+(v-u)*f;};
    WaterVertex q=a;
    q.x=mix(a.x,b.x); q.z=mix(a.z,b.z); q.bed=mix(a.bed,b.bed);
    q.stage=mix(a.stage,b.stage); q.depth=mix(a.depth,b.depth);
    return q;
}
template<class Distance>
WaterPoly cut_water(const WaterPoly &src,const Distance &distance) {
    WaterPoly dst;
    for (int i=0;i<src.n;++i) {
        const auto &a=src.v[i],&b=src.v[(i+1)%src.n];
        const double d=distance(a),e=distance(b);
        if (d>=0.) dst.v[dst.n++]=a;
        if ((d<0. && e>0.) || (d>0. && e<0.)) dst.v[dst.n++]=lerp_water(a,b,d/(d-e));
    }
    return dst;
}
WaterPoly cut_water_box(WaterPoly p,Box b) {
    bool inside=true;
    for (int i=0;i<p.n && inside;++i)
        inside=p.v[i].x>=b.x0 && p.v[i].x<=b.x1 && p.v[i].z>=b.z0 && p.v[i].z<=b.z1;
    if (inside) return p;
    p=cut_water(p,[&](const auto &v){return v.x-b.x0;});
    p=cut_water(p,[&](const auto &v){return b.x1-v.x;});
    p=cut_water(p,[&](const auto &v){return v.z-b.z0;});
    return cut_water(p,[&](const auto &v){return b.z1-v.z;});
}
Box water_bounds(const WaterPoly &p) {
    Box b{INFINITY,INFINITY,-INFINITY,-INFINITY};
    for (int i=0;i<p.n;++i) {
        const auto &v=p.v[i];
        b.x0=std::min(b.x0,v.x); b.x1=std::max(b.x1,v.x);
        b.z0=std::min(b.z0,v.z); b.z1=std::max(b.z1,v.z);
    }
    return b;
}
bool intersects(Box a,Box b) {return a.x0<b.x1 && a.x1>b.x0 && a.z0<b.z1 && a.z1>b.z0;}
class LakePathCeiling {
    const isl::IslandBody3D &body;
    struct Cell {bool smooth=false;double upper=0.;std::array<double,16> controls{};};
    std::unordered_map<size_t,Cell> cells;
    size_t last_key=std::numeric_limits<size_t>::max();
    const Cell *last_cell=nullptr;
    static std::array<double,4> weights(double t) {
        const double u=1.-t,tt=t*t,ttt=tt*t;
        return {u*u*u/6.,(3.*ttt-6.*tt+4.)/6.,(-3.*ttt+3.*tt+3.*t+1.)/6.,ttt/6.};
    }
public:
    explicit LakePathCeiling(const isl::IslandBody3D &p_body):body(p_body) {}
    bool below(double x,double z,double top) {
        const double u=std::clamp((x-body.x0_m)/body.spacing_m,1.,std::max(1.,double(body.cols-3)-1e-7));
        const double v=std::clamp((z-body.z0_m)/body.spacing_m,1.,std::max(1.,double(body.rows-3)-1e-7));
        const int i=int(v)-1,j=int(u)-1;
        const size_t key=size_t(i)*body.cols+j;
        if (key!=last_key) {
            const auto it=cells.try_emplace(key);
            last_key=key;last_cell=&it.first->second;
            if (it.second) {
                auto &cell=it.first->second;
                double dx=0.,dz=0.;
                cell.upper=-INFINITY;
                for (int r=0;r<4;++r) for (int c=0;c<4;++c) {
                    const size_t k=size_t(i+r)*body.cols+j+c;
                    const double h=body.ctrl_rock_m[k];
                    if (c) dx=std::max(dx,std::abs(h-body.ctrl_rock_m[k-1]));
                    if (r) dz=std::max(dz,std::abs(h-body.ctrl_rock_m[k-body.cols]));
                    cell.controls[r*4+c]=h+std::max(0.,double(body.ctrl_soil_m[k]));
                    cell.upper=std::max(cell.upper,cell.controls[r*4+c]);
                }
                // 样条导数是相邻控制点差值的凸组合。低于源裸岩扰动门槛时，
                // 断层谐波与岩层台阶严格为零，河槽和洞口只会降低此上界。
                const double limit=.21*body.spacing_m;
                cell.smooth=dx*dx+dz*dz<limit*limit;
            }
        }
        const auto &cell=*last_cell;
        if (!cell.smooth) return false;
        if (cell.upper<top-1e-6) return true;
        const auto wx=weights(u-(j+1)),wz=weights(v-(i+1));
        double y=0.;
        for (int r=0;r<4;++r) {
            const auto *h=cell.controls.data()+r*4;
            y+=wz[r]*(wx[0]*h[0]+wx[1]*h[1]+wx[2]*h[2]+wx[3]*h[3]);
        }
        // max(0, soil) 的凸性保证这一组合是床面上界，不用拟合或改动源地形。
        return y<top-1e-6;
    }
};
double connected_lake_stage(const isl::IslandBody3D &body,const isl::ContinuousLake &lake,double stage,
        double x,double z,double y,LakePathCeiling &ceiling) {
    // 与 ZIB1 源湖盆连通判别同一口径，两条最近的核点射线中取较低的阻水脊。
    // 已知绘制的是哪座湖，不需再投影九个桶的河段；第一条路通水即可停止。
    const double boundary=(x<lake.west || x>lake.east || z<lake.north || z>lake.south) ? stage+.5 : -1e9;
    size_t closest=0,next=0;
    double d0=INFINITY,d1=INFINITY;
    for (size_t i=0;i<lake.core_pts.size();++i) {
        const auto &p=lake.core_pts[i];
        const double dx=p[0]-x,dz=p[1]-z,d=dx*dx+dz*dz;
        if (d<d0) {d1=d0;next=closest;d0=d;closest=i;}
        else if (d<d1) {d1=d;next=i;}
    }
    double best=INFINITY;
    const double top=std::max(stage,y);
    for (const auto &seed:{std::make_pair(closest,d0),std::make_pair(next,d1)}) {
        if (!std::isfinite(seed.second)) continue;
        if (seed.second<=64.) {best=boundary;break;}
        const auto &p=lake.core_pts[seed.first];
        const int steps=std::clamp(int(std::ceil(std::sqrt(seed.second)/15.)),3,56);
        double ridge=-INFINITY;
        for (int j=1;j<steps && ridge<best;++j) {
            const double f=double(j)/steps;
            const double ax=p[0]+f*(x-p[0]),az=p[1]+f*(z-p[1]);
            if (!ceiling.below(ax,az,top)) ridge=std::max(ridge,body.sample_surface(ax,az).ground_y);
        }
        ridge=std::max(ridge,boundary);
        if (ridge<=top) return stage;
        best=std::min(best,ridge);
    }
    return std::isfinite(best) && best>top ? stage-2.*(best-y) : stage;
}

// Compile the source evaluator's nine-bucket query once per spatial bucket. Candidate
// ordering, projections and ridge thresholds are the ZIB1 evaluator's. The native
// evaluator remains the fallback where its six-reach replacement policy matters.
class NativeWaterWindow {
    const IslandBodySnapshot &snapshot;
    const isl::IslandBody3D &body;
    LakePathCeiling ceiling;
    struct ReachSegment {
        int reach,station;double x,z,dx,dz,length2,inverse_length,radius,radius2,max_stage;
    };
    struct WaterCell {
        std::vector<const ReachSegment *> segments;
        double reach_stage_ceiling=-1e9;
    };
    struct RawSources {std::vector<ReachSegment> segments;std::vector<int> lakes;};
public:
    struct SharedSources {
        std::mutex mutex;
        std::unordered_map<int,std::shared_ptr<const RawSources>> buckets;
    };
private:
    struct Neighborhood {
        std::shared_ptr<const RawSources> raw;
        std::unordered_map<int64_t,WaterCell> cells;
    };
    std::unordered_map<int,Neighborhood> neighborhoods;
    int last_bucket=-1;
    Neighborhood *last_neighborhood=nullptr;
    const Neighborhood *last_owner=nullptr;
    int64_t last_cell_key=0;
    const WaterCell *last_water_cell=nullptr;
    SharedSources *shared;
    std::shared_ptr<const RawSources> build_sources(int r,int c) const {
        auto out=std::make_shared<RawSources>();
        auto &n=*out;
        std::unordered_set<int> seen;
        for (int j=std::max(0,r-1);j<=std::min(body.bucket_rows-1,r+1);++j)
            for (int i=std::max(0,c-1);i<=std::min(body.bucket_cols-1,c+1);++i) {
                const auto &b=body.buckets[size_t(j)*body.bucket_cols+i];
                for (int id:b.lake_ids) if (n.lakes.size()<12 && std::find(n.lakes.begin(),n.lakes.end(),id)==n.lakes.end())
                    n.lakes.push_back(id);
                for (int code:b.reach_segs) if (seen.insert(code).second) {
                    const int rid=code>>16,station=code&65535;
                    const auto &a=body.reaches[rid].stations[station],&z=body.reaches[rid].stations[station+1];
                    const double dx=z.x-a.x,dz=z.z-a.z,l2=dx*dx+dz*dz,rad=.5*std::max(a.w_fp_m,z.w_fp_m)+14.;
                    const auto &stage=snapshot.water.reach_stage_m[rid];
                    n.segments.push_back({rid,station,a.x,a.z,dx,dz,l2,l2>1e-12 ? 1./std::sqrt(l2) : 0.,rad,rad*rad,
                        std::max(stage[station],stage[station+1])});
                }
            }
        return out;
    }
    Neighborhood &sources(double x,double z) {
        const double size=body.CHUNK_SIZE_M;
        const int c=std::clamp(int(std::floor((x-body.x0_m)/size)),0,body.bucket_cols-1);
        const int r=std::clamp(int(std::floor((z-body.z0_m)/size)),0,body.bucket_rows-1);
        const int key=r*body.bucket_cols+c;
        if (key==last_bucket) return *last_neighborhood;
        const auto p=neighborhoods.try_emplace(key);
        auto &n=p.first->second;
        last_bucket=key;last_neighborhood=&n;
        if (!p.second) return n;
        if (shared) {
            const std::lock_guard<std::mutex> guard(shared->mutex);
            auto &slot=shared->buckets[key];
            if (!slot) slot=build_sources(r,c);
            n.raw=slot;
        } else n.raw=build_sources(r,c);
        return n;
    }
    const WaterCell &local_cell(Neighborhood &n,double x,double z) {
        const RiverChunkKey key{int(std::floor(x/16.)),int(std::floor(z/16.))};
        const auto packed=key.packed();
        if (last_owner==&n && last_cell_key==packed) return *last_water_cell;
        const auto p=n.cells.try_emplace(packed);
        auto &cell=p.first->second;
        last_owner=&n;last_cell_key=packed;last_water_cell=&cell;
        if (!p.second) return cell;
        const double a=16.*key.ix,b=16.*key.iz;
        for (const auto &s:n.raw->segments) {
            finite_grid::Segment line{{s.x,s.z},{s.x+s.dx,s.z+s.dz}};
            if (finite_grid::clip(line,{a-s.radius-.001,b-s.radius-.001,a+16.+s.radius+.001,b+16.+s.radius+.001})) {
                cell.segments.push_back(&s);
                cell.reach_stage_ceiling=std::max(cell.reach_stage_ceiling,s.max_stage);
            }
        }
        return cell;
    }
public:
    explicit NativeWaterWindow(const IslandBodySnapshot &s,SharedSources *p_shared):
        snapshot(s),body(*s.body),ceiling(body),shared(p_shared){}
    double stage(double x,double z,const WaterSample &sf) {
        if (!sf.v.valid) return -1e9;
        struct Projected {const ReachSegment *seg;double f,n,d2;};
        std::array<Projected,6> by_reach{};
        int count=0;
        auto &n=sources(x,z);
        const auto &water=snapshot.water;
        double best=-1e9;
        for (int id:n.raw->lakes) {
            const auto &lk=body.lakes[id];
            const double stage=water.lake_stage_m[id];
            if (stage<=best || water.lake_volume_m3[id]<=1. ||
                    x<lk.west-180. || x>lk.east+180. || z<lk.north-180. || z>lk.south+180.) continue;
            best=std::max(best,connected_lake_stage(body,lk,stage,x,z,sf.ground,ceiling));
        }
        const auto &cell=local_cell(n,x,z);
        // A source saddle or ridge can only reduce a station's interpolated stage.
        // A known lake plane above the ceiling cannot be superseded by any reach.
        if (best>=cell.reach_stage_ceiling) return best< -1e8 ? -1e9 : best;
        for (const auto *candidate:cell.segments) {
            const auto &seg=*candidate;
            const double l2=seg.length2;
            const double f=l2>1e-12 ? std::clamp(((x-seg.x)*seg.dx+(z-seg.z)*seg.dz)/l2,0.,1.) : 0.;
            const double dx=x-(seg.x+f*seg.dx),dz=z-(seg.z+f*seg.dz),d2=dx*dx+dz*dz;
            if (d2>seg.radius2) continue;
            int i=0;
            while (i<count && by_reach[i].seg->reach!=seg.reach) ++i;
            if (i==count && count==int(by_reach.size())) {
                isl::ContinuousSurfaceSample surface;
                surface.land=true;surface.ground_y=sf.ground;surface.reach_id=sf.reach;surface.reach_n_m=sf.reach_n;
                const auto source=island_body_water_at(snapshot,x,z,surface,sf.ground);
                return source.has_source ? source.stage : -1e9;
            }
            if (i==count || d2<by_reach[i].d2) by_reach[i]={&seg,f,(-seg.dz*dx+seg.dx*dz)*seg.inverse_length,d2};
            if (i==count) ++count;
        }
        struct Candidate {int index;double upper;};
        std::array<Candidate,6> choices{};
        int choices_count=0;
        for (int i=0;i<count;++i) {
            const auto &p=by_reach[i];
            const int r=p.seg->reach,k=p.seg->station;
            if (sf.reach>=0 && sf.reach!=r &&
                    body.reaches[sf.reach].down_reach!=r && body.reaches[r].down_reach!=sf.reach &&
                    std::abs(sf.reach_n)<std::abs(p.n)*.82) continue;
            const auto &d=water.reach_max_depth_m[r];
            if ((1.-p.f)*d[k]+p.f*d[k+1]<=.001) continue;
            const auto &st=water.reach_stage_m[r];
            choices[choices_count++]={i,(1.-p.f)*st[k]+p.f*st[k+1]};
        }
        std::sort(choices.begin(),choices.begin()+choices_count,[](const auto &a,const auto &b){return a.upper>b.upper;});
        for (int i=0;i<choices_count && choices[i].upper>best;++i) {
            const auto &candidate=choices[i];
            double current=candidate.upper;
            {
                const auto &p=by_reach[candidate.index];
                const auto &a=body.reaches[p.seg->reach].stations[p.seg->station];
                const auto &b=body.reaches[p.seg->reach].stations[p.seg->station+1];
                const double cx=a.x+p.f*(b.x-a.x),cz=a.z+p.f*(b.z-a.z);
                const double hw=.5*(a.w_bf_m+p.f*(b.w_bf_m-a.w_bf_m));
                const double skew=(a.asymmetry+p.f*(b.asymmetry-a.asymmetry))*.56*hw;
                const double tx=a.tx+p.f*(b.tx-a.tx),tz=a.tz+p.f*(b.tz-a.tz),tl=std::max(1e-6,std::hypot(tx,tz));
                const double nx=-tz/tl,nz=tx/tl,ax=cx+nx*skew,az=cz+nz*skew,dist=std::hypot(x-ax,z-az);
                const double top=std::max(current,sf.ground);
                double ridge=-1e9;
                auto sample=[&](double px,double pz) {
                    if (!ceiling.below(px,pz,top)) ridge=std::max(ridge,body.sample_surface(px,pz).ground_y);
                };
                if (std::abs(p.n)>hw+.6) {
                    const double d=(p.n>=0. ? 1. : -1.)*(hw+.6);
                    sample(cx+nx*d,cz+nz*d);
                }
                if (dist>3.) {
                    const int steps=std::clamp(int(std::ceil(dist/5.5)),2,14);
                    for (int j=1;j<steps;++j) {
                        const double f=double(j)/steps;
                        sample(ax+f*(x-ax),az+f*(z-az));
                    }
                }
                if (ridge>top) current-=2.*(ridge-sf.ground);
            }
            best=std::max(best,current);
        }
        return best< -1e8 ? -1e9 : best;
    }
};
double side_of(const WaterVertex &a,const WaterVertex &b,const WaterVertex &p) {
    return (b.x-a.x)*(p.z-a.z)-(b.z-a.z)*(p.x-a.x);
}
template<class Emit>
void outside_water_box(const WaterPoly &p,Box b,const Emit &emit) {
    if (!intersects(water_bounds(p),b)) {emit(p);return;}
    emit(cut_water(p,[&](const auto &v){return b.x0-v.x;}));
    emit(cut_water(p,[&](const auto &v){return v.x-b.x1;}));
    const auto mid=cut_water(cut_water(p,[&](const auto &v){return v.x-b.x0;}),[&](const auto &v){return b.x1-v.x;});
    emit(cut_water(mid,[&](const auto &v){return b.z0-v.z;}));
    emit(cut_water(mid,[&](const auto &v){return v.z-b.z1;}));
}
}

static void append_water_window(const WorldTerrain &t,const IslandBodySnapshot &s,const RiverChunkKey &key,
        const RiverMeshRules &rules,RiverMesh &river,LakeMesh &lake,const IslandBodyWaterWindow *window,
        NativeWaterWindow::SharedSources *shared=nullptr) {
    constexpr double coarse=16.,fine=2.;
    const auto &body=*s.body;
    const double chunk=rules.chunk_m,x0=key.ix*chunk,z0=key.iz*chunk;
    Box bounds{x0,z0,x0+chunk,z0+chunk};
    if (window) bounds={std::max(x0,window->west),std::max(z0,window->north),
        std::min(x0+chunk,window->east),std::min(z0+chunk,window->south)};
    if (!(bounds.x0<bounds.x1 && bounds.z0<bounds.z1) || body.buckets.empty()) return;
    river.key=key; river.origin_x=x0; river.origin_z=z0;
    const auto &g=t.get_grid();
    const auto edits=t.get_edits();
    const Box halo{bounds.x0-coarse,bounds.z0-coarse,bounds.x1+coarse,bounds.z1+coarse};
    auto bucket=[&](double p,double origin,int n){
        return std::clamp(int(std::floor((p-origin)/body.CHUNK_SIZE_M)),0,n-1);
    };
    std::set<int> reaches,lakes;
    for (int r=bucket(halo.z0,body.z0_m,body.bucket_rows);r<=bucket(halo.z1,body.z0_m,body.bucket_rows);++r)
        for (int c=bucket(halo.x0,body.x0_m,body.bucket_cols);c<=bucket(halo.x1,body.x0_m,body.bucket_cols);++c) {
            const auto &b=body.buckets[size_t(r)*body.bucket_cols+c];
            reaches.insert(b.reach_segs.begin(),b.reach_segs.end()); lakes.insert(b.lake_ids.begin(),b.lake_ids.end());
        }
    struct Corridor {finite_grid::Segment line;Box box;double radius;};
    std::vector<Corridor> corridors;
    for (int code:reaches) {
        const int r=code>>16,i=code&0xffff;
        Box b;
        if (!reach_box(s,r,i,b) || !intersects(b,halo)) continue;
        const auto &st=body.reaches[r].stations;
        const auto thalweg=[](const auto &p) {
            const double e=.28*p.asymmetry*p.w_bf_m;
            return finite_grid::Point{p.x-p.tz*e,p.z+p.tx*e};
        };
        const auto a=thalweg(st[i]),c=thalweg(st[i+1]);
        const double radius=.5*std::max(s.water.reach_wet_width_m[r][i],s.water.reach_wet_width_m[r][i+1])+1.5;
        corridors.push_back({{a,c},b,radius});
    }
    std::vector<Box> basins;
    for (int id:lakes) if (active_lake(s,id)) {
        const auto b=lake_box(body.lakes[id]);
        if (intersects(b,halo)) basins.push_back(b);
    }
    if (corridors.empty() && basins.empty() && (!edits ||
            !edits->near_edits((bounds.x0+bounds.x1)*.5,(bounds.z0+bounds.z1)*.5,chunk)))
        return;
    auto corridor_hits=[](const Corridor &c,Box b) {
        if (!intersects(c.box,b)) return false;
        auto line=c.line;
        return finite_grid::clip(line,{b.x0-c.radius,b.z0-c.radius,b.x1+c.radius,b.z1+c.radius});
    };
    auto land=[&](double x,double z) {
        if (g.island[g.nearest_cell(x,z)]!=s.island) return false;
        for (const auto &yard:t.get_yards()) if (yard.contains(x,z,rules.yard_margin_m)) return false;
        return true;
    };
    struct PointHash {
        size_t operator()(const std::pair<double,double> &p) const {
            const size_t x=std::hash<double>{}(p.first),z=std::hash<double>{}(p.second);
            return x^(z+0x9e3779b9u+(x<<6)+(x>>2));
        }
    };
    std::unordered_map<std::pair<double,double>,WaterSample,PointHash> sampled;
    sampled.reserve(window && bounds.x1-bounds.x0<=16. && bounds.z1-bounds.z0<=16. ? 96 : 1024);
    NativeWaterWindow native(s,shared);
    auto get=[&](double x,double z)->WaterSample& {
        const auto p=sampled.try_emplace({x,z});
        auto &out=p.first->second;
        if (!p.second) return out;
        out.v.x=x; out.v.z=z;
        if (!land(x,z)) return out;
        const auto surface=body.sample_surface(x,z);
        out.v.valid=t.island_body_surface(x,z,surface,out.v.bed,false);
        out.v.lake=island_body_is_lake(surface);
        out.coast=surface.coast_dist_m;out.ground=surface.ground_y;
        out.reach=surface.reach_id;out.lake=surface.lake_id;out.reach_n=surface.reach_n_m;out.reach_s=surface.reach_s_m;
        return out;
    };
    auto value=[&](WaterSample &point,double edit) {
        auto out=point.v;
        out.bed+=edit;
        if (!out.valid) return out;
        if (!point.checked_connection) {
            point.connected_stage=native.stage(out.x,out.z,point);
            if (!out.lake && point.connected_stage> -1e9) {
                isl::ContinuousSurfaceSample surface;
                surface.reach_id=point.reach;surface.reach_s_m=point.reach_s;
                point.v.current=island_body_current(s,surface);
            }
            point.checked_connection=true;
        }
        if (point.connected_stage<=-1e9) return out;
        out.stage=point.connected_stage;
        out.depth=out.stage-out.bed;
        out.current=point.v.current;
        return out;
    };
    auto wet_face=[&](const WaterVertex &a,const WaterVertex &b,const WaterVertex &c) {
        const auto &core=a.depth>=b.depth && a.depth>=c.depth ? a : b.depth>=c.depth ? b : c;
        if (core.depth<ISLAND_BODY_WET_DEPTH_M) return;
        const auto current=core.current;
        auto within=[&](const WaterVertex &p){
            return p.x>=bounds.x0 && p.x<=bounds.x1 && p.z>=bounds.z0 && p.z<=bounds.z1;
        };
        if (a.depth>0. && b.depth>0. && c.depth>0. && within(a) && within(b) && within(c)) {
            std::array<WaterVertex,3> v{a,b,c};
            for (auto &p:v) {p.lake=core.lake;p.current=current;}
            emit_water_triangle(v,x0,z0,river,lake);
            return;
        }
        const WaterVertex v[]={a,b,c};
        WaterPoly poly;
        for (int i=0;i<3;++i) {
            auto u=v[i],w=v[(i+1)%3];
            if (u.depth>0.) {
                u.lake=core.lake;u.current=current;poly.v[poly.n++]=u;
            }
            if ((u.depth>0.)==(w.depth>0.)) continue;
            if (!u.valid || !w.valid) {
                auto inside=u.valid ? u : w,outside=u.valid ? w : u;
                for (int k=0;k<12;++k) {
                    const double x=.5*(inside.x+outside.x),z=.5*(inside.z+outside.z);
                    if (get(x,z).v.valid) {inside.x=x;inside.z=z;}
                    else {outside.x=x;outside.z=z;}
                }
                inside.bed=get(inside.x,inside.z).v.bed;
                inside.stage=inside.bed;inside.depth=0.;inside.lake=core.lake;inside.current=current;
                poly.v[poly.n++]=inside;
            } else {
                if (std::pair<double,double>{w.x,w.z}<std::pair<double,double>{u.x,u.z}) std::swap(u,w);
                auto p=lerp_water(u,w,u.depth/(u.depth-w.depth));
                p.stage=p.bed;p.depth=0.;p.lake=core.lake;p.current=current;
                poly.v[poly.n++]=p;
            }
        }
        poly=cut_water_box(poly,bounds);
        for (int k=1;k+1<poly.n;++k) emit_water_triangle({poly.v[0],poly.v[k],poly.v[k+1]},x0,z0,river,lake);
    };
    auto edited_quad=[&](double x,double z) {
        if (!edits || !edits->near_edits(x+1.,z+1.,2.)) return false;
        for (double j:{.5,1.5}) for (double i:{.5,1.5}) if (edits->delta_at(x+i,z+j)!=0.) return true;
        return false;
    };
    auto render_quad=[&](double x,double z,double size,const std::vector<finite_grid::Segment> &lines,
            const std::vector<finite_grid::Point> &edge,double edit) {
        if (lines.empty() && edge.empty()) {
            auto &a=get(x,z),&b=get(x+size,z),&c=get(x,z+size),&d=get(x+size,z+size);
            const auto possible=[&](const WaterSample &p){return p.v.valid && island_body_may_be_wet(s,p.v.x,p.v.z,p.v.bed+edit);};
            if (!possible(a) && !possible(b) && !possible(c) && !possible(d)) return;
            const auto u=value(a,edit),v=value(b,edit),w=value(c,edit),q=value(d,edit);
            wet_face(u,v,w);wet_face(v,q,w);
            return;
        }
        const auto mesh=finite_grid::triangulate({x,z,x+size,z+size},lines,edge);
        std::vector<WaterSample *> source;
        source.reserve(mesh.points.size());
        for (auto p:mesh.points) source.push_back(&get(p.x,p.z));
        if (std::none_of(source.begin(),source.end(),[&](const auto *p){
            return p->v.valid && island_body_may_be_wet(s,p->v.x,p->v.z,p->v.bed+edit);
        })) return;
        std::vector<WaterVertex> vertices;
        vertices.reserve(source.size());
        for (auto *p:source) vertices.push_back(value(*p,edit));
        for (const auto &face:mesh.triangles) wet_face(vertices[face[0]],vertices[face[1]],vertices[face[2]]);
    };
    struct CoarseCell {bool basin=false,deep=false,empty=false;WaterVertex plane;};
    std::map<std::tuple<double,double,double>,CoarseCell> cells;
    auto classify=[&](double x,double z,double span)->const CoarseCell& {
        const auto entry=cells.try_emplace({x,z,span});
        auto &cell=entry.first->second;
        if (!entry.second) return cell;
        const Box box{x,z,x+span,z+span};
        cell.basin=std::any_of(basins.begin(),basins.end(),[&](Box b){return intersects(box,b);});
        if (!cell.basin) return cell;
        const bool river_here=std::any_of(corridors.begin(),corridors.end(),[&](const auto &c){return corridor_hits(c,box);});
        if (river_here || (edits && edits->near_edits(x+span*.5,z+span*.5,span*.875))) return cell;
        for (const auto &yard:t.get_yards()) {
            const double half=.5*(yard.length+yard.width)+rules.yard_margin_m;
            if (intersects(box,{yard.x-half,yard.z-half,yard.x+half,yard.z+half})) return cell;
        }
        const finite_grid::Point points[]={{x,z},{x+span,z},{x,z+span},{x+span,z+span},{x+span*.5,z+span*.5}};
        bool deep=true,empty=true;
        int lake_id=-1;
        double stage=0.;
        for (int i=0;i<5;++i) {
            auto &p=get(points[i].x,points[i].z);
            const auto v=island_body_may_be_wet(s,p.v.x,p.v.z,p.v.bed-ISLAND_BODY_WET_DEPTH_M) ? value(p,0.) : p.v;
            if (i==0) {lake_id=p.lake;stage=v.stage;cell.plane=v;}
            deep&=lake_id>=0 && p.lake==lake_id && v.lake && v.depth>=.45 &&
                p.coast>=20. && std::abs(v.stage-stage)<1e-8;
            empty&=v.depth<=0.;
        }
        cell.deep=deep;cell.empty=empty;
        return cell;
    };
    auto render_fine=[&](double a,double b,bool basin) {
        const Box box{a,b,a+fine,b+fine};
        const bool edited=edited_quad(a,b);
        std::vector<finite_grid::Segment> lines;
        bool wet_corridor=false;
        for (const auto &r:corridors) {
            if (!corridor_hits(r,box)) continue;
            wet_corridor=true;
            auto line=r.line;
            if (finite_grid::clip(line,{box.x0,box.z0,box.x1,box.z1})) lines.push_back(r.line);
        }
        if (!basin && !wet_corridor && !edited) return;
        if (edited) {
            for (int fi=0;fi<2;++fi) for (int fj=0;fj<2;++fj)
                render_quad(a+fi,b+fj,1.,lines,{},edits->delta_at(a+fi+.5,b+fj+.5));
        } else {
            std::vector<finite_grid::Point> edge;
            if (edited_quad(a-2.,b)) edge.push_back({a,b+1.});
            if (edited_quad(a+2.,b)) edge.push_back({a+2.,b+1.});
            if (edited_quad(a,b-2.)) edge.push_back({a+1.,b});
            if (edited_quad(a,b+2.)) edge.push_back({a+1.,b+2.});
            render_quad(a,b,2.,lines,edge,0.);
        }
    };
    auto descend=[&](auto &&self,double x,double z,double span,bool basin)->void {
        const Box box{x,z,x+span,z+span};
        if (!intersects(box,bounds)) return;
        if (span==2.) {render_fine(x,z,basin);return;}
        const auto &c=classify(x,z,span);
        if (c.empty) return;
        if (c.deep) {
            // Coarse patches on the same lake plane get the same elevation, including
            // vertices that a bordering 2 m shoreline cell needs on the common edge.
            std::vector<finite_grid::Point> edge;
            for (const auto &d:std::array<std::array<int,2>,4>{{{-1,0},{1,0},{0,-1},{0,1}}}) {
                if (span==coarse && classify(x+d[0]*span,z+d[1]*span,span).deep) continue;
                for (double k=2.;k<span;k+=2.)
                    edge.push_back(d[0] ? finite_grid::Point{x+(d[0]>0 ? span : 0.),z+k} :
                        finite_grid::Point{x+k,z+(d[1]>0 ? span : 0.)});
            }
            const auto mesh=finite_grid::triangulate({x,z,x+span,z+span},{},edge);
            std::vector<WaterVertex> vertices;
            for (auto p:mesh.points) {
                auto v=c.plane;v.x=p.x;v.z=p.z;vertices.push_back(v);
            }
            for (const auto &face:mesh.triangles) wet_face(vertices[face[0]],vertices[face[1]],vertices[face[2]]);
            return;
        }
        if (!c.basin) {
            for (double j=0.;j<span;j+=2.) for (double i=0.;i<span;i+=2.)
                if (intersects({x+i,z+j,x+i+2.,z+j+2.},bounds)) render_fine(x+i,z+j,false);
            return;
        }
        const double h=span*.5;
        self(self,x,z,h,true);self(self,x+h,z,h,true);
        self(self,x,z+h,h,true);self(self,x+h,z+h,h,true);
    };
    const int row0=int(std::floor((bounds.z0-z0)/coarse)),row1=int(std::ceil((bounds.z1-z0)/coarse));
    const int col0=int(std::floor((bounds.x0-x0)/coarse)),col1=int(std::ceil((bounds.x1-x0)/coarse));
    for (int row=row0;row<row1;++row) for (int col=col0;col<col1;++col)
        descend(descend,x0+col*coarse,z0+row*coarse,coarse,false);
}

namespace {
struct WaterMeshBatch {
    JobPool pool;
    std::atomic<uint64_t> next{0};
};
std::shared_mutex water_mesh_lifecycle;
bool water_mesh_workers_enabled=false;
// 由场景扩展关闭入口显式销毁。DLL 静态析构不会等待工作线程。
WaterMeshBatch *water_mesh_workers=nullptr;

class WaterMeshJobs {
    JobPool &pool;
    uint64_t first,end;
    bool finished=false;
public:
    WaterMeshJobs(JobPool &p_pool,uint64_t p_first,uint64_t p_end):pool(p_pool),first(p_first),end(p_end) {}
    ~WaterMeshJobs() {
        if (!finished) pool.drain_range(first,end);
    }
    void finish() {finished=true;}
};
}

void enable_island_body_mesh_workers() {
    const std::unique_lock<std::shared_mutex> guard(water_mesh_lifecycle);
    water_mesh_workers_enabled=true;
}

bool start_island_body_mesh_workers() {
    const unsigned threads=std::thread::hardware_concurrency();
    if (threads<6) return false;
    const std::unique_lock<std::shared_mutex> guard(water_mesh_lifecycle);
    if (!water_mesh_workers_enabled) return false;
    if (water_mesh_workers) return true;
    auto batch=std::make_unique<WaterMeshBatch>();
    batch->pool.start(std::clamp(int(threads*5/8),4,20));
    water_mesh_workers=batch.release();
    return true;
}

void stop_island_body_mesh_workers() {
    const std::unique_lock<std::shared_mutex> guard(water_mesh_lifecycle);
    water_mesh_workers_enabled=false;
    std::unique_ptr<WaterMeshBatch> batch(water_mesh_workers);
    water_mesh_workers=nullptr;
    if (batch) batch->pool.stop();
}

void append_island_body_water_meshes(const WorldTerrain &t,const IslandBodySnapshot &s,const RiverChunkKey &key,
        const RiverMeshRules &rules,RiverMesh &river,LakeMesh &lake,const IslandBodyWaterWindow *window) {
    if (window || !rules.parallel_body_bake || rules.chunk_m!=512. || std::thread::hardware_concurrency()<6) {
        append_water_window(t,s,key,rules,river,lake,window);
        return;
    }
    const auto edits=t.get_edits();
    if (!std::binary_search(s.water_chunks.begin(),s.water_chunks.end(),key,
            [](const auto &a,const auto &b){return a.packed()<b.packed();}) &&
            (!edits || !edits->near_edits(key.ix*512.+256.,key.iz*512.+256.,256.))) return;
    // 子窗沿 16 m 湖面格对齐。各自做相同的精确裁剪，然后按固定顺序合并；
    // 流式工人默认只做单窗，避免几百个后台块同时铺开子任务。
    struct WaterPiece : JobResult {
        IslandBodyWaterMeshes mesh;
        std::exception_ptr error;
    };
    const std::shared_lock<std::shared_mutex> worker_lease(water_mesh_lifecycle);
    if (!water_mesh_workers) {
        append_water_window(t,s,key,rules,river,lake,window);
        return;
    }
    auto &batch=*water_mesh_workers;
    const double x0=key.ix*512.,z0=key.iz*512.;
    const Box full{x0,z0,x0+512.,z0+512.};
    const bool lake_work=std::any_of(s.retained_lakes.begin(),s.retained_lakes.end(),[&](const auto &l) {
        return intersects(full,{l.min_x,l.min_z,l.max_x,l.max_z});
    });
    const int stripes=lake_work ? 16 : 8,jobs=stripes*stripes;
    const uint64_t id=batch.next.fetch_add(jobs);
    const double side=512./stripes;
    // Prepare one active-window mask for the entire chunk. This balances the
    // dense confluence separately from empty 64 m windows.
    std::array<bool,256> active{};
    auto mark=[&](Box b) {
        const int i0=std::max(0,int(std::floor((b.x0-x0)/side))),i1=std::min(stripes-1,int(std::floor((b.x1-x0)/side)));
        const int j0=std::max(0,int(std::floor((b.z0-z0)/side))),j1=std::min(stripes-1,int(std::floor((b.z1-z0)/side)));
        for (int j=j0;j<=j1;++j) for (int i=i0;i<=i1;++i) active[j*stripes+i]=true;
    };
    const auto &body=*s.body;
    if (body.buckets.empty()) return;
    NativeWaterWindow::SharedSources sources;
    auto bucket=[&](double p,double origin,int n){return std::clamp(int(std::floor((p-origin)/body.CHUNK_SIZE_M)),0,n-1);};
    for (int j=bucket(z0,body.z0_m,body.bucket_rows);j<=bucket(z0+512.,body.z0_m,body.bucket_rows);++j)
        for (int i=bucket(x0,body.x0_m,body.bucket_cols);i<=bucket(x0+512.,body.x0_m,body.bucket_cols);++i) {
            const auto &b=body.buckets[size_t(j)*body.bucket_cols+i];
            for (int code:b.reach_segs) {
                Box box;
                if (reach_box(s,code>>16,code&65535,box)) mark(box);
            }
            for (int l:b.lake_ids) if (active_lake(s,l)) mark(lake_box(body.lakes[l]));
        }
    if (edits) for (int j=0;j<stripes;++j) for (int i=0;i<stripes;++i)
        active[j*stripes+i]|=edits->near_edits(x0+(i+.5)*side,z0+(j+.5)*side,side*.5);
    const uint64_t first_key=JobPool::key(JobKind::RIVER,id);
    // 守卫晚于 sources 构造。提前退出或合并抛异常时，先收完本批借用者，再释放输入和工作池租约。
    WaterMeshJobs pending(batch.pool,first_key,first_key+jobs);
    for (int j=0;j<stripes;++j) for (int i=0;i<stripes;++i) {
        if (!active[j*stripes+i]) continue;
        const double x=x0+i*side,z=z0+j*side;
        const IslandBodyWaterWindow b{x,z,x+side,z+side};
        const bool submitted=batch.pool.submit(first_key+stripes*j+i,0.,[&t,&s,&sources,key,rules,b] {
            std::unique_ptr<WaterPiece> result(new (std::nothrow) WaterPiece());
            if (!result) return result;
            try {
                append_water_window(t,s,key,rules,result->mesh.river,result->mesh.lake,&b,&sources);
            } catch (...) {
                result->error=std::current_exception();
            }
            return result;
        });
        if (!submitted) throw std::runtime_error("岛体水面生成任务未提交");
    }
    std::exception_ptr error;
    bool missing_result=false;
    for (int i=0;i<jobs;++i) {
        if (!active[i]) continue;
        auto out=batch.pool.run_now(first_key+i);
        if (!out) {
            missing_result=true;
            continue;
        }
        auto &result=*static_cast<WaterPiece *>(out.get());
        if (!error) error=result.error;
        if (error || missing_result) continue;
        auto &piece=result.mesh;
        if (river.empty() && lake.empty()) {
            river=std::move(piece.river); lake=std::move(piece.lake);
        } else copy_island_body_water_meshes(piece,key,512.,river,lake);
    }
    pending.finish();
    if (error) std::rethrow_exception(error);
    if (missing_result) throw std::runtime_error("缺少岛体水面生成结果");
}

void copy_island_body_water_meshes(const IslandBodyWaterMeshes &source,const RiverChunkKey &key,double chunk,
        RiverMesh &river,LakeMesh &lake,const IslandBodyWaterWindow *exclude) {
    const double x0=key.ix*chunk,z0=key.iz*chunk;
    river.key=key; river.origin_x=x0; river.origin_z=z0;
    if (!exclude) {
        auto insert=[](auto &to,const auto &from){to.insert(to.end(),from.begin(),from.end());};
        auto append=[&](auto &dst,const auto &src){
            const int base=int(dst.positions.size()/3);
            insert(dst.positions,src.positions); insert(dst.uvs,src.uvs);
            for (int i:src.indices) dst.indices.push_back(base+i);
        };
        if (!source.river.empty()) {
            const auto &s=source.river;
            river.min_y=river.empty() ? s.min_y : std::min(river.min_y,s.min_y);
            river.max_y=river.empty() ? s.max_y : std::max(river.max_y,s.max_y);
            append(river,s); insert(river.normals,s.normals); insert(river.tangents,s.tangents);
            insert(river.custom0,s.custom0); insert(river.custom1,s.custom1); insert(river.custom2,s.custom2);
        }
        if (!source.lake.empty()) {
            const auto &s=source.lake;
            const bool first=lake.empty();
            lake.min_x=first ? s.min_x : std::min(lake.min_x,s.min_x);
            lake.min_y=first ? s.min_y : std::min(lake.min_y,s.min_y);
            lake.min_z=first ? s.min_z : std::min(lake.min_z,s.min_z);
            lake.max_x=first ? s.max_x : std::max(lake.max_x,s.max_x);
            lake.max_y=first ? s.max_y : std::max(lake.max_y,s.max_y);
            lake.max_z=first ? s.max_z : std::max(lake.max_z,s.max_z);
            append(lake,s);
        }
        return;
    }
    auto copy=[&](const auto &src,auto &dst,auto vertex) {
        for (size_t k=0;k<src.indices.size();k+=3) {
            if (exclude) {
                WaterPoly p; p.n=3;
                for (int n=0;n<3;++n) {
                    const size_t i=src.indices[k+n];
                    auto &v=p.v[n];
                    v.x=x0+src.positions[i*3]; v.z=z0+src.positions[i*3+2]; v.stage=src.positions[i*3+1];
                    if constexpr (std::is_same_v<std::decay_t<decltype(src)>,RiverMesh>) {
                        v.bed=src.custom0[i*4]; v.depth=src.custom0[i*4+1];
                        v.current={src.custom2[i*4],src.custom2[i*4+1],0.,src.custom2[i*4+2]>.5f ? 0 : -1};
                    } else v.lake=true;
                }
                const Box rect{exclude->west,exclude->north,exclude->east,exclude->south};
                if (intersects(water_bounds(p),rect)) {
                    outside_water_box(p,rect,[&](const auto &q){
                        for (int i=1;i+1<q.n;++i)
                            emit_water_triangle({q.v[0],q.v[i],q.v[i+1]},x0,z0,river,lake);
                    });
                    continue;
                }
            }
            for (size_t j=k;j<k+3;++j) {
                const size_t i=src.indices[j], first=i*3;
                dst.indices.push_back(int32_t(dst.positions.size()/3));
                vertex(i,src.positions[first],src.positions[first+1],src.positions[first+2],dst.positions.empty());
                dst.positions.insert(dst.positions.end(),src.positions.data()+first,src.positions.data()+first+3);
                dst.uvs.insert(dst.uvs.end(),src.uvs.data()+i*2,src.uvs.data()+i*2+2);
            }
        }
    };
    copy(source.river,river,[&](size_t i,float,float y,float,bool first){
        const auto &src=source.river;
        auto push=[&](auto &to,const auto &from,size_t n){to.insert(to.end(),from.data()+i*n,from.data()+(i+1)*n);};
        push(river.normals,src.normals,3); push(river.tangents,src.tangents,4);
        push(river.custom0,src.custom0,4); push(river.custom1,src.custom1,4); push(river.custom2,src.custom2,4);
        river.min_y=first ? y : std::min(river.min_y,double(y));
        river.max_y=first ? y : std::max(river.max_y,double(y));
    });
    copy(source.lake,lake,[&](size_t,float x,float y,float z,bool first) {
        lake.min_x=first ? x : std::min(lake.min_x,double(x)); lake.max_x=first ? x : std::max(lake.max_x,double(x));
        lake.min_y=first ? y : std::min(lake.min_y,double(y)); lake.max_y=first ? y : std::max(lake.max_y,double(y));
        lake.min_z=first ? z : std::min(lake.min_z,double(z)); lake.max_z=first ? z : std::max(lake.max_z,double(z));
    });
}
