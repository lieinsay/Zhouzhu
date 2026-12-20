// 远水仍以真实水位和水深绘制。保持近景的曲率与积温冰层，不读取屏幕与深度。
shader_type spatial;
render_mode blend_mix, cull_back, depth_draw_always, specular_schlick_ggx;

#include "res://shaders/weather.gdshaderinc"
#include "res://shaders/planet_curve.gdshaderinc"
#define ISLAND_FRESHWATER
#define DISTANT_FRESHWATER
#include "res://shaders/water_optics.gdshaderinc"

varying float depth_m;
varying float ice;
#include "res://shaders/water_field.gdshaderinc"
varying float v_field;
varying vec2 v_world;

void vertex() {
    vec4 column = CUSTOM0;
    v_field = water_field_island >= 0 && int(CUSTOM1.x) == water_field_island && dynamic_water_clip.z > dynamic_water_clip.x ? 1.0 : 0.0;
    if (v_field > 0.0) water_elevation(CUSTOM1, VERTEX, column);
	vec3 p = (MODEL_MATRIX * vec4(VERTEX,1.0)).xyz;
	v_world = (wx_group_inv * vec4(p, 1.0)).xz;
	depth_m = column.w;
	float flowing = (1.0 - column.z) * smoothstep(0.02,0.22,length(column.xy));
	float freeze = mix(8.0, column.w < 1.2 ? 8.0 : 20.0, flowing);
	ice = smoothstep(freeze-2.0,freeze+2.0,wx_elev_row(p.y-depth_m*flowing,0).g);
	VERTEX += planet_visual(p) - p;
	NORMAL = planet_visual_normal(p,NORMAL);
}

void fragment() {
	float coverage = 1.0 - v_field * water_detail(v_world);
    if (coverage <= 0.0) discard;
	float shallow = smoothstep(0.018, 0.17, depth_m);
	if (shallow <= 0.0 && ice <= 0.0) discard;
	// 远处用水深和观测角估计光程，使用同源的体散射、菲涅尔和高光，不另取屏幕。
	float fresnel = water_fresnel(NORMAL, VIEW);
	float path = depth_m / max(0.25, dot(NORMAL, VIEW));
	vec3 trans = exp(-water_absorb * path);
	float opacity = max(0.00001, 1.0 - (1.0 - fresnel) * trans.r);
	vec3 water = (1.0 - fresnel) * freshwater_scatter(depth_m) * (vec3(1.0) - trans) / opacity;
	ALBEDO = mix(water, vec3(0.604, 0.730, 0.828), ice);
	ROUGHNESS = mix(0.16 + 0.065 * smoothstep(0.0, 7.0, length(wx_wind.xy)), 0.3, ice);
	SPECULAR = 0.36;
	ALPHA = water_coverage(mix(opacity, 1.0, ice) * mix(shallow, 1.0, ice), coverage);
}
