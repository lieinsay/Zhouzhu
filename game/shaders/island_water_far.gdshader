// 活动岛的远网格与近水共用水力断面、波场、光程和曲率。其他岛仍走远景估算。
shader_type spatial;
render_mode blend_mix, cull_back, depth_draw_always, specular_schlick_ggx;

#include "res://shaders/weather.gdshaderinc"
#include "res://shaders/shore_contact.gdshaderinc"
#include "res://shaders/planet_curve.gdshaderinc"
#define ISLAND_FRESHWATER
#include "res://shaders/water_optics.gdshaderinc"
#include "res://shaders/water_field.gdshaderinc"

uniform vec3 ice_color : source_color = vec3(0.80, 0.87, 0.92);
uniform float ice_small_depth = 1.2;
varying float v_field;
varying vec2 v_group_xz;
varying vec3 v_world;
varying vec4 v_water;
varying float ice;

void vertex() {
    v_water = CUSTOM0;
    v_field = water_field_island >= 0 && int(CUSTOM1.x) == water_field_island && dynamic_water_clip.z > dynamic_water_clip.x ? 1.0 : 0.0;
    if (v_field > 0.0) water_elevation(CUSTOM1, VERTEX, v_water);
    v_world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    v_group_xz = (wx_group_inv * vec4(v_world, 1.0)).xz;
    ice = freshwater_ice(v_water, v_world.y, ice_small_depth);
    water_basis(MODEL_MATRIX, v_world, VERTEX, NORMAL, TANGENT, BINORMAL);
}

void fragment() {
    vec2 footprint = fwidth(v_world.xz);
    if (v_field > 0.0 && water_field_owner(v_group_xz - water_field_center)) discard;
    float depth = v_water.w;
    float opacity;
    float visibility;
    float rough;
    float spec = 0.36;
    vec3 water;
    vec3 emission = vec3(0.0);
    if (v_field > 0.0) {
        float vertical;
        float gap = water_scene_gap(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, INV_VIEW_MATRIX, vertical);
        depth = max(0.0, min(depth, vertical));
        float scale = max(abs(v_world.x), max(abs(v_world.y), abs(v_world.z)));
        float pixel = max(footprint.x, footprint.y);
        float shallow = freshwater_edge(v_world.xz, depth, pixel);
        visibility = water_contact_visibility(gap, scale, VERTEX) * shallow;
        if (visibility <= 0.0) discard;
        float motion;
        vec2 waves = freshwater_waves(v_world.xz, v_water.xy, pixel, motion);
        vec2 slope = waves * mix(0.38, 1.0, motion) * shallow * (1.0 - ice);
        NORMAL_MAP = water_finite_ripple(slope, depth);
        vec2 shift = freshwater_refraction(NORMAL, VIEW, slope, depth, -VERTEX.z);
        rough = 0.19 + 0.065 * motion + 0.055 * (1.0 - shallow);
        water_optics_shade(SCREEN_UV, VERTEX, INV_PROJECTION_MATRIX, NORMAL, VIEW,
            gap, depth, false, shift, 0.0, 0.0, rough, spec, water, emission, opacity);
    } else {
        visibility = freshwater_edge(v_world.xz, depth, max(footprint.x, footprint.y));
        if (visibility <= 0.0) discard;
        float fresnel = water_fresnel(NORMAL, VIEW);
        float path = depth / max(0.25, dot(NORMAL, VIEW));
        vec3 trans = exp(-water_absorb * path);
        opacity = max(0.00001, 1.0 - (1.0 - fresnel) * trans.r);
        water = (1.0 - fresnel) * freshwater_scatter(depth) * (vec3(1.0) - trans) / opacity;
        rough = 0.16 + 0.065 * smoothstep(0.0, 7.0, length(wx_wind.xy));
        NORMAL_MAP = vec3(0.5, 0.5, 1.0);
    }
    ALBEDO = mix(water, ice_color, ice);
    EMISSION = emission * (1.0 - ice);
    ROUGHNESS = mix(rough, 0.3, ice);
    SPECULAR = spec;
    ALPHA = mix(opacity, 1.0, ice) * visibility;
}
