// UV 为横向弧长和垂降（米），UV2 为实测壳厚和液核结束距离份额。
// CUSTOM0.y 在起裂、溃散、尾丝终点分别为 0.25、0.75、1。
shader_type spatial;
render_mode blend_mix, cull_back, depth_draw_never, specular_schlick_ggx;

#include "res://shaders/planet_curve.gdshaderinc"
#include "res://shaders/weather.gdshaderinc"
#define ISLAND_FRESHWATER
#include "res://shaders/water_optics.gdshaderinc"

varying vec3 sheet;
varying float world_scale;
varying float wing;
varying vec2 lip_world;
varying vec2 across;

void vertex() {
	sheet = vec3(sin(3.14159265 * CUSTOM0.x), CUSTOM0.yz);
	wing = UV2.x <= 1e-6 && abs(sheet.x) < 0.001 ? 1.0 : 0.0;
	VERTEX.y += CUSTOM0.w * (1.0 - smoothstep(0.0, 0.55, CUSTOM0.y));
	vec3 p = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	lip_world = p.xz;
	across = (mat3(MODEL_MATRIX) * TANGENT).xz;
	world_scale = max(abs(p.x), max(abs(p.y), abs(p.z)));
	VERTEX += planet_visual(p) - p;
	NORMAL = planet_visual_normal(p, NORMAL);
	TANGENT = planet_visual_normal(p, TANGENT);
	BINORMAL = planet_visual_normal(p, BINORMAL);
}

void fragment() {
	if (sheet.z <= 0.0) discard;
	float vertical;
	float gap = water_scene_gap(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, INV_VIEW_MATRIX, vertical);
	float contact = water_contact_visibility(gap, world_scale, VERTEX);
	if (contact <= 0.0) discard;
	float fall_m = UV.y;
	float broken = smoothstep(0.25, 0.75, sheet.y);
	float thickness = max(0.0, UV2.x);
	float surge = sheet.z / (1.0 + sheet.z);
	float back = smoothstep(0.0, 0.65, -sheet.x);

	// 桥面在世界空间与河面同相。过唇后转入沿弧长、流向展开的切平面，
	// 用飞行时间拉长纵向波长，液丝段收敛到终端速度。
	float v0 = 1.0 + 2.5 * surge;
	float seconds = (sqrt(v0*v0 + 19.62*fall_m) - v0) / 9.81;
	seconds = max(seconds, fall_m / 15.0);
	float travel_m = v0 * seconds;
	vec2 u = across / max(length(across), 0.001);
	vec2 v = vec2(u.y, -u.x);
	mat2 basis = mat2(u, v);
	float roll = smoothstep(0.04, 1.4, fall_m);
	vec2 flow_p = vec2(UV.x, travel_m);
	vec2 world_warp = vec2(wx_value(lip_world * 0.74), wx_value(lip_world * 0.62 + vec2(24.0,7.0))) - 0.5;
	vec2 drift = v * v0 + 0.03 * wx_wind.xy;
	vec2 axis = vec2(0.91, 0.41461);
	float a = fract(water_time * 0.5);
	float b = fract(a + 0.5);
	float phase = abs(2.0 * a - 1.0);
	vec2 width_lip = fwidth(lip_world);
	vec2 width_flow = fwidth(flow_p);
	vec2 ripples = vec2(0.0);
	// 只混合梯度，避免直接插值大世界与局部 UV 造成频率突变。
	if (roll < 1.0) {
		float pixel = max(width_lip.x, width_lip.y);
		vec2 p = lip_world + world_warp * 0.38;
		vec2 ra = wind_waves(p - 2.0 * a * drift, axis, pixel);
		vec2 rb = wind_waves(p - 2.0 * b * drift, axis, pixel);
		ripples = mix(ra, rb, phase) * basis;
	}
	if (roll > 0.0) {
		float pixel = max(width_flow.x, width_flow.y);
		vec2 ra = wind_waves(flow_p - vec2(0.0, 2.0 * a * v0), axis, pixel);
		vec2 rb = wind_waves(flow_p - vec2(0.0, 2.0 * b * v0), axis, pixel);
		ripples = mix(ripples, mix(ra, rb, phase), roll);
	}

	float travel = seconds - water_time;
	float broad = wx_value(vec2(UV.x * 0.46, travel * 1.23));
	vec2 strand_uv = vec2(UV.x * 2.35 + 0.55 * broad, travel * 3.45 + 17.0);
	vec2 size_uv = fwidth(strand_uv);
	float resolved = 1.0 - smoothstep(0.24, 0.87, max(size_uv.x, size_uv.y));
	float strands = mix(0.5, wx_value(strand_uv), resolved);
	float silk = smoothstep(0.23, 0.79, mix(broad, strands, 0.62));
	vec2 fibers = vec2(0.30 * (strands - 0.5), 0.066 * (broad - 0.5));
	NORMAL_MAP = water_finite_ripple(mix(ripples, fibers, broken), max(thickness, 0.32 * broken));
	float aeration = broken * mix(0.49, 0.88 + 0.09 * surge, silk);
	float froth = smoothstep(0.0, 0.48, aeration);
	vec3 n = normalize(NORMAL);
	float rough = 0.225;
	float spec = 0.36;
	float bend = min(0.012, 0.18 * thickness / max(1.0, -VERTEX.z));
	vec2 refr_offset = (n.xy + fibers) * bend * smoothstep(0.04, 0.38, fall_m) * (1.0 - broken);
	vec3 albedo, emission;
	float opacity;
	water_optics_shade(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, n, VIEW,
		gap, thickness, true, refr_offset, aeration, 0.0, rough, spec, albedo, emission, opacity);
	ALBEDO = albedo * mix(1.0, 0.78, back);
	EMISSION = emission;
	ROUGHNESS = mix(rough, 0.89, froth);
	SPECULAR = mix(spec, 0.022, froth);
	float edge = smoothstep(0.68 - broken * 0.42 + 0.21 * silk, 1.0, wing);
	float torn = smoothstep(0.10, 0.44, silk + 0.17 * broad);
	float coverage = contact * smoothstep(0.0, 0.08, sheet.z) * (1.0 - edge);
	coverage *= mix(1.0, torn, broken * resolved);
	coverage *= 1.0 - smoothstep(0.60 + 0.15 * silk, 1.0, sheet.y);
	ALPHA = opacity * coverage;
}
