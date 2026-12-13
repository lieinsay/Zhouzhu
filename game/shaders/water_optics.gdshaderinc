// 水体光学（河、湖共用；复核稿 W0）：颜色由视线在水里实际走过的路程决定，不由河心深度或流量指数决定。
//   透射 = exp(−每米衰减 × 水中路程)（逐通道）；透得过的部分直接是屏幕上已画好的河床/湖底，透不过的部分是水本身散射的颜色。
//   水中路程 = 不透明几何（深度缓冲）到相机的距离 − 水面到相机的距离：浅滩薄、深槽厚，靠同一份几何自然分出深浅。
//   按光程连续计算透射，贴岸处透出实际地面；水源几何的边界不会生成色带或白线。
// 每米衰减与散射色是「淡水」色类的轻量预设（复核稿 X8：色类附吸收色与清度级），不是实测水质。
uniform sampler2D water_screen : hint_screen_texture, filter_linear;
uniform sampler2D water_depth : hint_depth_texture, filter_nearest;
#ifdef ISLAND_FRESHWATER
// 连续实床的淡水预设。红光先衰减，其次是绿光；薄水层仍以底色为主。
uniform vec3 water_absorb = vec3(0.52, 0.23, 0.125);
#else
uniform vec3 water_absorb = vec3(0.42, 0.15, 0.10);
#endif
uniform vec3 water_scatter : source_color = vec3(0.09, 0.24, 0.27);
global uniform float water_time;

// 不透明几何在视空间的位置（Forward+ / Vulkan：NDC 的 z 就是深度缓冲原值，反向 Z）
vec3 water_bed_view(vec2 p_uv, mat4 p_inv_projection) {
	float raw = texture(water_depth, p_uv).r;
	vec4 view = p_inv_projection * vec4(p_uv * 2.0 - 1.0, raw, 1.0);
	return view.xyz / view.w;
}

// rgb 为透射率，a 为水面到背景交点的垂直高差（米）。
vec4 water_transmit(vec2 p_uv, vec3 p_vertex, mat4 p_inv_projection, mat4 p_inv_view, out float ray_gap) {
	vec3 bed = water_bed_view(p_uv, p_inv_projection);
	vec3 separation = bed - p_vertex;
	float path = max(dot(separation, normalize(p_vertex)), 0.0);
	ray_gap = path;
	float vertical = max(-(mat3(p_inv_view) * separation).y, 0.0);
	return vec4(exp(-water_absorb * path), vertical);
}

#ifdef ISLAND_FRESHWATER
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

// 菲涅耳：反射交给引擎的高光（SPECULAR 0.5 ≈ F0 0.04），透过来的与水自身散射按 1 − F 减掉，免得掠射处又亮又透
float water_fresnel(vec3 p_normal, vec3 p_view) {
	float c = clamp(dot(p_normal, p_view), 0.0, 1.0);
	return 0.04 + 0.96 * pow(1.0 - c, 5.0);
}
