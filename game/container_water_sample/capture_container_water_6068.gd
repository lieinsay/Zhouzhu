extends SceneTree
## 6068-1 纯容器液态水样板自动化 GPU 实机视觉截图脚本（1280×720 × 5 张）。
## 用法（须在 GPU 渲染模式下运行，禁止 --headless）：
##   godot --path game --resolution 1280x720 -s res://container_water_sample/capture_container_water_6068.gd [-- --out-dir=...]

const DEFAULT_OUT_DIR := "C:/Users/15357/.gemini/antigravity/brain/73951acc-3c29-4e26-8431-bbb0b847d1f3/visual_check"
const CAPTURE_LIVE_PORT := 14196
const TARGET_SIZE := Vector2i(1280, 720)
const SUNNY_DAY := 94
const SUNNY_HOUR := 11.0
const READY_TIMEOUT_MS := 60000
const TILE_TIMEOUT_MS := 30000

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


func _fetch_live_scene_summary(port: int) -> Dictionary:
	var http := HTTPClient.new()
	if http.connect_to_host("127.0.0.1", port) != OK:
		return {}
	var deadline := Time.get_ticks_msec() + 3000
	while http.get_status() == HTTPClient.STATUS_CONNECTING or http.get_status() == HTTPClient.STATUS_RESOLVING:
		http.poll()
		if Time.get_ticks_msec() > deadline:
			return {}
		await process_frame
	if http.get_status() != HTTPClient.STATUS_CONNECTED:
		return {}
	if http.request(HTTPClient.METHOD_GET, "/api/live/scene", ["Accept: application/json"]) != OK:
		return {}
	var chunks := PackedByteArray()
	while http.get_status() == HTTPClient.STATUS_REQUESTING or http.get_status() == HTTPClient.STATUS_BODY:
		http.poll()
		if http.get_status() == HTTPClient.STATUS_BODY:
			var part := http.read_response_body_chunk()
			if part.size() > 0:
				chunks.append_array(part)
		if Time.get_ticks_msec() > deadline:
			break
		await process_frame
	http.close()
	if chunks.is_empty():
		return {}
	var parsed: Variant = JSON.parse_string(chunks.get_string_from_utf8())
	return parsed if parsed is Dictionary else {}


func _locate_best_active_waterfall(water_host: ContainerWaterHost, world: World) -> Dictionary:
	var fall_node := water_host.get_node_or_null("WaterfallMesh") as MeshInstance3D
	if fall_node != null and fall_node.mesh != null and fall_node.mesh.get_surface_count() > 0:
		var arrays := fall_node.mesh.surface_get_arrays(0)
		var verts: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX] if arrays.size() > Mesh.ARRAY_VERTEX else PackedVector3Array()
		var uvs: PackedVector2Array = arrays[Mesh.ARRAY_TEX_UV] if arrays.size() > Mesh.ARRAY_TEX_UV else PackedVector2Array()
		var custom0: PackedFloat32Array = arrays[Mesh.ARRAY_CUSTOM0] if arrays.size() > Mesh.ARRAY_CUSTOM0 else PackedFloat32Array()

		var clusters: Array = []
		var v_count := verts.size()
		var has_uv := uvs.size() == v_count
		var has_c0 := custom0.size() == v_count * 4

		for i in range(v_count):
			var flow := 1.0
			var width_m := 4.0
			var drop_m := 40.0
			if has_c0:
				flow = custom0[i * 4 + 1]
				width_m = custom0[i * 4 + 2]
				drop_m = custom0[i * 4 + 3]
				if drop_m < 0.0:
					continue # 跳过底部水雾片，仅用主水帘几何定位崖口与落点

			var p := verts[i]
			var uv := uvs[i] if has_uv else Vector2(0.5, 0.5)
			var matched := -1
			for ci in range(clusters.size()):
				var c: Dictionary = clusters[ci]
				var ref_xz: Vector2 = c["center_xz"]
				if ref_xz.distance_to(Vector2(p.x, p.z)) <= 120.0:
					matched = ci
					break

			if matched < 0:
				clusters.append({
					"center_xz": Vector2(p.x, p.z),
					"sum_pos": p,
					"count": 1,
					"lip_sum": p if uv.y <= 0.12 else Vector3.ZERO,
					"lip_cnt": 1 if uv.y <= 0.12 else 0,
					"base_sum": p if uv.y >= 0.85 else Vector3.ZERO,
					"base_cnt": 1 if uv.y >= 0.85 else 0,
					"max_y": p.y,
					"min_y": p.y,
					"top_pos": p,
					"bot_pos": p,
					"max_flow": flow,
					"max_width": width_m,
					"drop_m": drop_m,
				})
			else:
				var c: Dictionary = clusters[matched]
				var new_cnt := int(c["count"]) + 1
				var new_sum: Vector3 = (c["sum_pos"] as Vector3) + p
				c["count"] = new_cnt
				c["sum_pos"] = new_sum
				c["center_xz"] = Vector2(new_sum.x / float(new_cnt), new_sum.z / float(new_cnt))
				if uv.y <= 0.12:
					c["lip_sum"] = (c["lip_sum"] as Vector3) + p
					c["lip_cnt"] = int(c["lip_cnt"]) + 1
				if uv.y >= 0.85:
					c["base_sum"] = (c["base_sum"] as Vector3) + p
					c["base_cnt"] = int(c["base_cnt"]) + 1
				if p.y > float(c["max_y"]):
					c["max_y"] = p.y
					c["top_pos"] = p
				if p.y < float(c["min_y"]):
					c["min_y"] = p.y
					c["bot_pos"] = p
				c["max_flow"] = maxf(float(c["max_flow"]), flow)
				c["max_width"] = maxf(float(c["max_width"]), width_m)
				c["drop_m"] = maxf(float(c["drop_m"]), drop_m)
				clusters[matched] = c

		var best: Dictionary = {}
		var best_score := -1.0
		for item in clusters:
			var c: Dictionary = item
			var c_flow := float(c["max_flow"])
			var c_width := maxf(1.0, float(c["max_width"]))
			var c_drop := maxf(float(c["drop_m"]), float(c["max_y"]) - float(c["min_y"]))
			var drop_tier := 4.0 if c_drop >= 30.0 else 0.3
			var score := c_flow * drop_tier * clampf(c_drop / 60.0, 0.25, 2.5) * (0.8 + 0.2 * clampf(c_width / 6.0, 0.5, 2.0))
			if score > best_score:
				best_score = score
				best = c

		if not best.is_empty():
			var lip_pos: Vector3 = (
				(best["lip_sum"] as Vector3) / float(best["lip_cnt"])
				if int(best["lip_cnt"]) > 0
				else (best["top_pos"] as Vector3)
			)
			var base_pos: Vector3 = (
				(best["base_sum"] as Vector3) / float(best["base_cnt"])
				if int(best["base_cnt"]) > 0
				else (best["bot_pos"] as Vector3)
			)
			var out_vec := Vector2(base_pos.x - lip_pos.x, base_pos.z - lip_pos.z)
			if out_vec.length() < 0.25:
				out_vec = Vector2(lip_pos.x - 30000.0, lip_pos.z + 26000.0)
			out_vec = out_vec.normalized()
			var best_drop := maxf(float(best["drop_m"]), lip_pos.y - base_pos.y)
			return {
				"found": true,
				"lip": lip_pos,
				"base": base_pos,
				"out_dir": out_vec,
				"flow_m3s": float(best["max_flow"]),
				"width_m": maxf(2.0, float(best["max_width"])),
				"drop_m": maxf(12.0, best_drop),
			}

	# 兜底：按已知 6068-1 陡崖坐标回退定位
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
	world.prepare_at(ground_focus, 180.0)
	world.prepare_at(target, 0.0)

	var deadline := Time.get_ticks_msec() + TILE_TIMEOUT_MS
	var steady_frames := 0
	while steady_frames < 6 and Time.get_ticks_msec() < deadline:
		await process_frame
		if world.get_pending_count() == 0:
			steady_frames += 1
		else:
			steady_frames = 0

	var clear_eye := _ensure_sight_clear(world, eye, target, 1.5)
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

	print("[Capture6068] 已保存 %s (%dx%d) | eye=%s -> target=%s | %s" % [
		out_path, img.get_width(), img.get_height(), str(clear_eye), str(target), note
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
	var live_scene := await _fetch_live_scene_summary(CAPTURE_LIVE_PORT)
	print("[Capture6068] 样板就绪: 容器=%d 活跃瀑布门=%d 观察口14196响应=%s" % [
		int(stats.get("container_count", 0)),
		int(stats.get("active_waterfall_doors", 0)),
		"OK" if not live_scene.is_empty() else "跳过",
	])

	# -----------------------------------------------------------------------
	# 1. 01_river_bank.png：主河道代表测站 sample_station 岸边斜俯近景
	# -----------------------------------------------------------------------
	var st_x := float(stats.get("sample_station_x", 23207.5))
	var st_z := float(stats.get("sample_station_z", -34777.2))
	world.prepare_at(Vector3(st_x, 0.0, st_z), 160.0)
	var near_river := water_host.find_nearest_channel(st_x, st_z, 256.0)
	var r_cx := float(near_river.get("channel_x_m", st_x))
	var r_cz := float(near_river.get("channel_z_m", st_z))
	var r_wy := float(near_river.get("water_surface_y_m", _safe_ground_y(world, r_cx, r_cz, 1124.7)))
	var r_depth := float(near_river.get("water_depth_m", 0.0))
	var r_width := clampf(float(near_river.get("width_m", 8.0)), 4.0, 28.0)
	var r_wq := water_host.query_water_at(r_cx, r_cz)
	var st_wq := water_host.query_water_at(st_x, st_z)
	print("[Capture6068] 01 主河测站核验: st=(%.1f, %.1f) chan=(%.1f, %.1f) is_lake=%s r_wy=%.2fm r_depth=%.2fm st_depth=%.2fm" % [
		st_x, st_z, r_cx, r_cz, str(near_river.get("is_lake", false)), r_wy, r_depth, float(st_wq.get("water_depth_m", 0.0))
	])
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
		"01_river_bank.png",
		Vector3(river_eye_xz.x, river_eye_y, river_eye_xz.y),
		river_target,
		Vector3(r_cx, r_wy, r_cz),
		50.0,
		world, player, atmosphere, camera,
		"主河道代表测站岸边斜俯近景（水深 %.2fm, 流速 %.2fm/s）" % [
			float(near_river.get("water_depth_m", 0.0)),
			float(near_river.get("flow_speed_mps", 0.0)),
		]
	):
		_fail("01_river_bank.png 拍摄失败")
		return

	# -----------------------------------------------------------------------
	# 2. 02_lake_shore.png：6068-1 真实湖泊岸边 / 半岛俯瞰
	# -----------------------------------------------------------------------
	var lake_probes: Array = []
	for item in ctrl.stations:
		if item is Dictionary and str(item.get("name", "")).contains("湖"):
			lake_probes.append(Vector2(float(item["x"]), float(item["z"])))
	lake_probes.append(Vector2(23405.0, -34745.0))
	lake_probes.append(Vector2(44713.0, -20622.0))

	var lake_hit := {}
	var lake_probe_origin := Vector2(23405.0, -34745.0)
	for p_xz in lake_probes:
		var cand_xz: Vector2 = p_xz
		var hit := water_host.find_nearest_channel(cand_xz.x, cand_xz.y, 2400.0)
		if bool(hit.get("found", false)) and bool(hit.get("is_lake", false)):
			lake_hit = hit
			lake_probe_origin = cand_xz
			break
		if lake_hit.is_empty() and bool(hit.get("found", false)):
			lake_hit = hit
			lake_probe_origin = cand_xz

	var lk_shore_x := float(lake_hit.get("channel_x_m", lake_probe_origin.x))
	var lk_shore_z := float(lake_hit.get("channel_z_m", lake_probe_origin.y))
	world.prepare_at(Vector3(lk_shore_x, 0.0, lk_shore_z), 200.0)
	var lk_wy := float(lake_hit.get("water_surface_y_m", _safe_ground_y(world, lk_shore_x, lk_shore_z, 1126.5)))
	var lk_diam := clampf(float(lake_hit.get("width_m", 160.0)), 36.0, 480.0)
	var outward_shore := lake_probe_origin - Vector2(lk_shore_x, lk_shore_z)
	if outward_shore.length() < 1.0:
		outward_shore = Vector2(-0.7, 0.7)
	outward_shore = outward_shore.normalized()
	var tangent_shore := Vector2(-outward_shore.y, outward_shore.x)

	var lake_back := clampf(lk_diam * 0.22, 26.0, 68.0)
	var lake_eye_xz := Vector2(lk_shore_x, lk_shore_z) + outward_shore * lake_back + tangent_shore * (lake_back * 0.55)
	var lake_eye_y := maxf(lk_wy + clampf(lake_back * 0.62, 18.0, 44.0), _safe_ground_y(world, lake_eye_xz.x, lake_eye_xz.y, lk_wy + 4.0) + 12.0)
	var lake_target_xz := Vector2(lk_shore_x, lk_shore_z) - outward_shore * clampf(lk_diam * 0.18, 18.0, 55.0)
	var lake_target := Vector3(lake_target_xz.x, lk_wy - 0.2, lake_target_xz.y)

	if not await _capture_shot(
		"02_lake_shore.png",
		Vector3(lake_eye_xz.x, lake_eye_y, lake_eye_xz.y),
		lake_target,
		Vector3(lk_shore_x, lk_wy, lk_shore_z),
		54.0,
		world, player, atmosphere, camera,
		"湖泊岸缘与湖湾俯瞰（湖面水位 %.2fm, 跨度 %.1fm）" % [lk_wy, lk_diam]
	):
		_fail("02_lake_shore.png 拍摄失败")
		return

	# -----------------------------------------------------------------------
	# 3. 03_waterfall.png：从 WaterfallMesh 直接定位最大流量活跃瀑布外侧 3/4 近景
	# -----------------------------------------------------------------------
	var wf := _locate_best_active_waterfall(water_host, world)
	var lip_pos: Vector3 = wf["lip"]
	var base_pos: Vector3 = wf["base"]
	var wf_out: Vector2 = wf["out_dir"]
	var wf_lat := Vector2(-wf_out.y, wf_out.x)
	var wf_width := float(wf["width_m"])
	var wf_drop := float(wf["drop_m"])

	world.prepare_at(lip_pos, 220.0)
	# 相机置于悬崖外侧略高于崖唇的 3/4 俯视视角，一次性收入「临崖河道来水 → 圆弧翻唇水舌 → 透明水缕直泻悬崖」
	var frame_drop := minf(wf_drop, clampf(wf_width * 9.5, 42.0, 96.0))
	var wf_dist := clampf(frame_drop * 0.84, 32.0, 86.0)
	var target_ratio := clampf((frame_drop * 0.36) / maxf(1.0, wf_drop), 0.14, 0.46)
	var wf_target := lip_pos.lerp(base_pos, target_ratio)
	var wf_eye_y := lip_pos.y + clampf(frame_drop * 0.15, 5.5, 13.0)

	# 从两侧 3/4 外崖方位中择优选取视线全程无岬角遮挡（避免 _ensure_sight_clear 跨崖抬升过猛）的机位
	var lat_candidates := [0.52, -0.52, 0.36, -0.36, 0.22, -0.22]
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
		var obs := 0.0
		var c_gy := world.get_surface_height(cand.x, cand.z)
		if is_finite(c_gy) and c_gy + 3.0 > cand.y:
			obs += (c_gy + 3.0 - cand.y) * 2.0
		for si in range(1, 10):
			var st_t := float(si) / 10.0
			var p_tgt := cand.lerp(wf_target, st_t)
			var g_tgt := world.get_surface_height(p_tgt.x, p_tgt.z)
			if is_finite(g_tgt) and g_tgt + 1.6 > p_tgt.y:
				obs += (g_tgt + 1.6 - p_tgt.y)
			if si <= 8:
				var p_lip := cand.lerp(lip_pos, st_t)
				var g_lip := world.get_surface_height(p_lip.x, p_lip.z)
				if is_finite(g_lip) and g_lip + 1.2 > p_lip.y:
					obs += (g_lip + 1.2 - p_lip.y)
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
		"悬崖活跃瀑布外侧 3/4 近景（流量 %.2fm³/s, 宽 %.1fm, 落差 %.1fm）" % [
			float(wf["flow_m3s"]), wf_width, wf_drop
		]
	):
		_fail("03_waterfall.png 拍摄失败")
		return

	# -----------------------------------------------------------------------
	# 4. 04_canal_excavated.png：主河道岸边智能开挖引水渠 + 推进 120s 灌满 + 梯形凹槽特写
	# -----------------------------------------------------------------------
	ctrl.visit_station(0)
	var main_focus := Vector3(r_cx, r_wy, r_cz)
	if player != null:
		player.global_position = main_focus
	world.set_focus(main_focus)
	world.prepare_at(main_focus, 180.0)
	for _i in range(4):
		await process_frame

	var canal_res: Dictionary = ctrl.action_dig_canal()
	if not bool(canal_res.get("ok", false)):
		_fail("自动开挖引水渠失败: " + str(canal_res.get("error", "")))
		return

	if not water_host.step_simulation(120.0):
		_fail("引水渠灌水推进 120s 失败: " + water_host.get_last_error())
		return

	var cx0 := float(canal_res.get("x0_m", r_cx))
	var cz0 := float(canal_res.get("z0_m", r_cz))
	var cx1 := float(canal_res.get("x1_m", r_cx + 24.0))
	var cz1 := float(canal_res.get("z1_m", r_cz))
	var c_mid := Vector2(0.5 * (cx0 + cx1), 0.5 * (cz0 + cz1))
	var c_wq := water_host.query_water_at(c_mid.x, c_mid.y)
	var c_wy := float(c_wq.get("water_surface_y_m", float(canal_res.get("source_head_m", r_wy))))
	if not bool(c_wq.get("has_water", false)):
		c_wy = float(canal_res.get("source_head_m", r_wy))
	var c_depth := float(c_wq.get("water_depth_m", 0.0))
	print("[Capture6068] 04 引水渠核验: mouth=(%.1f, %.1f) -> tail=(%.1f, %.1f) bed_y=%.2fm c_wy=%.2fm c_depth=%.2fm dig_depth=%.2fm" % [
		cx0, cz0, cx1, cz1, float(canal_res.get("bed_y_m", 0.0)), c_wy, c_depth, float(canal_res.get("depth_m", 2.0))
	])

	var c_dir := (Vector2(cx1 - cx0, cz1 - cz0)).normalized()
	if c_dir.length() < 0.1:
		c_dir = Vector2(1.0, 0.0)
	var c_side := Vector2(-c_dir.y, c_dir.x)
	var c_eye_a := Vector2(cx1, cz1) + c_dir * 5.5 + c_side * 8.5
	var c_eye_b := Vector2(cx1, cz1) + c_dir * 5.5 - c_side * 8.5
	var c_gy_a := _safe_ground_y(world, c_eye_a.x, c_eye_a.y, c_wy + 1.5)
	var c_gy_b := _safe_ground_y(world, c_eye_b.x, c_eye_b.y, c_wy + 1.5)
	var c_eye_xz := c_eye_a if c_gy_a <= c_gy_b else c_eye_b
	var c_eye_y := maxf(c_wy + 7.2, _safe_ground_y(world, c_eye_xz.x, c_eye_xz.y, c_wy + 1.5) + 4.8)
	var c_look_xz := Vector2(cx0, cz0).lerp(Vector2(cx1, cz1), 0.38)
	var c_target := Vector3(c_look_xz.x, c_wy - 0.15, c_look_xz.y)

	if not await _capture_shot(
		"04_canal_excavated.png",
		Vector3(c_eye_xz.x, c_eye_y, c_eye_xz.y),
		c_target,
		Vector3(c_mid.x, c_wy, c_mid.y),
		48.0,
		world, player, atmosphere, camera,
		"3D 梯形压槽引水渠与主河连通特写（渠内水深 %.2fm, 挖深 %.2fm）" % [
			float(c_wq.get("water_depth_m", 0.0)),
			float(canal_res.get("depth_m", 2.0)),
		]
	):
		_fail("04_canal_excavated.png 拍摄失败")
		return

	# -----------------------------------------------------------------------
	# 5. 05_dam_and_barrel.png：跨河夯土拦河坝 + 岸边露天接雨木桶同框近景
	# -----------------------------------------------------------------------
	var dam_probe_xz := Vector2(r_cx, r_cz) + flow_dir * 34.0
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

	world.prepare_at(Vector3(dam_cx, dam_wy, dam_cz), 160.0)

	# 先在坝端岸肩干地放置接雨木桶并推进春雨接水，再筑造跨河夯土坝并推进坝前蓄水，使桶内可见真实雨水且新坝完整高耸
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

	var dam_res := water_host.place_earth_dam(dam_cx, dam_cz, 1.8)
	if not bool(dam_res.get("ok", false)):
		_fail("筑造夯土坝失败: " + str(dam_res.get("error", "")))
		return

	# 推进 60s 让坝前蓄水壅高（坝体保持完好干舷高出水面）
	if not water_host.step_simulation(60.0):
		_fail("土坝与木桶联动推进失败: " + water_host.get_last_error())
		return

	var post_dam_wq := water_host.query_water_at(dam_cx - dam_flow.x * 4.0, dam_cz - dam_flow.y * 4.0)
	var post_barrel_wq := water_host.query_water_at(barrel_xz.x, barrel_xz.y)
	var impounded_wy := float(post_dam_wq.get("water_surface_y_m", dam_wy)) if bool(post_dam_wq.get("has_water", false)) else dam_wy
	print("[Capture6068] 05 土坝与木桶核验: dam_wy=%.2fm->%.2fm barrel_gy=%.2fm barrel_has_water=%s barrel_depth=%.4fm" % [
		dam_wy, impounded_wy, barrel_gy,
		str(post_barrel_wq.get("has_water", false)),
		float(post_barrel_wq.get("water_depth_m", 0.0))
	])

	# 相机相对木桶再后退约 3.5m（水平距离 ~10.2m）并微调俯高与注视点，确保整只木桶（桶身+桶口+内水面）与跨河夯土坝完整同框不切底边
	var db_eye_xz := barrel_xz + chosen_lat * 6.0 - dam_flow * 8.2
	var db_eye_y := maxf(barrel_gy + 5.2, _safe_ground_y(world, db_eye_xz.x, db_eye_xz.y, barrel_gy) + 3.2)
	var db_target_xz := barrel_xz.lerp(Vector2(dam_cx, dam_cz), 0.46)
	var db_target_y := lerpf(barrel_gy + 0.45, impounded_wy + 1.05, 0.48)

	if not await _capture_shot(
		"05_dam_and_barrel.png",
		Vector3(db_eye_xz.x, db_eye_y, db_eye_xz.y),
		Vector3(db_target_xz.x, db_target_y, db_target_xz.y),
		Vector3(dam_cx, impounded_wy, dam_cz),
		52.0,
		world, player, atmosphere, camera,
		"跨河夯土坝 #%d 与露天接雨木桶 #%d 同框近景" % [
			int(dam_res.get("entity_id", 0)),
			int(barrel_res.get("entity_id", 0)),
		]
	):
		_fail("05_dam_and_barrel.png 拍摄失败")
		return

	water_host.stop_live_observer()
	active_water_host = null
	print("[Capture6068] 全部 5 张 1280x720 实机视觉截图已完成 -> " + out_dir)
	quit(0)
