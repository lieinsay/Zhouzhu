extends SceneTree
## Godot --headless --path game --script <本文件绝对路径> -- <群目录绝对路径> <供水岛号>

func _initialize() -> void:
	run.call_deferred()


func fail(message: String) -> void:
	push_error(message)
	quit(1)


func run() -> void:
	var args := OS.get_cmdline_user_args()
	if DisplayServer.get_name() != "headless" or args.size() != 2 or not args[1].is_valid_int():
		return fail("需要无头模式、群目录和供水岛号")
	var path := args[0]
	var island := int(args[1])
	var info: Dictionary = JSON.parse_string(FileAccess.get_file_as_string(path.path_join("world.json")))
	var opening := float(info.hydro.watershed_calendar_day)
	var clock := root.get_node("GameClock") as WorldClock
	clock.day_seconds = 86400.
	clock.restart(fmod(opening, 1.) * 24.)
	clock.calendar_shift = floori(opening) - clock.calendar_start
	clock.set_external_pace(true)
	clock.paused = true
	var group := GroupWorld.new()
	group.data_dir = path
	group.async_load = false
	group.set_legacy_sites_enabled(false)
	root.add_child(group)
	if not group.is_loaded() or group.get_node_id() != int(info.source.node):
		return fail("实岛包未能完成加载")
	if island < 0 or island >= info.islands.size():
		return fail("岛号无效")
	var center: Array = info.islands[island].center
	var x := float(center[0])
	var z := float(center[1])
	if group.get_island_at(x, z) != island:
		# 非凸岛的几何中心可能位于岛外，沿真实母网格找陆地。
		for i in int(info.grid.rows) * int(info.grid.cols):
			x = float(info.grid.x0) + (i % int(info.grid.cols)) * float(info.grid.res_m)
			z = float(info.grid.z0) + floorf(float(i) / float(info.grid.cols)) * float(info.grid.res_m)
			if group.get_island_at(x, z) == island:
				break
	if group.get_island_at(x, z) != island or not group.set_dynamic_water_center(x, z):
		return fail("不能用配套的岛体和供水建立水窗")
	var until := Time.get_ticks_msec() + 120000
	while Time.get_ticks_msec() < until:
		await process_frame
		var stats := group.get_dynamic_water_stats()
		if not str(stats.get("error", "")).is_empty():
			return fail(str(stats.error))
		if stats.ready:
			print("visit_hydro node=", group.get_node_id(), " island=", island, " day=", stats.calendar_day,
					" initial_m3=", stats.initial_m3, " supply_m3=", stats.hydro_supply_m3)
			if stats.calendar_day != opening or stats.sim_time_s != 0. or stats.hydro_supply_m3 != 0.:
				return fail("开局时刻或供水不匹配")
			quit(0)
			return
	fail("未等到首帧")
