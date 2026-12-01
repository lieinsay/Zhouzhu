extends SceneTree

var exit_status := 0

func _initialize() -> void:
	call_deferred("_run")

func require(ok: bool, message: String) -> void:
	if not ok:
		exit_status = 1
		push_error("seed42_rivers_e2e: " + message)
		quit(1)
		assert(ok, message)

func _run() -> void:
	var clock := root.get_node("GameClock") as WorldClock
	var launch_ms := Time.get_ticks_msec()
	require(change_scene_to_file(ProjectSettings.get_setting("application/run/main_scene"))==OK,"项目默认启动场景加载失败")
	var start_deadline: int=Time.get_ticks_msec()+120000
	while (current_scene==null or not current_scene is Expedition) and Time.get_ticks_msec()<start_deadline:
		await process_frame
	var main = current_scene
	require(main is Expedition,"项目默认启动没有进入真实世界")
	var provider: GroupProvider = main.get_node("GroupProvider")
	var session := provider.get_world()
	var world_dir := provider.get_world_dir()
	require(session.configured and session.story and session.seed == StoryStart.get_seed() and not world_dir.is_empty(),"未使用正式剧情存档")
	require(provider.find_group(StoryStart.get_spawn_node()) == StoryStart.get_group_dir(StoryStart.get_spawn_node()),"新开局没有使用随游戏发布的岛群")
	var world = main.get_node("World")
	var player = main.get_node("Player")
	require(int(clock.get_date().day_of_year) == 85, "初始日期不是第85天")
	for i in range(240):
		await physics_frame
		if player.is_on_floor() and world.is_ready_at(player.global_position): break
	require(world.is_loaded() and world.get_node_id() == 6068, "新开局没有进入6068")
	require(player.is_on_floor(), "出生位置缺少有效碰撞")
	var spawn: Vector3 = player.global_position
	require(Vector2(spawn.x-24790,spawn.z+32330).length() < 1.0, "真实玩家出生坐标不符")
	require(abs(spawn.y-world.get_surface_height(spawn.x,spawn.z)) < 3.0, "出生高程与地面不符")
	require(player.get_camera().current, "玩家摄像机未启用")
	require(world.get_info().get("hydro", {}).get("watershed_source_version", 0) == 1, "正式出生群缺少生成器的地貌和开局水情")
	var opening_day := float(world.get_info().hydro.watershed_calendar_day)
	var live: Dictionary = world.get_river_at(spawn.x - 60., spawn.z)
	var water_deadline := Time.get_ticks_msec() + 120000
	while (float(live.get("depth", 0.)) <= 0. or world.get_river_chunk_count() == 0) and Time.get_ticks_msec() < water_deadline:
		await process_frame
		live = world.get_river_at(spawn.x - 60., spawn.z)
	var live_day := clock.get_calendar_day()
	var source_day := float(live.get("source_calendar_day", -1.))
	require(live_day > opening_day and source_day >= opening_day and source_day <= live_day, "自然运行时钟与出生岸水情的日期不合")
	require(float(live.get("depth", 0.)) > 0. and world.get_river_chunk_count() > 0, "自然运行的开局没有在出生岸建出水面")
	print("STORY_LIVE_ENTRY ", JSON.stringify({"calendar_day":live_day, "source_day":source_day,
		"seconds_to_standing_water":(Time.get_ticks_msec()-launch_ms)*0.001, "west_60m_depth_m":live.depth,
		"water_chunks":world.get_river_chunk_count()}))
	# 回到剧情规定的同一时刻，与独立生成器的测线逐米对照。
	clock.set_paused(true)
	clock.set_physics_process(false)
	clock.restart(clock.get_start_hour())
	world.prepare_at(spawn, 0.)
	if "--water-map-only" in OS.get_cmdline_user_args():
		main._set_map_open(true)
		await process_frame
		var panel: WorldMap = main.get_map()
		var measurements := []
		for offset in [0., -2., -20., -44., -45., -60.]:
			var x: float = spawn.x + offset
			var reading := panel.get_water_reading(x, spawn.z)
			var source: Dictionary = world.get_river_at(x, spawn.z)
			require(reading.has("depth_m") and absf(reading.depth_m-source.depth)<1e-6, "地图与场景同点水深不一致")
			if offset>=-44.:
				require(not reading.mapped and reading.depth_m==0., "出生干岸被地图染成水面")
			else:
				require(reading.depth_m>0. and reading.mapped, "出生岸西侧的实测开阔水面消失")
			measurements.append([x,spawn.z,reading])
		# 6068 岛 1 的两块原整面薄水、同一河槽以及一条有实测过流的 50 米内边。
		var banks := [Vector2(39075.,-22491.6667), Vector2(39091.6667,-22475.)]
		var water := [Vector2(39087.5,-22487.5), Vector2(39150.05,-22525.),
			Vector2(23925.,-30649.9), Vector2(23925.,-30650.1)]
		for p: Vector2 in banks + water:
			var reading := panel.get_water_reading(p.x,p.y)
			var source: Dictionary = world.get_river_at(p.x,p.y)
			require(absf(reading.depth_m-source.depth)<1e-6, "河槽断面的地图与场景水深不一致")
			require(reading.mapped==water.has(p) and (reading.depth_m>0.)==water.has(p), "河槽、露岸或共享断面的干湿范围错误")
			measurements.append([p.x,p.y,reading])
		var shelf := panel.get_water_reading(39175.,-22558.3333)
		require(shelf.mapped and shelf.depth_m>0. and shelf.label.begins_with("其他地表水"), "仅在顶点接触河路的湿滩被错误标作河道")
		measurements.append([39175.,-22558.3333,shelf])
		_check_lakebed(world,panel)
		print("WATERSHED_MAP ",JSON.stringify(measurements))
		quit(exit_status)
		return
	await _check_generated(main, world, clock, spawn)


func _check_lakebed(world: World, panel: WorldMap) -> void:
	# 旧床面在这三个相邻的 25 米格心都比四角最低处低 2.2 米以上。
	# 直接量地形，单纯改变水位、图层颜色或是否画出水面都不能通过此检查。
	for center: Vector2 in [Vector2(39162.5,-21412.5),Vector2(39162.5,-21437.5),Vector2(39187.5,-21437.5)]:
		var lowest_corner := INF
		for dx: float in [-12.5,12.5]:
			for dz: float in [-12.5,12.5]:
				lowest_corner=minf(lowest_corner,world.get_surface_height(center.x+dx,center.y+dz))
		var bed := world.get_surface_height(center.x,center.y)
		require(lowest_corner-bed<1., "原湖床格心重新出现米级洼坑 "+str(center))
		var sample := world.get_river_at(center.x,center.y)
		var reading := panel.get_water_reading(center.x,center.y)
		require(absf(sample.bed-bed)<.001 and absf(reading.depth_m-sample.depth)<.001,
				"原湖床剖面的地形、场景和地图取样不一致 "+str(center))


func _visible_water_in_front(world: World, player: Player, spawn: Vector3) -> Dictionary:
	var camera := player.get_camera()
	var space := world.get_world_3d().direct_space_state
	var ray := PhysicsRayQueryParameters3D.new()
	ray.from=camera.global_position
	ray.exclude=[player.get_rid()]
	for node in world.get_children():
		if not node is MeshInstance3D or node.is_queued_for_deletion() or not String(node.name).begins_with("River_"):continue
		var view := node as MeshInstance3D
		if view.mesh==null:continue
		for s in view.mesh.get_surface_count():
			var arrays := view.mesh.surface_get_arrays(s)
			var vertices:PackedVector3Array=arrays[Mesh.ARRAY_VERTEX]
			var indices:PackedInt32Array=arrays[Mesh.ARRAY_INDEX]
			for i in range(0,indices.size(),3):
				var p:=view.to_global((vertices[indices[i]]+vertices[indices[i+1]]+vertices[indices[i+2]])/3.)
				if Vector2(p.x-spawn.x,p.z-spawn.z).length_squared()>500.*500. or not camera.is_position_in_frustum(p):continue
				if not world.is_ready_at(p):continue
				ray.to=p
				if not space.intersect_ray(ray).is_empty():continue
				var water:=world.get_river_at(p.x,p.z)
				if water.depth>0. and absf(water.level-p.y)<.002:
					return {"x":p.x,"z":p.z,"level_m":water.level,"depth_m":water.depth}
	return {}


func _check_generated(main: Expedition, world: World, clock: WorldClock, spawn: Vector3) -> void:
	var home := StoryStart.get_spawn_node()
	var day := clock.get_calendar_day()
	var hydro: Dictionary = world.get_info().hydro
	require(hydro.watershed_source_version == 1 and day == hydro.watershed_calendar_day and day == 85.3125, "实际剧情开局与岛群水文检查点时刻不符")
	var provider: GroupProvider = main.get_node("GroupProvider")
	require(provider.get_stats().backend == "cpp" and provider.get_island_data_dir() != provider.get_world_dir(), "剧情生成配置或地貌存档版本不符")
	var points: Array[Vector2] = [Vector2(24790,-32330), Vector2(24150,-32150), Vector2(24167,-32174)]
	var observations: Array[Dictionary] = []
	for point in points:
		var sample := world.get_river_at(point.x, point.y)
		require(sample.get("source_calendar_day", -1.) == day, "固定测点缺开局水情 " + str(point))
		require(absf(float(sample.bed) - world.get_surface_height(point.x, point.y)) < 0.001, "水底与当地地面不合 " + str(point))
		observations.append(sample)
	var west: Array[float] = []
	var player := main.get_node("Player") as Player
	var camera := player.get_camera()
	var space := camera.get_world_3d().direct_space_state
	var ray := PhysicsRayQueryParameters3D.new()
	ray.from = camera.global_position
	ray.exclude = [player.get_rid()]
	var sight: Dictionary = {}
	for distance in range(501):
		var sample := world.get_river_at(points[0].x - distance, points[0].y)
		require(sample.get("source_calendar_day", -1.) == day, "出生视线缺开局水情")
		west.append(sample.depth)
		if float(sample.depth) > float(sight.get("depth_m", 0.)):
			ray.to = Vector3(points[0].x - distance, sample.level, points[0].y)
			if world.is_ready_at(ray.to) and camera.is_position_in_frustum(ray.to) and space.intersect_ray(ray).is_empty():
				sight = {"west_m":distance, "level_m":sample.level, "depth_m":sample.depth}
	# 三个历史测点保持原坐标。按重算后的床面和同刻检查点独立量深。
	var source_depths := [0., 1.939595, 3.250809]
	for i in range(points.size()):
		require(absf(float(observations[i].depth) - source_depths[i]) < 0.001, "固定测点与生成器开局水深不符 " + str(points[i]))
	require(west[0] == 0. and west[44] == 0. and west[45] > 0. and absf(west.max()-0.283260) < 0.005, "出生点以西的实际湿带与源三角面不符")
	# 西向剖面只占相机视野的一条线。再检查同一视野中已绘制的实际水面。
	if sight.is_empty():sight=_visible_water_in_front(world,player,spawn)
	require(not sight.is_empty(), "出生相机视野内没有测到无遮挡的实际水面")
	# 包含原有测点 (24531.25,-32260.416667) 的连通水体，定位到新床面的实测代表点。
	var lake_site := Vector2(24556.25, -32239.583333)
	var lake := world.find_lake_near(lake_site.x, lake_site.y, 30., 1.)
	require(lake.get("source_calendar_day", -1.) == day and absf(float(lake.get("volume_m3", 0.)) - 118416.218) < 1.
			and absf(float(lake.get("area_m2", 0.)) - 22266.214) < 1., "原湖位所在水体的连通面积或体积与源调查不符")
	var river := world.find_river_near(spawn.x, spawn.z, 8000., 0.)
	require(river.get("source_calendar_day", -1.) == day and river.get("width", 0.) > 0., "原出生河谷周围没有流动河段")
	var channel := world.get_river_at(river.x, river.z)
	require(channel.get("current_speed_m_s", 0.) > 0. and absf(channel.get("width", -1.) - float(river.width)) < 0.001, "现场横断湿宽与河段查找不合")
	var deadline := Time.get_ticks_msec() + 120000
	while world.get_river_chunk_count() == 0 and Time.get_ticks_msec() < deadline:
		await process_frame
	require(world.get_river_chunk_count() > 0, "出生位置没有建出水面网格")
	print("STORY_OPENING ", JSON.stringify({"node":home, "day":day, "source_dir":provider.find_group(home), "backend":provider.get_stats().backend,
		"source_islands":hydro.watershed_source_islands.size(), "spawn":[spawn.x, spawn.y, spawn.z], "ground_m":world.get_surface_height(spawn.x,spawn.z),
		"opening":observations, "west_depth_1m":west, "unobstructed_water_in_spawn_view":sight, "lake":lake, "channel":river, "channel_at":channel,
		"water_chunks":world.get_river_chunk_count(), "ground_chunks":world.get_tile_count()}))
	var split := world.get_split()
	for scale in [0.5, 2.]:
		world.set_split(split * scale)
		await process_frame
		require(world.get_river_at(points[1].x, points[1].y) == observations[1], "地面细节切换改变了原位水情")
	world.set_split(split)
	# 按游戏自己的快进钟走过一个水文步，等正常场景刷新水面。
	clock.set_fast_forward(true)
	clock.set_physics_process(true)
	clock.set_paused(false)
	var target_day := day + 3. / 24.
	deadline = Time.get_ticks_msec() + 120000
	while clock.get_calendar_day() < target_day and Time.get_ticks_msec() < deadline:
		await physics_frame
	clock.set_paused(true)
	clock.set_fast_forward(false)
	clock.set_physics_process(false)
	var stopped_day := clock.get_calendar_day()
	require(stopped_day >= target_day, "游戏时钟没有走过三小时")
	var later := world.get_river_at(points[1].x, points[1].y)
	deadline = Time.get_ticks_msec() + 300000
	while (float(later.get("source_calendar_day", -1.)) < target_day or world.get_river_chunk_count() == 0) and Time.get_ticks_msec() < deadline:
		await create_timer(0.2).timeout
		later = world.get_river_at(points[1].x, points[1].y)
	var accepted_day := float(later.get("source_calendar_day", -1.))
	require(accepted_day >= target_day and accepted_day <= stopped_day and world.get_river_chunk_count() > 0,
			"正常行走的游戏时钟没有刷新当地水面")
	clock.restart(clock.get_start_hour())
	world.prepare_at(spawn, 0.)
	require(world.get_river_at(points[1].x, points[1].y) == observations[1], "回到开局未取回同一份水情")
	main.set_dev_tools(true)
	var stream: GroupStream = main.get_node("GroupStream")
	for node in [StoryStart.get_neighbor_node(), home]:
		require(main.request_planet_jump(node), "跨群请求失败")
		deadline = Time.get_ticks_msec() + 300000
		while int(main.get_jump_state().stage) != 0 and Time.get_ticks_msec() < deadline:
			await process_frame
		var jump: Dictionary = main.get_jump_state()
		require(int(jump.stage) == 0 and jump.last.get("ok", false) and stream.get_anchor_node() == node, "跨群加载失败")
		var loaded := stream.get_group_world(node)
		require(loaded.get_info().hydro.get("watershed_source_version", 0) == 1, "跨群后缺成熟地貌与水文库存")
	var returned := stream.get_group_world(home)
	returned.prepare_at(spawn, 0.)
	require(returned.get_river_at(points[1].x, points[1].y) == observations[1], "回到出生群后开局原位发生变化")
	var previous_scene := main.get_instance_id()
	var saved_dir := provider.get_world_dir()
	require(root.get_node("DeveloperTools").enter_world(saved_dir), "无法从读档入口重新进入剧情世界")
	var reloaded: World
	deadline = Time.get_ticks_msec() + 120000
	while Time.get_ticks_msec() < deadline:
		var scene := current_scene as Expedition
		if scene and scene.get_instance_id() != previous_scene:
			var loaded_world := scene.get_node("World") as World
			var loaded_provider := scene.get_node("GroupProvider") as GroupProvider
			if loaded_provider.get_world_dir() == saved_dir and loaded_world.is_loaded() and loaded_world.get_node_id() == home:
				reloaded = loaded_world
				break
		await process_frame
	require(is_instance_valid(reloaded), "重新读档后没有载入出生群")
	reloaded.prepare_at(spawn, 0.)
	require(reloaded.get_river_at(points[1].x, points[1].y) == observations[1], "重新读档后原位水情不符")
	print("seed42_rivers_e2e: PASS opening=", day, " advanced=", later.source_calendar_day, " returned=", home, " reloaded=", reloaded.get_node_id())
	quit(exit_status)

