// 高崖液柱破碎后的单层薄雾。风的平均漂移已在建网时积分，顶点只加渐强的摆动。
shader_type spatial;
render_mode blend_mix, cull_disabled, depth_draw_never;

#include "res://shaders/planet_curve.gdshaderinc"
#include "res://shaders/weather.gdshaderinc"

global uniform float water_time;
uniform sampler2D mist_depth : hint_depth_texture, filter_nearest;
varying vec4 veil;

void vertex() {
	veil = CUSTOM0;
	float sway = 0.19 + 0.13 * sin(0.78 * water_time - 0.038 * UV.y + 0.23 * UV.x);
	VERTEX.xz += wx_wind.xy * sway * veil.y * veil.y;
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
	float plume = wx_value(vec2(UV.x * 0.15, (UV.y - water_time * 13.0) * 0.043));
	float wisp = wx_value(vec2(UV.x * 0.44 + plume, (UV.y - water_time * 17.0) * 0.096));
	float density = smoothstep(0.05, 0.92, mix(plume, wisp, 0.36));
	// 在液柱交接区迅速托起。强度和几何提示调节核心浓度，边界才乘覆盖率。
	float sides = smoothstep(0.0, 0.26 - 0.10 * plume, min(veil.x, 1.0 - veil.x));
	float shape = smoothstep(0.0, 0.045, veil.y) * (1.0 - smoothstep(0.56, 1.0, veil.y));
	float amount = smoothstep(0.0, 0.60, veil.z);
	float core = mix(0.35, 0.62, 0.85 * density + 0.15 * veil.w);
	float light = (1.0 - 0.60 * wx_misc.y) * (1.0 - 0.07 * wx_misc.z);
	ALBEDO = mix(vec3(0.66, 0.78, 0.82), vec3(0.90, 0.94, 0.97), density) * light;
	ROUGHNESS = 1.0;
	SPECULAR = 0.0;
	ALPHA = core * amount * min(soft, view_fade) * sides * shape;
}
