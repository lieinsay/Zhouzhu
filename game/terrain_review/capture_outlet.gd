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
	for date in DATES:
		var day: int = date[0]
		var seconds: int = date[1]
		clock.restart(seconds / 3600.)
		clock.calendar_shift = day - clock.calendar_start
		world.prepare_at(player.global_position, 0.)
		var steady := 0
		var revision := -1
		while steady < 6:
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
	var f := FileAccess.open(output+".json",FileAccess.WRITE)
	f.store_string(JSON.stringify(frames,"\t"))
	f.close()
	quit(0)
