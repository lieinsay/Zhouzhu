// 纯容器液态水独立悬崖瀑布着色器（零旧 waterfall_mesh 耦合）。
// 输入网格契约（WaterfallMeshData）：
//   UV.x    : 横跨水帘宽度 [0, 1]
//   UV.y    : 从崖口水舌 (0.0) 至底部坠落区 (1.0)
//   CUSTOM0 : vec4(speed_mps, flow_m3s, width_m, drop_m)
shader_type spatial;
render_mode blend_mix, cull_disabled, depth_draw_opaque, specular_schlick_ggx;

#include "res://shaders/weather.gdshaderinc"
#include "res://shaders/planet_curve.gdshaderinc"

uniform vec3 water_body_color : source_color = vec3(0.09, 0.34, 0.39);
uniform vec3 foam_crest_color : source_color = vec3(0.88, 0.94, 0.97);
uniform float curtain_opacity : hint_range(0.1, 1.0) = 0.86;

varying vec4 v_fall_meta;

void vertex() {
	v_fall_meta = CUSTOM0;
	planet_curve_model(MODEL_MATRIX, VERTEX, NORMAL);
}

void fragment() {
	float speed_mps = max(0.5, v_fall_meta.x);
	float flow_m3s = max(0.01, v_fall_meta.y);
	float width_m = max(0.8, v_fall_meta.z);
	float drop_m = max(8.0, v_fall_meta.w);

	float u_strands = UV.x * max(1.8, width_m * 0.62);
	float v_dist = UV.y * max(3.5, drop_m * 0.16);
	float scroll = TIME * clamp(0.45 + speed_mps * 0.22, 0.55, 5.2);

	// 多层向下滚动噪声条纹：主水缕 + 细碎飞沫丝 + 大尺度水汽团块
	float streak_coarse = wx_value(vec2(u_strands * 2.8, v_dist * 1.15 - scroll * 1.35));
	float streak_fine = wx_value(vec2(u_strands * 6.8 + 13.7, v_dist * 2.40 - scroll * 2.55));
	float mist_billow = wx_fbm(vec2(u_strands * 1.45 + 5.3, v_dist * 0.72 - scroll * 0.95));

	float filaments = 0.52 * streak_coarse + 0.33 * streak_fine + 0.15 * mist_billow;

	// 崖口段较清澈紧实，中段拉丝掺气，底段激起白沫与水汽羽化
	float lip_clear = 1.0 - smoothstep(0.0, 0.18, UV.y);
	float mid_aeration = smoothstep(0.08, 0.55, UV.y);
	float base_foam = smoothstep(0.62, 0.96, UV.y);
	float bottom_fade = 1.0 - 0.42 * smoothstep(0.84, 1.0, UV.y);

	// 两侧边缘柔和收束，避免硬切边
	float edge_dist = min(UV.x, 1.0 - UV.x);
	float edge_feather = smoothstep(0.0, 0.11, edge_dist * (0.75 + 0.5 * streak_coarse));

	float flow_density = clamp(0.45 + 0.38 * log(1.0 + flow_m3s), 0.45, 1.0);
	float foam_mask = clamp(
		smoothstep(0.36, 0.78, filaments) * (0.45 + 0.55 * mid_aeration) + 0.65 * base_foam * (0.55 + 0.45 * mist_billow),
		0.0,
		1.0
	) * (1.0 - 0.65 * lip_clear);

	float cos_v = abs(dot(normalize(NORMAL), normalize(VIEW)));
	float fresnel = pow(1.0 - clamp(cos_v, 0.0, 1.0), 3.0);

	vec3 col = mix(water_body_color, foam_crest_color, foam_mask);
	col = mix(col, foam_crest_color, 0.25 * fresnel);

	// 随夜色（wx_misc.y）自然压暗自发光散射，避免夜间过曝
	float daylight = 1.0 - 0.62 * clamp(wx_misc.y, 0.0, 1.0);

	ALBEDO = col;
	EMISSION = col * (0.08 + 0.14 * foam_mask) * daylight;
	ROUGHNESS = mix(0.22, 0.82, foam_mask);
	SPECULAR = mix(0.46, 0.16, foam_mask);

	float alpha_body = mix(0.54, 0.95, clamp(0.35 * flow_density + 0.65 * foam_mask, 0.0, 1.0));
	ALPHA = clamp(alpha_body * curtain_opacity * edge_feather * bottom_fade, 0.0, 1.0);
}
