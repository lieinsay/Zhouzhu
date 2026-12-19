// 高崖液柱破碎后的单层薄雾。位移由 CPU 按崖面约束，摆动仅改变帘内密度。
shader_type spatial;
render_mode blend_mix, cull_disabled, depth_draw_never;

#include "res://shaders/planet_curve.gdshaderinc"
#include "res://shaders/weather.gdshaderinc"

global uniform float water_time;
uniform sampler2D mist_depth : hint_depth_texture, filter_nearest;
varying vec4 veil;

void vertex() {
	veil = CUSTOM0;
	planet_curve_model(MODEL_MATRIX, VERTEX, NORMAL);
}

float mist_contact(vec2 uv, float z, mat4 inv_proj) {
	float raw = texture(mist_depth, uv).r;
	if (raw <= 1e-6) return 1.0;
	vec4 hit = inv_proj * vec4(uv * 2.0 - 1.0, raw, 1.0);
	return smoothstep(0.0, 2.4, z - hit.z / hit.w);
}

void fragment() {
	if (veil.z <= 0.0) discard;
	float soft = mist_contact(SCREEN_UV, VERTEX.z, INV_PROJECTION_MATRIX);
	float view_fade = smoothstep(0.0, 0.28, abs(dot(normalize(NORMAL), VIEW)));
	// UV.y 是沿含阻力弹道的飞行秒数。雨丝与下落粒子同速，扩散云团仅随气流缓移。
	float time = UV.y - water_time;
	float plume = wx_value(vec2(UV.x * 0.12, (UV.y - water_time * 0.26) * 0.53));
	float wisp = wx_value(vec2(UV.x * 0.42 + plume, (UV.y - water_time * 0.48) * 0.86));
	vec2 rain_uv = vec2(UV.x * mix(4.0, 2.3, veil.w) + 0.49 * wisp, time * 2.9);
	vec2 footprint = fwidth(rain_uv);
	float resolved = 1.0 - smoothstep(0.22, 0.84, max(footprint.x, footprint.y));
	float rain = mix(0.38, smoothstep(0.38, 0.79, wx_value(rain_uv)), resolved);
	float density = smoothstep(0.1, 0.89, mix(plume, wisp, 0.38));
	// 对展开后的真实半宽作连续羽化，避免把低段数梯形的分片线性 u 当作横向距离。
	float width_m = max(0.001, -veil.x);
	float across = 2.0 * UV.x / width_m;
	float soft_edge = min(0.18, fwidth(across));
	float edge = 1.0 - abs(across);
	float sides = veil.x < 0.0 ? smoothstep(0.0, 0.88 + soft_edge - 0.31 * wisp, edge) : 1.0;
	// 对数百米高的细瀑，起雾也要在液核消散前完成，不能按整段落差延迟几十米。
	float onset = max(smoothstep(0.0, 0.07, veil.y), smoothstep(0.0, 0.72, UV.y));
	float shape = onset * (1.0 - smoothstep(0.51, 1.0, veil.y));
	float amount = smoothstep(0.0, 0.55, veil.z) * (0.30 + 0.70 * veil.w);
	float core = 0.52 * rain + (0.18 + 0.43 * veil.w) * density;
	float light_level = (1.0 - 0.60 * wx_misc.y) * (1.0 - 0.07 * wx_misc.z);
	ALBEDO = mix(vec3(0.62, 0.76, 0.82), vec3(0.90, 0.94, 0.97), density) * light_level;
	ROUGHNESS = 1.0;
	SPECULAR = 0.0;
	ALPHA = min(core, 0.85) * amount * min(soft, view_fade) * sides * shape;
}

void light() {
	// 太阳位于雾帘背后时，沿相机方向的前向散射增强。
	float forward = pow(max(0.0, dot(-LIGHT, VIEW)), 5.0);
	DIFFUSE_LIGHT += ALBEDO * LIGHT_COLOR * ATTENUATION * (0.19 + 0.23 * forward);
}
