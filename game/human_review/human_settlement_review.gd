extends Node3D
## F2「人文与建筑群验收台 · 6068」交互巡检控制器：
## - 支持鼠标面板点击（按 Tab 呼出/收起鼠标）与走路/飞行状态下的单键快捷键；
## - 一键热切换 5 套世界剧本、一键瞬移 1~4 号聚落村口、脚下房间与身边设施库存实时大白话透视；
## - 走近聚落时用真实 SceneCharacter 小人渲染相位直投村民，砸破粮仓外墙时在地面生成可见漏粮堆；
## - 支持命令行 `-- --review-self-test` 自动巡检全部按钮流程并带退出码退出。

const HUD_FONT := preload("res://art/hud_font.tres")

const RECIPES := [
	{"id": "uninhabited_wilderness", "title": "① 无人原始山林（100% 纯野生）", "days": 0.0,
		"desc": "不建一间房、不挖一锹土，用来对照原始山林地貌是否被100%干净还原"},
	{"id": "river_valley_agrarian", "title": "② 河谷农耕聚落（院落+农田+大粮仓）", "days": 60.0,
		"desc": "自动挑近水避洪缓坡，长出夯土围院、踩踏小路、顺坡农田与散装大粮仓"},
	{"id": "harbor_ferry_market", "title": "③ 崖岸渡口商镇（街巷木桥+大货栈）", "days": 60.0,
		"desc": "自动挑易停飞船的缓崖岸缘，修筑街巷与跨溪木桥、砖石大货栈"},
	{"id": "cliffside_mining_fort", "title": "④ 绝壁矿寨山门（高炉炼铁+不种田）", "days": 15.0,
		"desc": "自动挑富矿险要高处，石砌碉房+炼铁高炉；不种田，不派商船快进会饿成废墟"},
	{"id": "forest_zero_earthwork_stilt", "title": "⑤ 深林零挖土吊脚寨（0路痕+全木桩）", "days": 30.0,
		"desc": "自动挑密林山坡，0挖土、0路痕，全靠吊脚木桩顺斜坡插地架起木楼"}
]

const ITEM_NAMES_ZH := {
	"millet": "小米",
	"dried_grain": "干粮",
	"spoiled_organic": "霉变腐粮",
	"timber": "木材",
	"firewood": "柴火",
	"iron_ore": "铁矿石",
	"stone": "石料",
	"iron_ingot": "铁锭",
	"tools": "铁器"
}

const FACILITY_NAMES_ZH := {
	"hearth": "火塘灶台",
	"wooden_chest": "储物木箱",
	"bulk_granary": "散装大粮仓",
	"granary_silo": "高脚圆粮囤",
	"blast_furnace": "炼铁高炉",
	"ingot_store": "铁锭库",
	"trade_warehouse": "渡口大货栈",
	"lumber_camp": "伐木场",
	"timber_yard": "木材堆场"
}

var host: HumanWorldHost
var world: World
var player: Player
var main_scene: Expedition

var ui_layer: CanvasLayer
var status_label: Label
var action_banner: Label
var control_panel: PanelContainer
var teleport_box: HBoxContainer
var cursor_unlocked := false
var last_action_note := "刚进岛：当前为 100% 纯野生原始山林。按 Tab 呼出鼠标点右侧按钮，或按 Ctrl+2~5 生成聚落！"
var off_island_trade_enabled := false
var is_raining_sim := false
var sim_accum_s := 0.0

var npc_root: Node3D
var npc_views := {} # key: "sid_aid" -> {root: Node3D, actor: SceneCharacter, label: Label3D, last_pos: Vector3}
var beacon_root: Node3D
var debris_root: Node3D
var debris_mat: StandardMaterial3D


func _ready() -> void:
	main_scene = get_parent() as Expedition
	world = main_scene.get_node_or_null("World") as World
	player = main_scene.get_node_or_null("Player") as Player

	host = HumanWorldHost.new()
	host.name = "HumanWorldHost"
	host.world_path = NodePath("../../World")
	add_child(host)

	npc_root = Node3D.new()
	npc_root.name = "ProjectedNpcViews"
	add_child(npc_root)

	beacon_root = Node3D.new()
	beacon_root.name = "SettlementBeacons"
	add_child(beacon_root)

	debris_root = Node3D.new()
	debris_root.name = "SpilledDebrisViews"
	add_child(debris_root)

	debris_mat = StandardMaterial3D.new()
	debris_mat.albedo_color = Color(0.86, 0.68, 0.24)
	debris_mat.roughness = 0.88

	_build_hud()
	await get_tree().process_frame

	if world and not world.is_loaded():
		status_label.text = "正在载入 #6068 纯净野生自然岛地形…"
		while not world.is_loaded():
			await get_tree().process_frame

	_rebuild_teleport_buttons()
	_refresh_status_card()

	if "--review-self-test" in OS.get_cmdline_user_args():
		call_deferred("_run_automated_self_test")


func _exit_tree() -> void:
	if cursor_unlocked and player:
		player.set_input_blocked(false)


func _style_box(bg: Color, border: Color) -> StyleBoxFlat:
	var sb := StyleBoxFlat.new()
	sb.bg_color = bg
	sb.border_color = border
	sb.set_border_width_all(1)
	sb.set_corner_radius_all(8)
	sb.content_margin_left = 14
	sb.content_margin_right = 14
	sb.content_margin_top = 10
	sb.content_margin_bottom = 10
	return sb


func _make_button(text: String, cb: Callable, min_w: float = 0.0) -> Button:
	var btn := Button.new()
	btn.text = text
	btn.alignment = HORIZONTAL_ALIGNMENT_LEFT
	btn.add_theme_font_override("font", HUD_FONT)
	btn.add_theme_font_size_override("font_size", 15)
	if min_w > 0.0:
		btn.custom_minimum_size.x = min_w
	btn.pressed.connect(cb)
	return btn


func _add_section_header(vbox: VBoxContainer, title: String) -> void:
	var lbl := Label.new()
	lbl.text = title
	lbl.add_theme_font_override("font", HUD_FONT)
	lbl.add_theme_font_size_override("font_size", 15)
	lbl.add_theme_color_override("font_color", Color(0.95, 0.82, 0.48))
	vbox.add_child(lbl)


func _build_hud() -> void:
	ui_layer = CanvasLayer.new()
	ui_layer.layer = 18
	add_child(ui_layer)

	# 左上角：脚下房间、设施库存与折叠状态实时大白话透视卡
	var left_card := PanelContainer.new()
	left_card.position = Vector2(20, 72)
	left_card.custom_minimum_size = Vector2(520, 0)
	left_card.mouse_filter = Control.MOUSE_FILTER_IGNORE
	left_card.add_theme_stylebox_override("panel", _style_box(Color(0.06, 0.08, 0.11, 0.82), Color(0.35, 0.48, 0.62, 0.7)))
	ui_layer.add_child(left_card)

	var left_vbox := VBoxContainer.new()
	left_vbox.add_theme_constant_override("separation", 6)
	left_vbox.mouse_filter = Control.MOUSE_FILTER_IGNORE
	left_card.add_child(left_vbox)

	status_label = Label.new()
	status_label.add_theme_font_override("font", HUD_FONT)
	status_label.add_theme_font_size_override("font_size", 15)
	status_label.add_theme_color_override("font_color", Color(0.93, 0.96, 0.99))
	status_label.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	status_label.custom_minimum_size.x = 490
	status_label.mouse_filter = Control.MOUSE_FILTER_IGNORE
	left_vbox.add_child(status_label)

	action_banner = Label.new()
	action_banner.add_theme_font_override("font", HUD_FONT)
	action_banner.add_theme_font_size_override("font_size", 14)
	action_banner.add_theme_color_override("font_color", Color(0.55, 0.92, 0.68))
	action_banner.autowrap_mode = TextServer.AUTOWRAP_WORD_SMART
	action_banner.custom_minimum_size.x = 490
	action_banner.mouse_filter = Control.MOUSE_FILTER_IGNORE
	left_vbox.add_child(action_banner)

	# 右侧：交互操作台（按 Tab 呼出鼠标直接点，也可随时用快捷键）
	control_panel = PanelContainer.new()
	control_panel.set_anchors_preset(Control.PRESET_TOP_RIGHT)
	control_panel.offset_left = -410
	control_panel.offset_right = -20
	control_panel.offset_top = 72
	control_panel.add_theme_stylebox_override("panel", _style_box(Color(0.07, 0.09, 0.12, 0.88), Color(0.52, 0.64, 0.45, 0.8)))
	ui_layer.add_child(control_panel)

	var rv := VBoxContainer.new()
	rv.add_theme_constant_override("separation", 6)
	control_panel.add_child(rv)

	_add_section_header(rv, "人文与建筑群验收台（按 Tab 呼出/收起鼠标）")

	var resume_btn := _make_button("▶ 收起鼠标继续走动 / 飞行 (Tab，F3开关飞行)", func(): _set_cursor_unlocked(false))
	rv.add_child(resume_btn)

	_add_section_header(rv, "1. 切换世界剧本（快捷键 Ctrl+1 ~ Ctrl+5）")
	for i in range(RECIPES.size()):
		var r: Dictionary = RECIPES[i]
		var btn := _make_button(String(r.title), func(): select_recipe_by_index(i))
		btn.tooltip_text = String(r.desc)
		rv.add_child(btn)

	_add_section_header(rv, "2. 瞬移去看聚落选址与房子（Alt+1~4，Alt+0回出生点）")
	teleport_box = HBoxContainer.new()
	teleport_box.add_theme_constant_override("separation", 6)
	rv.add_child(teleport_box)

	_add_section_header(rv, "3. 现场破坏与兴衰演化实验")
	rv.add_child(_make_button("🔨 砸破眼前 5 米内一面墙 (G) — 测局部刷块与粮仓漏粮", smash_wall_in_front))
	rv.add_child(_make_button("⏩ 原地快进 +30 天 ([) — 看富村加盖新房 / 孤立矿寨断粮成废墟", func(): fast_forward_days(30.0, false)))
	rv.add_child(_make_button("⛵ 派外岛运粮商船并快进 +30 天 (]) — 看跨岛贸易救活矿寨", func(): fast_forward_days(30.0, true)))
	rv.add_child(_make_button("🪓 砍光本村周边树林 (K) — 测伐木断料贴条休眠", deplete_nearby_forest))
	rv.add_child(_make_button("🌧 切换暴雨淋粮实验 (R) — 破顶/露天粮箱遇雨发霉", toggle_rain_experiment))


func _set_cursor_unlocked(unlocked: bool) -> void:
	cursor_unlocked = unlocked
	if DisplayServer.get_name() != "headless":
		Input.mouse_mode = Input.MOUSE_MODE_VISIBLE if cursor_unlocked else Input.MOUSE_MODE_CAPTURED
	if player:
		player.set_input_blocked(cursor_unlocked)
	_refresh_status_card()


func _input(event: InputEvent) -> void:
	if get_tree().paused:
		return
	var dev := get_node_or_null("/root/DeveloperTools")
	if dev and dev.has_method("has_input_overlay") and dev.has_input_overlay():
		return
	if not (event is InputEventKey and event.pressed and not event.echo):
		return
	var ke := event as InputEventKey

	if ke.keycode == KEY_TAB or ke.keycode == KEY_H:
		_set_cursor_unlocked(not cursor_unlocked)
		get_viewport().set_input_as_handled()
		return

	if ke.ctrl_pressed and ke.keycode >= KEY_1 and ke.keycode <= KEY_5:
		select_recipe_by_index(ke.keycode - KEY_1)
		get_viewport().set_input_as_handled()
		return

	if ke.alt_pressed:
		if ke.keycode == KEY_0:
			teleport_to_wild_spawn()
			get_viewport().set_input_as_handled()
			return
		if ke.keycode >= KEY_1 and ke.keycode <= KEY_9:
			teleport_to_settlement_index(ke.keycode - KEY_1)
			get_viewport().set_input_as_handled()
			return

	if cursor_unlocked:
		return

	match ke.keycode:
		KEY_G:
			smash_wall_in_front()
			get_viewport().set_input_as_handled()
		KEY_BRACKETLEFT:
			fast_forward_days(30.0, false)
			get_viewport().set_input_as_handled()
		KEY_BRACKETRIGHT:
			fast_forward_days(30.0, true)
			get_viewport().set_input_as_handled()
		KEY_K:
			deplete_nearby_forest()
			get_viewport().set_input_as_handled()
		KEY_R:
			toggle_rain_experiment()
			get_viewport().set_input_as_handled()


func select_recipe_by_index(index: int) -> Dictionary:
	if index < 0 or index >= RECIPES.size() or not host or not world or not world.is_loaded():
		return {}
	var r: Dictionary = RECIPES[index]
	off_island_trade_enabled = false
	_clear_npc_views()
	var t0 := Time.get_ticks_usec()
	var summary: Dictionary = host.apply_recipe_on_world(String(r.id), float(r.days), 42)
	var elapsed_ms := float(Time.get_ticks_usec() - t0) * 0.001

	_rebuild_teleport_buttons()
	_rebuild_settlement_beacons()
	_rebuild_debris_views()

	if not bool(r.id == "uninhabited_wilderness") and int(summary.get("settlement_count", 0)) > 0:
		last_action_note = "已切换至【%s】（含开局历史演进 %.0f 天，生成耗时 %.1f ms）：共长出 %d 座聚落、%d 间房、%d 处地表留痕。" % [
			String(r.title), float(r.days), elapsed_ms,
			int(summary.get("settlement_count", 0)),
			int(summary.get("room_count", 0)),
			int(summary.get("surface_marks", 0))
		]
		teleport_to_settlement_index(0)
	else:
		last_action_note = "已切回【无人原始山林】：人类建筑与地表留痕已 100%% 撤清（耗时 %.1f ms），地面与森林恢复纯野生原貌！" % elapsed_ms
	_refresh_status_card()
	return summary


func teleport_to_wild_spawn() -> bool:
	if not main_scene:
		return false
	var ok := main_scene.teleport_to(Vector3(24790.0, 0.0, -32330.0))
	if ok:
		last_action_note = "已回到 #6068 野生河岸出生点（可查看无老码头平地与无老船坞坑的纯自然岸线）。"
	_refresh_status_card()
	return ok


func teleport_to_settlement_index(idx: int) -> bool:
	if not host or not main_scene or not world:
		return false
	var list: Array = host.list_settlements()
	if idx < 0 or idx >= list.size():
		last_action_note = "当前剧本下没有第 %d 号聚落。" % (idx + 1)
		_refresh_status_card()
		return false
	var st: Dictionary = list[idx]
	var hub := Vector3(float(st.x), float(st.y), float(st.z))
	# 在聚落外侧 16 米挑一处平缓干地落脚，并让镜头正朝向聚落中心
	var stand := hub + Vector3(0.0, 0.0, 16.0)
	for step in range(8):
		var ang := float(step) * PI * 0.25
		var cand := hub + Vector3(cos(ang) * 16.0, 0.0, sin(ang) * 16.0)
		var gy := world.get_surface_height(cand.x, cand.z)
		if is_finite(gy) and world.get_river_at(cand.x, cand.z).is_empty():
			stand = Vector3(cand.x, gy, cand.z)
			break

	world.prepare_at(stand, 160.0)
	var ok := main_scene.teleport_to(stand)
	if player:
		var look_dir := Vector2(stand.x - hub.x, stand.z - hub.z)
		if look_dir.length() > 0.1:
			player.set_look_yaw(atan2(look_dir.x, look_dir.y))
			player.set_look_pitch(-0.14)
			player.reset_view_history()
	# 立即按玩家新位置推进一拍，触发近距聚落展开与村民直投
	_step_human_world(1.0)
	last_action_note = "已瞬移到【%d号聚落】村口（%d户%d人 · %s）：可直接走进去穿门洞看房间，或按 F3 飞起来看全貌。" % [
		int(st.settlement_id), int(st.households), int(st.population), String(st.condition_zh)
	]
	_refresh_status_card()
	return ok


func smash_wall_in_front() -> Dictionary:
	if not host or not player:
		return {}
	var bnode := host.get_node_or_null("HumanBuildingNode") as HumanBuildingNode
	if not bnode:
		last_action_note = "当前是无人荒野，没有墙可以砸。先切一个有人剧本吧！"
		_refresh_status_card()
		return {}
	var yaw := player.get_look_yaw()
	var forward := Vector3(-sin(yaw), 0.0, -cos(yaw))
	var aim := player.global_position + forward * 2.2 + Vector3(0.0, 1.0, 0.0)
	var res: Dictionary = bnode.smash_nearest_wall_at(aim.x, aim.y, aim.z, 6.0)
	if not bool(res.get("ok", false)):
		last_action_note = "眼前 6 米内没找到完好的墙——再走近房子或粮仓一点按 G 试试！"
		_refresh_status_card()
		return res

	_rebuild_debris_views()
	var spilled := int(res.get("spilled_debris_piles", 0))
	var spill_msg := "（击穿散装大仓！粮食哗啦漏了一地，已生成金黄色废墟粮堆！）" if spilled > 0 else "（看左上角：所在房间的遮雨/保温/防盗护盾已实时降级！）"
	last_action_note = "🔨 已砸破墙体！局部 32m 脏块重判仅耗时 %.3f ms，影响 %d 间房 %s" % [
		float(res.get("logic_flush_ms", 0.0)), int(res.get("affected_rooms", 0)), spill_msg
	]
	_refresh_status_card()
	return res


func fast_forward_days(days: float, with_trade_ship: bool) -> Dictionary:
	if not host or host.get_active_recipe_id() == "uninhabited_wilderness":
		last_action_note = "当前是无人原始山林，请先选一个有人剧本再快进历史。"
		_refresh_status_card()
		return {}
	if with_trade_ship:
		off_island_trade_enabled = true
	var before_rooms := 0
	var bnode := host.get_node_or_null("HumanBuildingNode") as HumanBuildingNode
	if bnode:
		before_rooms = bnode.get_room_count()

	var sum: Dictionary = host.fast_forward_world_days(days, off_island_trade_enabled)
	_clear_npc_views()
	_rebuild_teleport_buttons()
	_rebuild_settlement_beacons()
	_rebuild_debris_views()
	_step_human_world(1.0)

	var after_rooms := int(sum.get("room_count", 0))
	var ship_tag := "（已开通外岛运粮脉冲商船）" if off_island_trade_enabled else "（无外岛运粮船）"
	last_action_note = "⏩ 已快进 +%.0f 天 %s：累计扩建 %d 次、断粮荒废 %d 次，全岛房间数 %d → %d 间！" % [
		days, ship_tag, int(sum.get("expansions", 0)), int(sum.get("abandonments", 0)), before_rooms, after_rooms
	]
	_refresh_status_card()
	return sum


func deplete_nearby_forest() -> void:
	if not host or not player or host.get_active_recipe_id() == "uninhabited_wilderness":
		last_action_note = "请先切到有人聚落剧本再试砍光树林。"
		_refresh_status_card()
		return
	var sid := host.deplete_nearest_forest_pool(player.global_position.x, player.global_position.z, 999.0)
	_step_human_world(30.0)
	last_action_note = "🪓 已砍光【%d号聚落】周边的可伐林木池！缺木设施已挂上唤醒贴条切入 Dormant 零轮询休眠。" % sid
	_refresh_status_card()


func toggle_rain_experiment() -> void:
	is_raining_sim = not is_raining_sim
	var dev := get_node_or_null("/root/DeveloperTools")
	if dev and dev.has_method("set_weather"):
		dev.set_weather("rain" if is_raining_sim else "")
	_step_human_world(120.0)
	last_action_note = ("🌧 已开启暴雨淋粮测试：被砸破屋顶或露天的粮箱正在按指数率发生霉变损耗！"
		if is_raining_sim else "☀ 已恢复自动晴好天气。")
	_refresh_status_card()


func _rebuild_teleport_buttons() -> void:
	if not teleport_box:
		return
	for ch in teleport_box.get_children():
		teleport_box.remove_child(ch)
		ch.queue_free()

	teleport_box.add_child(_make_button("野生出生点", func(): teleport_to_wild_spawn()))
	if not host:
		return
	var list: Array = host.list_settlements()
	for i in range(list.size()):
		var st: Dictionary = list[i]
		var idx := i
		var label := "%d号村(%d户·%s)" % [int(st.settlement_id), int(st.households), String(st.condition_zh).left(2)]
		teleport_box.add_child(_make_button(label, func(): teleport_to_settlement_index(idx)))


func _rebuild_settlement_beacons() -> void:
	for ch in beacon_root.get_children():
		beacon_root.remove_child(ch)
		ch.queue_free()
	if not host:
		return
	for st in host.list_settlements():
		var lbl := Label3D.new()
		lbl.font = HUD_FONT
		lbl.font_size = 42
		lbl.outline_size = 10
		lbl.billboard = BaseMaterial3D.BILLBOARD_ENABLED
		lbl.no_depth_test = true
		lbl.pixel_size = 0.025
		lbl.modulate = Color(1.0, 0.9, 0.55) if int(st.condition) == 0 else Color(0.95, 0.55, 0.45)
		lbl.text = "▼ 【%d号聚落】%d户%d人 · %s\n存粮 %.0f | 木材 %.0f | 铁锭 %.0f" % [
			int(st.settlement_id), int(st.households), int(st.population), String(st.condition_zh),
			float(st.food_stock), float(st.timber_stock), float(st.ingot_stock)
		]
		lbl.position = Vector3(float(st.x), float(st.y) + 18.0, float(st.z))
		beacon_root.add_child(lbl)


func _rebuild_debris_views() -> void:
	for ch in debris_root.get_children():
		debris_root.remove_child(ch)
		ch.queue_free()
	if not host:
		return
	var bnode := host.get_node_or_null("HumanBuildingNode") as HumanBuildingNode
	if not bnode:
		return
	for dp in bnode.get_debris_piles():
		var holder := Node3D.new()
		holder.position = dp.position
		var mi := MeshInstance3D.new()
		var sm := SphereMesh.new()
		sm.radius = 0.75
		sm.height = 0.75
		mi.mesh = sm
		mi.material_override = debris_mat
		mi.position = Vector3(0.0, 0.25, 0.0)
		holder.add_child(mi)

		var lbl := Label3D.new()
		lbl.font = HUD_FONT
		lbl.font_size = 28
		lbl.outline_size = 8
		lbl.billboard = BaseMaterial3D.BILLBOARD_ENABLED
		lbl.pixel_size = 0.012
		lbl.modulate = Color(1.0, 0.85, 0.32)
		lbl.position = Vector3(0.0, 1.35, 0.0)
		lbl.text = "⚠ 破墙外泄物资堆 (共 %.0f 份)" % float(dp.total_amount)
		holder.add_child(lbl)
		debris_root.add_child(holder)


func _clear_npc_views() -> void:
	for key in npc_views.keys():
		var entry: Dictionary = npc_views[key]
		if is_instance_valid(entry.root):
			entry.root.queue_free()
	npc_views.clear()


func _activity_name_zh(act: int) -> String:
	match act:
		0: return "屋内休息"
		1: return "前往工位"
		2: return "设施劳作"
		3: return "搬运物资"
		4: return "收工回屋"
		5: return "避雨歇工"
	return "日常活动"


func _sync_projected_npc_views(delta: float) -> void:
	if not host:
		return
	var poses: Array = host.get_projected_npcs()
	var alive := {}
	for p in poses:
		var key := "%d_%d" % [int(p.settlement_id), int(p.agent_id)]
		alive[key] = true
		var target_pos: Vector3 = p.position
		if world and world.is_loaded():
			var gy := world.get_surface_height(target_pos.x, target_pos.z)
			if is_finite(gy) and target_pos.y < gy:
				target_pos.y = gy
		var entry: Dictionary
		if not npc_views.has(key):
			var holder := Node3D.new()
			holder.position = target_pos
			var aid := int(p.agent_id)
			var actor := SceneCharacter.new()
			actor.configure(aid % 4, aid % 3, (aid % 2) == 0)
			holder.add_child(actor)

			var lbl := Label3D.new()
			lbl.font = HUD_FONT
			lbl.font_size = 24
			lbl.outline_size = 6
			lbl.billboard = BaseMaterial3D.BILLBOARD_ENABLED
			lbl.pixel_size = 0.01
			lbl.position = Vector3(0.0, 2.15, 0.0)
			lbl.modulate = Color(0.82, 0.96, 1.0)
			holder.add_child(lbl)

			npc_root.add_child(holder)
			entry = {"root": holder, "actor": actor, "label": lbl, "last_pos": target_pos}
			npc_views[key] = entry
		else:
			entry = npc_views[key]

		var holder_node := entry.root as Node3D
		var move_dist := holder_node.position.distance_to(target_pos)
		holder_node.position = holder_node.position.lerp(target_pos, clampf(delta * 8.0, 0.15, 1.0))
		holder_node.rotation.y = float(p.yaw)
		var act := int(p.activity)
		var actor_node := entry.actor as SceneCharacter
		actor_node.animate(delta, clampf(move_dist / maxf(delta, 0.016), 0.0, 3.5), 0.0, act == 2)
		var lbl_node := entry.label as Label3D
		lbl_node.text = "村民 #%d · %s" % [int(p.agent_id), _activity_name_zh(act)]

	for key in npc_views.keys():
		if not alive.has(key):
			var old_entry: Dictionary = npc_views[key]
			if is_instance_valid(old_entry.root):
				old_entry.root.queue_free()
			npc_views.erase(key)


func _step_human_world(sim_dt: float) -> void:
	if not host or not player or not world or not world.is_loaded():
		return
	var ppos := player.global_position
	var gy := world.get_surface_height(ppos.x, ppos.z)
	if not is_finite(gy):
		gy = ppos.y
	var horiz_speed := Vector2(player.velocity.x, player.velocity.z).length()
	var grounded := player.is_on_floor() or (absf(ppos.y - gy) < 4.5 and horiz_speed < 14.0)
	var fw := [{
		"viewer_id": 1,
		"x": ppos.x,
		"y": ppos.y,
		"z": ppos.z,
		"ground_y": gy,
		"speed": horiz_speed,
		"grounded": grounded
	}]
	host.advance_world(sim_dt, fw, is_raining_sim, 14.0 if is_raining_sim else 19.0)

	var bnode := host.get_node_or_null("HumanBuildingNode") as HumanBuildingNode
	if bnode:
		bnode.set_focus_position(ppos)


func _process(delta: float) -> void:
	if not world or not world.is_loaded() or not host or not player:
		return
	sim_accum_s += delta
	if sim_accum_s >= 0.25:
		# 实机漫游时以温和倍率推进设施周期与村民相位，方便肉眼看到村民走动干活
		_step_human_world(sim_accum_s * 6.0)
		sim_accum_s = 0.0
		_refresh_status_card()
	_sync_projected_npc_views(delta)


func _format_stocks_zh(stocks: Dictionary) -> String:
	if stocks.is_empty():
		return "空"
	var parts := PackedStringArray()
	for k in stocks.keys():
		var name_zh := String(ITEM_NAMES_ZH.get(String(k), String(k)))
		parts.append("%s %.0f" % [name_zh, float(stocks[k])])
	return "、".join(parts)


func _refresh_status_card() -> void:
	if not status_label or not host or not world or not world.is_loaded():
		return
	var sum: Dictionary = host.get_world_summary()
	var rid := String(sum.get("recipe_id", "uninhabited_wilderness"))
	var rinfo: Dictionary = host.get_recipe_info(rid)
	var rname := String(rinfo.get("display_name", rid))

	var lines := PackedStringArray()
	var mode_tip := "【鼠标点按钮模式 — 按 Tab 回走路】" if cursor_unlocked else "【走路/F3飞行模式 — 按 Tab 呼出鼠标】"
	lines.append("■ 当前剧本：%s   %s" % [rname, mode_tip])

	if not bool(sum.get("inhabited", false)):
		lines.append("  · 全岛人类聚落：0 座 | 地表留痕：0 处 | 旧码头：0 处（100% 纯野生原始山林）")
	else:
		lines.append("  · 全岛聚落：%d 座 | 识别房间：%d 间（%d 户套院）| 地表留痕：%d 处 | 全岛 zlib 存档：%d 字节" % [
			int(sum.get("settlement_count", 0)),
			int(sum.get("room_count", 0)),
			int(sum.get("suite_count", 0)),
			int(sum.get("surface_marks", 0)),
			int(sum.get("zlib_archive_bytes", 0))
		])

	var bnode := host.get_node_or_null("HumanBuildingNode") as HumanBuildingNode
	if bnode and player and bool(sum.get("inhabited", false)):
		var ppos := player.global_position
		var rminfo: Dictionary = bnode.get_room_info_at_world(ppos.x, ppos.y, ppos.z)
		if bool(rminfo.get("in_room", false)):
			var suite_id := int(rminfo.get("suite_id", 0))
			var suite_txt := ("第 %d 户套院" % suite_id) if suite_id > 0 else "公共空间"
			var breach_txt := " ⚠墙体已破口！" if bool(rminfo.get("has_breach", false)) else ""
			lines.append("■ 脚下空间：【%s #%d】（%s · %.0f m²）| 基础：%s%s" % [
				String(rminfo.get("kind_zh", "")),
				int(rminfo.get("room_id", 0)),
				suite_txt,
				float(rminfo.get("area_m2", 0.0)),
				String(rminfo.get("foundation_zh", "")),
				breach_txt
			])
			lines.append("  · 房间护盾：遮雨 %.0f%%  ·  保温 %.0f%%  ·  防盗 %.0f%%" % [
				float(rminfo.get("rain_shield", 0.0)) * 100.0,
				float(rminfo.get("thermal_shield", 0.0)) * 100.0,
				float(rminfo.get("security_shield", 0.0)) * 100.0
			])
		else:
			lines.append("■ 脚下空间：室外自然地面（基础：%s）— 走进门洞即可查看房间与护盾读数" % String(rminfo.get("foundation_zh", "原始地面")))

		var near_facs: Array = bnode.find_facilities_near(ppos.x, ppos.z, 14.0)
		if near_facs.is_empty():
			lines.append("■ 身边 14m 设施：无（走近屋子或粮仓/高炉即可透视真实库存）")
		else:
			var fparts := PackedStringArray()
			for i in range(mini(3, near_facs.size())):
				var f: Dictionary = near_facs[i]
				var fname := String(FACILITY_NAMES_ZH.get(String(f.kind), String(f.kind)))
				fparts.append("%s(%s: %s / 容量%.0f)" % [
					fname, String(f.form_zh), _format_stocks_zh(f.stocks), float(f.effective_capacity)
				])
			lines.append("■ 身边设施：" + " ； ".join(fparts))

		var unfolded_n := 0
		for st in host.list_settlements():
			if bool(st.unfolded):
				unfolded_n += 1
		lines.append("■ 双轨折叠：近处已展开 %d 座聚落（场上实时村民 %d 人）· 远方聚落代数折叠 0 开销" % [
			unfolded_n, npc_views.size()
		])

	status_label.text = "\n".join(lines)
	if action_banner:
		action_banner.text = "提示：" + last_action_note


func _run_automated_self_test() -> void:
	print("[human_settlement_review] 启动 F2 验收台全按钮自动化自检...")
	var ok := true

	# 1. 默认进场应为无人原始山林
	if host.get_active_recipe_id() != "uninhabited_wilderness" or world.get_dock_count() != 0:
		push_error("默认进场不是 100% 纯净无人荒野")
		ok = false

	# 2. 切到河谷农耕聚落并瞬移 1 号村口，验证刷出真实 SceneCharacter 村民
	var s_agri := select_recipe_by_index(1)
	for _i in range(6):
		await get_tree().physics_frame
	_sync_projected_npc_views(0.1)
	print("  [验收台·河谷农耕] rooms=", s_agri.get("room_count"), " npc_views=", npc_views.size())
	if int(s_agri.get("room_count", 0)) < 8 or npc_views.size() < 2:
		push_error("河谷农耕聚落生成或 SceneCharacter 村民直投异常")
		ok = false

	# 3. 瞬移到身边一处设施旁执行现场砸墙，验证局部刷块耗时与返回报告
	var bnode := host.get_node_or_null("HumanBuildingNode") as HumanBuildingNode
	var near_facs: Array = bnode.find_facilities_near(player.global_position.x, player.global_position.z, 60.0) if bnode else []
	if not near_facs.is_empty():
		player.global_position = near_facs[0].position
	var smash := smash_wall_in_front()
	print("  [验收台·现场砸墙] ", smash)
	if not bool(smash.get("ok", false)):
		push_error("现场砸墙操作未命中墙体")
		ok = false

	# 4. 切到绝壁矿寨，不派商船快进 60 天验证饿成废墟；再重开派外岛运粮商船快进 60 天验证存活
	select_recipe_by_index(3)
	fast_forward_days(60.0, false)
	var list_starved: Array = host.list_settlements()
	var any_ruined := false
	for st in list_starved:
		if int(st.condition) == 2:
			any_ruined = true
	if not any_ruined:
		push_error("绝壁矿寨断粮快进 60 天后未退化为残垣废墟")
		ok = false

	select_recipe_by_index(3)
	fast_forward_days(60.0, true)
	var list_fed: Array = host.list_settlements()
	if list_fed.is_empty() or int(list_fed[0].population) <= 0:
		push_error("开通外岛运粮商船后绝壁矿寨未能存活")
		ok = false

	# 5. 切到深林零挖土吊脚寨验证 0 地表留痕，最后切回无人原始山林验证清零还原
	var s_forest := select_recipe_by_index(4)
	if int(s_forest.get("surface_marks", -1)) != 0 or int(s_forest.get("room_count", 0)) < 6:
		push_error("深林零挖土吊脚寨留痕或房间数异常")
		ok = false

	var s_wild := select_recipe_by_index(0)
	if int(s_wild.get("settlement_count", -1)) != 0 or int(s_wild.get("room_count", -1)) != 0:
		push_error("切回无人原始山林未能 100% 清零")
		ok = false

	print("[human_settlement_review] 自检完成，ok=", ok)
	get_tree().quit(0 if ok else 1)
