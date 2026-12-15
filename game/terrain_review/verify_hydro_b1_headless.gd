extends SceneTree
## 与 Play-Body3D 共用场景与 --terrain-package。期望模式只用于断言，不参与模式选择。

var report := {"failures": [], "rates": [], "snapshots": 0, "max_sync_error_s": 0.0,
	"max_relative": 0.0, "max_supply_error_m3": 0.0}
var output := ""
var clock: WorldClock
var world: World
var opening := 0.0
var body_revision := -1
var last_revision := 0
var last_sim := 0.0
var probe: Dictionary


func _initialize() -> void:
	run.call_deferred()


func check(ok: bool, what: String) -> void:
	if not ok and not report.failures.has(what):
		report.failures.append(what)
		push_error(what)


func inspect(s: Dictionary) -> void:
	check(s.get("error", "").is_empty(), "动态水后台异常")
	if not s.ready:
		return
	var sync := absf((clock.get_calendar_day() - opening) * 86400.0 - s.sim_time_s)
	var relative := absf(s.residual_m3) / maxf(1.0, s.initial_m3 + s.injected_m3 + s.pumped_m3 + s.boundary_out_m3)
	var supply_error := absf(s.hydro_supply_m3 - s.injected_m3)
	report.max_sync_error_s = maxf(report.max_sync_error_s, sync)
	report.max_relative = maxf(report.max_relative, relative)
	report.max_supply_error_m3 = maxf(report.max_supply_error_m3, supply_error)
	check(sync < 1.e-7 and absf(clock.get_seconds() - 27000.0 - s.sim_time_s) < 1.e-7 and
		absf(clock.get_calendar_day() - s.calendar_day) < 1.e-11, "时钟和已发布快照不同步")
	check(relative <= 1.e-8 and supply_error < 1.e-8 and s.negative_depth_events == 0 and
		s.nan_inf_events == 0 and s.clamped_volume_m3 == 0.0 and s.pumped_m3 == 0.0, "水账、供水或正性异常")
	check(s.body_water_revision == body_revision, "动态水更新改动了静态水面版本")
	check(s.revision >= last_revision and s.sim_time_s >= last_sim, "快照版本或时间倒退")
	if s.revision == last_revision:
		check(s.sim_time_s == last_sim, "同一版本出现多个时刻")
		return
	report.snapshots += 1
	last_revision = s.revision
	last_sim = s.sim_time_s
	var i := floori((probe.x - s.west_m) / s.cell_m)
	var j := floori((probe.z - s.north_m) / s.cell_m)
	var raw := world.get_dynamic_water_cell(i, j)
	var q := world.get_river_at(probe.x, probe.z)
	check(not raw.is_empty() and q.get("dynamic_water", false) and q.dynamic_revision == s.revision and
		raw.revision == s.revision and q.sim_time_s == s.sim_time_s and q.bed == raw.bed_y and
		q.depth == raw.depth_m and q.level == raw.bed_y + raw.depth_m and q.wet == (raw.depth_m >= 0.08) and
		q.current_x_m_s == raw.vx_m_s and q.current_z_m_s == raw.vz_m_s and
		absf(q.current_speed_m_s - sqrt(raw.vx_m_s * raw.vx_m_s + raw.vz_m_s * raw.vz_m_s)) < 1.e-10,
		"坐标点查与只读动态格数据不一致")


func pause_probe() -> void:
	clock.set_target_rate(0.0)
	var before := world.get_dynamic_water_stats()
	var time := clock.get_seconds()
	var until := Time.get_ticks_usec() + 200000
	while Time.get_ticks_usec() < until:
		await process_frame
		var s := world.get_dynamic_water_stats()
		inspect(s)
		check(s.revision == before.revision and s.sim_time_s == before.sim_time_s and
			clock.get_seconds() == time and s.actual_rate == 0.0, "暂停期间有迟到进度")
	report.rates.append({"target": 0, "elapsed_s": clock.get_seconds() - time, "revision": before.revision})


func measure(rate: float) -> void:
	clock.set_target_rate(rate)
	var start := Time.get_ticks_usec()
	var first := world.get_dynamic_water_stats()
	var count := int(report.snapshots)
	var s := first
	while Time.get_ticks_usec() - start < 30000000:
		await process_frame
		s = world.get_dynamic_water_stats()
		inspect(s)
		if not report.failures.is_empty() or (report.snapshots - count >= 8 and Time.get_ticks_usec() - start >= 750000):
			break
	var wall := (Time.get_ticks_usec() - start) * 1.e-6
	var progressed: float = s.sim_time_s - first.sim_time_s
	check(report.snapshots - count >= 8 and progressed > 0.0 and s.target_rate == rate and
		s.actual_rate > 0.0 and is_finite(s.actual_rate) and s.actual_rate == clock.get_actual_rate(),
		"未获得指定倍率的连续动态快照")
	check(s.injected_m3 > first.injected_m3 and s.boundary_out_m3 >= first.boundary_out_m3 and
		s.boundary_out_m3 == s.rim_outflow_m3, "供水或岛缘外排账未接续")
	report.rates.append({"target": rate, "wall_s": wall, "accepted_s": progressed,
		"observed_rate": progressed / wall, "actual_rate": s.actual_rate, "revision": s.revision,
		"published_frames": report.snapshots - count, "clock_s": clock.get_seconds(), "sim_time_s": s.sim_time_s})


func run() -> void:
	var args := OS.get_cmdline_user_args()
	var dynamic := args.has("--hydro1")
	for arg in args:
		if arg.begins_with("--b1-report="):
			output = arg.trim_prefix("--b1-report=")
	if output.is_empty() or DisplayServer.get_name() != "headless" or dynamic == args.has("--phase6"):
		quit(2)
		return
	clock = root.get_node("GameClock") as WorldClock
	report.mode = "hydro1" if dynamic else "phase6"
	report.renderer = DisplayServer.get_name()
	report.version = Engine.get_version_info().string
	report.before_day_seconds = clock.day_seconds
	check(clock.day_seconds == 2400.0 and not clock.is_external_pace(), "默认时钟配置被改写")
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn") != OK:
		check(false, "样板场景无法加载")
		write_report()
		return
	while not current_scene:
		await process_frame
	world = current_scene.get_node("World") as World
	var review := current_scene.get_node("Review")
	probe = review.stations[0]
	opening = clock.get_calendar_day()
	report.opening = opening
	report.day_seconds = clock.day_seconds
	report.external = clock.is_external_pace()
	check(clock.day_seconds == (86400.0 if dynamic else 2400.0) and report.external == dynamic,
		"样板日长或外控模式错误")
	if dynamic:
		check(opening == 85.3125 and clock.get_hour() == 7.5 and clock.get_target_rate() == 1.0, "开局未按 1 倍对齐第 85 天 07:30")
		clock.set_target_rate(0.0)
	var deadline := Time.get_ticks_usec() + 90000000
	while Time.get_ticks_usec() < deadline:
		await process_frame
		if not world.is_loaded() or not current_scene.can_process():
			continue
		var stats := world.get_dynamic_water_stats()
		if not dynamic or stats.ready or not stats.get("error", "").is_empty():
			break
	check(world.is_loaded() and current_scene.can_process(), "实岛安装未完成")
	check(world.has_dynamic_water() == dynamic, "动态水启用状态不符")
	report.loaded = world.is_loaded()
	report.active = world.has_dynamic_water()
	if report.failures.is_empty():
		report.first_query = world.get_river_at(probe.x, probe.z)
		check(report.first_query.get("island_body", false) and report.first_query.depth > 0.0, "开局实岛河谷无有效水深")
		if dynamic:
			await verify_dynamic(review)
		else:
			var previous := clock.get_seconds()
			await physics_frame
			await physics_frame
			report.legacy_advance_s = clock.get_seconds() - previous
			check(report.legacy_advance_s > 0.0 and not report.first_query.get("dynamic_water", false) and
				report.first_query.source_snapshot and clock.day_seconds == 2400.0, "旧时钟或原生点查退化")
			var legacy := world.get_dynamic_water_stats()
			report.no_dynamic_mesh = not world.has_node("DynamicWater") and not world.has_node("DynamicWaterDams")
			report.static_clip_disabled = legacy.static_water_clip.z < legacy.static_water_clip.x and \
				legacy.static_far_clip.z < legacy.static_far_clip.x
			check(report.no_dynamic_mesh and report.static_clip_disabled, "阶段六意外启用动态网格或裁剪")
	current_scene.queue_free()
	await process_frame
	await process_frame
	report.retired = not is_instance_valid(world)
	report.restored_day_seconds = clock.day_seconds
	check(report.retired and clock.day_seconds == 2400.0 and not clock.is_external_pace(), "退场未释放世界或恢复原时钟")
	write_report()


func verify_dynamic(review: Node) -> void:
	var s := world.get_dynamic_water_stats()
	check(s.ready and s.get("error", "").is_empty(), "后台启动失败 " + str(s.get("error", "")))
	if not s.ready:
		return
	body_revision = s.body_water_revision
	report.initial = s
	check(s.columns == 256 and s.rows == 256 and s.cell_m == 2.0 and s.sim_time_s == 0.0 and
		s.initial_m3 > 0.0 and s.initial_m3 == s.current_m3, "动态初态、面积或时间错误")
	inspect(s)
	var other: Dictionary = review.stations[1]
	var outside := world.get_river_at(other.x, other.z)
	report.outside = outside
	check(outside.get("island_body", false) and not outside.get("dynamic_water", false), "区外没有回退天然水情")
	await pause_probe()
	for rate in [1.0, 10.0, 100.0]:
		await measure(rate)
		if not report.failures.is_empty():
			return
	await pause_probe()
	report.final = world.get_dynamic_water_stats()
	report.final_query = world.get_river_at(probe.x, probe.z)
	check(report.final.reflux_out_m3 > 0 and report.final.reflux_in_m3 > 0 and
		report.final.hydro_supply_m3 > 0, "粗细双向交换或天然供水没有入账")
	# 在停钟状态走 Alt 切站的实际落点预读和瞬移路径，不接收迟到的时间。
	var old_window: int = report.final.window_id
	review.request_station(1)
	var deadline := Time.get_ticks_usec() + 45000000
	while Time.get_ticks_usec() < deadline:
		await process_frame
		s = world.get_dynamic_water_stats()
		if s.ready and s.window_id != old_window and review.completed_request == review.request_serial:
			break
	check(s.ready and s.window_id != old_window and review.completed_request == review.request_serial and
		s.sim_time_s == report.final.sim_time_s and s.window_start_s == s.sim_time_s and s.steps == 0,
		"暂停切站未在停钟时刻完成重定位")
	probe = other
	inspect(s)
	report.relocated = s
	clock.set_target_rate(1.0)
	deadline = Time.get_ticks_usec() + 30000000
	while s.sim_time_s == report.final.sim_time_s and Time.get_ticks_usec() < deadline:
		await process_frame
		s = world.get_dynamic_water_stats()
		inspect(s)
	report.resumed_s = s.sim_time_s - report.final.sim_time_s
	check(report.resumed_s > 0.0 and s.steps > 0, "切站后不能恢复推进")
	report.static_revision_delta = s.body_water_revision - body_revision
	check(report.static_revision_delta == 0, "切站触发静态水情发布")


func write_report() -> void:
	report.ok = report.failures.is_empty()
	var file := FileAccess.open(output, FileAccess.WRITE)
	if file == null:
		quit(2)
		return
	file.store_string(JSON.stringify(report, "\t", true, true) + "\n")
	file.close()
	print("B1 ", report.mode, " ok=", report.ok, " frames=", report.snapshots, " output=", output)
	quit(0 if report.ok else 1)
