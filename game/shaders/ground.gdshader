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
#include "res://shaders/cliff_strata.gdshaderinc"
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
// 线性数据，格心在半个纹素处。R 保留退水湿痕，G 仅跟随当前水柱。
#include "res://shaders/water_coverage.gdshaderinc"
uniform sampler2D dynamic_wet_shore : filter_linear, repeat_disable;
uniform vec4 dynamic_wet_rect = vec4(0.0, 0.0, -1.0, -1.0);
uniform int spray_zone_count = 0;
uniform vec4 spray_zone_a[8]; // 群内的真实雾团或碰壁位置、作用半径
uniform vec4 spray_zone_b[8]; // 来自湿壁记忆或在途雾量的强度

varying vec3 v_world;
varying vec3 v_group; // 这一群的平面坐标（碎斑按它取：邻群摆了刚体变换，换锚前后花样不变）
varying vec3 v_up; // 这一群的平面里的法线
varying vec4 v_season;
varying vec4 v_surface;
varying vec2 v_hydro;
varying vec2 v_bank;

// 只在实床凹地内解析比地块网格小的土面碎斑。坡向高差压低下坡侧的溢流口。
// 返回米。容量已经包含土层饱和度、渗透率和实床凹度，纹理起伏不能在干地凭空蓄水。
float puddle_depth(vec2 p, vec3 up, float capacity, float pixel) {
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
	float supply = 0.06 * clamp(capacity, 0.0, 1.0);
	float lip = supply - length(up.xz * radius) * 3.8;
	float depth = clamp(lip - 0.055 * edge + 0.066 * (grains - 0.58), 0.0, supply);
	return depth * (1.0 - smoothstep(0.68, 1.0, edge))
		* smoothstep(0.99904822, 0.99965, up.y) * (1.0 - smoothstep(0.12, 0.60, pixel));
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

// 双尺度实材随粒径变化。沿沉积带改变混合权重，远处只保留河滩底色。
vec3 shore_gravel(vec2 p, float grain, float pixel, vec3 sand) {
	if (pixel >= 0.18 || !ground_gravel_enabled) return sand;
	// 粒径沿岸变化，不能拿它乘整岛坐标，否则远离原点时纹理导数会被放大到只剩平均色。
	vec2 uv = p / max(0.01, ground_gravel_tile_metres);
	vec2 coarse = mat2(vec2(0.8, 0.6),vec2(-0.6, 0.8)) * uv / 1.65;
	float deposit = wx_value(p * 0.63);
	float fraction = smoothstep(0.0, 1.0, grain + deposit - 0.5);
	vec3 rock = mix(texture(ground_gravel_tex,uv / 0.65).rgb,texture(ground_gravel_tex,coarse).rgb,fraction);
	vec3 detail = clamp(rock / max(ground_gravel_mean,vec3(0.001)), vec3(0.42), vec3(1.8));
	return mix(sand, sand * detail, (0.50 + 0.46 * deposit) * (1.0 - smoothstep(0.045,0.18,pixel)));
}

// 与 wx_value 同一五次插值，返回原值与两个偏导。避免在湿砾高光中放大屏幕 2×2 导数组。
vec3 grain_sample(vec2 p) {
	ivec2 cell = ivec2(floor(p));
	vec2 f = fract(p);
	vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
	vec2 du = 30.0 * f * f * (1.0 - f) * (1.0 - f);
	float a = wx_rand(cell), b = wx_rand(cell + ivec2(1,0));
	float c = wx_rand(cell + ivec2(0,1)), d = wx_rand(cell + ivec2(1,1));
	float lo = mix(a,b,u.x), hi = mix(c,d,u.x);
	return vec3(mix(lo,hi,u.y), du * vec2(mix(b-a,d-c,u.y), hi-lo));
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

float cliff_spray(vec3 up) {
	float wet = 0.0;
	for (int i = 0; i < spray_zone_count; ++i) {
        vec4 site = spray_zone_a[i];
        vec3 delta = v_group - site.xyz;
        // wet_wall 按水平控制体存储。带高度的撞击和雾团只润湿真正触及的岩面。
        if (site.y == 0.0) delta.y = 0.0;
        float radial = 1.0 - smoothstep(0.05, 1.0, dot(delta, delta) / max(0.001, site.w * site.w));
        wet = max(wet, spray_zone_b[i].x * radial);
    }
    vec2 span = dynamic_wet_rect.zw - dynamic_wet_rect.xy;
    if (span.x > 0.0) {
        vec2 radial = v_group.xz - 0.5 * (dynamic_wet_rect.xy + dynamic_wet_rect.zw);
        vec2 uv = radial / 832.0 + 0.5;
        float fade = 1.0 - smoothstep(366.0, 400.0, length(radial));
        wet = max(wet, fade * water_bank(uv).a);
    }
    wet *= 1.0 - smoothstep(0.58, 0.98, up.y);
    return wet;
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
	vec3 footprint = fwidth(v_group);
	float pixel = max(footprint.x, footprint.z);
	float grain_pixel = max(pixel, footprint.y);
	vec3 relief = vec3(0.0);
	vec2 shore_pixel = fwidth(v_world.xz);
	float wet_bank = 0.0;
	float submerged = 0.0;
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
		vec2 wet_center = 0.5 * (dynamic_wet_rect.xy + dynamic_wet_rect.zw);
        float radius = distance(p, wet_center);
        if (dynamic_wet_rect.z > dynamic_wet_rect.x && radius < 400.0) {
            vec3 shore = water_bank((p - wet_center) / 832.0 + 0.5).rgb;
            float blend = shore.b * (1.0 - smoothstep(366.0, 400.0, radius));
            if (radius < 256.0) {
                vec2 uv = (p - dynamic_wet_rect.xy) / (dynamic_wet_rect.zw - dynamic_wet_rect.xy);
                vec2 detail_rg = textureLod(dynamic_wet_shore, uv, 0.0).rg;
                shore.rg = mix(shore.rg, detail_rg, 1.0 - smoothstep(224.0, 256.0, radius));
            }
			// 在干湿过渡中保留细砾噪声，纯干、满湿两端不受扰动。
			float detail = 0.16 * shore.r * (1.0 - shore.r);
			float bank = shore.r + detail * shore_contact_noise(v_world.xz, max(shore_pixel.x, shore_pixel.y));
			wet_bank = mix(wet_bank, bank, blend);
			submerged = shore.g * blend;
		}
		// 河漫滩主斑、草簇与砾堆用交错方向，退远后按像素足迹逐级归回均值。
		vec2 q = mat2(vec2(0.8, 0.6), vec2(-0.6, 0.8)) * p;
		float large = wx_value(p / 25.0);
		float patch = mix(wx_value(q / 8.0), 0.5, smoothstep(1.0, 4.0, pixel));
		float chip = mix(wx_value(p / 1.5), 0.5, smoothstep(0.18, 0.72, pixel));
		// 土层厚度已折入岩面份额。与连续坡度混合，远处保留整块岩色和山体明暗。
		float rock = v_surface.r * (1.0 - smoothstep(0.42, 0.92, up.y));
		float strata = wx_value(vec2(v_group.y / 12.0 + 0.7 * patch, dot(p, vec2(0.009, 0.006))));
		base = mix(base, mix(base, vec3(0.23, 0.205, 0.175), 0.32) * (0.82 + 0.32 * strata), rock);
		base *= 0.79 + 0.20 * large + 0.13 * patch + 0.09 * chip;
		float mosaic = smoothstep(0.19, 0.81, 0.39 * large + 0.36 * patch + 0.25 * chip);
		float deposit = exposure + (1.0 - exposure) * v_surface.g;
		float bar = clamp(deposit * (1.0 - rock), 0.0, 1.0);
		// 只移动现有草砾混合带内部的权重，保留纯草、净砾两端和真实干湿界线。
		float edge = 4.0 * bar * (1.0 - bar);
		bar = clamp(bar + edge * (0.50 - mosaic), 0.0, 1.0);
		// 顶点色已混入河床均色。只在草砾共存的干岸恢复草斑的色差，保留季相。
		vec3 shoots_tint = mix(vec3(0.69, 1.02, 0.63), vec3(1.05, 0.92, 0.74), dormant);
		base *= mix(vec3(1.0), shoots_tint, edge * mosaic * herb * (1.0 - wet_bank));
		float grass = smoothstep(0.30, 0.69, mosaic) * (1.0 - smoothstep(0.15, 0.85, bar));
		float sand_fraction = clamp(0.25 + 0.40 * grain + 0.65 * (patch - 0.5) + 0.28 * (chip - 0.5), 0.0, 1.0);
		// 细泥与含水砾石的漫反射较弱，岸缘保留底色和颗粒细节。
		vec3 sand = mix(vec3(0.155, 0.105, 0.062), vec3(0.32, 0.248, 0.157), sand_fraction);
		if (bar > 0.005) {
			sand = shore_gravel(p, grain, pixel, sand);
			base = mix(base, sand, smoothstep(0.0, 1.0, bar) * (1.0 - grass * 0.85) * 0.83);
		}
		// 土面砂砾和岸草沿沉积带聚散。用多个非同轴尺度，让近景能分辨小草纹和砂粒。
		float resolved = 1.0 - smoothstep(0.045, 0.18, pixel);
		float patches = smoothstep(0.23, 0.72, 0.52 * chip + 0.32 * patch + 0.16 * large);
		float grassland = (1.0 - smoothstep(0.04, 0.60, bar)) * (1.0 - v_surface.r) * herb;
		base = mix(base, base * mix(vec3(0.59,0.68,0.61),vec3(1.29,1.22,1.10),patches), grassland);
		if (resolved > 0.001) {
			mat2 axes = mat2(vec2(0.94,0.342),vec2(-0.342,0.94));
			vec2 ground_q = axes * p;
			vec2 blade_scale = vec2(17.2, 5.9), soil_scale = vec2(7.7, 9.1), tilt = vec2(3.1, -5.2);
			vec3 blade = grain_sample(ground_q * blade_scale);
			// 裸岩陡面加入高程，避免水平投影在近垂直处退化为长条。
			vec3 soil = grain_sample(ground_q * soil_scale + v_group.y * tilt);
			float shoots = smoothstep(0.54, 0.86, 0.6 * blade.x + 0.4 * soil.x);
			float texture_weight = (blade.x - 0.5) * 0.45 + (soil.x - 0.5) * 0.25;
			base *= 1.0 + resolved * (texture_weight + 0.55 * shoots * grassland);
			float grit = (wx_value(ground_q * 38.4) - 0.5) * (1.0 - smoothstep(0.006, 0.028, pixel));
			base *= 1.0 + 0.30 * grit;
			if (grain_pixel < 0.08) {
				// 厘米级草簇与毫米级土粒、砾石和岩面共用色纹的采样，不增加贴图。
				vec2 grains = soil.yz * mix(0.007, 0.015, max(bar, v_surface.r));
				vec2 blades = blade.yz * mix(0.002, 0.012, grassland);
				relief.xz = (grains * soil_scale + blades * blade_scale) * axes;
				relief.y = dot(grains, tilt);
			}
		}
	}
	// 同群的远岛走地块材质。只让远处的临空岩壁和底壳与邻群低模共用层理。
	// 剖面按源岩层写入顶点色，远处不再叠加天然岛壁的示意层理。
	if (v_hydro.x >= 0.0 && up.y < 0.1 && v_surface.r > 0.99 && v_bank.y < 0.5) {
		float far_rock = smoothstep(350.0, 1400.0, distance(v_world, CAMERA_POSITION_WORLD))
			* (1.0 - smoothstep(0.0, 0.1, up.y));
		if (far_rock > 0.0) {
			vec3 axis = transpose(mat3(wx_group_inv)) * vec3(0.0, 1.0, 0.0);
			axis = mat3(VIEW_MATRIX) * planet_visual_normal(v_world, axis);
			vec3 rock = base, rock_normal = NORMAL;
			cliff_strata(v_group, up.y, footprint.y, axis, rock, rock_normal);
			base = mix(base, rock, far_rock);
			NORMAL = normalize(mix(NORMAL, rock_normal, far_rock));
		}
	}
	// 雪层覆盖岩面、沉积带和上部岸草。
	float snow_mm = e0.r * (0.55 + 0.9 * wx_blotch(v_group.xz / 61.0 + vec2(17.0, 5.0))) * (1.0 + 0.5 * up.z * wx_hemi());
	float cover = smoothstep(0.8, 9.0, snow_mm) * smoothstep(0.42, 0.7, up.y); // 五十度上下还挂得住
	base = mix(base, snow_color, cover);

	// 沿地表切面施加坡度，积雪和随后覆盖的水膜抹平起伏。
	if (grain_pixel < 0.08 && cover < 1.0 && v_bank.y >= 1.0 - 0.0001) {
		float strength = (1.0 - smoothstep(0.018, 0.08, grain_pixel)) * (1.0 - cover);
		vec3 slope = relief - up * dot(up, relief);
		vec3 world_slope = transpose(mat3(wx_group_inv)) * slope;
		NORMAL = normalize(NORMAL - strength * mat3(VIEW_MATRIX) * planet_visual_normal(v_world, world_slope));
	}

	float rain_wet_gate = smoothstep(0.08, 0.55, max(wx_wet, wx_misc.z));
	float wet = max(wx_wet, (1.0 - COLOR.a) * rain_wet_gate) * (1.0 - cover);
	float damp = wet_bank * (1.0 - cover);
	// 湿岸与潮泥主要表现为表土压暗变润，压低低掠角镜面泛白，避免平滩与缓岸像水溢出干地。
	base *= (1.0 - 0.23 * wet) * (1.0 - 0.30 * damp);
	float rough = mix(mix(0.94, 0.64, wet), 0.75, cover);
	rough = mix(rough, 0.66 + 0.14 * v_surface.g, damp);
	float spec = mix(0.30, 0.36, wet);
	spec = mix(spec, 0.24, damp * (1.0 - 0.5 * wet));
	// 垂直岛壁和精细窗外崖面均参与。湿土仅压暗，只有硬岩形成微润薄膜。
	float spray_wet = cliff_spray(up) * (1.0 - cover);
	float stone = smoothstep(0.42, 0.91, v_surface.r);
	base *= 1.0 - spray_wet * mix(0.24, 0.44, stone);
	if (spray_wet > 0.0) {
		rough = max(rough, mix(0.80, 0.46, stone));
		rough = mix(rough, 0.46, spray_wet * stone);
		spec = mix(spec, mix(0.19, 0.34, stone), spray_wet);
	}
	// 晴天时由当前视觉湿润度调制并退净烘焙雨洼，雨天与刚停雨仍正常显现。
	float puddle_wx = smoothstep(0.18, 0.72, max(wx_wet, wx_misc.z));
	float puddle_cap = v_hydro.x * puddle_wx;
	if (puddle_cap > 0.001 && cover < 1.0 && up.y > 0.99904822 && pixel < 0.60) {
		float depth = puddle_depth(p, up, puddle_cap, pixel) * (1.0 - cover);
		depth *= 1.0 - submerged;
		// 先润湿颗粒，再形成连续水膜。按像素足迹拉宽外圈，消退时镜面先于潮泥消失。
		float mud = smoothstep(0.0, 0.015 + min(0.012, pixel * 0.06), depth);
		// 剩余蓄水不足一圈时颗粒间只有吸附水，低掠角也不再像连续亮膜。
		mud *= smoothstep(0.0, 0.5, puddle_cap);
		float film = smoothstep(0.015, 0.060, depth);
		base *= mix(vec3(1.0), vec3(0.78, 0.81, 0.84), mud);
		rough = mix(mix(rough, 0.32, mud), 0.11, film);
		spec = mix(spec, 0.46, film);
		if (film > 0.0) {
			vec3 flat_n = vec3(0.0, 1.0, 0.0);
			if (wx_misc.z > 0.0 && pixel < 0.056) {
				vec2 ring = rain_ring(p, pixel, TIME) + rain_ring(p + vec2(0.37, 0.19), pixel, TIME * 0.91);
				flat_n.xz = 0.068 * ring * sqrt(wx_misc.z);
			}
			// 仅调制地表反射，天空沿用同一环境探针。
			flat_n = transpose(mat3(wx_group_inv)) * normalize(flat_n);
			vec3 flat_view = mat3(VIEW_MATRIX) * planet_visual_normal(v_world, flat_n);
			NORMAL = normalize(mix(NORMAL, flat_view, film));
		}
	}
	ALBEDO = base;
	METALLIC = step(1.5, -v_hydro.x) * (1.0 - cover);
	ROUGHNESS = rough;
	SPECULAR = spec;
}
