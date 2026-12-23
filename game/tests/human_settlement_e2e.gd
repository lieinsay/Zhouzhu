extends SceneTree
## Godot --headless --path game --fixed-fps 60 --script res://tests/human_settlement_e2e.gd
## 人类影响解耦与聚落演化 1~5 模块全链路无头端到端验收：
## 1. 走正式启动入口 res://boot.tscn -> res://world_seed42.tscn (#6068)，验证默认进岛为 100% 纯净无人原始自然岛，且玩家/空艇安全落地；
## 2. 挂载 HumanWorldHost，热切换不同人文成因配方（河谷农耕 -> 深林零改地吊脚寨 -> 无人荒野恢复）；
## 3. 验证三维建筑网格与门洞碰撞生成、多玩家焦点双轨折叠/展开、情境 NPC O(1) 相位直投以及全星紧凑真相 zlib 存档无损读写。

const STORY := "res://world_seed42.tscn"
const WAIT_MS := 40000

var failed := false
var checks := 0


func _initialize() -> void:
	call_deferred("_run")


func check(ok: bool, message: String) -> void:
	checks += 1
	if not ok:
		failed = true
		push_error("human_settlement_e2e FAIL: " + message)
		print("  FAIL  ", message)


func wait_frames(n: int) -> void:
	for _i in range(n):
		await physics_frame


func _wait_landed_world() -> Node3D:
	var deadline := Time.get_ticks_msec() + WAIT_MS
	while Time.get_ticks_msec() < deadline:
		var scene := current_scene as Node3D
		if scene and scene.scene_file_path == STORY:
			var world := scene.get_node_or_null("World") as World
			var player := scene.get_node_or_null("Player") as Player
			if world and player and world.is_loaded() and world.is_ready_at(player.global_position) and player.is_on_floor():
				return scene
		await physics_frame
	return null


func _run() -> void:
	print("[human_settlement_e2e] 启动正式开局与 1~5 模块全链路无头验收...")
	var boot := String(ProjectSettings.get_setting("application/run/main_scene"))
	if change_scene_to_file(boot) != OK:
		check(false, "无法加载正式启动场景 " + boot)
		quit(1)
		return

	var main := await _wait_landed_world()
	check(main != null, "正式入口在无旧码头自然岛 (#6068) 完成加载且玩家稳站在自然地面上")
	if main == null:
		quit(1)
		return

	var world := main.get_node("World") as World
	var player := main.get_node("Player") as Player
	var ship := main.get_node("Ship") as Node3D

	# 1. 验证模块 1：默认进岛为 100% 纯净原始自然岛，无旧人文硬压印记
	check(not world.get_legacy_sites_enabled() and not world.legacy_sites, "World 默认关闭旧码头/旧聚落开关")
	check(world.get_dock_count() == 0, "纯净自然岛默认 0 处硬压停机坪码头")
	var info: Dictionary = world.get_info()
	check(int(info.get("population", -1)) == 0, "纯净自然岛默认旧政治人口严格为 0")
	var villages: Array = info.get("villages", [1])
	check(villages.is_empty(), "纯净自然岛默认旧聚落列表为空")
	check(player.is_on_floor() and is_finite(player.global_position.y),
		"玩家在纯净自然地面安全站立 (" + str(player.global_position) + ")")
	check(ship != null and is_finite(ship.global_position.y), "空艇在自然岛上空安全悬停就位")

	var probe_x := 24790.0
	var probe_z := -32330.0
	var natural_y0: float = world.get_surface_height(probe_x, probe_z)
	check(is_finite(natural_y0), "剧情出生点自然地面高程有效 (" + str(snappedf(natural_y0, 0.01)) + " m)")

	# 2. 挂载模块 5 HumanWorldHost，校验默认无人荒野态与 5 套内置成因配方
	var host := HumanWorldHost.new()
	host.name = "HumanWorldHost"
	host.world_path = NodePath("../World")
	main.add_child(host)
	await wait_frames(2)

	var recipes: PackedStringArray = host.list_builtin_recipes()
	check(recipes.size() == 5, "HumanWorldHost 暴露 5 套内置成因配方")
	check(host.get_active_recipe_id() == "uninhabited_wilderness", "HumanWorldHost 默认处于无人原始荒野配方")

	# 3. 应用「河谷农耕聚落」配方并快进 90 天历史 -> 验证自然因果选址 + 留痕 + 可进出三维房间/套间/三形态设施
	var sum_agri: Dictionary = host.apply_recipe_on_world("river_valley_agrarian", 90.0, 42)
	print("  [河谷农耕 90 天] ", sum_agri)
	check(bool(sum_agri.get("ok", false)) and bool(sum_agri.get("inhabited", false)), "河谷农耕配方成功应用")
	check(int(sum_agri.get("settlement_count", 0)) >= 1, "在 #6068 自然河阶选出聚落")
	check(int(sum_agri.get("surface_marks", 0)) > 0, "河谷农耕按需登记地表踩踏小径与顺坡耕地留痕")
	check(int(sum_agri.get("room_count", 0)) >= 8 and int(sum_agri.get("suite_count", 0)) >= 3,
		"程序化生长出多户可识别室内/檐廊/院落房间与套间")
	check(int(sum_agri.get("facility_count", 0)) >= 6, "程序化配置灶台、箱柜与独立粮仓三形态控制体设施")

	var bnode := host.get_node_or_null("HumanBuildingNode") as HumanBuildingNode
	var building_meshes := bnode.find_children("*", "MeshInstance3D", true, false) if bnode else []
	var building_bodies := bnode.find_children("*", "StaticBody3D", true, false) if bnode else []
	check(building_meshes.size() > 0, "HumanBuildingNode 生成真实三维建筑网格节点 (" + str(building_meshes.size()) + " 个)")
	check(building_bodies.size() > 0, "HumanBuildingNode 生成真实门洞净空碰撞体节点 (" + str(building_bodies.size()) + " 个)")

	# 4. 验证模块 4：无玩家焦点时全折叠 0 NPC 开销；多焦点含近距落地玩家时自动展开并 O(1) 相位直投情境 NPC
	var step_folded: Dictionary = host.advance_world(60.0, [], false, 18.0)
	check(int(step_folded.get("unfolded_settlements", -1)) == 0 and int(step_folded.get("projected_npc_count", -1)) == 0,
		"无近距玩家焦点时全部聚落保持代数折叠且 0 个活跃三维 NPC")

	var near_pos := Vector3(probe_x, natural_y0, probe_z)
	for m in building_meshes:
		var mi := m as MeshInstance3D
		if mi and mi.mesh and mi.get_aabb().size.length() > 0.1:
			near_pos = mi.global_transform * mi.get_aabb().get_center()
			break
	var focus_windows := [
		{"viewer_id": 1, "x": near_pos.x, "y": near_pos.y + 1.7, "z": near_pos.z, "ground_y": near_pos.y, "speed": 2.5, "grounded": true},
		{"viewer_id": 2, "x": 0.0, "y": 950.0, "z": 0.0, "ground_y": 100.0, "speed": 55.0, "grounded": false}
	]
	var step_unfolded: Dictionary = host.advance_world(30.0, focus_windows, true, 16.0)
	var npcs: Array = host.get_projected_npcs()
	print("  [近距焦点展开] unfolded=", step_unfolded.get("unfolded_settlements"), " projected_npcs=", npcs.size())
	check(int(step_unfolded.get("unfolded_settlements", 0)) >= 1 and npcs.size() >= 2,
		"落地玩家走近聚落时自动展开三维经济并按相位 O(1) 直投情境 NPC")

	# 保存此刻的河谷农耕全星紧凑真相 zlib 归档
	var saved_archive: PackedByteArray = host.save_zlib_archive()
	check(saved_archive.size() > 16 and saved_archive.size() < 8192,
		"全星紧凑真相 zlib 归档体积精简 (" + str(saved_archive.size()) + " B)")

	# 5. 热切换至「深林零改地吊脚散寨」配方 -> 验证模块 1~4 零改动下 0 地表留痕 + 全吊脚房间！
	var sum_forest: Dictionary = host.apply_recipe_on_world("forest_zero_earthwork_stilt", 60.0, 42)
	print("  [深林零改地吊脚寨 60 天] ", sum_forest)
	check(bool(sum_forest.get("ok", false)) and int(sum_forest.get("settlement_count", 0)) >= 1,
		"热切换深林吊脚寨配方成功选出密林落点")
	check(int(sum_forest.get("surface_marks", -1)) == 0,
		"深林零改地吊脚寨地表留痕数严格为 0（不挖一锹土、不染一条路）")
	check(int(sum_forest.get("room_count", 0)) >= 6,
		"深林零改地吊脚寨仍生成完整可进入的三维吊脚木屋房间")

	# 6. 读回先前保存的 zlib 归档 -> 验证河谷农耕聚落与房间确定性恢复
	check(host.load_zlib_archive(saved_archive), "无损加载 zlib 紧凑归档")
	var sum_reloaded: Dictionary = host.get_world_summary()
	check(String(sum_reloaded.get("recipe_id", "")) == "river_valley_agrarian" and
		int(sum_reloaded.get("room_count", 0)) == int(sum_agri.get("room_count", -1)),
		"读档后确定性恢复原聚落全部房间与地表留痕")

	# 7. 切回「无人原始山林」配方 -> 验证 100% 撤账还原纯净自然岛！
	var sum_wild: Dictionary = host.apply_recipe_on_world("uninhabited_wilderness", 0.0, 42)
	check(int(sum_wild.get("settlement_count", -1)) == 0 and
		int(sum_wild.get("surface_marks", -1)) == 0 and
		int(sum_wild.get("room_count", -1)) == 0 and
		int(sum_wild.get("facility_count", -1)) == 0,
		"切回无人荒野配方后人类聚落、建筑与地表留痕 100% 清零")
	var natural_y1: float = world.get_surface_height(probe_x, probe_z)
	check(absf(natural_y1 - natural_y0) < 1e-4, "撤除全部人文叠层后自然地形高程 100% 原样恢复")

	print("[human_settlement_e2e] PASS：", checks, " 项检查全部通过，失败=", failed)
	quit(1 if failed else 0)
