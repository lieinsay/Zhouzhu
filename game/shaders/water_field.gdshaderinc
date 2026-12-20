// 水力场中未接管的河段不占链距表槽位。第 0 项为湖、河数量。
// 近远两级复用同一份物理帧和群内坐标，求解范围仅兼容宿主的调试读数。
uniform vec4 dynamic_water_clip = vec4(0.0, 0.0, -1.0, -1.0);
uniform vec2 water_field_center;
#include "res://shaders/water_coverage.gdshaderinc"
uniform int water_field_island = -1;
uniform sampler2DArray water_profiles : filter_nearest, repeat_disable;

vec4 profile_texel(int i) {
    return texelFetch(water_profiles, ivec3(i % 256, (i / 256) % 8, i / 2048), 0);
}

vec4 water_section(vec4 key) {
    vec4 counts = profile_texel(0);
    int lake = int(key.y);
    int reach = int(key.z);
    if (lake >= 0 && lake < int(counts.x)) return profile_texel(lake + 1);
    if (reach < 0 || reach >= int(counts.y)) return vec4(0.0);
    vec4 head = profile_texel(1 + int(counts.x) + reach);
    float u = max(key.w / 16.0 - 0.5, 0.0);
    if (u >= head.y) return vec4(0.0);
    vec4 a = profile_texel(int(head.x) + int(u));
    if (floor(u) + 1.0 < head.y) {
        vec4 b = profile_texel(int(head.x) + int(u) + 1);
        if (a.w > 0.0 && b.w > 0.0) a = mix(a, b, fract(u));
    }
    return a;
}

void water_elevation(vec4 key, inout vec3 pos, inout vec4 column) {
    vec4 field = water_section(key);
    if (field.w != 0.0) {
        column.w = field.w < 0.0 ? 0.0 : max(0.0, column.w + field.x - pos.y);
        column.xy = field.yz;
        pos.y = field.x;
    }
}

float water_detail(vec2 group_xz) {
    vec2 r = group_xz - water_field_center;
    float fine = 1.0 - smoothstep(366.0, 400.0, length(r));
    if (fine <= 0.0) return 0.0;
    return fine * water_bank(r / 832.0 + 0.5).b;
}

float water_coverage(float opacity, float coverage) {
    if (coverage >= 1.0) return opacity;
    return 1.0 - pow(max(0.001, 1.0 - opacity), coverage);
}
