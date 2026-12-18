// 远水仍以真实水位和水深绘制。保持近景的曲率与积温冰层，不读取屏幕与深度。
shader_type spatial;
render_mode blend_mix, cull_back, depth_draw_always, specular_schlick_ggx;

#include "res://shaders/weather.gdshaderinc"
#include "res://shaders/planet_curve.gdshaderinc"

varying float depth_m;
varying float ice;
uniform vec4 dynamic_water_clip = vec4(0.0, 0.0, -1.0, -1.0);
varying vec2 v_world;

void vertex() {
	vec3 p = (MODEL_MATRIX * vec4(VERTEX,1.0)).xyz;
	v_world = p.xz;
	depth_m = CUSTOM0.w;
	float flowing = (1.0 - CUSTOM0.z) * smoothstep(0.02,0.22,length(CUSTOM0.xy));
	float freeze = mix(8.0, CUSTOM0.w < 1.2 ? 8.0 : 20.0, flowing);
	ice = smoothstep(freeze-2.0,freeze+2.0,wx_elev_row(p.y-depth_m*flowing,0).g);
	VERTEX += planet_visual(p) - p;
	NORMAL = planet_visual_normal(p,NORMAL);
}

void fragment() {
	if (dynamic_water_clip.z > dynamic_water_clip.x && all(greaterThanEqual(v_world, dynamic_water_clip.xy))
			&& all(lessThan(v_world, dynamic_water_clip.zw))) discard;
	float shallow = smoothstep(0.018, 0.17, depth_m);
	if (shallow <= 0.0 && ice <= 0.0) discard;
	float grazing = pow(1.0-clamp(dot(NORMAL,VIEW),0.0,1.0),5.0);
	float deep = 1.0-exp(-0.85*max(depth_m,0.0));
	vec3 water = mix(vec3(0.13,0.25,0.20),vec3(0.014,0.09,0.10),deep);
	ALBEDO = mix(water,vec3(0.60,0.72,0.82),ice);
	ROUGHNESS = mix(0.18,0.42,ice);
	SPECULAR = mix(0.28,0.5,grazing);
	ALPHA = mix(0.28+0.58*deep,0.96,max(grazing,ice)) * mix(shallow,1.0,ice);
}
