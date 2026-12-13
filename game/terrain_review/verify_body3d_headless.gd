extends Node

var report_path: String
var results := {"stations": [], "days": {}, "sequence": [], "failures": []}
var world: World
var focus: Vector3
var probes: Dictionary
var install_usec := 0
var rebuilt_usec := 0


func _ready() -> void:
	# Review 排在场景数据节点之前。分别记录安装完成和 rebuilt 回调结束。
	var home := get_node("../../World") as World
	if home.async_load:
		home.rebuilt.connect(func(): install_usec=Time.get_ticks_usec(), CONNECT_ONE_SHOT)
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


func water_chunk(p: Array) -> Vector2i:
	return Vector2i(floori(float(p[0]) / 512.0), floori(float(p[1]) / 512.0))


func water_surfaces(chunk: Vector2i) -> Array:
	var node := world.get_node_or_null("River_%d_%d" % [chunk.x, chunk.y]) as MeshInstance3D
	var surfaces := []
	if node and node.mesh:
		for surface in node.mesh.get_surface_count():
			surfaces.append(node.mesh.surface_get_arrays(surface))
	return surfaces


func water_mesh_hits(p: Array, chunk: Vector2i, surfaces: Array) -> Vector2:
	var x := float(p[0])
	var z := float(p[1])
	var point := Vector2(x - chunk.x * 512.0, z - chunk.y * 512.0)
	var hits := Vector2.ZERO
	for arrays in surfaces:
		var vertices: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
		var indices: PackedInt32Array = arrays[Mesh.ARRAY_INDEX]
		for i in range(0, indices.size(), 3):
			var a := vertices[indices[i]]
			var b := vertices[indices[i+1]]
			var c := vertices[indices[i+2]]
			var av := Vector2(a.x,a.z)
			var bv := Vector2(b.x,b.z)
			var cv := Vector2(c.x,c.z)
			var area := (bv-av).cross(cv-av)
			if area <= 0.0000001:
				continue
			var u := (cv-bv).cross(point-bv)
			var v := (av-cv).cross(point-cv)
			var w := (bv-av).cross(point-av)
			# 半开边归属，普通相邻三角形共边只计算一次。
			if owns_edge(u,bv,cv) and owns_edge(v,cv,av) and owns_edge(w,av,bv):
				hits.x += 1
				hits.y = (a.y*u+b.y*v+c.y*w)/area
	return hits


func owns_edge(side: float, a: Vector2, b: Vector2) -> bool:
	return side > 0.00001 or (absf(side) <= 0.00001 and (a.y < b.y or (a.y == b.y and a.x < b.x)))


func water_mesh_covers(p: Array) -> bool:
	var k := water_chunk(p)
	return water_mesh_hits(p,k,water_surfaces(k)).x > 0


func verify_island_mesh(regression: Dictionary) -> void:
	var blocks := {}
	var sources := [regression.lakes, regression.mouths, regression.windows]
	var wet_mouths := 0
	var dry_mouths := 0
	var outer_count := 0
	for kind in sources.size():
		for entry in sources[kind]:
			var wet: Array = entry.water
			if kind == 1:
				wet_mouths += int(not wet.is_empty())
				dry_mouths += int(wet.is_empty())
				if wet.is_empty():
					check(entry.dry.size() == entry.tested and entry.tested > 0, "空的河湖口没有抽到源断面")
					for p: Array in entry.dry:
						check(water(p).get("depth",1.) < .12, "空河湖口在游戏端显示成湿点")
			else:
				check(not wet.is_empty(), "湖盆或截图区缺少湿点")
			var stride := maxi(1, ceili(float(wet.size()) / (48.0 if kind == 2 else 8.0)))
			var selected := []
			for i in range(0, wet.size(), stride):
				selected.append(wet[i])
			if kind == 0:
				selected.append_array(entry.outer)
				outer_count += entry.outer.size()
			for p: Array in selected:
				var key := water_chunk(p)
				if not blocks.has(key):
					blocks[key] = []
				blocks[key].append([p,kind == 2])
	check(not regression.lakes.is_empty() and wet_mouths > 0 and regression.windows.size() == 2,
		"全岛湖盆、河湖口或截图窗口测点不完整")
	var checked := 0
	var missing := 0
	var overlap := 0
	var worst_stage := 0.0
	var worst_window_stage := 0.0
	var single_surface_blocks := 0
	var water_vertices := 0
	var water_indices := 0
	var transitions := 0
	for k in blocks:
		var points: Array = blocks[k]
		var first: Array = points[0][0]
		# 逐点走访时已有远景块也要升级，保留近水材质和四通道原断言。
		var previous := world.get_node_or_null("River_%d_%d" % [k.x,k.y])
		if not previous or previous.get_meta("water_lod",0) != 0 or water_surfaces(k).is_empty():
			world.prepare_at(Vector3(first[0],world.get_surface_height(first[0],first[1]),first[1]),0.01)
		var surfaces := water_surfaces(k)
		var node := world.get_node_or_null("River_%d_%d" % [k.x, k.y]) as MeshInstance3D
		if surfaces.size() == 1 and node:
			check(node.get_meta("water_lod",0)==0, "实挂水块 %s 未切回精细档" % k)
			var mat := node.mesh.surface_get_material(0) as ShaderMaterial
			var attributes = surfaces[0][Mesh.ARRAY_CUSTOM0]
			var vertex_count: int = surfaces[0][Mesh.ARRAY_VERTEX].size()
			if mat and mat.shader and mat.shader.resource_path == "res://shaders/island_water.gdshader" and \
					attributes is PackedFloat32Array and attributes.size() == vertex_count * 4:
				single_surface_blocks += 1
				water_vertices += vertex_count
				water_indices += surfaces[0][Mesh.ARRAY_INDEX].size()
				for i in range(2, attributes.size(), 4):
					if attributes[i] > 0.0 and attributes[i] < 1.0 and attributes[i+1] > 0.0:
						transitions += 1
		for entry in points:
			var p: Array = entry[0]
			var sample := water(p)
			var hits := water_mesh_hits(p,k,surfaces)
			var stage_error := absf(sample.get("level",0.)-float(p[2]))
			check(sample.get("depth",0.) >= .12-0.000001 and stage_error < .001,
				"点查偏离上游湿点 %.3f, %.3f" % [p[0],p[1]])
			missing += int(hits.x == 0)
			overlap += int(hits.x > 1)
			if hits.x == 1:
				var error := absf(hits.y-float(p[2]))
				worst_stage = maxf(worst_stage,error)
				if entry[1]:
					worst_window_stage = maxf(worst_window_stage,error)
			checked += 1
	# 干漫滩验收读实际挂载的地面颜色通道，非点查重新计算的权重。
	var grass := 0
	var grass_total := 0
	for entry in regression.windows:
		for p: Array in entry.meadow:
			var h := world.get_surface_height(p[0],p[1])
			world.prepare_at(Vector3(p[0],h,p[1]),0.01)
			grass_total += 1
			grass += int(water(p).get("depth",1.) == 0. and meadow_vertex(Vector3(p[0],h,p[1])))
	check(missing == 0 and overlap == 0, "实挂河湖网格 %d 点缺水、%d 点重叠" % [missing,overlap])
	check(single_surface_blocks == blocks.size(), "实挂水块缺少统一水面、材质或四通道属性")
	check(water_indices > water_vertices and transitions > 0, "实挂水面缺少共享顶点或动静水过渡")
	check(worst_window_stage < .5, "截图窗口的实挂网格出现脱离源水位的断崖")
	check(grass_total > 0 and grass == grass_total, "实际地面网格的干漫滩缺少季相草本")
	results.island_regression = {"lakes":regression.lakes.size(),"wet_mouths":wet_mouths,"dry_mouths":dry_mouths,
		"blocks":blocks.size(),"wet_points":checked,"outer_lake_points":outer_count,"uncovered":missing,"overlap":overlap,
		"single_surface_blocks":single_surface_blocks,"vertices":water_vertices,"indices":water_indices,
		"transition_vertices":transitions,
		"mesh_stage_error_m":worst_stage,"window_stage_error_m":worst_window_stage,
		"meadow_points":grass,"meadow_candidates":grass_total}


func meadow_vertex(p: Vector3) -> bool:
	for tile in world.get_children():
		if not str(tile.name).begins_with("Tile_"):
			continue
		var local: Vector3 = tile.to_local(p)
		for child in tile.get_children():
			if not child is MeshInstance3D or not child.mesh:
				continue
			var box: AABB = child.mesh.get_aabb().grow(.002)
			if not box.has_point(local):
				continue
			var arrays: Array = child.mesh.surface_get_arrays(0)
			var verts: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
			var season: PackedByteArray = arrays[Mesh.ARRAY_CUSTOM0]
			var surface: PackedByteArray = arrays[Mesh.ARRAY_CUSTOM1]
			for i in verts.size():
				if verts[i].distance_squared_to(local) < .000004 and season[4*i] > 0 and surface[4*i+1] < 64:
					return true
	return false


# 从样板的内陆测站沿水平截线找真实的陆空边界。这里走海岸裁切回退，
# 同时要求崖壁可撞、崖内有支撑、崖外没有高程图补出的隐形地面。
func verify_rim(player: Node3D, origin: Vector3) -> void:
	results.rim = []
	var space := player.get_world_3d().direct_space_state
	for outward: Vector3 in [Vector3.LEFT,Vector3.FORWARD,Vector3.BACK]:
		var land := origin
		var air := land + outward*16.
		while is_finite(world.get_surface_height(air.x,air.z)) and air.distance_to(origin) < 65536.:
			land = air
			air += outward*16.
		check(not is_finite(world.get_surface_height(air.x,air.z)), "找不到岛缘")
		if is_finite(world.get_surface_height(air.x,air.z)):
			continue
		for i in 12:
			var mid := (land+air)*.5
			if is_finite(world.get_surface_height(mid.x,mid.z)):
				land = mid
			else:
				air = mid
		land.y = world.get_surface_height(land.x,land.z)
		check((get_parent().get_parent() as Expedition).teleport_to(land-outward*4.), "无法落在岛缘内侧")
		# 等物理空间接收新挂载的静态体，再从岛外朝内打射线。
		await get_tree().physics_frame
		await get_tree().physics_frame
		# WorldTerrain::body_sample 对低岸只保证 2 m 封边，取这段的中点。
		# 固定下移 8 m 会穿过薄岸下方的空气或先打到斜底壳。
		var cut := land-Vector3.UP
		var outside := cut+outward*4.
		var wall := space.intersect_ray(PhysicsRayQueryParameters3D.create(outside,cut-outward*4.,1,[player.get_rid()]))
		var void_hit := space.intersect_ray(PhysicsRayQueryParameters3D.create(outside+Vector3.UP*50.,outside-Vector3.UP*50.,1,[player.get_rid()]))
		var top := ray(land-outward*4.,player)
		check(wall and wall.normal.dot(outward) > 0. and absf(wall.normal.y) < .01, "岛缘缺少外向崖壁碰撞")
		check(not top.is_empty() and void_hit.is_empty(), "岛缘内侧缺顶面或虚空生成了隐形地面")
		results.rim.append({"edge":str(land),"top":not top.is_empty(),"void_clear":void_hit.is_empty(),
			"wall":str(wall.get("position")),"normal":str(wall.get("normal"))})


func run() -> void:
	var started := Time.get_ticks_usec()
	var review := get_parent()
	var scene := review.get_parent()
	world = scene.get_node("World")
	var player: Node3D = scene.get_node("Player")
	var clock := get_node("/root/GameClock") as WorldClock
	var survey: Dictionary = JSON.parse_string(FileAccess.get_file_as_string(review.package_dir.path_join("terrain_review.json")))
	probes = survey.probes
	results.before_deferred_ms=(started-review.started_usec)/1000.
	results.loading_frames=0
	results.max_loading_frame_ms=0.
	if world.async_load:
		world.rebuilt.connect(func(): rebuilt_usec=Time.get_ticks_usec(), CONNECT_ONE_SHOT)
	var previous := Time.get_ticks_usec()
	var controls_ready := false
	var tail: Array[float] = []
	# 群包、落地、启用控制分帧，计时须覆盖能够操作后的第一整帧。
	while world.async_load and Time.get_ticks_usec() - started < 20000000:
		await get_tree().process_frame
		var now := Time.get_ticks_usec()
		if install_usec>=previous and rebuilt_usec>=install_usec:
			results.install_frame_ms=(install_usec-previous)/1000.
			results.rebuilt_callbacks_ms=(rebuilt_usec-install_usec)/1000.
			results.after_rebuilt_ms=(now-rebuilt_usec)/1000.
		if world.is_loaded():
			tail.append((now-previous)/1000.)
		results.loading_frames+=1
		results.max_loading_frame_ms=maxf(results.max_loading_frame_ms,(now-previous)/1000.)
		previous=now
		if controls_ready:
			break
		controls_ready=world.is_loaded() and scene.can_process()
	results.activation_frames_ms=tail
	check(world.is_loaded() and scene.can_process(),"群包或角色未在限时内就绪")
	if not world.is_loaded():
		finish()
		return
	check(review.stations.size() == 4 and review.stations == survey.points, "样板未换成含入湖口的四站")
	check(water([survey.points[0].x, survey.points[0].z]).get("island_body", false), "未加载 1 号岛 ZIB1")
	if not results.failures.is_empty():
		finish()
		return
	results.ready_wait_ms = (Time.get_ticks_usec() - started) / 1000.0
	results.scene_load_ms = (Time.get_ticks_usec() - review.started_usec) / 1000.0
	results.native_reference = survey.native_timing
	var paged := int(survey.get("zib_version", 0)) == 5
	if paged:
		check(world.async_load and results.loading_frames>0, "v5 首次进场未让出主线程")
	var timed_only := OS.get_cmdline_user_args().has("--landings-only")
	results.calendar_start_day = clock.get_calendar_day()
	var limit := 50.0 if paged else 180.0
	for i in survey.points.size():
		var p: Dictionary = survey.points[i]
		var t := Time.get_ticks_usec()
		var requested_day := clock.get_calendar_day()
		var arrived: bool = review.visit_station(i)
		var elapsed := (Time.get_ticks_usec() - t) / 1000.0
		var foot := player.global_position
		check(arrived and world.is_ready_at(foot), "第 %d 站瞬移返回时碰撞未就绪" % (i+1))
		check(elapsed <= limit, "第 %d 站完整 80 m 同步瞬移耗时 %.3f ms，超过 %.0f ms" % [i+1,elapsed,limit])
		var nearby_ready := true
		for dx in [-36.,0.,36.]:
			for dz in [-36.,0.,36.]:
				nearby_ready = nearby_ready and world.is_ready_at(foot+Vector3(dx,0.,dz))
		check(nearby_ready,"第 %d 站四周 ±36 m 的碰撞未全部就绪" % (i+1))
		var ring: Array[Vector3] = []
		if paged:
			for radius in [40., 79.99]:
				for k in 48:
					var angle := TAU*k/48.
					var spot: Vector3 = foot+Vector3(cos(angle),0.,sin(angle))*radius
					check(world.is_ready_at(spot),"第 %d 站碰撞未覆盖 %s" % [i+1,spot])
					ring.append(spot)
		await get_tree().physics_frame
		await get_tree().physics_frame
		var physics_ms := (Time.get_ticks_usec()-t)/1000.
		var ring_hits := 0
		for spot in ring:
			if not ray(spot,player).is_empty():
				ring_hits += 1
		check(ring_hits==ring.size(),"第 %d 站落地圈物理射线只命中 %d/%d" % [i+1,ring_hits,ring.size()])
		var hit := ray(foot, player)
		var h := world.get_surface_height(foot.x, foot.z)
		var ray_error: float = abs(hit.position.y - h) if hit.has("position") else INF
		check(ray_error < .05, "第 %d 站物理射线差 %.4f m" % [i+1, ray_error])
		var reading := world.get_river_at(p.x,p.z)
		var dry_foot := world.get_river_at(foot.x,foot.z)
		if paged:
			check(absf(reading.get("source_calendar_day",-1.) - requested_day) < 1e-8,
				"第 %d 站水情与请求时刻不符" % (i+1))
		var visual_ms := 0.
		var full_ms := 0.
		var staged := false
		var handoff_frames := 0
		var visual_frames := 0
		var max_visual_frame_ms := 0.
		if paged and not timed_only and reading.get("wet",false):
			var wet_point := [p.x,p.z]
			while water_surfaces(water_chunk(wet_point)).is_empty() and Time.get_ticks_usec()-t<5000000:
				var last := Time.get_ticks_usec()
				await get_tree().process_frame
				visual_frames += 1
				max_visual_frame_ms = maxf(max_visual_frame_ms,(Time.get_ticks_usec()-last)/1000.)
			visual_ms = (Time.get_ticks_usec()-t)/1000.
			check(water_mesh_covers(wet_point),"第 %d 站流式水面未覆盖原生湿点" % (i+1))
			var chunk := water_chunk(wet_point)
			var path := "River_%d_%d" % [chunk.x,chunk.y]
			var water_node := world.get_node_or_null(path) as MeshInstance3D
			staged = water_node != null and water_node.get_meta("near_water_only",false)
			while is_instance_valid(water_node) and water_node.get_meta("near_water_only",false) and Time.get_ticks_usec()-t<5000000:
				var last := Time.get_ticks_usec()
				await get_tree().process_frame
				handoff_frames += 1
				max_visual_frame_ms = maxf(max_visual_frame_ms,(Time.get_ticks_usec()-last)/1000.)
				check(is_instance_valid(water_node) and water_node == world.get_node_or_null(path) and water_node.mesh != null,
					"第 %d 站近水交接时节点被移除" % (i+1))
			full_ms = (Time.get_ticks_usec()-t)/1000. if staged else visual_ms
			check(is_instance_valid(water_node) and not water_node.get_meta("near_water_only",false) and water_mesh_covers(wet_point),
				"第 %d 站完整水块没有接管湿点" % (i+1))
		if i==1 and not timed_only:
			results.peninsula_has_water_mesh=water_mesh_covers(probes.peninsula)
			check(not results.peninsula_has_water_mesh,"非凸湖湾的干半岛上有水面三角形")
			if probes.has("former_tip"):
				var tip := water(probes.former_tip.xz)
				tip.mesh = water_mesh_covers(probes.former_tip.xz)
				results.former_tip = tip
				check(tip.mesh and tip.wet and absf(tip.depth - probes.former_tip.depth_m) < .001,
					"旧半岛尖端与新湖岸水深或实挂水面不符")
		var source_error: float = abs(reading.get("bed", INF) - float(p.natural_bed))
		check(source_error < .001, "第 %d 站床高与 C++ 原生采样不符" % (i+1))
		check(not dry_foot.get("wet", true), "第 %d 站落脚点不是干地" % (i+1))
		results.stations.append({"name": p.name, "teleport_ms": elapsed, "ring_hits":ring_hits,
			"water_observed_ms":visual_ms, "collision_error_m": ray_error,
			"staged_water":staged,"full_water_ms":full_ms,"handoff_frames":handoff_frames,
			"requested_day":requested_day, "two_physics_frames_ms":physics_ms, "water_wait_frames":visual_frames,
			"max_water_wait_frame_ms":max_visual_frame_ms,
			"source_bed_error_m": source_error, "reading": reading, "foot": dry_foot,"surrounding_ready":nearby_ready})
	if timed_only:
		results.calendar_end_day = clock.get_calendar_day()
		if paged:
			check(results.calendar_end_day > results.calendar_start_day,"连续瞬移时岛历没有推进")
		finish()
		return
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
	if paged:
		# 观察正常流式交接，不能强制同步补块后再检查换日。
		var handoff_start := Time.get_ticks_usec()
		var landing_hit := ray(focus,player)
		while not world.find_children("Landing_*","StaticBody3D",false,false).is_empty() and Time.get_ticks_usec()-handoff_start<5000000:
			await get_tree().physics_frame
			check(world.is_ready_at(focus) and not ray(focus,player).is_empty(),"碰撞交接期间脚下悬空")
		check(world.find_children("Landing_*","StaticBody3D",false,false).is_empty(),"流式叶块未在限时内接管落地碰撞")
		await get_tree().physics_frame
		var stable_hit := ray(focus,player)
		check(landing_hit.has("position") and stable_hit.has("position") and
			absf(stable_hit.position.y-landing_hit.position.y)<.001,"流式交接改变了脚下碰撞高度")
		results.handoff_ms=(Time.get_ticks_usec()-handoff_start)/1000.
	var original_hit := ray(focus,player)
	var pool: Dictionary = survey.points[0]
	var e: Array = probes.edit
	var edit_key := Vector2i(floori(float(e[0])/512.),floori(float(e[1])/512.))
	var edit_tile := "River_%d_%d" % [edit_key.x,edit_key.y]
	var needed_revision := 0
	for day in [72, 85, 86, 87, 94, 177, 85]:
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
				creek.get("depth",INF) < results.days["85"].creek.depth, "退水日山溪水深未回落")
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
	var untouched := Vector3(probes.untouched[0],0,probes.untouched[1])
	var before_collision := ray(untouched,player)
	var cell := Vector3(e[0],0.,e[1])
	var before_cell := ray(cell,player)
	if paged:
		var bottom_ray := PhysicsRayQueryParameters3D.create(cell+Vector3.DOWN*10000.,
			cell+Vector3.UP*initial.bed,1,[player.get_rid()])
		var bottom := player.get_world_3d().direct_space_state.intersect_ray(bottom_ray)
		check(not bottom.is_empty() and bottom.normal.y < 0., "岛底向上射线未撞到底壳外侧")
		if bottom:
			results.bottom = {"y":bottom.position.y,"normal_y":bottom.normal.y}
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
	if paged:
		var dug_cell := ray(cell,player)
		check(world.set_edit_step_at(e[0],e[1],4),"单格填高 2 m 未接受")
		await get_tree().physics_frame
		await get_tree().physics_frame
		var filled_cell := ray(cell,player)
		check(before_cell and dug_cell and filled_cell,"挖填后缺少实体承重点")
		if before_cell and dug_cell and filled_cell:
			var cut := float(dug_cell.position.y-before_cell.position.y)
			var fill := float(filled_cell.position.y-before_cell.position.y)
			results.patch = {"cut_m":cut,"fill_m":fill}
			check(absf(cut+3.) < .001 and absf(fill-2.) < .001,"挖填的单格碰撞高差不符")
	check(world.set_edit_step_at(e[0],e[1],0) and not water(e).get("wet",true), "恢复挖掘后未退水")
	if paged and before_cell:
		await get_tree().physics_frame
		await get_tree().physics_frame
		var restored := ray(cell,player)
		check(restored and absf(restored.position.y-before_cell.position.y)<.001,"撤销改地后高程图未复原")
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
		"亚 2 m 窄山溪的真实湿槽未被网格覆盖")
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
		var first_reading := map.get_water_reading(pool.x,pool.z)
		var first_resources := map.has_resource_layer()
		world.map_fill_panel(map)
		world.map_refresh_panel(map,false)
		var map_reading := map.get_water_reading(pool.x,pool.z)
		check(first_reading == map_reading and first_resources == map.has_resource_layer(),
			"初次挂载与重新建图后的深潭读数或资源层不一致")
		results.opening_map = {"resources":first_resources, "matches_rebuild":first_reading == map_reading}
		results.map = map_reading
		results.map.replayed_setup_with_live_pool=true
		check(abs(map_reading.get("bed_m",INF)-deep.bed)<.001 and map_reading.get("mapped",false), "M 地图未读取深潭的 ZIB1 水面")
		results.calendar = []
		results.inlet = []
		var inlet: Dictionary = survey.points[3]
		for day in [85, 86, 87, 94]:
			clock.calendar_shift = day - clock.calendar_start
			world.prepare_at(focus, 0.)
			world.map_refresh_panel(map,false)
			var live := water([inlet.x,inlet.z])
			var mapped := map.get_water_reading(inlet.x,inlet.z)
			results.inlet.append({"day":day, "game":live, "map":mapped})
			check(live.get("lake",false) and mapped.get("mapped",false) and
				live.get("lake_id",-1)==25 and mapped.get("lake_id",-1)==25 and
				live.get("current_speed_m_s",INF)==0. and live.get("width",INF)==0. and
				absf(mapped.get("source_calendar_day",-1.)-day-.3125)<.00001 and
				absf(mapped.get("depth_m",INF)-live.get("depth",0.))<.001,
				"第 %d 天入湖口未按同一湖面读取游戏与 M 地图" % day)
		for year in [0, 1, 5, 6, 37, 800, 0]:
			var target_day: int = int(year) * 336 + 85
			clock.calendar_shift = target_day - clock.calendar_start
			var before := Time.get_ticks_usec()
			world.prepare_at(focus, 0.)
			var elapsed_ms := (Time.get_ticks_usec() - before) / 1000.
			var live := water([pool.x,pool.z])
			world.map_refresh_panel(map,false)
			var mapped := map.get_water_reading(pool.x,pool.z)
			results.calendar.append({"year":year, "prepare_ms":elapsed_ms, "game":live, "map":mapped})
			check(world.get_weather_at(pool.x,pool.z).get("watershed_source_year",-1)==year and
				absf(live.get("source_calendar_day",-1.)-target_day-.3125)<.00001 and
				absf(mapped.get("source_calendar_day",-1.)-target_day-.3125)<.00001 and
				absf(mapped.get("depth_m",INF)-live.get("depth",0.))<.001,
				"第 %d 年可见天气、实水与 M 地图不一致" % year)
		clock.calendar_shift = shift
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
	verify_island_mesh(survey.regression)
	if paged:
		await verify_rim(player,focus)
	finish()
