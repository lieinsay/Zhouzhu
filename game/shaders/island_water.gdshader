// ZIB1 河、湖共用同一套顶点、切线空间和光程。顶点 y 已是当刻真实水位。
// CUSTOM0 为世界平面流速 (m/s)、静水混合权重和到床面的垂直水深 (m)。
shader_type spatial;
render_mode blend_mix, cull_back, depth_draw_always, specular_schlick_ggx;

#include "res://shaders/weather.gdshaderinc"
#include "res://shaders/shore_contact.gdshaderinc"
#include "res://shaders/planet_curve.gdshaderinc"
#define ISLAND_FRESHWATER
#include "res://shaders/water_optics.gdshaderinc"

uniform vec3 ice_color : source_color = vec3(0.80, 0.87, 0.92);
uniform float ice_small_depth = 1.2;
// 仅本群静态水材质在动态窗口发布后启用，动态材质及旧场景保持空框。
uniform vec4 dynamic_water_clip = vec4(0.0, 0.0, -1.0, -1.0);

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

void fragment() {
	if (dynamic_water_clip.z > dynamic_water_clip.x && all(greaterThanEqual(v_world, dynamic_water_clip.xy))
			&& all(lessThan(v_world, dynamic_water_clip.zw))) discard;
	vec2 footprint = fwidth(v_world);
	float pixel = max(footprint.x, footprint.y);
	float gap;
	vec4 trans = water_transmit(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, INV_VIEW_MATRIX, gap);
	float depth = max(0.0, min(v_water.w, trans.a));
	float contact = depth;
	if (depth < 0.14 && pixel < 1.15) {
		float edge = smoothstep(0.0, 0.025, depth) * (1.0 - smoothstep(0.07, 0.14, depth));
		contact += 0.018 * edge * shore_contact_noise(v_world, pixel);
	}
	float shallow = smoothstep(0.0, 0.15, contact);
	float visibility = water_contact_visibility(gap, v_world_scale, VERTEX) * shallow;
	if (visibility <= 0.0) discard;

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
	vec2 slope = mix(ra, rb, abs(2.0 * a - 1.0)) * mix(0.38, 1.0, motion) * shallow * (1.0 - v_ice);
	NORMAL_MAP = water_finite_ripple(slope, depth);

	// 屏幕透射和接触边沿沿用同一条真实视线。
	vec3 albedo;
	vec3 emission;
	float opacity;
	vec3 transmit = trans.rgb;
	float fresnel = water_fresnel(NORMAL, VIEW);
	water_surface(transmit, SCREEN_UV, fresnel, freshwater_scatter(depth), albedo, emission, opacity);
	ALBEDO = mix(albedo, ice_color, v_ice);
	EMISSION = emission * (1.0 - v_ice);
	ALPHA = mix(opacity, 1.0, v_ice) * visibility;
	ROUGHNESS = mix(0.16 + 0.065 * motion + 0.055 * (1.0 - shallow), 0.3, v_ice);
	SPECULAR = 0.36;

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
