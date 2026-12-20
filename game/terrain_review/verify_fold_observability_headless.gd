extends SceneTree
## M1 世界计算折叠观测服务无头 E2E 验收：在真实 hydro2 样板岛上校验只读摘要、旁路耗时拆解、
## 瓶颈自动归因、L2 跃迁事件、L3 单单元下钻与完整 JSON 报告落盘。

var report := {"slice": "FoldObservability-M1", "mode": "hydro2", "failures": []}
var output := ""
var fold_report_path := ""
var clock: WorldClock
var world: World


func _initialize() -> void:
	run.call_deferred()


func check(ok: bool, what: String) -> void:
	if not ok and not report.failures.has(what):
		report.failures.append(what)
		push_error(what)


func run() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--m1-report="):
			output = arg.trim_prefix("--m1-report=")
		elif arg.begins_with("--fold-report="):
			fold_report_path = arg.trim_prefix("--fold-report=")
	if output.is_empty():
		output = "D:/Project/Zhouzhu/build/fold-observability-m1-verification/m1_e2e_report.json"
	if fold_report_path.is_empty():
		fold_report_path = "D:/Project/Zhouzhu/build/fold-observability-m1-verification/fold_report.json"

	report.renderer = DisplayServer.get_name()
	report.version = Engine.get_version_info().string
	clock = root.get_node("GameClock") as WorldClock
	check(clock != null, "缺少 GameClock 单例节点")
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn") != OK:
		check(false, "样板场景 terrain_sample.tscn 无法加载")
		write_report()
		return
	while not current_scene:
		await process_frame

	world = current_scene.get_node("World") as World
	check(world != null, "样板场景缺少 World 节点")
	if world == null:
		write_report()
		return

	var deadline := Time.get_ticks_usec() + 90000000
	while Time.get_ticks_usec() < deadline:
		await process_frame
		if not world.is_loaded() or not current_scene.can_process():
			continue
		var stats := world.get_dynamic_water_stats()
		if stats.get("ready", false) or not stats.get("error", "").is_empty():
			break

	var s0 := world.get_dynamic_water_stats()
	check(world.is_loaded() and world.has_dynamic_water() and s0.get("ready", false),
		"样板岛动态水未就绪: " + str(s0.get("error", "")))
	if not s0.get("ready", false):
		await cleanup_and_exit()
		return

	# 1. 在 10x 目标倍速下推进数帧，收集物理求解、渲染备料与主线程提交的真实拆分数据
	clock.set_target_rate(10.0)
	var target_rev: int = int(s0.revision) + 4
	deadline = Time.get_ticks_usec() + 30000000
	var s1 := s0
	while Time.get_ticks_usec() < deadline:
		await process_frame
		s1 = world.get_dynamic_water_stats()
		if int(s1.revision) >= target_rev and float(s1.sim_time_s) > 0.2:
			break
	check(int(s1.revision) > int(s0.revision) and float(s1.sim_time_s) > 0.0, "动态水未在 10x 下推进")
	check(s1.has("physics_solve_ms") and s1.has("render_prep_ms") and s1.has("fold_transition_ms") and
		s1.has("snapshot_capture_ms") and s1.has("fine_substeps_last_step") and s1.has("active_fine_cells"),
		"get_dynamic_water_stats 缺少分阶段耗时字段")

	# 2. L1 摘要 JSON 与 Dictionary 接口校验
	var summary_json: String = world.get_fold_summary_json(8)
	var summary_bytes := summary_json.to_utf8_buffer().size()
	report.summary_json_bytes = summary_bytes
	check(summary_bytes > 100 and summary_bytes <= 8192,
		"L1 摘要 JSON 体积超出门禁 (bytes=%d)" % summary_bytes)

	var summary: Dictionary = world.get_fold_summary(8)
	report.fold_summary = summary
	check(not summary.is_empty(), "get_fold_summary 返回空字典")
	check(int(summary.get("providers", 0)) >= 1, "FoldRegistry 未注册任何 Provider")
	var totals: Dictionary = summary.get("totals", {})
	check(int(totals.get("units", 0)) >= 4, "水系统上报单元数不足 4")
	var by_repr: Dictionary = summary.get("by_repr", {})
	check(by_repr.has("L1_SWE2D") and by_repr.has("Macro32m") and by_repr.has("Flight3D"),
		"by_repr 缺少 L1_SWE2D / Macro32m / Flight3D")
	var timing: Dictionary = summary.get("timing_ms", {})
	check(float(timing.get("physics_solve", 0.0)) > 0.0, "timing_ms.physics_solve 未记录有效耗时")
	check(float(timing.get("render_prep", 0.0)) > 0.0, "timing_ms.render_prep 未记录渲染备料耗时")
	check(float(timing.get("render_submit", 0.0)) >= 0.0, "timing_ms.render_submit 缺失")
	var bn: Dictionary = summary.get("rate_bottleneck", {})
	check(not str(bn.get("kind", "")).is_empty(), "rate_bottleneck.kind 为空")
	report.bottleneck = bn

	# 3. L3 单单元下钻与过滤查询
	var l1_path := "planet/g6068/i1/water/l1_swe/win"
	var unit_parsed = JSON.parse_string(world.get_fold_unit_json(l1_path))
	check(unit_parsed is Dictionary and bool(unit_parsed.get("found", false)),
		"L3 下钻未能查到 " + l1_path)
	if unit_parsed is Dictionary:
		var u: Dictionary = unit_parsed.get("unit", {})
		check(u.has("bounds") and u.has("metrics"), "L3 单元缺少 bounds 或 metrics")

	var query_parsed = JSON.parse_string(world.query_fold_units_json("water", "", 32))
	check(query_parsed is Dictionary and int(query_parsed.get("count", 0)) >= 4,
		"L3 按子系统筛选水单元数量异常")
	if query_parsed is Dictionary:
		var seen_paths := {}
		for item in query_parsed.get("units", []):
			var sp := str(item.get("scope_path", ""))
			check(not sp.is_empty() and not seen_paths.has(sp), "存在重复或空 scope_path: " + sp)
			seen_paths[sp] = true

	# 4. 暂停切窗触发 L2 跃迁事件
	clock.set_target_rate(0.0)
	var old_win: int = int(s1.window_id)
	var relocated := world.set_dynamic_water_center(float(s1.west_m) + 256.0 + 64.0, float(s1.north_m) + 256.0)
	check(relocated, "切窗请求失败")
	deadline = Time.get_ticks_usec() + 30000000
	while Time.get_ticks_usec() < deadline:
		await process_frame
		var cur := world.get_dynamic_water_stats()
		if cur.get("ready", false) and int(cur.window_id) != old_win:
			break
	var events_parsed = JSON.parse_string(world.get_fold_events_json(0, 64))
	check(events_parsed is Dictionary and int(events_parsed.get("count", 0)) >= 1,
		"切窗后 L2 跃迁事件缓冲未记录事件")
	report.events_count = int(events_parsed.get("count", 0)) if events_parsed is Dictionary else 0

	# 5. 导出完整 JSON 报告供 AI / 离线工具读取
	var exported: bool = world.export_fold_report_json(fold_report_path, 8, 128)
	check(exported and FileAccess.file_exists(fold_report_path), "export_fold_report_json 导出失败")
	if exported and FileAccess.file_exists(fold_report_path):
		var raw := FileAccess.get_file_as_string(fold_report_path)
		var doc = JSON.parse_string(raw)
		check(doc is Dictionary and doc.has("summary") and doc.has("events") and doc.has("units"),
			"导出的 fold_report.json 结构不完整")
		report.fold_report_bytes = raw.to_utf8_buffer().size()

	await cleanup_and_exit()


func cleanup_and_exit() -> void:
	if current_scene:
		current_scene.queue_free()
		await process_frame
		await process_frame
	report.retired = not is_instance_valid(world)
	check(report.retired, "退场未释放 World")
	write_report()


func write_report() -> void:
	report.ok = report.failures.is_empty()
	var dir := output.get_base_dir()
	if not dir.is_empty():
		DirAccess.make_dir_recursive_absolute(dir)
	var file := FileAccess.open(output, FileAccess.WRITE)
	if file == null:
		push_error("无法写入报告: " + output)
		quit(2)
		return
	file.store_string(JSON.stringify(report, "\t", true, true) + "\n")
	file.close()
	print("M1 FoldObservability ok=", report.ok, " summary_bytes=", report.get("summary_json_bytes", 0),
		" bottleneck=", report.get("bottleneck", {}).get("kind", ""), " events=", report.get("events_count", 0))
	quit(0 if report.ok else 1)
