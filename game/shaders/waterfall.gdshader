// 液核 UV 为有符号相对横距和真实水龄，湿周横距保留弧长（米）。
// CUSTOM1.w − 1 为 2 × 形态编号 + 纵向进度，接力截面不做端部淡出。
// 滴群 UV 为归一化横距和弧长，CUSTOM1.z 为液相体积分数，w − 1 为物理水龄。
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
    planet_curve_frame(MODEL_MATRIX, v_flat, VERTEX, NORMAL, TANGENT, BINORMAL);
    // 空槽已在打包时整面共点退化，禁止按单顶点标志移到原点。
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
        float optical = 1.0 - exp(-760.0 * v_group.z * v_column.w);
        // 大滴的相位按发射年龄输运，亚像素处连续回归平均覆盖率。
        vec2 seed = flow * vec2(22.0, 83.0) + vec2(tongue, clump);
        float grain = spray_noise(seed);
        vec2 drop = (fract(seed) - vec2(0.5)) * vec2(2.4, 1.5);
        float beads_near = (1.0 - smoothstep(0.24, 0.62, length(drop))) * smoothstep(0.3, 0.63, grain);
        float lod = smoothstep(0.18, 0.95, length(fwidth(seed)));
        float fill = smoothstep(0.25, 0.68, breakup) * mix(0.35 + beads_near, 0.83, lod);
        vec3 tint = mix(vec3(0.45, 0.63, 0.72), vec3(0.85, 0.93, 0.98), fill);
        NORMAL_MAP = vec3(0.5, 0.5, 1.0);
        ALBEDO = tint * 0.63;
        EMISSION = tint * (1.0 - 0.93 * wx_misc.y) * (0.08 + 0.12 * beads);
        ROUGHNESS = 0.56;
        SPECULAR = 0.12;
        ALPHA = contact * envelope * optical * min(0.81, 0.08 + 0.84 * fill);
    } else {
        // 液核有背面与封边，只让朝向相机的界面贡献一次折射。
        if (!FRONT_FACING) discard;
        float code = v_group.w - 1.0;
        float kind = floor(0.5 * code + 0.0001);
        float along = clamp(code - 2.0 * kind, 0.0, 1.0);
        bool packet = kind == 1.0;
        bool rim = kind == 2.0 || kind == 4.0;
        bool deep = kind >= 3.0;
        float height = max(0.0, -UV2.y * UV.y * 0.5);
        float thickness = max(0.0, v_column.w);
        float roll = packet ? 1.0 : smoothstep(0.0, max(0.055, 0.64 * thickness), height);
        float broken = clamp(1.0 - v_group.y, 0.0, 1.0);
        float speed = length(vec3(v_column.xy, UV2.y));
        float entrained = smoothstep(0.6, 3.4, speed / sqrt(9.81 * max(0.035, thickness)));
        // 慢尺度决定湿舌和缺口，快尺度随发射相位输运，远处退到解析平均值。
        float lateral = rim ? UV.x : 2.6 * UV.x;
        vec2 flow = vec2(lateral, UV.y - water_time);
        float bank = spray_noise(flow * vec2(0.94, 1.6));
        float warp = spray_noise(flow * vec2(1.8, 4.5) + vec2(0.64 * bank, 0.0));
        float strand = spray_noise(flow * vec2(4.5, 5.6) + vec2(0.77 * warp, bank));
        float thread = spray_noise(flow * vec2(11.7, 15.0) + vec2(1.5 * strand, 0.41 * warp));
        float filament = smoothstep(0.22, 0.78, 0.30 * warp + 0.49 * strand + 0.21 * thread);
        float motion = 1.0;
        vec2 dp = fwidth(v_flat.xz);
        float pixel = max(dp.x, dp.y);
        vec2 waves = vec2(0.0);
        if (roll < 1.0) waves = freshwater_waves(v_flat.xz, v_column.xy, pixel, motion);
        // 视线正对孔壁时，屏幕垂直差不是液膜厚度。翻唇在法线转向时使用实测光程。
        float turn = max(roll, smoothstep(0.0, 0.25, abs(UV2.y)));
        float depth = mix(min(thickness, vertical), thickness, turn);
        float shallow = mix(freshwater_edge(v_flat.xz, depth, pixel), 1.0, turn);
        float ice = v_ice * (1.0 - turn);
        vec2 ripples = waves * mix(0.38, 1.0, motion) * shallow * (1.0 - ice);
        vec2 fibers = vec2(filament - 0.5, warp - 0.5) * (0.12 + 0.19 * broken);
        NORMAL_MAP = water_finite_ripple(mix(ripples, fibers, turn), max(depth, turn * 0.35));
        float air = freshwater_air(v_flat.xz, v_column.xy, -v_column.z, UV2.x);
        float white = clamp(0.27 * roll + 0.36 * entrained + 0.52 * sqrt(broken), 0.0, 1.0);
        float foam = white * (0.34 + 0.57 * filament);
        if (rim) foam = max(foam, (0.2 + 0.48 * strand) * (1.0 - smoothstep(0.3, 2.6, height)));
        if (packet) foam = max(foam, 0.3 + 0.48 * filament);
        air = 1.0 - (1.0 - air) * (1.0 - foam * turn);
        float rough = 0.19 + 0.065 * motion + 0.055 * (1.0 - shallow);
        float spec = 0.36;
        vec3 n = normalize(NORMAL);
        vec2 refract_uv = freshwater_refraction(n, VIEW, mix(ripples, fibers, turn), depth, -VERTEX.z);
        vec3 albedo;
        vec3 emission;
        float opacity;
        water_optics_shade(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, n, VIEW,
            gap, depth, turn > 0.0, refract_uv, air, 0.0, rough, spec, albedo, emission, opacity);
        // 体积水汽在背光面也散射天光，深井内则按入射光程衰减。
        emission += vec3(0.62, 0.78, 0.84) * (0.14 * air * (1.0 - 0.94 * wx_misc.y));
        if (deep) {
            float path_m = min(30.0, 0.78 * height + 0.28 * thickness);
            vec3 trans = exp(-water_absorb * path_m);
            emission = emission * trans + (1.0 - trans) * vec3(0.002, 0.009, 0.014);
            albedo *= trans;
            spec *= trans.g;
        }
        float film = mix(1.0, smoothstep(0.00008, 0.0018, depth), roll);
        float fray = smoothstep(0.14, 0.70, 0.55 * filament + 0.45 * bank);
        float tear = mix(1.0, fray, roll * sqrt(broken));
        float boundary = 1.0;
        if (kind == 0.0 || packet) {
            float erosion = 0.08 + (0.13 + 0.29 * broken) * (0.32 + 0.68 * warp);
            float edge = 1.0 - smoothstep(1.0 - erosion, 1.0, abs(UV.x));
            // 壳侧面用朝向羽化，让侧看仍可辨认厚度。
            float side = smoothstep(0.05, 0.55, dot(n, VIEW));
            boundary = mix(1.0, max(edge, 0.28 * side * filament), turn);
        }
        float tip = 1.0 - smoothstep(0.79 + 0.15 * bank - 0.17 * broken, 1.0, along);
        if (packet) {
            tip *= smoothstep(0.0, 0.13 + 0.21 * warp, along);
            boundary *= smoothstep(0.0, 0.47, dot(n, VIEW));
            tear *= mix(fray, 1.0, smoothstep(0.0, 0.76, along));
        }
        float coverage = contact * shallow * v_group.z * film * tear * boundary * tip * sqrt(v_group.y);
        ALBEDO = mix(albedo, ice_color, ice);
        EMISSION = emission * (1.0 - ice);
        ALPHA = mix(opacity, 1.0, ice) * coverage;
        ROUGHNESS = mix(rough, 0.3, ice);
        SPECULAR = spec;
    }
}
