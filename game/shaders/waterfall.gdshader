shader_type spatial;
render_mode blend_mix, cull_disabled, depth_draw_never, specular_schlick_ggx;

#include "res://shaders/planet_curve.gdshaderinc"
#include "res://shaders/weather.gdshaderinc"

// 仅有一条属性流。沿竖向的坐标是下落时间份额，等相位水丝随下坠自然拉长。
varying vec3 sheet;

void vertex() {
	sheet = CUSTOM0.xyz;
	VERTEX.y += CUSTOM0.w * (1.0 - smoothstep(0.0, 0.65, sheet.y));
	planet_curve_model(MODEL_MATRIX, VERTEX, NORMAL);
}

float streak(vec2 p) {
	vec2 i = floor(p);
	vec2 t = smoothstep(vec2(0.0), vec2(1.0), fract(p));
	ivec2 k = ivec2(i);
	return mix(mix(wx_rand(k), wx_rand(k+ivec2(1,0)), t.x),
			mix(wx_rand(k+ivec2(0,1)), wx_rand(k+ivec2(1,1)), t.x), t.y);
}

void fragment() {
	float q = sheet.z;
	if (q <= 0.0) discard;
	float u = sheet.x;
	float v = sheet.y;
	float surge = q / (1.0 + q);
	float speed = 0.32 + surge * 1.18;
	// 随流量拉伸空间周期，避免长时间运行后小幅变速造成整条纹理跳相位。
	float threads = streak(vec2(u*37.0, v*9.0/speed - TIME*6.3));
	float ribbons = streak(vec2(u*11.0 + 5.0, v*5.0/speed - TIME*2.1));
	float mist = mix(threads, ribbons, 0.45);
	float feather = 1.0 - smoothstep(0.72, 1.0, abs(2.0*u-1.0) /
		max(0.01, min(1.0, sqrt(q)) * (0.90 + 0.18*mist)));
	float foam = 1.0 - smoothstep(0.035, 0.17 + 0.06*threads, v);
	float white = clamp(0.18 + 0.39*mist + 0.32*surge + 0.34*foam, 0.0, 1.0);
	vec3 water = mix(vec3(0.043,0.188,0.212), vec3(0.76,0.91,0.94), white);
	ALBEDO = water * (1.0 - 0.23*wx_misc.y - 0.09*wx_misc.z);
	ROUGHNESS = mix(0.38, 0.8, white);
	ALPHA = feather * (1.0 - smoothstep(0.65 + 0.11*mist, 1.0, v)) *
		min(1.0, 1.7*sqrt(q)) * clamp(0.31+0.33*mist+0.32*surge+0.23*foam,0.0,1.0);
}
