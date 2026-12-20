#include "world.h"
#include "environment/world_clock.h"
#include "terrain/dynamic_water_mesh.h"
#include "terrain/dynamic_water_runtime.h"
#include "terrain/island_body_view.h"
#include "terrain/swe_parallel.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>
#include <godot_cpp/variant/packed_vector4_array.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/shader.hpp>

using namespace godot;

namespace {
using Clock=std::chrono::steady_clock;
using Change=swe::WaterfallBatch::Change;

double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}

float water_border_offset(const Vector4 &clip,double chunk) {
    return clip.z>clip.x && chunk==512. && std::fmod(clip.x,chunk)==0. && std::fmod(clip.y,chunk)==0. ? 8.f : 0.f;
}

AABB water_bounds(const AABB &bounds) {
    AABB box=bounds.grow(5.f);
    box.position.y-=30.f;
    box.size.y+=30.f;
    return box;
}

Ref<ArrayMesh> surface(Array &arrays,const std::vector<int32_t> &indices,const Ref<ShaderMaterial> &material,
                       uint64_t format=0,Ref<ArrayMesh> mesh={}) {
    if (!indices.empty()) {
        PackedInt32Array packed;
        packed.resize(int64_t(indices.size()));
        std::copy(indices.begin(),indices.end(),packed.ptrw());
        arrays[Mesh::ARRAY_INDEX]=packed;
    }
    if (mesh.is_null()) mesh.instantiate();
    else mesh->clear_surfaces();
    if (arrays.size()==1) mesh->set("_surfaces",arrays);
    else mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES,arrays,Array(),Dictionary(),BitField<Mesh::ArrayFormat>(format));
    ERR_FAIL_COND_V(mesh->get_surface_count()!=1,Ref<ArrayMesh>());
    mesh->surface_set_material(0,material);
    // 已打包的瀑布由实例直接接收后台包围盒，不再回读或重复通知 Mesh。
    if (arrays.size()!=1) mesh->set_custom_aabb(water_bounds(mesh->get_aabb()));
    return mesh;
}

Ref<ArrayMesh> water_surface(const swe::DynamicWaterMesh &m,const Ref<ShaderMaterial> &material) {
    if (m.indices.empty()) return {};
    const auto count=int64_t(m.vertices.size());
    PackedVector3Array vertices,normals;
    PackedFloat32Array tangents,water;
    PackedVector2Array border;
    if (m.skirt_triangles) border.resize(count);
    auto *lift=border.is_empty() ? nullptr : border.ptrw();
    vertices.resize(count);
    normals.resize(count);
    tangents.resize(count*4);
    water.resize(count*4);
    auto *v=vertices.ptrw(), *normal=normals.ptrw();
    auto *t=tangents.ptrw(), *w=water.ptrw();
    for (int64_t i=0;i<count;++i) {
        const auto &p=m.vertices[i];
        v[i]=Vector3(p.x,p.y,p.z);
        if (lift) lift[i]=Vector2(p.border_lift,0.f);
        normal[i]=Vector3(-p.gx,1.f,-p.gz).normalized();
        const float inv=1.f/std::sqrt(1.f+p.gx*p.gx);
        t[4*i]=inv; t[4*i+1]=p.gx*inv; t[4*i+2]=0.f; t[4*i+3]=1.f;
        // 动态水柱没有静态湖泊归属，材质以真实速度判断平静水域。
        w[4*i]=p.vx; w[4*i+1]=p.vz; w[4*i+2]=-p.aeration; w[4*i+3]=p.depth;
    }
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX]=vertices;
    arrays[Mesh::ARRAY_NORMAL]=normals;
    arrays[Mesh::ARRAY_TANGENT]=tangents;
    arrays[Mesh::ARRAY_CUSTOM0]=water;
    if (lift) arrays[Mesh::ARRAY_TEX_UV]=border;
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

void GroupWorld::WaterfallDraw::clear(GroupWorld &world) {
    release_view(view);
    if (material.is_valid()) {
        auto &tracked=world.shaded;
        tracked.erase(std::remove(tracked.begin(),tracked.end(),material),tracked.end());
    }
    *this=WaterfallDraw{};
}

// 保留完整 S1A 双壳和顶点编号，只按整条流带选择本批提交的索引。近景随河面加载范围，
// 窄而高的瀑布即使在远景仍有明显轮廓（垂直视角约 1°），液柱和雾帘共同保留。
namespace {
bool waterfall_in_view(const swe::FreeFallStream &f,const Vector3 &eye,double radius) {
    if (!eye.is_finite() || eye.is_zero_approx()) return true;
    const double dx=f.x-eye.x,dz=f.z-eye.z;
    const double range=std::max({radius*1.25,50.*f.drop,800.*f.width});
    return dx*dx+dz*dz<=range*range;
}

void select_waterfalls(const swe::WaterfallBatch &batch,const Vector3 &eye,double radius,
                       std::vector<uint8_t> &in_range) {
    const auto &falls=batch.field.falls;
    in_range.resize(falls.size());
    for (size_t i=0;i<falls.size();++i) in_range[i]=waterfall_in_view(falls[i],eye,radius);
}

// Godot 4.4 ArrayMesh 序列化格式。只在首批实测为未压缩 float3、八面体法线和切线、
// 16 位索引时走此路径。后台只写独占字节，主线程再把单个 surface 交给 ArrayMesh。
template<class Data,class Layout>
Array packed_waterfall(const Data &m,const std::vector<uint8_t> &in_range,const Layout &layout,
                       size_t count,size_t index_count) {
    using Oct=std::array<uint16_t,2>;
    const auto encode=[](Vector2 p) {
        return Oct{uint16_t(std::clamp(p.x,0.f,1.f)*65535.f),uint16_t(std::clamp(p.y,0.f,1.f)*65535.f)};
    };
    PackedByteArray vertices,attributes,indices;
    vertices.resize(count*(sizeof(Vector3)+2*sizeof(Oct)));
    attributes.resize(count*layout.stride);
    indices.resize(index_count*sizeof(uint16_t));
    auto *positions=vertices.ptrw(),*normals=positions+count*sizeof(Vector3);
    auto *attr=attributes.ptrw(),*idx=indices.ptrw();
    size_t dst=0;
    AABB box;
    uint64_t hash=swe::waterfall_hash_seed;
    for (const auto &s:m.strips) if (in_range[s.stream_index]) {
        const size_t v=s.vertex_offset;
        std::memcpy(positions+dst*sizeof(Vector3),m.positions.data()+v,s.vertex_count*sizeof(Vector3));
        for (size_t i=v;i<v+s.vertex_count;++i) {
            const auto &p=m.positions[i],&n=m.normals[i];
            const Vector3 pos(p[0],p[1],p[2]),normal(n[0],n[1],n[2]);
            if (!dst && i==v) box=AABB(pos,Vector3(1.e-5f,1.e-5f,1.e-5f));
            else box.expand_to(pos);
            const auto &t=m.tangents[i];
            const Vector3 tangent(t[0],t[1],t[2]);
            const Oct basis[]={encode(normal.octahedron_encode()),encode(tangent.octahedron_tangent_encode(t[3]))};
            std::memcpy(normals,basis,sizeof(basis));
            normals+=sizeof(basis);
            swe::pack_waterfall_attribute(attr,layout,m,i);
            attr+=layout.stride;
        }
        const auto *src=m.indices.data()+s.index_offset;
        for (size_t i=0;i<s.index_count;++i) {
            const uint16_t index=uint16_t(src[i]-v+dst);
            hash=swe::waterfall_hash_index(hash,index);
            std::memcpy(idx,&index,sizeof(index));
            idx+=sizeof(index);
        }
        dst+=s.vertex_count;
    }
    Dictionary part;
    part["format"]=int64_t(layout.packed_format);
    part["primitive"]=Mesh::PRIMITIVE_TRIANGLES;
    part["vertex_count"]=int64_t(count);
    part["vertex_data"]=vertices;
    part["attribute_data"]=attributes;
    part["index_count"]=int64_t(index_count);
    part["index_hash"]=int64_t(hash);
    part["index_data"]=indices;
    part["aabb"]=box;
    part["uv_scale"]=Vector4();
    Array surfaces;
    surfaces.push_back(part);
    return surfaces;
}

// 丢掉远景完整条带后，索引和脏区间都按相同的可见条带顺序重定位。
template<class Data,class Layout>
Array waterfall_arrays(const Data &m,const std::vector<uint8_t> &in_range,const Layout &layout) {
    constexpr bool liquid=std::is_same_v<Data,swe::WaterfallMesh>;
    size_t count=0,faces=0;
    for (const auto &s:m.strips) if (in_range[s.stream_index]) {
        count+=s.vertex_count;
        faces+=s.index_count;
    }
    Array arrays;
    if (!faces) return arrays;
    if (layout.packed_format && count<65536) return packed_waterfall(m,in_range,layout,count,faces);
    PackedVector3Array vertices,normals;
    PackedVector2Array uv,uv2;
    PackedFloat32Array attributes,tangents;
    PackedInt32Array indices;
    vertices.resize(count);
    normals.resize(count);
    uv.resize(count);
    if constexpr (liquid) uv2.resize(count);
    attributes.resize(4*count);
    tangents.resize(4*count);
    indices.resize(faces);
    auto *pos=vertices.ptrw(),*n=normals.ptrw();
    auto *tex=uv.ptrw(),*tex2=liquid ? uv2.ptrw() : nullptr;
    auto *custom=attributes.ptrw(),*tangent=tangents.ptrw();
    auto *index=indices.ptrw();
    static_assert(sizeof(*pos)==sizeof(m.positions[0]) && sizeof(*tex)==sizeof(m.uvs[0]));
    size_t dst=0;
    for (const auto &s:m.strips) if (in_range[s.stream_index]) {
        const auto v=s.vertex_offset,len=s.vertex_count;
        std::memcpy(pos+dst,m.positions.data()+v,len*sizeof(*pos));
        std::memcpy(n+dst,m.normals.data()+v,len*sizeof(*n));
        std::memcpy(tex+dst,m.uvs.data()+v,len*sizeof(*tex));
        if constexpr (liquid) std::memcpy(tex2+dst,m.uv2s.data()+v,len*sizeof(*tex2));
        std::memcpy(tangent+4*dst,m.tangents.data()+v,len*sizeof(m.tangents[0]));
        std::memcpy(custom+4*dst,m.attributes.data()+v,len*sizeof(m.attributes[0]));
        const auto *src=m.indices.data()+s.index_offset;
        const auto skipped=int32_t(v-dst);
        for (size_t i=0;i<s.index_count;++i) *index++=src[i]-skipped;
        dst+=len;
    }
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX]=vertices;
    arrays[Mesh::ARRAY_NORMAL]=normals;
    arrays[Mesh::ARRAY_TANGENT]=tangents;
    arrays[Mesh::ARRAY_TEX_UV]=uv;
    if constexpr (liquid) arrays[Mesh::ARRAY_TEX_UV2]=uv2;
    arrays[Mesh::ARRAY_CUSTOM0]=attributes;
    arrays[Mesh::ARRAY_INDEX]=indices;
    return arrays;
}
} // namespace

template<class Data>
void GroupWorld::WaterfallDraw::install(GroupWorld &world,const Data &m,Array &arrays,
                                        const char *name,const char *shader_path) {
    if (arrays.is_empty()) {
        clear(world);
        return;
    }
    if (material.is_null()) {
        Ref<Shader> shader=ResourceLoader::get_singleton()->load(shader_path);
        ERR_FAIL_COND_MSG(shader.is_null(),String(U"无法加载离床水流着色器 ")+shader_path);
        material.instantiate();
        material->set_shader(shader);
        world.track_shading(material);
    }
    constexpr bool liquid=std::is_same_v<Data,swe::WaterfallMesh>;
    const auto flags=(uint64_t(Mesh::ARRAY_CUSTOM_RGBA_FLOAT)<<Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT) |
        uint64_t(Mesh::ARRAY_FLAG_USE_DYNAMIC_UPDATE);
    auto *server=RenderingServer::get_singleton();
    const bool packed=arrays.size()==1;
    AABB bounds;
    swe::WaterfallTopology next;
    uint64_t layout=0;
    if (packed) {
        const Dictionary part=arrays[0];
        next={int(part["vertex_count"]),int(part["index_count"]),uint64_t(int64_t(part["index_hash"]))};
        layout=uint64_t(int64_t(part["format"]));
        bounds=part["aabb"];
        base_attributes=part["attribute_data"];
        if (view && layout==packed_format && matches(next)) {
            ++reuses;
            server->mesh_surface_update_vertex_region(rid,0,0,part["vertex_data"]);
            server->mesh_surface_update_attribute_region(rid,0,0,base_attributes);
            view->set_custom_aabb(water_bounds(bounds));
            update_visibility(m,world.waterfall_in_range);
            return;
        }
    } else base_attributes.clear();
    // 不同列数也能复用离树的 ArrayMesh。节点仍持有旧网格，直到新面及布局验妥。
    if (spare.is_valid()) ++recycles;
    const auto mesh=surface(arrays,{},material,flags,spare);
    if (mesh.is_null()) { clear(world); return; }
    ++rebuilds;
    static_cast<swe::WaterfallTopology &>(*this)=next;
    if (!packed || !packed_format || layout!=packed_format) {
        const BitField<RenderingServer::ArrayFormat> format(uint64_t(mesh->surface_get_format(0)));
        const int count=mesh->surface_get_array_len(0);
        vertex_count=count;
        stride=server->mesh_surface_get_format_attribute_stride(format,count);
        uv=server->mesh_surface_get_format_offset(format,count,Mesh::ARRAY_TEX_UV);
        if constexpr (liquid) uv2=server->mesh_surface_get_format_offset(format,count,Mesh::ARRAY_TEX_UV2);
        custom=server->mesh_surface_get_format_offset(format,count,Mesh::ARRAY_CUSTOM0);
        packed_format=server->mesh_surface_get_format_vertex_stride(format,count)==sizeof(Vector3) &&
            server->mesh_surface_get_format_normal_tangent_stride(format,count)==4*sizeof(uint16_t) &&
            server->mesh_surface_get_format_offset(format,count,Mesh::ARRAY_NORMAL)==count*sizeof(Vector3) &&
            server->mesh_surface_get_format_offset(format,count,Mesh::ARRAY_TANGENT)==count*sizeof(Vector3)+2*sizeof(uint16_t)
            ? uint64_t(format) : 0;
        if (!valid(liquid)) {
            clear(world);
            ERR_FAIL_MSG(String(U"离床水流顶点属性布局无效"));
        }
    }
    if (view) spare=view->get_mesh();
    rid=mesh->get_rid();
    // 水幕始终使用同一世界原点，换面时不重复设置节点变换。
    if (view) view->set_mesh(mesh);
    else install_water_mesh(&world,view,name,mesh,Vector3());
    view->set_custom_aabb(packed ? water_bounds(bounds) : mesh->get_custom_aabb());
    visible=view->is_visible();
    update_visibility(m,world.waterfall_in_range);
}

template<class Data>
void GroupWorld::WaterfallDraw::sync(const Data &m,const std::vector<uint8_t> &in_range) {
    if (!view) return;
    // RenderingServer 写入的是连续字节区间，必须连同不变的米制 UV 和液厚一起写回。
    if (m.dirty_first<m.dirty_end) {
        size_t first=0,count=0;
        for (const auto &s:m.strips) if (in_range[s.stream_index]) {
            if (s.vertex_offset<m.dirty_first) first+=s.vertex_count;
            else if (s.vertex_offset<m.dirty_end) count+=s.vertex_count;
        }
        if (count) {
            const int64_t size=int64_t(count)*stride;
            if (bytes.size()!=size) bytes.resize(size);
            auto *dst=bytes.ptrw();
            // 已按真实布局打包的条带复用不变的 UV 和 UV2，再覆盖区间内每个顶点的最新 CUSTOM0。
            const bool packed=base_attributes.size()==int64_t(vertex_count)*stride;
            if (packed) std::memcpy(dst,base_attributes.ptr()+first*stride,size);
            const auto *attr=m.attributes.data();
            for (const auto &s:m.strips) {
                if (!in_range[s.stream_index] || s.vertex_offset<m.dirty_first || s.vertex_offset>=m.dirty_end) continue;
                for (size_t i=s.vertex_offset;i<s.vertex_offset+s.vertex_count;++i,dst+=stride) {
                    if (packed) std::memcpy(dst+custom,attr+i,sizeof(*attr));
                    else swe::pack_waterfall_attribute(dst,*this,m,i);
                }
            }
            RenderingServer::get_singleton()->mesh_surface_update_attribute_region(rid,0,int32_t(first*stride),bytes);
        }
    }
    update_visibility(m,in_range);
}

template<class Data>
void GroupWorld::WaterfallDraw::update_visibility(const Data &m,const std::vector<uint8_t> &in_range) {
    const bool active=std::any_of(m.strips.begin(),m.strips.end(),
            [&](const auto &strip){return in_range[strip.stream_index] && m.attributes[strip.vertex_offset][2]>0.f;});
    if (visible!=active) {
        view->set_visible(active);
        visible=active;
    }
}

swe::MistBuildParams GroupWorld::mist_params() const {
    swe::MistBuildParams params;
    const auto *clock=WorldClock::get_singleton();
    const auto at=focus.is_finite() ? focus : Vector3();
    const auto wind=weather.sample(clock ? clock->get_calendar_day() : 0.,at.x,at.z,at.y);
    params.has_eye=focus.is_finite() && !focus.is_zero_approx();
    params.eye_x=at.x; params.eye_z=at.z;
    params.wind_x=wind.wind_x;
    params.wind_z=wind.wind_z;
    return params;
}

void GroupWorld::mount_waterfalls(Array &liquid,Array &mist) {
    if (liquid.is_empty() && mist.is_empty()) {
        clear_waterfalls();
        return;
    }
    const auto start=Clock::now();
    waterfall_draw.install(*this,waterfalls.mesh,liquid,"Waterfalls","res://shaders/waterfall.gdshader");
    waterfall_liquid_ms=elapsed_ms(start);
    const auto middle=Clock::now();
    mist_draw.install(*this,waterfalls.mist_mesh,mist,"WaterfallMist","res://shaders/waterfall_mist.gdshader");
    waterfall_mist_ms=elapsed_ms(middle);
    update_spray_zones();
}

void GroupWorld::install_waterfalls() {
    if (waterfalls.mesh.indices.empty() && waterfalls.mist_mesh.indices.empty()) {
        clear_waterfalls();
        return;
    }
    const auto params=mist_params();
    waterfalls.mesh.apply_wind(params.wind_x,params.wind_z);
    waterfalls.build_mist(params);
    select_waterfalls(waterfalls,focus,river_radius,waterfall_in_range);
    auto liquid=waterfall_arrays(waterfalls.mesh,waterfall_in_range,WaterfallLayout{});
    auto mist=waterfall_arrays(waterfalls.mist_mesh,waterfall_in_range,WaterfallLayout{});
    mount_waterfalls(liquid,mist);
}

namespace {
bool needs_mist(const std::vector<swe::FreeFallStream> &falls,const std::vector<swe::StripRange> &strips,
                const swe::MistBuildParams &params) {
    size_t next=0;
    for (size_t i=0;i<falls.size();++i) {
        if (next<strips.size() && strips[next].stream_index==i) ++next;
        else if (params.accepts(falls[i])) return true;
    }
    return false;
}
} // namespace

// 仅持有不可变发布帧和独立的断面副本，不借用 World、节点、材质或 GPU 资源。
struct GroupWorld::WaterfallWork {
    std::shared_ptr<const swe::DynamicWaterSnapshot> frame;
    swe::WaterfallBatch batch;
    std::vector<uint8_t> in_range;
    Array liquid,mist;
    // 后台保留最后验收的断面与本次候选，前台只在帧和视距校验通过后交换。
    std::vector<swe::Waterfall> accepted,candidate;
    bool has_accepted=false;
    double weather_time=-1.;
    Vector3 weather_eye;
    swe::MistBuildParams params;
    WaterfallLayout water_layout,mist_layout;
    Vector3 eye;
    double radius=0.;
    int island=-1;
    bool topology=false,rebuild_mist=false;
    // 前锋变化通常只移动原顶点。在工作线程验证索引签名并拆包，挂树时分别复核当前布局。
    struct Motion {
        swe::WaterfallTopology installed;
        PackedByteArray positions,attributes;
        AABB bounds;
        bool ready=false;
        void prepare(const Array &surface,const WaterfallLayout &layout) {
            if (surface.size()!=1) return;
            const Dictionary part=surface[0];
            if (layout.packed_format!=uint64_t(int64_t(part["format"])) ||
                !installed.matches({int(part["vertex_count"]),int(part["index_count"]),uint64_t(int64_t(part["index_hash"]))}))
                return;
            positions=part["vertex_data"];
            attributes=part["attribute_data"];
            bounds=part["aabb"];
            ready=true;
        }
        bool fits(const WaterfallDraw &draw,const WaterfallLayout &layout) const {
            return ready && draw.view && installed.matches(draw) && layout.packed_format==draw.packed_format;
        }
        template<class Data>
        void upload(WaterfallDraw &draw,const Data &mesh,const std::vector<uint8_t> &visible) const {
            auto *server=RenderingServer::get_singleton();
            server->mesh_surface_update_vertex_region(draw.rid,0,0,positions);
            draw.base_attributes=attributes;
            server->mesh_surface_update_attribute_region(draw.rid,0,0,draw.base_attributes);
            draw.view->set_custom_aabb(water_bounds(bounds));
            draw.update_visibility(mesh,visible);
            ++draw.reuses;
        }
    } sheet,spray;
    double worker_ms=0.;
    std::atomic<bool> prepared{false};

    void prepare() {
        const auto start=Clock::now();
        // 只复制上次的轮廓，沿用 S1A 的几何身份判断。原网格留在主线程，属性变化时就地更新。
        batch.field.falls=accepted;
        batch.mesh.strips.clear(); // 复用的是上一批存储，旧条带不能索引新断面。
        sheet.ready=spray.ready=false;
        topology=batch.accept(island,frame->waterfalls)==Change::topology;
        const auto &falls=batch.field.falls;
        candidate=falls;
        select_waterfalls(batch,eye,radius,in_range);
        if (topology) {
            batch.mesh.apply_wind(params.wind_x,params.wind_z);
            liquid=waterfall_arrays(batch.mesh,in_range,water_layout);
            sheet.prepare(liquid,water_layout);
            rebuild_mist=true;
        } else {
            // 停水时保留旧条带跟随强度消退。若恰在停水时重建过，开闸后只补建雾帘。
            rebuild_mist=needs_mist(falls,batch.mist_mesh.strips,params);
        }
        if (rebuild_mist) {
            batch.build_mist(params);
            mist=waterfall_arrays(batch.mist_mesh,in_range,mist_layout);
            spray.prepare(mist,mist_layout);
        }
        worker_ms=elapsed_ms(start);
        prepared.store(true,std::memory_order_release);
    }
};

void GroupWorld::update_waterfalls() {
    if (waterfall_job) return; // 同时至多一份；收件时再对照最新发布帧
    const auto start=Clock::now();
    const auto &fresh=dynamic_frame->waterfalls;
    const auto &prior=waterfalls.field.falls;
    bool unchanged=false;
    const bool same=waterfalls.same_sections(fresh,unchanged);
    if (same && unchanged && spray_settled && dynamic_frame->sim_time_s>=spray_time) {
        // 窗口在内陆时常常只有河湖在演化。崖口与湿痕都未变，只同步计时基准。
        spray_time=dynamic_frame->sim_time_s;
        const double scan_ms=elapsed_ms(start);
        record_waterfall_update(Change::none,scan_ms,scan_ms,0.);
        return;
    }
    swe::MistBuildParams gate;
    if (same && !needs_mist(fresh.falls,waterfalls.mist_mesh.strips,gate)) {
        const auto change=waterfalls.refresh_attributes(fresh);
        const double scan_ms=elapsed_ms(start);
        if (change==Change::attributes) {
            waterfalls.mist_mesh.update_attributes(waterfalls.field.falls);
            waterfall_draw.sync(waterfalls.mesh,waterfall_in_range);
            mist_draw.sync(waterfalls.mist_mesh,waterfall_in_range);
            ++waterfall_uploads;
        }
        update_spray_zones();
        record_waterfall_update(change,elapsed_ms(start),scan_ms,0.);
        return;
    }
    const auto key=job_key(JobKind::SWE,JobPool::id_of(swe::stripe_keys(1)));
    waterfall_queue=landfall_pool ? landfall_pool.get() : pool.get();
    // 双缓冲，旧几何容量留给下一次重建，避免在挂树帧释放整批数据。提交至收件间只由该任务写。
    if (!waterfall_back) waterfall_back=std::make_shared<WaterfallWork>();
    auto &work=*waterfall_back;
    work.frame=dynamic_frame;
    work.prepared.store(false,std::memory_order_relaxed);
    if (!work.has_accepted) work.accepted=prior;
    work.batch.mist_mesh.strips=waterfalls.mist_mesh.strips;
    // 局部天气场的空间尺度远大于一格。倒带、跨格或间隔一秒时重新采风。
    const double now=dynamic_frame->sim_time_s;
    if (work.weather_time<0. || now<work.weather_time || now-work.weather_time>=1. ||
        !focus.is_finite() || work.weather_eye.distance_squared_to(focus)>4.f) {
        work.params=mist_params();
        work.weather_time=now;
        work.weather_eye=focus;
    }
    work.eye=focus; work.radius=river_radius; work.island=dynamic_island;
    work.water_layout=waterfall_draw; work.mist_layout=mist_draw;
    work.sheet.installed=waterfall_draw; work.spray.installed=mist_draw;
    const bool queued=waterfall_queue->submit(key,0.,[task=waterfall_back]() -> std::unique_ptr<JobResult> {
        task->prepare();
        return {};
    });
    ERR_FAIL_COND_MSG(!queued,String(U"离床水流任务投递失败"));
    waterfall_job=key;
    if (!is_processing_internal()) set_process_internal(true);
    waterfall_dispatch_ms=elapsed_ms(start);
}

void GroupWorld::_notification(int what) {
    if (what!=NOTIFICATION_INTERNAL_PROCESS || !waterfall_job) return;
    const auto start=Clock::now();
    // 备料期间免去对共享任务池的锁竞争。仍由池确认 DONE，并按原键领取。
    if (!waterfall_back->prepared.load(std::memory_order_acquire) ||
            waterfall_queue->state(waterfall_job)!=JobPool::State::DONE) {
        waterfall_dispatch_ms+=elapsed_ms(start);
        return;
    }
    waterfall_queue->run_now(waterfall_job);
    waterfall_job=0;
    const auto received=waterfall_back; // 空批次回收视图时也持有到读数结算完成。
    auto &work=*received;
    const auto frame=std::move(work.frame);
    if (!dynamic_frame || !dynamic_water) return;
    // 等待期间可能瞬移、换档或切换远景。旧帧不覆盖新帧，也不应用旧的索引映射。
    const auto &ready=work.batch.field.falls;
    const bool range_ok=(focus==work.eye && river_radius==work.radius) || std::equal(ready.begin(),ready.end(),work.in_range.begin(),work.in_range.end(),
        [&](const auto &f,uint8_t selected){return waterfall_in_view(f,focus,river_radius)==bool(selected);});
    if (frame!=dynamic_frame || !range_ok ||
            (!work.topology && work.in_range!=waterfall_in_range)) {
        update_waterfalls();
        return;
    }
    work.accepted.swap(work.candidate);
    work.has_accepted=true;
    auto change=Change::none;
    const double scan_ms=waterfall_dispatch_ms+elapsed_ms(start);
    const bool moving=work.sheet.fits(waterfall_draw,work.water_layout) && work.in_range==waterfall_in_range;
    if (work.topology && !moving) {
        change=Change::topology;
        std::swap(waterfalls,work.batch);
        waterfall_in_range.swap(work.in_range);
        // 液核的列数可能改变而雾帘仍可原位更新。两份布局独立核验，保留原挂树计时。
        if (work.spray.fits(mist_draw,work.mist_layout)) {
            const auto begin=Clock::now();
            waterfall_draw.install(*this,waterfalls.mesh,work.liquid,"Waterfalls","res://shaders/waterfall.gdshader");
            waterfall_liquid_ms=elapsed_ms(begin);
            const auto middle=Clock::now();
            work.spray.upload(mist_draw,waterfalls.mist_mesh,waterfall_in_range);
            waterfall_mist_ms=elapsed_ms(middle);
            update_spray_zones();
        } else mount_waterfalls(work.liquid,work.mist);
    } else {
        waterfalls.field.falls.swap(work.batch.field.falls);
        const auto &falls=waterfalls.field.falls;
        if (moving) std::swap(waterfalls.mesh,work.batch.mesh);
        else waterfalls.mesh.update_attributes(falls);
        if (moving || waterfalls.mesh.dirty_end) {
            change=Change::attributes;
            if (moving) work.sheet.upload(waterfall_draw,waterfalls.mesh,waterfall_in_range);
            else waterfall_draw.sync(waterfalls.mesh,waterfall_in_range);
            ++waterfall_uploads;
        }
        if (work.rebuild_mist) {
            std::swap(waterfalls.mist_mesh,work.batch.mist_mesh);
            if (work.spray.fits(mist_draw,work.mist_layout))
                work.spray.upload(mist_draw,waterfalls.mist_mesh,waterfall_in_range);
            else mist_draw.install(*this,waterfalls.mist_mesh,work.mist,"WaterfallMist","res://shaders/waterfall_mist.gdshader");
        } else {
            waterfalls.mist_mesh.update_attributes(falls);
            mist_draw.sync(waterfalls.mist_mesh,waterfall_in_range);
        }
        update_spray_zones();
    }
    record_waterfall_update(change,waterfall_dispatch_ms+elapsed_ms(start),scan_ms,work.worker_ms);
}

void GroupWorld::record_waterfall_update(Change change,double ms,double scan_ms,double worker_ms) {
    ++waterfall_updates;
    waterfall_update_ms=ms;
    waterfall_total_ms+=waterfall_update_ms;
    if (waterfall_update_ms>waterfall_peak_ms) {
        waterfall_peak_ms=waterfall_update_ms;
        waterfall_peak_time=dynamic_frame->sim_time_s;
        waterfall_peak_kind=int(change);
        waterfall_peak_liquid_ms=change==Change::topology ? waterfall_liquid_ms : 0.;
        waterfall_peak_mist_ms=change==Change::topology ? waterfall_mist_ms : 0.;
        waterfall_peak_worker_ms=worker_ms;
        waterfall_peak_scan_ms=scan_ms;
    }
}

void GroupWorld::set_focus(const Vector3 &p_focus) {
    focus=p_focus;
    // 静态岛和停钟移窗也要重选远景条带和近处崖壁。
    if (!loaded || loading || (waterfalls.mesh.indices.empty() && waterfalls.mist_mesh.indices.empty()) ||
        !is_inside_tree()) return;
    if (spray_focus.is_finite() && focus.is_finite() && focus.distance_squared_to(spray_focus)<16.f &&
            get_global_transform().is_equal_approx(spray_transform)) return;
    const auto &falls=waterfalls.field.falls;
    for (size_t i=0;i<falls.size();++i) if (bool(waterfall_in_range[i])!=waterfall_in_view(falls[i],focus,river_radius)) {
        install_waterfalls();
        return;
    }
    update_spray_zones();
}

void GroupWorld::update_spray_zones() {
    const Ref<ShaderMaterial> ground=ground_material;
    if (!waterfall_draw.view || ground.is_null()) return;
    const double now=dynamic_frame ? dynamic_frame->sim_time_s : 0.;
    const bool reset=spray_time<0. || now<spray_time;
    const double dt=reset ? 0. : now-spray_time;
    spray_time=now;
    spray_settled=true;
    spray_focus=focus;
    const Transform3D transform=get_global_transform();
    const bool moved=!transform.is_equal_approx(spray_transform);
    spray_transform=transform;
    const bool has_focus=focus.is_finite() && !focus.is_zero_approx();
    const auto rise=real_t(-std::expm1(-dt/4.)),dry=real_t(-std::expm1(-dt/300.));
    std::array<SprayZone,8> nearest{};
    std::array<float,8> distances{};
    std::array<bool,8> matched{};
    int count=0;
    auto insert=[&](const SprayZone &zone) {
        const float distance=has_focus ? focus.distance_squared_to(zone.lip) : 0.f;
        int k=count;
        while (k>0 && distance<distances[k-1]) --k;
        if (k==int(nearest.size())) return;
        count=std::min(count+1,int(nearest.size()));
        for (int j=count-1;j>k;--j) {
            distances[j]=distances[j-1];
            nearest[j]=nearest[j-1];
        }
        distances[k]=distance;
        nearest[k]=zone;
    };
    for (const auto &f:waterfalls.field.falls) {
        if (!(f.flow>0. && f.strength>0. && f.drop>0.)) continue;
        SprayZone zone;
        zone.island=f.island; zone.reach=f.reach;
        zone.lip=Vector3(real_t(f.x),real_t(f.y+f.lift),real_t(f.z));
        zone.normal=Vector3(real_t(f.nx),0,real_t(f.nz)).normalized();
        zone.drop=real_t(f.drop);
        zone.radius=real_t(std::clamp(.55*f.width+.7*std::sqrt(f.drop),4.,36.));
        const double power=f.flow*f.drop;
        const float target=real_t(std::sqrt(power/(power+100.)));
        zone.wet=target;
        // 天然口按河段匹配，人工口按同岛相邻湿格匹配。排序变化不能交换两条水痕。
        for (int i=0;!reset && i<spray_count;++i) {
            const auto &old=spray_zones[i];
            if (matched[i] || old.island!=f.island || old.reach!=f.reach ||
                    (f.reach<0 && old.lip.distance_squared_to(zone.lip)>16.f)) continue;
            matched[i]=true;
            zone.wet=old.wet+(target-old.wet)*(target>old.wet ? rise : dry);
            if (std::abs(zone.wet-target)>.0001f) spray_settled=false;
            break;
        }
        insert(zone);
    }
    // 撤走溢口、完全断流后，原地保留还没有风干的近处痕迹。
    if (!reset) for (int i=0;i<spray_count;++i) if (!matched[i]) {
        auto zone=spray_zones[i];
        zone.wet*=1.f-dry;
        if (zone.wet>.001f) {
            insert(zone);
            spray_settled=false;
        }
    }
    const bool recount=reset || count!=spray_count;
    // 湿润度逐步积分。与上次实际下发值比较，积累不足 2 cm 的水位变化和不足千分之一的湿差。
    bool changed=recount || moved,lip_changed=changed;
    for (int i=0;!lip_changed && i<count;++i) {
        const auto &a=spray_uploaded[i],&b=nearest[i];
        lip_changed=a.lip.distance_squared_to(b.lip)>=.0004f || a.radius!=b.radius;
        changed=changed || lip_changed || a.normal!=b.normal || a.drop!=b.drop || std::abs(a.wet-b.wet)>=.001f;
    }
    spray_zones=nearest;
    spray_count=count;
    if (!changed) return;
    PackedVector4Array a,b;
    a.resize(8); b.resize(8);
    auto *centers=a.ptrw(),*normals=b.ptrw();
    for (int i=0;i<count;++i) {
        const auto &zone=nearest[i];
        const Vector3 p=transform.xform(zone.lip);
        const Vector3 n=transform.basis.xform(zone.normal);
        const Vector2 dir=Vector2(n.x,n.z).normalized();
        centers[i]=Vector4(p.x,p.y,p.z,zone.radius);
        normals[i]=Vector4(dir.x,p.y-zone.drop,dir.y,zone.wet);
        spray_uploaded[i].normal=zone.normal;
        spray_uploaded[i].drop=zone.drop;
        spray_uploaded[i].wet=zone.wet;
    }
    ground->set_shader_parameter(spray_b_key,b);
    if (!lip_changed) return;
    spray_uploaded=nearest;
    ground->set_shader_parameter(spray_a_key,a);
    if (recount) ground->set_shader_parameter("spray_zone_count",count);
    // 只让真正临近翻唇的超临界水面卷气，普通快流保持原淡水光学。
    for (const auto &material:{body_water_material,dynamic_draw.water_material}) if (material.is_valid()) {
        material->set_shader_parameter(lip_key,a);
        if (recount) material->set_shader_parameter("water_lip_count",count);
    }
}

void GroupWorld::clear_waterfalls() {
    if (waterfall_job) {
        waterfall_queue->drain_range(waterfall_job,waterfall_job+1);
        waterfall_job=0;
    }
    if (is_processing_internal()) set_process_internal(false);
    waterfall_back.reset();
    waterfall_draw.clear(*this);
    mist_draw.clear(*this);
    const Ref<ShaderMaterial> ground=ground_material;
    if (ground.is_valid()) ground->set_shader_parameter("spray_zone_count",0);
    for (const auto &material:{body_water_material,dynamic_draw.water_material})
        if (material.is_valid()) material->set_shader_parameter("water_lip_count",0);
    spray_count=0;
    spray_time=-1.;
    spray_settled=false;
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
    stats["render_pending"]=waterfall_job!=0;
    stats["falls"]=rows;
    stats["updates"]=waterfall_updates;
    stats["uploads"]=waterfall_uploads;
    stats["liquid_rebuilds"]=waterfall_draw.rebuilds;
    stats["liquid_reuses"]=waterfall_draw.reuses;
    stats["liquid_recycles"]=waterfall_draw.recycles;
    stats["mist_rebuilds"]=mist_draw.rebuilds;
    stats["mist_reuses"]=mist_draw.reuses;
    stats["mist_recycles"]=mist_draw.recycles;
    stats["attribute_stride"]=waterfall_draw.stride;
    stats["mist_attribute_stride"]=mist_draw.stride;
    stats["full_triangles"]=int64_t(waterfalls.mesh.indices.size()/3);
    stats["full_mist_triangles"]=int64_t(waterfalls.mist_mesh.indices.size()/3);
    Array mist_reaches;
    for (const auto &strip:waterfalls.mist_mesh.strips)
        if (waterfall_in_range[strip.stream_index]) mist_reaches.push_back(waterfalls.field.falls[strip.stream_index].reach);
    stats["mist_reaches"]=mist_reaches;
    stats["spray_zone_count"]=spray_count;
    stats["last_ms"]=waterfall_update_ms;
    stats["peak_ms"]=waterfall_peak_ms;
    stats["mean_ms"]=waterfall_updates ? waterfall_total_ms/double(waterfall_updates) : 0.;
    stats["peak_scan_ms"]=waterfall_peak_scan_ms;
    stats["peak_worker_ms"]=waterfall_peak_worker_ms;
    stats["peak_mount_ms"]=waterfall_peak_liquid_ms;
    stats["peak_mist_ms"]=waterfall_peak_mist_ms;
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
    // 静态材质排除框与动态材质保留框始终来自同一份未弯曲坐标。
    // 恰好整块覆盖时静态实例已隐藏，抖动带移到有双方几何的外裙上。
    const float offset=water_border_offset(clip,river_mesh_rules.chunk_m);
    for (const auto &material:{body_water_material,far_water_material,dynamic_draw.water_material}) {
        if (material.is_null()) continue;
        material->set_shader_parameter(material==dynamic_draw.water_material ? "dynamic_water_keep" : "dynamic_water_clip",clip);
        material->set_shader_parameter("dynamic_water_border_offset",offset);
    }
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
        // 工作线程只持有只读天气副本，按水段的世界坐标和物理钟采样，不借用场景树。
        if (dynamic_water && (!wet_revision || dynamic_frame->sim_time_s==dynamic_frame->window_start_s)) {
            const double day=dynamic_frame->calendar_day-dynamic_frame->sim_time_s/86400.;
            dynamic_water->set_flight_wind([wx=std::make_shared<const WeatherModel>(weather),day]
                    (swe::FlightVector p,double time) {
                const auto w=wx->sample(day+time/86400.,p.x,p.z,p.y);
                return swe::FlightVector{w.wind_x,0.,w.wind_z};
            });
        }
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
        draw.water_material->set_shader_parameter("dynamic_water_keep",draw.clip);
        draw.water_material->set_shader_parameter("dynamic_water_border_offset",
                water_border_offset(draw.clip,river_mesh_rules.chunk_m));
        draw.water_material->set_shader_parameter("water_lips",body_water_material->get_shader_parameter("water_lips"));
        draw.water_material->set_shader_parameter("water_lip_count",spray_count);
        track_shading(draw.water_material);
    }
    const double fx=focus.is_finite() ? double(focus.x) : std::numeric_limits<double>::quiet_NaN();
    const double fz=focus.is_finite() ? double(focus.z) : std::numeric_limits<double>::quiet_NaN();
    const auto body=terrain.get_island_body_at(dynamic_island);
    const auto outside=[&](double x,double z)->std::optional<double> {
        const auto macro=frame.macro.read(x,z);
        if (frame.macro.state && (!macro || macro->depth_m<.02)) return {};
        if (body && body->body) {
            const auto sf=body->body->sample_hydraulic_surface(x,z);
            if (sf.coast_dist_m<=0.) return {};
            const auto w=island_body_water_at(*body,x,z,sf,sf.ground_y);
            if (w.has_source && w.depth>=.02) return w.stage;
        }
        if (macro) return macro->stage_m;
        return {};
    };
    const auto m=swe::build_dynamic_water_mesh(frame,fx,fz,outside);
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
    if (!keep_shore) clear_waterfalls();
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
