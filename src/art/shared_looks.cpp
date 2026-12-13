#include "shared_looks.h"

#include <cmath>
#include <godot_cpp/classes/resource_loader.hpp>
#include "art_surface.h"

#include "construction/building_mesh.h"
#include "curved_material.h"

using namespace godot;

namespace {
constexpr const char *PART_SURFACES[]={"material.stone","material.rammed_earth","material.wood","material.wood","material.wood","material.roof_tiles","material.terracotta","material.hemp","material.straw","material.grain","material.lacquer","material.brick","material.iron","material.leather","material.thatch"};
static_assert(sizeof(PART_SURFACES)/sizeof(PART_SURFACES[0])==size_t(PartMaterial::COUNT));

}

bool SharedLooks::prepare_part(PartMaterial part) {
    if (parts[size_t(part)].is_valid()) return true;
    auto *loader = ResourceLoader::get_singleton();
    if (pending_parts.count(part)) return false;
    Array mean;
    double metres = 0;
    const String path = ArtSurface::texture_path(PART_SURFACES[size_t(part)], mean, metres);
    if (!path.is_empty() && loader->load_threaded_request(path, "Texture2D") == OK) {
        pending_parts.emplace(part, path);
        return false;
    }
    part_material(part);
    return true;
}

void SharedLooks::collect_requests(bool finish) {
    // 正常流送时每次只交接一种材质或家具，避免多个 GLB 同帧就绪时集中接管。
    // 地图退树时仍要收完全部后台请求。
    auto *loader = ResourceLoader::get_singleton();
    for (auto it = pending_parts.begin(); it != pending_parts.end();) {
        if (!finish && loader->load_threaded_get_status(it->second) == ResourceLoader::THREAD_LOAD_IN_PROGRESS) {
            ++it;
            continue;
        }
        const auto texture = loader->load_threaded_get(it->second);
        if (!finish) part_material(it->first); // 保持引用到材质接管
        it = pending_parts.erase(it);
        if (!finish) return;
    }
    for (auto &[kind, asset] : furniture) if (asset.requested) {
        const String path = asset.binding["path"];
        if (!finish && loader->load_threaded_get_status(path) == ResourceLoader::THREAD_LOAD_IN_PROGRESS) continue;
        asset.scene = loader->load_threaded_get(path);
        asset.requested = false;
        if (!finish) return;
    }
}

Ref<Material> SharedLooks::part_material(PartMaterial p_material) {
    Ref<Material> &m = parts[size_t(p_material)];
    if (m.is_null()) {
        float r = 1, g = 1, b = 1, rough = 1;
        part_material_color(p_material, r, g, b, rough);
        m=curved_material::surface(Color(r,g,b),p_material==PartMaterial::LACQUER?.28f:rough,PART_SURFACES[size_t(p_material)],p_material==PartMaterial::METAL?.8f:0.0f);
    }
    return m;
}

Ref<Material> SharedLooks::proxy_material() {
    if (proxy.is_null()) {
        proxy = curved_material::vertex_colored(0.95f); // 顶点色按 sRGB 调的（与细模的材质同色）
    }
    return proxy;
}

Ref<Material> SharedLooks::plain_material(const Color &p_albedo, float p_roughness) {
    const auto q = [](float v) { return uint64_t(std::lround(std::fmin(1.0f, std::fmax(0.0f, v)) * 1023.0f)); };
    const uint64_t key = q(p_albedo.r) | (q(p_albedo.g) << 10) | (q(p_albedo.b) << 20) | (q(p_albedo.a) << 30) | (q(p_roughness) << 40);
    Ref<Material> &m = plain[key];
    if (m.is_null()) {
        m = curved_material::solid(p_albedo, p_roughness);
    }
    return m;
}

Ref<Mesh> SharedLooks::mesh(const std::string &p_key, const std::function<Ref<Mesh>()> &p_make) {
    Ref<Mesh> &m = meshes[p_key];
    if (m.is_null()) {
        m = p_make();
    }
    return m;
}

Ref<Material> SharedLooks::surface_material(const String &p_asset,const Color &p_color,float p_roughness,float p_metallic){
    const std::string key=std::string(p_asset.utf8().get_data())+"_"+std::to_string(int(p_color.r*1000))+"_"+std::to_string(int(p_color.g*1000))+"_"+std::to_string(int(p_color.b*1000))+"_"+std::to_string(int(p_roughness*1000))+"_"+std::to_string(int(p_metallic*1000));
    Ref<Material> &material=surfaces[key];if(material.is_null())material=curved_material::surface(p_color,p_roughness,p_asset,p_metallic);return material;
}
Ref<Material> SharedLooks::imported_material(const std::string &key,const std::function<Ref<Material>()> &make){auto &material=imported_materials[key];if(material.is_null())material=make();return material;}
