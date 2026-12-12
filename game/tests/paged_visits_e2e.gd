extends SceneTree
## 从真实开局经 Expedition 跳转。输出必须是独立目录，第二次启动只复核落盘状态。
const STORY := preload("res://world_seed42.tscn")
const LIMIT := 24000000
const HOME := 6068
const A := 5760
const B := 6069
const TRANSFER := 6329

var main: Expedition
var provider: GroupProvider
var stream: GroupStream
var player: Player
var out: String
var data: String
var records := []
var probe: Vector3
var field: Vector2i
var payload: Dictionary


func _initialize() -> void:
	call_deferred("_run")


func _fail(reason: String) -> bool:
	push_error("VISIT_FAIL " + reason)
	quit(1)
	return false


func _arrived(node: int) -> bool:
	var world := stream.get_group_world(node)
	return stream.get_anchor_node() == node and world and world.is_loaded() and world.is_physics_on() \
			and player.is_on_floor() and world.is_ready_at(player.global_position) and main.get_jump_state().stage == 0


func _jump(node: int) -> bool:
	var t := Time.get_ticks_usec()
	var last := t
	var peak := 0
	var worst := ""
	var ready := 0
	var loaded := 0
	var frames := 0
	var cached := provider.is_available(node)
	if not main.request_planet_jump(node):
		return _fail("不能请求 %d %s" % [node, main.get_jump_state()])
	while Time.get_ticks_usec() - t < 150000000:
		await process_frame
		var now := Time.get_ticks_usec()
		frames += 1
		var req := provider.get_request(node)
		if req.state == GroupProvider.FAILED:
			return _fail(str(req))
		if ready == 0 and req.state == GroupProvider.READY:
			ready = now
		var world := stream.get_group_world(node)
		if loaded == 0 and world and world.is_loaded():
			loaded = now
		if now - last > 50000:
			print("VISIT_SLOW ", node, " ", (now-last)*0.001, " ms ", main.get_jump_state().stage, " shift ", main.get_last_shift_ms(), " channels ", world.get_stream_frame(Engine.get_process_frames()-1) if world else {})
		if now - last > peak:
			peak = now - last
			worst = "%d/%d" % [req.state, main.get_jump_state().stage]
		last = now
		if _arrived(node):
			var stats := provider.get_stats()
			var row := {"node":node, "cached":cached, "package_ms":(ready-t)*0.001,
				"loaded_ms":(loaded-t)*0.001, "floor_ms":(now-t)*0.001, "frames":frames,
				"worst_frame_ms":peak*0.001, "worst_request_jump_stage":worst,
				"visit_bytes":stats.visit_bytes, "peak_bytes":stats.visit_peak_bytes,
				"evictions":stats.visit_evicted, "where":main.get_jump_state().last.where}
			if node == A or node == B:
				var dir := provider.find_group(node)
				var stamp: Dictionary = JSON.parse_string(FileAccess.get_file_as_string(dir.path_join("stamp.json")))
				row.seconds = stamp.seconds
				row.generator = stamp.generator.commit
				row.package = _measure(dir, node)
				if row.package.is_empty() or row.package.bytes != stats.visit_bytes:
					return _fail("走访包体积、版本或岛数不符")
				if stamp.get("visit_zib_version") != 5 or stats.visit_bytes > LIMIT or stats.visit_peak_bytes > LIMIT * 2:
					return _fail("走访版本或限额错误")
			print("VISIT_JUMP ", JSON.stringify(row))
			records.append(row)
			return true
		if main.get_jump_state().stage == 0 and stream.get_jump_node() == -1 and stream.get_anchor_node() != node:
			return _fail(str(main.get_jump_state()))
	return _fail("等待超时 %s %s" % [main.get_jump_state(),provider.get_request(node)])


func _leave(node: int) -> bool:
	# 6069 在回到 6068 码头时仍在近景保留带内，改经远方随包群使其正常卸载。
	if not await _jump(TRANSFER if node == B else HOME):
		return false
	var last := Time.get_ticks_usec()
	var peak := 0
	var deadline := Time.get_ticks_msec() + 35000
	while Time.get_ticks_msec() < deadline:
		await process_frame
		var now := Time.get_ticks_usec()
		peak = maxi(peak, now - last)
		if now - last > 50000:
			print("VISIT_SLOW_LEAVE ", node, " ", (now-last)*0.001, " ms")
		last = now
		if stream.get_group_world(node) == null and stream.get_graveyard_size() == 0:
			records.back().retirement_frame_ms = peak * 0.001
			stream.save_world()
			records.back().explicit_save_ms = (Time.get_ticks_usec() - now) * 0.001
			return true
	return _fail("离开的群没有卸载 %d %s" % [node,stream.get_group_state(node)])


func _measure(dir: String, node: int) -> Dictionary:
	var parts := {}
	var islands := 0
	var total := 0
	for sub in ["", "watershed"]:
		var folder := dir.path_join(sub)
		for file in DirAccess.get_files_at(folder):
			var f := FileAccess.open(folder.path_join(file), FileAccess.READ)
			var key: String = sub.path_join(file)
			if file.ends_with(".zib"):
				if f.get_buffer(4).get_string_from_ascii() != "ZIB1" or f.get_32() != 5:
					return {}
				key = "zib"
				islands += 1
			parts[key] = parts.get(key, 0) + f.get_length()
			total += f.get_length()
	if islands == 0 or FileAccess.get_file_as_string(dir.path_join("visit.id")).strip_edges() != "ZIB5 %d %d" % [node, islands]:
		return {}
	return {"bytes":total, "parts":parts, "islands":islands}


func _hashes() -> Dictionary:
	var result := {}
	var dir := provider.find_group(A)
	for sub in ["", "watershed"]:
		var folder := dir.path_join(sub)
		for file in DirAccess.get_files_at(folder):
			if file == "stamp.json":
				continue
			var path := folder.path_join(file)
			if file.ends_with(".zib"):
				var f := FileAccess.open(path, FileAccess.READ)
				if f.get_buffer(4).get_string_from_ascii() != "ZIB1" or f.get_32() != 5:
					return {}
			result[sub.path_join(file)] = FileAccess.get_sha256(path)
	return result


func _edit() -> bool:
	var world := stream.get_group_world(A)
	var farm := world.get_node("Farm") as Farm
	for offset in [Vector3.ZERO, Vector3(150,0,0), Vector3(-150,0,0), Vector3(0,0,150), Vector3(0,0,-150)]:
		field = farm.find_nearest_arable(player.global_position + offset)
		if farm.available_action(field,false) == Farm.ACTION_TILL:
			farm.perform(field,Farm.ACTION_TILL,"")
			break
	if farm.get_plot(field) != Farm.PLOT_TILLED:
		return _fail("未能找到并开垦田地")
	probe = farm.get_cell_center(field) + Vector3(8,0,0)
	if not world.set_edit_step_at(probe.x,probe.z,-2):
		return _fail("改地失败")
	stream.save_world()
	print("VISIT_EDIT ", probe, " ", field)
	return _check_state()


func _check_state() -> bool:
	var world := stream.get_group_world(A)
	var farm := world.get_node("Farm") as Farm
	if world.get_edit_step_at(probe.x,probe.z) != -2 or farm.get_plot(field) != Farm.PLOT_TILLED:
		return _fail("营造或田地记忆不一致")
	if payload.is_empty() or _hashes() != payload:
		return _fail("走访重建后有效载荷不同")
	return true


func _saves() -> Dictionary:
	var result := {}
	for sub in ["works","memory"]:
		var path := data.path_join(sub).path_join("%d.gcz" % A)
		if FileAccess.file_exists(path):
			result[sub] = {"sha256":FileAccess.get_sha256(path), "bytes":FileAccess.open(path,FileAccess.READ).get_length()}
	return result


func _fixtures() -> Dictionary:
	var src := out.get_base_dir().get_base_dir().path_join("edit-fixtures")
	var result := {}
	for name in ["single", "sparse4096", "uniform", "alternating", "scattered"]:
		var raw := FileAccess.get_file_as_bytes(src.path_join(name + ".txt"))
		var path := out.path_join(name + ".gcz")
		var f := FileAccess.open_compressed(path, FileAccess.WRITE, FileAccess.COMPRESSION_ZSTD)
		if raw.is_empty() or not f or not f.store_buffer(raw):
			return {}
		f.close()
		f = FileAccess.open_compressed(path, FileAccess.READ, FileAccess.COMPRESSION_ZSTD)
		if not f or raw != f.get_buffer(f.get_length()):
			return {}
		f.close()
		result[name] = {"raw":raw.size(), "compressed":FileAccess.open(path, FileAccess.READ).get_length()}
	return result


func _run() -> void:
	var args := OS.get_cmdline_user_args()
	if args.is_empty() or not args[0].is_absolute_path() or args[0].begins_with("res://"):
		_fail("需要独立测试目录")
		return
	out = args[0]
	var restart := args.has("--restart")
	var state_path := out.path_join("visit.json")
	var profile := out.path_join("profile")
	if not restart and DirAccess.dir_exists_absolute(profile):
		_fail("拒绝覆盖已有目录")
		return
	main = STORY.instantiate() as Expedition
	provider = main.get_node("GroupProvider")
	stream = main.get_node("GroupStream")
	player = main.get_node("Player")
	provider.world_dir = profile
	provider.prefetch = false
	stream.settlements_dir = profile.path_join("settlements")
	if not provider.enable_paged_visits(LIMIT):
		_fail("未启动分页走访")
		return
	root.add_child(main)
	current_scene = main
	data = provider.get_island_data_dir()
	var deadline := Time.get_ticks_msec() + 60000
	while not _arrived(HOME) or provider.get_stats().visit_restoring > 0:
		if Time.get_ticks_msec() > deadline:
			_fail("剧情开局或远景恢复超时")
			return
		await physics_frame
	if not provider.find_group(HOME).begins_with("res://") or not provider.can_generate():
		_fail("剧情包或配置无效 " + provider.get_problem())
		return
	print("VISIT_START ",data)
	var saved := {}
	if restart:
		var prior: Dictionary = JSON.parse_string(FileAccess.get_file_as_string(state_path))
		payload = prior.payload
		field = Vector2i(prior.field[0],prior.field[1])
		probe = Vector3(prior.probe[0],0,prior.probe[1])
		if not provider.is_available(A):
			_fail("重启未恢复缓存包 " + str(provider.get_group_info(A)))
			return
		var actual := _saves()
		for sub in ["memory","works"]:
			if not actual.has(sub) or actual[sub].sha256 != prior.saved[sub].sha256 or actual[sub].bytes != int(prior.saved[sub].bytes):
				_fail("重启后存档未保留 " + sub + " " + str(actual))
				return
	else:
		if not await _jump(A):
			return
		payload = _hashes()
		if not _edit() or not await _leave(A):
			return
		saved = _saves()
		if saved.size() != 2:
			_fail("未完整保存")
			return
		if not await _jump(B):
			return
		if provider.is_available(A) or provider.get_request(A).state != GroupProvider.NONE \
				or DirAccess.dir_exists_absolute(data.path_join("groups/%d" % A)) or _saves() != saved:
			_fail("未淘汰、仍标为就绪或存档变化")
			return
		print("VISIT_EVICTED ",JSON.stringify(saved))
		if not await _leave(B):
			return
	if not await _jump(A) or not _check_state():
		return
	if not restart and (provider.is_available(B) or provider.get_stats().visit_evicted != 2):
		_fail("重访未触发第二次淘汰")
		return
	if not await _leave(A):
		return
	var result := {"jumps":records, "limit":LIMIT, "payload":payload, "saved":_saves(),
		"preserved_during_eviction":saved, "field":[field.x,field.y],"probe":[probe.x,probe.z],
		"edit_steps":-2, "plot_tilled":true, "restart":restart}
	if not restart:
		result.edit_fixtures = _fixtures()
		if result.edit_fixtures.is_empty():
			_fail("改地压缩样本读回不一致")
			return
	var file := FileAccess.open(out.path_join("restart.json") if restart else state_path,FileAccess.WRITE)
	file.store_string(JSON.stringify(result,"  "))
	file.close()
	print("VISIT_PASS ",restart)
	quit(0)
