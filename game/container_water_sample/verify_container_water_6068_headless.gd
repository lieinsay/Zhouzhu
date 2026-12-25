extends SceneTree
## 6068-1 纯容器液态水驱动 2m 流式表现样板无头 E2E 验收脚本：
## 验证项：
##   1. GroupWorld.external_water_driven == true、suppress_legacy_water == false、not has_dynamic_water()、get_external_water_publish_count() >= 1；
##   2. ContainerWaterHost 成功加载 6068-1，总蓄水 > 0，自有 SurfaceMesh 与 WaterfallMesh 顶点数均为 0（已完全交给 2m 流式表现层与光学瀑布）；
##   3. 推进模拟后 sim_time_s > 0，主河代表测站 query_water_at 命中水体且水深 > 0；
##   4. 本机只读 HTTP 观察口 4194 /api/live/status 返回 HTTP 200 且 service == "zhouzhu.liquid_water.live.v1"；
##   5. Stage B 全链路（低缓河岸挖渠 → 步进 → 筑土坝 → 放木桶 → 倒木桶 → 2PC 存档 → 读档恢复）状态与水量精确守恒 |diff| <= 1e-6；
##   6. 退出前停止观察端口并清理临时存档目录。

const SAMPLE_SCENE_PATH := "res://container_water_sample/sample_6068.tscn"
const DEFAULT_TEST_PORT := 4194
const LOAD_TIMEOUT_USEC := 90_000_000
const HTTP_TIMEOUT_USEC := 10_000_000

var failures: Array[String] = []
var tmp_save_dir := ""
var test_port := DEFAULT_TEST_PORT
var package_override := ""


func _initialize() -> void:
	run.call_deferred()


func _log(msg: String) -> void:
	print("[ContainerWater6068-E2E] " + msg)


func _check(cond: bool, reason: String) -> bool:
	if not cond:
		failures.append(reason)
		push_error("[ContainerWater6068-E2E 失败] " + reason)
	return cond


func _remove_dir_recursive(abs_dir: String) -> void:
	if abs_dir.is_empty() or not DirAccess.dir_exists_absolute(abs_dir):
		return
	var da := DirAccess.open(abs_dir)
	if da != null:
		da.list_dir_begin()
		var entry := da.get_next()
		while not entry.is_empty():
			if entry != "." and entry != "..":
				var child_path := abs_dir.path_join(entry)
				if da.current_is_dir():
					_remove_dir_recursive(child_path)
				else:
					DirAccess.remove_absolute(child_path)
			entry = da.get_next()
		da.list_dir_end()
	DirAccess.remove_absolute(abs_dir)


func _fetch_live_status_json(port: int) -> Dictionary:
	var http := HTTPClient.new()
	var err := http.connect_to_host("127.0.0.1", port)
	if err != OK:
		return {"_http_error": "connect_to_host 返回错误码 %d" % err}

	var deadline := Time.get_ticks_usec() + HTTP_TIMEOUT_USEC
	while http.get_status() == HTTPClient.STATUS_CONNECTING or http.get_status() == HTTPClient.STATUS_RESOLVING:
		http.poll()
		if Time.get_ticks_usec() > deadline:
			http.close()
			return {"_http_error": "连接 127.0.0.1:%d 超时" % port}
		await process_frame

	if http.get_status() != HTTPClient.STATUS_CONNECTED:
		var st := http.get_status()
		http.close()
		return {"_http_error": "连接未就绪，HTTPClient 状态=%d" % st}

	err = http.request(HTTPClient.METHOD_GET, "/api/live/status", [
		"Accept: application/json",
		"Connection: close",
	])
	if err != OK:
		http.close()
		return {"_http_error": "发送 GET /api/live/status 失败，错误码=%d" % err}

	while http.get_status() == HTTPClient.STATUS_REQUESTING:
		http.poll()
		if Time.get_ticks_usec() > deadline:
			http.close()
			return {"_http_error": "等待 HTTP 响应头超时"}
		await process_frame

	var code := http.get_response_code()
	var body := PackedByteArray()
	while http.get_status() == HTTPClient.STATUS_BODY:
		http.poll()
		var chunk := http.read_response_body_chunk()
		if chunk.size() > 0:
			body.append_array(chunk)
		else:
			if Time.get_ticks_usec() > deadline:
				http.close()
				return {"_http_error": "读取 HTTP 响应体超时"}
			await process_frame
	http.close()

	var text := body.get_string_from_utf8()
	var parsed: Variant = JSON.parse_string(text)
	return {
		"code": code,
		"raw": text,
		"json": parsed if parsed is Dictionary else {},
	}


func _finish_and_quit(water_host: ContainerWaterHost) -> void:
	if water_host != null:
		water_host.stop_live_observer()
	if not tmp_save_dir.is_empty():
		_remove_dir_recursive(tmp_save_dir)
		tmp_save_dir = ""

	if failures.is_empty():
		_log("全部无头 E2E 断言通过（0 失败），正常退出。")
		quit(0)
	else:
		_log("共 %d 项断言失败：" % failures.size())
		for i in failures.size():
			_log("  [%d] %s" % [i + 1, failures[i]])
		quit(1)


func run() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--live-port="):
			var raw := arg.trim_prefix("--live-port=").strip_edges()
			if raw.is_valid_int():
				test_port = clampi(int(raw), 1024, 65535)
		elif arg.begins_with("--terrain-package="):
			package_override = arg.trim_prefix("--terrain-package=").simplify_path()

	_log("开始实例化样板场景 %s（观察端口=%d）…" % [SAMPLE_SCENE_PATH, test_port])
	var packed := load(SAMPLE_SCENE_PATH) as PackedScene
	if not _check(packed != null, "无法加载场景资源 " + SAMPLE_SCENE_PATH):
		await _finish_and_quit(null)
		return

	var scene := packed.instantiate()
	var ctrl = scene.get_node_or_null("SampleController")
	if not _check(ctrl != null, "样板场景缺少 SampleController 节点"):
		scene.free()
		await _finish_and_quit(null)
		return

	ctrl.override_live_port = test_port
	if not package_override.is_empty():
		ctrl.override_package_dir = package_override

	root.add_child(scene)
	current_scene = scene

	var world := scene.get_node_or_null("World") as World
	var water_host := scene.get_node_or_null("ContainerWaterHost") as ContainerWaterHost
	if not _check(world != null and water_host != null, "样板场景缺少 World 或 ContainerWaterHost 节点"):
		await _finish_and_quit(water_host)
		return

	var load_deadline := Time.get_ticks_usec() + LOAD_TIMEOUT_USEC
	while Time.get_ticks_usec() < load_deadline:
		await process_frame
		if bool(ctrl.load_failed) or bool(ctrl.host_ready):
			break

	if not _check(not bool(ctrl.load_failed), "样板加载失败: " + water_host.get_last_error()):
		await _finish_and_quit(water_host)
		return
	if not _check(bool(ctrl.host_ready) and world.is_loaded(), "等待 6068-1 地形与纯容器水系就绪超时"):
		await _finish_and_quit(water_host)
		return

	# ------------------------------------------------------------------
	# 1. 断言 external_water_driven 纯表现模式与零旧 SWE 运行时
	# ------------------------------------------------------------------
	_log("核验 [1/5] external_water_driven 纯表现模式与零旧 SWE 运行时…")
	_check(world.external_water_driven == true, "World.external_water_driven 必须为 true")
	_check(world.suppress_legacy_water == false, "World.suppress_legacy_water 必须为 false")
	_check(not world.has_dynamic_water(), "旧动态水 has_dynamic_water() 必须为 false")
	_check(world.get_external_water_publish_count() >= 1,
		"World.get_external_water_publish_count() 必须 >= 1，实测=%d" % world.get_external_water_publish_count())
	var dyn_stats := world.get_dynamic_water_stats()
	_check(not bool(dyn_stats.get("enabled", false)) and not bool(dyn_stats.get("ready", false)),
		"get_dynamic_water_stats() 必须处于未启用状态")
	_check(world.get_node_or_null("DynamicWater") == null and world.get_node_or_null("WaterField") == null,
		"World 下绝不允许创建旧 SWE DynamicWater / WaterField 节点")

	# ------------------------------------------------------------------
	# 2. 断言 ContainerWaterHost 自有 SurfaceMesh/WaterfallMesh 已清空并交由 2m 流式表现
	# ------------------------------------------------------------------
	_log("核验 [2/5] ContainerWaterHost 网格卸载至 2m 流式表现层与光学瀑布…")
	var st0 := water_host.get_stats()
	var wf_stats := world.get_waterfall_stats()
	var wf_list: Array = wf_stats.get("falls", [])
	_log("初始统计: 容器=%d, 门=%d, 实体=%d, 总水量=%.1f m³, 发布次数=%d, 光学瀑布=%d, 自有静态水面顶点=%d, 自有瀑布顶点=%d" % [
		int(st0.get("container_count", 0)),
		int(st0.get("door_count", 0)),
		int(st0.get("entity_count", 0)),
		float(st0.get("total_volume_m3", 0.0)),
		int(st0.get("external_water_publishes", 0)),
		wf_list.size(),
		int(st0.get("static_surface_vertex_count", -1)),
		int(st0.get("waterfall_vertex_count", -1)),
	])
	_check(bool(st0.get("loaded", false)) == true, "ContainerWaterHost.loaded 必须为 true")
	_check(bool(st0.get("external_water_driven", false)) == true, "stats.external_water_driven 必须为 true")
	_check(bool(st0.get("legacy_water_suppressed", true)) == false, "stats.legacy_water_suppressed 必须为 false")
	_check(int(st0.get("external_water_publishes", 0)) >= 1, "stats.external_water_publishes 必须 >= 1")
	_check(float(st0.get("total_volume_m3", 0.0)) > 0.0, "开局总蓄水量 total_volume_m3 必须 > 0")
	_check(int(st0.get("static_surface_vertex_count", -1)) == 0, "自有 SurfaceMesh 顶点数必须为 0")
	_check(int(st0.get("surface_vertex_count", -1)) == 0, "未挖渠前自有 surface_vertex_count 必须为 0")
	_check(int(st0.get("waterfall_vertex_count", -1)) == 0, "自有 WaterfallMesh 顶点数必须为 0")
	_check(wf_list.size() > 0, "GroupWorld 光学瀑布列表 get_waterfall_stats()['falls'] 必须非空")

	var surf_node := water_host.get_node_or_null("SurfaceMesh") as MeshInstance3D
	var fall_node := water_host.get_node_or_null("WaterfallMesh") as MeshInstance3D
	var struct_node := water_host.get_node_or_null("StructuresMesh") as MeshInstance3D
	_check(surf_node != null and surf_node.mesh == null, "ContainerWaterHost 自有 SurfaceMesh.mesh 必须为空")
	_check(fall_node != null and fall_node.mesh == null, "ContainerWaterHost 自有 WaterfallMesh.mesh 必须为空")
	_check(struct_node != null, "StructuresMesh 子节点必须已挂载")

	var sx0 := float(st0.get("sample_station_x", 0.0))
	var sz0 := float(st0.get("sample_station_z", 0.0))
	world.prepare_at(Vector3(sx0, 0.0, sz0), 180.0)
	for _i in 6:
		await process_frame
	_check(world.get_river_chunk_count() >= 1,
		"GroupWorld 2m 流式水面块 get_river_chunk_count() 必须 >= 1，实测=%d" % world.get_river_chunk_count())

	# ------------------------------------------------------------------
	# 3. 推进模拟并校验主河代表测站点查契约
	# ------------------------------------------------------------------
	_log("核验 [3/5] 模拟步进与 CONTRACT_WATER_SURFACE 点查…")
	ctrl.auto_step = false
	_check(water_host.step_simulation(12.0), "step_simulation(12.0) 必须成功: " + water_host.get_last_error())

	var st1 := water_host.get_stats()
	var sx := float(st1.get("sample_station_x", 0.0))
	var sz := float(st1.get("sample_station_z", 0.0))
	_check(float(st1.get("sim_time_s", 0.0)) >= 12.0, "推进后 sim_time_s 必须 >= 12.0，实测=%.3f" % float(st1.get("sim_time_s", 0.0)))

	var wq := water_host.query_water_at(sx, sz)
	_log("代表测站 (%.2f, %.2f) 点查: has_water=%s, depth=%.3f m, surface_y=%.2f m, speed=%.3f m/s" % [
		sx, sz, str(wq.get("has_water", false)),
		float(wq.get("water_depth_m", 0.0)),
		float(wq.get("water_surface_y_m", 0.0)),
		float(wq.get("flow_speed_mps", 0.0)),
	])
	_check(bool(wq.get("has_water", false)) == true and float(wq.get("water_depth_m", 0.0)) > 0.0,
		"主河代表测站 query_water_at 必须返回 has_water == true 且 water_depth_m > 0")

	# ------------------------------------------------------------------
	# 4. 本机只读 HTTP 观察口 /api/live/status 校验
	# ------------------------------------------------------------------
	_log("核验 [4/5] 本机只读 HTTP 观察口 127.0.0.1:%d/api/live/status…" % test_port)
	var http_res := await _fetch_live_status_json(test_port)
	if http_res.has("_http_error"):
		_check(false, "HTTP 观察口请求失败: " + str(http_res["_http_error"]))
	else:
		var http_code := int(http_res.get("code", 0))
		var live_json: Dictionary = http_res.get("json", {})
		_log("HTTP 状态码=%d, service=%s, loaded=%s" % [
			http_code, str(live_json.get("service", "")), str(live_json.get("loaded", false))
		])
		_check(http_code == 200, "/api/live/status 必须返回 HTTP 200，实测=%d" % http_code)
		_check(str(live_json.get("service", "")) == "zhouzhu.liquid_water.live.v1",
			"响应 JSON service 字段必须为 zhouzhu.liquid_water.live.v1")
		_check(bool(live_json.get("readonly", false)) == true and bool(live_json.get("loaded", false)) == true,
			"响应 JSON readonly 与 loaded 均须为 true")

	# ------------------------------------------------------------------
	# 5. Stage B 全流程联动与 2PC 快照持久化等价校验
	# ------------------------------------------------------------------
	_log("核验 [5/5] Stage B 动态水工联动与 2PC 存档/读档守恒…")
	var lateral := Vector2(-float(wq.get("flow_dir_z", 0.0)), float(wq.get("flow_dir_x", 1.0)))
	if lateral.length() < 0.1:
		lateral = Vector2(1.0, 0.0)
	lateral = lateral.normalized()

	var gentle_anchors: Array[Vector2] = [
		Vector2(23453.86, -34623.93),
		Vector2(23060.0, -35780.0),
		Vector2(sx, sz),
		Vector2(44712.98, -20621.51),
	]
	var chosen_canal := {}
	for cand_anchor in gentle_anchors:
		world.prepare_at(Vector3(cand_anchor.x, 0.0, cand_anchor.y), 160.0)
		var cand: Dictionary = ctrl.find_gentle_canal_near(water_host, cand_anchor, Vector2.ZERO, 80.0)
		if not cand.is_empty():
			chosen_canal = cand
			break

	var x0 := sx + lateral.x * 2.0
	var z0 := sz + lateral.y * 2.0
	var x1 := sx + lateral.x * 22.0
	var z1 := sz + lateral.y * 22.0
	var c_width := 2.4
	var c_depth := 1.8
	if not chosen_canal.is_empty():
		x0 = float(chosen_canal["x0"])
		z0 = float(chosen_canal["z0"])
		x1 = float(chosen_canal["x1"])
		z1 = float(chosen_canal["z1"])
		c_width = float(chosen_canal["width_m"])
		c_depth = float(chosen_canal["depth_m"])
		_log("已匹配低缓挖渠点: (%.1f, %.1f) -> (%.1f, %.1f), 挖深=%.2fm, 最大切深=%.2fm" % [
			x0, z0, x1, z1, c_depth, float(chosen_canal["max_cut_m"])
		])
		_check(float(chosen_canal["max_cut_m"]) <= 4.5, "低缓挖渠候选 max_cut_m 必须 <= 4.5m")

	var preview := water_host.preview_dig_canal(x0, z0, x1, z1, c_width, c_depth)
	_check(bool(preview.get("valid", false)) == true,
		"preview_dig_canal 必须 valid == true，原因=" + str(preview.get("reject_reason", "")))

	var canal_res := water_host.dig_canal(x0, z0, x1, z1, c_width, c_depth)
	_check(bool(canal_res.get("ok", false)) == true and int(canal_res.get("entity_id", 0)) > 0,
		"dig_canal 必须成功: " + str(canal_res.get("error", "")))

	_check(water_host.step_simulation(8.0), "挖渠后推进模拟必须成功: " + water_host.get_last_error())

	var pub_before_dam := world.get_external_water_publish_count()
	var dam_res := water_host.place_earth_dam(sx, sz, 1.8)
	_check(bool(dam_res.get("ok", false)) == true and int(dam_res.get("entity_id", 0)) > 0,
		"place_earth_dam 必须成功: " + str(dam_res.get("error", "")))
	_check(world.get_external_water_publish_count() > pub_before_dam,
		"place_earth_dam 必须触发 publish_external_water_moment 更新 2m 水面")

	var barrel_res := water_host.place_water_barrel(sx + lateral.x * 6.0, sz + lateral.y * 6.0, NAN)
	var barrel_id := int(barrel_res.get("entity_id", 0))
	_check(bool(barrel_res.get("ok", false)) == true and barrel_id > 0,
		"place_water_barrel 必须成功: " + str(barrel_res.get("error", "")))

	_check(water_host.step_simulation(6.0), "放木桶后推进模拟必须成功: " + water_host.get_last_error())

	var tip_res := water_host.tip_water_barrel(barrel_id)
	_check(bool(tip_res.get("ok", false)) == true,
		"tip_water_barrel 必须成功: " + str(tip_res.get("error", "")))

	var stats_before := water_host.get_stats()
	_check(int(stats_before.get("canal_count", 0)) == 1, "存档前 canal_count 必须为 1")
	_check(int(stats_before.get("dam_count", 0)) == 1, "存档前 dam_count 必须为 1")
	_check(int(stats_before.get("barrel_count", 0)) == 1, "存档前 barrel_count 必须为 1")
	_check(int(stats_before.get("structure_vertex_count", 0)) > 0, "水工结构网格顶点数必须 > 0")
	_check(int(stats_before.get("static_surface_vertex_count", -1)) == 0, "Stage B 后自有 SurfaceMesh 顶点数仍必须为 0")
	_check(int(stats_before.get("waterfall_vertex_count", -1)) == 0, "Stage B 后自有 WaterfallMesh 顶点数仍必须为 0")

	tmp_save_dir = ProjectSettings.globalize_path("user://").path_join(
		"tmp_cw6068_e2e_%d" % Time.get_ticks_usec()
	).simplify_path()
	_remove_dir_recursive(tmp_save_dir)

	var saved_ok := water_host.save_world_snapshot(tmp_save_dir)
	_check(saved_ok, "save_world_snapshot 必须成功: " + water_host.get_last_error())

	# 存档后额外制造一次状态变更，确认 load_world_snapshot 真正回滚恢复到快照状态
	water_host.place_water_barrel(sx + lateral.x * 10.0, sz + lateral.y * 10.0, NAN)
	water_host.step_simulation(5.0)

	var pub_before_load := world.get_external_water_publish_count()
	var loaded_ok := water_host.load_world_snapshot(tmp_save_dir)
	_check(loaded_ok, "load_world_snapshot 必须成功: " + water_host.get_last_error())
	_check(world.get_external_water_publish_count() > pub_before_load,
		"load_world_snapshot 必须同步向 World 发布恢复后的水情")

	var stats_after := water_host.get_stats()
	_check(int(stats_after.get("entity_count", -1)) == int(stats_before.get("entity_count", -2)),
		"读档前后 entity_count 不一致 (%d vs %d)" % [
			int(stats_after.get("entity_count", -1)), int(stats_before.get("entity_count", -2))
		])
	_check(int(stats_after.get("container_count", -1)) == int(stats_before.get("container_count", -2)),
		"读档前后 container_count 不一致 (%d vs %d)" % [
			int(stats_after.get("container_count", -1)), int(stats_before.get("container_count", -2))
		])
	_check(int(stats_after.get("canal_count", -1)) == int(stats_before.get("canal_count", -2)),
		"读档前后 canal_count 不一致")
	_check(int(stats_after.get("dam_count", -1)) == int(stats_before.get("dam_count", -2)),
		"读档前后 dam_count 不一致")
	_check(int(stats_after.get("barrel_count", -1)) == int(stats_before.get("barrel_count", -2)),
		"读档前后 barrel_count 不一致")

	var vol_before := float(stats_before.get("total_volume_m3", 0.0))
	var vol_after := float(stats_after.get("total_volume_m3", 0.0))
	var vol_diff: float = absf(vol_after - vol_before)
	_log("2PC 读档对账: entity=%d, container=%d, vol_before=%.6f, vol_after=%.6f, |diff|=%.9f" % [
		int(stats_after.get("entity_count", 0)),
		int(stats_after.get("container_count", 0)),
		vol_before,
		vol_after,
		vol_diff,
	])
	_check(vol_diff <= 1e-6, "读档前后总水量差超出 1e-6 m³: diff=%.9f" % vol_diff)

	# 再次验证零旧 SWE 动态水未被任何地形压槽或交互意外唤醒
	_check(not world.has_dynamic_water() and world.external_water_driven,
		"Stage B 交互后旧 SWE 动态水仍须保持零运行时")

	await _finish_and_quit(water_host)
