// ZIB1 河、湖共用同一套顶点、切线空间和光程。顶点 y 已是当刻真实水位。
// CUSTOM0 为世界平面流速 (m/s)、静水混合权重和到床面的垂直水深 (m)。
shader_type spatial;
render_mode blend_mix, cull_disabled, depth_draw_always, specular_schlick_ggx;

#include "res://shaders/weather.gdshaderinc"
#include "res://shaders/planet_curve.gdshaderinc"
#include "res://shaders/water_optics.gdshaderinc"

uniform vec3 ice_color : source_color = vec3(0.80, 0.87, 0.92);
uniform float ice_small_depth = 1.2;

varying float v_ice;
varying vec2 v_world;
varying float v_world_scale;
varying vec4 v_water;

void vertex() {
	vec3 flat_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	v_world = flat_pos.xz;
	v_world_scale = max(abs(flat_pos.y), max(abs(flat_pos.x), abs(flat_pos.z)));
	v_water = CUSTOM0;
	float flowing = (1.0 - CUSTOM0.z) * smoothstep(0.02, 0.22, length(CUSTOM0.xy));
	float freeze = mix(8.0, CUSTOM0.w < ice_small_depth ? 8.0 : 20.0, flowing);
	v_ice = smoothstep(freeze - 2.0, freeze + 2.0, wx_elev_row(flat_pos.y - CUSTOM0.w * flowing, 0).g);
	VERTEX += planet_visual(flat_pos) - flat_pos;
	NORMAL = planet_visual_normal(flat_pos, NORMAL);
	TANGENT = planet_visual_normal(flat_pos, TANGENT);
	BINORMAL = planet_visual_normal(flat_pos, BINORMAL);
}

void fragment() {
	float gap;
	vec4 trans = water_transmit(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, INV_VIEW_MATRIX, gap);
	float visibility = water_contact_visibility(gap, v_world_scale, VERTEX);
	if (visibility <= 0.0) discard;

	// 两个相位交叉淡化。静水端位移归零，仍与动水共用世界坐标与世界钟。
	vec2 current = v_water.xy * (1.0 - v_ice);
	float amp = water_ripple_fade(v_world.x, v_world.y) * mix(1.0, 0.5, v_water.z) * (1.0 - v_ice);
	float a = fract(water_time * 0.5);
	float b = fract(a + 0.5);
	vec2 ua = v_world - current * (2.0 * a);
	vec2 ub = v_world - current * (2.0 * b);
	vec2 ripple_a = water_ripple_map(ua.x, ua.y, water_time * 0.35, amp).xy;
	vec2 ripple_b = water_ripple_map(ub.x, ub.y, water_time * 0.35, amp).xy;
	vec2 slope = 2.0 * mix(ripple_a, ripple_b, abs(2.0 * a - 1.0)) - vec2(1.0);
	NORMAL_MAP = water_finite_ripple(slope, min(v_water.w, trans.a));

	vec3 albedo;
	vec3 emission;
	float opacity;
	water_surface(trans.rgb, SCREEN_UV, water_fresnel(NORMAL, VIEW), albedo, emission, opacity);
	ALBEDO = mix(albedo, ice_color, v_ice);
	EMISSION = emission * (1.0 - v_ice);
	ALPHA = mix(opacity, 1.0, v_ice) * visibility;
	ROUGHNESS = mix(0.1, 0.3, v_ice);
	SPECULAR = 0.5;
}
