// UV 是横向米数（大滴为归一化侧距）与在途年龄。UV2 为 k、竖向速度。
// CUSTOM0 与贴床淡水共用水平速度、负卷气率和光学厚度，CUSTOM1 为层、质量份额、密度和有效位。
shader_type spatial;
render_mode blend_mix, cull_disabled, depth_draw_never, specular_schlick_ggx;

#include "res://shaders/planet_curve.gdshaderinc"
#include "res://shaders/weather.gdshaderinc"
#include "res://shaders/shore_contact.gdshaderinc"
#define ISLAND_FRESHWATER
#include "res://shaders/water_optics.gdshaderinc"

uniform vec3 ice_color : source_color = vec3(0.80, 0.87, 0.92);
uniform float ice_small_depth = 1.2;
varying float v_ice;
varying vec3 v_flat;
varying vec4 v_column;
varying vec4 v_group;

void vertex() {
    v_flat = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    v_column = CUSTOM0;
    v_group = CUSTOM1;
    v_ice = freshwater_ice(v_column, v_flat.y, ice_small_depth);
    VERTEX += planet_visual(v_flat) - v_flat;
    NORMAL = planet_visual_normal(v_flat, NORMAL);
    TANGENT = planet_visual_normal(v_flat, TANGENT);
    BINORMAL = planet_visual_normal(v_flat, BINORMAL);
    if (v_group.w == 0.0) VERTEX = vec3(0.0);
}

void fragment() {
    if (v_group.w < 0.5 || v_group.y <= 0.0) discard;
    float vertical;
    float gap = water_scene_gap(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, INV_VIEW_MATRIX, vertical);
    float scale = max(abs(v_flat.x), max(abs(v_flat.y), abs(v_flat.z)));
    float contact = water_contact_visibility(gap, scale, VERTEX);
    if (contact <= 0.0) discard;
    float speed = length(vec3(v_column.xy, UV2.y));
    float age = UV.y;
    float height = max(0.0, -UV2.y * age * 0.5);
    float clock_s = age - water_time;
    float broken = 1.0 - v_group.y;
    bool drops = v_group.x > 1.5;
    float lateral = drops ? UV.x * v_column.w : UV.x;
    // 以年龄为纵向坐标，等时纹理随真实速度拉长。世界相位只在离床之后过渡。
    float roll = drops ? 1.0 : smoothstep(0.0, max(0.05, v_column.w), height);
    vec2 path = vec2(lateral, clock_s);
    float coarse = wx_value(path * vec2(1.7, 2.3));
    vec2 streak = path * vec2(6.3, 5.1) + vec2(0.55 * coarse, 0.0);
    vec2 pixel_size = fwidth(streak);
    float detail = 1.0 - smoothstep(0.25, 0.85, max(pixel_size.x, pixel_size.y));
    float filament = mix(coarse, wx_value(streak), 0.78 * detail);
    vec2 waves = vec2(0.0);
    float motion = 1.0;
    vec2 dp = fwidth(v_flat.xz);
    if (roll < 1.0) {
        waves = freshwater_waves(v_flat.xz, v_column.xy, max(dp.x, dp.y), motion);
    }
    float depth = mix(min(v_column.w, vertical), v_column.w, roll);
    float shallow = mix(freshwater_edge(v_flat.xz, depth, max(dp.x, dp.y)), 1.0, roll);
    float ice = v_ice * (1.0 - roll);
    vec2 ripples = waves * mix(0.38, 1.0, motion) * shallow * (1.0 - ice);
    vec2 fibers = vec2(0.18 * (filament - 0.5), 0.09 * (coarse - 0.5));
    NORMAL_MAP = water_finite_ripple(mix(ripples, fibers, roll), max(depth, roll * 0.12));
    float air = drops ? 0.0 : freshwater_air(v_flat.xz, v_column.xy, -v_column.z, UV2.x);
    air = mix(air, mix(0.38, 0.92, filament), drops ? 1.0 : roll * broken);
    float rough = 0.16 + 0.065 * motion + 0.055 * (1.0 - shallow);
    float spec = 0.36;
    vec3 n = normalize(NORMAL);
    vec2 refract_uv = (n.xy + fibers) * min(0.012, 0.18 * depth / max(1.0, -VERTEX.z)) * roll;
    vec3 albedo;
    vec3 emission;
    float opacity;
    water_optics_shade(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, n, VIEW,
        gap, depth, true, refract_uv, air, 0.0, rough, spec, albedo, emission, opacity);
    float coverage = contact * shallow;
    if (drops) {
        float edge = 1.0 - smoothstep(0.45, 1.0, abs(UV.x));
        float clumps = smoothstep(0.42, 0.76, filament + 0.12 * coarse);
        float optical = 1.0 - exp(-500.0 * v_group.z * v_column.w);
        coverage *= edge * optical * mix(0.16, 1.0, clumps) * smoothstep(0.0, 1.5, speed);
    } else {
        float tear = smoothstep(0.16, 0.65, filament);
        coverage *= sqrt(v_group.y) * mix(1.0, tear, broken * roll);
    }
    ALBEDO = mix(albedo, ice_color, ice);
    EMISSION = emission * (1.0 - ice);
    ALPHA = mix(opacity, 1.0, ice) * coverage;
    ROUGHNESS = mix(rough, 0.3, ice);
    SPECULAR = spec;
}
