extends SceneTree
## 复用生产场景及 Alt 数字键入口。无头按固定物理步进测实际墙钟，GPU 不限帧且不关闭任何场景层。

var world: World
var player: Player
var review: Node
var clock: WorldClock
var gpu := false
var output := ""
var results := {}
var view: RID


class Stopwatch extends Node:
	var early = 0
	var after_process = 0
	var after_deferred = 0
	var phys = 0
	var after_physics = 0
	func _process(_delta):
		after_process = Time.get_ticks_usec()
		later.call_deferred()
	func later():
		after_deferred = Time.get_ticks_usec()
	func _physics_process(_delta):
		after_physics = Time.get_ticks_usec()
var sw := Stopwatch.new()


func _initialize() -> void:
	run.call_deferred()


func stats(a: Array) -> Dictionary:
	var v := a.duplicate()
	v.sort()
	var total := 0.
	var slow := 0
	for x in v:
		total += x
		if x > 25.0:
			slow += 1
	return {"n":v.size(),"mean_ms":total/v.size(),"p50_ms":v[ceili(v.size()*.5)-1],
		"p95_ms":v[ceili(v.size()*.95)-1],"max_ms":v.back(),"over25":slow,"samples_ms":a}


func inventory() -> Dictionary:
	var stack := [current_scene]
	var groups := {}
	var shapes := {}
	var terrain := {}
	var water_lods := {}
	var casters := {}
	var cam := root.get_camera_3d().global_position
	while not stack.is_empty():
		var obj: Node = stack.pop_back()
		stack.append_array(obj.get_children())
		if obj is CollisionShape3D:
			var owner_name := str(obj.get_parent().get_parent().name).get_slice("_",0)
			if owner_name.begins_with("@"):
				owner_name = owner_name.get_slice("@",1)
			shapes[owner_name] = shapes.get(owner_name,0)+1
			continue
		var mesh: Mesh
		var instances := 1
		var name := str(obj.name)
		var kind := "other"
		if obj is MeshInstance3D:
			mesh = obj.mesh
			if str(obj.get_parent().name).begins_with("Tile_") or name.begins_with("Tile_"):
				kind = "ground"
			elif name.begins_with("River_"):
				kind = "water"
		elif obj is MultiMeshInstance3D and obj.multimesh:
			mesh = obj.multimesh.mesh
			instances = obj.multimesh.instance_count if obj.multimesh.visible_instance_count < 0 else obj.multimesh.visible_instance_count
			if str(obj.get_parent().name).begins_with("FarTrees_"):
				kind = "far_trees"
			elif str(obj.get_parent().name).begins_with("Scatter_"):
				kind = "scatter"
		if not mesh or instances == 0:
			continue
		if kind == "other":
			var path := str(current_scene.get_path_to(obj))
			kind = "proxy" if "/Proxy/" in path else path.get_slice("/",0)
		var calls := mesh.get_surface_count()
		var tris := 0
		if mesh is ArrayMesh:
			for s in calls:
				var indices: int = mesh.surface_get_array_index_len(s)
				tris += (indices if indices else mesh.surface_get_array_len(s))/3
		else:
			tris = mesh.get_faces().size()/3
		tris *= instances
		var d := cam.distance_to((obj as Node3D).global_transform * obj.get_aabb().get_center())
		var visible: bool = obj.is_visible_in_tree() and d >= obj.visibility_range_begin and (obj.visibility_range_end == 0 or d <= obj.visibility_range_end)
		if obj.cast_shadow != GeometryInstance3D.SHADOW_CASTING_SETTING_OFF:
			var owner_kind := kind
			if kind == "SiteStream":
				var path := str(current_scene.get_path_to(obj))
				owner_kind = "village_"+path.get_slice("/",2) if path.count("/") > 3 else path.get_slice("/",1).left(7)
			if not casters.has(owner_kind):
				casters[owner_kind] = [0,0,0]
			casters[owner_kind][0] += 1
			casters[owner_kind][1] += int(visible)
			casters[owner_kind][2] += int(visible and d<=560.)
		if kind == "water":
			if obj.get_meta("near_water_only",false):
				push_error("稳态仍有首批近水未被完整水块接替")
			var lod: int = obj.get_meta("water_lod",0)
			if not water_lods.has(lod):
				water_lods[lod] = {"blocks":0,"faces":0,"material":""}
			water_lods[lod].blocks += 1
			water_lods[lod].faces += tris
			water_lods[lod].material = mesh.surface_get_material(0).shader.resource_path
		if kind == "ground":
			var layer := str(obj.get_parent().name).get_slice("_",1)
			if not terrain.has(layer):
				terrain[layer] = {"peak":0,"faces":0,"count":0}
			terrain[layer].peak = maxi(terrain[layer].peak,tris)
			terrain[layer].faces += tris
			terrain[layer].count += 1
		for key in [kind,"total"]:
			if not groups.has(key):
				groups[key] = {"nodes":0,"shadows":0,"calls":0,"triangles":0,"peak":0,"in_range_shadows":0,"in_range_calls":0,"in_range_triangles":0}
			var g: Dictionary = groups[key]
			g.nodes += 1
			g.shadows += int(obj.cast_shadow != GeometryInstance3D.SHADOW_CASTING_SETTING_OFF)
			g.calls += calls
			g.triangles += tris
			g.peak = maxi(g.peak,tris)
			if visible:
				g.in_range_shadows += int(obj.cast_shadow != GeometryInstance3D.SHADOW_CASTING_SETTING_OFF)
				g.in_range_calls += calls
				g.in_range_triangles += tris
	var count := 0
	for n in shapes.values():
		count += n
	return {"casters":casters,"water_lods":water_lods,"terrain":terrain,"groups":groups,"collision_shapes":count,"by_owner":shapes,"pending":world.get_pending_count()}


func measure(frames: int, switch_to := -1, until_settled := false) -> Dictionary:
	world.reset_stream_meter()
	var times := []
	var device := []
	var render_cpu := []
	var counters := []
	var totals := []
	var pipelines := []
	var slow := []
	var stable := 0
	var rivers := world.get_river_chunk_count()
	var started := Time.get_ticks_usec()
	var deadline := started + 90000000
	if switch_to >= 0:
		review.request_station(switch_to)
	# 近水与完整碰撞可能晚于第 120 帧。连续记录到稳态，不能在等待读盘时漏计峰值。
	while times.size() < frames or (until_settled and stable < 60):
		var j := times.size()
		await process_frame
		var now := Time.get_ticks_usec()
		var elapsed := (now-started)*.001
		times.append(elapsed)
		started = now
		if gpu:
			device.append(RenderingServer.viewport_get_measured_render_time_gpu(view))
			render_cpu.append(RenderingServer.viewport_get_measured_render_time_cpu(view))
			var row := []
			for pass_type in [RenderingServer.VIEWPORT_RENDER_INFO_TYPE_VISIBLE,RenderingServer.VIEWPORT_RENDER_INFO_TYPE_SHADOW,RenderingServer.VIEWPORT_RENDER_INFO_TYPE_CANVAS]:
				row.append(RenderingServer.viewport_get_render_info(view,pass_type,RenderingServer.VIEWPORT_RENDER_INFO_PRIMITIVES_IN_FRAME))
				row.append(RenderingServer.viewport_get_render_info(view,pass_type,RenderingServer.VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME))
			counters.append(row)
			totals.append([RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_TOTAL_PRIMITIVES_IN_FRAME),
				RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_TOTAL_DRAW_CALLS_IN_FRAME)])
			var compiles := [RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_PIPELINE_COMPILATIONS_CANVAS),
				RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_PIPELINE_COMPILATIONS_MESH),
				RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_PIPELINE_COMPILATIONS_SURFACE),
				RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_PIPELINE_COMPILATIONS_DRAW),
				RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_PIPELINE_COMPILATIONS_SPECIALIZATION)]
			if pipelines.is_empty() or pipelines.back()[1] != compiles:
				pipelines.append([j,compiles])
		if elapsed > 10. and not gpu or elapsed > 25.:
			var k := Engine.get_process_frames()
			# 时间点均相对本帧起点。无头每帧一次物理步进，GPU 模式物理步数不定。
			var prev := now - roundi(elapsed * 1000.)
			var stages := [sw.after_process,sw.after_deferred,sw.phys,sw.after_physics,sw.early,now]
			slow.append([j,elapsed,world.get_stream_frame(k-1),world.get_stream_frame(k),stages.map(func(v): return (v-prev)*.001)])
		if until_settled and times.size() >= frames:
			stable = stable+1 if review.completed_request == review.request_serial and world.get_pending_count()==0 and world.is_ready_at(player.global_position) and world.get_river_chunk_count()==rivers else 0
			rivers = world.get_river_chunk_count()
			if now >= deadline:
				push_error("切站后未达稳态")
				quit(1)
				break
	var result := stats(times)
	result.stream = world.get_stream_totals()
	result.slow = slow
	if switch_to >= 0:
		if review.completed_request != review.request_serial or not world.is_ready_at(player.global_position):
			push_error("切站未落地")
		result.visit_ms = review.last_visit_ms
		result.response_ms = review.last_response_ms
		result.request_day = review.last_request_day
		var station: Dictionary = review.stations[switch_to]
		result.source_day = world.get_river_at(station.x,station.z).get("source_calendar_day",-1.0)
		if absf(result.request_day-result.source_day) > 1.e-8:
			push_error("落点水情与请求时刻不符")
	if gpu:
		result.gpu = stats(device)
		result.render_cpu = stats(render_cpu)
		result.fps = 1000./result.mean_ms
		result.primitives_calls_visible_shadow_canvas = counters
		result.engine_primitives_calls = totals
		result.pipeline_changes = pipelines
	return result


func save_result(label: String, row: Dictionary) -> void:
	results[label] = row
	var file := FileAccess.open(output,FileAccess.WRITE)
	file.store_string(JSON.stringify(results,"\t",true,true) + "\n")
	file.close()
	print(label, " p50/p95/max ", [row.p50_ms,row.p95_ms,row.max_ms]," >25 ",row.over25," visit ",row.get("visit_ms",0)," gpu ",row.get("gpu",{}).get("p95_ms",0))
	if row.has("structure"):
		print(row.structure.groups, " shapes ",row.structure.collision_shapes)
	print(row.stream)


func run() -> void:
	gpu = DisplayServer.get_name() != "headless"
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--perf-output="):
			output = arg.trim_prefix("--perf-output=")
	if output.is_empty():
		quit(1)
		return
	sw.process_priority=9999
	sw.process_physics_priority=9999
	root.add_child(sw)
	process_frame.connect(func(): sw.early=Time.get_ticks_usec())
	physics_frame.connect(func(): sw.phys=Time.get_ticks_usec())
	clock = root.get_node("GameClock")
	clock.paused = true
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn") != OK:
		quit(1)
		return
	while not current_scene:
		await process_frame
	world = current_scene.get_node("World")
	review = current_scene.get_node("Review")
	player = current_scene.get_node("Player")
	while not (world.is_loaded() and current_scene.can_process()):
		await process_frame
	await process_frame
	view = root.get_viewport_rid()
	if gpu:
		RenderingServer.viewport_set_measure_render_time(view,true)
	results.config = {"gpu":gpu,"device":RenderingServer.get_video_adapter_name() if gpu else "headless","size":[root.size.x,root.size.y],"physics_hz":Engine.physics_ticks_per_second,"spawn":inventory()}
	for day in ([85,94] if gpu else [85]):
		if day != 85:
			clock.calendar_shift = day - clock.calendar_start
			world.prepare_at(player.global_position,0.)
		for station in [0,3]:
			var label := "day%d_station%d" % [day,station+1]
			var landing := await measure(120,station,true)
			save_result(label+"_switch",landing)
			current_scene.get_node("Atmosphere").snap()
			for j in 45:
				await process_frame
			var row := await measure(120)
			row.structure = inventory()
			row.calendar = clock.get_calendar_day()
			var pos := player.global_position
			row.camera = root.get_camera_3d().global_position
			row.weather = world.get_weather_at(pos.x,pos.z)
			row.source = world.get_river_at(review.stations[station].x,review.stations[station].z)
			save_result(label,row)
			if gpu:
				await RenderingServer.frame_post_draw
				root.get_texture().get_image().save_png(output.get_basename()+"_"+label+".png")
	if not gpu:
		clock.paused = false
		for j in [1,2,3,0]:
			var switched := await measure(120,j)
			save_result("switch_"+str(j+1),switched)
		var start := player.global_position
		Input.action_press("move_back")
		var walk := await measure(360)
		Input.action_release("move_back")
		walk.distance_m = start.distance_to(player.global_position)
		save_result("walk",walk)
	# 热切站或步行结束时仍可能有后台模型和延迟释放。先让场景正常退树，
	# 用一个空帧收完退出通知，不把清理耗时计入已落盘的采样窗口。
	current_scene.queue_free()
	await process_frame
	await process_frame
	quit(0)
