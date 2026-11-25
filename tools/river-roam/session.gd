extends Node
## 仅装入独立试玩副本。水面和天气共同取自已保存的同一时刻，角色照常活动。

const PHASES := ["opening", "normal", "dry"]
const NAMES := {"opening":"开局暴雨", "normal":"平水", "dry":"枯水"}
const WORLD := "res://world_seed42.tscn"
var phase := ""
var moments: Dictionary
var switching := false

func _ready() -> void:
	moments = JSON.parse_string(FileAccess.get_file_as_string("res://roam/moments.json"))
	var selected := "opening"
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--river-phase="):
			selected = arg.trim_prefix("--river-phase=")
	if not mount_moment(selected):
		get_tree().quit(1)
		return
	if "--river-capture" in OS.get_cmdline_user_args() or "--river-gallery" in OS.get_cmdline_user_args():
		capture_start.call_deferred()

func capture_start() -> void:
	var gallery: bool = "--river-gallery" in OS.get_cmdline_user_args()
	var selected_moments: Array = PHASES if gallery else [phase]
	for selected in selected_moments:
		if phase != selected:
			change_moment(selected)
		if phase != selected or not await capture_frame():
			if gallery or "--river-capture-exit" in OS.get_cmdline_user_args():get_tree().quit(1)
			return
	if gallery or "--river-capture-exit" in OS.get_cmdline_user_args():get_tree().quit()

func capture_frame() -> bool:
	var deadline := Time.get_ticks_msec()+150000
	var next_update := Time.get_ticks_msec()
	while Time.get_ticks_msec()<deadline:
		await get_tree().physics_frame
		var scene := get_tree().current_scene
		if not scene or scene.scene_file_path!=WORLD:
			continue
		var player=scene.get_node("Player")
		var world=scene.get_node("World")
		if Time.get_ticks_msec() >= next_update:
			print("RIVER_ROAM_DRAW ",phase," ground=",player.is_on_floor()," tiles=",world.get_tile_count()," water=",world.get_river_chunk_count()," pending=",world.get_pending_count())
			next_update = Time.get_ticks_msec()+5000
		if not player.is_on_floor() or not world.is_ready_at(player.global_position) or world.get_river_chunk_count()==0 or world.get_pending_count()>0:
			continue
		scene.get_node("Atmosphere").snap()
		print("RIVER_ROAM_CAMERA ",phase," ",get_viewport().get_camera_3d().global_position)
		# Let the former weather's 1.9-second rain particles finish after a date change.
		var settle_until := Time.get_ticks_msec()+2300
		while Time.get_ticks_msec()<settle_until: await RenderingServer.frame_post_draw
		for i in 8: await RenderingServer.frame_post_draw
		var path := ProjectSettings.globalize_path("res://").path_join("../" + phase + "-game.png").simplify_path()
		var picture := get_viewport().get_texture().get_image()
		var result := picture.save_png(path) if picture else ERR_CANT_CREATE
		print("RIVER_ROAM_CAPTURE ",result," ",path," player=",player.global_position," camera=",get_viewport().get_camera_3d().global_position," fps=",Engine.get_frames_per_second())
		return result==OK
	push_error("实机取景在限定时间内未就绪")
	return false

func mount_moment(selected: String) -> bool:
	if not selected in PHASES or not moments.has(selected):
		push_error("未知的河谷水情 " + selected)
		return false
	var filename:String=moments[selected].get("pack_file",selected+".zip")
	if filename!=filename.get_file() or filename.get_extension()!="zip":
		push_error("水情包名称无效");return false
	var pack := ProjectSettings.globalize_path("res://roam/" + filename)
	if not ProjectSettings.load_resource_pack(pack, true):
		push_error("无法加载河谷水情包 " + pack)
		return false
	var meta: Dictionary = JSON.parse_string(FileAccess.get_file_as_string("res://planet/seed42/groups/6068/world.json"))
	var source: Dictionary = meta.get("source", {})
	if source.get("water_sha256", "") != moments[selected].water_sha256 or source.get("surface_geometry_sha256", "") != moments[selected].surface_geometry_sha256:
		push_error("当前水面包与实测记录不一致")
		return false
	phase = selected
	restore_observation()
	print("RIVER_ROAM moment=",phase," day=",moments[phase].day," hour=",moments[phase].hour)
	return true

func restore_observation() -> void:
	var controls = get_node("/root/DeveloperTools")
	if controls.get_weather() != "": controls.set_weather("")
	if controls.get_weather_temp() != 0.: controls.set_weather_temp(0.)
	var clock = get_node("/root/GameClock")
	var day := int(moments[phase].day)
	clock.set_fast_forward(false)
	clock.set_paused(true)
	var hint := "%s水位 · F6 天气" % NAMES[phase]
	if moments.size() == PHASES.size():
		hint = "%s水位 · Alt+1/2/3 切换 · F6 天气" % NAMES[phase]
	clock.set_meta("observation_clock_hint", hint)
	clock.set_date(day % 336, float(moments[phase].hour))
	clock.calendar_shift += day - floori(float(clock.get_date().calendar_day))
	if DisplayServer.get_name() != "headless":
		DisplayServer.window_set_title("舟渚 · 6068 河谷漫游 · " + hint)

func _input(event: InputEvent) -> void:
	if not event is InputEventKey or not event.pressed or event.echo:
		return
	if event.alt_pressed and event.keycode >= KEY_1 and event.keycode <= KEY_3:
		get_viewport().set_input_as_handled()
		var selected: String = PHASES[event.keycode - KEY_1]
		if moments.has(selected):change_moment.call_deferred(selected)

func change_moment(selected: String) -> void:
	var scene := get_tree().current_scene
	if switching or not scene or scene.scene_file_path != WORLD:
		return
	var player = scene.get_node("Player")
	var world = scene.get_node("World")
	if int(world.get_info().get("source", {}).get("node", -1)) != 6068:
		return
	if selected == phase:
		restore_observation()
		scene.get_node("Atmosphere").snap()
		return
	var position: Vector3 = player.global_position
	var ground := float(world.get_surface_height(position.x,position.z))
	var previous_phase := phase
	switching = true
	if not mount_moment(selected):
		mount_moment(previous_phase)
		switching = false
		return
	if not world.apply_watershed_moment(scene.get_node_or_null("Map")):
		mount_moment(previous_phase)
		push_error("当前岛屿拒绝了新的水情包")
		switching = false
		return
	var new_ground := float(world.get_surface_height(position.x,position.z))
	if is_finite(ground) and is_finite(new_ground) and not is_equal_approx(ground,new_ground):
		position.y += new_ground-ground
		player.global_position = position
	scene.get_node("Atmosphere").snap()
	switching = false
