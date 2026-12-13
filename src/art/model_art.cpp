#include "model_art.h"
#include <algorithm>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/base_material3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/os.hpp>
#include "art_surface.h"
#include "art_mesh.h"
#include "curved_material.h"
using namespace godot;
Dictionary model_art::binding(const String &id){
    String source="res://art/model-bindings.json";
    const PackedStringArray args=OS::get_singleton()->get_cmdline_user_args();for(int i=0;i<args.size();++i)if(args[i].begins_with("--model-bindings=")){const String candidate=args[i].trim_prefix("--model-bindings=");if(candidate.begins_with("res://art/")&&candidate.ends_with(".json")&&!candidate.contains("..")&&!candidate.contains("\\"))source=candidate;}
    const Ref<FileAccess> file=FileAccess::open(source,FileAccess::READ);if(file.is_null())return {};
    const Variant parsed=JSON::parse_string(file->get_as_text());if(parsed.get_type()!=Variant::DICTIONARY)return {};
    const Dictionary root=parsed;if(int(root.get("schemaVersion",0))!=1)return {};
    const Variant values=root.get("bindings",Variant());if(values.get_type()!=Variant::DICTIONARY)return {};
    const Variant value=Dictionary(values).get(id,Variant());if(value.get_type()!=Variant::DICTIONARY)return {};
    const Dictionary entry=value;const String path=entry.get("path",String());
    if(!path.begins_with("res://art/models/")||!path.ends_with(".glb")||path.contains("..")||path.contains("\\"))return {};
    return entry;
}
model_art::ActorScenes::ActorScenes() {
    auto *loader = ResourceLoader::get_singleton();
    for (const char *id : ACTORS) {
        const String path = binding(id).get("path", String());
        if (path.is_empty() || std::find(pending.begin(), pending.end(), path) != pending.end()) continue;
        if (loader->exists(path, "PackedScene") && loader->load_threaded_request(path, "PackedScene") == OK)
            pending.push_back(path);
    }
}

void model_art::ActorScenes::poll(bool finish) {
    if (pending.empty()) return;
    auto *loader = ResourceLoader::get_singleton();
    for (auto it = pending.begin(); it != pending.end();) {
        if (!finish && loader->load_threaded_get_status(*it) == ResourceLoader::THREAD_LOAD_IN_PROGRESS) {
            ++it;
            continue;
        }
        const Ref<PackedScene> scene = loader->load_threaded_get(*it);
        if (scene.is_valid()) scenes.push_back(scene);
        it = pending.erase(it);
    }
}

static Node3D *instantiate_model(const String &id, const Dictionary &entry, const Ref<PackedScene> &scene) {
    if (scene.is_null()) return nullptr;
    const String path = entry.get("path", String());
    Node *node=scene->instantiate();if(!node)return nullptr;Node3D *model=Object::cast_to<Node3D>(node);if(!model){memdelete(node);return nullptr;}
    model->set_meta("art_model_id",id);model->set_meta("art_model_version",entry.get("version",String()));model->set_meta("art_model_path",path);
    return model;
}
Node3D *model_art::instantiate(const String &id) {
    const Dictionary entry = binding(id);
    const String path = entry.get("path", String());
    if (path.is_empty() || !ResourceLoader::get_singleton()->exists(path, "PackedScene")) return nullptr;
    return instantiate_model(id, entry, ResourceLoader::get_singleton()->load(path, "PackedScene"));
}

namespace {
Color color_value(const Variant &raw,const Color &fallback){if(raw.get_type()!=Variant::ARRAY)return fallback;const Array a=raw;if(a.size()!=3)return fallback;return Color(a[0],a[1],a[2]);}
Ref<Material> project_surface(const Dictionary &info, const Color &fallback) {
    const String asset = info.get("asset", String());
    return curved_material::surface(color_value(info.get("color", Variant()), fallback),
            float(double(info.get("roughness", .9))), asset, float(double(info.get("metallic", 0.0))));
}

void style(Node *node,SharedLooks &looks,const String &id,const Dictionary &appearance,
        const Dictionary &prepared = Dictionary()){
    if(auto *instance=Object::cast_to<MeshInstance3D>(node)){
        instance->set_visibility_range_end(90);const Ref<Mesh> mesh=instance->get_mesh();
        if(mesh.is_valid())for(int surface=0;surface<mesh->get_surface_count();++surface){const Ref<BaseMaterial3D> original=instance->get_active_material(surface);if(original.is_null())continue;
            const String name=original->get_name();const Dictionary named=appearance.get("projectMaterials",Dictionary());const Variant raw=named.get(name,Variant());
            if (prepared.has(name)) {
                const Ref<Material> ready = prepared[name];
                instance->set_surface_override_material(surface, ready);
                continue;
            }
            const std::string cache=std::string(id.utf8().get_data())+"_"+std::to_string(uint64_t(original->get_instance_id()));
            const Ref<Material> material=looks.imported_material(cache,[&](){
                if (raw.get_type() == Variant::DICTIONARY) return project_surface(raw, original->get_albedo());
                Ref<ShaderMaterial> m;m.instantiate();m->set_shader(ResourceLoader::get_singleton()->load("res://shaders/model_surface.gdshader"));
                const Ref<Texture2D> texture=original->get_texture(BaseMaterial3D::TEXTURE_ALBEDO);m->set_shader_parameter("model_has_texture",texture.is_valid());if(texture.is_valid())m->set_shader_parameter("model_tex",texture);
                const String project=appearance.get("projectMaterial",String());m->set_shader_parameter("model_role",project.is_empty()?5:2);
                m->set_shader_parameter("model_tint",color_value(appearance.get("color",Variant()),Color(.5,.36,.22)));
                if(!project.is_empty())ArtSurface::configure(m,"model_detail",project);
                const Dictionary means=appearance.get("textureMeans",Dictionary());m->set_shader_parameter("model_source_mean",Vector3(color_value(means.get(name,Variant()),Color(.2,.2,.2)).r,color_value(means.get(name,Variant()),Color(.2,.2,.2)).g,color_value(means.get(name,Variant()),Color(.2,.2,.2)).b));
                const Dictionary scales=appearance.get("uvMetresPerUnit",Dictionary());const double metres=double(scales.get(name,1.0));const double tile=double(appearance.get("tileMetres",.5));m->set_shader_parameter("model_uv_repeat",metres/std::max(.01,tile));
                const Ref<Texture2D> normal=original->get_texture(BaseMaterial3D::TEXTURE_NORMAL);m->set_shader_parameter("model_has_normal",normal.is_valid());if(normal.is_valid())m->set_shader_parameter("model_normal",normal);m->set_shader_parameter("model_normal_depth",appearance.get("normalStrength",.18));
                const Ref<Texture2D> orm=original->get_texture(BaseMaterial3D::TEXTURE_ROUGHNESS);m->set_shader_parameter("model_has_orm",orm.is_valid());if(orm.is_valid())m->set_shader_parameter("model_orm",orm);
                m->set_shader_parameter("model_metallic",original->get_metallic());m->set_shader_parameter("model_roughness",appearance.get("roughness",.88));m->set_meta("art_model_id",id);return Ref<Material>(m);
            });instance->set_surface_override_material(surface,material);
        }
    }
    const auto children=node->get_children();for(int i=0;i<children.size();++i)style(Object::cast_to<Node>(children[i]),looks,id,appearance,prepared);
}
}
Node3D *model_art::instantiate_styled(const String &id,SharedLooks &looks){Node3D *node=instantiate(id);if(!node)return nullptr;const Dictionary entry=binding(id);style(node,looks,id,entry.get("appearance",Dictionary()));return node;}
static bool load_furniture(const std::string &kind, SharedLooks &looks, bool wait) {
    auto [it, fresh] = looks.furniture.try_emplace(kind);
    auto &asset = it->second;
    auto *loader = ResourceLoader::get_singleton();
    if (fresh) {
        asset.binding = model_art::binding(String("furniture.") + String::utf8(kind.c_str()));
        const String path = asset.binding.get("path", String());
        if (path.is_empty() || !loader->exists(path, "PackedScene")) return true;
        asset.requested = !wait && loader->load_threaded_request(path, "PackedScene") == OK;
        if (!asset.requested) asset.scene = loader->load(path, "PackedScene");
    }
    if (asset.requested) {
        const String path = asset.binding["path"];
        if (!wait && loader->load_threaded_get_status(path) == ResourceLoader::THREAD_LOAD_IN_PROGRESS) return false;
        asset.scene = loader->load_threaded_get(path);
        asset.requested = false;
    }
    return true;
}

bool model_art::prepare_furniture(const std::string &kind, SharedLooks &looks) {
    if (!load_furniture(kind, looks, false)) return false;
    auto &asset = looks.furniture.at(kind);
    if (asset.scene.is_null() || asset.next_material < 0) return true;
    // 多材质模型首次装配时，逐个准备带纹理的项目材质；每次都回到外层检查帧预算。
    const Dictionary appearance = asset.binding.get("appearance", Dictionary());
    const Dictionary named = appearance.get("projectMaterials", Dictionary());
    const Array names = named.keys();
    while (asset.next_material < names.size()) {
        const String name = names[asset.next_material++];
        const Variant raw = named[name];
        if (raw.get_type() != Variant::DICTIONARY) continue;
        const Dictionary info = raw;
        const Variant color = info.get("color", Variant());
        if (color.get_type() != Variant::ARRAY || Array(color).size() != 3) continue;
        const auto material = project_surface(info, Color());
        if (material.is_valid()) asset.prepared_materials[name] = material;
        return false;
    }
    asset.next_material = -1;
    return true;
}

Node3D *model_art::furniture(const std::string &kind, SharedLooks &looks) {
    load_furniture(kind, looks, true);
    const auto &asset = looks.furniture.at(kind);
    const String id = String("furniture.") + String::utf8(kind.c_str());
    if (Node3D *model = instantiate_model(id, asset.binding, asset.scene)) {
        style(model, looks, id, asset.binding.get("appearance", Dictionary()), asset.prepared_materials);
        return model;
    }
    if(!::furniture::by_id(kind))return nullptr;auto *root=memnew(Node3D);root->set_meta("art_model_id",id);root->set_meta("art_model_fallback",true);
    Furnishing item;item.kind=kind;std::vector<BoxPart> parts;furniture_parts(item,0,0,parts);
    for(const auto &part:parts)if(part.visual){auto *node=memnew(MeshInstance3D);node->set_mesh(art_mesh::shape(part,looks.part_material(part.mat)));root->add_child(node);}
    return root;
}
