extends Node

var report_path: String
var results := {"stations": [], "days": {}, "sequence": [], "failures": []}
var world: World
var focus: Vector3
var probes: Dictionary


func _ready() -> void:
	run.call_deferred()


func check(ok: bool, what: String) -> void:
	if not ok:
		results.failures.append(what)
		push_error(what)


func finish() -> void:
	results.ok = results.failures.is_empty()
	var output := FileAccess.open(report_path, FileAccess.WRITE)
	if output == null:
		push_error("写不出 ZIB1 验收报告")
		get_tree().quit(2)
		return
	output.store_string(JSON.stringify(results, "\t") + "\n")
	output.close()
	get_tree().quit(0 if results.ok else 1)


func water(p: Array) -> Dictionary:
	return world.get_river_at(float(p[0]), float(p[1]))


func ray(p: Vector3, player: Node3D) -> Dictionary:
	var h := world.get_surface_height(p.x, p.z)
	if not is_finite(h):
		return {}
	var q := PhysicsRayQueryParameters3D.create(
		Vector3(p.x, h + 2.0, p.z), Vector3(p.x, h - 2.0, p.z), 0xffffffff, [player.get_rid()])
	return player.get_world_3d().direct_space_state.intersect_ray(q)


func water_mesh_covers(p: Array) -> bool:
	var x := float(p[0])
	var z := float(p[1])
	var chunk := Vector2i(floori(x / 512.0), floori(z / 512.0))
	var node := world.get_node_or_null("River_%d_%d" % [chunk.x, chunk.y]) as MeshInstance3D
	if not node or not node.mesh:
		return false
	var point := Vector2(x - chunk.x * 512.0, z - chunk.y * 512.0)
	for surface in node.mesh.get_surface_count():
		var arrays := node.mesh.surface_get_arrays(surface)
		var vertices: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
		var indices: PackedInt32Array = arrays[Mesh.ARRAY_INDEX]
		for i in range(0, indices.size(), 3):
			var a := vertices[indices[i]]
			var b := vertices[indices[i+1]]
			var c := vertices[indices[i+2]]
			var av := Vector2(a.x,a.z)
			var bv := Vector2(b.x,b.z)
			var cv := Vector2(c.x,c.z)
			if (bv-av).cross(cv-av) <= 0.0000001:
				continue
			if minf((bv-av).cross(point-av), minf((cv-bv).cross(point-bv), (av-cv).cross(point-cv))) >= -0.00001:
				return true
	return false


func run() -> void:
	var started := Time.get_ticks_usec()
	var review := get_parent()
	var scene := review.get_parent()
	world = scene.get_node("World")
	var player: Node3D = scene.get_node("Player")
	var clock := get_node("/root/GameClock") as WorldClock
	var survey: Dictionary = JSON.parse_string(FileAccess.get_file_as_string(review.package_dir.path_join("terrain_review.json")))
	probes = survey.probes
	while water([survey.points[0].x, survey.points[0].z]).is_empty() and Time.get_ticks_usec() - started < 20000000:
		await get_tree().process_frame
	check(review.stations.size() == 3 and review.stations == survey.points, "样板测点未真正替换为三站")
	check(water([survey.points[0].x, survey.points[0].z]).get("island_body", false), "未加载 1 号岛 ZIB1")
	if not results.failures.is_empty():
		finish()
		return
	results.ready_wait_ms = (Time.get_ticks_usec() - started) / 1000.0
	results.scene_load_ms = (Time.get_ticks_usec() - review.started_usec) / 1000.0
	results.native_reference = survey.native_timing
	for i in 3:
		var p: Dictionary = survey.points[i]
		var t := Time.get_ticks_usec()
		var arrived: bool = review.visit_station(i)
		var elapsed := (Time.get_ticks_usec() - t) / 1000.0
		var foot := player.global_position
		check(arrived and world.is_ready_at(foot), "第 %d 站瞬移返回时碰撞未就绪" % (i+1))
		check(elapsed < 250.0, "第 %d 站完整 80 m 同步瞬移耗时 %.3f ms，超出 250 ms" % [i+1,elapsed])
		var nearby_ready := true
		for dx in [-36.,0.,36.]:
			for dz in [-36.,0.,36.]:
				nearby_ready = nearby_ready and world.is_ready_at(foot+Vector3(dx,0.,dz))
		check(nearby_ready,"第 %d 站四周 ±36 m 的碰撞未全部就绪" % (i+1))
		await get_tree().physics_frame
		await get_tree().physics_frame
		var hit := ray(foot, player)
		var h := world.get_surface_height(foot.x, foot.z)
		var ray_error: float = abs(hit.position.y - h) if hit.has("position") else INF
		check(ray_error < .05, "第 %d 站物理射线差 %.4f m" % [i+1, ray_error])
		var reading := world.get_river_at(p.x,p.z)
		var dry_foot := world.get_river_at(foot.x,foot.z)
		if i==1:
			results.peninsula_has_water_mesh=water_mesh_covers(probes.peninsula)
			check(not results.peninsula_has_water_mesh,"非凸湖湾的干半岛上有水面三角形")
		var source_error: float = abs(reading.get("bed", INF) - float(p.natural_bed))
		check(source_error < .001, "第 %d 站床高与 C++ 原生采样不符" % (i+1))
		check(not dry_foot.get("wet", true), "第 %d 站落脚点不是干地" % (i+1))
		results.stations.append({"name": p.name, "teleport_ms": elapsed, "collision_error_m": ray_error,
			"source_bed_error_m": source_error, "reading": reading, "foot": dry_foot,"surrounding_ready":nearby_ready})
	var deep: Dictionary = results.stations[0].reading
	var lake: Dictionary = results.stations[1].reading
	check(deep.get("depth", 0.) > 3.0 and not deep.get("lake", true), "主河独立深潭不足 3 m")
	check(lake.get("lake", false) and lake.get("depth", 0.) > .5, "湖盆测点不足 0.5 m")
	var peninsula := water(probes.peninsula)
	check(peninsula.get("land", false) and not peninsula.get("wet", true), "非凸湖湾的干半岛被淹")
	results.peninsula = peninsula
	var cliff: Dictionary = survey.points[2]
	var g := world.get_geology_at(cliff.x, probes.cliff_geology_y, cliff.z)
	var soil := world.get_earth_facts_at(cliff.x,cliff.z,player.global_position)
	check(soil.get("soil_depth", -1.) == 0. and g.get("inside_island", false) and
		g.get("tensile_mpa", 0.) >= 6., "崖面不是零覆土坚硬基岩")
	results.cliff = {"soil":soil, "geology":g}
	var cv: Array = probes.cavity
	var cavity := world.get_geology_at(cv[0],cv[1],cv[2])
	check(cavity.get("cavity_id", -1) >= 0, "未命中已知溶洞中心")
	results.cavity = cavity
	results.strata = []
	for expected in probes.strata:
		var actual := world.get_geology_at(expected.x,expected.y,expected.z)
		check(actual.get("inside_island", false) and actual.get("mat", -1) == expected.mat, "地层点查与源数据不同")
		results.strata.append(actual)
	results.nonzero_macro_strata = probes.nonzero_macro_strata
	check(results.strata.size() >= 5, "验收源岛没有提供五种可点查的地层材料")

	var shelf := water(probes.terrace)
	var shelf_soil := world.get_earth_facts_at(probes.terrace[0],probes.terrace[1],player.global_position)
	check(shelf_soil.get("soil_depth", 0.) >= .5 and not shelf.get("wet", true) and
		shelf.get("puddle_weight", -1.) == 0., "图 1 固定点是微凸地，不能画实水或雨洼")
	var puddle := water(probes.puddle)
	check(not puddle.get("wet", true) and puddle.get("puddle_weight",0.) >= .55, "邻近低渗微凹台地的大雨雨洼太弱")
	results.puddle = puddle
	results.terrace = {"reading":shelf, "soil":shelf_soil.get("soil_depth",-1.)}

	check(review.visit_station(0), "返回深潭干岸失败")
	focus = player.global_position
	await get_tree().physics_frame
	await get_tree().physics_frame
	var original_hit := ray(focus,player)
	var pool: Dictionary = survey.points[0]
	var e: Array = probes.edit
	var edit_key := Vector2i(floori(float(e[0])/512.),floori(float(e[1])/512.))
	var edit_tile := "River_%d_%d" % [edit_key.x,edit_key.y]
	var needed_revision := 0
	for day in [72, 85, 94, 85]:
		var before_node := world.get_node_or_null(edit_tile)
		if before_node:
			needed_revision = int(before_node.get_meta("water_revision",0))+1
		clock.calendar_shift = day - clock.calendar_start
		var t := Time.get_ticks_usec()
		world.prepare_at(focus,0.0)
		var elapsed := (Time.get_ticks_usec()-t)/1000.0
		if before_node:
			check(world.get_node_or_null(edit_tile)==before_node,"换日先移除了当前深潭的水面")
		var creek := water(probes.ephemeral)
		var pond := world.get_river_at(pool.x,pool.z)
		var terrace := water(probes.puddle)
		check(abs(pond.get("source_calendar_day",-1.)-(day+.3125)) < .00001, "没有切到第 %d 天" % day)
		check(world.is_ready_at(focus), "第 %d 天换日丢了脚下碰撞" % day)
		await get_tree().physics_frame
		var after_hit := ray(focus,player)
		check(original_hit.has("rid") and after_hit.get("rid") == original_hit.rid, "第 %d 天换日替换了原碰撞体" % day)
		if day == 72:
			check(creek.get("ephemeral",false) and creek.get("depth",-1.) == 0. and not creek.get("wet",true) and
				terrace.get("puddle_weight",-1.) == 0. and pond.get("depth",0.) > 2.8, "枯水期山溪、台地或深潭错误")
		if day == 85:
			check(creek.get("ephemeral",false) and creek.get("depth",0.) >= .08 and creek.get("wet",false), "大雨日山溪未起流")
		if day == 94:
			check(pond.get("total_outflow_m3s",0.) > 0. and is_finite(creek.get("depth",NAN)) and
				pond.get("total_outflow_m3s",INF) < results.days["85"].pool.total_outflow_m3s, "退水日出流未回落")
		var sample := {"day":day,"prepare_ms":elapsed,"creek":creek,"pool":pond,"terrace":terrace}
		results.sequence.append(sample)
		if not results.days.has(str(day)):
			results.days[str(day)] = sample

	var wait_started := Time.get_ticks_usec()
	var prepared := world.get_node_or_null(edit_tile)
	while (not prepared or int(prepared.get_meta("water_revision",-1))<needed_revision) and Time.get_ticks_usec()-wait_started<5000000:
		await get_tree().process_frame
		prepared=world.get_node_or_null(edit_tile)
	var wait_ms := (Time.get_ticks_usec()-wait_started)/1000.
	check(prepared and int(prepared.get_meta("water_revision",-1))>=needed_revision,"挖掘前当前历日的天然水块没有流式挂载")
	var initial := water(e)
	var untouched := Vector3(25447.29,0,-28034.33)
	var before_collision := ray(untouched,player)
	var start_edit := Time.get_ticks_usec()
	check(world.set_edit_step_at(e[0],e[1],-6), "下挖 3 m 未接受")
	var edit_ms := (Time.get_ticks_usec()-start_edit)/1000.0
	check(edit_ms<35.,"单格挖土 %.3f ms，超出 35 ms" % edit_ms)
	var dug := water(e)
	var coverage := water_mesh_covers(e)
	check(abs(world.get_surface_height(e[0],e[1])-initial.get("bed",0.)+3.) < .0001 and
		dug.get("depth",0.) > .1 and coverage, "挖地后水深或实挂水网格没有漫入")
	await get_tree().physics_frame
	await get_tree().physics_frame
	var after_collision := ray(untouched,player)
	var untouched_delta := absf(after_collision.position.y-before_collision.position.y) if before_collision and after_collision else INF
	check(untouched_delta<0.0001,"岸边挖掘改变了同片未编辑河槽的实际碰撞高程")
	check(world.set_edit_step_at(e[0],e[1],0) and not water(e).get("wet",true), "恢复挖掘后未退水")
	results.edit = {"before":initial,"after":dug,"water_mesh_covers":coverage,"milliseconds":edit_ms,
		"natural_mesh_wait_ms":wait_ms,"untouched_collision_delta_m":untouched_delta}

	var dam: Dictionary = probes.dam
	var baseline := water(dam.probe)
	var t_dam := Time.get_ticks_usec()
	check(world.set_hydraulic_overrides(1,[{"reach_id":dam.reach_id,"station_id":dam.station_id,
		"crest_elev_m":dam.crest_elev_m}]), "抬堰覆写未接受")
	var dam_ms := (Time.get_ticks_usec()-t_dam)/1000.0
	var raised := water(dam.probe)
	check(raised.get("level",-INF) > baseline.get("level",INF)+.4, "抬堰后上游水位没有升高")
	check(not world.set_hydraulic_overrides(1,[{"reach_id":dam.reach_id,"station_id":-1}]) and
		water(dam.probe).get("level") == raised.get("level"), "坏水工输入覆盖了有效状态")
	for illegal in [{"crest_elev_m":1.0e25},{"source_sink_m3s":-10001.0}]:
		illegal.reach_id=dam.reach_id
		illegal.station_id=dam.station_id
		check(not world.set_hydraulic_overrides(1,[illegal]) and water(dam.probe).get("level") == raised.get("level"),
			"超量程水工输入覆盖了有效状态")
	check(world.set_hydraulic_overrides(1,[]) and abs(water(dam.probe).get("level",INF)-baseline.get("level",-INF)) < .0001,
		"清空水工覆写后天然水位未恢复")
	results.hydraulic = {"before":baseline,"after":raised,"milliseconds":dam_ms}
	var narrow: Array = probes.narrow
	var narrow_water := water(narrow)
	world.prepare_at(Vector3(narrow[0],narrow_water.get("bed",0.),narrow[1]),80.)
	var narrow_mesh := water_mesh_covers(narrow)
	check(narrow_water.get("ephemeral",false) and narrow_water.get("depth",0.)>.2 and narrow_mesh,
		"52 号窄山溪的真实湿槽未被网格覆盖")
	results.narrow = {"reading":narrow_water,"mesh_covers":narrow_mesh}
	var fixed: Array = probes.terrace
	var dry_before := world.get_surface_height(fixed[0],fixed[1])
	check(world.set_edit_step_at(fixed[0],fixed[1],-60),"未接受 -30 m 干地试挖")
	var dry_after := water(fixed)
	check(abs(dry_after.get("bed",dry_before)-dry_before+30.)<.001 and dry_after.get("depth",-1.)==0. and
		not dry_after.get("wet",true), "无源哨兵被错误当作地表水")
	results.dry_excavation=dry_after
	check(world.set_edit_step_at(fixed[0],fixed[1],0),"干地试挖未恢复")

	var neighbor: Array = probes.neighbor
	var h0 := world.get_surface_height(neighbor[0],neighbor[1])
	check(world.get_island_at(neighbor[0],neighbor[1]) == 0 and is_finite(h0) and
		not water(neighbor).get("island_body",false), "同群 0 号邻岛未保留原地形")
	results.neighbor = {"height":h0}

	var shift := clock.calendar_shift
	var previous_day := float(water([pool.x,pool.z]).get("source_calendar_day",-1.))
	clock.calendar_shift += 336
	world.prepare_at(focus,0.)
	var next_year := world.get_weather_at(pool.x,pool.z)
	var future_water := water([pool.x,pool.z])
	check(next_year.get("watershed_source_year",-1)==1 and
		absf(float(future_water.get("source_calendar_day",-1.))-previous_day-336.)<.0001,
		"跨年后的可见天气与 ZIB1 水情未同步")
	clock.calendar_shift=shift
	world.prepare_at(focus,0.)
	check(world.get_weather_at(pool.x,pool.z).get("watershed_source_year",-1)==0,
		"返回旧历年后未恢复同年的可见天气")
	results.cross_year={"weather_year":next_year.get("watershed_source_year",-1),
		"water_day":future_water.get("source_calendar_day",-1.)}
	var map := get_tree().root.find_child("Map",true,false) as WorldMap
	if map:
		map.show()
		world.map_refresh_panel(map,false)
		world.map_fill_panel(map)
		world.map_refresh_panel(map,false)
		var map_reading := map.get_water_reading(pool.x,pool.z)
		results.map = map_reading
		results.map.replayed_setup_with_live_pool=true
		check(abs(map_reading.get("bed_m",INF)-deep.bed)<.001 and map_reading.get("mapped",false), "M 地图未读取深潭的 ZIB1 水面")
		map.hide()
	else:
		check(false,"样板未创建 M 地图面板")

	var stream := scene.get_node_or_null("GroupStream") as GroupStream
	var deadline := Time.get_ticks_usec() + 15000000
	while stream and not stream.is_ready() and Time.get_ticks_usec() < deadline:
		await get_tree().process_frame
	var handed_off := stream != null and stream.is_ready() and stream.get_anchor_node() == 6068
	check(handed_off,"GroupStream 未接管 6068 锚群的营造账")
	if handed_off:
		await get_tree().physics_frame
		await get_tree().physics_frame
		(scene as Expedition).is_inside_house()
	results.anchor_works_handoff=handed_off
	finish()
