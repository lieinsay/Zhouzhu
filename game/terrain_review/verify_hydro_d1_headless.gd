extends SceneTree
## 只通过真实输入、DevTools 和水工面板控制。World 只提供位置、已发布水情和登记表读数。

var output := ""
var clock: WorldClock
var tools: DevTools
var world: World
var player: Player
var panel: HydroPanel
var weather: Control
var body_revision := -1
var last_revision := 0
var last_t := 0.0
var origin: Vector2
var direction: Vector2
var source_pos: Vector2
var report := {"failures": [], "stages": {}, "frames": 0, "max_relative": 0.0, "max_clock_error_s": 0.0,
	"max_in_error_m3": 0.0, "rates": [], "pressed": [], "keys": []}


func _initialize() -> void:
	run.call_deferred()


func check(ok: bool, why: String) -> void:
	if not ok and not report.failures.has(why):
		report.failures.append(why)
		push_error(why)


func key(code: Key) -> void:
	for pressed in [true, false]:
		var ev := InputEventKey.new()
		ev.keycode = code
		ev.physical_keycode = code
		ev.pressed = pressed
		root.push_input(ev)
	report.keys.append(OS.get_keycode_string(code))


func press(parent: Node, button_name: String) -> void:
	var button := parent.find_child(button_name, true, false) as Button
	if not button or button.disabled or not button.is_visible_in_tree():
		check(false, "找不到可用按钮 " + button_name)
		return
	report.pressed.append(button_name)
	button.pressed.emit()


func check_weather(physical: bool) -> void:
	key(KEY_F6)
	check(tools.is_weather_open() and tools.has_input_overlay(), "F6 未打开")
	weather = tools.get_node("DevToolsHud/WeatherPanel")
	var jumps := 0
	for group in ["Hours","Days"]:
		for node in weather.find_child(group,true,false).get_children():
			if node is Button:
				check(node.disabled == physical, "拨时或拨日按钮状态不符")
				jumps += 1
	check(jumps == 10, "原钟点和日期按钮数量变化")
	report.jump_buttons = jumps
	report.jump_buttons_disabled = physical
	var legacy := weather.find_child("LegacyRates",true,false)
	var rates := weather.find_child("PhysicalRates",true,false)
	check(legacy.visible != physical and rates.visible == physical, "速度行模式未隔离")
	report.f6 = tools.get_weather_text()
	if not physical:
		var before := clock.get_calendar_day()
		for group in ["Hours","Days"]:
			var positive := weather.find_child(group,true,false).get_child(2) as Button
			check(not positive.disabled and positive.text.begins_with("+1"),"旧拨钟按钮不可用")
			positive.pressed.emit()
		report.legacy_day_change = clock.get_calendar_day()-before
		check(absf(report.legacy_day_change-1.0-1.0/24.0)<1.e-9, "旧钟点与拨日逻辑退化")
		var speeds := PackedStringArray()
		for node in legacy.get_children():
			if node is Button:
				speeds.append(node.text)
		report.legacy_rates = speeds
		check(speeds == PackedStringArray(["暂停 / 继续","×1","×30","×120","×480"]), "旧速度按钮退化")
		key(KEY_F6)
		return
	check("86400 s" in report.f6 and "目标" in report.f6 and "实际" in report.f6 and
		"仅视觉天气（不计入水账）" in report.f6, "物理钟日长、倍率或天气边界缺失")
	var day := clock.get_calendar_day()
	tools.step_hours(6)
	report.jump_notice = tools.get_notice()
	tools.shift_days(-84)
	check("不可跳时" in report.jump_notice and "拨日" in tools.get_notice(), "物理钟未明确拒绝跳时")
	for code in [KEY_LEFT,KEY_RIGHT,KEY_UP,KEY_DOWN,KEY_PAGEUP,KEY_PAGEDOWN,KEY_HOME,KEY_END]:
		key(code)
		check(clock.get_calendar_day() == day and "快进或暂停" in tools.get_notice(), "快捷键绕过物理钟")
	var volume: float = world.get_dynamic_water_stats().current_m3
	key(KEY_1)
	check(not tools.get_weather().is_empty(), "视觉天气覆盖无效")
	key(KEY_0)
	check(tools.get_weather().is_empty() and world.get_dynamic_water_stats().current_m3 == volume, "视觉天气改动水账")
	for rate in [0,1,5,10,36,100,0]:
		press(rates,"Rate%d" % rate)
		report.rates.append(clock.get_target_rate())
		check(clock.get_target_rate() == rate, "F6 物理钟档位不符")
	key(KEY_P)
	check(clock.get_target_rate()==100,"P 未恢复暂停前的物理钟档位")
	key(KEY_P)
	check(clock.get_target_rate()==0,"P 未暂停物理钟")
	check(clock.get_calendar_day() == day, "同帧操作导致拨钟")
	key(KEY_F6)


func verify_controls(physical: bool) -> void:
	var fast := clock.fast_forward
	var old_scale := clock.fast_scale
	if physical:
		tools.set_speed(1)
	key(KEY_F4)
	await process_frame
	await process_frame
	report.badge_fast = tools.get_badge_text()
	check(tools.is_time_lapse(), "F4 未进入快进")
	if physical:
		check(clock.fast_scale == old_scale and clock.fast_forward == fast and
			clock.get_target_rate() == 10 and "目标 ×10" in report.badge_fast and "实际 ×" in report.badge_fast and
			not "×480" in report.badge_fast and not "×30" in report.badge_fast, "物理钟角标或默认快进错误")
	else:
		check(clock.fast_forward and "快进 ×" in report.badge_fast, "旧快进没有生效")
	key(KEY_F4)
	check(not tools.is_time_lapse() and clock.fast_forward == fast, "F4 未恢复")
	if physical:
		check(clock.get_target_rate() == 1, "F4 未恢复一倍")
		tools.set_speed(0)
	check_weather(physical)
	await process_frame
	await process_frame
	if physical:
		report.badge_paused = tools.get_badge_text()
		check("暂停" in report.badge_paused and "实际 ×0" in report.badge_paused, "角标未显示暂停")
		key(KEY_F4)
		check(clock.get_target_rate() == 100, "F4 未记住 F6 快进档")
		tools.set_speed(0)
		check(clock.fast_scale == old_scale and clock.fast_forward == fast, "物理钟污染旧快进参数")
		report.legacy_params_unchanged = clock.fast_scale == old_scale and clock.fast_forward == fast
	else:
		key(KEY_F9)
		report.f9_notice = tools.get_notice()
		check(not tools.is_hydro_open() and not tools.has_input_overlay() and tools.get_hydro_panel() == null and
			"--hydro1" in report.f9_notice, "旧样板应拒绝 F9 并明确提示")


func inspect() -> Dictionary:
	var s := world.get_dynamic_water_stats()
	check(s.get("error","").is_empty() and s.body_water_revision == body_revision, "后台错误或静态水面版本改变")
	if not s.ready:
		return s
	var scale := maxf(1.0, s.initial_m3+s.injected_m3+s.boundary_out_m3+s.pumped_m3)
	var rel := maxf(s.residual_m3,absf(s.current_m3-s.initial_m3-s.injected_m3+s.boundary_out_m3+s.pumped_m3))/scale
	var err := absf(s.injected_m3-(s.hydro_supply_m3+s.artificial_in_m3))
	var sync := absf(clock.get_seconds()-27000.0-s.sim_time_s)
	report.max_relative = maxf(report.max_relative,rel)
	report.max_in_error_m3 = maxf(report.max_in_error_m3,err)
	report.max_clock_error_s = maxf(report.max_clock_error_s,sync)
	check(rel <= 1.e-8 and err <= 1.e-8 and s.artificial_pump_m3 == s.pumped_m3 and
		s.negative_depth_events == 0 and s.nan_inf_events == 0 and s.clamped_volume_m3 == 0.0, "水账、正性或分账异常")
	check(s.revision >= last_revision and s.sim_time_s >= last_t and sync < 1.e-7, "时间或版本异常")
	if s.revision != last_revision:
		report.frames += 1
		last_revision = s.revision
		last_t = s.sim_time_s
	return s


func settled() -> Dictionary:
	var wanted: int = world.get_dynamic_water_works().revision
	var end := Time.get_ticks_usec()+20000000
	var s := inspect()
	while Time.get_ticks_usec() < end:
		await process_frame
		s = inspect()
		if s.ready and s.works_revision == wanted:
			await process_frame
			return inspect()
	check(false,"水工或移窗命令超时")
	return s


func advance(seconds: float) -> void:
	var start: float = inspect().sim_time_s
	var deadline := Time.get_ticks_usec()+60000000
	press(panel,"Rate10")
	while last_t-start < seconds and Time.get_ticks_usec() < deadline:
		await process_frame
		inspect()
		if not report.failures.is_empty():
			break
	report.badge_running = tools.get_badge_text()
	report.monitor_running = panel.get_monitor_text()
	check(clock.get_actual_rate()>0 and "目标 ×10" in report.monitor_running and "实际 ×" in report.badge_running,
		"运算时倍率监视未刷新")
	press(panel,"Rate0")
	check(last_t-start >= seconds and clock.get_target_rate() == 0, "面板快进或暂停失败")


func position_player(where: Vector2) -> void:
	var y := world.get_surface_height(where.x,where.y)
	if not is_finite(y):
		y = world.to_local(player.global_position).y
	player.velocity = Vector3.ZERO
	player.global_position = world.to_global(Vector3(where.x,y+15.0,where.y))
	player.reset_view_history()


func observe(offset: float) -> Dictionary:
	var at := source_pos+direction*offset
	var q := world.get_river_at(at.x,at.y)
	check(q.get("dynamic_water",false), "观测点未命中动态窗口")
	var v := Vector2(q.current_x_m_s,q.current_z_m_s)
	return {"depth":q.depth, "level":q.level, "speed":q.current_speed_m_s, "along":v.dot(direction),
		"vx":q.current_x_m_s, "vz":q.current_z_m_s, "bed":q.bed, "natural":q.natural_bed}


func record(stage: String) -> Dictionary:
	var s := inspect()
	var row := {"stats":s,"front":observe(10.0),"back":observe(-10.0),"up":observe(12.0),
		"dam":observe(20.0),"down":observe(28.0)}
	var node := world.get_node_or_null("DynamicWaterDams") as MeshInstance3D
	row.dam_triangles = (node.mesh as ArrayMesh).surface_get_array_index_len(0)/3 if node else 0
	if node:
		var data := node.mesh.surface_get_arrays(0)
		var d: Dictionary = world.get_dynamic_water_works().dams[0]
		var along := Vector2(cos(d.yaw_rad),sin(d.yaw_rad))
		var points: PackedVector3Array = data[Mesh.ARRAY_VERTEX]
		var indices: PackedInt32Array = data[Mesh.ARRAY_INDEX]
		var normals: PackedVector3Array = data[Mesh.ARRAY_NORMAL]
		row.gate_top = null
		for k in range(0,indices.size(),3):
			if normals[indices[k]].y <= 0.9:
				continue
			# 用顶面三角形重心区分坝翼和闸段。天然底槛全开时只剩两翼。
			var center := node.position+(points[indices[k]]+points[indices[k+1]]+points[indices[k+2]])/3.0
			if absf(along.dot(Vector2(center.x-d.x,center.z-d.z))) < d.gate_width_m/2.0:
				row.gate_top = node.position.y+points[indices[k]].y
			else:
				row.crest = node.position.y+points[indices[k]].y
		check(absf(row.crest-d.crest_y_m)<0.0005 and
			((d.gate_open==1.0 and row.gate_top==null) or (row.gate_top!=null and absf(row.gate_top-row.dam.bed)<0.0005)),
			"闸段几何与当前水力床面不符")
	report.stages[stage] = row
	print("D1 ",stage," t=",s.sim_time_s," up=",row.up.level," down=",row.down.level,
		" v=",row.down.speed," pump=",s.pumped_m3," bed=",s.bed_version," dam=",row.dam_triangles)
	return row

func verify_window_and_list() -> void:
	var s := inspect()
	var t: float = s.sim_time_s
	var span: float = s.columns*s.cell_m
	var remote := origin
	for axis in [Vector2.RIGHT,Vector2.LEFT,Vector2.UP,Vector2.DOWN]:
		var candidate: Vector2 = origin+axis*span*0.8
		if world.get_island_at(candidate.x,candidate.y) == s.island and is_finite(world.get_surface_height(candidate.x,candidate.y)):
			remote = candidate
			break
	check(remote != origin, "未找到同岛窗外落点")
	position_player(remote)
	await process_frame
	await process_frame
	check("窗外" in panel.get_monitor_text(), "脚下窗外状态未刷新")
	press(panel,"Source240")
	var rejection := world.get_dynamic_water_works()
	report.outside_error = panel.get_feedback()
	check(not rejection.last_error.is_empty() and rejection.last_error in report.outside_error and
		rejection.sources.is_empty() and inspect().current_m3 == s.current_m3, "窗外拒绝未透传或污染水账")
	press(panel,"MoveWindow")
	var moved := await settled()
	check(moved.window_id != s.window_id and moved.sim_time_s == t and
		fmod(moved.west_m,32.0)==0.0 and fmod(moved.north_m,32.0)==0.0 and
		absf(moved.west_m+span/2-remote.x) <= 16.0 and absf(moved.north_m+span/2-remote.y) <= 16.0,
		"活跃窗未对齐新位置")
	position_player(origin)
	press(panel,"MoveWindow")
	var back := await settled()
	check(back.window_id != moved.window_id and back.west_m == s.west_m and back.north_m == s.north_m and
		t == back.sim_time_s and "窗内" in panel.get_monitor_text(), "窗口未回到首站")
	report.windows = [s.window_id,moved.window_id,back.window_id]
	report.remote = {"x":remote.x,"z":remote.y,"west":moved.west_m,"north":moved.north_m}
	# 通过真实地表搜索非本岛位置。立即复位，不让相机在远处触发另一轮流式加载。
	for step in range(1,300):
		var off := origin+Vector2.RIGHT*span*step
		if world.get_island_at(off.x,off.y) != s.island or not is_finite(world.get_surface_height(off.x,off.y)):
			position_player(off)
			press(panel,"MoveWindow")
			report.off_island_error = panel.get_feedback()
			break
	position_player(origin)
	check("不在当前动态水岛" in report.get("off_island_error","") and inspect().window_id == back.window_id,
		"异岛或无床面落点没有明确拒绝")
	for flow in [1,30,2000,5000]:
		press(panel,"Source%d" % flow)
		await settled()
		var entries: Array = world.get_dynamic_water_works().sources
		check(entries.size() == 1 and entries[0].flow_m3s == flow, "预设登记失败 %d" % flow)
		if entries.is_empty(): return
		var id: int = entries[0].id
		if flow == 5000:
			press(panel,"Enable%d" % id)
			await settled()
			check(not world.get_dynamic_water_works().sources[0].enabled, "逐条停用失败")
			var picker := panel.find_child("Flow%d" % id,true,false) as OptionButton
			picker.item_selected.emit(0)
			await settled()
			check(world.get_dynamic_water_works().sources[0].flow_m3s == 1, "流量换档失败")
			press(panel,"Enable%d" % id)
			await settled()
			check(world.get_dynamic_water_works().sources[0].enabled, "逐条启用失败")
		press(panel,"Delete%d" % id)
		await settled()
	check(inspect().sim_time_s == t and inspect().artificial_in_m3 == 0 and
		world.get_dynamic_water_works().sources.is_empty(), "停钟列表编辑发生注水")


func verify_hydraulics() -> void:
	var natural := world.get_river_at(origin.x,origin.y)
	direction = Vector2(natural.current_x_m_s,natural.current_z_m_s).normalized()
	check(direction.length()>0.99, "首站没有可用的天然流向")
	position_player(origin-direction*12.0)
	player.set_look_yaw(atan2(-direction.x,-direction.y))
	player.set_look_pitch(-0.15)
	player.reset_view_history()
	await physics_frame
	await process_frame
	var p := world.to_local(player.global_position)
	source_pos = Vector2(p.x,p.z)
	var look := world.global_basis.inverse()*(-player.get_camera().global_basis.z)
	direction = Vector2(look.x,look.z).normalized()
	var before := record("baseline")
	press(panel,"Source240")
	await settled()
	var entry: Dictionary = world.get_dynamic_water_works().sources[0]
	var emitted := Vector2(cos(entry.yaw_rad),sin(entry.yaw_rad))
	report.source = entry
	report.camera_dot = emitted.dot(direction)
	check(report.camera_dot > 0.99999 and entry.flow_m3s == 240 and entry.speed_m_s > 0 and
		Vector2(entry.x,entry.z).distance_to(source_pos) < 0.01, "水源未对齐玩家位置或相机水平朝向")
	await advance(8.0)
	var flowing := record("flowing")
	var df: float = flowing.front.depth-before.front.depth
	var db: float = flowing.back.depth-before.back.depth
	var vf: float = flowing.front.speed-before.front.speed
	var vb: float = flowing.back.speed-before.back.speed
	var vector := Vector2(flowing.front.vx-before.front.vx,flowing.front.vz-before.front.vz)
	report.jet = {"front_depth_delta":df,"back_depth_delta":db,"front_speed_delta":vf,
		"back_speed_delta":vb,"forward_velocity_delta":vector.dot(direction),
		"velocity_direction_cos":vector.normalized().dot(direction)}
	print("D1 jet ", report.jet)
	check(df>0 and df>db and vf>0 and vf>vb and vector.normalized().dot(direction)>0.7,
		"前后测点的实际射流方向或水深、速度增量不符")
	check(flowing.stats.artificial_in_m3>0 and flowing.stats.hydro_supply_m3>0,"天然与人工来水未入账")
	press(panel,"Height12")
	press(panel,"Length80")
	press(panel,"BuildDam")
	await settled()
	var built := record("built")
	var dam: Dictionary = world.get_dynamic_water_works().dams[0]
	var dam_axis := Vector2(cos(dam.yaw_rad),sin(dam.yaw_rad))
	report.dam = dam
	report.axis_dot = dam_axis.dot(direction)
	check(absf(report.axis_dot)<1.e-5 and Vector2(dam.x,dam.z).distance_to(source_pos+direction*20)<0.01 and
		absf(dam.crest_y_m-built.dam.natural-12)<1.e-5 and dam.thickness_m == 4 and dam.gate_width_m == 12 and
		dam.length_m == 80 and dam.gate_open == 0 and built.dam_triangles>0, "坝线、位置、顶高或闸宽不符")
	await advance(12.0)
	var held := record("held")
	check(held.up.level > flowing.up.level and held.down.depth < flowing.down.depth, "未见坝前蓄水或坝后退水")
	press(panel,"Gate%d_50" % dam.id)
	await settled()
	var half := record("half")
	check(half.stats.bed_version>held.stats.bed_version and half.gate_top<built.gate_top and
		half.stats.current_m3==held.stats.current_m3 and half.stats.sim_time_s==held.stats.sim_time_s, "半开交接异常")
	await advance(3.0)
	var partly := record("partly_released")
	check(partly.down.level>held.down.level and partly.down.speed>held.down.speed,"半开闸后下游没有出现泄流")
	press(panel,"Gate%d_100" % dam.id)
	await settled()
	var full := record("open")
	check(full.stats.bed_version>partly.stats.bed_version and full.dam.bed==full.dam.natural and
		full.dam_triangles<half.dam_triangles,"全开未恢复底槛")
	await advance(4.0)
	var released := record("released")
	check(released.down.level>held.down.level and released.down.speed>held.down.speed, "开闸泄洪未抵达下游")
	press(panel,"RemoveDam%d" % dam.id)
	await settled()
	var removed := record("removed")
	check(removed.dam_triangles==0 and removed.stats.bed_version>released.stats.bed_version, "撤坝未清理网格")
	await advance(3.0)
	var flood := record("flood")
	check(flood.down.level>held.down.level and flood.down.speed>held.down.speed, "撤坝未持续泄流")
	press(panel,"Enable%d" % entry.id)
	press(panel,"Pump50")
	await settled()
	await advance(2.0)
	var pumped := record("pumped")
	check(pumped.stats.pumped_m3>0 and absf(pumped.stats.pumped_m3-50.*(pumped.stats.sim_time_s-flood.stats.sim_time_s))<1.e-8,
		"守恒抽排不符")
	press(panel,"ClearWorks")
	await settled()
	check(world.get_dynamic_water_works().sources.is_empty(), "水源或泵未清空")
	press(panel,"Height8")
	press(panel,"Length40")
	press(panel,"BuildDam")
	await settled()
	var stopped := record("paused_built")
	var other: Dictionary = world.get_dynamic_water_works().dams[0]
	check(not panel.set_gate(other.id,1.5) and not world.get_dynamic_water_works().last_error.is_empty() and
		world.get_dynamic_water_works().last_error in panel.get_feedback(), "非法闸门参数未透传")
	report.bad_gate_error = panel.get_feedback()
	press(panel,"Gate%d_25" % other.id)
	await settled()
	var quarter := record("paused_quarter")
	press(panel,"Gate%d_0" % other.id)
	await settled()
	var closed := record("paused_closed")
	press(panel,"ClearWorks")
	await settled()
	var final := record("paused_clear")
	check(other.length_m==40 and stopped.dam_triangles>0 and quarter.gate_top<stopped.gate_top and
		closed.gate_top==stopped.gate_top and final.dam_triangles==0 and final.stats.dam_count==0 and
		stopped.stats.bed_version<quarter.stats.bed_version and quarter.stats.bed_version<closed.stats.bed_version and
		closed.stats.bed_version<final.stats.bed_version and pumped.stats.current_m3==final.stats.current_m3 and
		pumped.stats.sim_time_s==final.stats.sim_time_s, "停钟筑坝、调闸或清空改变进度或未刷新网格")
	report.monitor_final = panel.get_monitor_text()
	check(report.monitor_final != report.monitor_initial and ("模拟 %.3f s" % final.stats.sim_time_s) in report.monitor_final
		and ("实抽 %.3f m³" % final.stats.pumped_m3) in report.monitor_final, "监视区未按最终水账刷新")
	report.static_revision_delta = final.stats.body_water_revision-body_revision

func verify_panel() -> void:
	tools.set_god(true)
	key(KEY_F9)
	await process_frame
	await process_frame
	panel = tools.get_hydro_panel()
	check(panel != null and tools.is_hydro_open() and tools.has_input_overlay() and player.is_input_blocked(), "F9 未接管输入")
	if not panel: return
	var rect := panel.get_global_rect()
	report.panel_rect = [rect.position.x,rect.position.y,rect.size.x,rect.size.y]
	report.viewport = [root.size.x,root.size.y]
	report.scroll_height = panel.find_child("WorkScroll",true,false).size.y
	report.player_blocked = player.is_input_blocked()
	report.monitor_initial = panel.get_monitor_text()
	print("D1 layout ",report.panel_rect," window=",report.viewport," scroll=",report.scroll_height)
	check(rect.position.x>root.get_visible_rect().size.x*0.5 and rect.end.x<=root.get_visible_rect().size.x+1 and
		rect.end.y<=root.get_visible_rect().size.y+1 and report.scroll_height>0, "水工面板未停靠在视口右侧")
	for word in ["模拟","历日","目标","实际","水工 v","床面 v","512 m","库存","A0 天然","人工注入","实抽",
			"外排","归一化残差","负深","NaN/Inf","钳位","脚下","原床","水力床","水深","流速"]:
		check(word in report.monitor_initial, "监控区缺少 "+word)
	for rate in [1,5,10,36,100,0]:
		press(panel,"Rate%d" % rate)
		check(clock.get_target_rate()==rate,"F9 档位未同步")
	key(KEY_F4)
	check(clock.get_target_rate()==100,"F4 和 F9 快进档未联动")
	press(panel,"Rate0")
	key(KEY_ESCAPE)
	check(not tools.has_input_overlay() and not player.is_input_blocked() and not paused, "Esc 未关闭面板并恢复输入")
	key(KEY_F9)
	key(KEY_F6)
	check(not tools.is_hydro_open() and tools.is_weather_open() and tools.has_input_overlay(),"F6 未接替 F9")
	key(KEY_F9)
	check(tools.is_hydro_open() and not tools.is_weather_open() and tools.has_input_overlay(),"F9 未接替 F6")
	if report.failures.is_empty(): await verify_window_and_list()
	if report.failures.is_empty(): await verify_hydraulics()
	key(KEY_F9)
	report.overlay_closed = not tools.is_hydro_open() and not tools.has_input_overlay() and not player.is_input_blocked()
	check(report.overlay_closed,"F9 关面板未归还输入")
	tools.set_god(false)


func run() -> void:
	var args := OS.get_cmdline_user_args()
	var physical := args.has("--hydro1")
	for arg in args:
		if arg.begins_with("--d1-report="):
			output=arg.trim_prefix("--d1-report=")
	if output.is_empty() or DisplayServer.get_name()!="headless" or physical==args.has("--phase6"):
		quit(2)
		return
	# 与 dev_tools_e2e 使用同一无头布局视口，避免默认的 64×64 根窗口挤掉控件。
	root.size = Vector2i(1280,720)
	tools = root.get_node("DeveloperTools") as DevTools
	clock = root.get_node("GameClock") as WorldClock
	report.mode = "hydro1" if physical else "phase6"
	report.renderer = DisplayServer.get_name()
	report.version = Engine.get_version_info().string
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn") != OK:
		quit(2)
		return
	while not current_scene:
		await process_frame
	world = current_scene.get_node("World") as World
	player = current_scene.get_node("Player") as Player
	var review := current_scene.get_node("Review")
	var station: Dictionary = review.stations[0]
	origin = Vector2(station.x,station.z)
	report.opening = clock.get_calendar_day()
	report.day_seconds = clock.day_seconds
	report.external = clock.is_external_pace()
	check(clock.day_seconds==(86400.0 if physical else 2400.0) and clock.is_external_pace()==physical,"时钟模式错误")
	if physical:
		check(report.opening==85.3125 and clock.get_hour()==7.5 and clock.get_target_rate()==1.0,"物理钟开局错位")
		tools.set_speed(0)
	var end := Time.get_ticks_usec()+90000000
	while Time.get_ticks_usec()<end:
		await process_frame
		if world.is_loaded() and current_scene.can_process() and (not physical or world.get_dynamic_water_stats().ready):
			break
	check(world.is_loaded() and current_scene.can_process() and world.has_dynamic_water()==physical, "样板未正常加载")
	check(("F9 动态水工" in review.station_keys())==physical,"样板提示条未隔离")
	body_revision = world.get_dynamic_water_stats().body_water_revision
	if report.failures.is_empty(): await verify_controls(physical)
	if physical and report.failures.is_empty(): await verify_panel()
	if tools.is_hydro_open(): tools.set_hydro_open(false)
	if tools.is_weather_open(): tools.set_weather_open(false)
	await process_frame
	current_scene.queue_free()
	await process_frame
	await process_frame
	report.retired = not is_instance_valid(world)
	report.restored_day_seconds = clock.day_seconds
	report.restored_external = clock.is_external_pace()
	check(report.retired and clock.day_seconds==2400.0 and not clock.is_external_pace() and not tools.has_input_overlay(),
		"退场后世界、物理钟或面板未复位")
	report.ok = report.failures.is_empty()
	var file := FileAccess.open(output,FileAccess.WRITE)
	if file==null:
		quit(2)
		return
	file.store_string(JSON.stringify(report,"\t",true,true)+"\n")
	file.close()
	print("D1 ",report.mode," ok=",report.ok," frames=",report.frames," output=",output)
	quit(0 if report.ok else 1)
