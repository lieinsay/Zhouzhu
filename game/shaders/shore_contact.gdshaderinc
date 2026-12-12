// 叠加世界坐标细砾和岸滩起伏。像素覆盖半个周期前衰减，避免远处闪烁。
// 两个分量均在 [-1,1]，权重相加为 1。仅调制光学接触带。
float shore_contact_noise(vec2 world_xz, float pixel_m) {
	float grains = 1.0 - smoothstep(0.10, 0.30, pixel_m);
	float bars = 1.0 - smoothstep(0.38, 1.15, pixel_m);
	return 0.62 * grains * (2.0 * wx_value(world_xz / 0.6) - 1.0)
		+ 0.38 * bars * (2.0 * wx_value(world_xz / 2.3 + vec2(11.0, 37.0)) - 1.0);
}
