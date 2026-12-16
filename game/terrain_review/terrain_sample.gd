extends Node

const GROUP := "res://planet/terrain-sample-v3/groups/6068"
const BODY3D_DEV_REL := "../build/island-body-6068/game/groups/6068"
const STATIONS := "res://terrain_review/terrain_sample_points.json"
var stations: Array
var caption: Label
var package_dir := GROUP
var started_usec: int
var paged_package := false
var dynamic_package := false
var prior_day_seconds := 0.0
var prior_paused := false


func resolve_default_package(args: PackedStringArray) -> String:
	for arg in args:
		if arg.begins_with("--terrain-package="):
			return arg.trim_prefix("--terrain-package=").simplify_path()
	for arg in args:
		if arg.begins_with("--reference=") or arg == "--live-walk":
			return GROUP
	if OS.has_feature("editor"):
		var dev_pkg := ProjectSettings.globalize_path("res://").path_join(BODY3D_DEV_REL).simplify_path()
		var survey: Dictionary = JSON.parse_string(FileAccess.get_file_as_string(STATIONS))
		if FileAccess.file_exists(dev_pkg.path_join("watershed/island-%d.zib" % int(survey.island))) and FileAccess.file_exists(dev_pkg.path_join("world.json")):
			return dev_pkg
	return GROUP


func _enter_tree() -> void:
	started_usec = Time.get_ticks_usec()
	package_dir = resolve_default_package(OS.get_cmdline_user_args())
	var survey: Dictionary = JSON.parse_string(FileAccess.get_file_as_string(STATIONS))
	stations = survey.points
	append_package_stations(survey)
	var group := get_node("../World") as World
	group.data_dir = package_dir
	if paged_package:
		group.async_load = true
	var provider := get_node("../GroupProvider") as GroupProvider
	provider.repo_dir = package_dir.get_base_dir()
	provider.world_dir = ""
	provider.prefetch = false
	var clock := get_node("/root/GameClock") as WorldClock
	var source: Dictionary = JSON.parse_string(FileAccess.get_file_as_string(package_dir.path_join("world.json")))
	var hydro: Dictionary = source.get("hydro", {})
	var opening := float(hydro.get("watershed_calendar_day", 85.3125))
	for id in hydro.get("island_body_islands", []):
		if int(id) == int(survey.island) and FileAccess.file_exists(package_dir.path_join("watershed/island-%d.hydro" % int(id))):
			dynamic_package = true
			break
	if dynamic_package:
		# Review 先于 World 进树。先确定物理日长，开局秒数才能和伴生档对齐。
		group.async_load = true
		prior_day_seconds = clock.day_seconds
		prior_paused = clock.paused
		clock.day_seconds = 86400.0
	clock.restart(fmod(opening, 1.0) * 24.0)
	clock.calendar_shift = floori(opening) - clock.calendar_start
	if dynamic_package:
		clock.set_external_pace(true)
		clock.set_target_rate(1.0)
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--body3d-verify=") and DisplayServer.get_name() == "headless":
			# 对照原生水账时按指定日期停钟。快速连续瞬移另测时保持开局走时。
			clock.paused = not (paged_package and OS.get_cmdline_user_args().has("--landings-only"))
			var verifier: Node = load("res://terrain_review/verify_body3d_headless.gd").new()
			verifier.report_path = arg.trim_prefix("--body3d-verify=")
			add_child(verifier)


func _exit_tree() -> void:
	if dynamic_package:
		var clock := get_node_or_null("/root/GameClock") as WorldClock
		if clock:
			clock.set_external_pace(false)
			clock.day_seconds = prior_day_seconds
			clock.paused = prior_paused


func append_package_stations(survey: Dictionary) -> void:
	var path := package_dir.path_join("terrain_review.json")
	if not FileAccess.file_exists(path):
		return
	var local: Variant = JSON.parse_string(FileAccess.get_file_as_string(path))
	var stamp: Dictionary = JSON.parse_string(FileAccess.get_file_as_string(package_dir.path_join("stamp.json")))
	if not local is Dictionary or local.get("node") != survey.node or local.get("island") != survey.island or local.get("island_sha1") != stamp.run.island_sha1 or not local.get("points") is Array:
		push_error("样板附加测点与群包不符")
		return
	var extra: Array = local.points
	var replace_value: Variant = local.get("replace_stations", false)
	if not replace_value is bool:
		push_error("样板测点替换标记不是布尔值")
		return
	var replace: bool = replace_value
	if extra.size() + (0 if replace else stations.size()) > 9 or (replace and extra.is_empty()):
		push_error("样板测点超出 Alt+1 至 Alt+9 的范围")
		return
	var revised: Variant = local.get("standing", [])
	if not revised is Array:
		push_error("样板落脚调整无效")
		return
	for entry in extra + revised:
		if not entry is Dictionary or not entry.get("name") is String or entry.name.is_empty():
			push_error("样板附加测点缺少名称")
			return
		for key in ["x", "z"]:
			if typeof(entry.get(key)) not in [TYPE_INT, TYPE_FLOAT] or not is_finite(float(entry[key])):
				push_error("样板测点缺少有效坐标或范围")
				return
		var offset: Variant = entry.get("standing_offset_m", [0.0, 0.0])
		if not offset is Array or offset.size() != 2:
			push_error("样板测点的范围或落脚位置无效")
			return
		for value in offset:
			if typeof(value) not in [TYPE_INT, TYPE_FLOAT] or not is_finite(float(value)):
				push_error("样板测点的落脚偏移无效")
				return
		if entry.has("bank_camera"):
			if not entry.bank_camera is Dictionary:
				push_error("样板岸边机位无效")
				return
			for key in ["eye", "target"]:
				var coords: Variant = entry.bank_camera.get(key)
				if not coords is Array or coords.size() != 3:
					push_error("样板岸边机位缺少坐标")
					return
				for value in coords:
					if typeof(value) not in [TYPE_INT, TYPE_FLOAT] or not is_finite(float(value)):
						push_error("样板岸边机位坐标无效")
						return
	for entry in extra:
		if typeof(entry.get("span_m")) not in [TYPE_INT,TYPE_FLOAT] or not is_finite(float(entry.span_m)) or entry.span_m <= 0.0:
			push_error("样板新测点缺少有效范围")
			return
	if replace:
		stations = extra.duplicate(true)
		paged_package = int(local.get("zib_version", 0)) == 5
		return
	var offsets := {}
	for update in revised:
		var index := -1
		for i in stations.size():
			var p: Dictionary = stations[i]
			if p.name == update.name and p.x == update.x and p.z == update.z:
				index = i
				break
		if index < 0 or offsets.has(index) or not update.has("standing_offset_m"):
			push_error("样板落脚调整与原测点不对应")
			return
		offsets[index] = update.standing_offset_m
	for index in offsets:
		stations[index]["standing_offset_m"] = offsets[index]
	stations.append_array(extra)


func _ready() -> void:
	var layer := CanvasLayer.new()
	add_child(layer)
	caption = Label.new()
	caption.add_theme_font_override("font", preload("res://art/hud_font.tres"))
	caption.position = Vector2(24, 106)
	caption.mouse_filter = Control.MOUSE_FILTER_IGNORE
	caption.add_theme_constant_override("outline_size", 4)
	layer.add_child(caption)
	var world := get_node("../World") as World
	if (paged_package or dynamic_package) and not world.is_loaded():
		caption.text = "正在载入岛体和当日水情…"
		await world.rebuilt
	if dynamic_package:
		var slot := ""
		if OS.get_cmdline_user_args().has("--hydro-steady"):
			world.set_dynamic_water_steady_cache(true)
		for arg in OS.get_cmdline_user_args():
			if arg.begins_with("--hydro-save="):
				slot = arg.trim_prefix("--hydro-save=")
		if not slot.is_empty():
			world.set_dynamic_water_slot(slot)
		if not slot.is_empty() and FileAccess.file_exists(slot):
			if not world.load_dynamic_water_file(slot,true):
				push_error("水情存档校验失败 " + str(world.get_dynamic_water_stats().storage_error))
				return
		elif not world.set_dynamic_water_center(stations[0].x, stations[0].z):
			push_error("无法启动样板的动态水区域")
			return
	while paged_package and not get_parent().can_process():
		await get_tree().process_frame
	caption.text = "地形验收 · 6068 岛 1    " + station_keys()


func station_keys() -> String:
	var names := PackedStringArray()
	if dynamic_package:
		names.append("F9 动态水工")
	for i in stations.size():
		names.append("Alt+%d %s" % [i+1, stations[i].name])
	names.append("M 地图")
	return "   ".join(names)


var request_serial := 0
var completed_request := 0
var last_visit_ms := 0.
var last_response_ms := 0.
var last_request_day := 0.


# 热键与无头漫游共用。预读期间继续正常走时和绘制，碰撞就绪才切玩家。
# 非交互的同步入口 visit_station 仍由全岛复查独立覆盖。
func request_station(index: int) -> void:
	if index < 0 or index >= stations.size():
		return
	request_serial += 1
	var serial := request_serial
	var start := Time.get_ticks_usec()
	last_request_day = (get_node("/root/GameClock") as WorldClock).get_calendar_day()
	if paged_package:
		var p: Dictionary = stations[index]
		var offset: Array = p.get("standing_offset_m", [0.0,0.0])
		var point := Vector3(p.x+offset[0],0.,p.z+offset[1])
		var world := get_node("../World") as World
		while not world.prefetch_landing(point):
			await get_tree().process_frame
			if serial != request_serial:
				return
	var commit := Time.get_ticks_usec()
	if not visit_station(index):
		push_error("落点不可用")
		return
	last_visit_ms = (Time.get_ticks_usec()-commit)*.001
	last_response_ms = (Time.get_ticks_usec()-start)*.001
	completed_request = serial


func visit_station(index: int) -> bool:
	if index < 0 or index >= stations.size():
		return false
	var p: Dictionary = stations[index]
	var offset: Array = p.get("standing_offset_m", [0.0, 0.0])
	var main := get_parent() as Expedition
	if not main.teleport_to(Vector3(p.x + offset[0], 0, p.z + offset[1])):
		return false
	var world := get_node("../World") as World
	if dynamic_package and not world.set_dynamic_water_center(p.x, p.z):
		return false
	var reading := world.get_river_at(p.x, p.z)
	if p.has("bank_camera"):
		var player := main.get_node("Player") as Player
		var eye: Array = p.bank_camera.eye
		var target: Array = p.bank_camera.target
		var along := Vector2(eye[0] - target[0], eye[2] - target[2])
		player.set_look_yaw(atan2(along.x, along.y))
		player.set_look_pitch(atan2(target[1] - eye[1], along.length()))
		# teleport_to 后还调整了站点视线，首帧也要使用最终的相机臂变换。
		player.reset_view_history()
	var depth := "水情载入中"
	if reading.get("source_snapshot", false):
		var moment := float(reading.source_calendar_day)
		var mins := floori(fmod(moment, 1.0) * 1440.0)
		depth = "第 %d 天 %02d:%02d 水深 %.3f 米" % [floori(moment), floori(mins / 60.0), mins % 60, float(reading.depth)]
	caption.text = "%s  ·  X %.2f    Z %.2f    床高 %.3f 米    %s\n%s" % [
		p.name, p.x, p.z, world.get_surface_height(p.x, p.z), depth, station_keys()]
	if p.has("standing_offset_m"):
		caption.text += "\n落脚处距测点 %.1f 米，读数取自测点。" % Vector2(offset[0], offset[1]).length()
	return true


func _input(event: InputEvent) -> void:
	if event is InputEventKey and event.pressed and not event.echo and event.alt_pressed:
		if event.keycode >= KEY_1 and event.keycode < KEY_1 + stations.size():
			request_station(event.keycode - KEY_1)
			get_viewport().set_input_as_handled()
