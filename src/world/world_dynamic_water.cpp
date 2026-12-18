#include "world.h"
#include "terrain/dynamic_water_mesh.h"
#include "terrain/dynamic_water_runtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/shader.hpp>

using namespace godot;

namespace {
Ref<ArrayMesh> surface(Array &arrays,const std::vector<int32_t> &indices,const Ref<ShaderMaterial> &material,
                       uint64_t format=0) {
    PackedInt32Array packed;
    packed.resize(int64_t(indices.size()));
    std::copy(indices.begin(),indices.end(),packed.ptrw());
    arrays[Mesh::ARRAY_INDEX]=packed;
    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES,arrays,Array(),Dictionary(),BitField<Mesh::ArrayFormat>(format));
    mesh->surface_set_material(0,material);
    AABB box=mesh->get_aabb().grow(5.f);
    box.position.y-=30.f;
    box.size.y+=30.f;
    mesh->set_custom_aabb(box);
    return mesh;
}

Ref<ArrayMesh> water_surface(const swe::DynamicWaterMesh &m,const Ref<ShaderMaterial> &material) {
    if (m.indices.empty()) return {};
    const auto count=int64_t(m.vertices.size());
    PackedVector3Array vertices,normals;
    PackedFloat32Array tangents,water;
    vertices.resize(count);
    normals.resize(count);
    tangents.resize(count*4);
    water.resize(count*4);
    auto *v=vertices.ptrw(), *normal=normals.ptrw();
    auto *t=tangents.ptrw(), *w=water.ptrw();
    for (int64_t i=0;i<count;++i) {
        const auto &p=m.vertices[i];
        v[i]=Vector3(p.x,p.y,p.z);
        normal[i]=Vector3(-p.gx,1.f,-p.gz).normalized();
        const float inv=1.f/std::sqrt(1.f+p.gx*p.gx);
        t[4*i]=inv; t[4*i+1]=p.gx*inv; t[4*i+2]=0.f; t[4*i+3]=1.f;
        // 动态水柱没有静态湖泊归属，材质以真实速度判断平静水域。
        w[4*i]=p.vx; w[4*i+1]=p.vz; w[4*i+2]=0.f; w[4*i+3]=p.depth;
    }
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX]=vertices;
    arrays[Mesh::ARRAY_NORMAL]=normals;
    arrays[Mesh::ARRAY_TANGENT]=tangents;
    arrays[Mesh::ARRAY_CUSTOM0]=water;
    const auto format=uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT)<<Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT;
    return surface(arrays,m.indices,material,format);
}

Ref<ArrayMesh> dam_surface(const swe::DynamicDamMesh &m,const Ref<ShaderMaterial> &material) {
    if (m.indices.empty()) return {};
    PackedVector3Array vertices,normals;
    for (const auto &p:m.vertices) {
        vertices.push_back(Vector3(p.x,p.y,p.z));
        normals.push_back(Vector3(p.nx,p.ny,p.nz));
    }
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX]=vertices;
    arrays[Mesh::ARRAY_NORMAL]=normals;
    return surface(arrays,m.indices,material);
}

void release_view(MeshInstance3D *&node) {
    if (!node) return;
    node->hide();
    if (node->is_inside_tree()) node->get_parent()->remove_child(node);
    node->queue_free();
    node=nullptr;
}

void install_water_mesh(GroupWorld *world,MeshInstance3D *&view,const char *name,const Ref<ArrayMesh> &mesh,
             const Vector3 &origin) {
    if (mesh.is_null()) {
        release_view(view);
        return;
    }
    if (!view) {
        view=memnew(MeshInstance3D);
        view->set_name(name);
        view->set_physics_interpolation_mode(Node::PHYSICS_INTERPOLATION_MODE_OFF);
        view->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
        view->set_position(origin);
        view->set_mesh(mesh);
        world->add_child(view);
    } else {
        view->set_position(origin);
        view->set_mesh(mesh);
    }
}
} // namespace

void GroupWorld::install_waterfalls() {
    const auto &m=waterfalls.mesh;
    if (m.indices.empty()) {
        release_view(waterfall_view);
        waterfall_rid=RID();
        waterfall_visible=false;
        return;
    }
    if (!waterfall_material.is_valid()) {
        Ref<Shader> shader=ResourceLoader::get_singleton()->load("res://shaders/waterfall.gdshader");
        if (shader.is_null()) {ERR_PRINT(String(U"无法加载岛缘瀑布着色器")); return;}
        waterfall_material.instantiate();
        waterfall_material->set_shader(shader);
        track_shading(waterfall_material);
    }
    PackedVector3Array vertices,normals;
    PackedFloat32Array data;
    const int64_t count=int64_t(m.positions.size());
    vertices.resize(count);
    normals.resize(count);
    data.resize(4*count);
    auto *v=vertices.ptrw(),*n=normals.ptrw();
    for (size_t i=0;i<m.positions.size();++i) {
        const auto &p=m.positions[i],&normal=m.normals[i];
        v[i]=Vector3(p[0],p[1],p[2]);
        n[i]=Vector3(normal[0],normal[1],normal[2]);
    }
    std::memcpy(data.ptrw(),m.attributes.data(),m.attributes.size()*sizeof(m.attributes[0]));
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX]=vertices;
    arrays[Mesh::ARRAY_NORMAL]=normals;
    arrays[Mesh::ARRAY_CUSTOM0]=data;
    const auto format=(uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT)<<Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) |
        uint64_t(Mesh::ARRAY_FLAG_USE_DYNAMIC_UPDATE);
    const auto mesh=surface(arrays,m.indices,waterfall_material,format);
    waterfall_rid=mesh->get_rid();
    install_water_mesh(this,waterfall_view,"Waterfalls",mesh,Vector3());
    waterfall_visible=waterfall_view->is_visible();
}

void GroupWorld::update_waterfalls() {
    const auto start=std::chrono::steady_clock::now();
    const auto &s=*dynamic_frame;
    const auto change=waterfalls.accept(dynamic_island,s.waterfalls);
    const auto scan_end=std::chrono::steady_clock::now();
    if (change==swe::WaterfallBatch::Change::topology) install_waterfalls();
    else if (change==swe::WaterfallBatch::Change::attributes && waterfall_view) {
        // CUSTOM0 是唯一的属性流，顶点、法线和索引保持原缓冲。
        const auto &m=waterfalls.mesh;
        const auto *start_attr=m.attributes.data()+m.dirty_first;
        const auto bytes=(m.dirty_end-m.dirty_first)*sizeof(*start_attr);
        if (waterfall_bytes!=bytes) {
            waterfall_attributes.resize(int64_t(bytes));
            waterfall_bytes=bytes;
        }
        std::memcpy(waterfall_attributes.ptrw(),start_attr,bytes);
        RenderingServer::get_singleton()->mesh_surface_update_attribute_region(
            waterfall_rid,0,int32_t(m.dirty_first*sizeof(*start_attr)),waterfall_attributes);
        ++waterfall_uploads;
    }
    if (waterfall_view && change!=swe::WaterfallBatch::Change::none) {
        const bool active=std::any_of(waterfalls.field.falls.begin(),waterfalls.field.falls.end(),
                [](const auto &f){return f.strength>0;});
        if (waterfall_visible!=active) {
            waterfall_view->set_visible(active);
            waterfall_visible=active;
        }
    }
    ++waterfall_updates;
    waterfall_update_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    waterfall_total_ms+=waterfall_update_ms;
    if (waterfall_update_ms>waterfall_peak_ms) {
        waterfall_peak_ms=waterfall_update_ms;
        waterfall_peak_time=s.sim_time_s;
        waterfall_peak_kind=int(change);
        waterfall_peak_scan_ms=std::chrono::duration<double,std::milli>(scan_end-start).count();
    }
}

Dictionary GroupWorld::get_waterfall_stats() const {
    Dictionary stats;
    if (!loaded || loading) return stats;
    Array rows;
    for (const auto &f:waterfalls.field.falls) {
        Dictionary row;
        row["island"]=f.island; row["reach"]=f.reach;
        row["x"]=f.x; row["z"]=f.z; row["y"]=f.y+f.lift;
        row["nx"]=f.nx; row["nz"]=f.nz;
        row["width_m"]=f.width; row["flow_m3s"]=f.flow;
        row["strength"]=f.strength; row["measured"]=f.measured;
        rows.push_back(row);
    }
    stats["falls"]=rows;
    stats["updates"]=waterfall_updates;
    stats["uploads"]=waterfall_uploads;
    stats["last_ms"]=waterfall_update_ms;
    stats["peak_ms"]=waterfall_peak_ms;
    stats["mean_ms"]=waterfall_updates ? waterfall_total_ms/double(waterfall_updates) : 0.;
    stats["peak_scan_ms"]=waterfall_peak_scan_ms;
    stats["peak_time_s"]=waterfall_peak_time;
    stats["peak_change"]=waterfall_peak_kind;
    return stats;
}

void GroupWorld::clip_river_node(Node3D *view) const {
    if (!view) return;
    const auto &clip=dynamic_draw.clip;
    bool inside=false;
    if (clip.z>clip.x && view->has_meta("body_footprint")) {
        const AABB bounds=view->get_meta("body_footprint");
        const Vector3 lo=bounds.position+view->get_position(),hi=lo+bounds.size;
        inside=bounds.size.x>0 && bounds.size.z>0 && lo.x>=clip.x && lo.z>=clip.y && hi.x<=clip.z && hi.z<=clip.w;
    }
    // 只恢复本通道隐藏的实例，异步整块替换首批近水时也按新范围重新判定。
    if (inside && view->is_visible()) {
        view->set_meta("hidden_by_dynamic_water",true);
        view->hide();
    } else if (!inside && view->has_meta("hidden_by_dynamic_water")) {
        view->remove_meta("hidden_by_dynamic_water");
        view->show();
    }
}

void GroupWorld::set_static_water_clip(const Vector4 &clip) {
    if (dynamic_draw.clip==clip) return;
    dynamic_draw.clip=clip;
    if (body_water_material.is_valid()) body_water_material->set_shader_parameter("dynamic_water_clip",clip);
    if (far_water_material.is_valid()) far_water_material->set_shader_parameter("dynamic_water_clip",clip);
    for (const auto &entry:river_nodes) clip_river_node(entry.second);
}

void GroupWorld::upload_wet_shore() {
    const auto start=std::chrono::steady_clock::now();
    const Ref<ShaderMaterial> material=ground_material;
    if (material.is_null()) return;
    const auto &s=dynamic_frame->shore;
    constexpr int side=swe::WetShore::side;
    constexpr double span=side*swe::WetShore::cell_m;
    // Image 持有上次的字节数组。轮换写另一块避免每步触发写时复制。
    // 同一组量化结果仍随帧换框与更新版本，但无需重复提交纹理。
    const bool changed=wet_texture.is_null() ||
        std::memcmp(wet_bytes[wet_front].ptr(),s.rg.data(),s.rg.size())!=0;
    if (changed) {
        wet_front=1-wet_front;
        auto &bytes=wet_bytes[wet_front];
        if (bytes.size()!=int64_t(s.rg.size())) bytes.resize(int64_t(s.rg.size()));
        std::memcpy(bytes.ptrw(),s.rg.data(),s.rg.size());
        if (wet_texture.is_null()) {
            wet_image=Image::create_from_data(side,side,false,Image::FORMAT_RG8,bytes);
            wet_texture=ImageTexture::create_from_image(wet_image);
            material->set_shader_parameter("dynamic_wet_shore",wet_texture);
        } else {
            wet_image->set_data(side,side,false,Image::FORMAT_RG8,bytes);
            wet_texture->update(wet_image);
        }
    }
    const Vector4 rect(real_t(s.west),real_t(s.north),real_t(s.west+span),real_t(s.north+span));
    if (wet_rect!=rect) {
        wet_rect=rect;
        material->set_shader_parameter("dynamic_wet_rect",rect);
    }
    wet_revision=dynamic_frame->revision;
    wet_upload_ms=changed ? std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count() : 0.;
    wet_max_upload_ms=std::max(wet_max_upload_ms,wet_upload_ms);
}

Dictionary GroupWorld::get_dynamic_wet_shore_at(double x,double z) const {
    Dictionary out;
    if (!wet_revision || !dynamic_frame || wet_revision!=dynamic_frame->revision) return out;
    const int k=dynamic_frame->index_at(x,z);
    if (k<0) return out;
    const auto &s=dynamic_frame->shore;
    const double distance=std::min({x-wet_rect.x,z-wet_rect.y,wet_rect.z-x,wet_rect.w-z});
    const double t=std::clamp(distance/32.,0.,1.);
    out["revision"]=int64_t(wet_revision);
    out["target"]=s.target[k];
    out["moisture"]=s.moisture[k];
    out["depth_m"]=dynamic_frame->depth_m[k];
    out["receding"]=s.moisture[k]>s.target[k];
    // 实际发往地皮的 RG8 双线性读数。边缘混合和像素级噪声分别在着色器中应用。
    out["wet_bank"]=s.sample(x,z);
    out["submerged"]=s.sample(x,z,1);
    out["blend"]=t*t*(3.-2.*t);
    return out;
}

void GroupWorld::refresh_dynamic_water_view(const swe::WaterWorks &works) {
    if (wet_revision!=dynamic_frame->revision) {
        update_waterfalls();
        upload_wet_shore();
    }
    const auto &frame=*dynamic_frame;
    auto &draw=dynamic_draw;
    if (!draw.water_material.is_valid()) {
        if (body_water_material.is_null()) return;
        // 着色器共享，材质独立，保证静态裁剪框不会裁掉动态水本身。
        draw.water_material.instantiate();
        draw.water_material->set_shader(body_water_material->get_shader());
        draw.water_material->set_shader_parameter("dynamic_water_clip",Vector4(0,0,-1,-1));
        track_shading(draw.water_material);
    }
    const double fx=focus.is_finite() ? double(focus.x) : std::numeric_limits<double>::quiet_NaN();
    const double fz=focus.is_finite() ? double(focus.z) : std::numeric_limits<double>::quiet_NaN();
    const auto m=swe::build_dynamic_water_mesh(frame,fx,fz);
    if (std::isfinite(fx+fz)) {
        draw.ring_x=int(std::llround((fx-frame.grid.west_m)/4.));
        draw.ring_z=int(std::llround((fz-frame.grid.north_m)/4.));
    } else {
        draw.ring_x=draw.ring_z=-1;
    }
    const Vector3 origin(real_t(m.west_m),real_t(m.base_y),real_t(m.north_m));
    install_water_mesh(this,draw.water,"DynamicWater",water_surface(m,draw.water_material),origin);
    if (draw.window!=frame.window_id || draw.works_revision!=frame.works_revision || draw.bed_version!=frame.bed_version) {
        if (works.dams.empty()) release_view(draw.dams);
        else {
            if (draw.dam_material.is_null()) {
                Ref<Shader> shader=ResourceLoader::get_singleton()->load("res://shaders/dynamic_water_dam.gdshader");
                if (shader.is_valid()) {
                    draw.dam_material.instantiate();
                    draw.dam_material->set_shader(shader);
                } else ERR_PRINT(String(U"无法加载临时坝材质"));
            }
            if (draw.dam_material.is_valid()) {
                const auto dams=swe::build_dynamic_dam_mesh(frame,works,m.base_y);
                install_water_mesh(this,draw.dams,"DynamicWaterDams",dam_surface(dams,draw.dam_material),origin);
            }
        }
        draw.works_revision=frame.works_revision;
        draw.bed_version=frame.bed_version;
    }
    draw.window=frame.window_id;
    set_static_water_clip(Vector4(origin.x,origin.z,origin.x+512.f,origin.z+512.f));
}

void GroupWorld::clear_dynamic_water_view(bool keep_shore) {
    if (!keep_shore && wet_texture.is_valid()) {
        const Ref<ShaderMaterial> material=ground_material;
        wet_rect=Vector4(0,0,-1,-1);
        if (material.is_valid()) {
            material->set_shader_parameter("dynamic_wet_rect",wet_rect);
            material->set_shader_parameter("dynamic_wet_shore",Variant());
        }
        wet_texture.unref();
        wet_image.unref();
        for (auto &bytes:wet_bytes) bytes.clear();
        wet_revision=0;
        wet_upload_ms=wet_max_upload_ms=0;
    }
    auto &draw=dynamic_draw;
    set_static_water_clip(Vector4(0,0,-1,-1));
    release_view(draw.water);
    release_view(draw.dams);
    if (draw.water_material.is_valid())
        shaded.erase(std::remove(shaded.begin(),shaded.end(),draw.water_material),shaded.end());
    draw=DynamicDraw{};
}
