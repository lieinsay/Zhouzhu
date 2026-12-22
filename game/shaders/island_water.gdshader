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
#include "res://shaders/water_field.gdshaderinc"
uniform bool water_refined = false;

varying vec3 v_detail;
varying vec2 v_group_xz;
varying float v_active;
varying float v_ice;
varying vec2 v_world;
varying float v_world_scale;
varying vec4 v_water;

void vertex() {
    v_water = CUSTOM0;
    bool owner = water_field_island >= 0 && int(CUSTOM1.x) == water_field_island && dynamic_water_clip.z > dynamic_water_clip.x;
    v_detail = water_refined ? vec3(UV2.x, CUSTOM1.z, CUSTOM1.x) : vec3(0.0);
    v_active = water_refined ? CUSTOM1.w : (owner ? 1.0 : -1.0);
    if (owner && !water_refined) water_elevation(CUSTOM1, VERTEX, v_water);
    vec3 flat_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    v_world = flat_pos.xz;
    v_group_xz = (wx_group_inv * vec4(flat_pos, 1.0)).xz;
	v_world_scale = max(abs(flat_pos.y), max(abs(flat_pos.x), abs(flat_pos.z)));
    v_ice = freshwater_ice(v_water, flat_pos.y, ice_small_depth);
	water_basis(MODEL_MATRIX, flat_pos, VERTEX, NORMAL, TANGENT, BINORMAL);
    // 空槽已在打包时整面共点退化，禁止按单顶点标志移到原点。
}

void fragment() {
    vec2 footprint = fwidth(v_world);
    if (v_active == 0.0) discard;
    if (v_active > 0.0) {
        bool drop = water_refined
            ? !water_field_visible(v_group_xz - water_field_center)
            : water_field_owner(v_group_xz - water_field_center);
        if (drop) discard;
    }
    float pixel = max(footprint.x, footprint.y);
    float motion;
    vec2 waves = freshwater_waves(v_world, v_water.xy, pixel, motion);
    float air = freshwater_air(v_world, v_water.xy, max(-v_water.z, 0.0), v_detail.x);
    float well = clamp(v_detail.y, 0.0, 1.0);
    // 切向与径向速度都来自同一解析涡面，沿流线平流，避免用四条岩孔边或 UV 对角线做泡沫。
    if (well > 0.0) {
        float speed = length(v_water.xy);
        vec2 along = v_water.xy / max(0.001, speed);
        vec2 side = vec2(-along.y, along.x);
        float shear = smoothstep(0.25, 3.5, speed) * sqrt(well);
        float thread = freshwater_air(v_world, v_water.xy, 0.45, 0.0);
        waves += side * (thread - 0.45) * 0.14 * shear;
        air = mix(air, max(air, 0.22 * smoothstep(0.41, 0.62, thread)), shear);
    }

	// 水下抬头仰视水面：呈现斯涅尔窗口（折射天光与云影）及临界角外的暗青全内反射。
	if (!FRONT_FACING) {
		float under_edge = freshwater_edge(v_world, v_water.w, pixel);
		if (under_edge <= 0.0) discard;
		vec2 under_slope = waves * mix(0.42, 1.0, motion) * (1.0 - v_ice);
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
        float shallow = freshwater_edge(v_world, depth, pixel);
		float visibility = water_contact_visibility(gap, v_world_scale, VERTEX) * shallow;
		if (visibility <= 0.0) discard;

		vec2 slope = waves * mix(0.38, 1.0, motion) * shallow * (1.0 - v_ice);
		NORMAL_MAP = water_finite_ripple(slope, depth);

		// 屏幕透射和接触边沿沿用同一条真实视线。
		vec3 albedo;
		vec3 emission;
		float opacity;
		float rough = 0.19 + 0.065 * motion + 0.055 * (1.0 - shallow) + 0.17 * sqrt(well);
		float spec = 0.36;
        vec2 shift = freshwater_refraction(NORMAL, VIEW, slope, depth, -VERTEX.z);
        water_optics_shade(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, normalize(NORMAL), VIEW,
            gap, depth, false, shift, air, 0.0, rough, spec, albedo, emission, opacity);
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
    if (v_detail.y > 0.0) {
        // 真实下卷液层的斜光程随折射角增加，气眼没有遮光底盖。
        float path = v_detail.y * v_water.w / max(0.18, abs(dot(normalize(NORMAL), VIEW)));
        vec3 transmittance = exp(-water_absorb * path);
        SPECULAR *= mix(1.0, 0.34, well);
        ALBEDO *= transmittance;
        EMISSION *= transmittance;
        ALPHA = 1.0 - (1.0 - ALPHA) * transmittance.g;
    }
}
