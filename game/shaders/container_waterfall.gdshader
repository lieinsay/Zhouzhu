// 纯容器液态水独立悬崖瀑布光学着色器（零旧 waterfall_mesh 耦合）。
// 输入网格契约（WaterfallMeshData）：
//   UV.x    : 横跨水帘宽度 [0, 1]（水雾片为 [0, 1] 局部包络坐标）
//   UV.y    : 从崖口水舌 (0.0) 至底部坠落区 (1.0)
//   CUSTOM0 : vec4(speed_mps, flow_m3s, width_m, drop_m)
//             约定：CUSTOM0.w >= 0.0 为主瀑布抛物线水帘；
//                   CUSTOM0.w <  0.0 为底部溅落水雾/白沫片。
shader_type spatial;
render_mode blend_mix, cull_disabled, depth_draw_never, specular_schlick_ggx;

#include "res://shaders/weather.gdshaderinc"
#include "res://shaders/shore_contact.gdshaderinc"
#include "res://shaders/planet_curve.gdshaderinc"
#define ISLAND_FRESHWATER
#include "res://shaders/water_optics.gdshaderinc"

uniform vec3 water_body_color : source_color = vec3(0.06, 0.31, 0.36);
uniform vec3 foam_crest_color : source_color = vec3(0.91, 0.96, 0.99);
uniform float curtain_opacity : hint_range(0.1, 1.0) = 0.88;

varying vec4 v_fall_meta;
varying vec3 v_world_flat;
varying float v_world_scale;

// 距离自适应抗锯齿值噪声：远景像素跨过半周期时平滑收敛至均值 0.5，杜绝静止马赛克闪烁
float fall_noise_aa(vec2 p) {
	vec2 fw = fwidth(p);
	float lod = smoothstep(0.26, 0.92, max(fw.x, fw.y));
	return mix(wx_value(p), 0.5, lod);
}

void vertex() {
	v_fall_meta = CUSTOM0;
	vec3 flat_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	v_world_flat = flat_pos;
	v_world_scale = max(abs(flat_pos.y), max(abs(flat_pos.x), abs(flat_pos.z)));
	planet_curve_model(MODEL_MATRIX, VERTEX, NORMAL);
}

void fragment() {
	float speed_mps = max(0.6, v_fall_meta.x);
	float flow_m3s = max(0.01, v_fall_meta.y);
	float width_m = max(0.8, v_fall_meta.z);

	float night = clamp(wx_misc.y, 0.0, 1.0);
	float rain = clamp(wx_misc.z, 0.0, 1.0);
	float daylight = 1.0 - 0.80 * night;

	// 双面渲染时对齐朝向相机的有效法线，避免背面落入负光照变成死灰塑料带
	vec3 n_geom = length(NORMAL) > 1e-4 ? normalize(NORMAL) : vec3(0.0, 0.0, 1.0);
	n_geom = FRONT_FACING ? n_geom : -n_geom;
	vec3 view_dir = normalize(VIEW);

	// 与场景实床深度做柔和接触羽化，消除穿插硬切线
	float vertical_gap = 0.0;
	float scene_gap = water_scene_gap(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, INV_VIEW_MATRIX, vertical_gap);
	float contact_vis = water_contact_visibility(scene_gap, v_world_scale, VERTEX);
	float soft_depth = smoothstep(0.0, 0.36, scene_gap) * contact_vis;
	if (soft_depth <= 0.0005) {
		discard;
	}

	if (v_fall_meta.w < 0.0) {
		// -------------------------------------------------------------------
		// 分支 A：底部溅落水雾 / 翻滚白沫片（柔和水汽羽化、低不透明度、漫散射）
		// -------------------------------------------------------------------
		vec2 centered = (UV - vec2(0.5)) * 2.0;
		float radial = length(centered);
		float border_box = smoothstep(0.0, 0.24, min(min(UV.x, 1.0 - UV.x), min(UV.y, 1.0 - UV.y)));

		float mist_scroll = TIME * clamp(0.38 + speed_mps * 0.07, 0.42, 1.85);
		float billow_lo = wx_fbm(UV * 3.1 + vec2(0.32 * mist_scroll, -0.78 * mist_scroll));
		float billow_hi = fall_noise_aa(UV * 7.4 + vec2(-0.55 * mist_scroll, -1.35 * mist_scroll) + vec2(billow_lo * 1.3));
		float puff = clamp(0.64 * billow_lo + 0.36 * billow_hi, 0.0, 1.0);

		float radial_feather = 1.0 - smoothstep(0.14, 0.96 - 0.16 * (1.0 - puff), radial);
		float facing_soft = smoothstep(0.06, 0.46, abs(dot(n_geom, view_dir)));
		float flow_density = clamp(0.32 + 0.28 * log(1.0 + flow_m3s), 0.32, 0.90);

		vec3 mist_col = mix(vec3(0.60, 0.79, 0.85), foam_crest_color, smoothstep(0.24, 0.80, puff));
		mist_col = mix(mist_col, vec3(0.75, 0.85, 0.91), 0.28 * rain);

		NORMAL = n_geom;
		ALBEDO = mist_col * mix(0.84, 0.42, night);
		EMISSION = mist_col * (0.13 + 0.10 * puff + 0.06 * rain) * daylight;
		ROUGHNESS = 0.86;
		SPECULAR = 0.08;

		float mist_alpha = radial_feather * border_box * facing_soft * soft_depth * flow_density;
		mist_alpha *= (0.15 + 0.32 * smoothstep(0.20, 0.78, puff));
		ALPHA = clamp(mist_alpha * curtain_opacity, 0.0, 0.52);
	} else {
		// -------------------------------------------------------------------
		// 分支 B：主瀑布抛物线水帘（崖口清澈折射 -> 中段高速拉丝掺气 -> 底段与侧缘水雾羽化）
		// -------------------------------------------------------------------
		float drop_m = max(6.0, v_fall_meta.w);
		float u_lat = UV.x * clamp(width_m * 0.76, 2.0, 22.0);
		float v_long = UV.y * clamp(drop_m * 0.14, 2.8, 24.0);
		float scroll = TIME * clamp(1.05 + speed_mps * 0.28, 1.25, 6.40);

		// 慢尺度横向摆动扭曲 + 双频高速纵向拉伸噪声，形成错落坠落的多股水缕
		float chute_warp = fall_noise_aa(vec2(u_lat * 1.30 + 3.7, v_long * 0.20 - scroll * 0.52));
		float strand_coarse = fall_noise_aa(vec2(
			u_lat * 2.85 + (chute_warp - 0.5) * 0.88,
			v_long * 0.32 - scroll * 1.08
		));
		float strand_fast = fall_noise_aa(vec2(
			u_lat * 7.80 + 17.3 + (strand_coarse - 0.5) * 0.95,
			v_long * 0.62 - scroll * 1.92
		));
		float mist_billow = wx_fbm(vec2(u_lat * 1.55 + 8.1, v_long * 0.45 - scroll * 0.80));

		float jet_columns = smoothstep(0.22, 0.76, 0.60 * strand_coarse + 0.40 * strand_fast);
		float white_threads = smoothstep(0.36, 0.84, 0.38 * strand_coarse + 0.62 * strand_fast);

		// 三段纵向光学分层：
		// 1) UV.y < 0.16 崖口水舌：清澈透亮青绿水膜、低白沫，自然衔接水平河面
		float lip_clear = 1.0 - smoothstep(0.03, 0.16, UV.y);
		// 2) 0.16..0.78 中段奔涌：高速拉丝水缕与空气卷吸白沫交错
		float mid_surge = smoothstep(0.10, 0.30, UV.y);
		// 3) UV.y > 0.78 底段与左右边缘：随噪声碎裂成透白水雾柔和淡出，零硬边界
		float base_breakup = smoothstep(0.74, 0.96, UV.y);
		float bottom_feather = 1.0 - smoothstep(0.77 + 0.13 * jet_columns * mist_billow, 1.0, UV.y);

		float edge_dist = min(UV.x, 1.0 - UV.x);
		float edge_span = 0.08 + 0.12 * (1.0 - strand_coarse) + 0.08 * UV.y;
		float edge_feather = smoothstep(0.0, edge_span, edge_dist);

		float flow_factor = clamp(0.34 + 0.34 * log(1.0 + flow_m3s), 0.34, 1.0);
		float film_thickness = mix(0.26, 1.15, flow_factor) * mix(1.05, 0.40 + 0.80 * jet_columns, 1.0 - lip_clear);

		float aeration = (0.20 * jet_columns + 0.64 * white_threads) * mid_surge * (1.0 - 0.88 * lip_clear);
		aeration += 0.56 * base_breakup * (0.45 + 0.55 * mist_billow);
		aeration = clamp(aeration + 0.08 * rain * (1.0 - lip_clear), 0.0, 0.94);

		// 视空间纵向水缕法线微扰（不依赖顶点切线数组，杜绝无 TANGENT 时产生 NaN）
		vec2 normal_perturb = vec2(
			(strand_fast - 0.5) * 0.24 + (strand_coarse - 0.5) * 0.16,
			(mist_billow - 0.5) * 0.10
		) * mix(0.28, 1.0, 1.0 - lip_clear);
		vec3 n_lit = normalize(n_geom + vec3(normal_perturb.x, normal_perturb.y, 0.0));
		NORMAL = n_lit;

		// 安全屏幕折射：采样水帘后方岩壁/河床，禁止把前景崖缘拉入水幕
		float cam_dist = max(1.0, -VERTEX.z);
		vec2 refr_offset = clamp(
			(n_lit.xy - n_geom.xy) * (0.14 / sqrt(cam_dist)) + vec2(0.0, -0.0045 * lip_clear),
			vec2(-0.014),
			vec2(0.014)
		);
		vec2 probe_uv = clamp(SCREEN_UV + refr_offset, vec2(0.002), vec2(0.998));
		vec3 probe_hit = water_bed_view(probe_uv, INV_PROJECTION_MATRIX);
		if (probe_hit.z >= VERTEX.z) {
			probe_uv = SCREEN_UV;
		}
		vec3 refr_scene = textureLod(water_screen, probe_uv, 0.0).rgb;

		// Beer-Lambert 淡水吸收透射 + 掺气微泡漫散射
		float cos_v = max(0.26, abs(dot(n_lit, view_dir)));
		float optical_path = min(scene_gap, film_thickness / cos_v);
		vec3 transmission = exp(-water_absorb * optical_path) * (1.0 - 0.86 * aeration);

		vec3 clear_tint = mix(freshwater_scatter(film_thickness), water_body_color, 0.42);
		vec3 foam_tint = mix(vec3(0.45, 0.74, 0.80), foam_crest_color, smoothstep(0.16, 0.78, aeration));
		vec3 scatter_col = mix(clear_tint, foam_tint, smoothstep(0.06, 0.82, aeration));

		// Fresnel 边缘天光反射 + 雨雾空气感融合
		float fresnel = water_fresnel(n_lit, view_dir);
		vec3 sky_reflect = mix(vec3(0.68, 0.86, 0.95), vec3(0.78, 0.85, 0.90), rain) * daylight;
		float refl_weight = fresnel * (1.0 - 0.55 * aeration);
		float keep = 1.0 - refl_weight;

		vec3 lit_albedo = keep * scatter_col * (vec3(1.0) - transmission);
		lit_albedo = mix(lit_albedo, sky_reflect * 0.65, refl_weight);

		vec3 subsurface_emit = scatter_col * (0.05 + 0.14 * aeration + 0.04 * rain) * daylight;
		vec3 refr_emit = keep * refr_scene * transmission;

		// 闭合水帘背面降权，既保留体积层次又避免双层叠加变灰不透明
		float face_weight = FRONT_FACING ? 1.0 : 0.24;
		float strand_presence = mix(1.0, 0.52 + 0.48 * max(jet_columns, base_breakup * mist_billow), 1.0 - lip_clear);
		float envelope = edge_feather * bottom_feather * soft_depth * face_weight * strand_presence;

		ALBEDO = lit_albedo;
		EMISSION = refr_emit + subsurface_emit;
		ROUGHNESS = mix(0.14, 0.80, aeration);
		SPECULAR = mix(0.48, 0.16, aeration);
		ALPHA = clamp(envelope * mix(0.76, 0.96, aeration) * curtain_opacity, 0.0, 1.0);
	}
}
