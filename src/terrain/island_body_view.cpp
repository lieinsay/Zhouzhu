#include "island_body_view.h"
#include "finite_grid_faces.h"
#include "skyisle/island/island_body_survey.hpp"
#include "planet/planet_frame.h"
#include "support/job_pool.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <limits>
#include <memory_resource>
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
    int island=-1;
    double station=0.;
    double gx = 0., gz = 0., blend = 1.;
};

struct WaterSample {
    WaterVertex v;
    double coast=0.;
    bool has_source=false;
};

using WaterTriangles=std::vector<IslandWaterVertex>;

void emit_water_triangle(const std::array<WaterVertex,3> &tri,double x0,double z0,WaterTriangles &out) {
    const auto draw=[&](const WaterVertex &v) {
        // 共边插值后再量化。若静水权重已舍入为 1，与它一起提交的流速及梯度也须为零。
        const float blend=float(v.blend);
        const bool still=blend==1.f;
        // 裁切与插值始终用原始双精度水柱。只在提交顶点时将量化后与床面
        // 同高的点登记为岸线，避免在二分前改变湿区拓扑。
        const float depth=float(v.stage)==float(v.bed) ? 0.f : float(std::max(0.,v.depth));
        return IslandWaterVertex{float(v.x-x0),float(v.stage),float(v.z-z0),
            still ? 0.f : float(v.gx),still ? 0.f : float(v.gz),
            still ? 0.f : float(v.current.vx),still ? 0.f : float(v.current.vz),blend,depth,v.island,v.lake,v.current.reach,float(v.station)};
    };
    const auto a=draw(tri[0]),b=draw(tri[1]),c=draw(tri[2]);
    // 裁剪交点投到 GPU 精度后可能重合。
    if ((double(b.x)-a.x)*(double(c.z)-a.z)<=(double(b.z)-a.z)*(double(c.x)-a.x)) return;
    out.push_back(a);out.push_back(b);out.push_back(c);
}
}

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

static IslandBodyCurrent sample_current(const IslandBodySnapshot &s,const isl::ContinuousSurfaceSample &sf,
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

IslandBodyCurrent island_body_current(const IslandBodySnapshot &s,const isl::ContinuousSurfaceSample &sf,
        const IslandBodyWaterReading &water) {
    return sample_current(s,sf,water,nullptr);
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

bool island_body_hollow(const isl::IslandBody3D &body,double x,double z,const isl::ContinuousSurfaceSample &sf) {
    if (!body.alluvial_banks) return true;
    if (sf.ridge_convex_m>=0.) return false;
    // 对向成对，消掉一阶坡降。只筛有局部汇水趋势的凹面，
    // 最终可蓄水的厘米级微洼与溢流高度在地表材质内再判。
    double sum=0.;
    for (const auto &p:std::array<std::array<double,2>,4>{{{2.,0.},{-2.,0.},{0.,2.},{0.,-2.}}}) {
        const auto q=body.sample_surface(x+p[0],z+p[1]);
        if (!q.land) return false;
        sum+=q.ground_y-sf.ground_y;
    }
    return sum>0.;
}

void island_body_refresh_rain(const IslandBodySnapshot &s,const TerrainRainSite &site,double x,double z,
        float &wetness,float &puddle,float &shore_depth) {
    const double sat=std::clamp(s.water.topsoil_saturation,0.,1.);
    const double t=std::clamp((sat-.20)/.80,0.,1.);
    wetness=float(t*t*(3.-2.*t)*site.drain);
    puddle=0.f;
    if (site.puddle_capacity>0.f && sat>.42)
        puddle=site.puddle_capacity*float(std::pow(std::clamp((sat-.42)/.39,0.,1.),1.65));
    // 原生水位只使用地面高程、陆地和断面归属。换历日不再重新求地面样条。
    shore_depth=-4.f;
    const bool bank=s.body->alluvial_banks;
    if (!bank && puddle<=0.f) return;
    // 干岸也要查询水头，给 45 cm 毛细过渡和一格插值留出余量。
    if (!island_body_may_be_wet(s,x,z,site.natural_top-(bank ? 1. : 0.))) return;
    isl::ContinuousSurfaceSample sf;
    sf.land=true; sf.ground_y=site.natural_top; sf.reach_id=site.reach; sf.reach_n_m=site.reach_cross;
    sf.reach_s_m=site.reach_arc;
    const bool material=bank && (!s.overrides || s.overrides->empty());
    const double depth=s.body->evaluate_continuous_water(x,z,sf,s.water,nullptr,site.natural_top,material).second;
    if (bank) shore_depth=float(std::clamp(depth,-4.,4.));
    if (depth>=ISLAND_BODY_WET_DEPTH_M) puddle=0.f;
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
    q.blend=mix(a.blend,b.blend);
    // CUSTOM1 是离散的水体键。裁切生成的岸点沿用湿端的完整键，
    // 汇合点选距离最近的一支，只有同一河段内部才有共同的弧长坐标。
    const auto key=[](const WaterVertex &v) {
        return WaterProfileKey{v.island,v.lake,v.current.reach,v.station};
    };
    const auto owner=key(a).interpolate(key(b),a.depth>0.,b.depth>0.,f);
    q.island=owner.island;
    q.lake=owner.lake;
    q.station=owner.station;
    q.current={mix(a.current.vx,b.current.vx),mix(a.current.vz,b.current.vz),
        mix(a.current.width,b.current.width),owner.reach};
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
bool intersects(Box a,Box b) {return a.x0<b.x1 && a.x1>b.x0 && a.z0<b.z1 && a.z1>b.z0;}
}

static void append_water_window(const WorldTerrain &t,const IslandBodySnapshot &s,const RiverChunkKey &key,
        const RiverMeshRules &rules,WaterTriangles &triangles,const IslandBodyWaterWindow *window) {
    constexpr double fine=2.;
    const double bank_step=rules.body_lod==0 ? fine : rules.body_lod==1 ? 4. : 16.;
    const double deep_step=rules.body_lod==0 ? 4. : rules.body_lod==1 ? 16. : 32.;
    const double coarse=std::max(16.,deep_step);
    const auto &body=*s.body;
    const double chunk=rules.chunk_m,x0=key.ix*chunk,z0=key.iz*chunk;
    Box bounds{x0,z0,x0+chunk,z0+chunk};
    if (window) bounds={window->west,window->north,window->east,window->south};
    if (!(bounds.x0<bounds.x1 && bounds.z0<bounds.z1) || body.buckets.empty()) return;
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
    struct Corridor {finite_grid::Segment axis;Box box;double radius;};
    struct Channel {finite_grid::Segment line;Box box;double width;};
    std::vector<Channel> channels;
    std::vector<Corridor> corridors;
    for (int code:reaches) {
        const int r=code>>16,i=code&0xffff;
        Box b;
        if (!reach_box(s,r,i,b) || !intersects(b,halo)) continue;
        const auto &st=body.reaches[r].stations;
        const auto &u=st[i],&v=st[i+1];
        // 连续床的洪水可穿过漫滩线，直至 10 m 接坡段回到母床。落水漏斗和
        // 返泉潭还会超出接坡段，洞口相邻段用完整查询半径。这里只筛候选格，
        // 每格是否有水仍由源水面与实床求交决定。
        const auto &reach=body.reaches[r];
        const auto adjacent=[i](int station){return station==i || station==i+1;};
        const bool portal=body.subsurface_network && reach.into_cavity>=0 &&
            (adjacent(reach.sink_station) || adjacent(reach.spring_station));
        const double shoulder=body.solution_bed && s.water.reach_dam_influence.empty() ? 10. : 0.;
        const double radius=bank_step+(portal ? reach_water_radius(s,r,i) :
            .5*std::max(u.w_fp_m,v.w_fp_m)+shoulder+reach_overbank_extra(s,r,i));
        corridors.push_back({{{u.x,u.z},{v.x,v.z}},b,radius});
        const auto &width=s.water.reach_wet_width_m[r];
        const double wet_width=std::min(width[i],width[i+1]);
        if (wet_width>=2.*bank_step) continue;
        // 窄槽在急弯处按轴线转角细分，包围盒仍取完整湿宽。
        const double arc=v.s_m-u.s_m;
        const double bend=std::hypot(v.tx-u.tx,v.tz-u.tz);
        const double gap=std::clamp(std::sqrt(.32*arc/std::max(bend,1.e-9)),1.,fine);
        const int count=std::max(1,int(std::ceil(arc/gap)));
        auto a=isl::sample_river_axis(body.reaches[r],u.s_m);
        for (int j=1;j<=count;++j) {
            const auto d=isl::sample_river_axis(body.reaches[r],u.s_m+(v.s_m-u.s_m)*j/count);
            channels.push_back({{{a.x,a.z},{d.x,d.z}},{std::min(a.x,d.x),std::min(a.z,d.z),
                std::max(a.x,d.x),std::max(a.z,d.z)},wet_width});
            a=d;
        }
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
    // 同一子窗的岸线二分样点同生共灭。分批分配，避免每个干湿交点都争用进程堆。
    // 整块串行路径仍用普通分配器，避免为最坏情形常驻一整块的临时空间。
    std::pmr::monotonic_buffer_resource arena;
    std::pmr::memory_resource *storage=window ? &arena : std::pmr::new_delete_resource();
    std::pmr::unordered_map<std::pair<double,double>,WaterSample,PointHash> sampled(storage);
    sampled.reserve(window && bounds.x1-bounds.x0<=16. && bounds.z1-bounds.z0<=16. ? 96 : 1024);
    auto get=[&](double x,double z)->WaterSample& {
        const auto p=sampled.try_emplace({x,z});
        auto &out=p.first->second;
        if (!p.second) return out;
        out.v.x=x; out.v.z=z;
        if (!land(x,z)) return out;
        const auto surface=body.sample_hydraulic_surface(x,z);
        out.v.island=s.island;
        out.v.station=surface.reach_s_m;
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
        if (out.v.lake<0) out.v.current=sample_current(s,surface,reading,&out.v);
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
            out.gx=out.gz=0.;out.blend=1.;
            out.current=out.lake<0 && reading.has_source ? sample_current(s,surface,reading,&out) : IslandBodyCurrent{};
        } else if (point.has_source) out.depth-=edit;
        return out;
    };
    auto wet_face=[&](const WaterVertex &a,const WaterVertex &b,const WaterVertex &c,double edit=0.,bool refine=false) {
        if (a.depth<=0. && b.depth<=0. && c.depth<=0.) return;
        auto within=[&](const WaterVertex &p){
            return p.x>=bounds.x0 && p.x<=bounds.x1 && p.z>=bounds.z0 && p.z<=bounds.z1;
        };
        if (a.depth>0. && b.depth>0. && c.depth>0. && within(a) && within(b) && within(c)) {
            emit_water_triangle({a,b,c},x0,z0,triangles);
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
                inside.stage=inside.bed;inside.depth=0.;
                poly.v[poly.n++]=inside;
            } else {
                if (std::pair<double,double>{w.x,w.z}<std::pair<double,double>{u.x,u.z}) std::swap(u,w);
                // 窄河口的槽壁可在一格内急变。细网格共边在实床带符号水深上定位零点。
                if (refine && std::abs(u.depth-w.depth)>.25) {
                    for (int k=0;k<12;++k) {
                        // 连通场屏障一侧可能直接落到无源哨兵，继续二分到毫米级，
                        // 避免把近岸交点压回同一个 float 顶点。
                        if (k>=5 && std::min(std::abs(u.depth),std::abs(w.depth))>.001*std::abs(u.depth-w.depth)) break;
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
                // 水位和床面在渲染精度下已相等时，共边两侧都取同一干端。
                // 否则两条极短裁切边可能只有一条在转 float 后坍缩，留下悬边。
                const bool contact=dry.depth!=-25. && float(dry.bed)==float(dry.stage);
                auto p=contact ? dry : lerp_water(u,w,du/(du-dw));
                p.island=wet.island;
                p.lake=wet.lake;
                p.current.reach=wet.current.reach;
                p.station=wet.station;
                if (lake_edge) {
                    p.lake=wet.lake;p.blend=1.;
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
            emit_water_triangle({poly.v[0],poly.v[k],poly.v[k+1]},x0,z0,triangles);
    };
    auto edited_quad=[&](double x,double z) {
        if (!edits || !edits->near_edits(x+1.,z+1.,2.)) return false;
        for (double j:{.5,1.5}) for (double i:{.5,1.5}) if (edits->delta_at(x+i,z+j)!=0.) return true;
        return false;
    };
    // 细化范围由当刻实测湿宽和弯曲深泓决定。向外多留一格，使相邻
    // 叶格最多差一级；共边只插中点，避免深泓擦过格角时切出针尖面。
    const auto channel_split=[&](double x,double z,double span) {
        if (span==fine && edited_quad(x,z)) return true;
        if (span<=.125) return false;
        const finite_grid::Bounds b{x-span,z-span,x+2.*span,z+2.*span};
        for (const auto &feature:channels) {
            if (feature.width>=2.*span || feature.box.x0>b.east || feature.box.x1<b.west ||
                    feature.box.z0>b.south || feature.box.z1<b.north) continue;
            auto line=feature.line;
            if (finite_grid::clip(line,b)) return true;
        }
        return false;
    };
    const auto render_quad=[&](double x,double z,double span,double edit,bool north,bool east,bool south,bool west) {
        const auto at=[&](double px,double pz){return value(get(px,pz),edit);};
        const auto a=at(x,z),b=at(x+span,z),c=at(x+span,z+span),d=at(x,z+span);
        // 洪水时登记湿宽会超过两格，但弯道两侧的实床仍可能同时露出。
        // 固定对角至少一端露出时用格心实测水头裁切，保留斜穿格心的窄水路。
        // 只改格内拓扑，邻格共边仍由同一对端点裁出。
        const bool through=body.alluvial_banks && (b.depth<=0. || d.depth<=0.) &&
                (a.depth>0. || b.depth>0. || c.depth>0. || d.depth>0.) && at(x+span*.5,z+span*.5).depth>0.;
        // 干湿跨边按同一对端点插入实测中点，两侧网格独立构造也得到同一交点。
        // 已经半分的边由邻居使用相同子段，改单元内三角形不移动实水或碰撞。
        if (body.alluvial_banks && span==fine) {
            north|=(a.depth>0.)!=(b.depth>0.);
            east|=(b.depth>0.)!=(c.depth>0.);
            south|=(c.depth>0.)!=(d.depth>0.);
            west|=(d.depth>0.)!=(a.depth>0.);
        }
        if (!through && !north && !east && !south && !west) {
            wet_face(a,b,d,edit,true);wet_face(b,c,d,edit,true);
            return;
        }
        const auto center=at(x+span*.5,z+span*.5);
        const auto side=[&](const WaterVertex &u,const WaterVertex &v,bool divided) {
            if (!divided) {wet_face(u,v,center,edit,true);return;}
            const auto mid=at(.5*(u.x+v.x),.5*(u.z+v.z));
            wet_face(u,mid,center,edit,true);wet_face(mid,v,center,edit,true);
        };
        side(a,b,north);side(b,c,east);side(c,d,south);side(d,a,west);
    };
    struct CoarseCell {bool basin=false,deep=false,empty=false;};
    std::pmr::map<std::tuple<double,double,double>,CoarseCell> cells(storage);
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
            if (i==0) {lake_id=v.lake;stage=v.stage;}
            deep&=lake_id>=0 && v.lake==lake_id && v.depth>=.45 &&
                p.coast>=20. && std::abs(v.stage-stage)<1e-8;
            empty&=v.depth<=0.;
        }
        // 所有档位的外圈都落到同一 2 m 格。跨块的窄沟和改地仍按原规则继续细分。
        const double edge=std::min({x-x0,z-z0,x0+chunk-x-span,z0+chunk-z-span});
        cell.deep=deep && edge>=span;
        cell.empty=empty;
        return cell;
    };
    const auto split=[&](double x,double z,double span) {
        if (span<=fine) return channel_split(x,z,span);
        const double edge=std::min({x-x0,z-z0,x0+chunk-x-span,z0+chunk-z-span});
        if (edge<span || (edits && edits->near_edits(x+span*.5,z+span*.5,span*1.5))) return true;
        if (span>bank_step) {
            if (!classify(x,z,span).deep) return true;
            if (span>2.*bank_step) {
                for (int j=-1;j<=1;++j) for (int i=-1;i<=1;++i)
                    if (!classify(x+i*span,z+j*span,span).deep) return true;
            }
            return false;
        }
        return channel_split(x,z,span);
    };
    const auto subdivide=[&](auto &&self,double x,double z,double span)->void {
        const double half=span*.5;
        if (split(x,z,span)) {
            self(self,x,z,half);self(self,x+half,z,half);
            self(self,x,z+half,half);self(self,x+half,z+half,half);
            return;
        }
        const double edit=edits && span<=1. ? edits->delta_at(x+half,z+half) : 0.;
        render_quad(x,z,span,edit,split(x,z-span,span),split(x+span,z,span),split(x,z+span,span),split(x-span,z,span));
    };
    auto render_fine=[&](double a,double b,bool basin) {
        const Box box{a,b,a+fine,b+fine};
        if (basin || edited_quad(a,b) ||
                std::any_of(corridors.begin(),corridors.end(),[&](const auto &c){return corridor_hits(c,box);}))
            subdivide(subdivide,a,b,fine);
    };
    auto descend=[&](auto &&self,double x,double z,double span,bool basin)->void {
        const Box box{x,z,x+span,z+span};
        if (!intersects(box,bounds)) return;
        if (span==2.) {render_fine(x,z,basin);return;}
        const auto &c=classify(x,z,span);
        if (c.empty) {
            // 五点全干仍可能漏掉从邻格横穿共边的一截浅湾。
            bool dry=true;
            for (double k=fine;k<span && dry;k+=fine)
                dry=get(x+k,z).v.depth<=0. && get(x+k,z+span).v.depth<=0. &&
                    get(x,z+k).v.depth<=0. && get(x+span,z+k).v.depth<=0.;
            if (dry) return;
        }
        if (rules.body_lod>0 && span<=deep_step) {
            if (c.basin || (edits && edits->near_edits(x+span*.5,z+span*.5,span)) ||
                    std::any_of(corridors.begin(),corridors.end(),[&](const auto &r){return corridor_hits(r,box);}))
                subdivide(subdivide,x,z,span);
            return;
        }
        if (c.deep && span==4.) {
            render_quad(x,z,span,0.,!classify(x,z-span,span).deep,!classify(x+span,z,span).deep,
                !classify(x,z+span,span).deep,!classify(x-span,z,span).deep);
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
    // 预留物理和主线程的并发余量。任务父线程也会下场采样，不能将逻辑核都算给子窗。
    batch->pool.start(std::clamp(int(threads*3/8),2,12),true);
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

void bake_island_body_rows(int rows,const std::function<void(int,int)> &sample,bool contact) {
    const std::shared_lock<std::shared_mutex> worker_lease(water_mesh_lifecycle);
    if (!water_mesh_workers || rows<16) {sample(0,rows);return;}
    auto &batch=*water_mesh_workers;
    const int count=(rows+7)/8;
    const uint64_t first=JobPool::key(JobKind::TILE,batch.next.fetch_add(count));
    WaterMeshJobs pending(batch.pool,first,first+count);
    struct Rows : JobResult {std::exception_ptr error;};
    for (int j=0;j<count;++j) {
        // 碰撞圆优先。整块渲染补齐可让出队列给近水的干湿交点，避免落地后两轮地面都插队。
        if (!batch.pool.submit(first+j,contact ? -1. : 1.,[&sample,rows,j] {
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

static void collect_water_triangles(const WorldTerrain &t,const IslandBodySnapshot &s,const RiverChunkKey &key,
        const RiverMeshRules &rules,WaterTriangles &triangles,const IslandBodyWaterWindow *window,bool landing,bool remainder) {
    if (rules.obsolete()) return;
    const auto serial=[&] {
        if (!remainder) {
            append_water_window(t,s,key,rules,triangles,window);
            return;
        }
        const double x=key.ix*rules.chunk_m,z=key.iz*rules.chunk_m,east=x+rules.chunk_m,south=z+rules.chunk_m;
        const IslandBodyWaterWindow strips[]={
            {x,z,east,window->north},{x,window->south,east,south},
            {x,window->north,window->west,window->south},{window->east,window->north,east,window->south}
        };
        for (const auto &strip:strips) append_water_window(t,s,key,rules,triangles,&strip);
    };
    if ((window && !landing) || !rules.parallel_body_bake || rules.chunk_m!=512. || std::thread::hardware_concurrency()<6) {
        serial();
        return;
    }
    const auto edits=t.get_edits();
    if (!std::binary_search(s.water_chunks.begin(),s.water_chunks.end(),key,
            [](const auto &a,const auto &b){return a.packed()<b.packed();}) &&
            (!edits || !edits->near_edits(key.ix*512.+256.,key.iz*512.+256.,256.))) return;
    // 子窗沿 16 m 湖面格对齐。各自做相同的精确裁剪，然后按固定顺序合并；
    // 流式工人默认只做单窗，避免几百个后台块同时铺开子任务。
    struct WaterPiece : JobResult {
        WaterTriangles triangles;
        std::exception_ptr error;
    };
    const std::shared_lock<std::shared_mutex> worker_lease(water_mesh_lifecycle);
    if (!water_mesh_workers) {
        serial();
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
        // 首批区域已对齐 64 m。子窗内的采样、共边和二分与整块采用完全相同的路径。
        if (landing && (x<window->west || z<window->north || x>=window->east || z>=window->south)!=remainder) {
            active[j*stripes+i]=false;
            continue;
        }
        const IslandBodyWaterWindow b{x,z,x+side,z+side};
        const bool submitted=batch.pool.submit(first_key+stripes*j+i,0.,[&t,&s,key,rules,b] {
            std::unique_ptr<WaterPiece> result(new (std::nothrow) WaterPiece());
            if (!result) return result;
            if (rules.obsolete()) return result;
            try {
                append_water_window(t,s,key,rules,result->triangles,&b);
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
        // pending 析构时仅撤当前批次的待机项，并等待借用 t、s 的子窗退出。
        if (rules.obsolete()) return;
        auto out=batch.pool.run_now(first_key+i);
        if (!out) {
            missing_result=true;
            continue;
        }
        auto &result=*static_cast<WaterPiece *>(out.get());
        if (!error) error=result.error;
        if (error || missing_result) continue;
        auto &piece=result.triangles;
        if (triangles.empty()) triangles=std::move(piece);
        else triangles.insert(triangles.end(),piece.begin(),piece.end());
    }
    pending.finish();
    if (error) std::rethrow_exception(error);
    if (missing_result) throw std::runtime_error("缺少岛体水面生成结果");
}

namespace {
struct PositionHash {
    size_t operator()(const std::array<float,6> &p) const {
        size_t h=0;
        for (float v:p) h^=std::hash<float>{}(v)+0x9e3779b9u+(h<<6)+(h>>2);
        return h;
    }
};

// 分块内只存一份顶点。正水深顶点组成连通分量，恰好接触的两条岸线不传水。
// 每棵树以最深顶点为根，窗口合并前不按 8 cm 删除任何浅缘面。
struct WaterIndex {
    std::unordered_map<std::array<float,6>,int32_t,PositionHash> ids;
    std::vector<int32_t> parent;
    std::vector<IslandWaterVertex> vertices;
    std::vector<int32_t> faces;

    int32_t root(int32_t i) {
        while (parent[i]!=i) {
            parent[i]=parent[parent[i]];
            i=parent[i];
        }
        return i;
    }
    int32_t insert(const IslandWaterVertex &v) {
        const auto entry=ids.try_emplace(std::array<float,6>{v.x,v.y,v.z,
                float(v.island),float(v.lake),float(v.reach)},int32_t(vertices.size()));
        if (entry.second) {
            vertices.push_back(v);
            parent.push_back(entry.first->second);
        }
        return entry.first->second;
    }
    void add(int32_t a,int32_t b,int32_t c,bool draw=true) {
        int32_t peak=-1;
        for (int32_t v:{a,b,c}) if (vertices[v].depth>0.f) {
            int32_t i=root(v);
            if (peak>=0) {
                if (vertices[peak].depth>vertices[i].depth) std::swap(peak,i);
                parent[peak]=i;
            }
            peak=i;
        }
        if (draw && peak>=0) {
            faces.push_back(a);faces.push_back(b);faces.push_back(c);
        }
    }
    void append(const WaterTriangles &triangles,bool draw=true) {
        for (size_t j=0;j<triangles.size();j+=3) {
            const auto a=insert(triangles[j]),b=insert(triangles[j+1]),c=insert(triangles[j+2]);
            add(a,b,c,draw);
        }
    }
    // 编辑窗对齐 4 m 网格，无三角形横穿窗边，重映射保留区并和新窗共用边界索引。
    void retain(const IslandBodyWaterMesh &old,const Box &box) {
        std::vector<int32_t> remap(old.vertices.size(),-1);
        for (size_t j=0;j<old.indices.size();j+=3) {
            const auto a=old.indices[j],b=old.indices[j+1],c=old.indices[j+2];
            const auto &p=old.vertices[a],&q=old.vertices[b],&r=old.vertices[c];
            const double x=(double(p.x)+q.x+r.x)/3.,z=(double(p.z)+q.z+r.z)/3.;
            if (x>=box.x0 && x<box.x1 && z>=box.z0 && z<box.z1) continue;
            for (auto v:{a,b,c}) if (remap[v]<0) remap[v]=insert(old.vertices[v]);
            add(remap[a],remap[b],remap[c]);
        }
    }
    bool deep(int32_t i) {return vertices[root(i)].depth>=float(ISLAND_BODY_WET_DEPTH_M);}
    IslandBodyWaterMesh finish() {
        IslandBodyWaterMesh mesh;
        mesh.vertices.reserve(vertices.size());
        mesh.indices.reserve(faces.size());
        std::vector<int32_t> remap(vertices.size(),-1);
        for (size_t j=0;j<faces.size();j+=3) {
            if (!deep(faces[j]) && !deep(faces[j+1]) && !deep(faces[j+2])) continue;
            for (size_t i=j;i<j+3;++i) {
                const auto v=faces[i];
                if (remap[v]<0) {
                    remap[v]=int32_t(mesh.vertices.size());
                    mesh.vertices.push_back(vertices[v]);
                }
                mesh.indices.push_back(remap[v]);
            }
        }
        return mesh;
    }
};
}

IslandBodyWaterMesh build_island_body_water_mesh(const WorldTerrain &t,const IslandBodySources &sources,
        const RiverChunkKey &key,const RiverMeshRules &rules,const IslandBodyWaterMesh *retained,
        const IslandBodyWaterWindow *dirty,IslandBodyWaterPass *landing) {
    const double chunk=rules.chunk_m,x0=key.ix*chunk,z0=key.iz*chunk;
    IslandBodyWaterWindow window{};
    const bool patch=rules.body_lod==0 && retained && dirty;
    if (patch) {
        window={std::max(x0,4.*std::floor(dirty->west/4.)),std::max(z0,4.*std::floor(dirty->north/4.)),
            std::min(x0+chunk,4.*std::ceil(dirty->east/4.)),std::min(z0+chunk,4.*std::ceil(dirty->south/4.))};
    }
    const bool staged=landing && !patch && rules.body_lod==0 && chunk==512.;
    const bool first=staged && !landing->sampled;
    WaterTriangles triangles;
    if (staged) {
        const auto &area=landing->area;
        window={std::max(x0,64.*std::floor(area.west/64.)),std::max(z0,64.*std::floor(area.north/64.)),
                std::min(x0+chunk,64.*std::ceil(area.east/64.)),std::min(z0+chunk,64.*std::ceil(area.south/64.))};
        if (window.west>=window.east || window.north>=window.south) return {};
        if (!first) triangles=std::move(landing->interior);
    }
    for (const auto &entry:sources)
        collect_water_triangles(t,*entry.second,key,rules,triangles,(patch || staged) ? &window : nullptr,staged,staged && !first);
    if (rules.obsolete()) return {};
    WaterIndex index;
    const size_t estimate=triangles.size()/4+(patch ? retained->vertices.size() : 0);
    index.ids.reserve(estimate);index.vertices.reserve(estimate);index.parent.reserve(estimate);
    index.faces.reserve(triangles.size()+(patch ? retained->indices.size() : 0));
    if (patch) index.retain(*retained,{window.west-x0,window.north-z0,window.east-x0,window.south-z0});
    index.append(triangles);
    // 只转移本块内部的原始面，下面用于判定连通性的外围面不进入下一批。
    if (first) {
        landing->interior=std::move(triangles);
        landing->sampled=true;
    }

    // 分块边界不是岸。仅对整段都浅于 8 cm 的跨界水域，沿正水深共边
    // 追查相邻格，直至找到深水或触岸。外侧三角形只参与判定，不重复绘制。
    std::set<std::pair<int,int>> visited;
    // 近水的临时外边也要追踪浅水连通域，跨出首批区域的外部面只参与判定。
    const double west=first ? window.west-x0 : 0., north=first ? window.north-z0 : 0.;
    const double east=first ? window.east-x0 : chunk, south=first ? window.south-z0 : chunk;
    const size_t interior=index.vertices.size();
    std::vector<int32_t> frontier;
    for (int32_t i=0;size_t(i)<interior;++i) {
        const auto &v=index.vertices[i];
        if (v.depth>0.f && !index.deep(i) && (v.x==west || v.x==east || v.z==north || v.z==south))
            frontier.push_back(i);
    }
    for (size_t k=0;k<frontier.size();++k) {
        const auto id=frontier[k];
        const auto v=index.vertices[id];
        for (int j=int(std::ceil(v.z/4.))-1;j<=int(std::floor(v.z/4.));++j)
            for (int i=int(std::ceil(v.x/4.))-1;i<=int(std::floor(v.x/4.));++i) {
                if (index.deep(id) || (i*4>=west && j*4>=north && i*4<east && j*4<south) || !visited.emplace(i,j).second) continue;
                const double a=x0+4.*i,b=z0+4.*j;
                const IslandBodyWaterWindow halo{a,b,a+4.,b+4.};
                triangles.clear();
                for (const auto &entry:sources) append_water_window(t,*entry.second,key,rules,triangles,&halo);
                const size_t begin=index.vertices.size();
                index.append(triangles,false);
                for (int32_t n=int32_t(begin);size_t(n)<index.vertices.size();++n)
                    if (index.vertices[n].depth>0.f && index.root(n)==index.root(id)) frontier.push_back(n);
            }
    }
    return index.finish();
}
