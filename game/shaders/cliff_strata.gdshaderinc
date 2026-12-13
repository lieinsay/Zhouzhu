// 用原群的米制坐标给远处浮石染色。axis 和 normal 同属视空间，up 是群内法线的竖直分量。
void cliff_strata(vec3 p, float up, float footprint, vec3 axis, inout vec3 base, inout vec3 normal) {
	// 壁和壳共用同一连续层理。坡脚朝下越陡，层间色差越弱，保留原有深部遮光。
	float fold = wx_value(p.xz / 410.0);
	float h = p.y + dot(p.xz, vec2(0.031, -0.018)) + 86.0 * (fold - 0.5);
	float beds = wx_value(vec2(h / 54.0, dot(p.xz, vec2(0.002, 0.003))));
	float fine = wx_value(vec2(h / 17.0, fold * 3.0));
	float flank = smoothstep(-0.92, -0.40, up);
	float tone = 0.54 * (beds - 0.5) * (1.0 - smoothstep(16.0, 64.0, footprint))
		+ 0.24 * (fine - 0.5) * (1.0 - smoothstep(5.0, 20.0, footprint));
	base = mix(base, vec3(0.094, 0.077, 0.066), 0.89 * flank);
	base *= 0.90 + 0.20 * fold + tone * mix(0.38, 1.0, flank);
	// 柔化低模在崖脚重复顶点处跳变的受光法线，深部沿用原法线。
	vec3 tangent = normal - dot(normal, axis) * axis;
	normal = normalize(mix(normal, tangent - axis * (0.28 + 0.28 * fold), 0.96 * flank));
}
