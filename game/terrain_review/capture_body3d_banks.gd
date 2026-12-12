extends SceneTree
## 屏外实机检查。复用样板场景、自然天气和已登记的机位。只隐藏角色与界面。

var output := ""
var frames: Array = []


func _initialize() -> void:
	run.call_deferred()


func fail(message: String) -> void:
	push_error(message)
	quit(1)


func hide_ui(node: Node) -> void:
	for child in node.get_children():
		if child is CanvasLayer:
			child.visible = false
		else:
			hide_ui(child)


func vector(point: Array) -> Vector3:
	return Vector3(point[0], point[1], point[2])


func run() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--bank-output="):
			output = arg.trim_prefix("--bank-output=")
	if output.is_empty() or DisplayServer.get_name() == "headless":
		fail("屏外验收需要 GPU 和输出目录")
		return
	var clock := root.get_node("GameClock") as WorldClock
	clock.paused = true
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn") != OK:
		fail("地形验收场景加载失败")
		return
	while not current_scene:
		await process_frame
	var review := current_scene.get_node("Review")
	var player := current_scene.get_node("Player") as Player
	var world := current_scene.get_node("World") as World
	var atmosphere := current_scene.get_node("Atmosphere")
	# 分页包会先装入世界，再给角色和相机交接控制。与无头核验等待相同的可操作帧。
	var activation_limit := Time.get_ticks_msec() + 20000
	while not (world.is_loaded() and current_scene.can_process()):
		if Time.get_ticks_msec() >= activation_limit:
			fail("岛体与角色未在限时内就绪")
			return
		await process_frame
	await process_frame
	if review.stations.size() != 4 or world.get_node_id() != 6068:
		fail("未进入 6068 独立四站样板")
		return
	hide_ui(current_scene)
	player.visible = false
	var camera := Camera3D.new()
	current_scene.add_child(camera)
	camera.fov = 38.
	camera.far = player.get_camera().far
	camera.make_current()
	for index in [3, 0]:
		var station: Dictionary = review.stations[index]
		if not station.has("bank_camera") or not review.visit_station(index):
			fail("无法在指定干岸落脚")
			return
		var eye := vector(station.bank_camera.eye)
		var target := vector(station.bank_camera.target)
		camera.global_position = eye
		camera.look_at(target, Vector3.UP)
		var tile := "River_%d_%d" % [floori(station.x / 512.), floori(station.z / 512.)]
		var previous_revision := -1
		var dates := [85, 86, 87, 94, 72] if index == 3 else [72, 85, 87]
		for day in dates:
			clock.calendar_shift = day - clock.calendar_start
			world.prepare_at(player.global_position, 0.)
			var deadline := Time.get_ticks_msec() + 45000
			var steady := 0
			var revision := -1
			while steady < 6 and Time.get_ticks_msec() < deadline:
				await process_frame
				var mesh := world.get_node_or_null(tile) as MeshInstance3D
				revision = int(mesh.get_meta("water_revision",-1)) if mesh and mesh.mesh else -1
				var ready := world.is_ready_at(player.global_position) and world.get_pending_count() == 0
				steady = steady + 1 if ready and revision > previous_revision else 0
			if steady < 6:
				fail("第 %d 天 %s 网格未就绪，版本 %d，待加载 %d" % [day,tile,revision,world.get_pending_count()])
				return
			previous_revision = revision
			var water := world.get_river_at(station.x,station.z)
			if absf(water.get("source_calendar_day",-1.) - day - .3125) > .00001 or not camera.current:
				fail("当前水情日期或相机有误")
				return
			atmosphere.snap()
			for i in 8:
				await process_frame
			await RenderingServer.frame_post_draw
			var image := root.get_texture().get_image()
			var name := ("inlet" if index == 3 else "pool") + "-day%d.png" % day
			if not image or image.save_png(output.path_join(name)) != OK:
				fail("保存屏外画面失败")
				return
			frames.append({"image":name, "camera":station.bank_camera, "revision":revision,
				"water":water, "weather":world.get_weather_at(eye.x,eye.z)})
			print(name, "  ", water.depth, " m  ", tile, "  ", revision)
	var report := FileAccess.open(output.path_join("frames.json"), FileAccess.WRITE)
	if not report:
		fail("屏外检查记录写入失败")
		return
	report.store_string(JSON.stringify(frames,"\t"))
	report.close()
	quit(0)
