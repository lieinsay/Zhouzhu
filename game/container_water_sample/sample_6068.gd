extends Node
## 6068-1 纯容器液态水零旧水样板控制器：
## 1. 在 _enter_tree 抑制 GroupWorld 全部旧河湖/流域/SWE 动态水，对齐 WorldClock 开局历日；
## 2. 在 _ready 绑定 World 并加载 6068-1 四件套至 ContainerWaterHost，开启本机只读 HTTP 观察口；
## 3. 提供实时中文 HUD 与 Stage B 交互热键（F5 挖渠 / F6 筑坝 / F7 放桶 / Shift+F7 倒桶 / F8 存盘 / Shift+F8 读盘 / Alt+1..9 跳站）。

const HYDRO2_REL := "../build/island-body-6068-hydro2/game/groups/6068"
const P1_ALL_REL := "../build/p1-review-20261224/all"
const FALLBACK_GROUP := "res://planet/terrain-sample-v3/groups/6068"
const DEFAULT_STATIONS_JSON := "res://terrain_review/terrain_sample_points.json"
const DEFAULT_SAVE_DIR := "user://container_water_6068_snapshot"

var override_package_dir := ""
var override_live_port := -1

var package_dir := ""
var live_port := 4194
var auto_step := true
var host_ready := false
var load_failed := false

var stations: Array = []
var current_station_idx := 0
var last_barrel_id: int = 0
var last_action_msg := "就绪"
var last_clock_day := 0.0
var sim_accum_s := 0.0
var hud_accum_s := 0.0

var prior_day_seconds := 0.0
var prior_paused := false
var prior_external := false
var clock_modified := false

var hud_panel: PanelContainer
var hud_label: Label
var last_canal_info: Dictionary = {}


func _has_valid_island1_package(dir_path: String) -> bool:
	if dir_path.is_empty():
		return false
	return (
		FileAccess.file_exists(dir_path.path_join("world.json"))
		and FileAccess.file_exists(dir_path.path_join("watershed/config.tsv"))
		and FileAccess.file_exists(dir_path.path_join("watershed/weather.bin"))
		and FileAccess.file_exists(dir_path.path_join("watershed/island-1.zib"))
		and FileAccess.file_exists(dir_path.path_join("watershed/island-1.hydro"))
	)


func resolve_package_dir(args: PackedStringArray) -> String:
	if not override_package_dir.is_empty():
		return override_package_dir.simplify_path()
	for arg in args:
		if arg.begins_with("--terrain-package="):
			return arg.trim_prefix("--terrain-package=").simplify_path()
	var res_root := ProjectSettings.globalize_path("res://")
	for rel in [HYDRO2_REL, P1_ALL_REL]:
		var cand := res_root.path_join(rel).simplify_path()
		if _has_valid_island1_package(cand):
			return cand
	return FALLBACK_GROUP


func resolve_live_port(args: PackedStringArray) -> int:
	if override_live_port >= 0:
		return override_live_port
	for arg in args:
		if arg.begins_with("--live-port="):
			var raw := arg.trim_prefix("--live-port=").strip_edges()
			if raw.is_valid_int():
				return clampi(int(raw), 0, 65535)
	return 4194


func _load_initial_stations() -> void:
	stations.clear()
	var review_path := package_dir.path_join("terrain_review.json")
	if FileAccess.file_exists(review_path):
		var parsed: Variant = JSON.parse_string(FileAccess.get_file_as_string(review_path))
		if parsed is Dictionary and parsed.get("points") is Array:
			for item in parsed["points"]:
				if item is Dictionary and item.has("x") and item.has("z"):
					stations.append(item.duplicate(true))
	if stations.is_empty() and FileAccess.file_exists(DEFAULT_STATIONS_JSON):
		var fallback: Variant = JSON.parse_string(FileAccess.get_file_as_string(DEFAULT_STATIONS_JSON))
		if fallback is Dictionary and fallback.get("points") is Array:
			for item in fallback["points"]:
				if item is Dictionary and item.has("x") and item.has("z"):
					stations.append(item.duplicate(true))


func _enter_tree() -> void:
	var args := OS.get_cmdline_user_args()
	package_dir = resolve_package_dir(args)
	live_port = resolve_live_port(args)
	_load_initial_stations()

	var world := get_node("../World") as World
	world.data_dir = package_dir
	world.suppress_legacy_water = true
	world.async_load = true

	var provider := get_node("../GroupProvider") as GroupProvider
	provider.repo_dir = package_dir.get_base_dir()
	provider.world_dir = ""
	provider.prefetch = false

	var opening_day := 85.3125
	var world_json_path := package_dir.path_join("world.json")
	if FileAccess.file_exists(world_json_path):
		var parsed: Variant = JSON.parse_string(FileAccess.get_file_as_string(world_json_path))
		if parsed is Dictionary:
			var hydro: Dictionary = parsed.get("hydro", {})
			opening_day = float(hydro.get("watershed_calendar_day", 85.3125))

	var clock := get_node_or_null("/root/GameClock") as WorldClock
	if clock:
		prior_day_seconds = clock.day_seconds
		prior_paused = clock.paused
		prior_external = clock.is_external_pace()
		clock_modified = true
		clock.set_external_pace(false)
		clock.day_seconds = 86400.0
		clock.restart(fmod(opening_day, 1.0) * 24.0)
		clock.calendar_shift = floori(opening_day) - clock.calendar_start
		clock.paused = false


func _exit_tree() -> void:
	var water_host := get_node_or_null("../ContainerWaterHost") as ContainerWaterHost
	if water_host:
		water_host.stop_live_observer()
	if clock_modified:
		var clock := get_node_or_null("/root/GameClock") as WorldClock
		if clock:
			clock.set_external_pace(false)
			clock.day_seconds = prior_day_seconds
			clock.paused = prior_paused
			if prior_external:
				clock.set_external_pace(true)


func _ready() -> void:
	var layer := CanvasLayer.new()
	layer.name = "ContainerWaterHud"
	add_child(layer)

	hud_panel = PanelContainer.new()
	hud_panel.name = "HudPanel"
	var panel_style := StyleBoxFlat.new()
	panel_style.bg_color = Color(0.05, 0.08, 0.11, 0.68)
	panel_style.border_color = Color(0.32, 0.54, 0.66, 0.36)
	panel_style.set_border_width_all(1)
	panel_style.set_corner_radius_all(8)
	panel_style.content_margin_left = 14.0
	panel_style.content_margin_right = 14.0
	panel_style.content_margin_top = 10.0
	panel_style.content_margin_bottom = 10.0
	hud_panel.add_theme_stylebox_override("panel", panel_style)
	hud_panel.position = Vector2(18.0, 148.0)
	hud_panel.mouse_filter = Control.MOUSE_FILTER_IGNORE
	layer.add_child(hud_panel)

	hud_label = Label.new()
	hud_label.name = "HudLabel"
	var font := load("res://art/hud_font.tres") as Font
	if font:
		hud_label.add_theme_font_override("font", font)
	hud_label.add_theme_font_size_override("font_size", 14)
	hud_label.add_theme_constant_override("line_spacing", 3)
	hud_label.add_theme_color_override("font_color", Color(0.93, 0.97, 1.0, 1.0))
	hud_label.add_theme_color_override("font_outline_color", Color(0.0, 0.0, 0.0, 0.78))
	hud_label.add_theme_constant_override("outline_size", 3)
	hud_label.mouse_filter = Control.MOUSE_FILTER_IGNORE
	hud_panel.add_child(hud_label)
	hud_label.text = "正在载入 6068-1 实岛地形与纯容器液态水网络…"

	var world := get_node("../World") as World
	if not world.is_loaded():
		await world.rebuilt

	var water_host := get_node("../ContainerWaterHost") as ContainerWaterHost
	water_host.bind_world(world)
	if not water_host.load_island_package(package_dir, 1, live_port):
		load_failed = true
		last_action_msg = "纯容器水系加载失败: " + water_host.get_last_error()
		hud_label.text = last_action_msg
		push_error(last_action_msg)
		return

	var stats := water_host.get_stats()
	var main_station := {
		"name": "主河代表测站",
		"x": float(stats.get("sample_station_x", 0.0)),
		"z": float(stats.get("sample_station_z", 0.0)),
		"standing_offset_m": [-6.0, -8.0],
	}
	stations.insert(0, main_station)
	if stations.size() > 9:
		stations.resize(9)

	while not get_parent().can_process():
		await get_tree().process_frame

	visit_station(0)

	var clock := get_node_or_null("/root/GameClock") as WorldClock
	last_clock_day = clock.get_calendar_day() if clock else 0.0
	host_ready = true
	last_action_msg = "6068-1 纯容器水系已就绪（零旧水隔离开启）"
	_update_hud()


func _process(delta: float) -> void:
	if not host_ready or load_failed:
		return
	var water_host := get_node_or_null("../ContainerWaterHost") as ContainerWaterHost
	if water_host == null:
		return

	var clock := get_node_or_null("/root/GameClock") as WorldClock
	if auto_step and clock != null and not get_tree().paused:
		sim_accum_s += delta
		if sim_accum_s >= 0.05:
			sim_accum_s = 0.0
			var now_day := clock.get_calendar_day()
			var dt_s := (now_day - last_clock_day) * 86400.0
			last_clock_day = now_day
			if dt_s > 1e-4:
				if not water_host.step_simulation(minf(dt_s, 3600.0)):
					last_action_msg = "步进警告: " + water_host.get_last_error()
	elif clock != null:
		sim_accum_s = 0.0
		last_clock_day = clock.get_calendar_day()

	hud_accum_s += delta
	if hud_accum_s >= 0.30:
		hud_accum_s = 0.0
		_update_hud()


func _current_probe_xz() -> Vector2:
	if current_station_idx >= 0 and current_station_idx < stations.size():
		var st: Dictionary = stations[current_station_idx]
		return Vector2(float(st.get("x", 0.0)), float(st.get("z", 0.0)))
	var player := get_parent().get_node_or_null("Player") as Node3D
	if player:
		return Vector2(player.global_position.x, player.global_position.z)
	return Vector2.ZERO


func _player_or_station_xz() -> Vector2:
	var player := get_parent().get_node_or_null("Player") as Node3D
	if player and player.global_position.is_finite() and player.global_position.length_squared() > 1.0:
		return Vector2(player.global_position.x, player.global_position.z)
	return _current_probe_xz()


func _station_shortcuts_text() -> String:
	var parts := PackedStringArray()
	for i in stations.size():
		parts.append("Alt+%d %s" % [i + 1, str(stations[i].get("name", "站%d" % (i + 1)))])
	return "  ".join(parts)


func _update_hud() -> void:
	if hud_label == null:
		return
	var water_host := get_node_or_null("../ContainerWaterHost") as ContainerWaterHost
	if water_host == null:
		return
	var st := water_host.get_stats()
	var probe := _current_probe_xz()
	var wq := water_host.query_water_at(probe.x, probe.y)

	var st_name := "自由漫游"
	if current_station_idx >= 0 and current_station_idx < stations.size():
		st_name = str(stations[current_station_idx].get("name", st_name))

	var live_str := "未开启"
	if bool(st.get("live_running", false)):
		live_str = "http://127.0.0.1:%d （只读监听中）" % int(st.get("live_port", 0))

	var water_desc := "干地"
	if bool(wq.get("has_water", false)):
		water_desc = "水深 %.3f m · 水位 %.2f m · 流速 %.2f m/s · 水力 %.2f kW" % [
			float(wq.get("water_depth_m", 0.0)),
			float(wq.get("water_surface_y_m", 0.0)),
			float(wq.get("flow_speed_mps", 0.0)),
			float(wq.get("available_stream_power_kw", 0.0)),
		]

	var lines := PackedStringArray()
	lines.append("【6068-1 纯容器液态水样板】 站点：%s (X %.1f, Z %.1f)  |  观察口：%s" % [
		st_name, probe.x, probe.y, live_str
	])
	lines.append("模拟 %.1f s  |  总蓄水 %.1f m³（容器 %.1f + 瀑布在途 %.1f）  |  外排 %.1f m³  |  守恒残差 %.6f m³" % [
		float(st.get("sim_time_s", 0.0)),
		float(st.get("total_volume_m3", 0.0)),
		float(st.get("containers_volume_m3", 0.0)),
		float(st.get("inflight_volume_m3", 0.0)),
		float(st.get("total_export_m3", 0.0)),
		float(st.get("mass_residual_m3", 0.0)),
	])
	lines.append("容器 %d（活跃 %d / 休眠 %d）  |  实体 %d（河段 %d · 湖 %d · 渠 %d · 坝 %d · 桶 %d）  |  网格顶点 水面 %d / 瀑布 %d / 水工 %d" % [
		int(st.get("container_count", 0)),
		int(st.get("active_containers", 0)),
		int(st.get("dormant_containers", 0)),
		int(st.get("entity_count", 0)),
		int(st.get("river_segment_count", 0)),
		int(st.get("lake_count", 0)),
		int(st.get("canal_count", 0)),
		int(st.get("dam_count", 0)),
		int(st.get("barrel_count", 0)),
		int(st.get("surface_vertex_count", 0)),
		int(st.get("waterfall_vertex_count", 0)),
		int(st.get("structure_vertex_count", 0)),
	])
	lines.append("测点水情：%s  |  操作：%s" % [water_desc, last_action_msg])
	lines.append("热键：F5 挖渠  F6 筑土坝  F7 放接水桶  Shift+F7 倒水桶  F8 存盘  Shift+F8 读盘  M 地图")
	lines.append("跳站：" + _station_shortcuts_text())
	hud_label.text = "\n".join(lines)


func visit_station(index: int) -> bool:
	if index < 0 or index >= stations.size():
		return false
	var p: Dictionary = stations[index]
	var offset: Array = p.get("standing_offset_m", [0.0, 0.0])
	var ox := float(offset[0]) if offset.size() >= 1 else 0.0
	var oz := float(offset[1]) if offset.size() >= 2 else 0.0
	var main := get_parent() as Expedition
	var ok := true
	if main:
		ok = main.teleport_to(Vector3(float(p["x"]) + ox, 0.0, float(p["z"]) + oz))
		if ok and p.has("bank_camera") and p["bank_camera"] is Dictionary:
			var player := main.get_node_or_null("Player") as Player
			var cam: Dictionary = p["bank_camera"]
			if player and cam.get("eye") is Array and cam.get("target") is Array:
				var eye: Array = cam["eye"]
				var target: Array = cam["target"]
				if eye.size() == 3 and target.size() == 3:
					var along := Vector2(float(eye[0]) - float(target[0]), float(eye[2]) - float(target[2]))
					player.set_look_yaw(atan2(along.x, along.y))
					player.set_look_pitch(atan2(float(target[1]) - float(eye[1]), along.length()))
					player.reset_view_history()
	current_station_idx = index
	last_action_msg = "已跳至站点 #%d %s" % [index + 1, str(p.get("name", ""))]
	_update_hud()
	return ok


func request_station(index: int) -> void:
	if index < 0 or index >= stations.size():
		return
	var p: Dictionary = stations[index]
	var offset: Array = p.get("standing_offset_m", [0.0, 0.0])
	var point := Vector3(
		float(p["x"]) + (float(offset[0]) if offset.size() >= 1 else 0.0),
		0.0,
		float(p["z"]) + (float(offset[1]) if offset.size() >= 2 else 0.0)
	)
	var world := get_node("../World") as World
	while not world.prefetch_landing(point):
		await get_tree().process_frame
	visit_station(index)


func _select_canal_anchor(water_host: ContainerWaterHost) -> Dictionary:
	var station_xz := _current_probe_xz()
	var player := get_parent().get_node_or_null("Player") as Player
	var world := get_node_or_null("../World") as World

	if player and player.global_position.is_finite() and player.global_position.length_squared() > 1.0:
		var pxz := Vector2(player.global_position.x, player.global_position.z)
		var near_p := water_host.find_nearest_channel(pxz.x, pxz.y, 4096.0)
		if bool(near_p.get("found", false)):
			var dist_m := float(near_p.get("distance_m", 1e9))
			var water_y := float(near_p.get("water_surface_y_m", player.global_position.y))
			var ground_y := water_y
			if world and world.is_loaded():
				var gy := world.get_surface_height(pxz.x, pxz.y)
				if is_finite(gy):
					ground_y = gy
			var fly_h := absf(player.global_position.y - maxf(water_y, ground_y))
			# 若玩家在河岸附近且未高空飞行，优先从玩家旁最近河岸起挖；否则回退至当前测站河岸
			if dist_m <= 160.0 and fly_h <= 32.0:
				return {"anchor": pxz, "near": near_p, "use_player_yaw": true}

	var near_st := water_host.find_nearest_channel(station_xz.x, station_xz.y, 4096.0)
	if bool(near_st.get("found", false)):
		return {"anchor": station_xz, "near": near_st, "use_player_yaw": false}

	var st := water_host.get_stats()
	var fallback_xz := Vector2(float(st.get("sample_station_x", station_xz.x)), float(st.get("sample_station_z", station_xz.y)))
	return {
		"anchor": fallback_xz,
		"near": water_host.find_nearest_channel(fallback_xz.x, fallback_xz.y, 32768.0),
		"use_player_yaw": false,
	}


func action_dig_canal() -> Dictionary:
	var water_host := get_node("../ContainerWaterHost") as ContainerWaterHost
	var ctx := _select_canal_anchor(water_host)
	var anchor: Vector2 = ctx["anchor"]
	var near: Dictionary = ctx["near"]
	var use_player_yaw := bool(ctx.get("use_player_yaw", false))

	var chan_pos := anchor
	var chan_width := 6.0
	if bool(near.get("found", false)):
		chan_pos = Vector2(float(near.get("channel_x_m", anchor.x)), float(near.get("channel_z_m", anchor.y)))
		chan_width = maxf(1.6, float(near.get("width_m", 6.0)))

	# 计算优先参考外伸角：优先贴近玩家朝向/站立岸侧，回退至河道法向
	var pref_dir := anchor - chan_pos
	if use_player_yaw:
		var player := get_parent().get_node_or_null("Player") as Player
		if player and player.get_camera():
			var cam_fwd3 := -player.get_camera().global_transform.basis.z
			var cam_fwd2 := Vector2(cam_fwd3.x, cam_fwd3.z)
			if cam_fwd2.length() > 0.1:
				cam_fwd2 = cam_fwd2.normalized()
				if pref_dir.length() > 1.5:
					var bank_dir := pref_dir.normalized()
					pref_dir = (bank_dir * 0.65 + cam_fwd2 * 0.35) if bank_dir.dot(cam_fwd2) >= -0.25 else bank_dir
				else:
					pref_dir = cam_fwd2
	if pref_dir.length() < 0.25:
		var wq := water_host.query_water_at(chan_pos.x, chan_pos.y)
		pref_dir = Vector2(-float(wq.get("flow_dir_z", 0.0)), float(wq.get("flow_dir_x", 1.0)))
		if pref_dir.length() < 0.1:
			pref_dir = Vector2(1.0, 0.0)
	pref_dir = pref_dir.normalized()
	var base_angle := atan2(pref_dir.y, pref_dir.x)

	var canal_len := 24.0
	var canal_width := 2.5
	var best_choice := {}
	var fallback_reject := "未找到满足引水高程的有效路线"

	# 评估 8 个候选外伸方向（间隔 45°），选出 valid && will_receive_water_immediately 且地形最平缓/挖方最小的路线
	for k in range(8):
		var ang := base_angle + float(k) * (PI * 0.25)
		var dir := Vector2(cos(ang), sin(ang))

		# 从河心向外探测湿岸线交界点，确保渠口衔接水边且渠身伸入干岸陆地
		var max_march := clampf(chan_width * 0.85 + 6.0, 5.0, 32.0)
		var start_offset := clampf(chan_width * 0.45, 1.5, 10.0)
		var found_shore := false
		var d_probe := 1.5
		while d_probe <= max_march:
			var wq_p := water_host.query_water_at(chan_pos.x + dir.x * d_probe, chan_pos.y + dir.y * d_probe)
			if not bool(wq_p.get("has_water", false)):
				start_offset = maxf(1.5, d_probe - 0.5)
				found_shore = true
				break
			d_probe += 1.0

		var x0 := chan_pos.x + dir.x * start_offset
		var z0 := chan_pos.y + dir.y * start_offset
		var x1 := x0 + dir.x * canal_len
		var z1 := z0 + dir.y * canal_len

		var wq_mid := water_host.query_water_at(x0 + dir.x * (canal_len * 0.5), z0 + dir.y * (canal_len * 0.5))
		var wq_end := water_host.query_water_at(x1, z1)
		var dry_route := found_shore and (not bool(wq_mid.get("has_water", false))) and (not bool(wq_end.get("has_water", false)))

		var probe := water_host.preview_dig_canal(x0, z0, x1, z1, canal_width, 2.0)
		if not bool(probe.get("valid", false)):
			fallback_reject = str(probe.get("reject_reason", fallback_reject))
			continue

		var min_g := float(probe.get("min_ground_y_m", 0.0))
		var max_g := float(probe.get("max_ground_y_m", 0.0))
		var src_head := float(probe.get("source_head_m", 0.0))

		# 优先保证渠底 <= 水源水位 - 0.85m；若沿线地面高出水面 <= 5.5m 则自适应加深确保全渠贯通
		var need_bed_depth := (min_g - src_head) + 0.90
		var cand_depth := clampf(maxf(2.0, need_bed_depth), 2.0, 7.0)
		if (max_g - src_head) <= 5.5:
			var auto_depth := clampf((max_g - src_head) + 1.1, 2.0, 7.0)
			cand_depth = clampf(maxf(cand_depth, auto_depth), 2.0, 7.0)

		var preview := water_host.preview_dig_canal(x0, z0, x1, z1, canal_width, cand_depth)
		if not bool(preview.get("valid", false)):
			fallback_reject = str(preview.get("reject_reason", fallback_reject))
			continue

		if not bool(preview.get("will_receive_water_immediately", false)):
			var retry_depth := clampf(maxf((min_g - src_head) + 1.45, cand_depth + 0.8), 2.0, 7.0)
			if retry_depth > cand_depth + 0.05:
				var p_retry := water_host.preview_dig_canal(x0, z0, x1, z1, canal_width, retry_depth)
				if bool(p_retry.get("valid", false)) and bool(p_retry.get("will_receive_water_immediately", false)):
					cand_depth = retry_depth
					preview = p_retry

		var immediate := bool(preview.get("will_receive_water_immediately", false))
		var bed_y := float(preview.get("bed_y_m", min_g - cand_depth))
		var within_earth_limit := (max_g - bed_y) <= 8.0
		var excav_vol := float(preview.get("excavated_volume_m3", 0.0))
		var ang_diff := absf(wrapf(ang - base_angle, -PI, PI))

		# 分级择优：1) 立即来水 + 干岸外伸 + 压槽不触顶；2) 立即来水 + 干岸外伸；3) 立即来水；4) 仅合法保底
		var tier := 4
		if immediate and dry_route and within_earth_limit:
			tier = 1
		elif immediate and dry_route:
			tier = 2
		elif immediate:
			tier = 3

		var score := excav_vol + 22.0 * maxf(0.0, max_g - src_head) + 7.5 * ang_diff
		if best_choice.is_empty() or tier < int(best_choice["tier"]) or (
			tier == int(best_choice["tier"]) and score < float(best_choice["score"])
		):
			best_choice = {
				"tier": tier,
				"score": score,
				"x0": x0,
				"z0": z0,
				"x1": x1,
				"z1": z1,
				"width_m": canal_width,
				"depth_m": cand_depth,
				"preview": preview,
			}

	if best_choice.is_empty():
		last_action_msg = "挖渠预览拒绝: " + fallback_reject
		_update_hud()
		return {"ok": false, "error": last_action_msg}

	var bx0 := float(best_choice["x0"])
	var bz0 := float(best_choice["z0"])
	var bx1 := float(best_choice["x1"])
	var bz1 := float(best_choice["z1"])
	var bw := float(best_choice["width_m"])
	var bd := float(best_choice["depth_m"])
	var bprev: Dictionary = best_choice["preview"]
	var immediate_inflow := bool(bprev.get("will_receive_water_immediately", false))
	var actual_len := float(bprev.get("length_m", canal_len))

	var res := water_host.dig_canal(bx0, bz0, bx1, bz1, bw, bd)
	if bool(res.get("ok", false)):
		var eid := int(res.get("entity_id", 0))
		var inflow_str := "立即来水" if immediate_inflow else "待涨水进流"
		last_action_msg = "F5 已开挖引水渠 #%d（长 %.1f m · 深 %.2f m · %s）" % [
			eid, actual_len, bd, inflow_str
		]
		res["x0_m"] = bx0
		res["z0_m"] = bz0
		res["x1_m"] = bx1
		res["z1_m"] = bz1
		res["width_m"] = bw
		res["depth_m"] = bd
		res["length_m"] = actual_len
		res["bed_y_m"] = float(bprev.get("bed_y_m", 0.0))
		res["source_head_m"] = float(bprev.get("source_head_m", 0.0))
		res["will_receive_water_immediately"] = immediate_inflow
		last_canal_info = res.duplicate(true)
	else:
		last_action_msg = "F5 挖渠失败: " + str(res.get("error", ""))
	_update_hud()
	return res


func action_place_dam() -> Dictionary:
	var water_host := get_node("../ContainerWaterHost") as ContainerWaterHost
	var anchor := _current_probe_xz()
	var res := water_host.place_earth_dam(anchor.x, anchor.y, 1.8)
	if bool(res.get("ok", false)):
		last_action_msg = "F6 已筑造可冲刷夯土坝（实体 #%d，抬高 1.8 m）" % int(res.get("entity_id", 0))
	else:
		last_action_msg = "F6 筑坝失败: " + str(res.get("error", ""))
	_update_hud()
	return res


func action_place_barrel() -> Dictionary:
	var water_host := get_node("../ContainerWaterHost") as ContainerWaterHost
	var anchor := _player_or_station_xz()
	var res := water_host.place_water_barrel(anchor.x + 1.5, anchor.y + 1.5, NAN)
	if bool(res.get("ok", false)):
		last_barrel_id = int(res.get("entity_id", 0))
		last_action_msg = "F7 已放置露天接雨木桶（实体 #%d）" % last_barrel_id
	else:
		last_action_msg = "F7 放木桶失败: " + str(res.get("error", ""))
	_update_hud()
	return res


func action_tip_barrel() -> Dictionary:
	var water_host := get_node("../ContainerWaterHost") as ContainerWaterHost
	if last_barrel_id <= 0:
		last_action_msg = "Shift+F7 尚无可倾倒的接雨木桶，请先按 F7 放置"
		_update_hud()
		return {"ok": false, "error": last_action_msg}
	var res := water_host.tip_water_barrel(last_barrel_id)
	if bool(res.get("ok", false)):
		last_action_msg = "Shift+F7 已倾倒木桶 #%d（转移 %.4f m³）" % [
			last_barrel_id, float(res.get("transferred_m3", 0.0))
		]
	else:
		last_action_msg = "Shift+F7 倾倒失败: " + str(res.get("error", ""))
	_update_hud()
	return res


func action_save_snapshot(save_dir: String = DEFAULT_SAVE_DIR) -> bool:
	var water_host := get_node("../ContainerWaterHost") as ContainerWaterHost
	var ok := water_host.save_world_snapshot(save_dir)
	if ok:
		last_action_msg = "F8 已原子保存快照至 " + save_dir
	else:
		last_action_msg = "F8 存档失败: " + water_host.get_last_error()
	_update_hud()
	return ok


func action_load_snapshot(save_dir: String = DEFAULT_SAVE_DIR) -> bool:
	var water_host := get_node("../ContainerWaterHost") as ContainerWaterHost
	var ok := water_host.load_world_snapshot(save_dir)
	if ok:
		last_action_msg = "Shift+F8 已从快照原子恢复 " + save_dir
	else:
		last_action_msg = "Shift+F8 读档失败: " + water_host.get_last_error()
	_update_hud()
	return ok


func _input(event: InputEvent) -> void:
	if not host_ready or not (event is InputEventKey):
		return
	var key := event as InputEventKey
	if not key.pressed or key.echo:
		return
	if key.alt_pressed:
		if key.keycode >= KEY_1 and key.keycode < KEY_1 + stations.size():
			request_station(key.keycode - KEY_1)
			get_viewport().set_input_as_handled()
			return
	match key.keycode:
		KEY_F5:
			action_dig_canal()
			get_viewport().set_input_as_handled()
		KEY_F6:
			action_place_dam()
			get_viewport().set_input_as_handled()
		KEY_F7:
			if key.shift_pressed:
				action_tip_barrel()
			else:
				action_place_barrel()
			get_viewport().set_input_as_handled()
		KEY_F8:
			if key.shift_pressed:
				action_load_snapshot()
			else:
				action_save_snapshot()
			get_viewport().set_input_as_handled()
