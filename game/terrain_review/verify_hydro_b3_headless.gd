extends "res://terrain_review/verify_hydro_b1_headless.gd"
## 共用 B1 的真实场景、开局停钟、超时和退场检查。面数与调用按 profile_body3d 的场景表面口径。
## --headless 没有真实 GPU 计时，单次提交统计不含屏幕复制或多通道渲染。

var static_materials: Array[ShaderMaterial] = []
var origin: Vector2
var direction: Vector2
var axis: Vector2
var mesh_cache := {}
var peak_scene := 0
var peak_in_range := 0
var peak_net := 0
var peak_draws := 0
var peak_dynamic := 0
var samples := 0
var max_level_error := 0.0
var max_velocity_error := 0.0
var last_static_node: MeshInstance3D


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--b3-report="):
			output = arg.trim_prefix("--b3-report=")
	report.stages = []
	report.mesh_counts = []
	report.slice = "B3"
	super._initialize()


func faces(mesh: Mesh) -> int:
	if mesh is ArrayMesh:
		var total := 0
		for i in mesh.get_surface_count():
			var count := (mesh as ArrayMesh).surface_get_array_index_len(i)
			total += (count if count > 0 else (mesh as ArrayMesh).surface_get_array_len(i)) / 3
		return total
	var id := mesh.get_instance_id()
	if not mesh_cache.has(id):
		mesh_cache[id] = mesh.get_faces().size() / 3
	return mesh_cache[id]


func observe_static(node: MeshInstance3D, clip: Vector4) -> bool:
	var mesh := node.mesh
	for i in mesh.get_surface_count():
		var material := mesh.surface_get_material(i) as ShaderMaterial
		if not material or not material.shader or not material.shader.resource_path.get_file().begins_with("island_water"):
			continue
		if not static_materials.has(material):
			static_materials.append(material)
		check(material.get_shader_parameter("dynamic_water_clip") == clip, "静态材质没有接收最新裁剪框")
	var bounds := mesh.get_aabb()
	var a := bounds.position + node.position
	var b := a + bounds.size
	var inside := a.x >= clip.x and a.z >= clip.y and b.x <= clip.z and b.z <= clip.w
	check(node.visible != inside, "静态整块隐藏或部分重叠裁剪判定错误")
	if inside:
		last_static_node = node
	return inside


func category(node: Node) -> String:
	var label := str(node.name)
	var parent_name := str(node.get_parent().name)
	if label == "DynamicWater" and node.get_parent() == world:
		return "dynamic_water"
	if label == "DynamicWaterDams" and node.get_parent() == world:
		return "dams"
	if label == "Waterfalls" and node.get_parent() == world:
		return "waterfalls"
	if label == "WaterfallMist" and node.get_parent() == world:
		return "waterfall_mist"
	if label.begins_with("River_"):
		return "static_water"
	if label.begins_with("Tile_") or parent_name.begins_with("Tile_"):
		return "ground"
	if parent_name.begins_with("FarTrees_"):
		return "far_trees"
	if parent_name.begins_with("Scatter_"):
		return "scatter"
	var path := str(current_scene.get_path_to(node))
	return "proxy" if "/Proxy/" in path else path.get_slice("/",0)


func inventory(clip: Vector4) -> Dictionary:
	var stack := [current_scene]
	var groups := {}
	var count := 0
	var visible := 0
	var hidden := 0
	var replaced := 0
	var cam := root.get_camera_3d().global_position
	while not stack.is_empty():
		var obj: Node = stack.pop_back()
		stack.append_array(obj.get_children())
		var mesh: Mesh
		var instances := 1
		if obj is MeshInstance3D:
			mesh = obj.mesh
		elif obj is MultiMeshInstance3D and obj.multimesh:
			mesh = obj.multimesh.mesh
			instances = obj.multimesh.instance_count if obj.multimesh.visible_instance_count < 0 else obj.multimesh.visible_instance_count
		if not mesh or instances == 0:
			continue
		var kind := category(obj)
		if not groups.has(kind):
			groups[kind] = {"nodes":0, "triangles":0, "in_range_triangles":0, "calls":0, "in_range_calls":0, "shadows":0}
		var g: Dictionary = groups[kind]
		var tris := faces(mesh) * instances
		var distance := cam.distance_to((obj as Node3D).global_transform * obj.get_aabb().get_center())
		var in_range: bool = distance >= obj.visibility_range_begin and (obj.visibility_range_end == 0 or distance <= obj.visibility_range_end)
		count += tris
		g.nodes += 1
		g.triangles += tris
		g.calls += mesh.get_surface_count()
		g.shadows += int(obj.cast_shadow != GeometryInstance3D.SHADOW_CASTING_SETTING_OFF)
		if obj.is_visible_in_tree() and in_range:
			visible += tris
			g.in_range_triangles += tris
			g.in_range_calls += mesh.get_surface_count()
		if kind == "static_water" and observe_static(obj, clip):
			hidden += 1
			# 只扣原本在距离范围内、由本通道整块隐藏的静态面。部分裁剪的三角形仍按全额统计。
			if obj.get_meta("hidden_by_dynamic_water",false) and in_range and obj.get_parent().is_visible_in_tree():
				replaced += tris
	var tris_dynamic := 0
	var calls := 0
	var shadows := 0
	var peaks: Dictionary = report.get("water_peaks", {})
	for key in ["dynamic_water", "dams", "waterfalls", "waterfall_mist"]:
		var group: Dictionary = groups.get(key, {})
		tris_dynamic += group.get("triangles", 0)
		calls += group.get("calls", 0)
		shadows += group.get("shadows", 0)
		peaks[key] = maxi(peaks.get(key, 0), group.get("triangles", 0))
	peaks.total = maxi(peaks.get("total", 0), tris_dynamic)
	peaks.calls = maxi(peaks.get("calls", 0), calls)
	peaks.shadows = maxi(peaks.get("shadows", 0), shadows)
	var falls := world.get_waterfall_stats()
	peaks.peak_ms = falls.get("peak_ms", 0.0)
	peaks.peak_change = falls.get("peak_change", 0)
	peaks.peak_time_s = falls.get("peak_time_s", 0.0)
	peaks.peak_scan_ms = falls.get("peak_scan_ms", 0.0)
	report.water_peaks = peaks
	if count > peak_scene:
		report.peak_mounted_groups = groups
	if visible > peak_in_range:
		report.peak_in_range_groups = groups
	peak_scene = maxi(peak_scene, count)
	peak_in_range = maxi(peak_in_range, visible)
	peak_net = maxi(peak_net, tris_dynamic - replaced)
	peak_dynamic = maxi(peak_dynamic, tris_dynamic)
	peak_draws = maxi(peak_draws, calls)
	check(tris_dynamic <= 30000 and tris_dynamic - replaced <= 30000 and calls <= 8 and shadows == 0,
		"动态水总面、净增、提交或阴影超预算")
	return {"triangles":count, "in_range_triangles":visible, "groups":groups, "fully_hidden":hidden,
		"static_replaced":replaced, "net_triangles":tris_dynamic-replaced, "dynamic_triangles":tris_dynamic,
		"extra_calls":calls, "water_and_dam_shadows":shadows}


func inspect_frame() -> Dictionary:
	var s := world.get_dynamic_water_stats()
	check(s.ready and s.error.is_empty() and s.body_water_revision == body_revision, "静态水情被改动或动态帧未就绪")
	var relative := absf(s.residual_m3) / maxf(1.0, s.initial_m3 + s.injected_m3 + s.pumped_m3 + s.boundary_out_m3)
	var delta := absf(s.injected_m3 - (s.hydro_supply_m3 + s.artificial_in_m3))
	var sync := absf(clock.get_seconds() - 27000.0 - s.sim_time_s)
	report.max_relative = maxf(report.max_relative, relative)
	report.max_sync_error_s = maxf(report.max_sync_error_s, sync)
	report.max_supply_error_m3 = maxf(report.max_supply_error_m3, delta)
	check(relative <= 1.e-8 and delta <= 1.e-8 and sync < 1.e-7 and s.pumped_m3 == s.artificial_pump_m3 and
		s.negative_depth_events == 0 and s.nan_inf_events == 0 and s.clamped_volume_m3 == 0.0, "水账或时钟异常")
	var clip := Vector4(s.west_m, s.north_m, s.west_m+512.0, s.north_m+512.0)
	check(s.static_water_clip == clip and s.static_far_clip == clip, "近远水裁剪范围错误")
	check(s.revision >= last_revision and s.sim_time_s >= last_sim, "版本或时钟倒退")
	if last_revision != s.revision:
		last_revision = s.revision
		last_sim = s.sim_time_s
		report.snapshots += 1
		var water := world.get_node_or_null("DynamicWater") as MeshInstance3D
		var dams := world.get_node_or_null("DynamicWaterDams") as MeshInstance3D
		check(water != null and water.mesh != null and water.is_visible_in_tree() and s.dynamic_shading_tracked,
			"动态水面节点未挂树或未跟踪天气")
		for node in [water, dams]:
			if node == null:
				continue
			check(node.cast_shadow == GeometryInstance3D.SHADOW_CASTING_SETTING_OFF and
				node.physics_interpolation_mode == Node.PHYSICS_INTERPOLATION_MODE_OFF, "水工网格投影或物理插值未关闭")
			var mesh := node.mesh as ArrayMesh
			check(mesh.custom_aabb.position.y <= mesh.get_aabb().position.y - 30.0, "缺少曲率包围盒余量")
		var scene := inventory(clip)
		check(scene.dynamic_triangles > 0 and scene.groups.dynamic_water.nodes == 1, "动态水面未单批挂树")
		report.mesh_counts.append([s.revision, s.sim_time_s, scene.dynamic_triangles, scene.net_triangles,
			scene.extra_calls, scene.triangles, scene.in_range_triangles])
	return s


func verify_vertices(node: MeshInstance3D, s: Dictionary) -> int:
	var data := node.mesh.surface_get_arrays(0)
	var points: PackedVector3Array = data[Mesh.ARRAY_VERTEX]
	var water: PackedFloat32Array = data[Mesh.ARRAY_CUSTOM0]
	var normals: PackedVector3Array = data[Mesh.ARRAY_NORMAL]
	var before := samples
	check(points.size() == normals.size() and water.size() == points.size() * 4, "顶点属性缺失")
	for i in range(0, points.size(), maxi(1, points.size()/192)):
		var p := points[i]
		if water[i*4+3] <= 0.0 or p.x >= 512.0 or p.z >= 512.0:
			continue
		var q := world.get_river_at(node.position.x + p.x, node.position.z + p.z)
		check(q.get("dynamic_water", false) and q.dynamic_revision == s.revision and normals[i].y > 0,
			"顶点未命中同源动态水柱或法线翻转")
		var error := absf(node.position.y + p.y - q.level)
		var speed_error := maxf(absf(water[i*4] - q.current_x_m_s), absf(water[i*4+1] - q.current_z_m_s))
		max_level_error = maxf(max_level_error, error)
		max_velocity_error = maxf(max_velocity_error, speed_error)
		check(error < 0.0005 and speed_error < 0.0001 and absf(water[i*4+3] - q.depth) < 0.0001,
			"实际顶点高程、水深或速度与动态水柱不符")
		samples += 1
	check(samples - before >= 8, "有效湿区采样点不足")
	return samples - before

func stage(label: String, gate: float = -1.0) -> Dictionary:
	var s := inspect_frame()
	var node := world.get_node("DynamicWater") as MeshInstance3D
	var dam := world.get_node_or_null("DynamicWaterDams") as MeshInstance3D
	var material := node.mesh.surface_get_material(0) as ShaderMaterial
	var off: Vector4 = material.get_shader_parameter("dynamic_water_clip")
	check(material.shader.resource_path == "res://shaders/island_water.gdshader" and
		material.shader.get_mode() == Shader.MODE_SPATIAL and material.shader.get_shader_uniform_list().size() > 0 and
		off.z < off.x and material.get_shader_parameter("wx_group_elev") != null and
		material.get_shader_parameter("wx_group").w == 1.0, "淡水材质、自裁剪或天气表错误")
	check(node.position.x == s.west_m and node.position.z == s.north_m, "局部网格原点错误")
	var tally := inventory(s.static_water_clip)
	var row := {"stage": label, "t": s.sim_time_s, "revision": s.revision, "window": s.window_id,
		"bed_version": s.bed_version, "clip": [s.west_m,s.north_m,s.west_m+512,s.north_m+512],
		"water_triangles": faces(node.mesh), "dam_triangles": 0, "draw_calls": node.mesh.get_surface_count(),
		"shadow": node.cast_shadow, "samples": verify_vertices(node,s), "scene": tally,
		"shader": material.shader.resource_path, "shading_tracked": s.dynamic_shading_tracked}
	if gate < 0:
		check(dam == null and s.dam_count == 0, "无坝仍残留坝体提交")
	else:
		check(dam != null and s.dam_count == 1, "临时坝未同步")
		if dam:
			var mat := dam.mesh.surface_get_material(0) as ShaderMaterial
			check(mat.shader.resource_path == "res://shaders/dynamic_water_dam.gdshader" and
				mat.shader.get_mode() == Shader.MODE_SPATIAL, "坝体材质异常")
			var high := -INF
			var low := INF
			var arrays := dam.mesh.surface_get_arrays(0)
			var points: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
			var normals: PackedVector3Array = arrays[Mesh.ARRAY_NORMAL]
			for k in points.size():
				if normals[k].y > 0.9:
					high = maxf(high, dam.position.y + points[k].y)
					low = minf(low, dam.position.y + points[k].y)
			var q := world.get_river_at(axis.x, axis.y)
			var registered: Dictionary = world.get_dynamic_water_works().dams[0]
			var target := lerpf(registered.crest_y_m, maxf(registered.gate_sill_y_m, q.natural_bed), gate)
			row.gate_open = gate
			row.gate_top = low
			row.crest = high
			row.dam_triangles = faces(dam.mesh)
			row.draw_calls += dam.mesh.get_surface_count()
			row.dam_shadow = dam.cast_shadow
			check(row.dam_triangles > 0 and row.dam_triangles < 200 and absf(high-registered.crest_y_m) < 0.0005 and
				absf(low-target) < 0.0005 and absf(low-q.bed) < 0.0005, "闸门网格高程与水力床面不一致")
	report.stages.append(row)
	print("B3 ", label, " t=", row.t, " water=", row.water_triangles, " dam=", row.dam_triangles,
		" calls=", row.draw_calls, " scene=", tally.triangles, " range=", tally.in_range_triangles,
		" net=", tally.net_triangles, " hidden=", tally.fully_hidden)
	return s


func applied(before: Dictionary) -> void:
	var wanted: int = world.get_dynamic_water_works().revision
	var deadline := Time.get_ticks_usec() + 15000000
	var s := inspect_frame()
	while s.works_revision != wanted and Time.get_ticks_usec() < deadline:
		await process_frame
		s = inspect_frame()
	check(s.works_revision == wanted and s.revision > before.revision and s.sim_time_s == before.sim_time_s and
		s.current_m3 == before.current_m3 and s.steps == before.steps, "停钟编辑未同步或交接改变库存")


func advance(seconds: float) -> void:
	var start := last_sim
	var end := Time.get_ticks_usec() + 60000000
	clock.set_target_rate(10.0)
	while last_sim - start < seconds and Time.get_ticks_usec() < end:
		await process_frame
		inspect_frame()
		if not report.failures.is_empty():
			break
	clock.set_target_rate(0.0)
	check(last_sim - start >= seconds, "动态时间推进异常")


func await_window(old: int, review: Node = null) -> void:
	var end := Time.get_ticks_usec() + 45000000
	while Time.get_ticks_usec() < end:
		await process_frame
		var s := world.get_dynamic_water_stats()
		inventory(s.static_water_clip)
		if s.ready and s.window_id != old and (review == null or review.completed_request == review.request_serial):
			check(s.sim_time_s == last_sim, "停钟重定位拨动时钟")
			return
	check(false, "动态窗口重定位超时")


func cover_static() -> void:
	# 选一个真实、完整且靠近测站的旧水块，先令窗口包住整个水块，再移开验证可见性恢复。
	var center := Vector2.ZERO
	var best := INF
	for obj in world.get_children():
		if not obj is MeshInstance3D or not str(obj.name).begins_with("River_") or not obj.visible or not obj.mesh:
			continue
		var bounds: AABB = obj.mesh.get_aabb()
		var p: Vector3 = obj.position
		var a := bounds.position
		var b := a + bounds.size
		var target := Vector2(p.x + 256, p.z + 256)
		if a.x < 0 or a.z < 0 or b.x > 512 or b.z > 512 or world.get_island_at(target.x,target.y) != report.island:
			continue
		if target.distance_to(origin) < best:
			center = target
			best = target.distance_to(origin)
	check(best < INF, "未取得可整块覆盖的静态实例")
	if best == INF:
		return
	var s := inspect_frame()
	check(world.set_dynamic_water_center(center.x,center.y), "无法覆盖静态水块")
	await await_window(s.window_id)
	s = stage("cover_static")
	check(is_instance_valid(last_static_node) and not last_static_node.visible, "整块覆盖未隐藏静态水面")
	var previous := last_static_node
	check(world.set_dynamic_water_center(origin.x,origin.y), "无法恢复首站")
	check(is_instance_valid(previous) and previous.visible, "移窗后原静态水面没有立即恢复")
	report.hidden_restored = is_instance_valid(previous) and previous.visible
	await await_window(s.window_id)
	stage("restored")


func wait_for_streams() -> void:
	var end := Time.get_ticks_usec() + 90000000
	var stable := 0
	var rivers := -1
	while Time.get_ticks_usec() < end:
		await process_frame
		inventory(world.get_dynamic_water_stats().static_water_clip)
		var count := world.get_river_chunk_count()
		stable = stable+1 if world.get_pending_count() == 0 and count == rivers else 0
		rivers = count
		if stable >= 60:
			return
	check(false, "地形和静态水面流式任务未达稳态")


func verify_dynamic(review: Node) -> void:
	var s := world.get_dynamic_water_stats()
	body_revision = s.body_water_revision
	report.island = s.island
	origin = Vector2(probe.x,probe.z)
	direction = Vector2(report.first_query.current_x_m_s,report.first_query.current_z_m_s).normalized()
	axis = origin + direction * 8.0
	var src := origin - direction * 12.0
	check(direction.length() > 0 and s.sim_time_s == 0, "首站缺少开局流向")
	# 与 B2 相同的真实河段和方向。等首次地形与静态河面流式任务有机会挂树。
	await wait_for_streams()
	s = stage("natural")
	if not report.failures.is_empty(): return
	var source := world.add_dynamic_water_source({"x":src.x, "z":src.y, "yaw_rad":direction.angle(),
		"width_m":16.0, "length_m":12.0, "speed_m_s":5.0, "flow_m3s":240.0, "ramp_s":0.5})
	check(source > 0, "无法放置定向水源")
	await applied(s)
	await advance(8.0)
	s = stage("injected")
	if not report.failures.is_empty(): return
	var dam_params := {"x":axis.x, "z":axis.y, "yaw_rad":direction.angle()+PI*0.5, "length_m":80.0,
		"thickness_m":4.0, "gate_width_m":12.0, "gate_open":0.0,
		"crest_y_m":world.get_river_at(origin.x,origin.y).level+4.0,
		"gate_sill_y_m":world.get_river_at(axis.x,axis.y).natural_bed+0.5}
	var dam := world.add_dynamic_water_dam(dam_params)
	check(dam > 0, "无法筑坝")
	await applied(s)
	s = stage("closed",0.0)
	await advance(10.0)
	s = stage("stored",0.0)
	if not report.failures.is_empty(): return
	for gate in [0.5,1.0]:
		check(world.update_dynamic_water_dam(dam,{"gate_open":gate}), "调闸命令失败")
		await applied(s)
		var before: int = s.bed_version
		s = stage("edit_" + str(gate),gate)
		check(s.bed_version > before, "调闸版本未增长")
		await advance(3.0)
		s = stage("release_" + str(gate),gate)
		if not report.failures.is_empty(): return
	check(world.remove_dynamic_water_dam(dam), "撤坝命令失败")
	await applied(s)
	s = stage("removed")
	await advance(4.0)
	s = stage("flood")
	check(world.remove_dynamic_water_source(source), "停源命令失败")
	await applied(s)
	s = inspect_frame()
	var stopped: float = s.sim_time_s
	dam = world.add_dynamic_water_dam(dam_params)
	await applied(s)
	s = stage("paused_closed",0.0)
	check(world.update_dynamic_water_dam(dam,{"gate_open":0.5}), "停钟开闸失败")
	await applied(s)
	s = stage("paused_half",0.5)
	check(world.clear_dynamic_water_works(), "停钟清空失败")
	await applied(s)
	s = stage("paused_clear")
	check(s.sim_time_s == stopped, "停钟编辑发生推进")
	if not report.failures.is_empty(): return
	await cover_static()
	s = inspect_frame()
	var previous: Vector4 = s.static_water_clip
	review.request_station(1)
	await await_window(s.window_id,review)
	await wait_for_streams()
	s = stage("station_2")
	check(s.static_water_clip != previous, "切站未更新裁剪框")
	report.static_revision_delta = s.body_water_revision - body_revision
	report.last = s


func write_report() -> void:
	var reset := not static_materials.is_empty()
	for mat in static_materials:
		var clip: Vector4 = mat.get_shader_parameter("dynamic_water_clip")
		reset = reset and clip.z < clip.x
	report.clip_reset = reset
	report.static_materials = static_materials.size()
	report.peak_scene = peak_scene
	report.peak_in_range = peak_in_range
	report.peak_net = peak_net
	report.scene_budget_metric = "in_range_triangles"
	report.mesh_count_columns = ["revision", "sim_time_s", "dynamic_triangles", "net_triangles",
		"extra_calls", "triangles", "in_range_triangles"]
	report.in_range_budget_ok = peak_in_range <= 4500000
	check(report.in_range_budget_ok, "场景可见范围内网格超过 450 万面")
	report.peak_calls = peak_draws
	report.peak_dynamic = peak_dynamic
	report.vertex_samples = samples
	report.max_level_error_m = max_level_error
	report.max_velocity_error_m_s = max_velocity_error
	check(reset, "世界退场未清除静态材质裁剪")
	print("B3 peak scene=", peak_scene, " in range=", peak_in_range, " dynamic=", peak_dynamic, " submissions=", peak_draws,
		" samples=", samples, " clip_reset=", reset)
	super.write_report()
