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
		for key in [kind,"total"]:
			if not groups.has(key):
				groups[key] = {"nodes":0,"shadows":0,"calls":0,"triangles":0,"peak":0,"in_range_calls":0,"in_range_triangles":0}
			var g: Dictionary = groups[key]
			g.nodes += 1
			g.shadows += int(obj.cast_shadow != GeometryInstance3D.SHADOW_CASTING_SETTING_OFF)
			g.calls += calls
			g.triangles += tris
			g.peak = maxi(g.peak,tris)
			if visible:
				g.in_range_calls += calls
				g.in_range_triangles += tris
	var count := 0
	for n in shapes.values():
		count += n
	return {"groups":groups,"collision_shapes":count,"by_owner":shapes,"pending":world.get_pending_count()}


func measure(frames: int, switch_to := -1) -> Dictionary:
	world.reset_stream_meter()
	var times := []
	var device := []
	var render_cpu := []
	var counters := []
	var slow := []
	var started := Time.get_ticks_usec()
	var step := 0.
	if switch_to >= 0:
		if not review.visit_station(switch_to):
			push_error("切站失败")
		step = (Time.get_ticks_usec()-started)*.001
	for j in frames:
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
		if elapsed > 25.:
			var k := Engine.get_process_frames()
			slow.append([j,elapsed,world.get_stream_frame(k-1),world.get_stream_frame(k)])
	var result := stats(times)
	result.stream = world.get_stream_totals()
	result.slow = slow
	if switch_to >= 0:
		result.visit_ms = step
	if gpu:
		result.gpu = stats(device)
		result.render_cpu = stats(render_cpu)
		result.fps = 1000./result.mean_ms
		result.primitives_calls_visible_shadow_canvas = counters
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
	results.config = {"gpu":gpu,"device":RenderingServer.get_video_adapter_name() if gpu else "headless","size":[root.size.x,root.size.y],"physics_hz":Engine.physics_ticks_per_second}
	for day in ([85,94] if gpu else [85]):
		if day != 85:
			clock.calendar_shift = day - clock.calendar_start
			world.prepare_at(player.global_position,0.)
		for station in [0,3]:
			var label := "day%d_station%d" % [day,station+1]
			var landing := await measure(120,station)
			save_result(label+"_switch",landing)
			var deadline := Time.get_ticks_msec()+90000
			var stable := 0
			var rivers := world.get_river_chunk_count()
			while stable < 60 and Time.get_ticks_msec() < deadline:
				await process_frame
				stable = stable+1 if world.get_pending_count()==0 and world.is_ready_at(player.global_position) and world.get_river_chunk_count()==rivers else 0
				rivers = world.get_river_chunk_count()
			if stable<60:
				push_error("未达稳态 "+label)
				quit(1)
				return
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
	quit(0)
