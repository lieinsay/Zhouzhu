// 液核 UV 为横向米数和年龄。滴群 UV 为归一化侧距和弧长，年龄存入 CUSTOM1.w - 1。
// CUSTOM1.z 在液核表示发射面可见度，在滴群表示液相体积分数。
// 液核 CUSTOM1.w - 1 是自由前锋年龄，零为已触地或与下一段连续。
shader_type spatial;
render_mode blend_mix, cull_disabled, depth_draw_never, specular_schlick_ggx;

#include "res://shaders/planet_curve.gdshaderinc"
#include "res://shaders/weather.gdshaderinc"
#include "res://shaders/waterfall_spray.gdshaderinc"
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
    if (v_group.x > 1.5) {
        // 滴群半宽决定雾滴光程，不作为玻璃液层厚度。团、舌、细滴各用不同
        // 的纵横尺度，沿实际发射时刻输运，避免从唇口到末端拉一根等宽亮线。
        float age = v_group.w - 1.0;
        vec2 flow = vec2(UV.x * v_column.w, age - water_time);
        float clump = spray_noise(flow * vec2(0.94, 5.8));
        vec2 offset = vec2(clump - 0.5, 0.26 * flow.x);
        float tongue = spray_noise(flow * vec2(2.8, 12.6) + 1.35 * offset);
        float beads = spray_noise(flow * vec2(8.4, 38.0) + vec2(1.6 * tongue, 0.6 * clump));
        float breakup = dot(vec3(clump, tongue, beads), vec3(0.43, 0.35, 0.22));
        float view_y = (mat3(INV_VIEW_MATRIX) * VIEW).y;
        float envelope = spray_envelope(UV, breakup, dot(normalize(NORMAL), VIEW), view_y);
        float optical = 1.0 - exp(-500.0 * v_group.z * v_column.w);
        float fill = smoothstep(0.31, 0.72, breakup);
        vec3 tint = mix(vec3(0.45, 0.63, 0.72), vec3(0.85, 0.93, 0.98), fill);
        NORMAL_MAP = vec3(0.5, 0.5, 1.0);
        ALBEDO = tint * 0.63;
        EMISSION = tint * (1.0 - 0.93 * wx_misc.y) * (0.22 + 0.18 * beads);
        ROUGHNESS = 0.56;
        SPECULAR = 0.12;
        ALPHA = contact * envelope * optical * (0.05 + 0.63 * fill);
    } else {
        float height = max(0.0, -UV2.y * UV.y * 0.5);
        float roll = smoothstep(0.0, max(0.08, v_column.w), height);
        float broken = clamp(1.0 - v_group.y, 0.0, 1.0);
        vec2 flow = vec2(UV.x, UV.y - water_time);
        float coarse = spray_noise(flow * vec2(1.25, 4.5));
        float filament = spray_noise(flow * vec2(4.2, 11.0) + vec2(coarse, 0.31 * flow.x));
        float motion = 1.0;
        vec2 dp = fwidth(v_flat.xz);
        float pixel = max(dp.x, dp.y);
        vec2 waves = vec2(0.0);
        if (roll < 1.0) waves = freshwater_waves(v_flat.xz, v_column.xy, pixel, motion);
        float depth = mix(min(v_column.w, vertical), v_column.w, roll);
        float shallow = mix(freshwater_edge(v_flat.xz, depth, pixel), 1.0, roll);
        float ice = v_ice * (1.0 - roll);
        vec2 ripples = waves * mix(0.38, 1.0, motion) * shallow * (1.0 - ice);
        vec2 fibers = vec2(filament - 0.5, coarse - 0.5) * (0.055 + 0.12 * broken);
        NORMAL_MAP = water_finite_ripple(mix(ripples, fibers, roll), max(depth, roll * 0.12));
        float air = freshwater_air(v_flat.xz, v_column.xy, -v_column.z, UV2.x);
        air = mix(air, min(air, 0.12 + broken * (0.4 + 0.42 * filament)), roll);
        float rough = 0.16 + 0.065 * motion + 0.055 * (1.0 - shallow);
        float spec = 0.36;
        vec3 n = normalize(NORMAL);
        vec2 refract_uv = (n.xy + fibers) * min(0.012, 0.18 * depth / max(1.0, -VERTEX.z)) * roll;
        vec3 albedo;
        vec3 emission;
        float opacity;
        water_optics_shade(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, n, VIEW,
            gap, depth, true, refract_uv, air, 0.0, rough, spec, albedo, emission, opacity);
        // 即使折射分支显式采样背景，也不能让已破碎成薄膜的液核遮满该像素。
        float film = mix(1.0, smoothstep(0.00008, 0.0018, depth), roll);
        float tear = mix(1.0, smoothstep(0.13, 0.67, filament), broken * roll);
        // 只在真实自由前锋内侧打散最后几厘米。首排和连续历史交接线保持全覆盖。
        float front = v_group.w - 1.0;
        float tip = 1.0;
        if (front > 0.0) {
            float speed = max(0.5, length(vec3(v_column.xy, UV2.y)));
            float span = min(0.07 * front, (0.035 + 0.12 * filament) / speed);
            tip = smoothstep(0.0, span, front - UV.y);
        }
        float coverage = contact * shallow * v_group.z * film * tear * tip * sqrt(v_group.y);
        ALBEDO = mix(albedo, ice_color, ice);
        EMISSION = emission * (1.0 - ice);
        ALPHA = mix(opacity, 1.0, ice) * coverage;
        ROUGHNESS = mix(rough, 0.3, ice);
        SPECULAR = spec;
    }
}
