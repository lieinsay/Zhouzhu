#include "world.h"
#include "terrain/dynamic_water_mesh.h"
#include "terrain/dynamic_water_runtime.h"
#include "terrain/water_render_frame.h"
#include "terrain/water_review.h"
#include "terrain/island_body_view.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <godot_cpp/variant/packed_vector4_array.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/shader.hpp>

using namespace godot;

namespace {
using Clock=std::chrono::steady_clock;
using Frame=swe::WaterRenderFrame;

double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}

AABB water_bounds(const AABB &bounds) {
    AABB box=bounds.grow(5.f);
    box.position.y-=30.f;
    box.size.y+=30.f;
    return box;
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
    PackedInt32Array indices;
    indices.resize(int64_t(m.indices.size()));
    std::copy(m.indices.begin(),m.indices.end(),indices.ptrw());
    arrays[Mesh::ARRAY_INDEX]=indices;
    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES,arrays);
    mesh->surface_set_material(0,material);
    mesh->set_custom_aabb(water_bounds(mesh->get_aabb()));
    return mesh;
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
        view->set_cast_shadows_setting(Frame::casts_shadows ? GeometryInstance3D::SHADOW_CASTING_SETTING_ON :
                                       GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
        view->set_position(origin);
        view->set_mesh(mesh);
        world->add_child(view);
    } else {
        view->set_position(origin);
        view->set_mesh(mesh);
    }
}

// 整个进程使用 Godot 4.4 的未压缩布局。首挂后用渲染服务器的实际步长再验证。
constexpr uint64_t water_format=uint64_t(RenderingServer::ARRAY_FLAG_FORMAT_CURRENT_VERSION) |
    uint64_t(Mesh::ARRAY_FLAG_USE_DYNAMIC_UPDATE) | uint64_t(Mesh::ARRAY_FORMAT_INDEX) |
    uint64_t(Mesh::ARRAY_FORMAT_VERTEX) | uint64_t(Mesh::ARRAY_FORMAT_NORMAL) |
    uint64_t(Mesh::ARRAY_FORMAT_TANGENT) | uint64_t(Mesh::ARRAY_FORMAT_TEX_UV) |
    uint64_t(Mesh::ARRAY_FORMAT_TEX_UV2) | uint64_t(Mesh::ARRAY_FORMAT_CUSTOM0) |
    uint64_t(Mesh::ARRAY_FORMAT_CUSTOM1) |
    (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT)<<Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) |
    (uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT)<<Mesh::ARRAY_FORMAT_CUSTOM1_SHIFT);

PackedByteArray bytes_of(const void *data,size_t size) {
    PackedByteArray bytes;
    if (size) {
        bytes.resize(int64_t(size));
        std::memcpy(bytes.ptrw(),data,size);
    }
    return bytes;
}

// 顶点位置和八面体基在 Godot 内是两个连续区间。各自取变更区，
// 不把位置尾部到法线首部之间的整段空闲容量一起送入驱动。
struct BufferUpdate {
    struct Region {int offset=0; PackedByteArray bytes;};
    PackedByteArray data;
    std::array<Region,2> regions;
    bool changed() const {return !regions[0].bytes.is_empty() || !regions[1].bytes.is_empty();}
    void prepare(const std::vector<uint8_t> &bytes,const BufferUpdate *old,int stride,int split=0) {
        const int end=int(bytes.size());
        if (!old || old->data.size()!=end) {
            data=bytes_of(bytes.data(),bytes.size());
            regions[0].bytes=data;
            return;
        }
        const auto range=[&](int slot,int start,int last) {
            const auto part=swe::WaterUpload::dirty(old->data.ptr()+start,bytes.data()+start,last-start,stride);
            if (part.size) {
                auto &r=regions[slot];
                r.offset=start+int(part.offset);
                r.bytes=bytes_of(bytes.data()+r.offset,part.size);
            }
        };
        range(0,0,split?split:end);
        if (split) range(1,split,end);
        data=changed() ? bytes_of(bytes.data(),bytes.size()) : old->data;
    }
};

struct SurfaceUpdate {
    BufferUpdate vertices,attributes;
    PackedByteArray indices;
    Array surfaces;
    Dictionary part;
    AABB bounds;
    int capacity=0,triangles=0;

    void prepare(const swe::WaterTriangles &mesh,int limit,const SurfaceUpdate *old,bool fixed) {
        triangles=mesh.triangles();
        if (!triangles && !fixed) {
            // 跟随窗跨过一段干地只暂停绘制。保留已分配的槽位和索引，回到湿区时
            // 用完整数据覆盖旧顶点，不在主线程反复拆建 ArrayMesh。
            if (old) {capacity=old->capacity;indices=old->indices;}
            return;
        }
        capacity=swe::WaterUpload::capacity_for(triangles,old ? old->capacity : 0,limit,fixed);
        swe::WaterUpload upload;
        upload.pack(mesh,capacity);
        vertices.prepare(upload.vertices,old ? &old->vertices : nullptr,4,12*upload.count);
        attributes.prepare(upload.attributes,old ? &old->attributes : nullptr,48);
        if (old && old->capacity==capacity) indices=old->indices;
        else {
            const auto data=upload.indices();
            indices=bytes_of(data.data(),data.size());
        }
        bool first=true;
        for (const auto &p:mesh.points) {
            const Vector3 at(p.position[0],p.position[1],p.position[2]);
            if (first) {bounds=AABB(at,Vector3(.001f,.001f,.001f)); first=false;}
            else bounds.expand_to(at);
        }
        if (first) bounds=AABB(Vector3(),Vector3(1,1,1));
        part["format"]=int64_t(water_format);
        part["primitive"]=Mesh::PRIMITIVE_TRIANGLES;
        part["vertex_count"]=upload.count;
        part["index_count"]=upload.count;
        part["vertex_data"]=vertices.data;
        part["attribute_data"]=attributes.data;
        part["index_data"]=indices;
        part["aabb"]=bounds;
        part["uv_scale"]=Vector4();
        surfaces.push_back(part);
    }
};
// 4.4 的 ImageTextureLayered 可以只替换一层。湿岸的每块额外保留相邻
// 一个纹素，跨块双线性过滤与未分片的整张纹理相同。
struct WaterLayers {
    static constexpr int tiles=4,inner=Frame::side/tiles,extent=inner+2,rows=8;
    std::vector<PackedByteArray> data;
    std::vector<Ref<Image>> images;
    std::vector<int> changed;

    // 和几何上传包一道准备只读像素图。每个换窗批次最多有十六层湿岸，
    // 发布线程只绑定纹理，不在同一帧中构造、销毁整批 Image。
    void add(const PackedByteArray &layer,const WaterLayers *old,bool shore) {
        const int i=int(data.size());
        if (old && i<int(old->data.size()) && layer==old->data[i]) {
            data.push_back(old->data[i]);
            images.push_back(old->images[i]);
        } else {
            changed.push_back(i);
            data.push_back(layer);
            images.push_back(Image::create_from_data(shore ? extent : swe::WaterAtlas::width,
                shore ? extent : rows,false,shore ? Image::FORMAT_RGBA8 : Image::FORMAT_RGBAF,layer));
        }
    }
    void split_shore(const std::vector<uint8_t> &src,const WaterLayers *old) {
        if (src.empty()) return;
        for (int z=0;z<tiles;++z) for (int x=0;x<tiles;++x) {
            PackedByteArray layer;
            layer.resize(4*extent*extent);
            auto *dst=layer.ptrw();
            for (int j=0;j<extent;++j) {
                const int y=std::clamp(z*inner+j-1,0,Frame::side-1);
                const auto *row=src.data()+4*(y*Frame::side+x*inner);
                std::memcpy(dst,x ? row-4 : row,4);
                std::memcpy(dst+4,row,4*inner);
                std::memcpy(dst+4*(inner+1),row+4*(inner-int(x==tiles-1)),4);
                dst+=4*extent;
            }
            add(layer,old,true);
        }
    }
    void split_profiles(const swe::WaterAtlas &atlas,const WaterLayers *old) {
        constexpr size_t count=swe::WaterAtlas::width*rows;
        const auto &src=atlas.texels;
        for (size_t i=0;i<src.size();i+=count) {
            const size_t used=std::min(count,src.size()-i);
            auto layer=bytes_of(src.data()+i,used*sizeof(src[0]));
            if (used<count) {
                layer.resize(count*sizeof(src[0]));
                std::memset(layer.ptrw()+used*sizeof(src[0]),0,(count-used)*sizeof(src[0]));
            }
            add(layer,old,false);
        }
    }
    bool upload(Ref<Texture2DArray> &texture,bool related) const {
        if (data.empty()) return false;
        if (texture.is_null() || texture->get_layers()!=int(data.size())) {
            TypedArray<Ref<Image>> layers;
            for (int i=0;i<int(data.size());++i) layers.push_back(images[i]);
            texture.instantiate();
            ERR_FAIL_COND_V(texture->create_from_images(layers)!=OK,false);
            return true;
        }
        if (related) {
            for (int i:changed) texture->update_layer(images[i],i);
        } else for (int i=0;i<int(data.size());++i) texture->update_layer(images[i],i);
        return false;
    }
};
} // namespace

// 无需装载世界、创建后台线程或推进游戏钟。审图脚本直接读正式上传的 ArrayMesh。
Dictionary GroupWorld::water_review_for_test(int course,int grade) {
    ERR_FAIL_COND_V(course<1 || course>4 || grade<0 || grade>2,Dictionary());
    const swe::review::Scene scene(course,grade);
    const auto &s=scene.field;
    Frame frame;
    const auto begin=Clock::now();
    frame.build(s,scene.flight,nullptr,0.,0.,scene.support());
    Dictionary result;
    result["build_ms"]=elapsed_ms(begin);
    result["origin"]=Vector3(real_t(frame.x),real_t(frame.y),real_t(frame.z));
    result["land"]=bytes_of(s.land.data(),s.land.size());
    PackedFloat64Array bed;
    bed.resize(int64_t(s.bed_y.size()));
    std::copy(s.bed_y.begin(),s.bed_y.end(),bed.ptrw());
    result["bed"]=bed;
    PackedFloat64Array depths;
    depths.resize(int64_t(s.depth_m.size()));
    std::copy(s.depth_m.begin(),s.depth_m.end(),depths.ptrw());
    result["depths"]=depths;
    if (scene.support()) {
        PackedFloat32Array heights;
        heights.resize(129*385);
        auto *dst=heights.ptrw();
        for (int j=0;j<=384;++j) for (int i=0;i<=128;++i)
            *dst++=float(scene.terrain(i*.25-16.,j*.25-48.));
        result["detail"]=heights;
    }
    result["pulses"]=frame.pulses;
    const auto layer=[&](const char *name,const swe::WaterTriangles &data) {
        if (!data.triangles()) return;
        SurfaceUpdate payload;
        payload.prepare(data,data.triangles(),nullptr,true);
        Ref<ArrayMesh> mesh;
        mesh.instantiate();
        mesh->set("_surfaces",payload.surfaces);
        result[name]=mesh;
    };
    layer("DynamicWater",frame.bed);layer("WaterField",frame.outer);
    layer("Waterfalls",frame.liquid);layer("WaterfallMist",frame.mist);
    result["runs"]=frame.flight_runs;result["rock_stops"]=frame.rock_stops;
    result["curtains"]=frame.curtains;result["slugs"]=frame.closed_slugs;
    result["joints"]=int(frame.joints.size());result["banks"]=scene.banks;
    result["flow"]=scene.flow;result["drop"]=scene.drop;
    return result;
}

struct GroupWorld::PreparedWater final : swe::WaterRenderPayload {
    uint64_t revision=0,prior_revision=0;
    Vector3 origin;
    SurfaceUpdate bed,outer,liquid,mist;
    PackedByteArray fine_rg;
    bool same_fine=false;
    WaterLayers profiles,shore_tiles;
    swe::WaterFieldCache cache;
    PackedVector4Array sites,strength;
    int contacts=0;
    double worker_ms=0;

    void prepare(Frame &frame,const PreparedWater *old) {
        revision=frame.revision;
        prior_revision=old ? old->revision : 0;
        origin=Vector3(real_t(frame.x),real_t(frame.y),real_t(frame.z));
        bed.prepare(frame.bed,Frame::bed_limit,old ? &old->bed : nullptr,false);
        outer.prepare(frame.outer,Frame::outer_limit,old ? &old->outer : nullptr,false);
        liquid.prepare(frame.liquid,Frame::fall_limit,old ? &old->liquid : nullptr,true);
        mist.prepare(frame.mist,Frame::mist_limit,old ? &old->mist : nullptr,true);
        profiles.split_profiles(frame.atlas,old ? &old->profiles : nullptr);
        cache=std::move(frame.cache);
        shore_tiles.split_shore(frame.shore,old ? &old->shore_tiles : nullptr);
        contacts=int(frame.contacts.size());
        sites.resize(8);strength.resize(8);
        for (int i=0;i<contacts;++i) {
            const auto &c=frame.contacts[i];
            sites.set(i,Vector4(real_t(c.point.x),real_t(c.point.y),real_t(c.point.z),real_t(c.radius)));
            strength.set(i,Vector4(real_t(c.wet),0,0,0));
        }
    }
};

GroupWorld::WaterPrepare GroupWorld::water_preparer() const {
    // 读档或回访会连同旧备料线程一起换掉。让候选线程也持有当前显示包，
    // 否则切换时最后一个引用会落在主线程，逐点析构整张实床采样表。
    std::vector<RetiredWater> handover;
    if (water_view) handover.push_back(water_view);
    return [eye=water_eye,leases=std::move(handover)](const swe::DynamicWaterSnapshot &s,
            const swe::WaterRenderPayload *prior) mutable {
        const auto start=Clock::now();
        // 备料线程是唯一写者，保留已交付包直到快照与场景都已换绑。
        // 最后一份引用由此线程释放，主线程无需争用全局 shared_ptr 自旋锁。
        leases.erase(std::remove_if(leases.begin(),leases.end(),[](const auto &p){
            return p.use_count()==1;
        }),leases.end());
        const auto *old=dynamic_cast<const PreparedWater *>(prior);
        const auto at=eye->load(std::memory_order_relaxed);
        auto packet=std::make_shared<PreparedWater>();
        Frame frame;
        frame.build(s,s.macro.flight(),old ? &old->cache : nullptr,at[0],at[1]);
        packet->prepare(frame,old);
        packet->fine_rg=bytes_of(s.shore.rg.data(),s.shore.rg.size());
        packet->same_fine=old && packet->fine_rg==old->fine_rg;
        leases.push_back(packet);
        packet->worker_ms=elapsed_ms(start);
        return packet;
    };
}

void GroupWorld::WaterDraw::clear(GroupWorld &world) {
    release_view(view);
    if (material.is_valid()) {
        auto &list=world.shaded;
        list.erase(std::remove(list.begin(),list.end(),material),list.end());
    }
    *this=WaterDraw{};
}

void GroupWorld::apply_water(const std::shared_ptr<const PreparedWater> &packet,bool dynamic) {
    const auto &work=*packet;
    const bool related=water_view && work.prior_revision && water_view->revision==work.prior_revision;
    auto *server=RenderingServer::get_singleton();
    // Dummy 没有渲染设备，忽略两个 update_region 接口。仅在这种后端同步
    // RenderingServer 的 CPU 镜像以保证 surface_get_arrays 与真实帧一致。
    static const bool cpu_only=!server->get_rendering_device() && server->get_video_adapter_name().is_empty();
    const auto upload=[&](WaterDraw &draw,const SurfaceUpdate &m,const char *name) {
        if (m.part.is_empty()) {
            if (draw.view) draw.view->hide();
            return false;
        }
        const bool fresh=draw.capacity!=m.capacity;
        const bool changed=fresh || !related || m.vertices.changed() || m.attributes.changed();
        if (fresh) {
            draw.mesh.instantiate();
            draw.mesh->set("_surfaces",m.surfaces);
            ERR_FAIL_COND_V(draw.mesh->get_surface_count()!=1,false);
            const BitField<RenderingServer::ArrayFormat> fmt(uint64_t(draw.mesh->surface_get_format(0)));
            const int n=m.capacity*3;
            ERR_FAIL_COND_V(server->mesh_surface_get_format_vertex_stride(fmt,n)!=12 ||
                server->mesh_surface_get_format_normal_tangent_stride(fmt,n)!=8 ||
                server->mesh_surface_get_format_attribute_stride(fmt,n)!=swe::WaterUpload::attribute_size ||
                server->mesh_surface_get_format_offset(fmt,n,Mesh::ARRAY_CUSTOM0)!=16 ||
                server->mesh_surface_get_format_offset(fmt,n,Mesh::ARRAY_CUSTOM1)!=32,false);
            draw.mesh->surface_set_material(0,draw.material);
            draw.mesh->set_custom_aabb(water_bounds(m.bounds));
            draw.rid=draw.mesh->get_rid();
            draw.capacity=m.capacity;
            ++draw.rebuilds;
            install_water_mesh(this,draw.view,name,draw.mesh,work.origin);
        } else if (changed) {
            if (cpu_only) {
                server->mesh_clear(draw.rid);
                server->mesh_add_surface(draw.rid,m.part);
                server->mesh_surface_set_material(draw.rid,0,draw.material->get_rid());
            } else if (!related) {
                server->mesh_surface_update_vertex_region(draw.rid,0,0,m.vertices.data);
                server->mesh_surface_update_attribute_region(draw.rid,0,0,m.attributes.data);
            } else {
                for (const auto &r:m.vertices.regions) if (!r.bytes.is_empty())
                    server->mesh_surface_update_vertex_region(draw.rid,0,r.offset,r.bytes);
                for (const auto &r:m.attributes.regions) if (!r.bytes.is_empty())
                    server->mesh_surface_update_attribute_region(draw.rid,0,r.offset,r.bytes);
            }
            ++draw.reuses;
        }
        if (changed) draw.view->set_custom_aabb(water_bounds(m.bounds));
        if (draw.view->get_position()!=work.origin) draw.view->set_position(work.origin);
        if (draw.view->is_visible()!=bool(m.triangles)) draw.view->set_visible(m.triangles>0);
        return changed;
    };
    if (dynamic) {
        const auto begin=Clock::now();
        surface_draw.material=dynamic_draw.water_material;
        outer_draw.material=dynamic_draw.water_material;
        upload(surface_draw,work.bed,"DynamicWater");
        upload(outer_draw,work.outer,"WaterField");
        water_bed_ms=elapsed_ms(begin);
    }
    const auto start=Clock::now();
    const auto initial_builds=waterfall_draw.rebuilds+mist_draw.rebuilds;
    const bool sheet=upload(waterfall_draw,work.liquid,"Waterfalls");
    const auto middle=Clock::now();
    const bool spray=upload(mist_draw,work.mist,"WaterfallMist");
    const auto uploaded=Clock::now();
    const Ref<ShaderMaterial> ground=ground_material;
    if (ground.is_valid()) {
        if (work.contacts) {
            ground->set_shader_parameter("spray_zone_a",work.sites);
            ground->set_shader_parameter("spray_zone_b",work.strength);
        }
        if (spray_count!=work.contacts) ground->set_shader_parameter("spray_zone_count",work.contacts);
    }
    spray_count=work.contacts;
    // 退役包在渲染器和本帧完成换绑后才移交。这里不释放顶点、属性或地形缓存。
    if (!dynamic) return;
    water_view=packet;
    ++waterfall_updates;
    if (sheet || spray) ++waterfall_uploads;
    waterfall_update_ms=elapsed_ms(start);
    waterfall_total_ms+=waterfall_update_ms;
    if (waterfall_update_ms>waterfall_peak_ms) {
        waterfall_peak_ms=waterfall_update_ms;
        waterfall_peak_time=dynamic_frame->sim_time_s;
        waterfall_peak_change=initial_builds!=waterfall_draw.rebuilds+mist_draw.rebuilds ? 2 : sheet || spray ? 1 : 0;
        waterfall_peak_liquid_ms=std::chrono::duration<double,std::milli>(middle-start).count();
        waterfall_peak_mist_ms=std::chrono::duration<double,std::milli>(uploaded-middle).count();
        waterfall_peak_publish_ms=waterfall_update_ms-waterfall_peak_liquid_ms-waterfall_peak_mist_ms;
        waterfall_peak_worker_ms=work.worker_ms;
    }
}

void GroupWorld::install_waterfalls() {
    if (suppress_legacy_water) return;
    if (natural_falls.falls.empty() && !watershed_runtime && !external_water_driven) return;
    const auto load=[&](WaterDraw &draw,const char *path) {
        Ref<Shader> shader=ResourceLoader::get_singleton()->load(path);
        ERR_FAIL_COND_V(shader.is_null(),false);
        draw.material.instantiate();
        draw.material->set_shader(shader);
        track_shading(draw.material);
        return true;
    };
    if (!load(waterfall_draw,"res://shaders/waterfall.gdshader") ||
        !load(mist_draw,"res://shaders/waterfall_mist.gdshader")) return;
    Ref<Shader> dam=ResourceLoader::get_singleton()->load("res://shaders/dynamic_water_dam.gdshader");
    if (dam.is_valid()) {
        dynamic_draw.dam_material.instantiate();
        dynamic_draw.dam_material->set_shader(dam);
    }
    if (water_view) apply_water(water_view,false);
}

void GroupWorld::prepare_natural_waterfalls() {
    if (suppress_legacy_water) return;
    // 静态岛仅初始化天然口的负时历史。激活后无条件使用运行时在途库存。
    swe::FlightWater water;
    double history=0.;
    uint64_t id=0;
    swe::FlightScene scene;
    if (!natural_falls.falls.empty()) {
        const auto body=terrain.get_island_body_at(natural_falls.falls.front().island);
        if (body) scene.cloud_y=body->cloud_y;
    }
    for (const auto &f:natural_falls.falls) if (f.flow>0 && f.y>scene.cloud_y && f.width>0) {
        const double t=swe::flight_time(f.y-scene.cloud_y);
        history=std::max(history,t);
        water.emit({++id,{f.x,f.y,f.z},{f.speed*f.nx,0,f.speed*f.nz},f.width},
                   -t,0.,sim::WaterParcel::from_volume(f.flow*t));
    }
    if (history>0.) water.advance(-history,history,scene);
    Frame frame;
    swe::DynamicWaterSnapshot opening;
    opening.waterfalls=natural_falls;
    frame.build_flight(opening,water,{});
    auto work=std::make_shared<PreparedWater>();
    work->prepare(frame,nullptr);
    water_view=std::move(work);
}

void GroupWorld::set_focus(const Vector3 &p_focus) {
    focus=p_focus;
    water_eye->store({focus.x,focus.z},std::memory_order_relaxed);
}

void GroupWorld::clear_waterfalls() {
    waterfall_draw.clear(*this);
    mist_draw.clear(*this);
    water_view.reset();
    const Ref<ShaderMaterial> ground=ground_material;
    if (ground.is_valid()) ground->set_shader_parameter("spray_zone_count",0);
    spray_count=0;
}

PackedFloat32Array GroupWorld::water_profiles_for_test() const {
    PackedFloat32Array result;
    if (water_view) for (const auto &layer:water_view->profiles.data)
        result.append_array(layer.to_float32_array());
    return result;
}

Dictionary GroupWorld::get_waterfall_stats() const {
    Dictionary stats;
    if (!loaded || loading) return stats;
    Array rows;
    const auto &falls=dynamic_frame ? dynamic_frame->waterfalls : natural_falls;
    for (const auto &f:falls.falls) {
        Dictionary row;
        row["island"]=f.island; row["reach"]=f.reach;
        row["x"]=f.x; row["z"]=f.z; row["y"]=f.y+f.lift;
        row["nx"]=f.nx; row["nz"]=f.nz;
        row["width_m"]=f.width; row["flow_m3s"]=f.flow;
        row["strength"]=f.strength; row["measured"]=f.measured;
        row["tracked"]=f.flight.tracked;
        row["top_m"]=f.flight.top;
        row["front_m"]=f.flight.front;
        row["drop_m"]=f.drop;
        row["flight_m3"]=f.flight.volume;
        rows.push_back(row);
    }
    stats["render_pending"]=false;
    stats["falls"]=rows;
    stats["updates"]=waterfall_updates;
    stats["uploads"]=waterfall_uploads;
    stats["liquid_rebuilds"]=waterfall_draw.rebuilds;
    stats["liquid_reuses"]=waterfall_draw.reuses;
    stats["mist_rebuilds"]=mist_draw.rebuilds;
    stats["mist_reuses"]=mist_draw.reuses;
    stats["attribute_stride"]=int(swe::WaterUpload::attribute_size);
    stats["mist_attribute_stride"]=int(swe::WaterUpload::attribute_size);
    stats["render_revision"]=water_view ? int64_t(water_view->revision) : 0;
    stats["full_triangles"]=water_view ? water_view->liquid.triangles : 0;
    stats["full_mist_triangles"]=water_view ? water_view->mist.triangles : 0;
    stats["capacity_triangles"]=surface_draw.capacity+outer_draw.capacity+waterfall_draw.capacity+mist_draw.capacity;
    stats["outer_triangles"]=water_view ? water_view->outer.triangles : 0;
    stats["water_main_peak_ms"]=water_view_peak_ms;
    stats["spray_zone_count"]=spray_count;
    stats["last_ms"]=waterfall_update_ms;
    stats["peak_ms"]=waterfall_peak_ms;
    stats["mean_ms"]=waterfall_updates ? waterfall_total_ms/double(waterfall_updates) : 0.;
    stats["peak_publish_ms"]=waterfall_peak_publish_ms;
    stats["peak_worker_ms"]=waterfall_peak_worker_ms;
    stats["peak_mount_ms"]=waterfall_peak_liquid_ms;
    stats["peak_mist_ms"]=waterfall_peak_mist_ms;
    stats["peak_time_s"]=waterfall_peak_time;
    stats["peak_change"]=waterfall_peak_change;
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
    const auto previous=dynamic_draw.clip;
    dynamic_draw.clip=clip;
    // 保留宿主查询的求解足迹及被完全覆盖块的粗剔除。像素权重只读径向 LOD。
    for (const auto &material:{body_water_material,far_water_material}) if (material.is_valid()) {
        material->set_shader_parameter("dynamic_water_clip",clip);
        material->set_shader_parameter("water_field_center",Vector2(.5f*(clip.x+clip.z),.5f*(clip.y+clip.w)));
        material->set_shader_parameter("water_field_island",clip.z>clip.x ? dynamic_island : -1);
    }
    if (dynamic_draw.water_material.is_valid())
        dynamic_draw.water_material->set_shader_parameter("water_field_center",Vector2(.5f*(clip.x+clip.z),.5f*(clip.y+clip.w)));
    // 只有旧窗与新窗接触的水块可能改变整块隐藏状态。裁剪后水块均在
    // 自己的 512 m 范围内，换窗无需逐个向 Godot 查询远景实例的元数据。
    for (const auto &bounds:{previous,clip}) if (bounds.z>bounds.x) {
        const auto size=river_mesh_rules.chunk_m;
        for (int z=int(std::floor(bounds.y/size));z*size<bounds.w;++z)
            for (int x=int(std::floor(bounds.x/size));x*size<bounds.z;++x) {
                const auto it=river_nodes.find(RiverChunkKey{x,z}.packed());
                if (it!=river_nodes.end()) clip_river_node(it->second);
            }
    }
}

void GroupWorld::upload_wet_shore() {
    const auto start=std::chrono::steady_clock::now();
    const Ref<ShaderMaterial> material=ground_material;
    if (material.is_null()) return;
    const auto &s=static_cast<const PreparedWater &>(*dynamic_frame->render);
    constexpr int side=swe::WetShore::side;
    constexpr double span=side*swe::WetShore::cell_m;
    const bool related=water_view && s.prior_revision && water_view->revision==s.prior_revision;
    const bool fine_changed=fine_shore.is_null() || !related || !s.same_fine;
    const bool changed=wet_texture.is_null() || !related || !s.shore_tiles.changed.empty();
    // 近处直接使用已验收的 L1 退水记忆，径向过渡到跨域场，保持旧工具的 RG8 读回契约。
    if (fine_shore.is_null()) {
        fine_image=Image::create_from_data(side,side,false,Image::FORMAT_RG8,s.fine_rg);
        fine_shore=ImageTexture::create_from_image(fine_image);
        material->set_shader_parameter("dynamic_wet_shore",fine_shore);
    } else if (fine_changed) {
        fine_image->set_data(side,side,false,Image::FORMAT_RG8,s.fine_rg);
        fine_shore->update(fine_image);
    }
    if (changed && s.shore_tiles.upload(wet_texture,related)) {
        for (const auto &mat:{material,body_water_material,far_water_material,dynamic_draw.water_material})
            if (mat.is_valid()) mat->set_shader_parameter("water_coverage_map",wet_texture);
    }
    const auto &grid=dynamic_frame->grid;
    const Vector4 rect(real_t(grid.west_m),real_t(grid.north_m),real_t(grid.west_m+span),real_t(grid.north_m+span));
    if (wet_rect!=rect) {
        wet_rect=rect;
        material->set_shader_parameter("dynamic_wet_rect",rect);
    }
    wet_revision=dynamic_frame->revision;
    wet_upload_ms=(changed || fine_changed) ? std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count() : 0.;
    wet_max_upload_ms=std::max(wet_max_upload_ms,wet_upload_ms);
}

Dictionary GroupWorld::get_dynamic_wet_shore_at(double x,double z) const {
    Dictionary out;
    if (!wet_revision || !dynamic_frame || !water_view || wet_revision!=dynamic_frame->revision) return out;
    const int k=dynamic_frame->index_at(x,z);
    if (k<0) return out;
    const auto &s=dynamic_frame->shore;
    const double distance=std::hypot(x-wet_rect.x-256.,z-wet_rect.y-256.);
    const double t=std::clamp((256.-distance)/32.,0.,1.);
    out["revision"]=int64_t(wet_revision);
    out["target"]=s.target[k];
    out["moisture"]=s.moisture[k];
    out["depth_m"]=dynamic_frame->depth_m[k];
    out["receding"]=s.moisture[k]>s.target[k];
    // 原有观测接口给出细纹理读数和实际径向权重，外围有独立的同帧湿度。
    out["wet_bank"]=s.sample(x,z);
    out["submerged"]=s.sample(x,z,1);
    out["blend"]=t*t*(3.-2.*t);
    return out;
}

void GroupWorld::publish_pending_water_view() {
    if (!water_view_pending) return;
    water_view_pending=false;
    if (suppress_legacy_water || external_water_driven) return;
    if (!is_inside_tree() || !dynamic_water || !dynamic_frame || dynamic_frame->window_id!=dynamic_window) return;
    const auto works=dynamic_water->works();
    if (works && dynamic_frame->works_revision==works->revision) refresh_dynamic_water_view(*works);
}

void GroupWorld::refresh_dynamic_water_view(const swe::WaterWorks &works) {
    if (suppress_legacy_water || external_water_driven) return;
    // 水面、液幕和坝均关闭物理插值。移窗时在绘制帧开始一起换绑，防止
    // 物理帧重新显示实例时把旧网格的变换推给渲染器。物理接受与授时不等绘制。
    if (Engine::get_singleton()->is_in_physics_frame() &&
            (water_view_pending || dynamic_draw.window!=dynamic_frame->window_id)) {
        water_view_pending=true;
        return;
    }
    water_view_pending=false;
    const auto start=Clock::now();
    const auto packet=std::static_pointer_cast<const PreparedWater>(dynamic_frame->render);
    if (!packet || packet->revision!=dynamic_frame->revision) return; // 备料失败时保留有效的场景提交
    if (wet_revision!=dynamic_frame->revision) {
        // 工作线程只持有只读天气副本，按水段的世界坐标和物理钟采样，不借用场景树。
        if (dynamic_water && (!wet_revision || dynamic_frame->sim_time_s==dynamic_frame->window_start_s)) {
            const double day=dynamic_frame->calendar_day-dynamic_frame->sim_time_s/86400.;
            dynamic_water->set_flight_wind([wx=std::make_shared<const WeatherModel>(weather),day]
                    (swe::FlightVector p,double time) {
                const auto w=wx->sample(day+time/86400.,p.x,p.z,p.y);
                return swe::FlightVector{w.wind_x,0.,w.wind_z};
            });
        }
    }
    const auto &frame=*dynamic_frame;
    auto &draw=dynamic_draw;
    if (!draw.water_material.is_valid()) {
        if (body_water_material.is_null()) return;
        draw.water_material.instantiate();
        draw.water_material->set_shader(body_water_material->get_shader());
        draw.water_material->set_shader_parameter("water_refined",true);
        draw.water_material->set_shader_parameter("dynamic_water_clip",Vector4(0,0,-1,-1));
        track_shading(draw.water_material);
    }
    upload_wet_shore();
    const auto profiles=Clock::now();
    const bool related=water_view && packet->prior_revision && water_view->revision==packet->prior_revision;
    if (packet->profiles.upload(profile_texture,related)) {
        for (const auto &mat:{body_water_material,far_water_material})
            if (mat.is_valid()) mat->set_shader_parameter("water_profiles",profile_texture);
    }
    water_profiles_ms=elapsed_ms(profiles);
    apply_water(packet,true);
    const auto origin=packet->origin;
    if (draw.window!=frame.window_id || draw.works_revision!=frame.works_revision || draw.bed_version!=frame.bed_version) {
        if (works.dams.empty()) release_view(draw.dams);
        else {
            if (draw.dam_material.is_valid()) {
                const auto dams=swe::build_dynamic_dam_mesh(frame,works,origin.y);
                install_water_mesh(this,draw.dams,"DynamicWaterDams",dam_surface(dams,draw.dam_material),origin);
            }
        }
        draw.works_revision=frame.works_revision;
        draw.bed_version=frame.bed_version;
    }
    draw.window=frame.window_id;
    set_static_water_clip(Vector4(origin.x,origin.z,origin.x+512.f,origin.z+512.f));
    water_view_ms=elapsed_ms(start);
    if (water_view_ms>water_view_peak_ms) {
        water_view_peak_ms=water_view_ms;water_peak_when=frame.sim_time_s;
        water_peak_bed_ms=water_bed_ms;water_peak_flight_ms=waterfall_update_ms;
        water_peak_shore_ms=wet_upload_ms;water_peak_profile_ms=water_profiles_ms;
    }
}

void GroupWorld::clear_dynamic_water_view(bool keep_shore) {
    water_view_pending=false;
    if (!keep_shore) clear_waterfalls();
    if (!keep_shore && wet_texture.is_valid()) {
        const Ref<ShaderMaterial> material=ground_material;
        wet_rect=Vector4(0,0,-1,-1);
        if (material.is_valid()) {
            material->set_shader_parameter("dynamic_wet_rect",wet_rect);
            material->set_shader_parameter("water_coverage_map",Variant());
            material->set_shader_parameter("dynamic_wet_shore",Variant());
        }
        wet_texture.unref();fine_shore.unref();fine_image.unref();
        for (const auto &mat:{body_water_material,far_water_material})
            if (mat.is_valid()) mat->set_shader_parameter("water_coverage_map",Variant());
        wet_revision=0;
        wet_upload_ms=wet_max_upload_ms=0;
    }
    auto &draw=dynamic_draw;
    set_static_water_clip(Vector4(0,0,-1,-1));
    release_view(draw.dams);
    if (keep_shore) {
        if (surface_draw.view) surface_draw.view->hide();
        if (outer_draw.view) outer_draw.view->hide();
        draw.window=0;
        return;
    }
    surface_draw.clear(*this);
    outer_draw.clear(*this);
    profile_texture.unref();
    for (const auto &mat:{body_water_material,far_water_material})
        if (mat.is_valid()) mat->set_shader_parameter("water_profiles",Variant());
    draw=DynamicDraw{};
}
