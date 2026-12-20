// 群内 832 m 水场。每个 104 × 104 样本的分块外加一个相邻纹素。
uniform sampler2DArray water_coverage_map : filter_linear, repeat_disable;

vec4 water_bank(vec2 uv) {
    vec2 cell = clamp(uv, vec2(0.0), vec2(1.0)) * 4.0;
    vec2 layer = min(floor(cell), vec2(3.0));
    vec2 local_uv = ((cell - layer) * 104.0 + 1.0) / 106.0;
    return textureLod(water_coverage_map, vec3(local_uv, layer.x + 4.0 * layer.y), 0.0);
}
