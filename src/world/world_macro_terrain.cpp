#include "world.h"
#include "terrain/macro_geology.h"
#include "terrain/island_body_view.h"
#include "terrain/dynamic_water_runtime.h"

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <chrono>
#include <cstring>

using namespace godot;

namespace {
MacroTerrainIdentity identity(const String &dir,const IslandBodySnapshot &snapshot) {
    const auto &b=*snapshot.body;
    const auto file=dir.path_join("watershed").path_join(String("island-")+itos(b.island_id)+".zib");
    return {b.seed,b.node_id,b.island_id,FileAccess::get_sha256(file).utf8().get_data()};
}
} // namespace

int GroupWorld::macro_target(double x,double z) const {
    if (!loaded || loading || !std::isfinite(x) || !std::isfinite(z) ||
        x<grid.min_x() || x>=grid.max_x() || z<grid.min_z() || z>=grid.max_z()) return -1;
    return grid.island[grid.nearest_cell(x,z)];
}

int GroupWorld::macro_selected() const {
    if (macro_island>=0) return macro_island;
    if (dynamic_island>=0) return dynamic_island;
    const auto all=terrain.island_body_sources();
    return all && all->size()==1 ? all->begin()->first : macro_target(focus.x,focus.z);
}

bool GroupWorld::macro_change(int id,MacroBounds box,
        const std::function<MacroTerrainEdits(const IslandBodySnapshot &,const MacroTerrainEdits &)> &change,
        bool whole) {
    const auto start=std::chrono::steady_clock::now();
    const auto ib=terrain.get_island_body_at(id);
    macro_error=String();
    if (!ib || !loaded || loading || dynamic_candidate) {
        macro_error=String(U"等待岛体或水情加载完成");
        return false;
    }
    MacroImpact impact;
    std::shared_ptr<const MacroTerrainEdits> edits;
    try {
        const MacroTerrainEdits blank;
        const auto &old=ib->macro ? *ib->macro : blank;
        edits=std::make_shared<const MacroTerrainEdits>(change(*ib,old));
        if (!macro_error.is_empty()) return false;
        macro_island=id;
        if (old.revision()==edits->revision() && old.fingerprint()==edits->fingerprint()) return true;
        impact=MacroGeology::affected(*ib->body,old,whole?old.bounds():box,layout);
        auto after=MacroGeology::affected(*ib->body,*edits,whole?edits->bounds():box,layout);
        impact.leaves.merge(after.leaves);
        impact.water_tiles.merge(after.water_tiles);
    } catch (...) {
        macro_error=String(U"无效的切削参数、区域或源岛身份");
        return false;
    }
    if (dynamic_water && id==dynamic_island) {
        const auto frame=dynamic_water->replace_bed(edits,impact.water_tiles,dynamic_frame);
        if (!frame) {
            macro_error=String::utf8(dynamic_water->last_work_error().c_str());
            if (macro_error.is_empty()) macro_error=String(U"水床切换未完成");
            return false;
        }
        dynamic_frame=frame;
    }
    terrain.set_macro_edits(id,edits);
    bind_macro_water(id,edits);
    refresh_macro_tiles(impact);
    if (dynamic_water && id==dynamic_island) refresh_dynamic_water_view(*dynamic_water->works());
    macro_rebuild_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    return true;
}

bool GroupWorld::macro_cut_bowl(double x,double z,double r,double d) {
    return macro_change(macro_target(x,z),{x-r,z-r,x+r,z+r},[&](const auto &ib,const auto &old) {
        return old.cut_bowl(*ib.body,x,z,r,d);
    });
}

bool GroupWorld::macro_cut_top(double w,double n,double e,double s,double y) {
    return macro_change(macro_target((w+e)*.5,(n+s)*.5),{w,n,e,s},[&](const auto &ib,const auto &old) {
        return old.cut_top(*ib.body,{w,n,e,s},y);
    });
}

bool GroupWorld::macro_raise_bottom(double w,double n,double e,double s,double y) {
    return macro_change(macro_target((w+e)*.5,(n+s)*.5),{w,n,e,s},[&](const auto &ib,const auto &old) {
        return old.raise_bottom(*ib.body,{w,n,e,s},y);
    });
}

bool GroupWorld::macro_punch(double w,double n,double e,double s) {
    return macro_change(macro_target((w+e)*.5,(n+s)*.5),{w,n,e,s},[&](const auto &ib,const auto &old) {
        return old.punch(*ib.body,{w,n,e,s});
    });
}

bool GroupWorld::macro_clear_box(double w,double n,double e,double s) {
    return macro_change(macro_target((w+e)*.5,(n+s)*.5),{w,n,e,s},[&](const auto &,const auto &old) {
        return old.cleared({w,n,e,s});
    });
}

bool GroupWorld::macro_clear_all() {
    return macro_change(macro_selected(),{},[](const auto &,const auto &old) {return old.cleared();},true);
}

Dictionary GroupWorld::get_macro_terrain_stats() const {
    const auto id=macro_selected();
    const auto ib=terrain.get_island_body_at(id);
    const MacroTerrainEdits blank;
    const auto &edits=ib && ib->macro ? *ib->macro : blank;
    const auto box=edits.bounds();
    Dictionary stats;
    stats["island"]=id;
    stats["revision"]=int64_t(edits.revision());
    stats["chunk_count"]=int64_t(edits.chunk_count());
    stats["page_bytes"]=int64_t(edits.page_bytes());
    stats["bounds"]=Vector4(box.west,box.north,box.east,box.south);
    stats["last_rebuild_ms"]=macro_rebuild_ms;
    stats["last_error"]=macro_error;
    PackedInt32Array ids;
    if (ib && !edits.empty()) {
        const auto impact=MacroGeology::affected(*ib->body,edits,box,layout);
        for (int c:impact.cavity_ids) ids.push_back(c);
        stats["leaf_count"]=int64_t(impact.leaves.size());
        stats["water_tile_count"]=int64_t(impact.water_tiles.size());
    }
    stats["exposed_cavities"]=ids;
    return stats;
}

bool GroupWorld::save_macro_terrain_file(const String &path) {
    const auto ib=terrain.get_island_body_at(macro_selected());
    macro_error=String(U"无法保存改地存档");
    if (!ib || path.is_empty()) return false;
    const MacroTerrainEdits blank;
    const auto &edits=ib->macro ? *ib->macro : blank;
    const auto expected=identity(data_dir,*ib);
    if (expected.zib_sha256.size()!=64) return false;
    const auto raw=edits.encode(expected);
    PackedByteArray payload;
    payload.resize(int64_t(raw.size()));
    std::memcpy(payload.ptrw(),raw.data(),raw.size());
    const auto tmp=path+String(".tmp");
    auto f=FileAccess::open(tmp,FileAccess::WRITE);
    if (f.is_null() || !f->store_buffer(payload)) return false;
    f->close();
    if (FileAccess::get_file_as_bytes(tmp)!=payload || DirAccess::rename_absolute(tmp,path)!=OK) return false;
    macro_error=String();
    return true;
}

bool GroupWorld::load_macro_terrain_file(const String &path) {
    macro_error=String(U"改地文件缺失或长度异常");
    auto file=FileAccess::open(path,FileAccess::READ);
    if (file.is_null() || file->get_length()<116 || file->get_length()>(384ull<<20)) return false;
    const auto raw=file->get_buffer(file->get_length());
    if (raw.size()<116) return false;
    // 只用档头岛号定位候选源。完整身份、CRC、所有记录都由核心在替换前校验。
    const auto id=raw.decode_s32(24);
    return macro_change(id,{},[&](const auto &ib,const auto &) {
        MacroTerrainEdits edits;
        std::string error;
        if (!MacroTerrainEdits::decode({reinterpret_cast<const char*>(raw.ptr()),size_t(raw.size())},
                                      identity(data_dir,ib),edits,error)) macro_error=String::utf8(error.c_str());
        return edits;
    },true);
}
