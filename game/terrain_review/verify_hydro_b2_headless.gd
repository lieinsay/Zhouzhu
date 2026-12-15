extends SceneTree
## 真正的 hydro1 样板。沿首站开局流向固定测点，所有操作通过公开的 World 接口完成。

var clock: WorldClock
var world: World
var output := ""
var report := {"failures": [], "samples": [], "states": {}, "frames": 0,
	"max_relative": 0.0, "max_in_error_m3": 0.0, "max_sync_error_s": 0.0, "max_handoff_m3": 0.0}
var origin: Vector2
var direction: Vector2
var body_revision := -1
var revision := -1
var last_time := 0.0


func _initialize() -> void:
	main.call_deferred()


func check(ok: bool, message: String) -> void:
	if not ok and not report.failures.has(message):
		report.failures.append(message)
		push_error(message)


func inspect() -> Dictionary:
	var s := world.get_dynamic_water_stats()
	check(s.ready and s.error.is_empty(), "动态水后台异常")
	var delta := absf(s.injected_m3 - (s.hydro_supply_m3 + s.artificial_in_m3))
	var scale := maxf(1.0, s.initial_m3 + s.injected_m3 + s.pumped_m3 + s.boundary_out_m3)
	var residual := absf((s.current_m3 - s.initial_m3) - s.injected_m3 + s.pumped_m3 + s.boundary_out_m3)
	var relative := maxf(residual, s.residual_m3) / scale
	var sync := absf(clock.get_seconds() - 27000.0 - s.sim_time_s)
	report.max_in_error_m3 = maxf(report.max_in_error_m3, delta)
	report.max_relative = maxf(report.max_relative, relative)
	report.max_sync_error_s = maxf(report.max_sync_error_s, sync)
	check(delta <= 1.e-8 and relative <= 1.e-8 and s.pumped_m3 == s.artificial_pump_m3 and
		s.nan_inf_events == 0 and s.negative_depth_events == 0 and s.clamped_volume_m3 == 0,
		"水账、抽排或正性异常")
	check(s.body_water_revision == body_revision, "水工触发旧水情通道")
	check(sync < 1.e-7 and s.sim_time_s >= last_time and s.revision >= revision, "时钟或快照不同步")
	if s.revision != revision:
		report.frames += 1
		revision = s.revision
		last_time = s.sim_time_s
	return s


func probe(offset: float) -> Dictionary:
	var p := origin + direction * offset
	var r := world.get_river_at(p.x, p.y)
	check(r.get("dynamic_water", false) and r.dynamic_revision == revision and
		r.level == r.bed + r.depth, "测点未命中同一快照")
	return r


func save_state(label: String) -> Dictionary:
	var s := inspect()
	var state := {"stats": s, "up": probe(0), "dam": probe(8), "down": probe(16)}
	report.states[label] = state
	return state


func settle(label: String, before: Dictionary) -> Dictionary:
	var wanted: int = world.get_dynamic_water_works().revision
	var end := Time.get_ticks_usec() + 15000000
	var s := inspect()
	while s.works_revision != wanted and Time.get_ticks_usec() < end:
		await process_frame
		s = inspect()
	check(s.works_revision == wanted, "命令未生效 " + label)
	var change := absf(s.current_m3 - before.current_m3)
	report.max_handoff_m3 = maxf(report.max_handoff_m3, change)
	check(change == 0.0 and s.steps == before.steps and s.sim_time_s == before.sim_time_s and
		s.injected_m3 == before.injected_m3 and s.pumped_m3 == before.pumped_m3 and
		s.boundary_out_m3 == before.boundary_out_m3, "停钟交接丢失库存或改写历史账 " + label)
	return save_state(label)


func advance(label: String, duration: float) -> Dictionary:
	var s := inspect()
	var start: float = s.sim_time_s
	var end := Time.get_ticks_usec() + 60000000
	var peak := {"level": -INF, "speed": 0.0, "time": start, "speed_at_peak": 0.0}
	clock.set_target_rate(10)
	while s.sim_time_s - start < duration and Time.get_ticks_usec() < end:
		await process_frame
		var prior := revision
		s = inspect()
		if s.revision == prior:
			continue
		var up := probe(0)
		var down := probe(16)
		report.samples.append({"stage": label, "t": s.sim_time_s, "revision": s.revision,
			"up_level": up.level, "up_speed": up.current_speed_m_s, "down_level": down.level,
			"down_speed": down.current_speed_m_s, "down_depth": down.depth})
		if down.level > peak.level:
			peak.level = down.level
			peak.time = s.sim_time_s
			peak.speed_at_peak = down.current_speed_m_s
		peak.speed = maxf(peak.speed, down.current_speed_m_s)
	clock.set_target_rate(0)
	check(s.sim_time_s - start >= duration, "推进超时 " + label)
	var state := save_state(label)
	state.peak = peak
	print("B2 ", label, " t=", s.sim_time_s, " up=", state.up.level, " up_v=", state.up.current_speed_m_s,
		" down=", state.down.level, " down_v=", state.down.current_speed_m_s, " peak=", peak)
	return state


func exercise() -> void:
	var initial := save_state("initial")
	var yaw := direction.angle()
	var src := origin - direction * 12.0
	var params := {"x": src.x, "z": src.y, "yaw_rad": yaw, "length_m": 12.0, "width_m": 16.0,
		"speed_m_s": 5.0, "flow_m3s": 240.0, "ramp_s": 0.5}
	var invalid := params.duplicate()
	invalid.merge({"flow_m3s": 5000.0, "length_m": 2.0, "width_m": 2.0}, true)
	print("B2 checking rejected coverage")
	check(world.add_dynamic_water_source(invalid) == 0, "单格大流量未拒绝")
	report.rejection = world.get_dynamic_water_works().last_error
	print("B2 rejection=", report.rejection)
	check(not report.rejection.is_empty(), "拒绝缺少原因")
	var inlet := world.add_dynamic_water_source(params)
	print("B2 inlet=", inlet)
	check(inlet > 0 and not world.update_dynamic_water_source(inlet, {"enabled": 1}), "源编号或布尔参数校验失败")
	check(world.update_dynamic_water_source(inlet, {"enabled": true}), "更新水源失败")
	var installed := await settle("source_installed", initial.stats)
	check(installed.stats.source_count == 1, "水源数量不符")
	var flowing := await advance("flowing", 8.0)
	check(flowing.stats.artificial_in_m3 > 0 and flowing.up.depth > initial.up.depth and
		flowing.up.current_speed_m_s > initial.up.current_speed_m_s, "定向注水后下游水头与流速未抬升")
	check(absf(flowing.stats.artificial_in_m3 - 240.0 * (flowing.stats.sim_time_s - 0.25)) < 1.e-8,
		"渐增流量与解析积分不符")

	var axis := origin + direction * 8.0
	var dam := world.add_dynamic_water_dam({"x": axis.x, "z": axis.y, "yaw_rad": yaw + PI * 0.5,
		"length_m": 80.0, "thickness_m": 4.0, "crest_y_m": flowing.up.level + 4.0,
		"gate_width_m": 12.0, "gate_open": 0.0})
	check(dam > 0 and dam != inlet and not world.update_dynamic_water_dam(dam, {"gate_open": 1.5}),
		"坝编号或闸门参数校验失败")
	var built := await settle("built", flowing.stats)
	check(built.stats.dam_count == 1 and built.stats.bed_version > flowing.stats.bed_version and
		built.dam.bed > built.dam.natural_bed and built.dam.depth == flowing.dam.depth, "筑坝水柱或床面错误")
	report.registered = world.get_dynamic_water_works()
	var held := await advance("held", 12.0)
	check(held.up.level > flowing.up.level and held.down.depth < flowing.down.depth, "未形成坝前蓄水和坝后退水")
	check(world.update_dynamic_water_dam(dam, {"gate_open": 1.0}), "开闸失败")
	var open := await settle("opened", held.stats)
	check(open.stats.bed_version > held.stats.bed_version and open.dam.bed == open.dam.natural_bed,
		"开闸未降到原生床面")
	var released := await advance("released", 5.0)
	check(released.peak.level > held.down.level and released.peak.speed_at_peak > held.down.current_speed_m_s,
		"开闸泄洪波未到达下游")
	check(world.remove_dynamic_water_dam(dam), "撤坝失败")
	var removed := await settle("removed", released.stats)
	check(removed.stats.bed_version > released.stats.bed_version and removed.stats.dam_count == 0 and
		removed.dam.bed == removed.dam.natural_bed, "撤坝后床面错误")
	var flood := await advance("flood", 4.0)
	check(flood.peak.level > released.down.level and flood.peak.speed > released.down.current_speed_m_s,
		"撤坝后下游水位与流速未超过仅开闸时的读数")
	var pump := world.add_dynamic_water_source({"x": origin.x, "z": origin.y, "length_m": 8.0,
		"width_m": 8.0, "flow_m3s": -32.0})
	check(pump > 0 and pump != inlet and world.update_dynamic_water_source(inlet, {"enabled": false}), "抽排或停源失败")
	await settle("pump_installed", flood.stats)
	var pumped := await advance("pumped", 2.0)
	var requested: float = 32.0 * (pumped.stats.sim_time_s - flood.stats.sim_time_s)
	check(absf(pumped.stats.artificial_pump_m3 - requested) < 1.e-8 and pumped.stats.hydro_supply_m3 > 0,
		"深水区抽水与请求量不符或未记录天然供水")
	check(absf(pumped.stats.artificial_in_m3 - flood.stats.artificial_in_m3 - 60.0) < 1.e-8,
		"线性停源积分错误")
	check(world.remove_dynamic_water_source(pump) and world.clear_dynamic_water_works(), "清空水工失败")
	var final := await settle("cleared", pumped.stats)
	check(final.stats.source_count == 0 and final.stats.dam_count == 0 and
		world.get_dynamic_water_works().sources.is_empty(), "清空后残留水工")
	check(not world.update_dynamic_water_source(inlet, {"enabled": true}) and
		not world.remove_dynamic_water_dam(dam), "已移除的编号应拒绝")
	# 在运行中编辑，核验旧命令已完成但尚未接收的快照不会越过命令边界。
	clock.set_target_rate(10)
	var deadline := Time.get_ticks_usec() + 15000000
	var s := inspect()
	while s.sim_time_s == final.stats.sim_time_s and Time.get_ticks_usec() < deadline:
		await process_frame
		s = inspect()
	var live := world.add_dynamic_water_source(params)
	check(live > pump and world.update_dynamic_water_source(live, {"flow_m3s": 12.0}) and
		world.clear_dynamic_water_works(), "推进期间连续增改清失败")
	var wanted: int = world.get_dynamic_water_works().revision
	var anchor: float = s.sim_time_s
	while (s.sim_time_s <= anchor or s.works_revision != wanted) and Time.get_ticks_usec() < deadline:
		await process_frame
		s = inspect()
	clock.set_target_rate(0)
	check(s.works_revision == wanted and s.sim_time_s > anchor and s.source_count == 0 and
		s.artificial_in_m3 == final.stats.artificial_in_m3, "连续命令后未从正确版本继续推进")
	report.live = s
	report.static_revision_delta = s.body_water_revision - body_revision


func main() -> void:
	var args := OS.get_cmdline_user_args()
	for arg in args:
		if arg.begins_with("--b2-report="):
			output = arg.trim_prefix("--b2-report=")
	if output.is_empty() or not args.has("--hydro1") or DisplayServer.get_name() != "headless":
		quit(2)
		return
	report.version = Engine.get_version_info().string
	report.renderer = DisplayServer.get_name()
	clock = root.get_node("GameClock") as WorldClock
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn") != OK:
		quit(2)
		return
	while not current_scene:
		await process_frame
	clock.set_target_rate(0)
	world = current_scene.get_node("World") as World
	var deadline := Time.get_ticks_usec() + 90000000
	while Time.get_ticks_usec() < deadline:
		await process_frame
		if world.is_loaded() and current_scene.can_process() and world.get_dynamic_water_stats().ready:
			break
	var s := world.get_dynamic_water_stats()
	check(s.ready and clock.day_seconds == 86400.0 and clock.get_calendar_day() == 85.3125, "物理开局失败")
	if s.ready:
		body_revision = s.body_water_revision
		var p: Dictionary = current_scene.get_node("Review").stations[0]
		origin = Vector2(p.x, p.z)
		var water := world.get_river_at(origin.x, origin.y)
		direction = Vector2(water.current_x_m_s, water.current_z_m_s).normalized()
		check(direction.length() > 0 and water.dynamic_water and water.wet, "首站无天然流向")
		report.station = {"x": origin.x, "z": origin.y, "yaw_rad": direction.angle()}
		if report.failures.is_empty():
			await exercise()
	current_scene.queue_free()
	await process_frame
	await process_frame
	report.retired = not is_instance_valid(world) and not clock.is_external_pace() and clock.day_seconds == 2400.0
	check(report.retired, "世界或时钟未退场")
	report.ok = report.failures.is_empty()
	var file := FileAccess.open(output, FileAccess.WRITE)
	if file == null:
		quit(2)
		return
	file.store_string(JSON.stringify(report, "\t", true, true) + "\n")
	file.close()
	print("B2 hydro1 ok=", report.ok, " frames=", report.frames, " output=", output)
	quit(0 if report.ok else 1)
