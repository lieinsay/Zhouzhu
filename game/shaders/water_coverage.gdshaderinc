// 群内 832 m 水场。每个 104 × 104 样本的分块外加一个相邻纹素。
uniform sampler2DArray water_coverage_map : filter_linear, repeat_disable;

vec4 water_bank(vec2 uv) {
    vec2 cell = clamp(uv, vec2(0.0), vec2(1.0)) * 4.0;
    vec2 layer = min(floor(cell), vec2(3.0));
    vec2 local_uv = ((cell - layer) * 104.0 + 1.0) / 106.0;
    return textureLod(water_coverage_map, vec3(local_uv, layer.x + 4.0 * layer.y), 0.0);
}

// 近、远网格都写深度。两次透明绘制的次序不确定，分摊光学厚度时
// 后一层可能被深度测试剔除。用同一群坐标决定唯一覆盖者，等值线归近网格，
// 并为近网格保留亚像素宽度的交接保护带，避免跨曲率插值在 0.5 等值线处双侧同时丢弃产生 1 px 针孔。
// 岸线仍取连续的场权重，液面只在所属网格上做一次完整透射。
float water_field_weight(vec2 radial) {
    float fine = 1.0 - smoothstep(366.0, 400.0, length(radial));
    if (fine < 0.45) return 0.0;
    return fine * water_bank(radial / 832.0 + 0.5).b;
}

bool water_field_visible(vec2 radial) {
    // 近场额外覆盖半个细分像素以内的插值误差，远场与其共用场值和原点。
    return water_field_weight(radial) >= 0.49;
}

bool water_field_owner(vec2 radial) {
    return water_field_weight(radial) >= 0.5;
}
