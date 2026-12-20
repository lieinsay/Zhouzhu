// 交叉切片积分同一团雾，密度在提取端按层数分摊。撞击浪花复用这一批。
shader_type spatial;
render_mode blend_mix, cull_disabled, depth_draw_never;

#include "res://shaders/planet_curve.gdshaderinc"
#include "res://shaders/weather.gdshaderinc"
#include "res://shaders/waterfall_spray.gdshaderinc"

global uniform float water_time;
uniform sampler2D mist_depth : hint_depth_texture, filter_nearest;
varying vec4 v_group;
varying vec4 v_cloud;
varying vec3 v_position;

void vertex() {
    v_group = CUSTOM1;
    v_cloud = vec4(CUSTOM0.w, UV2.x, -CUSTOM0.z, UV2.y);
    v_position = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    planet_curve_model(MODEL_MATRIX, VERTEX, NORMAL);
    if (v_group.w == 0.0) VERTEX = vec3(0.0);
}

void fragment() {
    if (v_group.w < 0.5 || v_group.z <= 0.0) discard;
    float raw = texture(mist_depth, SCREEN_UV).r;
    float soft = 1.0;
    if (raw > 0.000001) {
        vec4 hit = INV_PROJECTION_MATRIX * vec4(SCREEN_UV * 2.0 - 1.0, raw, 1.0);
        soft = smoothstep(0.0, min(2.4, v_cloud.x), VERTEX.z - hit.z / hit.w);
    }
    float age = v_group.w - 1.0;
    vec2 horizontal = v_position.xz - v_cloud.yz * (0.5 * water_time);
    vec2 flow = vec2(dot(horizontal, vec2(0.82, 0.57)), 3.2 * (age - water_time));
    float billow = spray_noise(flow * 0.27);
    vec2 curl = vec2(dot(horizontal, vec2(-0.57, 0.82)), flow.y) + 1.8 * billow;
    float wisp = spray_noise(curl * 0.74);
    float noise = mix(billow, wisp, 0.42);
    float view_y = (mat3(INV_VIEW_MATRIX) * VIEW).y;
    float envelope = spray_envelope(UV, noise, dot(normalize(NORMAL), VIEW), view_y);
    float chord = 2.0 * v_cloud.x * sqrt(max(0.0, 1.0 - UV.x * UV.x));
    // 0.45 mm 雾滴的气液体积分数已按切片数分摊。疏松雾团只覆盖
    // 像素的一部分，饱和光程也不把交叉中心画成实心面。
    float fill = smoothstep(0.06, 0.94, noise);
    float extinction = 1.0 - exp(-3333.33 * v_group.z * chord * (0.12 + 0.46 * fill));
    float coverage = extinction * (0.08 + 0.21 * fill) * envelope * soft;
    if (v_group.x > 3.5) {
        float beads = spray_noise(vec2(UV.x * 19.0, UV.y * 5.0 - water_time * 4.0));
        coverage *= smoothstep(0.28, 0.68, beads);
    }
    // 天空漫射承担背光面的多次散射，夜间随夜色衰减。直射只补充前向散射。
    float daylight = mix(1.0, 0.065, clamp(wx_misc.y, 0.0, 1.0));
    vec3 sky = mix(vec3(0.70, 0.81, 0.90), vec3(0.94, 0.97, 1.0), fill);
    ALBEDO = sky * 0.58;
    EMISSION = sky * daylight * (0.38 + 0.13 * fill);
    ROUGHNESS = 1.0;
    SPECULAR = 0.0;
    ALPHA = coverage;
}

void light() {
    float forward = pow(max(0.0, dot(-LIGHT, VIEW)), 6.0);
    DIFFUSE_LIGHT += ALBEDO * LIGHT_COLOR * ATTENUATION * (0.07 + 0.19 * forward);
}
