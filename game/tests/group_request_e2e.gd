extends SceneTree
## Godot --headless --path game --fixed-fps 60 --script res://tests/group_request_e2e.gd
## 校验生成请求的脚本字段、入队后失败和真实细包的后台登记路径。
## 追加 -- --slow-generation 会让请求在生成队列停留 121 秒，再提供邻群包，验证读包有独立的超时。

const STORY := preload("res://world_seed42.tscn")
const HOME := 6068
const TARGET := 6067
const MISSING := 4
const EMPTY_REPO := "res://tests/no_group_request_packages"
const WAIT_MS := 30000


func _initialize() -> void:
	call_deferred("_run")


func _require(ok: bool, message: String) -> bool:
	if ok:
		return true
	push_error("group_request_e2e: " + message)
	quit(1)
	return false


func _request_fields() -> bool:
	# 保持节点在树外，让队列停在同一帧供查询。
	var provider := GroupProvider.new()
	var ready: Dictionary = provider.get_request(HOME)
	var missing: Dictionary = provider.get_request(MISSING)
	var missing_info: Dictionary = provider.get_group_info(MISSING)
	var repo := provider.repo_dir
	provider.repo_dir = EMPTY_REPO
	var enqueued := provider.request(TARGET, GroupProvider.PREFETCH)
	var promoted := provider.request(TARGET, GroupProvider.URGENT)
	var queued: Dictionary = provider.get_request(TARGET)
	provider.repo_dir = repo
	var available_info: Dictionary = provider.get_group_info(TARGET)
	provider.free()
	if not _require(ready == {"state": GroupProvider.READY, "progress": 1.0} and missing == {"state": GroupProvider.NONE, "progress": 0.0},
			"已有包和未请求的群应各自只返回 state、progress"):
		return false
	if not _require(not missing_info.available and missing_info.state == GroupProvider.NONE and missing_info.text == "" and missing_info.error == "",
			"未请求的地图目标应有空提示和空错误"):
		return false
	if not _require(enqueued == GroupProvider.QUEUED and promoted == GroupProvider.QUEUED and queued.priority == GroupProvider.URGENT
			and queued.state == GroupProvider.QUEUED and queued.progress == 0.0 and queued.text == "排队等生成"
			and queued.stage == "" and queued.error == "" and queued.seconds == {} and queued.queued_s >= 0.0 and queued.run_s == 0.0,
			"排队、提升优先级或请求字段不符合现有契约"):
		return false
	if not _require(available_info.available and available_info.source == "repo" and available_info.state == queued.state
			and available_info.progress == queued.progress and available_info.text == queued.text,
			"已入队请求的进度应继续来自该请求记录"):
		return false
	queued.erase("queued_s") # 减去墙钟差异，以便同源对照。
	print("GROUP_REQUEST_SNAPSHOT " + JSON.stringify({"ready": ready, "missing": missing, "queued": queued,
		"missing_info": missing_info, "available_info": available_info}))
	return true


func _wait_for_floor(main: Expedition, node: int) -> bool:
	var stream := main.get_node("GroupStream") as GroupStream
	var player := main.get_node("Player") as Player
	var deadline := Time.get_ticks_msec() + WAIT_MS
	while Time.get_ticks_msec() < deadline:
		var world := stream.get_group_world(node)
		if stream.get_anchor_node() == node and world and world.is_loaded() and world.is_physics_on():
			if player.is_on_floor() and world.is_ready_at(player.global_position) and main.get_jump_state().stage == 0:
				return true
		await physics_frame
	return false


func _queued_failure(main: Expedition, provider: GroupProvider, stream: GroupStream) -> bool:
	# 在同一帧接受请求，再撤回文件写入目录，使排队任务走实际的准备失败路径。
	provider.world_dir = "user://worlds/group-request-fixture"
	var enqueued := main.request_planet_jump(MISSING)
	provider.world_dir = ""
	if not _require(enqueued and provider.get_request(MISSING).state == GroupProvider.QUEUED, "缺少真实的排队请求"):
		return false
	var deadline := Time.get_ticks_msec() + WAIT_MS
	while main.get_jump_state().stage != 0 and Time.get_ticks_msec() < deadline:
		await physics_frame
	var failed: Dictionary = provider.get_request(MISSING)
	var last: Dictionary = main.get_jump_state().last
	var reason := provider.get_problem()
	if not _require(failed.state == GroupProvider.FAILED and failed.error == reason and failed.text == reason
			and not last.get("ok", true) and last.get("why", "") == reason and stream.get_anchor_node() == HOME
			and stream.get_jump_node() == -1, "排队失败后应保留原锚点、清理请求并显示真实原因"):
		return false
	print("GROUP_FAILURE_SNAPSHOT " + JSON.stringify({"state": failed.state, "error": failed.error,
		"anchor": stream.get_anchor_node(), "why": last.why}))
	return true


func _run() -> void:
	if not _request_fields():
		return
	var main := STORY.instantiate() as Expedition
	var provider := main.get_node("GroupProvider") as GroupProvider
	var stream := main.get_node("GroupStream") as GroupStream
	var repo := provider.repo_dir
	# 先让真实开局只有当前群登记，再让随包邻群进入可见目录。
	provider.repo_dir = EMPTY_REPO
	root.add_child(main)
	current_scene = main
	root.get_node("GameClock").set_paused(true)
	if not _require(await _wait_for_floor(main, HOME), "默认剧情出生未在真实地面站稳"):
		return
	if not _require(not stream.get_group_nodes().has(TARGET), "邻群在恢复包目录前已经登记"):
		return
	provider.repo_dir = repo
	if not await _queued_failure(main, provider, stream):
		return
	if OS.get_cmdline_user_args().has("--slow-generation"):
		provider.world_dir = "user://worlds/group-request-fixture"
		provider.repo_dir = EMPTY_REPO
		provider.set_process(false)
		if not _require(main.request_planet_jump(TARGET) and provider.get_request(TARGET).state == GroupProvider.QUEUED,
				"缺少等待按需生成的邻群请求"):
			return
		var publish_ms := Time.get_ticks_msec() + 121000
		while Time.get_ticks_msec() < publish_ms:
			await create_timer(1.0, true, false, true).timeout
		if not _require(stream.get_jump_state().phase == 1 and stream.get_jump_state().seconds >= 120.0,
				"等待生成期间阶段或真实耗时错误"):
			return
		provider.repo_dir = repo
		provider.set_process(true)
	else:
		if not _require(provider.is_available(TARGET) and main.request_planet_jump(TARGET) and stream.get_jump_state().phase == 1,
				"瞬移应从已有真实包的后台登记阶段开始"):
			return
	if not _require(await _wait_for_floor(main, TARGET), "真实邻群登记后没有完成换锚与落地"):
		print("GROUP_ARRIVAL_FAILURE ", main.get_jump_state())
		return
	var completed: Dictionary = main.get_jump_state().last
	if not _require(completed.ok and int(completed.node) == TARGET and stream.get_jump_node() == -1,
			"跳转结果或请求清理错误"):
		return
	print("GROUP_ARRIVAL_SNAPSHOT " + JSON.stringify({"anchor": stream.get_anchor_node(), "where": completed.where}))
	print("group_request_e2e: PASS 脚本字段、排队优先级、失败清理以及真实细包登记与落地")
	quit(0)
