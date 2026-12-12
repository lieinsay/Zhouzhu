// 岛群的地皮（src/terrain_tile.* 建的地面块，World 挂上）。
// 底色是顶点色（sRGB，按地表份额混好的「盛夏」样子），再按时令换季、按天气盖雪、雨后变深：
//   CUSTOM0（RGBA8）是这一点的季相份额：草、田、灌丛、林（露岩、河床、崖壁、岛底是 0）；
//   时令从海拔表（weather.gdshaderinc 的 wx_elev，Atmosphere 每帧设）按这一点的海拔取：绿度、叶、秋色、春芽、作物季相、积雪。
//   草：不绿时枯黄；灌丛：冬天发褐；田：休耕的土色 → 青苗 → 黄熟；林：高处多针叶（不换季），阔叶的秋色、光秃。
//   雪：积雪水当量按碎斑进退（雪线不是一条等高线），陡坡挂不住、背阴坡（南半球朝南）多留一点。
//   雨后：底色压暗、糙度降下来（湿地皮反光）。
// 画面按真球面弯（planet_curve.gdshaderinc，行星计划 P1）：时令、积雪按没弯过的位置（海拔、坡度）取，只有画出来的位置与法线弯。
shader_type spatial;
render_mode cull_back, specular_schlick_ggx, world_vertex_coords;

#include "res://shaders/weather.gdshaderinc"
#include "res://shaders/shore_contact.gdshaderinc"
#include "res://shaders/planet_curve.gdshaderinc"
#include "res://shaders/ground_detail.gdshaderinc"

uniform vec3 straw : source_color = vec3(0.62, 0.55, 0.34);
uniform vec3 shrub_winter : source_color = vec3(0.42, 0.36, 0.26);
uniform vec3 fallow : source_color = vec3(0.46, 0.38, 0.28);
uniform vec3 sprout : source_color = vec3(0.34, 0.50, 0.21);
uniform vec3 ripe : source_color = vec3(0.74, 0.63, 0.31);
uniform vec3 autumn_leaf : source_color = vec3(0.60, 0.38, 0.17);
uniform vec3 bare_wood : source_color = vec3(0.37, 0.32, 0.27);
uniform vec3 spring_leaf : source_color = vec3(0.40, 0.58, 0.24);
uniform vec3 snow_color : source_color = vec3(0.93, 0.95, 0.98);

varying vec3 v_world;
varying vec3 v_group; // 这一群的平面坐标（碎斑按它取：邻群摆了刚体变换，换锚前后花样不变）
varying vec3 v_up; // 这一群的平面里的法线
varying vec4 v_season;
varying vec4 v_surface;
varying vec2 v_hydro;
varying vec2 v_bank;

// 只在实床凹地内解析比地块网格小的土面碎斑。坡向高差压低下坡侧的溢流口。
// 单元内随机偏心的浅碟与小尺度泥粒混合，未到 5 mm 的水膜只改变粗糙度。
float puddle_cover(vec2 p, vec3 up, float capacity, float pixel) {
	// 用不规则微地势割开大洼，起伏高于局部溢流水位的砂脊仍然露出。
	vec2 distortion = vec2(wx_value(p * 0.85), wx_value(1.17 * p + vec2(3.0, 19.0))) - 0.5;
	vec2 q = (p + distortion * 0.74) / 3.8;
	ivec2 cell = ivec2(floor(q));
	vec2 rnd = vec2(wx_rand(cell), wx_rand(cell + ivec2(19, 91)));
	vec2 r = fract(q) - 0.5 - 0.16 * (rnd - 0.5);
	vec2 radius = vec2(0.13, 0.11) + 0.24 * rnd;
	vec2 local = r / radius;
	float edge = dot(local, local);
	float grains = 0.68 * wx_value(p * 2.17) + 0.32 * wx_value(p * 5.07);
	float lip = 0.06 * min(1.0, 1.35 * capacity) - length(up.xz * radius) * 3.8;
	float depth = min(0.06, lip - 0.055 * edge + 0.066 * (grains - 0.58));
	float aa = min(0.018, pixel * 0.060);
	return smoothstep(0.005, 0.010 + aa, depth) * (1.0 - smoothstep(0.75, 1.0, edge))
		* smoothstep(0.99904822, 0.99965, up.y) * (1.0 - smoothstep(0.15, 0.60, pixel));
}

// 每个落点独立计时，水环扩散到边缘前衰减。按屏幕足迹滤掉不可分辨的短波。
vec2 rain_ring(vec2 p, float pixel, float time) {
	vec2 q = p / 0.64;
	ivec2 cell = ivec2(floor(q));
	float t = time * 1.85 + wx_rand(cell);
	ivec2 event_id = cell + ivec2(41, 113) * int(floor(t));
	vec2 center = vec2(wx_rand(event_id), wx_rand(event_id + ivec2(67, 3)));
	vec2 r = fract(q) - 0.5 - 0.25 * (center - 0.5);
	float age = fract(t);
	float radius = length(r);
	float d = (radius - age * 0.46) / (0.035 + pixel / 0.64);
	float ring = d * exp(-d * d) * smoothstep(0.0, 0.12, age) * (1.0 - smoothstep(0.5, 0.92, age));
	return (r / max(radius, 0.001)) * ring * (1.0 - smoothstep(0.012, 0.056, pixel));
}

// 粒径控制砾石的表观大小和密度。近处保留圆砾的高光面与接地阴影，中远景只保留砂砾色带。
vec3 shore_gravel(vec2 p, float grain, float pixel, vec3 sand) {
	// 格距固定在群坐标。每块卵石独立偏移、旋转和定径，并在相邻格中寻找最近的表面。
	// 砾石沿砂带聚集，露出的细沙不会按方格重复。
	float pitch = 0.145;
	float resolved = 1.0 - smoothstep(0.06, 0.52, pixel / pitch);
	if (resolved < 0.001) return sand;
	vec2 u = mat2(vec2(0.8, 0.6), vec2(-0.6, 0.8)) * p / pitch;
	u += 0.32 * vec2(wx_value(2.3 * p), wx_value(3.6 * p));
	float deposit = wx_value(p * 0.84) * 0.62 + wx_value(p * 3.1) * 0.38;
	float concentration = smoothstep(0.24, 0.68, deposit + 0.18 * grain);
	ivec2 origin = ivec2(floor(u));
	float nearest = 2.0;
	float tone = 0.0;
	float relief = 0.0;
	for (int j = -1; j <= 1; j++) {
		for (int i = -1; i <= 1; i++) {
			ivec2 cell = origin + ivec2(i, j);
			vec2 center = vec2(wx_rand(cell), wx_rand(cell + ivec2(3, 11)));
			vec2 offset = fract(u) - vec2(float(i), float(j)) - center;
			float radius = wx_rand(cell + ivec2(29, 8));
			vec2 dir = normalize(center - vec2(0.499, 0.502));
			vec2 v = vec2(dot(offset, dir), dot(offset, vec2(-dir.y, dir.x)));
			v.y *= 1.10 + 0.83 * wx_rand(cell + ivec2(15, 1));
			v /= (0.115 + 0.41 * radius * radius) * mix(0.50, 1.12, grain) * (0.62 + 0.55 * concentration);
			float d = dot(v,v);
			if (d < nearest) {
				nearest = d;
				tone = wx_rand(cell + ivec2(2, 57));
				relief = dot(offset, vec2(0.6, 0.8));
			}
		}
	}
	float aa = 0.06 + 2.0 * pixel / pitch;
	float pebble = 1.0 - smoothstep(0.66 - aa, 1.0 + aa, nearest);
	vec3 rock = mix(vec3(0.125, 0.107, 0.086), vec3(0.41, 0.38, 0.32), tone);
	rock *= 1.06 - 0.32 * nearest - 0.44 * relief;
	vec3 bed = sand * (1.0 + resolved * (0.10 - 0.20 * concentration));
	return mix(bed, rock, resolved * pebble * (0.40 + 0.57 * concentration));
}

void vertex() {
	// world_vertex_coords：VERTEX、NORMAL 已是世界（平面）坐标
	v_world = VERTEX;
	v_group = wx_group_pos(VERTEX);
	v_up = normalize(mat3(wx_group_inv) * NORMAL);
	v_season = CUSTOM0;
	v_surface = CUSTOM1;
	v_hydro = UV;
	v_bank = UV2;
	COLOR.rgb = wx_srgb_to_linear(COLOR.rgb);
	VERTEX = planet_visual(v_world);
	NORMAL = planet_visual_normal(v_world, NORMAL);
}

void fragment() {
	vec3 base = COLOR.rgb;
	vec4 e0 = wx_elev_row(v_world.y, 0); // 积雪 mm、负积温、绿、叶
	vec4 e1 = wx_elev_row(v_world.y, 1); // 秋色、春芽、作物、日均温
	float herb = v_season.r, field = v_season.g, shrub = v_season.b, forest = v_season.a;
	float blotch = wx_blotch(v_group.xz / 23.0);
	base *= ground_surface_detail(v_group, v_up, v_surface, distance(v_world,CAMERA_POSITION_WORLD));
	float dormant = clamp(1.0 - e0.b, 0.0, 1.0);

	// 草：不绿时枯黄（碎斑：有的地方先黄）
	base = mix(base, straw, herb * clamp(dormant * (0.75 + 0.5 * blotch), 0.0, 0.9));
	// 春芽：一片嫩绿
	base = mix(base, spring_leaf, (herb + forest * 0.5) * e1.g * 0.35);
	// 灌丛：冬天发褐
	base = mix(base, shrub_winter, shrub * dormant * 0.7);
	// 田：作物季相（0 休耕 → 青苗 → 黄熟 → 收了又是土）
	float c = e1.b;
	vec3 crop = c < 0.06 ? fallow : (c < 0.6 ? mix(fallow, sprout, smoothstep(0.06, 0.3, c)) : mix(sprout, ripe, smoothstep(0.6, 0.95, c)));
	base = mix(base, crop, field * 0.75);
	// 林：阔叶的份额随海拔减（千米以上针叶渐多），阔叶秋色、落光了露出枝干的褐灰
	float broadleaf = clamp(1.3 - (v_world.y - 700.0) / 700.0, 0.2, 0.85) * (0.8 + 0.4 * blotch);
	vec3 canopy = mix(base, autumn_leaf, e1.r * 0.85);
	canopy = mix(canopy, bare_wood, clamp(1.0 - e0.a, 0.0, 1.0));
	base = mix(base, canopy, forest * broadleaf);

	vec3 up = normalize(v_up);
	vec2 p = v_group.xz;
	vec2 footprint = fwidth(p);
	float pixel = max(footprint.x, footprint.y);
	vec2 shore_pixel = fwidth(v_world.xz);
	float wet_bank = 0.0;
	if (v_bank.y >= 1.0 - 0.0001) {
		float grain = clamp(v_bank.y - 1.0, 0.0, 1.0);
		float exposure = v_bank.x;
		float d = v_hydro.y;
		float contact = d;
		if (d > -0.45 && d < -0.10) {
			float span = smoothstep(-0.45, -0.39, d) * (1.0 - smoothstep(-0.17, -0.10, d));
			contact += 0.04 * span * shore_contact_noise(v_world.xz, max(shore_pixel.x, shore_pixel.y));
		}
		wet_bank = smoothstep(-0.45, -0.15, contact);
		float large = wx_value(p / 37.0);
		float patch = wx_value(p / 5.7);
		float chip = mix(0.5, wx_value(p / 0.67), 1.0 - smoothstep(0.10, 0.44, pixel));
		// 土层厚度已折入岩面份额。与连续坡度混合，远处保留整块岩色和山体明暗。
		float rock = v_surface.r * (1.0 - smoothstep(0.42, 0.92, up.y));
		float strata = wx_value(vec2(v_group.y / 12.0 + 0.7 * patch, dot(p, vec2(0.009, 0.006))));
		base = mix(base, mix(base, vec3(0.23, 0.205, 0.175), 0.32) * (0.82 + 0.32 * strata), rock);
		base *= 0.79 + 0.20 * large + 0.13 * patch + 0.09 * chip;
		float grass = smoothstep(0.38, 0.72, 0.60 * patch + 0.40 * chip) * (1.0 - smoothstep(0.14, 0.74, exposure));
		float bar = max(exposure, v_surface.g) * (1.0 - rock);
		float sand_fraction = clamp(0.25 + 0.40 * grain + 0.65 * (patch - 0.5) + 0.28 * (chip - 0.5), 0.0, 1.0);
		vec3 sand = mix(vec3(0.155, 0.105, 0.062), vec3(0.39, 0.305, 0.191), sand_fraction);
		if (bar > 0.005) {
			sand = shore_gravel(p, grain, pixel, sand);
			base = mix(base, sand, smoothstep(0.0, 0.82, bar) * (1.0 - grass * 0.85) * 0.86);
		}
		// 土面砂砾和岸草沿沉积带聚散。用多个非同轴尺度，让近景能分辨小草纹和砂粒。
		float resolved = 1.0 - smoothstep(0.045, 0.20, pixel);
		float patches = smoothstep(0.23, 0.72, 0.52 * chip + 0.32 * patch + 0.16 * large);
		float grassland = (1.0 - smoothstep(0.04, 0.60, bar)) * (1.0 - v_surface.r) * herb;
		base = mix(base, base * mix(vec3(0.59,0.68,0.61),vec3(1.29,1.22,1.10),patches), grassland);
		if (resolved > 0.001) {
			vec2 ground_q = mat2(vec2(0.94,0.342),vec2(-0.342,0.94)) * p;
			float blade = wx_value(ground_q * vec2(17.2, 5.9) + vec2(chip, 0.0));
			float soil = wx_value(ground_q * vec2(7.7, 9.1));
			float shoots = smoothstep(0.54, 0.86, 0.6 * blade + 0.4 * soil);
			float texture_weight = (blade - 0.5) * 0.45 + (soil - 0.5) * 0.25;
			base *= 1.0 + resolved * (texture_weight + 0.55 * shoots * grassland);
			float grit = wx_value(ground_q * 38.4) - 0.5;
			base *= 1.0 + 0.30 * grit * (1.0 - smoothstep(0.006,0.028,pixel));
		}
	}
	// 雪层覆盖岩面、沉积带和上部岸草。
	float snow_mm = e0.r * (0.55 + 0.9 * wx_blotch(v_group.xz / 61.0 + vec2(17.0, 5.0))) * (1.0 + 0.5 * up.z * wx_hemi());
	float cover = smoothstep(0.8, 9.0, snow_mm) * smoothstep(0.42, 0.7, up.y); // 五十度上下还挂得住
	base = mix(base, snow_color, cover);

	float wet = max(wx_wet, 1.0 - COLOR.a) * (1.0 - cover);
	float damp = wet_bank * (1.0 - cover);
	base *= (1.0 - 0.23 * wet) * (1.0 - 0.29 * damp);
	float rough = mix(mix(0.94, 0.64, wet), 0.75, cover);
	rough = mix(rough, 0.35, damp);
	float spec = mix(0.33, 0.42, max(wet, damp));
	if (v_hydro.x > 0.06 && cover < 0.5 && up.y > 0.99904822 && pixel < 0.60) {
		float puddle = puddle_cover(p, up, v_hydro.x, pixel) * (1.0 - cover);
		if (puddle > 0.001) {
			vec2 ring = rain_ring(p, pixel, TIME) + rain_ring(p + vec2(0.37, 0.19), pixel, TIME * 0.91);
			vec3 flat_n = vec3(0.0, 1.0, 0.0);
			flat_n.xz = 0.092 * ring * sqrt(wx_misc.z);
			flat_n = transpose(mat3(wx_group_inv)) * normalize(flat_n);
			vec3 flat_view = mat3(VIEW_MATRIX) * planet_visual_normal(v_world, flat_n);
			NORMAL = normalize(mix(NORMAL, flat_view, puddle));
			// 水膜只改变表层 BRDF，天空环境和光照由游戏同一环境探针提供。
			base = mix(base, base * vec3(0.73, 0.78, 0.80), puddle);
			rough = mix(rough, 0.095, puddle);
			spec = mix(spec, 0.52, puddle);
		}
	}
	ALBEDO = base;
	ROUGHNESS = rough;
	SPECULAR = spec;
}
