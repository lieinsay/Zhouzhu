#include "watershed_archive.h"

#include "support/inflate.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>
#include <zlib.h>

namespace isl = skyisle::island;
namespace gen_export {
namespace {

uint32_t count32(size_t count) {
    if (count > std::numeric_limits<uint32_t>::max()) throw std::length_error("流域数据超过单岛文件上限");
    return uint32_t(count);
}
template<class T> void put(std::string &bytes, T value) {
    bytes.append(reinterpret_cast<const char *>(&value), sizeof(value));
}
void put_series(std::string &bytes, const std::vector<double> &values) {
    put(bytes, count32(values.size()));
    if (!values.empty()) bytes.append(reinterpret_cast<const char *>(values.data()), values.size() * sizeof(double));
}

template<class UInt>
void predict_words(uint8_t *data,size_t count,size_t stride,bool restore) {
    UInt previous;
    std::memcpy(&previous,data,sizeof(previous));
    for(size_t i=1;i<count;++i) {
        auto* field=data+i*stride;
        UInt value;
        std::memcpy(&value,field,sizeof(value));
        if(restore) {
            const UInt difference=(value>>1) ^ (UInt(0)-(value&UInt(1)));
            value=previous+difference;
            previous=value;
        }else{
            const UInt difference=value-previous;
            previous=value;
            value=(difference<<1) ^ (UInt(0)-(difference>>(std::numeric_limits<UInt>::digits-1)));
        }
        std::memcpy(field,&value,sizeof(value));
    }
}

void predict_bed_block(uint8_t *data,size_t length,size_t width,bool restore) {
    if(width==4){predict_words<uint32_t>(data,length,width,restore);return;}
    const size_t doubles=width/8;
    for(size_t i=0;i<doubles;++i)predict_words<uint64_t>(data+8*i,length,width,restore);
    if(width%8)predict_words<uint32_t>(data+8*doubles,length,width,restore);
}

// ZWB2 retains all original fields. Adjacent records contribute the same
// byte lane to a deflate block; counts stay in place to delimit each array.
// ZWB3 predicts the unsigned bit patterns before the same byte shuffle.
void reorder_bed(uint8_t *data,size_t size,bool restore,bool predict=false) {
    size_t at=2*sizeof(int32_t)+2*sizeof(double)+1+9*sizeof(double);
    auto count=[&]() {
        if (at>size || size-at<4) throw std::invalid_argument("流域列块的数量被截断");
        uint32_t n;std::memcpy(&n,data+at,4);at+=4;return n;
    };
    std::vector<uint8_t> block;
    auto array=[&](size_t n,size_t width,bool reorder) {
        if (n>(size-at)/width) throw std::invalid_argument("流域列块超出床面文件");
        auto *p=data+at;at+=n*width;
        if (!reorder) return;
        while (n) {
            const size_t length=std::min<size_t>(n,4096);
            block.assign(p,p+length*width);
            if(predict && !restore)predict_bed_block(block.data(),length,width,false);
            for (size_t b=0;b<width;++b) for (size_t i=0;i<length;++i) {
                if (restore) p[i*width+b]=block[b*length+i]; else p[b*length+i]=block[i*width+b];
            }
            if(predict && restore)predict_bed_block(p,length,width,true);
            p+=length*width;n-=length;
        }
    };
    array(count(),8,false);array(count(),8,false);
    array(count(),84,true);array(count(),8,true);
    count(); // Number of fan cells. The variable perimeter records consist entirely of int32 words.
    if ((size-at)%4) throw std::invalid_argument("流域周界列块长度无效");
    array((size-at)/4,4,true);
}

// 文件头独立于压缩体，读 PCK 和读磁盘均可用同一接口。模型资料使用与 terrain.bin 相同的小端约定。
std::string pack(const char *magic, int64_t group, const GenConfig &config, const std::string &raw,int level=Z_BEST_SPEED) {
    if (config.island_sha1.size() != 40) throw std::invalid_argument("流域数据缺少岛群配置散列");
    std::string result(magic, 4);
    put(result, group);
    result += config.island_sha1;
    put(result, count32(raw.size()));
    const size_t header = result.size();
    uLongf compressed = compressBound(uLong(raw.size()));
    result.resize(header + compressed);
    if (compress2(reinterpret_cast<Bytef *>(result.data()+header), &compressed,
            reinterpret_cast<const Bytef *>(raw.data()), uLong(raw.size()), level) != Z_OK)
        throw std::runtime_error("压缩流域数据失败");
    result.resize(header + compressed);
    return result;
}

class Reader {
    std::vector<uint8_t> payload;
    size_t offset = 0;
public:
    Reader(const uint8_t *data, size_t size, const char *magic, int64_t group, const GenConfig &config) {
        constexpr size_t header = 4 + 8 + 40 + 4;
        int64_t source_group;
        uint32_t raw_size;
        if (!data || size < header || std::memcmp(data, magic, 4) || config.island_sha1.size() != 40 ||
                std::memcmp(data+12, config.island_sha1.data(), 40)) throw std::invalid_argument("流域数据头或岛群配置不匹配");
        std::memcpy(&source_group, data+4, sizeof(source_group));
        std::memcpy(&raw_size, data+52, sizeof(raw_size));
        if (source_group != group || !raw_size) throw std::invalid_argument("流域数据的岛群编号或长度无效");
        std::string error;
        if (!zlib_inflate(data+header, size-header, payload, raw_size, error)) throw std::invalid_argument(error);
        const bool predicted=std::memcmp(magic,"ZWB3",4)==0;
        if (predicted || std::memcmp(magic,"ZWB2",4)==0) reorder_bed(payload.data(),payload.size(),true,predicted);
    }
    template<class T> T read() {
        require(1, sizeof(T));
        T value;
        std::memcpy(&value, payload.data()+offset, sizeof(value));
        offset += sizeof(value);
        return value;
    }
    void require(size_t count, size_t stride) const {
        if (count > (payload.size()-offset)/stride) throw std::invalid_argument("流域数据断在记录中间");
    }
    double number() {
        const double value = read<double>();
        if (!std::isfinite(value)) throw std::invalid_argument("流域数据中的物理量无效");
        return value;
    }
    std::vector<double> series() {
        const uint32_t n = read<uint32_t>();
        require(n, sizeof(double));
        std::vector<double> values(n);
        for (double &v : values) v = number();
        return values;
    }
    void finish() const {
        if (offset != payload.size()) throw std::invalid_argument("流域文件尾部有多余数据");
    }
};
}

std::string watershed_bed_bin(const isl::WatershedBed &bed, int64_t group, const GenConfig &config) {
    const auto &mesh = bed.terrain;
    if (mesh.hydraulic || mesh.nodes.empty() || mesh.cells.empty()) throw std::invalid_argument("流域缺少成熟地貌");
    std::string raw;
    put(raw, int32_t(mesh.island));
    put(raw, int32_t(mesh.refinement));
    put(raw, mesh.source_res);
    put(raw, mesh.porosity);
    const auto &s = mesh.strat;
    put(raw, uint8_t(s.on));
    for (double v : {s.t_cap,s.t_sed,s.t_gab,s.bed_lime,s.bed_marl,s.bed_phase,s.exhume,s.scale}) put(raw,v);
    put(raw, bed.forming_config.get("local.seconds_per_year"));
    put_series(raw, bed.forming_config.list("local.forming_flow_factors"));
    put_series(raw, bed.forming_config.list("local.forming_flow_weights"));
    put(raw, count32(mesh.nodes.size()));
    for (const auto &v : mesh.nodes) {
        for (double field : {v.x,v.z,v.rock,v.soil,v.top,v.floor,v.runoff_mm,v.rain_mm,v.pet_mm,v.bfi}) put(raw,field);
        put(raw, int32_t(v.source_cell));
    }
    put_series(raw, bed.solid.direct_alluvium_m);
    put(raw, count32(mesh.cells.size()));
    for (const auto &c : mesh.cells) {
        if (c.triangles.empty() || c.vertices.size()!=c.triangles.size()) throw std::invalid_argument("流域地形缺少单元周界");
        const int center = mesh.triangles.at(c.triangles.front()).a;
        put(raw, int32_t(c.source_cell));
        put(raw, int32_t(center));
        put(raw, count32(c.vertices.size()));
        for (int v : c.vertices) put(raw,int32_t(v));
    }
    if (config.island.get("watershed.predictive_archive",0)!=0) {
        reorder_bed(reinterpret_cast<uint8_t*>(raw.data()),raw.size(),false,true);
        return pack("ZWB3",group,config,raw,6);
    }
    if (config.island.get("watershed.compact_files",0)!=0) {
        reorder_bed(reinterpret_cast<uint8_t*>(raw.data()),raw.size(),false);
        return pack("ZWB2",group,config,raw);
    }
    return pack("ZWB1", group, config, raw);
}

isl::WatershedBed read_watershed_bed(const uint8_t *data, size_t size, int64_t group, int island, const GenConfig &config) {
    const char* magic="ZWB1";
    if(data && size>=4 && std::memcmp(data,"ZWB2",4)==0)magic="ZWB2";
    if(data && size>=4 && std::memcmp(data,"ZWB3",4)==0)magic="ZWB3";
    Reader r(data,size,magic,group,config);
    isl::WatershedBed bed;
    auto &m = bed.terrain;
    m.island = r.read<int32_t>();
    m.refinement = r.read<int32_t>();
    m.source_res = r.number();
    m.porosity = r.number();
    if (m.island != island || island < 0 || !(m.source_res>0 && m.porosity>=0 && m.porosity<1) ||
            m.refinement<1 || m.refinement>64) throw std::invalid_argument("流域岛号或网格尺度无效");
    auto &s = m.strat;
    s.on = r.read<uint8_t>()!=0;
    for (double *v : {&s.t_cap,&s.t_sed,&s.t_gab,&s.bed_lime,&s.bed_marl,&s.bed_phase,&s.exhume,&s.scale}) *v = r.number();
    if (s.on && !(s.scale>0 && s.bed_lime+s.bed_marl>0)) throw std::invalid_argument("流域岩层尺度无效");
    bed.forming_config = config.island;
    bed.forming_config.num["local.seconds_per_year"] = r.number();
    auto &factors = bed.forming_config.vec["local.forming_flow_factors"];
    auto &weights = bed.forming_config.vec["local.forming_flow_weights"];
    factors = r.series();
    weights = r.series();
    if (factors.empty() || factors.size()!=weights.size()) throw std::invalid_argument("流域地貌天气分档无效");
    const uint32_t nodes = r.read<uint32_t>();
    r.require(nodes,10*sizeof(double)+sizeof(int32_t));
    m.nodes.resize(nodes);
    for (auto &v : m.nodes) {
        for (double *field : {&v.x,&v.z,&v.rock,&v.soil,&v.top,&v.floor,&v.runoff_mm,&v.rain_mm,&v.pet_mm,&v.bfi}) *field = r.number();
        v.source_cell = r.read<int32_t>();
        if (v.source_cell<0 || v.soil<0 || v.rock<v.floor-1e-6) throw std::invalid_argument("流域床面岩土柱无效");
    }
    bed.solid.direct_alluvium_m = r.series();
    const auto &alluvium = bed.solid.direct_alluvium_m;
    if (!alluvium.empty() && alluvium.size()!=nodes) throw std::invalid_argument("流域河积物数量不匹配");
    for (size_t i=0;i<alluvium.size();++i)
        if (!(alluvium[i]>=0 && alluvium[i]<=m.nodes[i].soil+1e-7)) throw std::invalid_argument("流域河积物超出松散层");
    const uint32_t cells = r.read<uint32_t>();
    if (!nodes || !cells) throw std::invalid_argument("流域地形单元为空");
    r.require(cells,6*sizeof(int32_t));
    m.cells.resize(cells);
    std::vector<int> centers(cells);
    for (size_t i=0;i<cells;++i) {
        auto &c = m.cells[i];
        c.source_cell = r.read<int32_t>();
        centers[i] = r.read<int32_t>();
        const uint32_t n = r.read<uint32_t>();
        r.require(n,sizeof(int32_t));
        if (c.source_cell<0 || n<3 || n>nodes) throw std::invalid_argument("流域地形单元周界无效");
        c.vertices.resize(n);
        for (int &v : c.vertices) v = r.read<int32_t>();
    }
    r.finish();
    isl::assemble_local_fans(m,centers);
    return bed;
}

std::string watershed_weather_bin(const isl::LocalWaterForcing &weather, int64_t group, const GenConfig &config) {
    std::string raw;
    for (double v : {weather.day_seconds, weather.climate_rain_mm, weather.reference_height_m, weather.lapse_c_km}) put(raw,v);
    put_series(raw,weather.rain_mm);
    put_series(raw,weather.temp_c);
    put_series(raw,weather.reference_temp_c);
    weather.validate_antecedent();
    if (!weather.antecedent_rain_mm.empty()) {
        put_series(raw,weather.antecedent_rain_mm);
        put_series(raw,weather.antecedent_temp_c);
        return pack("ZWW2",group,config,raw);
    }
    return pack("ZWW1",group,config,raw);
}
isl::LocalWaterForcing read_watershed_weather(const uint8_t *data, size_t size, int64_t group, const GenConfig &config) {
    const bool history = data && size >= 4 && std::memcmp(data,"ZWW2",4)==0;
    Reader r(data,size,history ? "ZWW2" : "ZWW1",group,config);
    isl::LocalWaterForcing w;
    w.day_seconds = r.number(); w.climate_rain_mm = r.number(); w.reference_height_m = r.number(); w.lapse_c_km = r.number();
    w.rain_mm = r.series(); w.temp_c = r.series(); w.reference_temp_c = r.series();
    if (history) {
        w.antecedent_rain_mm = r.series();
        w.antecedent_temp_c = r.series();
        if (w.antecedent_rain_mm.empty()) throw std::invalid_argument("水文归档缺少开局前的天气");
        w.validate_antecedent();
    }
    r.finish();
    if (!(w.day_seconds>0 && w.climate_rain_mm>0) || w.rain_mm.empty() || w.rain_mm.size()!=w.temp_c.size() ||
            w.reference_temp_c.empty() || std::any_of(w.rain_mm.begin(),w.rain_mm.end(),[](double v){return v<0;}))
        throw std::invalid_argument("流域逐日天气无效");
    return w;
}

uint32_t watershed_checksum(const uint8_t *data, size_t size) {
    return uint32_t(crc32(0, data, count32(size)));
}

std::string watershed_checkpoint_bin(const isl::WatershedReplay &state, int64_t group, const GenConfig &config,
        uint32_t bed_checksum, uint32_t weather_checksum) {
    const auto &s = state.water;
    if (s.moment_day < 0 || !(s.moment_next_step_seconds > 0) || s.moment_volume.size() != state.terrain.cells.size() ||
            s.moment_stage.size() != s.moment_volume.size() || s.moment_low.size() != s.moment_volume.size() ||
            s.moment_flow.size() != state.terrain.faces.size() || s.finite_pipes.size() != state.passages.size())
        throw std::invalid_argument("流域检查点缺少接受的水力状态");
    std::string raw;
    put(raw, int32_t(state.terrain.island));
    put(raw, bed_checksum); put(raw, weather_checksum);
    put(raw, int32_t(s.moment_day)); put(raw, s.moment_seconds); put(raw, s.moment_next_step_seconds);
    put_series(raw, s.moment_stage); put_series(raw, s.moment_low);
    put_series(raw, s.moment_volume); put_series(raw, s.moment_flow);
    put(raw, count32(s.moment_active.size()));
    for (int id : s.moment_active) put(raw, int32_t(id));
    put(raw, count32(s.finite_pipes.size()));
    for (const auto &p : s.finite_pipes) {
        put(raw, int32_t(p.order_index)); put(raw, int32_t(p.inlet_node)); put(raw, int32_t(p.spring_node));
        put(raw, p.final_m3); put_series(raw, p.final_patch_m3);
    }
    return pack("ZWC1", group, config, raw);
}

void restore_watershed_checkpoint(isl::WatershedReplay &state, const uint8_t *data, size_t size, int64_t group,
        const GenConfig &config, uint32_t bed_checksum, uint32_t weather_checksum) {
    Reader r(data, size, "ZWC1", group, config);
    if (r.read<int32_t>() != state.terrain.island || r.read<uint32_t>() != bed_checksum || r.read<uint32_t>() != weather_checksum)
        throw std::invalid_argument("流域检查点与床面、天气或岛号不匹配");
    isl::LocalWaterResult s;
    s.moment_day = r.read<int32_t>(); s.moment_seconds = r.number(); s.moment_next_step_seconds = r.number();
    s.moment_stage = r.series(); s.moment_low = r.series(); s.moment_volume = r.series(); s.moment_flow = r.series();
    const auto cells = state.terrain.cells.size();
    if (s.moment_day < 0 || s.moment_seconds < 0 || !(s.moment_next_step_seconds > 0) ||
            s.moment_stage.size() != cells || s.moment_low.size() != cells || s.moment_volume.size() != cells ||
            s.moment_flow.size() != state.terrain.faces.size() ||
            std::any_of(s.moment_volume.begin(),s.moment_volume.end(),[](double v){return v<0;}))
        throw std::invalid_argument("流域检查点的时刻或地表库存无效");
    const uint32_t active = r.read<uint32_t>();
    r.require(active,sizeof(int32_t));
    if (active > cells) throw std::invalid_argument("流域活动单元数量无效");
    s.moment_active.resize(active);
    for (int &id : s.moment_active) {
        id = r.read<int32_t>();
        if (id < 0 || size_t(id) >= cells) throw std::invalid_argument("流域活动单元越界");
    }
    const uint32_t pipes = r.read<uint32_t>();
    if (pipes != state.passages.size()) throw std::invalid_argument("流域地下通道数不同");
    s.finite_pipes.resize(pipes);
    for (size_t i=0; i<pipes; ++i) {
        const auto &pipe = state.passages[i];
        auto &p = s.finite_pipes[i];
        p.order_index = r.read<int32_t>(); p.inlet_node = r.read<int32_t>(); p.spring_node = r.read<int32_t>();
        p.final_m3 = r.number(); p.final_patch_m3 = r.series();
        if (p.order_index != int(i) || p.inlet_node != pipe.inlet_node || p.spring_node != pipe.spring_node ||
                p.final_m3 < 0 || std::any_of(p.final_patch_m3.begin(),p.final_patch_m3.end(),[](double v){return v<0;}))
            throw std::invalid_argument("流域检查点地下通道错配");
    }
    r.finish();
    state.water = std::move(s);
}
} // namespace gen_export
