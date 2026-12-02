extends Node

const GROUP := "res://planet/terrain-sample-v3/groups/6068"
const STATIONS := "res://terrain_review/terrain_sample_points.json"
var stations: Array
var caption: Label
var package_dir := GROUP


func _enter_tree() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--terrain-package="):
			package_dir = arg.trim_prefix("--terrain-package=").simplify_path()
	var survey: Dictionary = JSON.parse_string(FileAccess.get_file_as_string(STATIONS))
	stations = survey.points
	var group := get_node("../World") as World
	group.data_dir = package_dir
	var provider := get_node("../GroupProvider") as GroupProvider
	provider.repo_dir = package_dir.get_base_dir()
	provider.world_dir = ""
	provider.prefetch = false
	var clock := get_node("/root/GameClock") as WorldClock
	var source: Dictionary = JSON.parse_string(FileAccess.get_file_as_string(package_dir.path_join("world.json")))
	var opening := float(source.hydro.watershed_calendar_day)
	clock.restart(fmod(opening, 1.0) * 24.0)
	clock.calendar_shift = floori(opening) - clock.calendar_start


func _ready() -> void:
	var layer := CanvasLayer.new()
	add_child(layer)
	caption = Label.new()
	caption.position = Vector2(18, 100)
	caption.mouse_filter = Control.MOUSE_FILTER_IGNORE
	caption.add_theme_constant_override("outline_size", 4)
	layer.add_child(caption)
	caption.text = "地形验收 · 6068 岛 1    " + station_keys()


func station_keys() -> String:
	var names := PackedStringArray()
	for i in stations.size():
		names.append("Alt+%d %s" % [i+1, stations[i].name])
	names.append("M 地图")
	return "   ".join(names)


func visit_station(index: int) -> bool:
	if index < 0 or index >= stations.size():
		return false
	var p: Dictionary = stations[index]
	var offset: Array = p.get("standing_offset_m", [0.0, 0.0])
	var main := get_parent() as Expedition
	if not main.teleport_to(Vector3(p.x + offset[0], 0, p.z + offset[1])):
		return false
	var world := get_node("../World") as World
	var reading := world.get_river_at(p.x, p.z)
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
			if visit_station(event.keycode - KEY_1):
				get_viewport().set_input_as_handled()
