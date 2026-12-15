// 临时水力障碍的轻量占位，色差用于区分顶面与侧壁。
shader_type spatial;
render_mode cull_back;

#include "res://shaders/planet_curve.gdshaderinc"

varying float cap;

void vertex() {
	cap = NORMAL.y;
	planet_curve_model(MODEL_MATRIX, VERTEX, NORMAL);
}

void fragment() {
	ALBEDO = mix(vec3(0.19, 0.16, 0.13), vec3(0.42, 0.37, 0.28), cap);
	ROUGHNESS = 0.86;
}
