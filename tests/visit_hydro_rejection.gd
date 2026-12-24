extends SceneTree
## 由 check_visit_hydro_rejection.py 启动。每个进程先拒绝一个坏包，再加载原包。

func _initialize() -> void:
	run.call_deferred()


func load_once(path: String, background: bool, accept: bool) -> bool:
	var group := GroupWorld.new()
	group.data_dir = path
	group.async_load = background
	group.set_legacy_sites_enabled(false)
	var rebuilt := [0]
	group.rebuilt.connect(func(): rebuilt[0] += 1)
	root.add_child(group)
	var started := group.is_loading() == background
	var until := Time.get_ticks_msec() + 90000
	while group.is_loading() and Time.get_ticks_msec() < until:
		await process_frame
	var ok := started and not group.is_loading() and group.is_loaded() == accept
	if accept:
		ok = ok and rebuilt[0] == 1
	else:
		ok = ok and rebuilt[0] == 0 and not group.has_dynamic_water()
		ok = ok and group.get_waterfall_stats().is_empty() and group.get_island_at(0., 0.) == -1
	print("LOAD_COMPLETE loading=", group.is_loading(), " loaded=", group.is_loaded(), " rebuilt=", rebuilt[0])
	group.queue_free()
	await process_frame
	await process_frame
	return ok and not is_instance_valid(group)


func run() -> void:
	var args := OS.get_cmdline_user_args()
	if DisplayServer.get_name() != "headless" or args.size() != 3 or args[2] not in ["sync", "async"]:
		quit(2)
		return
	var background := args[2] == "async"
	var ok := await load_once(args[0], background, false)
	if ok:
		ok = await load_once(args[1], background, true)
	print("CLEAN_EXIT ok=", ok)
	quit(0 if ok else 1)
