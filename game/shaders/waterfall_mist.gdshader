// 三个交叉切片积分同一团雾，密度在提取端按层数分摊。撞击浪花复用这一批。
shader_type spatial;
render_mode blend_mix, cull_disabled, depth_draw_never;

#include "res://shaders/planet_curve.gdshaderinc"
#include "res://shaders/weather.gdshaderinc"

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
    vec2 wind = v_cloud.yz;
    vec2 horizontal = v_position.xz - wind * mod(water_time, 1024.0);
    vec2 drift = vec2(dot(horizontal, vec2(0.82, 0.57)), v_position.y - 0.35 * v_cloud.w * water_time);
    float cloud = wx_value(drift * 0.25);
    float wisp = wx_value(vec2(horizontal.y, drift.y) * 0.69 + cloud);
    float noise = mix(cloud, wisp, 0.36);
    float edge = 1.0 - smoothstep(0.12 + 0.3 * noise, 1.0, abs(UV.x));
    float chord = 2.0 * v_cloud.x * sqrt(max(0.0, 1.0 - UV.x * UV.x));
    float extinction = 1.0 - exp(-3333.33 * v_group.z * chord * (0.16 + noise));
    float grazing = smoothstep(0.02, 0.32, abs(dot(normalize(NORMAL), VIEW)));
    float coverage = extinction * edge * soft * grazing;
    if (v_group.x > 3.5) {
        float beads = wx_value(vec2(UV.x * 19.0, UV.y * 5.0 - water_time * 4.0));
        coverage *= smoothstep(0.32, 0.69, beads) * (1.0 - smoothstep(beads * 0.55, 1.0, UV.y));
    }
    float daylight = 1.0 - 0.86 * wx_misc.y;
    vec3 sky = mix(vec3(0.46, 0.69, 0.87), vec3(0.94, 0.98, 1.0), noise);
    ALBEDO = sky * 0.78;
    EMISSION = sky * daylight * (0.21 + 0.22 * noise);
    ROUGHNESS = 1.0;
    SPECULAR = 0.0;
    ALPHA = coverage;
}

void light() {
    float forward = pow(max(0.0, dot(-LIGHT, VIEW)), 6.0);
    DIFFUSE_LIGHT += ALBEDO * LIGHT_COLOR * ATTENUATION * (0.24 + 0.54 * forward);
}
