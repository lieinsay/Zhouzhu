// 水体光学（河、湖共用；复核稿 W0）：颜色由视线在水里实际走过的路程决定，不由河心深度或流量指数决定。
//   透射 = exp(−每米衰减 × 水中路程)（逐通道）；透得过的部分直接是屏幕上已画好的河床/湖底，透不过的部分是水本身散射的颜色。
//   水中路程 = 不透明几何（深度缓冲）到相机的距离 − 水面到相机的距离：浅滩薄、深槽厚，靠同一份几何自然分出深浅。
//   按光程连续计算透射，贴岸处透出实际地面；水源几何的边界不会生成色带或白线。
// 每米衰减与散射色是「淡水」色类的轻量预设（复核稿 X8：色类附吸收色与清度级），不是实测水质。
#ifdef ISLAND_FRESHWATER
// 连续实床的淡水预设。红光先衰减，其次是绿光；薄水层仍以底色为主。
uniform vec3 water_absorb = vec3(0.52, 0.23, 0.125);
#else
uniform vec3 water_absorb = vec3(0.42, 0.15, 0.10);
#endif
uniform vec3 water_scatter : source_color = vec3(0.09, 0.24, 0.27);

// 菲涅耳：反射交给引擎的高光（SPECULAR 0.5 ≈ F0 0.04），透过来的与水自身散射按 1 − F 减掉，免得掠射处又亮又透
float water_fresnel(vec3 p_normal, vec3 p_view) {
	float c = clamp(dot(p_normal, p_view), 0.0, 1.0);
	return 0.04 + 0.96 * pow(1.0 - c, 5.0);
}

#ifdef ISLAND_FRESHWATER
uniform float dynamic_water_border_offset = 0.0;

// 动态与近、远静水复用这一判定。屏幕行列和未弯曲世界坐标不随材质角色改变。
float bayer4x4(vec2 pixel) {
    ivec2 p = ivec2(pixel) & ivec2(3);
    int lo = ((p.x ^ p.y) & 1) * 2 + (p.y & 1);
    int hi = ((p.x ^ p.y) & 2) + ((p.y >> 1) & 1);
    return (float(4 * lo + hi) + 0.5) / 16.0;
}

bool dynamic_water_pixel(vec2 world_xz, vec4 rect, vec2 pixel) {
    vec2 d = min(world_xz - rect.xy, rect.zw - world_xz);
    return bayer4x4(pixel) < smoothstep(0.0, 8.0, min(d.x, d.y) + dynamic_water_border_offset);
}

// 透底用实际视线光程，散射还受从水面向下的入射光衰减控制。
// 取实测水柱和场景交点垂差的较小值，防止掠岸长光程把薄水染成深潭。
vec3 freshwater_scatter(float column) {
	vec2 lost = vec2(1.0) - exp(-water_absorb.rg * column);
	vec3 green = vec3(0.009, 0.135, 0.122);
	vec3 blue = vec3(0.006, 0.051, 0.153);
	vec3 volume = mix(green, blue, smoothstep(0.34, 0.76, lost.g));
	return mix(water_scatter, volume, smoothstep(0.16, 0.64, lost.r));
}
#endif


#ifndef DISTANT_FRESHWATER
uniform sampler2D water_screen : hint_screen_texture, filter_linear;
uniform sampler2D water_depth : hint_depth_texture, filter_nearest;
global uniform float water_time;

// 不透明几何在视空间的位置（Forward+ / Vulkan：NDC 的 z 就是深度缓冲原值，反向 Z）
vec3 water_scene_view(vec2 p_uv, mat4 p_inv_projection, out bool sky) {
	float raw = texture(water_depth, p_uv).r;
	sky = raw <= 1e-6;
	// 反向 Z 的天空没有交点，不能对无穷远齐次坐标做透视除法。
	if (sky) return vec3(0.0, 0.0, -1e6);
	vec4 view = p_inv_projection * vec4(p_uv * 2.0 - 1.0, raw, 1.0);
	return view.xyz / view.w;
}

vec3 water_bed_view(vec2 p_uv, mat4 p_inv_projection) {
	bool sky;
	return water_scene_view(p_uv, p_inv_projection, sky);
}

float water_scene_gap(vec2 uv, vec3 vertex_pos, mat4 inv_proj, mat4 inv_view, out float vertical) {
	bool sky;
	vec3 bed = water_scene_view(uv, inv_proj, sky);
	if (sky) {
		vertical = 1e4;
		return 1e4;
	}
	vec3 separation = bed - vertex_pos;
	vertical = max(-(mat3(inv_view) * separation).y, 0.0);
	return max(dot(separation, normalize(vertex_pos)), 0.0);
}

// rgb 为透射率，a 为水面到背景交点的垂直高差（米）。
vec4 water_transmit(vec2 p_uv, vec3 p_vertex, mat4 p_inv_projection, mat4 p_inv_view, out float ray_gap) {
	float vertical;
	ray_gap = water_scene_gap(p_uv, p_vertex, p_inv_projection, p_inv_view, vertical);
	return vec4(exp(-water_absorb * ray_gap), vertical);
}

#ifdef ISLAND_FRESHWATER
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

#endif

// Two separately transformed float surfaces cannot be reliably ordered within
// their world/view coordinate precision. Fade that contact on every water path.
float water_contact_visibility(float gap, float world_scale, vec3 view_pos) {
	float margin = 2.0 * 1.1920929e-7 * max(1.0, max(world_scale, length(view_pos)));
	return smoothstep(margin, 2.0 * margin, gap);
}

// The alpha blend already transmits the common part of all three channels.
// Add only the coloured remainder of the scene and the water's own scattering.
void water_surface(vec3 transmission, vec2 uv, float fresnel, vec3 scatter, out vec3 albedo, out vec3 emission, out float opacity) {
	float through = min(transmission.r, min(transmission.g, transmission.b));
	float keep = 1.0 - fresnel;
	opacity = max(0.000001, 1.0 - keep * through);
	albedo = keep * scatter * (vec3(1.0) - transmission) / opacity;
	emission = keep * textureLod(water_screen, uv, 0.0).rgb * (transmission - vec3(through)) / opacity;
}

void water_surface(vec3 transmission, vec2 uv, float fresnel, out vec3 albedo, out vec3 emission, out float opacity) {
	water_surface(transmission, uv, fresnel, water_scatter, albedo, emission, opacity);
}

// 切线空间的水纹（NORMAL_MAP）：x 顺着切线（河是顺水方向），y 横着；p_phase 已乘过流速。
// 几组斜交的波错开方向，免得排成一格一格的横纹；p_amp 由调用方按像素覆盖的米数压低（远处波长小于像素就不画，免得摩尔纹）。
vec3 water_ripple_map(float p_along, float p_lateral, float p_phase, float p_amp) {
	float w1 = sin(p_along * 0.9 - p_phase * 2.6 + sin(p_lateral * 1.3 + p_along * 0.21) * 1.6);
	float w2 = sin(p_along * 1.7 + p_lateral * 1.1 - p_phase * 4.1);
	float w3 = sin(p_along * 0.6 - p_lateral * 1.9 - p_phase * 1.9);
	float w4 = sin(p_along * 3.1 - p_lateral * 0.7 - p_phase * 5.3);
	return vec3(0.5 + p_amp * (0.035 * w1 + 0.025 * w2 + 0.02 * w4), 0.5 + p_amp * (0.03 * w3 + 0.02 * w2), 1.0); // 引擎只取 xy（z 自己补），不能整体归一化
}

vec3 water_finite_ripple(vec2 slope, float depth) {
	// Miche finite-depth wave steepness; the longest resolved ripple has k=0.9/m.
	float bound = 0.446 * tanh(0.9 * max(depth, 0.0));
	slope *= min(1.0, bound / max(length(slope), 1e-8));
	return vec3(0.5 + 0.5 * slope, 1.0);
}

// 波纹按像素覆盖的米数淡出：一个像素超过约 1.5 m 时波长（2–7 m）已画不清
float water_ripple_fade(float p_along, float p_lateral) {
	return clamp(1.0 - 0.65 * max(fwidth(p_along), fwidth(p_lateral)), 0.0, 1.0);
}

#ifdef ISLAND_FRESHWATER
// 原视线只测一次，供岸线覆盖率与光程共用。贴床时 thickness 是实测水柱，离床时是局部壳厚。
void water_optics_shade(vec2 uv, vec3 vertex_pos, mat4 inv_proj, vec3 n, vec3 v,
		float ray_gap, float thickness, bool detached, vec2 refr_offset, float aeration, float turbidity,
		inout float roughness, inout float specular, out vec3 albedo, out vec3 emission, out float opacity) {
	float path = ray_gap;
	if (detached) path = min(ray_gap, thickness / max(0.25, abs(dot(n, v))));
	float air = clamp(aeration, 0.0, 1.0);
	float silt = clamp(turbidity, 0.0, 1.0);
	vec3 absorb = water_absorb + silt * vec3(0.67, 1.03, 1.42);
	vec3 transmission = exp(-absorb * path);
	vec3 scatter = mix(freshwater_scatter(thickness), vec3(0.33, 0.215, 0.094), silt);
	// 微泡使透射逐渐转为漫散射。薄水丝破碎后仍有柔和泡沫，亮度留给环境照明。
	float foam = smoothstep(0.28, 1.0, air);
	transmission *= (1.0 - air) * (1.0 - 0.82 * foam);
	vec3 bubbles = mix(vec3(0.125, 0.35, 0.38), vec3(0.76, 0.86, 0.89), foam);
	scatter = mix(scatter, bubbles, air * (2.0 - air));
	float fresnel = water_fresnel(n, v) * (1.0 - 0.84 * air);
	roughness = mix(roughness, 0.81, air);
	specular *= 1.0 - 0.78 * air;
	if (any(notEqual(refr_offset, vec2(0.0)))) {
		vec2 probe_uv = clamp(uv + refr_offset, vec2(0.002), vec2(0.998));
		// 视空间朝 -Z，偏移处更靠近相机的崖缘不能被拉到水里。
		if (water_bed_view(probe_uv, inv_proj).z > vertex_pos.z) probe_uv = uv;
		float keep = 1.0 - fresnel;
		albedo = keep * scatter * (vec3(1.0) - transmission);
		emission = keep * textureLod(water_screen, probe_uv, 0.0).rgb * transmission;
		opacity = 1.0; // 覆盖以外才显露原背景，透射全部来自上面的单次采样。
	} else {
		water_surface(transmission, uv, fresnel, scatter, albedo, emission, opacity);
	}
}
#endif
#endif
