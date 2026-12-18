shader_type spatial;
render_mode blend_mix, cull_back, depth_draw_never, specular_schlick_ggx;

#include "res://shaders/planet_curve.gdshaderinc"
#include "res://shaders/weather.gdshaderinc"

// 仅有一条属性流：x 为闭合拱壳环坐标 [0,2]（0/2 左裙、0.5 正面、1.0 右裙、1.5 背面），
// y 为下落时间份额，z 为流量强度，w 为顶缘水位差。
varying vec3 sheet;

void vertex() {
	sheet = CUSTOM0.xyz;
	VERTEX.y += CUSTOM0.w * (1.0 - smoothstep(0.0, 0.55, sheet.y));
	planet_curve_model(MODEL_MATRIX, VERTEX, NORMAL);
}

// 环向按周期 period 无缝平铺，消除闭合拱壳接缝处的纹理跳变。
float streak_wrap(vec2 p, int period) {
	vec2 i = floor(p);
	vec2 t = smoothstep(vec2(0.0), vec2(1.0), fract(p));
	int x0 = int(mod(i.x, float(period)));
	int x1 = (x0 + 1) % period;
	int y0 = int(i.y);
	int y1 = y0 + 1;
	return mix(mix(wx_rand(ivec2(x0, y0)), wx_rand(ivec2(x1, y0)), t.x),
			mix(wx_rand(ivec2(x0, y1)), wx_rand(ivec2(x1, y1)), t.x), t.y);
}

void fragment() {
	float q = sheet.z;
	if (q <= 0.0) discard;
	float u = sheet.x;
	float v = sheet.y;
	float surge = q / (1.0 + q);
	float speed = 0.34 + surge * 1.16;

	// 三尺度垂向水丝：兼顾近景天窗瀑布细节与 500 m 高崖大瀑布层次，避免低频平涂管状感。
	float threads = streak_wrap(vec2(u * 38.0, v * 34.0 / speed - TIME * 7.4), 76);
	float ribbons = streak_wrap(vec2(u * 14.0 + 3.0, v * 15.0 / speed - TIME * 3.1), 28);
	float fine_spray = streak_wrap(vec2(u * 64.0 + 11.0, v * 60.0 / speed - TIME * 11.2), 128);
	float mist = mix(threads, ribbons, 0.42);
	float strands = smoothstep(0.26, 0.84, mix(threads, fine_spray, 0.45));

	// 正面受光亮青白，崖侧/仰视内底压深呈暗青阴影；顶缘淡入仅作用于正面顶弯，内底直插崖缘零漏天。
	float front_bias = 0.5 + 0.5 * sin(3.14159265 * u);
	float flank = abs(cos(3.14159265 * u));
	float top_fade = mix(1.0, smoothstep(0.0, 0.026, v), front_bias);
	float aeration = smoothstep(0.018, 0.13 + 0.05 * threads, v);
	float bottom_mist = smoothstep(0.54, 0.96, v);
	float bottom_fade = 1.0 - smoothstep(0.58 + 0.14 * mix(mist, fine_spray, 0.4), 0.99, v);

	// 两侧掠射轮廓按水丝噪声柔性羽化，打散笔直管壁轮廓线，同时保持主体充实不漏空。
	float ndotv = abs(dot(normalize(NORMAL), normalize(VIEW)));
	float flank_feather = 1.0 - flank * smoothstep(0.46, 0.02, ndotv + 0.26 * (mist - 0.42));

	float crest_foam = (1.0 - smoothstep(0.015, 0.11, v)) * (0.10 + 0.22 * strands);
	float body_white = aeration * clamp(0.32 + 0.42 * strands + 0.22 * ribbons + 0.22 * surge + 0.14 * bottom_mist, 0.0, 1.0);
	float white = clamp(crest_foam + body_white * mix(0.62, 1.0, front_bias), 0.0, 1.0);

	vec3 river_teal = mix(vec3(0.024, 0.122, 0.154), vec3(0.048, 0.215, 0.236), front_bias);
	vec3 foam_color = mix(vec3(0.50, 0.70, 0.78), vec3(0.90, 0.96, 0.99), front_bias);
	vec3 water = mix(river_teal, foam_color, white);
	ALBEDO = water * (1.0 - 0.23 * wx_misc.y - 0.09 * wx_misc.z);
	ROUGHNESS = mix(0.20, 0.80, white);
	SPECULAR = mix(0.42, 0.20, white);

	float flow_vis = min(1.0, 1.60 * sqrt(q));
	float core_alpha = mix(0.58, 0.88, aeration) * (0.58 + 0.42 * mix(mist, strands, 0.5));
	float back_solid = mix(0.92, core_alpha, front_bias);
	ALPHA = clamp(top_fade * bottom_fade * flank_feather * flow_vis *
		clamp(back_solid + 0.16 * surge, 0.0, 0.96), 0.0, 1.0);
}
