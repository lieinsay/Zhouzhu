extends "res://terrain_review/capture_body3d_banks.gd"
## Fixed outlet view in the unmodified survey package. --probe-output=<report prefix>
const AT := Vector3(23060.,0.,-35780.)
const DATES := [[85,35400],[72,27000],[85,27000],[86,27000],[87,27000],[94,27000],[177,27000],[178,27000]]

func run() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--probe-output="):
			output = arg.trim_prefix("--probe-output=")
	var clock := root.get_node("GameClock") as WorldClock
	clock.paused = true
	if output.is_empty() or DisplayServer.get_name() == "headless" or change_scene_to_file("res://terrain_review/terrain_sample.tscn") != OK:
		fail("需要屏外渲染与输出路径")
		return
	while not current_scene:
		await process_frame
	var player := current_scene.get_node("Player") as Player
	var world := current_scene.get_node("World") as World
	while not (world.is_loaded() and current_scene.can_process()):
		await process_frame
	await process_frame
	var rig := [player,player.get_node("CameraPivot"),player.get_camera().get_parent(),player.get_camera()]
	for node in rig:
		node.get_global_transform_interpolated()
	if not current_scene.teleport_to(AT):
		fail("湖口落地失败")
		return
	var errors := {}
	for node in rig:
		var pose: Transform3D = node.get_global_transform_interpolated()
		var actual: Transform3D = node.global_transform
		errors[str(node.name)] = pose.origin.distance_to(actual.origin)
		if errors[str(node.name)] > .001 or not pose.basis.is_equal_approx(actual.basis):
			fail("瞬移首帧偏移 " + str(node.name))
			return
	hide_ui(current_scene)
	player.visible = false
	var camera := Camera3D.new()
	current_scene.add_child(camera)
	camera.fov = 54.
	camera.far = player.get_camera().far
	camera.make_current()
	var tile := "River_%d_%d" % [floori(AT.x / 512.), floori(AT.z / 512.)]
	var previous := -1
	var close_views := "--close-views" in OS.get_cmdline_user_args()
	for date in ([] if close_views else DATES):
		var day: int = date[0]
		var seconds: int = date[1]
		clock.restart(seconds / 3600.)
		clock.calendar_shift = day - clock.calendar_start
		world.prepare_at(player.global_position, 0.)
		var steady := 0
		var revision := -1
		var deadline := Time.get_ticks_msec()+45000
		while steady < 6:
			if Time.get_ticks_msec() > deadline:
				fail("出口待挂水块超时")
				return
			await process_frame
			var mesh := world.get_node_or_null(tile) as MeshInstance3D
			revision = int(mesh.get_meta("water_revision",-1)) if mesh and mesh.mesh else -1
			var ready := world.is_ready_at(player.global_position) and world.get_pending_count() == 0
			steady = steady + 1 if ready and revision > previous else 0
		previous = revision
		var water := world.get_river_at(AT.x,AT.z)
		if absf(water.get("source_calendar_day",-1.) - day - seconds/86400.) > .00001:
			fail("水情日期不符")
			return
		current_scene.get_node("Atmosphere").snap()
		for i in 8:
			await process_frame
		var views := [[Vector3(23060,1145,-35780),Vector3(23050,1107,-35806)]]
		if seconds == 35400:
			views.append([Vector3(23080,1124,-35778), Vector3(23055,1107,-35805)])
		for view in views:
			camera.global_position = view[0]
			camera.look_at(view[1],Vector3.UP)
			camera.get_global_transform_interpolated()
			camera.reset_physics_interpolation()
			await RenderingServer.frame_post_draw
			var error_m := camera.get_global_transform_interpolated().origin.distance_to(camera.global_position)
			var name := "%s-%d-%d%s.png" % [output,day,seconds,"-low" if view != views[0] else ""]
			var image := root.get_texture().get_image()
			if not image or image.save_png(name) != OK or error_m > .001:
				fail("相机首帧偏移或图像读回失败")
				return
			frames.append({"image":name.get_file(),"eye":str(view[0]),"target":str(view[1]),"error_m":error_m,
				"water":water,"revision":revision,"weather":world.get_weather_at(AT.x,AT.z),"teleport_error_m":errors})
			print(name, " ", water.depth)
	if ("--overview" in OS.get_cmdline_user_args() or close_views) and not await overview(world,player,camera,clock,close_views):
		fail("全景验收未完成")
		return
	save_manifest()
	quit(0)


func save_manifest() -> void:
	var file := FileAccess.open(output+".json",FileAccess.WRITE)
	file.store_string(JSON.stringify(frames,"\t"))
	file.close()


# 仅用于独立样板回归。两版共用绝对机位和日期，地图直接采集游戏的 WorldMap。
func overview(world: World, player: Player, camera: Camera3D, clock: WorldClock, close_views: bool) -> bool:
	var shots := [
		["outlet29", Vector3(23060,0,-35780), Vector3(23060,1270,-35833), Vector3(23060,1107,-35785),85],
		["outlet25", Vector3(23245,0,-34716),Vector3(23206,1310,-34678),Vector3(23206,1125,-34740),85],
		["outlet5", Vector3(23476,0,-33811),Vector3(23475,1315,-33876),Vector3(23475,1131,-33805),85],
		["bay",Vector3(44713,0,-20622),Vector3(44779,1248,-20615),Vector3(44713,1179,-20622),85],
		["cliff",Vector3(36587,0,-22594),Vector3(36523,2330,-22531),Vector3(36587,2220,-22594),85],
		["lake25",Vector3(23518,0,-34754),Vector3(23518,1370,-34935),Vector3(23518,1126,-34754),94],
		["river",Vector3(23207,0,-34777),Vector3(23227,1165,-34809),Vector3(23207,1124,-34777),94],
		["pool",Vector3(23207,0,-34777),Vector3(23202.49368,1126.85388,-34789.17202),Vector3(23207.46856,1124.71789,-34777.16159),94]
	]
	# 雨日高空有真实雾幕。另拍同机位第 94 天晴日，保留完整降雨版。
	for i in 3:
		var sunny: Array = shots[i].duplicate()
		sunny[4] = 94
		shots.append(sunny)
	var maps := [["map29",23090,-35760,780],["map25",23405,-34745,1260],
			["map5",23560,-33170,3300],["map5-mouth",23476,-33811,780]]
	if close_views:
		# 大雨近看谷肩，晴日复核岩壁和半岛。最后从远离出口的站点开图，避免玩家标记盖住湖口。
		shots = [
			["throat25",Vector3(23245,0,-34716),Vector3(23234,1167,-34702),Vector3(23227,1125,-34730),85],
			["throat5",Vector3(23476,0,-33811),Vector3(23477,1170,-33822),Vector3(23475,1131,-33806),85],
			["cliff",Vector3(36587,0,-22594),Vector3(36523,2330,-22531),Vector3(36587,2220,-22594),72],
			["bay",Vector3(44713,0,-20622),Vector3(44779,1248,-20615),Vector3(44713,1179,-20622),72]
		]
		maps = [["map5-wide",23560,-33280,4900],["map5-clear",23476,-33811,780]]
	for shot in shots:
		var at: Vector3 = shot[1]
		var day: int = shot[4]
		var seconds := 35400 if day == 85 else 27000
		clock.restart(seconds / 3600.)
		clock.calendar_shift = day - clock.calendar_start
		if not current_scene.teleport_to(at):
			return false
		world.prepare_at(player.global_position,0.)
		camera.fov = 38. if shot[0] == "pool" else 54.
		camera.global_position = shot[2]
		camera.look_at(shot[3],Vector3.UP)
		camera.reset_physics_interpolation()
		var tile := "River_%d_%d" % [floori(at.x/512.),floori(at.z/512.)]
		var deadline := Time.get_ticks_msec()+45000
		var steady := 0
		var water := world.get_river_at(at.x,at.z)
		while steady < 10 and Time.get_ticks_msec() < deadline:
			await process_frame
			var mesh := world.get_node_or_null(tile) as MeshInstance3D
			var ready := world.is_ready_at(player.global_position) and world.get_pending_count() == 0
			steady = steady+1 if ready and (not water.wet or (mesh and mesh.mesh and not mesh.get_meta("near_water_only",false))) else 0
		if steady < 10 or absf(water.get("source_calendar_day",-1.)-day-seconds/86400.) > .00001:
			push_error("地形或历日未就绪 " + str(shot))
			return false
		current_scene.get_node("Atmosphere").snap()
		for i in 12:
			await process_frame
		var id := "%s-%d-%d" % [shot[0],day,seconds]
		var info := {"eye":str(shot[2]),"target":str(shot[3]),"fov":camera.fov,"at":str(at),
			"water":water,"weather":world.get_weather_at(at.x,at.z)}
		if not await save_view(id,info):
			return false
	save_manifest()
	# 使用同一时刻、相同地图量程。地图本身按缩放级别钳位，等待可见异步图层稳定。
	clock.restart(35400./3600.)
	clock.calendar_shift = 85 - clock.calendar_start
	world.prepare_at(player.global_position,0.)
	var panel := root.find_child("Map",true,false) as WorldMap
	if not panel:
		return false
	var parent := panel.get_parent()
	while parent:
		if parent is CanvasLayer:
			parent.show()
		parent = parent.get_parent()
	current_scene._set_map_open(true)
	await process_frame
	if not current_scene.is_map_open() or not panel.is_visible_in_tree() or not player.is_input_blocked():
		push_error("未进入 M 群地图")
		return false
	for view in maps:
		var x: float = view[1]
		var z: float = view[2]
		world.map_refresh_panel(panel,false)
		panel.look_at_world(x,z,view[3])
		var start := Time.get_ticks_msec()
		print("等待 M 地图 ",view)
		var stable := 0
		while stable < 3 and Time.get_ticks_msec()-start < 180000:
			await create_timer(.1).timeout
			stable = stable+1 if panel.poll_island_body_layers() else 0
		var reading := panel.get_water_reading(x,z)
		var water := world.get_river_at(x,z)
		if (not panel.is_visible_in_tree() or stable < 3 or reading.is_empty()
				or absf(water.source_calendar_day-85.-35400./86400.)>.00001
				or absf(water.source_calendar_day-reading.source_calendar_day)>.00001
				or absf(water.depth-reading.depth_m)>=.001):
			push_error("地图未稳定 " + str([view,stable,water,reading,panel.is_visible_in_tree()]))
			return false
		if not await save_view(view[0]+"-85-35400",{"map":view,"reading":reading,"water":water,"stable":stable,"wait_ms":Time.get_ticks_msec()-start}):
			return false
	return true


func save_view(id: String, info: Dictionary) -> bool:
	await RenderingServer.frame_post_draw
	var file := output+"-"+id+".png"
	var image := root.get_texture().get_image()
	if not image or image.get_size() != Vector2i(1440,810) or image.save_png(file) != OK:
		return false
	info.image = file.get_file()
	frames.append(info)
	print(file)
	return true
