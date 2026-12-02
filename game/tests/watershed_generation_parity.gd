extends SceneTree
## 将 seed42 的离线整群包与从空缓存发起的 GroupProvider 请求逐文件比较。
## Godot --headless --path game --script res://tests/watershed_generation_parity.gd -- <离线岛群绝对路径>

const GROUP_FILES := ["world.json", "terrain.bin", "weather.tsv", "sites.tsv", "resources.tsv", "lakes.tsv"]
const PLANET := "res://planet/seed42"


func _initialize() -> void:
	call_deferred("_run")


func _fail(message: String) -> void:
	push_error("watershed_generation_parity: " + message)
	quit(1)


func _identical(first: String, second: String) -> bool:
	return FileAccess.file_exists(first) and FileAccess.file_exists(second) and FileAccess.get_sha256(first) == FileAccess.get_sha256(second)


func _run() -> void:
	var args := OS.get_cmdline_user_args()
	if args.size() != 1:
		_fail("需要离线岛群包的绝对路径")
		return
	var source := args[0]
	var metadata = JSON.parse_string(FileAccess.get_file_as_string(source.path_join("world.json")))
	var stamp = JSON.parse_string(FileAccess.get_file_as_string(source.path_join("stamp.json")))
	if not metadata is Dictionary or not stamp is Dictionary or metadata.get("source", {}).get("seed") != 42 or metadata.get("hydro", {}).get("watershed_source_version") != 1:
		_fail("参考包缺少 seed42 的流域来源或生成记录")
		return
	var node := int(metadata.source.node)
	var day := float(metadata.hydro.watershed_calendar_day)
	var destination := "user://watershed-parity-%s-%d" % [Time.get_unix_time_from_system(), Time.get_ticks_usec()]
	if DirAccess.make_dir_recursive_absolute(destination) != OK:
		_fail("无法建立空缓存")
		return
	# 让游戏从正常的 res:// 配置入口读取这份离线包内的同一份配置。
	var archive := destination.path_join("config.pck")
	var pack := PCKPacker.new()
	if pack.pck_start(archive) != OK or pack.add_file(PLANET.path_join("config.tsv"), source.path_join("watershed/config.tsv")) != OK or pack.flush() != OK or not ProjectSettings.load_resource_pack(archive):
		_fail("无法装入参考包的生成配置")
		return
	var clock := root.get_node("GameClock") as WorldClock
	clock.set_physics_process(false)
	clock.calendar_start = floori(day)
	clock.calendar_shift = 0
	clock.restart((day - floorf(day)) * 24.)
	var planet := PlanetView.new()
	planet.name = "PlanetView"
	planet.planet_dir = PLANET
	root.add_child(planet)
	var provider := GroupProvider.new()
	provider.world_dir = destination
	provider.repo_dir = destination.path_join("empty-repository")
	provider.full_lods = true
	provider.prefetch = false
	root.add_child(provider)
	if provider.get_stats().backend != "cpp" or not provider.find_group(node).is_empty() or clock.get_calendar_day() != day:
		_fail("原生入口、空缓存或游戏时刻与参考包不符")
		return
	provider.request(node, GroupProvider.URGENT)
	var limit_s := maxf(420., 4. * float(stamp.seconds.generate) + 90.)
	var deadline := Time.get_ticks_msec() + ceili(1000. * limit_s)
	while Time.get_ticks_msec() < deadline:
		await process_frame
		var status := provider.get_request(node)
		if status.state == GroupProvider.FAILED:
			_fail(str(status))
			return
		if status.state == GroupProvider.READY:
			break
	var generated := provider.find_group(node)
	if generated.is_empty():
		_fail("按需生成超时")
		return
	var names := DirAccess.get_files_at(source.path_join("watershed"))
	if names != DirAccess.get_files_at(generated.path_join("watershed")):
		_fail("两份流域文件清单不同")
		return
	for name in names:
		var relative := "watershed".path_join(name)
		if not _identical(source.path_join(relative), generated.path_join(relative)):
			_fail("流域源数据不同 " + relative)
			return
	var river_file := "rivers.bin" if FileAccess.file_exists(source.path_join("rivers.bin")) else "rivers.tsv"
	for name in GROUP_FILES + [river_file]:
		if not _identical(source.path_join(name), generated.path_join(name)):
			_fail("岛群数据不同 " + name)
			return
	var lod := generated.get_base_dir().get_base_dir().path_join("lods").path_join(str(node))
	if not _identical(source.path_join("lod.bin"), lod + ".bin") or not _identical(source.path_join("lod-weather.bin"), lod + ".wx"):
		_fail("岛群远景或天气不同")
		return
	print("SAME_GENERATOR ", JSON.stringify({"node":node, "days":day, "backend":provider.get_stats().backend,
			"island_dir":ProjectSettings.globalize_path(generated), "source_files":names.size(),
			"group_files":GROUP_FILES.size(), "embedded_lod_files":2}))
	quit(0)
