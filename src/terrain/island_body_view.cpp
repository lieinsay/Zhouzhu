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
constexpr double CEILING_CELL_M=64.;

struct Box {
    double x0, z0, x1, z1;
};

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

void preflight_zib1(const std::vector<uint8_t>& payload,int node,int island) {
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
    for (int field=0;field<8;++field) check_lorenzo(rows,cols);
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
    if (r.remaining()) {
        const auto tag=r.read<uint32_t>();
        const bool packed=tag==isl::ContinuousLake::packed_lake_cache_archive_tag;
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

bool active_station(const IslandBodySnapshot &s, size_t r, size_t i) {
    return s.water.reach_max_depth_m[r][i] >= ISLAND_BODY_WET_DEPTH_M && s.water.reach_wet_width_m[r][i] > 0.1;
}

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

struct WaterVertex {
    double x = 0, z = 0, bed = 0, depth = -25, stage = 0;
    bool valid = false;
    int lake = -1;
    IslandBodyCurrent current;
    double gx = 0., gz = 0.;
};

struct WaterSample {
    WaterVertex v;
    double coast=0.;
    bool has_source=false;
};

void emit_water_triangle(const std::array<WaterVertex,3> &tri, bool lake_face,
        double x0, double z0, RiverMesh &river, LakeMesh &lake) {
    const double dx = tri[1].x-tri[0].x, dz = tri[1].z-tri[0].z;
    const double ex = tri[2].x-tri[0].x, ez = tri[2].z-tri[0].z;
    const double det = dx*ez-dz*ex;
    if (det <= 1e-10) return;
    if (lake_face) {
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
    // 只消除 float 水面与地面分开变换的舍入误差，不以 8 cm 再裁一次湿边。
    const float resolution=float(2*std::numeric_limits<float>::epsilon()*std::max(1.,std::abs(tri[0].stage)));
    const int base=int(river.positions.size()/3);
    for (const auto &v : tri) {
        if (river.positions.empty()) river.min_y=river.max_y=v.stage;
        else { river.min_y=std::min(river.min_y,v.stage); river.max_y=std::max(river.max_y,v.stage); }
        river.positions.insert(river.positions.end(),{float(v.x-x0),float(v.stage),float(v.z-z0)});
        // 静水一侧即使属于过渡三角形，也与湖网格共享顶点切线空间。
        if (v.lake>=0) {
            river.normals.insert(river.normals.end(),{0,1,0});
            river.tangents.insert(river.tangents.end(),{1,0,0,1});
        } else {
            const double gx=v.gx, gz=v.gz;
            const double normal=1/std::sqrt(1+gx*gx+gz*gz), tangent=1/std::sqrt(1+gx*gx);
            river.normals.insert(river.normals.end(),{float(-gx*normal),float(normal),float(-gz*normal)});
            river.tangents.insert(river.tangents.end(),{float(tangent),float(gx*tangent),0,1});
        }
        river.uvs.insert(river.uvs.end(),{float(v.x),float(v.z)});
        river.custom0.insert(river.custom0.end(),{float(v.bed),float(v.depth),0,1e12f});
        river.custom1.insert(river.custom1.end(),{0,0,0,1});
        river.custom2.insert(river.custom2.end(),{float(v.current.vx),float(v.current.vz),2.f,resolution});
    }
    river.indices.insert(river.indices.end(),{base,base+1,base+2});
}
}

bool parse_island_body_zib1(const uint8_t *p_data, size_t p_size, int p_expected_node, int p_expected_island,
        std::shared_ptr<const isl::IslandBody3D> &r_out, std::string &r_error) {
    if (!p_data || p_size == 0) { r_error="ZIB1 岛体数据为空"; return false; }
    try {
        auto body=isl::IslandBody3D::deserialize_zib1(p_data,p_size,[&](const auto& payload) {
            preflight_zib1(payload,p_expected_node,p_expected_island);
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
    return s;
}

bool island_body_is_lake(const isl::ContinuousSurfaceSample &p_surf) {
    return p_surf.lake_id>=0 && p_surf.lake_basin_w>=p_surf.chan_valley_w;
}

IslandBodyWaterReading island_body_water_at(const IslandBodySnapshot &s,double x,double z,
        const isl::ContinuousSurfaceSample &sf,double bed) {
    if (!sf.land) return {};
    int32_t wet_lake=-1;
    const auto [stage,signed_depth]=s.body->evaluate_continuous_water(x,z,sf,s.water,&wet_lake,bed);
    // 无源时 -25 是协议哨兵，不是可被挖掘接触到的水位。
    if (signed_depth==-25. && stage==sf.ground_y-25.) return {};
    const double depth=stage-bed;
    const bool lake=wet_lake>=0 && std::abs(stage-s.water.lake_stage_m[wet_lake])<=1e-4 &&
        (bed<sf.ground_y || sf.lake_basin_w>=sf.chan_valley_w);
    return {stage,std::max(0.,depth),depth,true,lake ? wet_lake : -1};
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

static IslandBodyCurrent sample_current(const IslandBodySnapshot &s, const isl::ContinuousSurfaceSample &sf,
                                        WaterVertex *vertex) {
    const int r=sf.reach_id;
    if (r<0 || size_t(r)>=s.body->reaches.size()) return {};
    const auto &st=s.body->reaches[r].stations;
    const auto at=std::lower_bound(st.begin(),st.end(),sf.reach_s_m,[](const auto &a,double arc){return a.s_m<arc;});
    if (st.empty()) return {};
    const size_t hi=at==st.end() ? st.size()-1 : size_t(at-st.begin());
    const size_t lo=hi>0 ? hi-1 : hi;
    const size_t first=std::abs(st[lo].s_m-sf.reach_s_m)<=std::abs(st[hi].s_m-sf.reach_s_m) ? lo : hi;
    const size_t second=first==lo ? hi : lo;
    const size_t i=active_station(s,r,first) ? first : second;
    if (!active_station(s,r,i)) return {};
    const double ratio=sf.lake_basin_w/std::max(.35,sf.chan_valley_w);
    const double f=std::clamp((ratio-.25)/(.95-.25),0.,1.);
    const double flowing=1.-f*f*(3.-2.*f);
    if (vertex) {
        // 同一河站的两侧水位作弧长中心差分。插值梯度向量，切分、裁剪均不改变共享点的法线。
        const auto &stage=s.water.reach_stage_m[r];
        auto slope=[&](size_t j) {
            const size_t a=j ? j-1 : j, b=std::min(j+1,st.size()-1);
            const double ds=st[b].s_m-st[a].s_m;
            const double speed=std::hypot(st[j].tx,st[j].tz);
            return ds>0. && speed>0. ? (stage[b]-stage[a])/(ds*speed) : 0.;
        };
        const double t=hi==lo ? 0. : std::clamp((sf.reach_s_m-st[lo].s_m)/
            std::max(1.e-9,st[hi].s_m-st[lo].s_m),0.,1.);
        const double a=(1.-t)*slope(lo), b=t*slope(hi);
        vertex->gx=flowing*(a*st[lo].tx+b*st[hi].tx);
        vertex->gz=flowing*(a*st[lo].tz+b*st[hi].tz);
    }
    const double v=s.water.reach_velocity_ms[r][i]*flowing/std::max(1.e-9,std::hypot(st[i].tx,st[i].tz));
    return {v*st[i].tx,v*st[i].tz,s.water.reach_wet_width_m[r][i],r};
}

IslandBodyCurrent island_body_current(const IslandBodySnapshot &s, const isl::ContinuousSurfaceSample &sf) {
    return sample_current(s,sf,nullptr);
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
    sf.reach_s_m=site.reach_arc;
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
    q.gx=mix(a.gx,b.gx); q.gz=mix(a.gz,b.gz);
    q.lake=a.lake==b.lake ? a.lake : -1;
    q.current={mix(a.current.vx,b.current.vx),mix(a.current.vz,b.current.vz),
        mix(a.current.width,b.current.width),std::max(a.current.reach,b.current.reach)};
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
        const RiverMeshRules &rules,RiverMesh &river,LakeMesh &lake,const IslandBodyWaterWindow *window) {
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
    const double extra=s.water.max_overbank_extra_m;
    for (int r=bucket(halo.z0-extra,body.z0_m,body.bucket_rows);r<=bucket(halo.z1+extra,body.z0_m,body.bucket_rows);++r)
        for (int c=bucket(halo.x0-extra,body.x0_m,body.bucket_cols);c<=bucket(halo.x1+extra,body.x0_m,body.bucket_cols);++c) {
            const auto &b=body.buckets[size_t(r)*body.bucket_cols+c];
            reaches.insert(b.reach_segs.begin(),b.reach_segs.end()); lakes.insert(b.lake_ids.begin(),b.lake_ids.end());
        }
    struct Corridor {finite_grid::Segment line,axis;Box box;double radius;bool narrow;};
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
        const auto &u=st[i],&v=st[i+1];
        // 正水深在源断面的洪泛宽内消隐。包围盒和水位上界仍使用完整查询胶囊。
        const double radius=.5*std::max(u.w_fp_m,v.w_fp_m)+fine+reach_overbank_extra(s,r,i);
        corridors.push_back({{a,c},{{u.x,u.z},{v.x,v.z}},b,radius,std::max(u.w_bf_m,v.w_bf_m)<2.*fine});
    }
    std::vector<Box> basins;
    for (int id:lakes) if (active_lake(s,id)) {
        const auto b=lake_box(s,id);
        if (intersects(b,halo)) basins.push_back(b);
    }
    if (corridors.empty() && basins.empty() && (!edits ||
            !edits->near_edits((bounds.x0+bounds.x1)*.5,(bounds.z0+bounds.z1)*.5,chunk)))
        return;
    auto corridor_hits=[](const Corridor &c,Box b) {
        if (!intersects(c.box,b)) return false;
        auto line=c.axis;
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
    auto get=[&](double x,double z)->WaterSample& {
        const auto p=sampled.try_emplace({x,z});
        auto &out=p.first->second;
        if (!p.second) return out;
        out.v.x=x; out.v.z=z;
        if (!land(x,z)) return out;
        const auto surface=body.sample_hydraulic_surface(x,z);
        out.v.valid=t.island_body_surface(x,z,surface,out.v.bed,false);
        out.coast=surface.coast_dist_m;
        if (!out.v.valid) return out;
        if (!island_body_may_be_wet(s,x,z,out.v.bed-ISLAND_BODY_WET_DEPTH_M) &&
                !(edits && edits->near_edits(x,z,fine))) return out;
        const auto reading=island_body_water_at(s,x,z,surface,out.v.bed);
        if (!reading.has_source) return out;
        out.has_source=true;
        out.v.stage=reading.stage;
        out.v.depth=reading.signed_depth;
        out.v.lake=reading.lake;
        if (out.v.lake<0) out.v.current=sample_current(s,surface,&out.v);
        return out;
    };
    auto value=[&](const WaterSample &point,double edit) {
        auto out=point.v;
        out.bed+=edit;
        if (out.valid && edit<0.) {
            const auto surface=body.sample_hydraulic_surface(out.x,out.z);
            const auto reading=island_body_water_at(s,out.x,out.z,surface,out.bed);
            out.stage=reading.has_source ? reading.stage : out.bed;
            out.depth=reading.has_source ? reading.signed_depth : -25.;
            out.lake=reading.lake;
            out.gx=out.gz=0.;
            out.current=out.lake<0 && reading.has_source ? sample_current(s,surface,&out) : IslandBodyCurrent{};
        } else if (point.has_source) out.depth-=edit;
        return out;
    };
    auto wet_face=[&](const WaterVertex &a,const WaterVertex &b,const WaterVertex &c,double edit=0.,bool refine=false) {
        const auto &core=a.depth>=b.depth && a.depth>=c.depth ? a : b.depth>=c.depth ? b : c;
        if (core.depth<ISLAND_BODY_WET_DEPTH_M) return;
        const bool lake_face=a.lake>=0 && a.lake==b.lake && a.lake==c.lake &&
            a.stage==b.stage && a.stage==c.stage;
        auto within=[&](const WaterVertex &p){
            return p.x>=bounds.x0 && p.x<=bounds.x1 && p.z>=bounds.z0 && p.z<=bounds.z1;
        };
        if (a.depth>0. && b.depth>0. && c.depth>0. && within(a) && within(b) && within(c)) {
            emit_water_triangle({a,b,c},lake_face,x0,z0,river,lake);
            return;
        }
        const WaterVertex v[]={a,b,c};
        WaterPoly poly;
        for (int i=0;i<3;++i) {
            auto u=v[i],w=v[(i+1)%3];
            if (u.depth>0.) poly.v[poly.n++]=u;
            if ((u.depth>0.)==(w.depth>0.)) continue;
            if (!u.valid || !w.valid) {
                auto inside=u.valid ? u : w,outside=u.valid ? w : u;
                for (int k=0;k<12;++k) {
                    const double x=.5*(inside.x+outside.x),z=.5*(inside.z+outside.z);
                    if (get(x,z).v.valid) {inside.x=x;inside.z=z;}
                    else {outside.x=x;outside.z=z;}
                }
                inside.bed=get(inside.x,inside.z).v.bed;
                inside.stage=inside.bed;inside.depth=0.;inside.lake=-1;
                poly.v[poly.n++]=inside;
            } else {
                if (std::pair<double,double>{w.x,w.z}<std::pair<double,double>{u.x,u.z}) std::swap(u,w);
                // 窄河口的槽壁可在一格内急变。细网格共边在实床带符号水深上定位零点。
                if (refine && std::abs(u.depth-w.depth)>.25) {
                    for (int k=0;k<5;++k) {
                        const double x=.5*(u.x+w.x),z=.5*(u.z+w.z);
                        const auto m=value(get(x,z),edit);
                        if ((m.depth>0.)==(u.depth>0.)) u=m; else w=m;
                    }
                }
                // 等势湖面的岸边交点仍在湖平面。高出湖面的干端可能已被水位上界剪枝。
                const auto &wet=u.depth>0. ? u : w, &dry=u.depth>0. ? w : u;
                const bool lake_edge=wet.lake>=0 && (u.stage==w.stage || (dry.depth==-25. && dry.bed>=wet.stage));
                const double du=lake_edge ? wet.stage-u.bed : u.depth;
                const double dw=lake_edge ? wet.stage-w.bed : w.depth;
                auto p=lerp_water(u,w,du/(du-dw));
                if (lake_edge) {
                    p.lake=wet.lake;
                    p.current={};
                    p.gx=p.gz=0.;
                    p.bed=wet.stage;
                }
                p.stage=p.bed;p.depth=0.;
                poly.v[poly.n++]=p;
            }
        }
        poly=cut_water_box(poly,bounds);
        for (int k=1;k+1<poly.n;++k)
            emit_water_triangle({poly.v[0],poly.v[k],poly.v[k+1]},lake_face,x0,z0,river,lake);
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
            wet_face(u,v,w,edit,true);wet_face(v,q,w,edit,true);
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
        for (const auto &face:mesh.triangles) wet_face(vertices[face[0]],vertices[face[1]],vertices[face[2]],edit,true);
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
        // 即使河位低于湖面，河谷权重也可能在共享边压过湖盆权重；交界保留细格。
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
            const auto &v=p.v;
            if (i==0) {lake_id=v.lake;stage=v.stage;cell.plane=v;}
            deep&=lake_id>=0 && v.lake==lake_id && v.depth>=.45 &&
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
            // 窄槽在并流或急弯处的实床谷底可能偏离单条偏斜深泓线。
            if (r.narrow && (r.axis.a.x!=r.line.a.x || r.axis.a.z!=r.line.a.z ||
                             r.axis.b.x!=r.line.b.x || r.axis.b.z!=r.line.b.z)) {
                auto axis=r.axis;
                if (finite_grid::clip(axis,{box.x0,box.z0,box.x1,box.z1})) lines.push_back(r.axis);
            }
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
            if (edge.empty()) {
                const auto at=[&](double px,double pz) {auto v=c.plane;v.x=px;v.z=pz;return v;};
                const auto a=at(x,z),b=at(x+span,z),d=at(x,z+span),e=at(x+span,z+span);
                wet_face(a,b,d);wet_face(b,e,d);
                return;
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

void bake_island_body_rows(int rows,const std::function<void(int,int)> &sample) {
    const std::shared_lock<std::shared_mutex> worker_lease(water_mesh_lifecycle);
    if (!water_mesh_workers || rows<16) {sample(0,rows);return;}
    auto &batch=*water_mesh_workers;
    const int count=(rows+7)/8;
    const uint64_t first=JobPool::key(JobKind::TILE,batch.next.fetch_add(count));
    WaterMeshJobs pending(batch.pool,first,first+count);
    struct Rows : JobResult {std::exception_ptr error;};
    for (int j=0;j<count;++j) {
        if (!batch.pool.submit(first+j,-1.,[&sample,rows,j] {
            auto result=std::make_unique<Rows>();
            try {sample(j*8,std::min(rows,(j+1)*8));}
            catch (...) {result->error=std::current_exception();}
            return result;
        })) throw std::runtime_error("岛体地面采样任务未提交");
    }
    for (int j=0;j<count;++j) {
        auto result=batch.pool.run_now(first+j);
        if (!result) throw std::runtime_error("缺少岛体地面采样结果");
        if (auto error=static_cast<Rows *>(result.get())->error) std::rethrow_exception(error);
    }
    pending.finish();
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
    auto bucket=[&](double p,double origin,int n){return std::clamp(int(std::floor((p-origin)/body.CHUNK_SIZE_M)),0,n-1);};
    const double extra=s.water.max_overbank_extra_m;
    for (int j=bucket(z0-extra,body.z0_m,body.bucket_rows);j<=bucket(z0+512.+extra,body.z0_m,body.bucket_rows);++j)
        for (int i=bucket(x0-extra,body.x0_m,body.bucket_cols);i<=bucket(x0+512.+extra,body.x0_m,body.bucket_cols);++i) {
            const auto &b=body.buckets[size_t(j)*body.bucket_cols+i];
            for (int code:b.reach_segs) {
                Box box;
                if (reach_box(s,code>>16,code&65535,box)) mark(box);
            }
            for (int l:b.lake_ids) if (active_lake(s,l)) mark(lake_box(s,l));
        }
    if (edits) for (int j=0;j<stripes;++j) for (int i=0;i<stripes;++i)
        active[j*stripes+i]|=edits->near_edits(x0+(i+.5)*side,z0+(j+.5)*side,side*.5);
    const uint64_t first_key=JobPool::key(JobKind::RIVER,id);
    // 提前退出或合并抛异常时，先收完本批借用者，再释放输入和工作池租约。
    WaterMeshJobs pending(batch.pool,first_key,first_key+jobs);
    for (int j=0;j<stripes;++j) for (int i=0;i<stripes;++i) {
        if (!active[j*stripes+i]) continue;
        const double x=x0+i*side,z=z0+j*side;
        const IslandBodyWaterWindow b{x,z,x+side,z+side};
        const bool submitted=batch.pool.submit(first_key+stripes*j+i,0.,[&t,&s,key,rules,b] {
            std::unique_ptr<WaterPiece> result(new (std::nothrow) WaterPiece());
            if (!result) return result;
            try {
                append_water_window(t,s,key,rules,result->mesh.river,result->mesh.lake,&b);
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
    const Box rect{exclude->west,exclude->north,exclude->east,exclude->south};
    auto copy=[&](const auto &src,auto &dst,auto vertex) {
        constexpr bool lake_face=std::is_same_v<std::decay_t<decltype(src)>,LakeMesh>;
        dst.positions.reserve(dst.positions.size()+src.positions.size());
        dst.uvs.reserve(dst.uvs.size()+src.uvs.size());
        dst.indices.reserve(dst.indices.size()+src.indices.size());
        if constexpr (!lake_face) {
            dst.normals.reserve(dst.normals.size()+src.normals.size());
            dst.tangents.reserve(dst.tangents.size()+src.tangents.size());
            dst.custom0.reserve(dst.custom0.size()+src.custom0.size());
            dst.custom1.reserve(dst.custom1.size()+src.custom1.size());
            dst.custom2.reserve(dst.custom2.size()+src.custom2.size());
        }
        for (size_t k=0;k<src.indices.size();k+=3) {
            const float *a=&src.positions[size_t(src.indices[k])*3],*b=&src.positions[size_t(src.indices[k+1])*3],
                *c=&src.positions[size_t(src.indices[k+2])*3];
            // 绝大部分面不在单格编辑窗内，不构造临时裁剪多边形。
            if (std::min({a[0],b[0],c[0]})+x0<rect.x1 && std::max({a[0],b[0],c[0]})+x0>rect.x0 &&
                    std::min({a[2],b[2],c[2]})+z0<rect.z1 && std::max({a[2],b[2],c[2]})+z0>rect.z0) {
                WaterPoly p; p.n=3;
                for (int n=0;n<3;++n) {
                    const size_t i=src.indices[k+n];
                    auto &v=p.v[n];
                    v.x=x0+src.positions[i*3]; v.z=z0+src.positions[i*3+2]; v.stage=src.positions[i*3+1];
                    if constexpr (std::is_same_v<std::decay_t<decltype(src)>,RiverMesh>) {
                        v.bed=src.custom0[i*4]; v.depth=src.custom0[i*4+1];
                        v.current={src.custom2[i*4],src.custom2[i*4+1],0.,src.custom2[i*4+2]>.5f ? 0 : -1};
                        const double ny=src.normals[i*3+1];
                        if (ny>0.) {
                            v.gx=-src.normals[i*3]/ny;
                            v.gz=-src.normals[i*3+2]/ny;
                        }
                        if (src.normals[i*3]==0.f && src.normals[i*3+2]==0.f &&
                                v.current.vx==0. && v.current.vz==0.) v.lake=0;
                    } else v.lake=0;
                }
                outside_water_box(p,rect,[&](const auto &q){
                    for (int i=1;i+1<q.n;++i)
                        emit_water_triangle({q.v[0],q.v[i],q.v[i+1]},lake_face,x0,z0,river,lake);
                });
                continue;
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
