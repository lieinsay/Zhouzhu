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
    // 河块只平移 XZ，静态承载面和物理图集共享群内 Y。干段保留原顶点。
    if (field.w < 0.0 || any(isnan(field)) || any(isinf(field))) {
        column.w = 0.0;
        column.xy = vec2(0.0);
    } else if (field.w > 0.0) {
        column.w = max(0.0, column.w + field.x - pos.y);
        column.xy = field.yz;
        pos.y = field.x;
    }
}

// 两种网格的原切线可能分别沿河和沿格边，统一到同一个米制波场坐标系。
// 铺面、外圈和静态承载面共享法线方向约定，也都经过行星曲率变换。
void water_basis(vec3 p, inout vec3 n, out vec3 t, out vec3 b) {
    vec3 east = vec3(n.y, -n.x, 0.0);
    east = dot(east, east) > 0.000001 ? normalize(east) : vec3(1.0, 0.0, 0.0);
    t = planet_visual_normal(p, east);
    b = planet_visual_normal(p, cross(n, east));
    n = planet_visual_normal(p, n);
}
