#include "services/ecology_resources/landform_detect.h"

#include <tuple>

namespace zhouzhu::services::ecology {
namespace {

// 旧服务分别持有地形、水文和资源。仅在私有地形副本上临时拼回生成器的 Group，
// 退出作用域就归还各列（含异常路径），不再逐格复制或维护另一套资源算法。
template<class T>
auto hydro_fields(T &v) {
    return std::tie(v.has_hydro, v.year_s, v.slope, v.acc_km2, v.cut_m, v.river, v.stream,
            v.lake, v.floodplain, v.landcover, v.arable, v.recharge_acc, v.route_h, v.recv_i, v.recv_j, v.rivers);
}

template<class T>
auto resource_fields(T &v) {
    return std::tie(v.has_resources, v.zone, v.patch_id, v.occ_lab, v.res_field, v.resource, v.res, v.sec_resources);
}

struct ResourceColumns {
    terrain::TerrainGroup &group;
    NaturalHydroInput &hydro;
    ResourceState &state;

    void exchange() noexcept {
        auto h = hydro_fields(hydro);
        hydro_fields(group).swap(h);
        auto r = resource_fields(state);
        resource_fields(group).swap(r);
    }
    ResourceColumns(terrain::TerrainGroup &g, NaturalHydroInput &h, ResourceState &s)
        : group(g), hydro(h), state(s) {
        exchange();
    }
    ResourceColumns(const ResourceColumns &) = delete;
    ~ResourceColumns() { exchange(); }
};

} // namespace

void build_resources(terrain::TerrainGroup &tg, NaturalHydroInput &hydro, ResourceState &state, const Config &c) {
    // 旧接口的空避让掩膜表示没有需避让的格子。生成器要求完整列。
    ResourceColumns columns(tg, hydro, state);
    if (tg.arable.v.empty()) tg.arable = Mask(tg.H, tg.W, 0);
    skyisle::island::build_resources(tg, c);
}

void detect_landforms(terrain::TerrainGroup &tg, NaturalHydroInput &hydro, ResourceState &state, const Config &c) {
    ResourceColumns columns(tg, hydro, state);
    skyisle::island::detect_landforms(tg, c);
}

} // namespace zhouzhu::services::ecology
