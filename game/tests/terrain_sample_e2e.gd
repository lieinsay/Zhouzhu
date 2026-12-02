extends SceneTree
## F2 样板、登记的世界坐标和网页各测点的源数据。
var errors := 0

func _initialize() -> void:
	call_deferred("run")

func verify(condition: bool, message: String) -> void:
	if not condition:
		errors += 1
		push_error(message)

func run() -> void:
	var live := "--live-walk" in OS.get_cmdline_user_args()
	var entered_ms := Time.get_ticks_msec()
	var reference := ""
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--reference="):
			reference = arg.trim_prefix("--reference=")
	var scene: Dictionary = {} if live else JSON.parse_string(FileAccess.get_file_as_string(reference))
	var clock := root.get_node("GameClock") as WorldClock
	clock.set_paused(not live)
	print("TERRAIN_SAMPLE_ENTER")
	root.get_node("DeveloperTools").switch_to("res://terrain_review/terrain_sample.tscn")
	var end := Time.get_ticks_msec() + 120000
	while (current_scene == null or not current_scene.has_node("Review")) and Time.get_ticks_msec() < end:
		await process_frame
	if not current_scene or not current_scene.has_node("Review"):
		push_error("未从开发者地图入口进入地形样板")
		quit(1)
		return
	var main := current_scene as Expedition
	var review := main.get_node("Review")
	print("TERRAIN_SAMPLE_LOADED")
	var world := main.get_node("World") as World
	if live:
		var player := main.get_node("Player") as Player
		var load_ms := Time.get_ticks_msec() - entered_ms
		await press_station_key(KEY_4)
		var feedback: Dictionary = review.get("stations")[3]
		verify(Vector2(player.global_position.x,player.global_position.z).distance_to(Vector2(feedback.x,feedback.z)) < 1., "Alt+4 没有到达截图原位")
		var station: Dictionary = review.get("stations")[0]
		await press_station_key(KEY_1)
		var start := player.global_position
		verify(Vector2(start.x,start.z).distance_to(Vector2(station.x,station.z)) < 1., "Alt+1 没有到达坡面")
		var date := float(clock.get_date().calendar_day)
		Input.action_press("move_forward")
		for tick in 45:
			await physics_frame
		Input.action_release("move_forward")
		var moved := Vector2(player.global_position.x-start.x,player.global_position.z-start.z).length()
		verify(moved > 0.5 and clock.get_date().calendar_day > date and date >= 85.3125, "实时时钟或正常步行未推进")
		print("TERRAIN_SAMPLE_WALK ",JSON.stringify({"entry_s":load_ms*.001,"walked_m":moved,"start_day":date,"end_day":clock.get_date().calendar_day,"errors":errors}))
		quit(0 if errors==0 else 1)
		return
	var day := float(scene.day) + float(scene.seconds)/86400.
	clock.set_date(int(scene.day), float(scene.seconds)/3600.)
	var provider := main.get_node("GroupProvider") as GroupProvider
	verify(world.data_dir == review.get("package_dir") and provider.find_group(6068) == world.data_dir
			and world.data_dir != StoryStart.get_group_dir(6068), "样板与普通剧情包混用")
	verify(scene.node == 6068 and scene.island == 1 and scene.review_points.size() == review.get("stations").size(), "网页验收源缺失")
	for i in scene.review_points.size():
		var p: Dictionary = scene.review_points[i]
		var station: Dictionary = review.get("stations")[i]
		var offset: Array = station.get("standing_offset_m", [0.0, 0.0])
		var standing := Vector2(p.x + offset[0], p.z + offset[1])
		print("TERRAIN_SAMPLE_VISIT ", p.name)
		verify(review.call("visit_station", i), "无法到达 " + str(p.name))
		var landed := (main.get_node("Player") as Player).global_position
		await physics_frame
		world.prepare_at(Vector3(p.x, 0, p.z), 0.)
		for frame in 3:
			await physics_frame
		var pos: Vector3 = (main.get_node("Player") as Player).global_position
		var surface: Dictionary = world.get_river_at(p.x,p.z)
		verify(Vector2(pos.x,pos.z).distance_to(standing)<1,
				"%s 落脚偏移，目标 %s，传送后 %s，碰撞后 %s" % [p.name,standing,landed,pos])
		verify(surface.get("source_snapshot", false) and absf(float(surface.get("source_calendar_day",-1))-day)<1e-8, "水情时刻不符")
		var bed := world.get_surface_height(p.x,p.z)
		verify(absf(bed-float(p.bed_m))<0.002 and absf(float(surface.get("depth",-1))-float(p.depth_m))<0.002, "网页和游戏的床高或水深不符")
		var ray := PhysicsRayQueryParameters3D.create(Vector3(p.x, bed+8,p.z), Vector3(p.x, bed-8,p.z))
		ray.collision_mask = 1
		var hit := (main as Node3D).get_world_3d().direct_space_state.intersect_ray(ray)
		verify(not hit.is_empty() and absf(float(hit.position.y)-bed)<0.04, "碰撞与源地形不符")
		main._set_map_open(true)
		await process_frame
		var reading: Dictionary = main.get_map().get_water_reading(p.x,p.z)
		verify(absf(float(reading.get("depth_m",-1))-float(p.depth_m))<0.002, "M 地图与网页不符")
		main._set_map_open(false)
		print("TERRAIN_SAMPLE_POINT ", JSON.stringify({"name":p.name,"bed":bed,"depth":surface.get("depth"),"day":surface.get("source_calendar_day"),"collision":hit.get("position",Vector3.INF).y}))
	print("TERRAIN_SAMPLE_RESULT errors=", errors)
	quit(0 if errors == 0 else 1)

func press_station_key(key: Key) -> void:
	var press := InputEventKey.new()
	press.keycode = key
	press.alt_pressed = true
	press.pressed = true
	Input.parse_input_event(press)
	await process_frame
	var release := press.duplicate() as InputEventKey
	release.pressed = false
	Input.parse_input_event(release)
	for tick in 10:
		await physics_frame
