// uv.x 为切片中心到侧边的带符号距离，uv.y 为该组实际在途弧长的占比。
// 撞击飞溅只有首尾两排，需在片元上算羽化，不能只在顶点上插值。
float spray_envelope(vec2 uv, float noise, float facing, float view_y) {
    float ends = smoothstep(0.0, 0.10, uv.y) * (1.0 - smoothstep(0.82, 1.0, uv.y));
    float side = 1.0 - smoothstep(0.06 + 0.26 * noise, 0.76 + 0.24 * noise, abs(uv.x));
    float grazing = smoothstep(0.04, 0.64, abs(facing));
    float soft_edge = exp(-1.45 * uv.x * uv.x);
    float cloud = 0.86 + 0.14 * smoothstep(0.23, 0.73, noise);
    float overhead = 1.0 - smoothstep(0.66, 0.995, abs(view_y));
    return side * ends * grazing * overhead * soft_edge * cloud;
}

// 局部团块在跨过像素分辨率时回到均值，避免远处出现闪烁的细线。
float spray_noise(vec2 p) {
    vec2 size = fwidth(p);
    return mix(wx_value(p), 0.5, smoothstep(0.32, 0.9, max(size.x, size.y)));
}
