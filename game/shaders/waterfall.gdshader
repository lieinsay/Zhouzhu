// S1A 双壳。UV 为弧长和垂降（米），UV2 为局部壳厚和液柱交接时间份额。
shader_type spatial;
render_mode blend_mix, cull_back, depth_draw_never, specular_schlick_ggx;

#include "res://shaders/planet_curve.gdshaderinc"
#include "res://shaders/weather.gdshaderinc"
#define ISLAND_FRESHWATER
#include "res://shaders/water_optics.gdshaderinc"

varying vec3 sheet;
varying float world_scale;

void vertex() {
	// 顶点处取环相位，使左裙 2 → 0 的共边不会插值穿过整个背壳。
	sheet = vec3(sin(3.14159265 * CUSTOM0.x), CUSTOM0.yz);
	VERTEX.y += CUSTOM0.w * (1.0 - smoothstep(0.0, 0.55, CUSTOM0.y));
	vec3 p = abs((MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz);
	world_scale = max(p.x, max(p.y, p.z));
	planet_curve_model(MODEL_MATRIX, VERTEX, NORMAL);
}

void fragment() {
	float strength = sheet.z;
	if (strength <= 0.0) discard;
	float fall_m = UV.y;
	float end = UV2.y;
	float vertical;
	float gap = water_scene_gap(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, INV_VIEW_MATRIX, vertical);
	float contact = water_contact_visibility(gap, world_scale, VERTEX);
	if (contact <= 0.0) discard;

	// 纵向波长远大于横向，水丝随下落拉长。只按像素足迹保留能分辨的层次。
	float surge = strength / (1.0 + strength);
	float travel = sqrt(1.0 + 2.0 * fall_m / 9.81) - 1.0 - water_time;
	float broad = wx_value(vec2(UV.x * 0.46, travel * 1.23));
	vec2 strand_uv = vec2(UV.x * 1.65 + 0.55 * broad, travel * 2.65 + 17.0);
	vec2 footprint = fwidth(strand_uv);
	float resolved = 1.0 - smoothstep(0.24, 0.87, max(footprint.x, footprint.y));
	float strands = mix(0.5, wx_value(strand_uv), resolved);
	float silk = smoothstep(0.17, 0.87, mix(broad, strands, 0.62));
	float broken = smoothstep(0.15, 5.0 + 3.0 * broad, fall_m);
	float aeration = mix(0.10 * surge, 0.31 + 0.40 * silk + 0.26 * surge, broken);
	aeration += 0.16 * smoothstep(6.0, 48.0, fall_m) * (1.0 - 0.55 * silk);

	vec3 n = normalize(NORMAL);
	float ndv = abs(dot(n, VIEW));
	float back = smoothstep(0.0, 0.65, -sheet.x);
	float grazing = 1.0 - smoothstep(0.04, 0.48, ndv);
	float rough = 0.195 + 0.27 * grazing + 0.14 * back;
	float spec = 0.36 * (1.0 - 0.84 * grazing) * (1.0 - 0.62 * back);
	// 近唇处偏移从零接起，厚柱偏移随投影尺度收敛，远处只剩轻微折射。
	float thickness = max(0.0, UV2.x);
	float bend = min(0.012, 0.18 * thickness / max(1.0, -VERTEX.z));
	vec2 refr_offset = (n.xy + vec2(strands - 0.5, broad - 0.5) * 0.24) * bend
		* smoothstep(0.0, 0.38, fall_m) * (1.0 - 0.72 * aeration);
	vec3 albedo, emission;
	float opacity;
	water_optics_shade(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, n, VIEW,
		gap, thickness, true, refr_offset, aeration, 0.0, rough, spec, albedo, emission, opacity);

	// 壳内底遮蔽天光。背面增加的是水体阴影覆盖，避免薄处直接露出一线天空。
	float shade = back * mix(0.91, 0.46, broken);
	ALBEDO = mix(albedo, vec3(0.013, 0.075, 0.094), shade);
	EMISSION = emission * (1.0 - shade);
	ROUGHNESS = rough;
	SPECULAR = spec;
	float coverage = contact * smoothstep(0.0, 0.08, strength);
	if (end < 0.99) {
		float fade = smoothstep(end - 0.10 + 0.055 * silk, end + 0.045, sheet.y);
		coverage *= 1.0 - fade;
	}
	ALPHA = mix(opacity, 1.0, shade) * coverage;
}
