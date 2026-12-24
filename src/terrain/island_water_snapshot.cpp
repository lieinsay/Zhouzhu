#include "island_water_detail.h"
#include "skyisle/island/island_body_survey.hpp"
#include "planet/planet_frame.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <unordered_set>

namespace isl = skyisle::island;
namespace {
constexpr double STEP_M = 2.0;
constexpr double CEILING_CELL_M=64.;

// ZIB1 stores controls and feature records in a single LZSS payload.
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

void preflight_zib1(const std::vector<uint8_t>& payload,int node,int island,uint32_t version) {
    ZibReader r(payload);
    r.read<uint64_t>();
    if (r.read<int64_t>()!=node || r.read<int32_t>()!=island) throw std::invalid_argument("ZIB1 中的群号或岛号与清单不同");
    const size_t rows=r.read<uint32_t>(),cols=r.read<uint32_t>();
    if (rows<4 || cols<4 || rows>8192 || cols>8192 || rows*cols>r.remaining()/(version==5 ? 2 : 8))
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
    const auto check_lorenzo=[&](size_t height,size_t width) {
        std::vector<int64_t> previous(width);
        for (size_t i=0;i<height;++i) {
            int64_t left=0,above_left=0;
            for (size_t j=0;j<width;++j) {
                const int64_t above=previous[j];
                const int64_t value=above+left-above_left+r.delta();
                if (std::abs(value)>1'000'000'000'000LL) throw std::invalid_argument("ZIB1 定点网格样本越界");
                previous[j]=left=value;
                above_left=above;
            }
        }
    };
    for (int field=0;field<(version==5 ? 2 : 8);++field) check_lorenzo(rows,cols);
    struct ReachRef {int down,station,into_lake,from_lake;size_t count;};
    const auto nr=r.count(26,32768);
    std::vector<ReachRef> refs;
    refs.reserve(nr);
    const auto index=[](int id,size_t n){return id==-1 || (id>=0 && size_t(id)<n);};
    for (size_t i=0;i<nr;++i) {
        if (r.read<int32_t>()!=int(i)) throw std::invalid_argument("ZIB1 河段编号不连续");
        r.read<int32_t>(); r.read<uint8_t>();
        ReachRef ref{r.read<int32_t>(),r.read<int32_t>(),r.read<int32_t>(),r.read<int32_t>(),0};
        if (version>=4) r.skip(4*sizeof(int32_t)); // 洞号和起讫站由生成器校验拓扑。
        r.number<float>();
        ref.count=r.count(15,65536);
        if (ref.count<2) throw std::invalid_argument("ZIB1 河段断面数少于 2");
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
    std::vector<size_t> lake_cores;
    lake_cores.reserve(nl);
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
        lake_cores.push_back(points);
        for (size_t j=0;j<points;++j) for (int k=0;k<2;++k) coord(r.number<float>());
        // shore_loops are derived from these core points by the v1 decoder and are not in the payload.
    }
    const auto nc=r.count(19,32768);
    for (size_t i=0;i<nc;++i) {
        if (r.read<int32_t>()!=int(i)) throw std::invalid_argument("ZIB1 洞腔编号不连续");
        r.read<uint8_t>();r.read<uint8_t>();
        for (int k=0;k<3;++k) r.number<float>();
        static_assert(sizeof(isl::SubsurfaceNode)==6*sizeof(double),"ZIB1 v1 洞腔布局");
        const auto read_path=[&] {
            const auto nodes=r.count(sizeof(isl::SubsurfaceNode),100'000);
            for (size_t j=0;j<nodes;++j) for (int k=0;k<6;++k) coord(r.number<double>());
        };
        read_path();
        if (version>=4) {
            const auto branches=r.count(1,65536);
            for (size_t j=0;j<branches;++j) read_path();
        }
    }
    const auto nb=r.count(2,32768);
    for (size_t i=0;i<nb;++i) {
        r.read<uint8_t>();
        const auto points=r.count(3*sizeof(float),65536);
        for (size_t j=0;j<points;++j) for (int k=0;k<3;++k) coord(r.number<float>());
    }
    if (version>=4 && r.remaining() && ZibReader(r).read<uint32_t>()==isl::IslandBody3D::rim_profile_tag) {
        r.skip(sizeof(uint32_t));
        if (nl && !r.remaining()) throw std::invalid_argument("RIM1 缺少湖盆记录");
    }
    if (r.remaining()) {
        const auto tag=r.read<uint32_t>();
        const bool packed=tag==isl::ContinuousLake::packed_lake_cache_archive_tag ||
                          tag==isl::ContinuousLake::solution_cache_tag;
        const bool cached=packed || tag==isl::ContinuousLake::lake_cache_archive_tag;
        if (!cached && tag!=isl::ContinuousLake::basin_archive_tag)
            throw std::invalid_argument("ZIB1 湖盆拓扑记录标记无效");
        const auto grid_shape=[&] {
            coord(r.number<double>());
            coord(r.number<double>());
            const auto nr=r.read<uint32_t>(), nc=r.read<uint32_t>();
            const double step=cached ? r.number<double>() : isl::ContinuousLake::basin_step_m;
            if (!isl::ContinuousLake::valid_grid_dimensions(nr,nc) || (nr && !(step>0.)))
                throw std::invalid_argument("ZIB1 湖盆拓扑网格无效");
            return std::pair<size_t,size_t>{nr,nc};
        };
        for (size_t i=0;i<nl;++i) {
            const auto [basin_rows,basin_cols]=grid_shape();
            if (version==5) {
                if (!packed || !grid_shape().first) throw std::invalid_argument("ZIB1 分页湖盆形状无效");
                continue;
            }
            const size_t basin_cells=basin_rows*basin_cols;
            r.skip(packed ? (basin_cells+7)/8 : basin_cells);
            if (cached) {
                const auto [access_rows,access_cols]=grid_shape();
                const size_t cells=access_rows*access_cols;
                if (!cells) continue;
                if (packed) {
                    check_lorenzo(access_rows,access_cols);
                    check_lorenzo(access_rows,access_cols);
                } else {
                    r.skip(2*cells*sizeof(float));
                }
                r.skip(2*lake_cores[i]*sizeof(double));
            }
        }
    }
    if (r.remaining()) throw std::invalid_argument("ZIB1 子记录流有多余字节");
}

} // namespace

namespace island_water_detail {
double reach_overbank_extra(const IslandBodySnapshot &s,size_t r,size_t i) {
    if (s.water.max_overbank_extra_m<=0.) return 0.;
    const auto &extra=s.water.reach_overbank_extra_m[r];
    return std::max(extra[i],extra[i+1]);
}

double reach_water_radius(const IslandBodySnapshot &s,size_t r,size_t i) {
    const auto &st=s.body->reaches[r].stations;
    return .5*std::max(st[i].w_fp_m,st[i+1].w_fp_m)+24.001+reach_overbank_extra(s,r,i);
}

bool reach_box(const IslandBodySnapshot &s, size_t r, size_t i, Box &out) {
    if (std::max(s.water.reach_max_depth_m[r][i],s.water.reach_max_depth_m[r][i+1])<=.001) return false;
    const auto &a = s.body->reaches[r].stations[i], &b = s.body->reaches[r].stations[i+1];
    const double pad = reach_water_radius(s,r,i);
    out = {std::min(a.x,b.x)-pad, std::min(a.z,b.z)-pad, std::max(a.x,b.x)+pad, std::max(a.z,b.z)+pad};
    return true;
}

bool active_lake(const IslandBodySnapshot &s, size_t i) {
    return s.water.lake_volume_m3[i]>1.;
}

Box lake_box(const IslandBodySnapshot &s,size_t i) {
    const auto &l=s.body->lakes[i];
    const auto &a=l.access;
    // 自然水位受同源连通场外框限制。非常规抬水可高过外侧哨兵，
    // 此时扩大到上游已为该湖登记的整桶边界。
    if (s.water.lake_stage_m[i]<l.natural_flood_ceiling_m()+2.)
        return {a.west,a.north,a.west+(a.cols-1)*a.step,a.north+(a.rows-1)*a.step};
    const auto key=[](double p,double origin) {
        return origin+std::floor((p-origin)/isl::IslandBody3D::CHUNK_SIZE_M)*isl::IslandBody3D::CHUNK_SIZE_M;
    };
    return {key(l.west-96.,s.body->x0_m),key(l.north-96.,s.body->z0_m),
        key(l.east+96.,s.body->x0_m)+s.body->CHUNK_SIZE_M,key(l.south+96.,s.body->z0_m)+s.body->CHUNK_SIZE_M};
}

IslandBodyCurrent sample_current(const IslandBodySnapshot &s,const isl::ContinuousSurfaceSample &sf,
        const IslandBodyWaterReading &water,WaterVertex *vertex) {
    const int r=sf.reach_id;
    if (water.lake>=0 || r<0 || size_t(r)>=s.body->reaches.size()) return {};
    const auto &reach=s.body->reaches[r];
    const auto &st=reach.stations;
    if (st.size()<2) return {};
    const auto axis=isl::sample_river_axis(reach,sf.reach_s_m);
    const size_t hi=axis.next,lo=hi-1;
    const double t=axis.fraction;
    const auto at=[&](const auto &values){return (1.-t)*values[lo]+t*values[hi];};
    const auto &stage=s.water.reach_stage_m[r];
    // 源速度已经是 Q/A。按本断面深泓水柱中被受水湖淹没的比例衰减动水纹理，
    // 不用谷地/湖盆地貌权重推断速度，也不修改水位和过水断面。
    double blend=0.;
    if (reach.into_lake>=0 && active_lake(s,reach.into_lake)) {
        const double head=at(stage)-s.water.lake_stage_m[reach.into_lake];
        const double d=at(s.water.reach_max_depth_m[r]);
        if (d>0.) {
            const double submerged=std::clamp(1.-head/d,0.,1.);
            blend=submerged*submerged*(3.-2.*submerged);
        }
    }
    blend=1.-water.throat_river_w*(1.-blend);
    if (vertex) {
        const auto slope=[&](size_t j) {
            const size_t a=j ? j-1 : j,b=std::min(j+1,st.size()-1);
            const double ds=st[b].s_m-st[a].s_m;
            return ds>0. ? (stage[b]-stage[a])/ds : 0.;
        };
        const double gradient=(1.-blend)*((1.-t)*slope(lo)+t*slope(hi));
        vertex->gx=gradient*axis.nz;
        vertex->gz=-gradient*axis.nx;
        vertex->blend=blend;
    }
    const double v=(1.-blend)*at(s.water.reach_velocity_ms[r]);
    return {v*axis.nz,-v*axis.nx,at(s.water.reach_wet_width_m[r]),r};
}
} // namespace island_water_detail

using namespace island_water_detail;

bool parse_island_body_zib1(const uint8_t *p_data, size_t p_size, int p_expected_node, int p_expected_island,
        std::shared_ptr<const isl::IslandBody3D> &r_out, std::string &r_error) {
    if (!p_data || p_size == 0) { r_error="ZIB1 岛体数据为空"; return false; }
    auto bytes=std::make_shared<const std::vector<uint8_t>>(p_data,p_data+p_size);
    return open_island_body_zib1(p_size,[bytes](size_t offset,size_t count) {
        return std::vector<uint8_t>(bytes->data()+offset,bytes->data()+offset+count);
    },p_expected_node,p_expected_island,r_out,r_error);
}

bool open_island_body_zib1(size_t p_size, isl::IslandBody3D::ArchiveRead p_read,
        int p_expected_node, int p_expected_island,
        std::shared_ptr<const isl::IslandBody3D> &r_out, std::string &r_error) {
    try {
        auto body=isl::IslandBody3D::open_zib1(p_size,std::move(p_read),[&](const auto& payload,uint32_t version) {
            preflight_zib1(payload,p_expected_node,p_expected_island,version);
        });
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
        std::shared_ptr<const std::vector<isl::HydraulicNodeOverride>> p_overrides, double p_chunk_m,
        isl::IslandWaterCalendar *p_calendar) {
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
    const double seconds=(p_calendar_day-day)*p_weather.day_seconds;
    s->water=p_calendar ? p_calendar->solve(day,seconds,s->overrides.get()) :
        s->body->solve_water_moment(p_weather,day,seconds,s->overrides.get());
    index_island_body_water(*s);
    return s;
}

void index_island_body_water(IslandBodySnapshot &snapshot) {
    auto *s=&snapshot;
    const double p_chunk_m=s->chunk_m;
    s->natural_lake_flood={};
    s->retained_lakes.clear();
    s->water_chunks.clear();
    s->stage_ceiling.clear();
    if (!island_body_water_representable(s->water)) throw std::invalid_argument("岛体水位或流量不能用游戏浮点格式表示");
    const auto stage_key=[](double x){return int(std::floor(x/CEILING_CELL_M));};
    const auto &body=*s->body;
    for (const auto &lake:body.lakes) {
        s->natural_lake_flood.lake_stage_m.push_back(lake.natural_flood_ceiling_m());
        s->natural_lake_flood.lake_volume_m3.push_back(lake.vol_curve_m3.back());
    }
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
            const auto &a=reach.stations[i],&d=reach.stations[i+1];
            const double radius=reach_water_radius(*s,r,i);
            ceiling({std::min(a.x,d.x)-radius,std::min(a.z,d.z)-radius,std::max(a.x,d.x)+radius,std::max(a.z,d.z)+radius},
                std::max(s->water.reach_stage_m[r][i],s->water.reach_stage_m[r][i+1]));
        }
    }
    for (size_t i=0;i<body.lakes.size();++i) if (active_lake(*s,i)) {
        const auto &l=body.lakes[i];
        const Box bounds=lake_box(*s,i);
        add(bounds);
        ceiling(bounds,s->water.lake_stage_m[i]);
        s->retained_lakes.push_back({l.id,s->island,0,l.cx,l.cz,s->water.lake_stage_m[i],l.spill_m,l.floor_m,
            s->water.lake_area_m2[i],s->water.lake_volume_m3[i],l.west,l.east,l.north,l.south});
    }
    std::sort(s->water_chunks.begin(),s->water_chunks.end(),[](const auto &a,const auto &b){return a.packed()<b.packed();});
}

IslandBodyWaterReading island_body_water_at(const IslandBodySnapshot &s,double x,double z,
        const isl::ContinuousSurfaceSample &sf,double bed) {
    if (!sf.land) return {};
    int32_t wet_lake=-1;
    double current=1.;
    const auto [stage,signed_depth]=s.body->evaluate_continuous_water(x,z,sf,s.water,&wet_lake,bed,false,nullptr,&current);
    // 无源时 -25 是协议哨兵，不是可被挖掘接触到的水位。
    if (signed_depth==-25. && stage==sf.ground_y-25.) return {};
    const double depth=stage-bed;
    // 源求解器已按分水梁、实床和当刻水位判定连通。淹没的谷地依然可以是湖湾。
    return {stage,std::max(0.,depth),depth,true,depth>0. ? wet_lake : -1,current};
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

IslandBodyCurrent island_body_current(const IslandBodySnapshot &s,const isl::ContinuousSurfaceSample &sf,
        const IslandBodyWaterReading &water) {
    return sample_current(s,sf,water,nullptr);
}

double island_body_lower_bound(const isl::IslandBody3D &b) {
    // 源龙骨式的保守下界：满内岸距与负岩棱端点，云海不穿岛底。
    const double wall=std::max(b.cliff_m,28.);
    const double floor=VerticalDatum::ISLAND_BOTTOM_MIN_Y;
    const double natural_keel=25.*std::sqrt(std::max(250.,b.max_shore_m));
    const double keel=b.rim_m-wall-1.07*natural_keel<floor ? std::max(80.,(b.rim_m-wall-floor)/1.07) : natural_keel;
    return std::max(floor,b.rim_m-wall-1.045*keel);
}

WaterProfileKey WaterProfileKey::interpolate(WaterProfileKey b,bool wet,bool other_wet,double t) const {
    if (wet!=other_wet) return wet?*this:b;
    if (wet && island==b.island && lake<0 && b.lake<0 && reach>=0 && reach==b.reach &&
            station>=0 && b.station>=0 && std::isfinite(station+b.station))
        return {island,lake,reach,station+t*(b.station-station)};
    if (t==.5) return std::tie(island,lake,reach,station)<std::tie(b.island,b.lake,b.reach,b.station)?*this:b;
    return t<.5?*this:b;
}
