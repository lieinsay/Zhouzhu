extends SceneTree
## 6068-1 纯容器液态水 × 2m 流式表现自动化 GPU 实机 6 机位对比截图脚本（1280×720 × 6 张）。
## 用法（须在 GPU 渲染模式下运行，禁止 --headless）：
##   godot --path game --resolution 1280x720 -s res://container_water_sample/capture_container_water_6068.gd [-- --out-dir=...]

const DEFAULT_OUT_DIR := "C:/Users/15357/.gemini/antigravity/brain/73951acc-3c29-4e26-8431-bbb0b847d1f3/visual_check"
const CAPTURE_LIVE_PORT := 14196
const TARGET_SIZE := Vector2i(1280, 720)
const SUNNY_DAY := 94
const SUNNY_HOUR := 11.0
const READY_TIMEOUT_MS := 60000
const TILE_TIMEOUT_MS := 35000

var out_dir := DEFAULT_OUT_DIR
var active_water_host: ContainerWaterHost = null


func _initialize() -> void:
	_run.call_deferred()


func _parse_cli_args() -> void:
	for group in [OS.get_cmdline_args(), OS.get_cmdline_user_args()]:
		for arg in group:
			var s_arg: String = str(arg)
			if s_arg.begins_with("--out-dir="):
				var val: String = s_arg.trim_prefix("--out-dir=").strip_edges()
				if not val.is_empty():
					out_dir = val.simplify_path()


func _fail(message: String) -> void:
	push_error("[Capture6068] " + message)
	if active_water_host != null:
		active_water_host.stop_live_observer()
	quit(1)


func _hide_canvas_layers(node: Node) -> void:
	for child in node.get_children():
		if child is CanvasLayer:
			(child as CanvasLayer).visible = false
		_hide_canvas_layers(child)


func _safe_ground_y(world: World, x: float, z: float, fallback_y: float) -> float:
	var gy := world.get_surface_height(x, z)
	return gy if is_finite(gy) else fallback_y


func _ensure_sight_clear(world: World, eye: Vector3, target: Vector3, min_clearance_m: float = 1.6) -> Vector3:
	var adjusted := eye
	for i in range(1, 10):
		var t := float(i) / 10.0
		var p := adjusted.lerp(target, t)
		var gy := world.get_surface_height(p.x, p.z)
		if is_finite(gy) and p.y < gy + min_clearance_m:
			var lift := (gy + min_clearance_m - p.y) / maxf(0.12, 1.0 - t)
			adjusted.y += lift
	var eye_gy := world.get_surface_height(adjusted.x, adjusted.z)
	if is_finite(eye_gy) and adjusted.y < eye_gy + 2.0:
		adjusted.y = eye_gy + 2.0
	return adjusted


func _line_obstruction_penalty(world: World, eye: Vector3, target: Vector3, clearance_m: float = 1.6) -> float:
	var pen := 0.0
	var eg := world.get_surface_height(eye.x, eye.z)
	if is_finite(eg) and eg + 2.5 > eye.y:
		pen += (eg + 2.5 - eye.y) * 2.5
	for i in range(1, 10):
		var t := float(i) / 10.0
		var p := eye.lerp(target, t)
		var gy := world.get_surface_height(p.x, p.z)
		if is_finite(gy) and gy + clearance_m > p.y:
			pen += (gy + clearance_m - p.y)
	return pen


func _pick_best_oblique_eye(
	world: World,
	center: Vector3,
	extra_targets: Array[Vector3],
	horiz_dist_m: float,
	height_above_m: float,
	prefer_dir: Vector2 = Vector2.ZERO
) -> Vector3:
	var best_eye := center + Vector3(horiz_dist_m * 0.7, height_above_m, horiz_dist_m * 0.7)
	var best_score := 1.0e12
	for k in range(16):
		var ang := float(k) * (TAU / 16.0)
		var dir := Vector2(cos(ang), sin(ang))
		var ex := center.x + dir.x * horiz_dist_m
		var ez := center.z + dir.y * horiz_dist_m
		var eg := _safe_ground_y(world, ex, ez, center.y)
		var ey := maxf(center.y + height_above_m, eg + 5.0)
		var cand := Vector3(ex, ey, ez)
		var score := _line_obstruction_penalty(world, cand, center, 1.8) * 14.0
		for t_pt in extra_targets:
			score += _line_obstruction_penalty(world, cand, t_pt, 1.4) * 6.0
		score += maxf(0.0, ey - (center.y + height_above_m)) * 1.6
		if prefer_dir.length() > 0.1:
			score -= dir.dot(prefer_dir.normalized()) * 3.5
		if score < best_score:
			best_score = score
			best_eye = cand
	return best_eye


func _local_river_chunks_ready(world: World, focus_pt: Vector3, target_pt: Vector3) -> bool:
	var dyn := world.get_dynamic_water_stats()
	var expected_rev := int(dyn.get("body_water_revision", 0))
	var pts: Array[Vector3] = [focus_pt, target_pt]
	for p in pts:
		var ix := floori(p.x / 512.0)
		var iz := floori(p.z / 512.0)
		for dz in range(-1, 2):
			for dx in range(-1, 2):
				var rname := "River_%d_%d" % [ix + dx, iz + dz]
				var rnode := world.get_node_or_null(rname)
				if rnode != null:
					if bool(rnode.get_meta("near_water_only", false)):
						return false
					var rev := int(rnode.get_meta("water_revision", expected_rev))
					if rev != expected_rev:
						return false
	return world.get_river_chunk_count() > 0


func _locate_best_active_waterfall(world: World) -> Dictionary:
	var wf_stats := world.get_waterfall_stats()
	var falls: Array = wf_stats.get("falls", [])
	var best_real: Dictionary = {}
	var best_real_flow := -1.0
	var best_any: Dictionary = {}
	var best_any_flow := -1.0

	for item in falls:
		if not (item is Dictionary):
			continue
		var f: Dictionary = item
		var flow := float(f.get("flow_m3s", 0.0))
		var drop := float(f.get("drop_m", 0.0))
		var width := float(f.get("width_m", 0.0))
		if flow <= 0.0 or width <= 0.0:
			continue
		if flow > best_any_flow:
			best_any_flow = flow
			best_any = f
		if drop >= 8.0 and flow > best_real_flow:
			best_real_flow = flow
			best_real = f

	var chosen := best_real if not best_real.is_empty() else best_any
	if not chosen.is_empty():
		var lx := float(chosen.get("x", 0.0))
		var ly := float(chosen.get("y", 0.0))
		var lz := float(chosen.get("z", 0.0))
		var out_vec := Vector2(float(chosen.get("nx", 0.0)), float(chosen.get("nz", 0.0)))
		if out_vec.length() < 0.1:
			out_vec = Vector2(lx - 30000.0, lz + 26000.0)
		out_vec = out_vec.normalized()
		var drop_m := maxf(12.0, float(chosen.get("drop_m", 60.0)))
		var width_m := maxf(2.0, float(chosen.get("width_m", 6.0)))
		var lip_pos := Vector3(lx, ly, lz)
		var base_reach := clampf(drop_m * 0.16, 4.0, 18.0)
		var base_pos := Vector3(
			lx + out_vec.x * base_reach,
			ly - drop_m,
			lz + out_vec.y * base_reach
		)
		return {
			"found": true,
			"lip": lip_pos,
			"base": base_pos,
			"out_dir": out_vec,
			"flow_m3s": float(chosen.get("flow_m3s", 0.0)),
			"width_m": width_m,
			"drop_m": drop_m,
		}

	var fallback_xz := Vector2(36587.0, -22594.0)
	var fy := _safe_ground_y(world, fallback_xz.x, fallback_xz.y, 2220.0)
	return {
		"found": false,
		"lip": Vector3(fallback_xz.x, fy, fallback_xz.y),
		"base": Vector3(fallback_xz.x + 18.0, fy - 75.0, fallback_xz.y - 18.0),
		"out_dir": Vector2(1.0, -1.0).normalized(),
		"flow_m3s": 0.0,
		"width_m": 6.0,
		"drop_m": 75.0,
	}


func _capture_shot(
	file_name: String,
	eye: Vector3,
	target: Vector3,
	ground_focus: Vector3,
	fov_deg: float,
	world: World,
	player: Player,
	atmosphere: Node,
	camera: Camera3D,
	note: String
) -> bool:
	if player != null:
		player.global_position = ground_focus
	world.set_focus(ground_focus)
	world.prepare_at(ground_focus, 320.0)

	var deadline := Time.get_ticks_msec() + TILE_TIMEOUT_MS
	var steady_frames := 0
	var prev_rivers := -1
	while steady_frames < 12 and Time.get_ticks_msec() < deadline:
		await process_frame
		var cur_rivers := world.get_river_chunk_count()
		if (
			world.get_pending_count() == 0
			and _local_river_chunks_ready(world, ground_focus, target)
			and cur_rivers == prev_rivers
		):
			steady_frames += 1
		else:
			steady_frames = 0
		prev_rivers = cur_rivers

	var clear_eye := _ensure_sight_clear(world, eye, target, 1.6)
	camera.fov = fov_deg
	camera.global_position = clear_eye
	camera.look_at(target, Vector3.UP)
	camera.reset_physics_interpolation()

	if atmosphere != null and atmosphere.has_method("snap"):
		atmosphere.call("snap")

	for _i in range(8):
		await RenderingServer.frame_post_draw

	var img := root.get_texture().get_image()
	if img == null or img.is_empty():
		push_error("[Capture6068] 帧缓冲读回为空: " + file_name)
		return false
	if img.get_size() != TARGET_SIZE:
		img.resize(TARGET_SIZE.x, TARGET_SIZE.y, Image.INTERPOLATE_LANCZOS)

	var out_path := out_dir.path_join(file_name)
	var err := img.save_png(out_path)
	if err != OK:
		push_error("[Capture6068] 保存 PNG 失败 (%d): %s" % [err, out_path])
		return false

	print("[Capture6068] 已保存 %s (%dx%d) | Tiles=%d Rivers=%d | eye=%s -> target=%s | %s" % [
		out_path, img.get_width(), img.get_height(),
		world.get_tile_count(), world.get_river_chunk_count(),
		str(clear_eye), str(target), note
	])
	return true


func _run() -> void:
	_parse_cli_args()
	if DisplayServer.get_name() == "headless":
		_fail("视觉截图必须在 GPU 渲染模式下运行（禁止 --headless）")
		return

	var mk_err := DirAccess.make_dir_recursive_absolute(out_dir)
	if mk_err != OK and not DirAccess.dir_exists_absolute(out_dir):
		_fail("无法创建输出目录: " + out_dir)
		return

	DisplayServer.window_set_size(TARGET_SIZE)
	root.size = TARGET_SIZE

	var packed := load("res://container_water_sample/sample_6068.tscn") as PackedScene
	if packed == null:
		_fail("无法加载 res://container_water_sample/sample_6068.tscn")
		return

	var scene := packed.instantiate()
	var ctrl := scene.get_node_or_null("SampleController")
	if ctrl == null:
		_fail("样板场景缺少 SampleController 节点")
		return
	ctrl.override_live_port = CAPTURE_LIVE_PORT
	ctrl.auto_step = false

	root.add_child(scene)
	current_scene = scene

	var world := scene.get_node_or_null("World") as World
	var water_host := scene.get_node_or_null("ContainerWaterHost") as ContainerWaterHost
	var player := scene.get_node_or_null("Player") as Player
	var ship := scene.get_node_or_null("Ship") as Node3D
	var atmosphere := scene.get_node_or_null("Atmosphere")
	active_water_host = water_host

	if world == null or water_host == null:
		_fail("样板场景缺少 World 或 ContainerWaterHost 节点")
		return

	var ready_deadline := Time.get_ticks_msec() + READY_TIMEOUT_MS
	while not (world.is_loaded() and bool(ctrl.host_ready) and scene.can_process()):
		if bool(ctrl.load_failed):
			_fail("ContainerWaterHost 加载失败: " + water_host.get_last_error())
			return
		if Time.get_ticks_msec() > ready_deadline:
			_fail("等待 World 与 ContainerWaterHost 就绪超时 (60s)")
			return
		await process_frame
	await process_frame

	# 固定切换至晴朗白天（第 94 天 11:00），彻底避开雨日高空浓雾遮挡
	var clock := root.get_node_or_null("GameClock") as WorldClock
	if clock != null:
		clock.set_external_pace(false)
		clock.paused = true
		clock.restart(SUNNY_HOUR)
		clock.calendar_shift = SUNNY_DAY - clock.calendar_start
	if atmosphere != null and atmosphere.has_method("snap"):
		atmosphere.call("snap")

	_hide_canvas_layers(root)
	if player != null:
		player.visible = false
		player.set_physics_process(false)
	if ship != null:
		ship.visible = false

	var camera := Camera3D.new()
	camera.name = "CaptureCamera3D"
	scene.add_child(camera)
	camera.near = 0.25
	camera.far = player.get_camera().far if (player != null and player.get_camera() != null) else 60000.0
	camera.make_current()

	# 先推进 30s 让河湖与悬崖瀑布进入活跃稳定流态
	if not water_host.step_simulation(30.0):
		_fail("初始模拟推进 30s 失败: " + water_host.get_last_error())
		return

	var stats := water_host.get_stats()
	var wf_count := (world.get_waterfall_stats().get("falls", []) as Array).size()
	print("[Capture6068] 样板就绪: external_water_driven=%s 发布=%d 容器=%d 光学瀑布=%d" % [
		str(world.external_water_driven),
		world.get_external_water_publish_count(),
		int(stats.get("container_count", 0)),
		wf_count,
	])

	# -----------------------------------------------------------------------
	# 1. 01_canyon_bend.png：峡谷急弯 (22900, -36500) 附近活跃河段弯道斜俯
	# -----------------------------------------------------------------------
	var canyon_probe := Vector2(22900.0, -36500.0)
	world.set_focus(Vector3(canyon_probe.x, 0.0, canyon_probe.y))
	world.prepare_at(Vector3(canyon_probe.x, 0.0, canyon_probe.y), 260.0)
	var near_canyon := water_host.find_nearest_channel(canyon_probe.x, canyon_probe.y, 800.0)

	# 在最近活跃河道附近沿 ±120m 扫描曲率最显著且有水的急弯顶点
	var cb_x := float(near_canyon.get("channel_x_m", canyon_probe.x))
	var cb_z := float(near_canyon.get("channel_z_m", canyon_probe.y))
	var cb_wy := float(near_canyon.get("water_surface_y_m", _safe_ground_y(world, cb_x, cb_z, 1080.0)))
	var cb_wq0 := water_host.query_water_at(cb_x, cb_z)
	var cb_dir0 := Vector2(float(cb_wq0.get("flow_dir_x", 0.0)), float(cb_wq0.get("flow_dir_z", -1.0)))
	if cb_dir0.length() < 0.1:
		cb_dir0 = Vector2(0.0, -1.0)
	cb_dir0 = cb_dir0.normalized()

	var best_bend_score := -1.0
	var best_bend_up := Vector3(cb_x - cb_dir0.x * 36.0, cb_wy, cb_z - cb_dir0.y * 36.0)
	var best_bend_dn := Vector3(cb_x + cb_dir0.x * 36.0, cb_wy, cb_z + cb_dir0.y * 36.0)
	var best_bisector := Vector2(-cb_dir0.y, cb_dir0.x)
	for s_k in [-100.0, -75.0, -50.0, -25.0, 0.0, 25.0, 50.0, 75.0, 100.0]:
		var sp := Vector2(cb_x, cb_z) + cb_dir0 * float(s_k)
		var h_mid := water_host.find_nearest_channel(sp.x, sp.y, 160.0)
		if not bool(h_mid.get("found", false)) or bool(h_mid.get("is_lake", false)):
			continue
		var mx := float(h_mid["channel_x_m"])
		var mz := float(h_mid["channel_z_m"])
		var mwy := float(h_mid["water_surface_y_m"])
		var mwq := water_host.query_water_at(mx, mz)
		var mdir := Vector2(float(mwq.get("flow_dir_x", cb_dir0.x)), float(mwq.get("flow_dir_z", cb_dir0.y)))
		if mdir.length() < 0.1:
			mdir = cb_dir0
		mdir = mdir.normalized()
		var h_up := water_host.find_nearest_channel(mx - mdir.x * 38.0, mz - mdir.y * 38.0, 120.0)
		var h_dn := water_host.find_nearest_channel(mx + mdir.x * 38.0, mz + mdir.y * 38.0, 120.0)
		if not bool(h_up.get("found", false)) or not bool(h_dn.get("found", false)):
			continue
		var p_mid := Vector2(mx, mz)
		var p_up := Vector2(float(h_up["channel_x_m"]), float(h_up["channel_z_m"]))
		var p_dn := Vector2(float(h_dn["channel_x_m"]), float(h_dn["channel_z_m"]))
		var v_up := (p_up - p_mid)
		var v_dn := (p_dn - p_mid)
		if v_up.length() < 8.0 or v_dn.length() < 8.0:
			continue
		v_up = v_up.normalized()
		v_dn = v_dn.normalized()
		var turnness := 1.0 + v_up.dot(v_dn) # 180°直道=0，急弯>0.3
		var prox := 1.0 / (1.0 + p_mid.distance_to(canyon_probe) / 140.0)
		var b_score := (0.25 + turnness * 2.5) * prox * maxf(0.2, float(h_mid.get("water_depth_m", 0.5)))
		if b_score > best_bend_score:
			best_bend_score = b_score
			cb_x = mx
			cb_z = mz
			cb_wy = mwy
			best_bend_up = Vector3(p_up.x, float(h_up.get("water_surface_y_m", mwy)), p_up.y)
			best_bend_dn = Vector3(p_dn.x, float(h_dn.get("water_surface_y_m", mwy)), p_dn.y)
			var bis := v_up + v_dn
			best_bisector = bis.normalized() if bis.length() > 0.1 else Vector2(-mdir.y, mdir.x)

	var canyon_center := Vector3(cb_x, cb_wy, cb_z)
	world.set_focus(canyon_center)
	world.prepare_at(canyon_center, 300.0)
	var canyon_target := Vector3(cb_x, cb_wy - 0.2, cb_z)
	var canyon_extra: Array[Vector3] = [best_bend_up, best_bend_dn]
	var canyon_eye := _pick_best_oblique_eye(world, canyon_target, canyon_extra, 44.0, 28.0, best_bisector)

	if not await _capture_shot(
		"01_canyon_bend.png",
		canyon_eye,
		canyon_target,
		canyon_center,
		54.0,
		world, player, atmosphere, camera,
		"峡谷急弯 (%.1f, %.1f) 2m 连续水面贴弯斜俯（水位 %.2fm）" % [cb_x, cb_z, cb_wy]
	):
		_fail("01_canyon_bend.png 拍摄失败")
		return

	# -----------------------------------------------------------------------
	# 2. 02_lake_outlet.png：湖口与河道交界 (23060, -35780) 湖河无缝融合斜俯
	# -----------------------------------------------------------------------
	var outlet_probe := Vector2(23060.0, -35780.0)
	world.set_focus(Vector3(outlet_probe.x, 0.0, outlet_probe.y))
	world.prepare_at(Vector3(outlet_probe.x, 0.0, outlet_probe.y), 280.0)

	var lake_pts: Array[Dictionary] = []
	var river_pts: Array[Dictionary] = []
	for gz in range(-4, 5):
		for gx in range(-4, 5):
			var px := outlet_probe.x + float(gx) * 24.0
			var pz := outlet_probe.y + float(gz) * 24.0
			var h := water_host.find_nearest_channel(px, pz, 96.0)
			if not bool(h.get("found", false)):
				continue
			if bool(h.get("is_lake", false)):
				lake_pts.append(h)
			else:
				river_pts.append(h)

	var lo_near := water_host.find_nearest_channel(outlet_probe.x, outlet_probe.y, 600.0)
	var jx := float(lo_near.get("channel_x_m", outlet_probe.x))
	var jz := float(lo_near.get("channel_z_m", outlet_probe.y))
	var jwy := float(lo_near.get("water_surface_y_m", _safe_ground_y(world, jx, jz, 1110.0)))
	var lo_extra: Array[Vector3] = []

	if not lake_pts.is_empty() and not river_pts.is_empty():
		var best_pair_d := 1.0e9
		var best_lk := lake_pts[0]
		var best_rv := river_pts[0]
		for lk in lake_pts:
			var lpos := Vector2(float(lk["channel_x_m"]), float(lk["channel_z_m"]))
			for rv in river_pts:
				var rpos := Vector2(float(rv["channel_x_m"]), float(rv["channel_z_m"]))
				var d := lpos.distance_to(rpos) + 0.15 * lpos.distance_to(outlet_probe)
				if d < best_pair_d:
					best_pair_d = d
					best_lk = lk
					best_rv = rv
		var lk_v := Vector3(float(best_lk["channel_x_m"]), float(best_lk["water_surface_y_m"]), float(best_lk["channel_z_m"]))
		var rv_v := Vector3(float(best_rv["channel_x_m"]), float(best_rv["water_surface_y_m"]), float(best_rv["channel_z_m"]))
		var mid_v := lk_v.lerp(rv_v, 0.5)
		jx = mid_v.x
		jz = mid_v.z
		jwy = mid_v.y
		lo_extra = [lk_v, rv_v]

	var lo_center := Vector3(jx, jwy, jz)
	world.set_focus(lo_center)
	world.prepare_at(lo_center, 300.0)
	var lo_target := Vector3(jx, jwy - 0.2, jz)
	var lo_pref := Vector2.ZERO
	if lo_extra.size() == 2:
		var axis2 := Vector2(lo_extra[1].x - lo_extra[0].x, lo_extra[1].z - lo_extra[0].z)
		if axis2.length() > 0.5:
			lo_pref = Vector2(-axis2.y, axis2.x).normalized()
	var lo_eye := _pick_best_oblique_eye(world, lo_target, lo_extra, 52.0, 30.0, lo_pref)

	if not await _capture_shot(
		"02_lake_outlet.png",
		lo_eye,
		lo_target,
		lo_center,
		54.0,
		world, player, atmosphere, camera,
		"湖口与河道交界 (%.1f, %.1f) 湖河无缝融合斜俯（水位 %.2fm）" % [jx, jz, jwy]
	):
		_fail("02_lake_outlet.png 拍摄失败")
		return

	# -----------------------------------------------------------------------
	# 3. 03_waterfall.png：world.get_waterfall_stats() 最大流量活跃光学瀑布外侧 3/4 近景
	# -----------------------------------------------------------------------
	var wf := _locate_best_active_waterfall(world)
	var lip_pos: Vector3 = wf["lip"]
	var base_pos: Vector3 = wf["base"]
	var wf_out: Vector2 = wf["out_dir"]
	var wf_lat := Vector2(-wf_out.y, wf_out.x)
	var wf_width := float(wf["width_m"])
	var wf_drop := float(wf["drop_m"])

	world.set_focus(lip_pos)
	world.prepare_at(lip_pos, 260.0)
	var wf_dist := 62.0
	var wf_target := Vector3(lip_pos.x + wf_out.x * 6.0, lip_pos.y - 26.0, lip_pos.z + wf_out.y * 6.0)
	var wf_eye_y := lip_pos.y + 10.0

	var lat_candidates := [0.60, -0.60, 0.42, -0.42, 0.24, -0.24]
	var wf_eye := Vector3(
		lip_pos.x + wf_out.x * (wf_dist * 0.80) + wf_lat.x * (wf_dist * 0.52),
		wf_eye_y,
		lip_pos.z + wf_out.y * (wf_dist * 0.80) + wf_lat.y * (wf_dist * 0.52)
	)
	var best_obstruction := 1.0e9
	for lat_k in lat_candidates:
		var lr := float(lat_k)
		var fwd_r := sqrt(maxf(0.25, 1.0 - lr * lr * 0.75))
		var cand := Vector3(
			lip_pos.x + wf_out.x * (wf_dist * fwd_r) + wf_lat.x * (wf_dist * lr),
			wf_eye_y,
			lip_pos.z + wf_out.y * (wf_dist * fwd_r) + wf_lat.y * (wf_dist * lr)
		)
		var obs := _line_obstruction_penalty(world, cand, wf_target, 1.6)
		obs += _line_obstruction_penalty(world, cand, lip_pos, 1.2)
		if obs < best_obstruction - 0.05:
			best_obstruction = obs
			wf_eye = cand
			if obs <= 0.0:
				break

	if not await _capture_shot(
		"03_waterfall.png",
		wf_eye,
		wf_target,
		lip_pos,
		52.0,
		world, player, atmosphere, camera,
		"光学液核+水雾活跃瀑布外侧 3/4 近景（流量 %.2fm³/s, 宽 %.1fm, 落差 %.1fm）" % [
			float(wf["flow_m3s"]), wf_width, wf_drop
		]
	):
		_fail("03_waterfall.png 拍摄失败")
		return

	# -----------------------------------------------------------------------
	# 4. 04_river_bank.png：主河代表测站 (sample_station_x, sample_station_z) 岸边近景
	# -----------------------------------------------------------------------
	var st_x := float(stats.get("sample_station_x", 23207.5))
	var st_z := float(stats.get("sample_station_z", -34777.2))
	world.set_focus(Vector3(st_x, 0.0, st_z))
	world.prepare_at(Vector3(st_x, 0.0, st_z), 240.0)
	var near_river := water_host.find_nearest_channel(st_x, st_z, 256.0)
	var r_cx := float(near_river.get("channel_x_m", st_x))
	var r_cz := float(near_river.get("channel_z_m", st_z))
	var r_wy := float(near_river.get("water_surface_y_m", _safe_ground_y(world, r_cx, r_cz, 1124.7)))
	var r_width := clampf(float(near_river.get("width_m", 8.0)), 4.0, 28.0)
	var r_wq := water_host.query_water_at(r_cx, r_cz)
	var flow_dir := Vector2(float(r_wq.get("flow_dir_x", 1.0)), float(r_wq.get("flow_dir_z", 0.0)))
	if flow_dir.length() < 0.1:
		flow_dir = Vector2(1.0, 0.0)
	flow_dir = flow_dir.normalized()
	var side_a := Vector2(-flow_dir.y, flow_dir.x)
	var side_dist := r_width * 0.80 + 8.0
	var gy_a := _safe_ground_y(world, r_cx + side_a.x * side_dist, r_cz + side_a.y * side_dist, r_wy + 2.0)
	var gy_b := _safe_ground_y(world, r_cx - side_a.x * side_dist, r_cz - side_a.y * side_dist, r_wy + 2.0)
	var bank_side := side_a if absf((gy_a - r_wy) - 2.2) <= absf((gy_b - r_wy) - 2.2) else -side_a
	var river_eye_xz := Vector2(r_cx, r_cz) + bank_side * side_dist - flow_dir * (r_width * 0.65 + 7.5)
	var river_eye_y := maxf(r_wy + 5.2, _safe_ground_y(world, river_eye_xz.x, river_eye_xz.y, r_wy + 1.5) + 2.8)
	var river_target := Vector3(r_cx + flow_dir.x * 5.5, r_wy - 0.15, r_cz + flow_dir.y * 5.5)

	if not await _capture_shot(
		"04_river_bank.png",
		Vector3(river_eye_xz.x, river_eye_y, river_eye_xz.y),
		river_target,
		Vector3(r_cx, r_wy, r_cz),
		50.0,
		world, player, atmosphere, camera,
		"主河道代表测站岸边近景（2m 光学水面与湿岸渐变，水深 %.2fm, 流速 %.2fm/s）" % [
			float(near_river.get("water_depth_m", 0.0)),
			float(near_river.get("flow_speed_mps", 0.0)),
		]
	):
		_fail("04_river_bank.png 拍摄失败")
		return

	# -----------------------------------------------------------------------
	# 5. 05_canal_excavated.png：主河/湖口附近低缓干河岸开挖自然引水渠 + 推进 120s 进水特写
	# -----------------------------------------------------------------------
	var canal_search_anchors: Array[Vector2] = [
		Vector2(r_cx, r_cz),
		Vector2(23453.86, -34623.93),
		Vector2(23060.0, -35780.0),
		Vector2(jx, jz),
		Vector2(r_cx, r_cz) - flow_dir * 80.0,
		Vector2(r_cx, r_cz) + flow_dir * 90.0,
		Vector2(44712.98, -20621.51),
	]
	var chosen_gentle := {}
	var chosen_anchor := Vector2(r_cx, r_cz)
	for cand_a in canal_search_anchors:
		world.set_focus(Vector3(cand_a.x, 0.0, cand_a.y))
		world.prepare_at(Vector3(cand_a.x, 0.0, cand_a.y), 200.0)
		var cand: Dictionary = ctrl.find_gentle_canal_near(water_host, cand_a, Vector2.ZERO, 60.0)
		if not cand.is_empty():
			if chosen_gentle.is_empty() or float(cand["max_cut_m"]) < float(chosen_gentle["max_cut_m"]) - 0.25:
				chosen_gentle = cand
				chosen_anchor = cand_a
				if float(cand["max_cut_m"]) <= 2.8:
					break

	if chosen_gentle.is_empty():
		_fail("未能找到满足 max_cut_m <= 4.5m 的低缓河岸挖渠位置")
		return

	var anchor_gy := _safe_ground_y(world, chosen_anchor.x, chosen_anchor.y, r_wy + 1.0)
	if player != null:
		player.global_position = Vector3(chosen_anchor.x, anchor_gy, chosen_anchor.y)
	world.set_focus(Vector3(chosen_anchor.x, anchor_gy, chosen_anchor.y))
	world.prepare_at(Vector3(chosen_anchor.x, anchor_gy, chosen_anchor.y), 240.0)
	for _i in range(4):
		await process_frame

	var canal_res: Dictionary = ctrl.action_dig_canal()
	if not bool(canal_res.get("ok", false)):
		# 若玩家相机朝向微调导致偏移，直接按已验证的低缓方案开挖
		var bx0 := float(chosen_gentle["x0"])
		var bz0 := float(chosen_gentle["z0"])
		var bx1 := float(chosen_gentle["x1"])
		var bz1 := float(chosen_gentle["z1"])
		var bw := float(chosen_gentle["width_m"])
		var bd := float(chosen_gentle["depth_m"])
		canal_res = water_host.dig_canal(bx0, bz0, bx1, bz1, bw, bd)
		canal_res["x0_m"] = bx0
		canal_res["z0_m"] = bz0
		canal_res["x1_m"] = bx1
		canal_res["z1_m"] = bz1
		canal_res["depth_m"] = bd
		canal_res["max_cut_m"] = float(chosen_gentle["max_cut_m"])
		canal_res["source_head_m"] = float((chosen_gentle["preview"] as Dictionary).get("source_head_m", r_wy))
		if not bool(canal_res.get("ok", false)):
			_fail("低缓河岸开挖引水渠失败: " + str(canal_res.get("error", "")))
			return

	if not water_host.step_simulation(120.0):
		_fail("引水渠灌水推进 120s 失败: " + water_host.get_last_error())
		return

	var cx0 := float(canal_res.get("x0_m", chosen_anchor.x))
	var cz0 := float(canal_res.get("z0_m", chosen_anchor.y))
	var cx1 := float(canal_res.get("x1_m", chosen_anchor.x + 20.0))
	var cz1 := float(canal_res.get("z1_m", chosen_anchor.y))
	var c_mid := Vector2(0.5 * (cx0 + cx1), 0.5 * (cz0 + cz1))
	var c_wq := water_host.query_water_at(c_mid.x, c_mid.y)
	var c_wy := float(c_wq.get("water_surface_y_m", float(canal_res.get("source_head_m", r_wy))))
	if not bool(c_wq.get("has_water", false)):
		c_wy = float(canal_res.get("source_head_m", r_wy))

	var c_dir := (Vector2(cx1 - cx0, cz1 - cz0)).normalized()
	if c_dir.length() < 0.1:
		c_dir = Vector2(1.0, 0.0)
	var c_side := Vector2(-c_dir.y, c_dir.x)
	var c_eye_a := Vector2(cx1, cz1) + c_dir * 5.2 + c_side * 7.8
	var c_eye_b := Vector2(cx1, cz1) + c_dir * 5.2 - c_side * 7.8
	var c_gy_a := _safe_ground_y(world, c_eye_a.x, c_eye_a.y, c_wy + 1.5)
	var c_gy_b := _safe_ground_y(world, c_eye_b.x, c_eye_b.y, c_wy + 1.5)
	var c_eye_xz := c_eye_a if c_gy_a <= c_gy_b else c_eye_b
	var c_eye_y := maxf(c_wy + 6.2, _safe_ground_y(world, c_eye_xz.x, c_eye_xz.y, c_wy + 1.2) + 4.2)
	var c_look_xz := Vector2(cx0, cz0).lerp(Vector2(cx1, cz1), 0.36)
	var c_target := Vector3(c_look_xz.x, c_wy - 0.12, c_look_xz.y)

	if not await _capture_shot(
		"05_canal_excavated.png",
		Vector3(c_eye_xz.x, c_eye_y, c_eye_xz.y),
		c_target,
		Vector3(c_mid.x, c_wy, c_mid.y),
		48.0,
		world, player, atmosphere, camera,
		"低缓河岸自然引水渠进水特写（渠内水深 %.2fm, 挖深 %.2fm, 最大切高 %.2fm）" % [
			float(c_wq.get("water_depth_m", 0.0)),
			float(canal_res.get("depth_m", 1.5)),
			float(canal_res.get("max_cut_m", 0.0)),
		]
	):
		_fail("05_canal_excavated.png 拍摄失败")
		return

	# -----------------------------------------------------------------------
	# 6. 06_dam_and_barrel.png：跨河筑土坝（同步触发 2m 流式水面真实雍高！）与岸边接雨木桶同框特写
	# -----------------------------------------------------------------------
	var dam_probe_xz := Vector2(r_cx, r_cz) + flow_dir * 42.0
	var near_dam := water_host.find_nearest_channel(dam_probe_xz.x, dam_probe_xz.y, 256.0)
	var dam_cx := float(near_dam.get("channel_x_m", dam_probe_xz.x))
	var dam_cz := float(near_dam.get("channel_z_m", dam_probe_xz.y))
	var dam_wy := float(near_dam.get("water_surface_y_m", r_wy))
	var dam_rw := clampf(float(near_dam.get("width_m", r_width)), 4.0, 26.0)
	var dam_wq := water_host.query_water_at(dam_cx, dam_cz)
	var dam_flow := Vector2(float(dam_wq.get("flow_dir_x", flow_dir.x)), float(dam_wq.get("flow_dir_z", flow_dir.y)))
	if dam_flow.length() < 0.1:
		dam_flow = flow_dir
	dam_flow = dam_flow.normalized()
	var dam_lat := Vector2(-dam_flow.y, dam_flow.x)

	world.set_focus(Vector3(dam_cx, dam_wy, dam_cz))
	world.prepare_at(Vector3(dam_cx, dam_wy, dam_cz), 260.0)

	var half_span := maxf(3.0, 0.75 * dam_rw)
	var barrel_offset := half_span + 1.8
	var b_cand_a := Vector2(dam_cx, dam_cz) + dam_lat * barrel_offset - dam_flow * 2.4
	var b_cand_b := Vector2(dam_cx, dam_cz) - dam_lat * barrel_offset - dam_flow * 2.4
	var b_gy_a := _safe_ground_y(world, b_cand_a.x, b_cand_a.y, dam_wy + 1.2)
	var b_gy_b := _safe_ground_y(world, b_cand_b.x, b_cand_b.y, dam_wy + 1.2)
	var chosen_lat := dam_lat if absf((b_gy_a - dam_wy) - 1.5) <= absf((b_gy_b - dam_wy) - 1.5) else -dam_lat
	var barrel_xz := Vector2(dam_cx, dam_cz) + chosen_lat * barrel_offset - dam_flow * 2.4
	if bool(water_host.query_water_at(barrel_xz.x, barrel_xz.y).get("has_water", false)):
		barrel_xz = Vector2(dam_cx, dam_cz) + chosen_lat * (barrel_offset + 2.5) - dam_flow * 2.4
	var barrel_gy := _safe_ground_y(world, barrel_xz.x, barrel_xz.y, dam_wy + 1.0)

	var barrel_res := water_host.place_water_barrel(barrel_xz.x, barrel_xz.y, barrel_gy)
	if not bool(barrel_res.get("ok", false)):
		_fail("放置接雨木桶失败: " + str(barrel_res.get("error", "")))
		return

	if not water_host.step_simulation(1800.0):
		_fail("露天木桶承接雨水推进失败: " + water_host.get_last_error())
		return

	var pub_before_dam := world.get_external_water_publish_count()
	var dam_res := water_host.place_earth_dam(dam_cx, dam_cz, 0.65)
	if not bool(dam_res.get("ok", false)):
		_fail("筑造夯土坝失败: " + str(dam_res.get("error", "")))
		return

	# 推进 60s 让坝前蓄水真实壅高并同步推入 GroupWorld 重建 2m 流式水面
	if not water_host.step_simulation(60.0):
		_fail("土坝与木桶联动推进失败: " + water_host.get_last_error())
		return

	var post_dam_wq := water_host.query_water_at(dam_cx - dam_flow.x * 4.0, dam_cz - dam_flow.y * 4.0)
	var post_barrel_wq := water_host.query_water_at(barrel_xz.x, barrel_xz.y)
	var impounded_wy := float(post_dam_wq.get("water_surface_y_m", dam_wy)) if bool(post_dam_wq.get("has_water", false)) else dam_wy
	print("[Capture6068] 06 土坝与木桶核验: 水位 %.2fm -> %.2fm (World发布 %d -> %d) 木桶水深=%.4fm" % [
		dam_wy, impounded_wy, pub_before_dam, world.get_external_water_publish_count(),
		float(post_barrel_wq.get("water_depth_m", 0.0)),
	])

	var db_eye_xz := barrel_xz + chosen_lat * 6.0 - dam_flow * 8.2
	var db_eye_y := maxf(barrel_gy + 5.2, _safe_ground_y(world, db_eye_xz.x, db_eye_xz.y, barrel_gy) + 3.2)
	var db_target_xz := barrel_xz.lerp(Vector2(dam_cx, dam_cz), 0.46)
	var db_target_y := lerpf(barrel_gy + 0.45, impounded_wy + 1.05, 0.48)

	if not await _capture_shot(
		"06_dam_and_barrel.png",
		Vector3(db_eye_xz.x, db_eye_y, db_eye_xz.y),
		Vector3(db_target_xz.x, db_target_y, db_target_xz.y),
		Vector3(dam_cx, impounded_wy, dam_cz),
		52.0,
		world, player, atmosphere, camera,
		"跨河夯土坝 #%d（坝前水位 %.2fm->%.2fm）与露天接雨木桶 #%d 同框特写" % [
			int(dam_res.get("entity_id", 0)),
			dam_wy, impounded_wy,
			int(barrel_res.get("entity_id", 0)),
		]
	):
		_fail("06_dam_and_barrel.png 拍摄失败")
		return

	water_host.stop_live_observer()
	active_water_host = null
	print("[Capture6068] 全部 6 张 1280x720 实机对比截图已完成 -> " + out_dir)
	quit(0)
