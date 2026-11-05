extends SceneTree
## Production GroupWorld terrain/collision/materials, isolated source package.
var package := ""
var output := ""
var pixels := false
var view: Dictionary
var world: GroupWorld
var camera: Camera3D
var atmosphere: Atmosphere

func _initialize() -> void:
	call_deferred("run")

func require(ok: bool, message: String) -> void:
	if not ok:
		push_error("watershed_view: " + message)
		quit(1)
		assert(ok, message)

func vector(a: Array) -> Vector3:
	return Vector3(float(a[0]), float(a[1]), float(a[2]))

func frames(n: int) -> void:
	for i in n: await process_frame

func json_safe(value: Variant) -> Variant:
	if value is float and not is_finite(value): return null
	if value is Dictionary:
		var out := {}
		for key in value: out[key] = json_safe(value[key])
		return out
	if value is Array:
		var out := []
		for item in value: out.append(json_safe(item))
		return out
	return value

func run() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--package="): package = arg.substr(10)
		elif arg.begins_with("--output="): output = arg.substr(9)
		elif arg == "--pixels": pixels = true
	require(not package.is_empty() and not output.is_empty(), "缺隔离包或输出目录")
	require(DirAccess.make_dir_recursive_absolute(output) == OK, "输出目录失败")
	require(FileAccess.file_exists(package.path_join("view.json")), "缺少view.json")
	view = JSON.parse_string(FileAccess.get_file_as_string(package.path_join("view.json")))
	require(not view.is_empty(), "view.json无效")
	var clock = root.get_node("GameClock")
	clock.set_paused(true)
	var source_hour := float(view.get("hour", 12.0))
	clock.set_date(int(view.day), source_hour)
	var source_date: Dictionary = clock.get_date()
	require(int(source_date.day_of_year) == int(view.day), "游戏历日与源快照不一致")
	require(abs(float(clock.get_hour()) - source_hour) < 0.000001, "游戏钟点与源快照不一致")
	var scene := Node3D.new()
	root.add_child(scene)
	current_scene = scene
	var overlay := CanvasLayer.new()
	scene.add_child(overlay)
	var caption := Label.new()
	caption.position = Vector2(24, 20)
	caption.add_theme_font_size_override("font_size", 22)
	var water_label: String = {"opening":"开局历日样板", "normal":"平水代表日", "dry":"枯水代表日", "initial":"预热前空库", "diagnostic":"水面回读预验"}.get(view.label, str(view.label))
	caption.text = "#%d · %s · 源气象第%d年 · %s %02d:%02d\n诊断样板：尚未通过生成验收" % [int(view.node), water_label, int(view.year) + 1, str(source_date.text), int(source_hour), int(round(fmod(source_hour, 1.0) * 60))]
	overlay.add_child(caption)
	camera = Camera3D.new()
	camera.far = 40000
	camera.fov = 60
	scene.add_child(camera)
	camera.current = true
	camera.position = vector(view.moments[0].eye)
	world = GroupWorld.new()
	world.name = "World"
	world.set_data_dir(package)
	world.set_build_threads(4)
	world.set_focus(vector(view.moments[0].target))
	print("watershed_view: loading production GroupWorld")
	scene.add_child(world)
	require(world.is_loaded(), "同版GroupWorld未加载")
	print("watershed_view: loaded")
	var environment := WorldEnvironment.new()
	environment.name = "WorldEnvironment"
	environment.environment = Environment.new()
	environment.environment.background_mode = Environment.BG_SKY
	environment.environment.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
	environment.environment.ambient_light_energy = 0.55
	environment.environment.tonemap_mode = Environment.TONE_MAPPER_FILMIC
	environment.environment.fog_enabled = true
	environment.environment.fog_density = 0.00003
	scene.add_child(environment)
	var sun := DirectionalLight3D.new()
	sun.name = "Sun"
	sun.shadow_enabled = true
	sun.directional_shadow_max_distance = 1200
	scene.add_child(sun)
	atmosphere = Atmosphere.new()
	atmosphere.name = "Atmosphere"
	atmosphere.set("map_path", NodePath("../World"))
	scene.add_child(atmosphere)
	var readings := []
	print("watershed_view: reading ", view.queries.size(), " source probes")
	for q in view.queries:
		var h: float = world.get_surface_height(float(q[0]), float(q[1]))
		var water: Dictionary = world.get_river_at(float(q[0]), float(q[1]))
		readings.append({"x":q[0], "z":q[1], "bed":h, "water":water})
	var shots := []
	print("watershed_view: readback complete")
	for moment in view.moments:
		var target := vector(moment.target)
		camera.position = vector(moment.eye)
		camera.look_at(target, Vector3.UP)
		world.set_focus(target)
		print("watershed_view: preparing ", moment.name)
		world.prepare_at(target, 0.0)
		var deadline := Time.get_ticks_msec() + 300000
		var last_progress := Time.get_ticks_msec()
		while Time.get_ticks_msec() < deadline:
			await physics_frame
			if world.is_ready_at(target) and world.get_pending_count() == 0: break
			if Time.get_ticks_msec() - last_progress > 10000:
				print("watershed_view: waiting ", moment.name, " tiles=", world.get_tile_count(), " pending=", world.get_pending_count())
				last_progress = Time.get_ticks_msec()
		require(world.is_ready_at(target), "目标位置的生产地面/碰撞未完成")
		require(world.get_pending_count() == 0, "生产地形仍在加载，拒绝用缺块画面验收")
		await create_timer(3.0).timeout
		await frames(30)
		atmosphere.snap()
		await frames(6)
		var rows := []
		for q in moment.height_probes:
			var x := float(q[0])
			var z := float(q[1])
			var bed: float = world.get_surface_height(x, z)
			await physics_frame
			var ray := PhysicsRayQueryParameters3D.create(Vector3(x, bed + 20, z), Vector3(x, bed - 20, z))
			var hit := scene.get_world_3d().direct_space_state.intersect_ray(ray)
			rows.append({"x":x,"z":z,"bed":bed,"collision_y":hit.position.y if not hit.is_empty() else null})
		var shot := {"name":moment.name,"target":moment.target,"eye":moment.eye,"weather":atmosphere.get_weather(),"probes":rows,"tiles":world.get_tile_count(),"water_chunks":world.get_river_chunk_count(),"pending":world.get_pending_count()}
		if pixels:
			require(DisplayServer.get_name() != "headless", "像素检查需要真实GPU")
			await RenderingServer.frame_post_draw
			var image := root.get_texture().get_image()
			var filename := str(view.node) + "-" + str(view.label) + "-" + str(moment.name) + ".png"
			require(image != null and image.save_png(output.path_join(filename)) == OK, "保存像素失败")
			shot["image"] = filename
		shots.append(shot)
		print("watershed_view: shot ", moment.name, " tiles=", world.get_tile_count(), " water_chunks=", world.get_river_chunk_count(), " pending=", world.get_pending_count())
	var observed_date: Dictionary = clock.get_date()
	require(int(observed_date.day_of_year) == int(view.day) and abs(float(clock.get_hour()) - source_hour) < 0.000001, "取景时游戏时间偏离源快照")
	var report := {"done":true,"node":view.node,"label":view.label,"source_year":view.year,"source_day":view.day,"hour":float(clock.get_hour()),"clock_date":observed_date,"production_group_world":true,"readings":readings,"shots":shots,"pixels":pixels}
	var file := FileAccess.open(output.path_join("game-report.json"), FileAccess.WRITE)
	require(file != null, "写报告失败")
	file.store_string(JSON.stringify(json_safe(report), "\t"))
	print("watershed_view: PASS")
	quit(0)
