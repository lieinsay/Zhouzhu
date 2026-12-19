// ZIB1 河、湖共用同一套顶点、切线空间和光程。顶点 y 已是当刻真实水位。
// CUSTOM0 为世界平面流速 (m/s)、静水混合权重和到床面的垂直水深 (m)。
shader_type spatial;
render_mode blend_mix, cull_disabled, depth_draw_always, specular_schlick_ggx;

#include "res://shaders/weather.gdshaderinc"
#include "res://shaders/shore_contact.gdshaderinc"
#include "res://shaders/planet_curve.gdshaderinc"
#define ISLAND_FRESHWATER
#include "res://shaders/water_optics.gdshaderinc"

uniform vec3 ice_color : source_color = vec3(0.80, 0.87, 0.92);
uniform float ice_small_depth = 1.2;
// 仅本群静态水材质在动态窗口发布后启用，动态材质及旧场景保持空框。
uniform vec4 dynamic_water_clip = vec4(0.0, 0.0, -1.0, -1.0);
uniform int water_lip_count = 0;
uniform vec4 water_lips[8]; // 与临崖喷雾共用的近处翻唇中心和半径，未弯曲世界坐标

varying float v_ice;
varying vec2 v_world;
varying float v_level;
varying float v_world_scale;
varying vec4 v_water;

void vertex() {
	vec3 flat_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	v_world = flat_pos.xz;
	v_level = flat_pos.y;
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

// 对各自米制波段的平滑随机高度场求梯度。各格的浪峰由邻域共同决定，
// 避免恒定相位波列在低角度视线下形成横贯整条河的亮带。
vec2 wave_band(vec2 p, vec2 dir, float wavelength, float pixel, float amplitude) {
	float fade = 1.0 - smoothstep(0.10, 0.39, pixel / wavelength);
	if (fade <= 0.0) return vec2(0.0);
	vec2 side = vec2(-dir.y, dir.x);
	vec2 q = vec2(2.0 * dot(p, dir), 1.48 * dot(p, side)) / wavelength;
	ivec2 cell = ivec2(floor(q));
	vec2 f = fract(q);
	vec2 u = f * f * (3.0 - 2.0 * f);
	vec2 du = 6.0 * f * (1.0 - f);
	float a = wx_rand(cell);
	float b = wx_rand(cell + ivec2(1, 0));
	float c = wx_rand(cell + ivec2(0, 1));
	float d = wx_rand(cell + ivec2(1, 1));
	vec2 grad = du * vec2(mix(b - a, d - c, u.y), mix(c - a, d - b, u.x));
	return amplitude * fade * (dir * grad.x + side * (0.74 * grad.y));
}

vec2 wind_waves(vec2 p, vec2 axis, float pixel) {
	vec2 a = vec2(0.86 * axis.x - 0.51 * axis.y, 0.51 * axis.x + 0.86 * axis.y);
	vec2 b = vec2(0.63 * axis.x + 0.78 * axis.y, -0.78 * axis.x + 0.63 * axis.y);
	vec2 short_wave = vec2(0.0);
	if (pixel <= 0.4) short_wave = wave_band(p, a, 0.30, pixel, 0.046);
	return short_wave + wave_band(p, axis, 1.2, pixel, 0.032)
		+ wave_band(p, b, 3.5, pixel, 0.015);
}

float lip_aeration() {
	if (water_lip_count == 0 || v_water.w <= 0.02 || v_water.z > 0.0) return 0.0;
	float fr = length(v_water.xy) / sqrt(9.81 * max(v_water.w, 0.05));
	if (fr <= 1.1) return 0.0;
	float proximity = 0.0;
	for (int i = 0; i < water_lip_count; ++i) {
		vec4 lip = water_lips[i];
		vec2 d = v_world - lip.xz;
		float near_lip = 1.0 - smoothstep(0.04, 1.0, dot(d, d) / (lip.w * lip.w));
		proximity = max(proximity, near_lip * (1.0 - smoothstep(1.0, 4.0, abs(v_level - lip.y))));
	}
	return 0.15 * proximity * smoothstep(1.1, 2.6, fr) * (1.0 - v_ice);
}

void fragment() {
	if (dynamic_water_clip.z > dynamic_water_clip.x && all(greaterThanEqual(v_world, dynamic_water_clip.xy))
			&& all(lessThan(v_world, dynamic_water_clip.zw))) discard;
	vec2 footprint = fwidth(v_world);
	float pixel = max(footprint.x, footprint.y);

	// 水流沿统一网格平流。风只携带表层扰动，不改水动力或湖面高程。
	float speed = length(wx_wind.xy);
	vec2 axis = vec2(0.91, 0.41461); // 波基稳定在世界坐标，风向变化由平流矢量承担。
	vec2 drift = v_water.xy + 0.03 * wx_wind.xy;
	float a = fract(water_time * 0.5);
	float b = fract(a + 0.5);
	vec2 warp = vec2(wx_value(v_world * 0.74), wx_value(v_world * 0.62 + vec2(24.0,7.0))) - 0.5;
	vec2 water_p = v_world + warp * 0.38;
	vec2 ra = wind_waves(water_p - 2.0 * a * drift, axis, pixel);
	vec2 rb = wind_waves(water_p - 2.0 * b * drift, axis, pixel);
	float motion = max(smoothstep(0.05, 1.0, length(v_water.xy)), smoothstep(0.0, 7.0, speed));

	// 水下抬头仰视水面：呈现斯涅尔窗口（折射天光与云影）及临界角外的暗青全内反射。
	if (!FRONT_FACING) {
		float under_edge = smoothstep(0.018, 0.10, v_water.w);
		if (under_edge <= 0.0) discard;
		vec2 under_slope = mix(ra, rb, abs(2.0 * a - 1.0)) * mix(0.42, 1.0, motion) * (1.0 - v_ice);
		NORMAL_MAP = water_finite_ripple(under_slope * 1.15, max(v_water.w, 0.12));
		float cos_v = abs(dot(normalize(NORMAL), normalize(VIEW)));
		float cos_eff = clamp(cos_v + dot(under_slope, vec2(0.45, 0.45)), 0.0, 1.0);
		// 淡水折射率 1.333 对应全内反射临界角 ~48.6°（cos ≈ 0.661）。
		float snell = smoothstep(0.54, 0.72, cos_eff);
		float rim = smoothstep(0.45, 0.63, cos_eff) * (1.0 - smoothstep(0.66, 0.82, cos_eff));
		float cam_dist = length(VERTEX);
		vec3 under_trans = exp(-water_absorb * min(cam_dist, 12.0));
		vec2 refr_uv = clamp(SCREEN_UV + under_slope * (0.045 + 0.03 * rim), vec2(0.002), vec2(0.998));
		vec3 sky_refr = textureLod(water_screen, refr_uv, 0.0).rgb * under_trans * vec3(0.84, 0.96, 1.0);
		vec3 tir_col = mix(vec3(0.012, 0.068, 0.092), vec3(0.032, 0.145, 0.172),
			clamp(rim + 0.35 * under_trans.g, 0.0, 1.0)) * (1.0 - 0.35 * wx_misc.y);
		vec3 under_body = mix(tir_col, vec3(0.022, 0.115, 0.138), snell * 0.45);
		vec3 under_emit = mix(tir_col * 0.42, sky_refr * 0.92, snell) + sky_refr * (0.18 * rim);
		ALBEDO = mix(under_body, ice_color * 0.72, v_ice);
		EMISSION = under_emit * (1.0 - v_ice);
		ALPHA = mix(mix(0.92, 0.68, snell), 0.96, v_ice) * under_edge;
		ROUGHNESS = mix(0.14, 0.32, v_ice);
		SPECULAR = 0.35;
	} else {
		float vertical;
		float gap = water_scene_gap(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, INV_VIEW_MATRIX, vertical);
		float depth = max(0.0, min(v_water.w, vertical));
		float contact = depth;
		if (depth < 0.16 && pixel < 1.15) {
			float edge = smoothstep(0.015, 0.04, depth) * (1.0 - smoothstep(0.08, 0.16, depth));
			contact += 0.016 * edge * shore_contact_noise(v_world, pixel);
		}
		// 与动态水 2 cm 几何起画门槛衔接，浅水区平滑淡入消除岸缘冒片。
		float shallow = smoothstep(0.018, 0.17, contact);
		float visibility = water_contact_visibility(gap, v_world_scale, VERTEX) * shallow;
		if (visibility <= 0.0) discard;

		vec2 slope = mix(ra, rb, abs(2.0 * a - 1.0)) * mix(0.38, 1.0, motion) * shallow * (1.0 - v_ice);
		NORMAL_MAP = water_finite_ripple(slope, depth);

		// 屏幕透射和接触边沿沿用同一条真实视线。
		vec3 albedo;
		vec3 emission;
		float opacity;
		float rough = 0.16 + 0.065 * motion + 0.055 * (1.0 - shallow);
		float spec = 0.36;
		water_optics_shade(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, NORMAL, VIEW,
			gap, depth, false, vec2(0.0), lip_aeration(), 0.0, rough, spec, albedo, emission, opacity);
		ALBEDO = mix(albedo, ice_color, v_ice);
		EMISSION = emission * (1.0 - v_ice);
		ALPHA = mix(opacity, 1.0, v_ice) * visibility;
		ROUGHNESS = mix(rough, 0.3, v_ice);
		SPECULAR = spec;

		// 从陡岸向下看时，遮住水面的可能是前方干岸肩，真实的浅缘在其后。
		// 只在水侧用已有不透明深度估算近景轮廓覆盖率。沿投影重力方向找前景，
		// 在 18 mm 的投影范围内滤波，不改变水面位置，也不在干地上绘水。
		float pixel_height = 2.0 * abs(VERTEX.z * INV_PROJECTION_MATRIX[1][1]) / VIEWPORT_SIZE.y;
		vec2 down = vec2(-VIEW_MATRIX[1].x, VIEW_MATRIX[1].y);
		if (pixel_height < 0.018 && depth > 0.14 && dot(down, down) > 0.25) {
			float radius = min(4.0, 0.018 / max(pixel_height, 0.0001));
			vec2 stride_uv = normalize(down) / VIEWPORT_SIZE;
			vec2 probe = SCREEN_UV + stride_uv * radius;
			if (all(greaterThan(probe, vec2(0.0))) && all(lessThan(probe, vec2(1.0)))) {
				vec3 lip = water_bed_view(probe, INV_PROJECTION_MATRIX) - VERTEX;
				vec3 offset = mat3(INV_VIEW_MATRIX) * lip;
				if (lip.z > 0.0 && offset.y > 0.0 && offset.y < 1.5) {
					float relief = shore_contact_noise(v_world + offset.xz, pixel_height);
					float span = radius * (0.74 + 0.26 * relief);
					float cover = 0.0;
					for (int i = 1; i <= 4; ++i) {
						vec2 uv = SCREEN_UV + stride_uv * (float(i) * 0.25 * span);
						vec3 delta = water_bed_view(uv, INV_PROJECTION_MATRIX) - VERTEX;
						if (delta.z > 0.0 && (mat3(INV_VIEW_MATRIX) * delta).y > 0.0) cover += 0.25;
					}
					cover *= 0.73 * smoothstep(1.0, 2.0, radius) * (1.0 - smoothstep(1.0, 1.5, offset.y));
					vec3 bank = textureLod(water_screen, probe, 0.0).rgb;
					ALBEDO *= 1.0 - cover;
					EMISSION = mix(EMISSION, bank, cover);
					ALPHA = mix(ALPHA, 1.0, cover);
					SPECULAR *= 1.0 - cover;
				}
			}
		}
	}
}
