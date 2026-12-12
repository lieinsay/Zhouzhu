extends SceneTree
## 独立走访入口。复用正式场景，所有新生成包和玩家账位于专用档案下。
const STORY := preload("res://world_seed42.tscn")


static func make_world(profile: String, budget := 0, allow_prefetch := true) -> Expedition:
	var scene := STORY.instantiate() as Expedition
	var provider := scene.get_node("GroupProvider") as GroupProvider
	var stream := scene.get_node("GroupStream") as GroupStream
	provider.world_dir = profile
	provider.prefetch = allow_prefetch
	stream.settlements_dir = profile.path_join("settlements")
	var enabled := provider.enable_paged_visits(budget) if budget else provider.enable_paged_visits()
	if not enabled:
		scene.free()
		return null
	return scene


func _initialize() -> void:
	call_deferred("_start_visits")


func _start_visits() -> void:
	var args := OS.get_cmdline_user_args()
	if args.size() != 1 or not args[0].is_absolute_path() or args[0].begins_with("res://") \
			or not args[0].simplify_path().ends_with("/island-body-6068-phase4/visits-v5/play"):
		push_error("请用 Play-Body3D.cmd --visits 指定独立走访目录")
		quit(1)
		return
	var scene := make_world(args[0].simplify_path())
	if not scene:
		push_error("无法启用分页走访")
		quit(1)
		return
	root.add_child(scene)
	current_scene = scene
	var provider := scene.get_node("GroupProvider") as GroupProvider
	if not provider.can_generate():
		push_error(provider.get_problem())
		quit(1)
		return
	print("分页走访档 ", provider.get_island_data_dir(), "  可再生缓存限额 ", provider.get_stats().visit_budget)
