extends Node
## 6068-1 纯容器液态水驱动 2m 流式水面样板控制器：
## 1. 在 _enter_tree 开启 GroupWorld.external_water_driven = true（禁用旧 SWE/旧日历自动求解，保留 512m 分块 2m 连续水面 + 光学瀑布）；
## 2. 在 _ready 绑定 World 并加载 6068-1 四件套至 ContainerWaterHost，将首帧水情推入 World 并开启本机只读 HTTP 观察口；
## 3. 提供实时紧凑中文 HUD（H 键一键显隐）与 Stage B 交互热键（F5 低缓河岸挖渠 / F6 筑坝 / F7 放桶 / Shift+F7 倒桶 / F8 存盘 / Shift+F8 读盘 / Alt+1..9 跳站）。

const HYDRO2_REL := "../build/island-body-6068-hydro2/game/groups/6068"
const P1_ALL_REL := "../build/p1-review-20261224/all"
const FALLBACK_GROUP := "res://planet/terrain-sample-v3/groups/6068"
const DEFAULT_STATIONS_JSON := "res://terrain_review/terrain_sample_points.json"
const DEFAULT_SAVE_DIR := "user://container_water_6068_snapshot"
const MAX_GENTLE_CANAL_CUT_M := 4.5
const GENTLE_BANK_SEARCH_RADIUS_M := 60.0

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
	world.suppress_legacy_water = false
	world.external_water_driven = true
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
	panel_style.bg_color = Color(0.04, 0.07, 0.10, 0.64)
	panel_style.border_color = Color(0.30, 0.52, 0.64, 0.34)
	panel_style.set_border_width_all(1)
	panel_style.set_corner_radius_all(6)
	panel_style.content_margin_left = 12.0
	panel_style.content_margin_right = 12.0
	panel_style.content_margin_top = 8.0
	panel_style.content_margin_bottom = 8.0
	hud_panel.add_theme_stylebox_override("panel", panel_style)
	hud_panel.position = Vector2(14.0, 128.0)
	hud_panel.mouse_filter = Control.MOUSE_FILTER_IGNORE
	layer.add_child(hud_panel)

	hud_label = Label.new()
	hud_label.name = "HudLabel"
	var font := load("res://art/hud_font.tres") as Font
	if font:
		hud_label.add_theme_font_override("font", font)
	hud_label.add_theme_font_size_override("font_size", 13)
	hud_label.add_theme_constant_override("line_spacing", 2)
	hud_label.add_theme_color_override("font_color", Color(0.93, 0.97, 1.0, 1.0))
	hud_label.add_theme_color_override("font_outline_color", Color(0.0, 0.0, 0.0, 0.78))
	hud_label.add_theme_constant_override("outline_size", 2)
	hud_label.mouse_filter = Control.MOUSE_FILTER_IGNORE
	hud_panel.add_child(hud_label)
	hud_label.text = "正在载入 6068-1 实岛地形与纯容器 2m 流式水系…"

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
	last_action_msg = "6068-1 纯容器水系已就绪（2m 流式水面 + 光学瀑布驱动）"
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
	var world := get_node_or_null("../World") as World
	var st := water_host.get_stats()
	var probe := _current_probe_xz()
	var wq := water_host.query_water_at(probe.x, probe.y)

	var st_name := "自由漫游"
	if current_station_idx >= 0 and current_station_idx < stations.size():
		st_name = str(stations[current_station_idx].get("name", st_name))

	var live_str := "未开启"
	if bool(st.get("live_running", false)):
		live_str = "127.0.0.1:%d" % int(st.get("live_port", 0))

	var water_desc := "干地"
	if bool(wq.get("has_water", false)):
		water_desc = "深 %.2f m · 水位 %.2f m · 流速 %.2f m/s · 水力 %.2f kW" % [
			float(wq.get("water_depth_m", 0.0)),
			float(wq.get("water_surface_y_m", 0.0)),
			float(wq.get("flow_speed_mps", 0.0)),
			float(wq.get("available_stream_power_kw", 0.0)),
		]

	var river_chunks := world.get_river_chunk_count() if world != null else 0
	var lines := PackedStringArray()
	lines.append("【6068-1 容器液态水 × 2m 流式表现】 %s (%.0f, %.0f) | 观察口 %s" % [
		st_name, probe.x, probe.y, live_str
	])
	lines.append("模拟 %.1f s | 总蓄水 %.1f m³（容器 %.1f + 瀑布 %.1f） | 外排 %.1f m³ | 残差 %.6f m³" % [
		float(st.get("sim_time_s", 0.0)),
		float(st.get("total_volume_m3", 0.0)),
		float(st.get("containers_volume_m3", 0.0)),
		float(st.get("inflight_volume_m3", 0.0)),
		float(st.get("total_export_m3", 0.0)),
		float(st.get("mass_residual_m3", 0.0)),
	])
	lines.append("容器 %d（活 %d / 眠 %d） | 实体 %d（河 %d·湖 %d·渠 %d·坝 %d·桶 %d） | 2m 水块 %d（发布 %d） | 叠加顶点 渠 %d / 水工 %d" % [
		int(st.get("container_count", 0)),
		int(st.get("active_containers", 0)),
		int(st.get("dormant_containers", 0)),
		int(st.get("entity_count", 0)),
		int(st.get("river_segment_count", 0)),
		int(st.get("lake_count", 0)),
		int(st.get("canal_count", 0)),
		int(st.get("dam_count", 0)),
		int(st.get("barrel_count", 0)),
		river_chunks,
		int(st.get("external_water_publishes", 0)),
		int(st.get("canal_vertex_count", 0)),
		int(st.get("structure_vertex_count", 0)),
	])
	lines.append("测点：%s | 操作：%s" % [water_desc, last_action_msg])
	lines.append("热键：H 显隐面板  F5 挖渠  F6 筑土坝  F7 放桶  Shift+F7 倒桶  F8 存盘  Shift+F8 读盘  M 地图")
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


func find_gentle_canal_near(
	water_host: ContainerWaterHost,
	anchor: Vector2,
	pref_dir_hint: Vector2 = Vector2.ZERO,
	search_radius_m: float = GENTLE_BANK_SEARCH_RADIUS_M
) -> Dictionary:
	var near0 := water_host.find_nearest_channel(anchor.x, anchor.y, search_radius_m + 32.0)
	if not bool(near0.get("found", false)):
		return {}

	var chan0 := Vector2(float(near0.get("channel_x_m", anchor.x)), float(near0.get("channel_z_m", anchor.y)))
	var wq0 := water_host.query_water_at(chan0.x, chan0.y)
	var flow0 := Vector2(float(wq0.get("flow_dir_x", 1.0)), float(wq0.get("flow_dir_z", 0.0)))
	if flow0.length() < 0.1:
		flow0 = Vector2(1.0, 0.0)
	flow0 = flow0.normalized()

	var pref_dir := pref_dir_hint
	if pref_dir.length() < 0.1:
		pref_dir = anchor - chan0
	if pref_dir.length() < 0.1:
		pref_dir = Vector2(-flow0.y, flow0.x)
	pref_dir = pref_dir.normalized()
	var base_angle := atan2(pref_dir.y, pref_dir.x)

	var probes: Array[Vector2] = [anchor, chan0]
	for s_off in [-14.0, 14.0, -28.0, 28.0, -42.0, 42.0, -56.0, 56.0]:
		probes.append(chan0 + flow0 * float(s_off))
	for ai in range(8):
		var a_rad := float(ai) * (PI * 0.25)
		probes.append(anchor + Vector2(cos(a_rad), sin(a_rad)) * minf(36.0, search_radius_m * 0.65))

	var visited_sites := {}
	var best_choice := {}
	var canal_width := 2.4

	for p_probe in probes:
		var hit := water_host.find_nearest_channel(p_probe.x, p_probe.y, search_radius_m + 24.0)
		if not bool(hit.get("found", false)):
			continue
		var c_pos := Vector2(float(hit.get("channel_x_m", p_probe.x)), float(hit.get("channel_z_m", p_probe.y)))
		var c_width := maxf(1.6, float(hit.get("width_m", 6.0)))
		var is_lake := bool(hit.get("is_lake", false))
		if c_pos.distance_to(anchor) > search_radius_m + minf(24.0, c_width * 0.5) + 8.0:
			continue

		var site_key := "%d_%d" % [roundi(c_pos.x / 6.0), roundi(c_pos.y / 6.0)]
		if visited_sites.has(site_key):
			continue
		visited_sites[site_key] = true

		var candidate_dirs: Array[Vector2] = []
		if is_lake:
			var out_base := p_probe - c_pos
			if out_base.length() < 0.2:
				out_base = anchor - c_pos
			if out_base.length() < 0.2:
				out_base = pref_dir
			out_base = out_base.normalized()
			for k in range(8):
				candidate_dirs.append(out_base.rotated(float(k) * (PI * 0.25)))
		else:
			var wq_c := water_host.query_water_at(c_pos.x, c_pos.y)
			var ft := Vector2(float(wq_c.get("flow_dir_x", flow0.x)), float(wq_c.get("flow_dir_z", flow0.y)))
			if ft.length() < 0.1:
				ft = flow0
			ft = ft.normalized()
			var n_left := Vector2(-ft.y, ft.x)
			var n_right := -n_left
			for base_n in [n_left, n_right]:
				var bn: Vector2 = base_n
				candidate_dirs.append(bn)
				candidate_dirs.append(bn.rotated(0.48))
				candidate_dirs.append(bn.rotated(-0.48))

		for dir in candidate_dirs:
			var max_march := clampf(c_width * 0.90 + 14.0, 8.0, 44.0)
			var found_shore := false
			var saw_water := bool(water_host.query_water_at(c_pos.x, c_pos.y).get("has_water", false))
			var start_offset := 1.5
			var d_probe := 1.0
			while d_probe <= max_march:
				var has_w := bool(water_host.query_water_at(
					c_pos.x + dir.x * d_probe,
					c_pos.y + dir.y * d_probe
				).get("has_water", false))
				if has_w:
					saw_water = true
				elif saw_water:
					start_offset = maxf(1.2, d_probe - 0.5)
					found_shore = true
					break
				d_probe += 1.0

			if not found_shore:
				continue

			var mouth := c_pos + dir * start_offset
			var anchor_dist := mouth.distance_to(anchor)
			if anchor_dist > search_radius_m:
				continue

			for canal_len in [20.0, 15.0]:
				var clen := float(canal_len)
				var tail := mouth + dir * clen
				var mid := mouth + dir * (clen * 0.5)
				if bool(water_host.query_water_at(mid.x, mid.y).get("has_water", false)):
					continue
				if bool(water_host.query_water_at(tail.x, tail.y).get("has_water", false)):
					continue

				var probe := water_host.preview_dig_canal(mouth.x, mouth.y, tail.x, tail.y, canal_width, 1.2)
				if not bool(probe.get("valid", false)):
					continue
				if float(probe.get("source_distance_m", 1e9)) > 26.0:
					continue

				var min_g := float(probe.get("min_ground_y_m", 0.0))
				var max_g := float(probe.get("max_ground_y_m", 0.0))
				var src_head := float(probe.get("source_head_m", 0.0))
				if (max_g - src_head) > MAX_GENTLE_CANAL_CUT_M - 0.35:
					continue

				# 目标渠底低于水源水位约 0.65m（浅而自然且立即进水）；接近 4.5m 上界时收浅至 0.42m
				var cand_depth := clampf((min_g - src_head) + 0.65, 0.75, 3.8)
				if (max_g - (min_g - cand_depth)) > MAX_GENTLE_CANAL_CUT_M:
					cand_depth = clampf((min_g - src_head) + 0.42, 0.60, 3.8)

				var preview := water_host.preview_dig_canal(mouth.x, mouth.y, tail.x, tail.y, canal_width, cand_depth)
				if not bool(preview.get("valid", false)):
					continue
				if not bool(preview.get("will_receive_water_immediately", false)):
					continue

				var bed_y := float(preview.get("bed_y_m", min_g - cand_depth))
				var max_cut_m := float(preview.get("max_ground_y_m", max_g)) - bed_y
				if max_cut_m > MAX_GENTLE_CANAL_CUT_M:
					continue

				var excav_vol := float(preview.get("excavated_volume_m3", 0.0))
				var ang := atan2(dir.y, dir.x)
				var ang_diff := absf(wrapf(ang - base_angle, -PI, PI))
				var len_penalty := 0.0 if clen >= 19.0 else 3.5
				var score := max_cut_m * 18.0 + anchor_dist * 0.45 + excav_vol * 0.14 + ang_diff * 4.0 + len_penalty

				if best_choice.is_empty() or score < float(best_choice["score"]):
					best_choice = {
						"score": score,
						"x0": mouth.x,
						"z0": mouth.y,
						"x1": tail.x,
						"z1": tail.y,
						"width_m": canal_width,
						"depth_m": cand_depth,
						"max_cut_m": max_cut_m,
						"preview": preview,
					}

	return best_choice


func action_dig_canal() -> Dictionary:
	var water_host := get_node("../ContainerWaterHost") as ContainerWaterHost
	var ctx := _select_canal_anchor(water_host)
	var anchor: Vector2 = ctx["anchor"]
	var near: Dictionary = ctx["near"]
	var use_player_yaw := bool(ctx.get("use_player_yaw", false))

	var chan_pos := anchor
	if bool(near.get("found", false)):
		chan_pos = Vector2(float(near.get("channel_x_m", anchor.x)), float(near.get("channel_z_m", anchor.y)))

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

	var best_choice := find_gentle_canal_near(water_host, anchor, pref_dir, GENTLE_BANK_SEARCH_RADIUS_M)
	if best_choice.is_empty():
		last_action_msg = "F5 当前河岸过陡过高（>4.5m），请移至低缓河岸再按 F5"
		_update_hud()
		return {"ok": false, "steep_bank": true, "error": last_action_msg}

	var bx0 := float(best_choice["x0"])
	var bz0 := float(best_choice["z0"])
	var bx1 := float(best_choice["x1"])
	var bz1 := float(best_choice["z1"])
	var bw := float(best_choice["width_m"])
	var bd := float(best_choice["depth_m"])
	var max_cut := float(best_choice["max_cut_m"])
	var bprev: Dictionary = best_choice["preview"]
	var actual_len := float(bprev.get("length_m", 20.0))

	var res := water_host.dig_canal(bx0, bz0, bx1, bz1, bw, bd)
	if bool(res.get("ok", false)):
		var eid := int(res.get("entity_id", 0))
		last_action_msg = "F5 已开挖低缓引水渠 #%d（长 %.1f m · 挖深 %.2f m · 最大切高 %.2f m · 立即来水）" % [
			eid, actual_len, bd, max_cut
		]
		res["x0_m"] = bx0
		res["z0_m"] = bz0
		res["x1_m"] = bx1
		res["z1_m"] = bz1
		res["width_m"] = bw
		res["depth_m"] = bd
		res["max_cut_m"] = max_cut
		res["length_m"] = actual_len
		res["bed_y_m"] = float(bprev.get("bed_y_m", 0.0))
		res["source_head_m"] = float(bprev.get("source_head_m", 0.0))
		res["will_receive_water_immediately"] = true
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
		KEY_H:
			if not key.ctrl_pressed and not key.meta_pressed and get_viewport().gui_get_focus_owner() == null:
				if hud_panel != null:
					hud_panel.visible = not hud_panel.visible
				get_viewport().set_input_as_handled()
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
