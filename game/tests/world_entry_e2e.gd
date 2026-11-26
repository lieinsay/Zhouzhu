extends SceneTree
## Godot --headless --path game --fixed-fps 60 --script res://tests/world_entry_e2e.gd
## 使用独立的 user://。默认验证剧情启动和失败后重试，-- --survival 验证真实包的生存读档和重进。

const STORY := "res://world_seed42.tscn"
const FLAT := "res://flat_map.tscn"
const MISSING_SCENE := "res://tests/missing_world_entry_fixture.tscn"
const WAIT_MS := 35000
const SURVIVAL_NODE := 6067


func _initialize() -> void:
	call_deferred("_run")


func _landed_world(node: int, mode: String, previous_id: int = 0) -> Expedition:
	var deadline := Time.get_ticks_msec() + WAIT_MS
	while Time.get_ticks_msec() < deadline:
		var scene := current_scene as Expedition
		if scene and scene.scene_file_path == STORY and scene.get_instance_id() != previous_id:
			var provider := scene.get_node("GroupProvider") as GroupProvider
			var world := scene.get_node("World") as World
			var player := scene.get_node("Player") as Player
			var config: Dictionary = provider.get_world()
			if config.configured and config.mode == mode and int(config.seed) == 42 and not String(config.world_dir).is_empty():
				if world.is_loaded() and world.get_node_id() == node and world.is_ready_at(player.global_position) and player.is_on_floor():
					return scene
		await physics_frame
	return null


func _fail(message: String) -> void:
	push_error("world_entry_e2e: " + message)
	quit(1)


func _run() -> void:
	if "--survival" in OS.get_cmdline_user_args():
		await _run_survival()
		return
	var boot := String(ProjectSettings.get_setting("application/run/main_scene"))
	if change_scene_to_file(boot) != OK:
		_fail("无法加载正式启动场景")
		return
	var first := await _landed_world(6068, "story")
	if not first:
		_fail("正式入口没有装配剧情存档或没有在 6068 落地")
		return
	var first_id := first.get_instance_id()
	var dev := root.get_node("DeveloperTools") as DevTools
	dev.switch_to(MISSING_SCENE)
	if current_scene != first or not dev.get_notice().contains("换不过去"):
		_fail("切换失败后原场景应继续有效，并显示失败原因")
		return
	dev.switch_to(STORY)
	if not await _landed_world(6068, "story", first_id):
		_fail("换图失败后重试没有装配新场景")
		return
	print("world_entry_e2e: PASS 正式开局、失败时保留当前场景、重试与落地")
	quit(0)


func _fixture_world() -> String:
	var destination := "user://worlds/world-entry-fixture-%d" % Time.get_ticks_usec()
	var repository := "res://planet/seed42"
	var group := "groups/%d" % SURVIVAL_NODE
	for directory in [destination.path_join("planet"), destination.path_join(group)]:
		if DirAccess.make_dir_recursive_absolute(directory) != OK:
			return ""
	for file in ["planet.bin", "weather.bin"]:
		if DirAccess.copy_absolute(repository.path_join(file), destination.path_join("planet").path_join(file)) != OK:
			return ""
	for file in DirAccess.get_files_at(repository.path_join(group)):
		if DirAccess.copy_absolute(repository.path_join(group).path_join(file), destination.path_join(group).path_join(file)) != OK:
			return ""
	var metadata := FileAccess.open(destination.path_join("world.json"), FileAccess.WRITE)
	if not metadata:
		return ""
	metadata.store_string(JSON.stringify({"name": "world-entry-fixture", "mode": "survival", "seed": 42, "spawn": SURVIVAL_NODE, "planet": "planet"}))
	metadata.close()
	return destination


func _wait_scene(path: String) -> bool:
	var deadline := Time.get_ticks_msec() + WAIT_MS
	while Time.get_ticks_msec() < deadline:
		if current_scene and current_scene.scene_file_path == path:
			return true
		await process_frame
	return false


func _run_survival() -> void:
	var archived := _fixture_world()
	var dev := root.get_node("DeveloperTools") as DevTools
	if archived.is_empty() or not dev.prepare_world(archived):
		_fail("无法准备 6067 真实岛群包的生存存档")
		return
	dev.switch_to(FLAT)
	if not await _wait_scene(FLAT) or change_scene_to_file(STORY) != OK or not await _wait_scene(STORY):
		_fail("无法核对直接实例化的默认场景")
		return
	var provider := current_scene.get_node("GroupProvider") as GroupProvider
	if provider.get_world().configured:
		_fail("切到其他场景后，已准备的存档污染了后续直接加载")
		return
	var scene_id := current_scene.get_instance_id()
	if not dev.enter_world(archived):
		_fail("无法从正常读档入口进入生存世界")
		return
	var first := await _landed_world(SURVIVAL_NODE, "survival", scene_id)
	if not first or first.get_node("PlanetView").clock_node != SURVIVAL_NODE:
		_fail("生存世界没有加载正确的出生群和时钟，或玩家无法落地")
		return
	var previous := first.get_instance_id()
	if not dev.enter_world(archived) or not await _landed_world(SURVIVAL_NODE, "survival", previous):
		_fail("生存世界重进失败")
		return
	print("world_entry_e2e: PASS 待用配置清理、生存读档、时钟、落地与重进")
	quit(0)
