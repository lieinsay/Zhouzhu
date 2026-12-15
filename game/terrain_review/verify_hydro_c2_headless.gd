extends "res://terrain_review/verify_hydro_b3_headless.gd"
## 在 B3 的真实场景和逐帧网格盘点上验证跨界洪峰、停钟交接与完整退场。
var tools: DevTools
var player: Player
var panel: HydroPanel
var first_usec := 0
var start_usec := 0
var min_inventory := INF
var max_seam := 0.0
var receiver := Vector2.ZERO
var base_level := 0.0


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--c2-report="):
			output = arg.trim_prefix("--c2-report=")
	super._initialize()
	report.slice = "C2"
	report.samples = []
	report.wait_frames = 0
	report.max_loading_frame_ms = 0.0
	root.size = Vector2i(1280,720)
	start_usec = Time.get_ticks_usec()


func f9() -> void:
	for down in [true,false]:
		var ev := InputEventKey.new()
		ev.keycode = KEY_F9
		ev.physical_keycode = KEY_F9
		ev.pressed = down
		root.push_input(ev)


func press(name: String) -> void:
	var b := panel.find_child(name,true,false) as Button
	if not b or b.disabled or not b.is_visible_in_tree():
		check(false,"水工面板按钮不可用 "+name)
		return
	b.pressed.emit()


func position_at(point: Vector2) -> void:
	var y := world.get_surface_height(point.x,point.y)
	player.velocity = Vector3.ZERO
	player.global_position = world.to_global(Vector3(point.x,y+15,point.y))
	player.reset_view_history()


func query(point: Vector2) -> Dictionary:
	return world.get_river_at(point.x,point.y)


func inspect_coupled() -> Dictionary:
	var s := inspect_frame()
	check(s.macro_coupled and s.macro_tiles_loaded>0 and s.macro_cache_bytes>0 and
		fmod(s.west_m,32.0)==0.0 and fmod(s.north_m,32.0)==0.0,"未按 32 m 网格耦合")
	var scale := maxf(1.0,s.initial_m3+s.injected_m3+s.pumped_m3+s.rim_outflow_m3)
	var err := absf(s.current_m3-s.initial_m3-s.hydro_supply_m3-s.artificial_in_m3+s.artificial_pump_m3+s.rim_outflow_m3)
	report.max_relative = maxf(report.max_relative,err/scale)
	check(s.initial_m3==s.loaded_initial_m3 and s.rim_outflow_m3==s.boundary_out_m3 and
		absf(s.fine_current_m3+s.macro_current_m3-s.current_m3)<=1.e-10*scale and
		err<=1.e-8*scale and s.negative_volume_events==0 and
		absf(s.reflux_net_m3-s.reflux_in_m3+s.reflux_out_m3)<1.e-7,"全岛水量、所有权或 Reflux 账不闭合")
	if s.waiting_for_tiles:
		check(s.missing_tile_count>0 and s.actual_rate==0,"等待时实际倍率不为零")
	return s


func wait_applied(old: int = 0) -> Dictionary:
	var end := Time.get_ticks_usec()+45000000
	var wanted: int = world.get_dynamic_water_works().revision
	while Time.get_ticks_usec()<end:
		await process_frame
		var s := world.get_dynamic_water_stats()
		if s.ready and s.window_id!=old and s.works_revision==wanted:
			return inspect_coupled()
	check(false,"移窗或编辑交接超时")
	return world.get_dynamic_water_stats()


func sample_rate(rate: int,seconds: float) -> void:
	var first := inspect_coupled()
	var begin := Time.get_ticks_usec()
	press("Rate%d" % rate)
	var s := first
	var sample_t: float = first.sim_time_s
	while s.sim_time_s-first.sim_time_s<seconds and Time.get_ticks_usec()-begin<240000000 and report.failures.is_empty():
		await process_frame
		s = inspect_coupled()
		min_inventory = minf(min_inventory,s.fine_current_m3)
		max_seam = maxf(max_seam,s.seam_max_m)
		if s.sim_time_s>=sample_t:
			report.samples.append([s.sim_time_s,s.fine_current_m3,s.macro_current_m3,s.reflux_net_m3,s.seam_max_m])
			sample_t+=5
	var wall := (Time.get_ticks_usec()-begin)*1.e-6
	var dt: float = s.sim_time_s-first.sim_time_s
	var count: int = s.coupled_steps-first.coupled_steps
	var ms: float = s.coupled_total_ms-first.coupled_total_ms
	report.rates.append({"target":rate,"wall_s":wall,"accepted_s":dt,"achieved":dt/wall,
		"coupled_steps":count,"mean_coupled_ms":ms/maxi(1,count),"last_actual":s.actual_rate})
	print("C2 rate ",report.rates.back())
	check(count>0 and dt>=seconds and ms>0,"目标倍率未得到有效推进")
	press("Rate0")


func downstream(s: Dictionary) -> Vector2:
	# 从开局流向所在的下游半平面，选取穿过窗边的最大向外单位宽流量。
	# 向外再测一个完整宏观格，按该断面的最深湿点布站。先选站再放源。
	var best := 0.0
	var bank := Vector2.ZERO
	var outward := Vector2.ZERO
	var center := Vector2(s.west_m+256,s.north_m+256)
	for normal in [Vector2.RIGHT,Vector2.LEFT,Vector2.UP,Vector2.DOWN]:
		var along := Vector2(-normal.y,normal.x)
		for j in range(-255,256,2):
			var inside: Vector2 = center+normal*255+along*j
			if (inside-origin).dot(direction)<=0:
				continue
			var q := query(inside)
			var outside := query(inside+normal*2)
			if outside.get("dynamic_scope","")!="macro" or not outside.wet or not q.wet:
				continue
			var flow: float = q.depth*Vector2(q.current_x_m_s,q.current_z_m_s).dot(normal)
			if flow>best:
				best=flow
				bank=inside+normal*2
				outward=normal
	check(best>0,"未找到下游过流接缝")
	var chosen := bank
	var depth := 0.0
	for i in range(-32,33,2):
		var pt := bank+outward*32+Vector2(-outward.y,outward.x)*i
		var q := query(pt)
		if q.get("dynamic_scope","")=="macro" and q.depth>depth:
			depth=q.depth
			chosen=pt
	report.section = {"bank":[bank.x,bank.y],"unit_flow":best,"station":[chosen.x,chosen.y],"depth":depth}
	print("C2 selected ",report.section)
	return chosen


func handoff(to: Vector2) -> void:
	position_at(to)
	await process_frame
	await process_frame
	var prev := inspect_coupled()
	var q := query(to)
	check(q.get("dynamic_scope","")=="macro" and q.dynamic_revision==prev.revision and
		"窗外宏观" in panel.get_monitor_text(),"目标点没有使用宏观帧")
	press("MoveWindow")
	var moved := await wait_applied(prev.window_id)
	var inherited := query(to)
	var error := absf(inherited.level-q.level)
	var inventory := absf(moved.current_m3-prev.current_m3-(moved.initial_m3-prev.initial_m3))
	report.handoffs.append({"before":q,"after":inherited,"level_error":error,"volume_error":inventory,
		"window":moved.window_id,"sim_time_s":moved.sim_time_s})
	print("C2 handoff ",to," level=",q.level," -> ",inherited.level," deltaV=",inventory)
	check(inherited.dynamic_scope=="fine" and inherited.dynamic_revision==moved.revision and
		moved.sim_time_s==prev.sim_time_s and error<1.e-7 and inventory<=1.e-8*maxf(1.0,prev.current_m3) and
		moved.artificial_in_m3==prev.artificial_in_m3,"重定位未继承实时库存或水位")
	await process_frame
	check("窗内精细" in panel.get_monitor_text(),"移窗后监视未回到精细域")


func flood() -> void:
	var before := inspect_coupled()
	receiver = downstream(before)
	if not report.failures.is_empty(): return
	report.downstream_before = query(receiver)
	base_level = report.downstream_before.level
	position_at(origin)
	player.set_look_yaw(atan2(-direction.x,-direction.y))
	player.reset_view_history()
	await physics_frame
	await process_frame
	press("Source2000")
	await wait_applied()
	var works := world.get_dynamic_water_works()
	check(works.sources.size()==1 and works.sources[0].flow_m3s==2000,"未能从 F9 注入大洪峰")
	if not report.failures.is_empty(): return
	report.source=works.sources[0]
	press("Rate10")
	var s := before
	var end := Time.get_ticks_usec()+240000000
	var next: float = before.sim_time_s
	while s.sim_time_s-before.sim_time_s<150 and Time.get_ticks_usec()<end and report.failures.is_empty():
		await process_frame
		s=inspect_coupled()
		var q := query(receiver)
		check(q.get("dynamic_scope","")=="macro" and q.dynamic_revision==s.revision,"下游未命中同版宏观帧")
		if s.sim_time_s>=next:
			report.flood.append([s.sim_time_s,q.level,q.depth,s.reflux_out_m3-before.reflux_out_m3])
			next+=2
		if q.level-base_level>1.0 and s.reflux_out_m3-before.reflux_out_m3>1000:
			break
	press("Rate0")
	report.downstream_after=query(receiver)
	report.rise=report.downstream_after.level-base_level
	report.flood_out=s.reflux_out_m3-before.reflux_out_m3
	print("C2 flood at ",s.sim_time_s," rise=",report.rise," out=",report.flood_out)
	check(report.rise>1 and s.artificial_in_m3>0 and report.flood_out>1000,"F9 洪峰没有通过共享面进入窗外")
	press("ClearWorks")
	await wait_applied()
	if not report.failures.is_empty(): return
	await handoff(receiver)
	await handoff(origin)
	var returned := query(receiver)
	check(returned.get("dynamic_scope","")=="macro" and absf(returned.level-report.downstream_after.level)<1.e-7,
		"切回后洪水库存被覆盖")
	report.returned=returned


func run() -> void:
	if output.is_empty() or not OS.get_cmdline_user_args().has("--hydro1") or DisplayServer.get_name()!="headless":
		quit(2)
		return
	clock = root.get_node("GameClock") as WorldClock
	tools = root.get_node("DeveloperTools") as DevTools
	report.version = Engine.get_version_info().string
	report.mode = "hydro1"
	report.handoffs = []
	report.flood = []
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn")!=OK:
		quit(2)
		return
	while not current_scene:
		await process_frame
	world=current_scene.get_node("World") as World
	player=current_scene.get_node("Player") as Player
	var review := current_scene.get_node("Review")
	probe=review.stations[0]
	origin=Vector2(probe.x,probe.z)
	opening=clock.get_calendar_day()
	check(opening==85.3125 and clock.day_seconds==86400.0 and clock.get_target_rate()==1,"天然开局时刻或倍率有误")
	var last := Time.get_ticks_usec()
	while Time.get_ticks_usec()-start_usec<90000000:
		await process_frame
		var s := world.get_dynamic_water_stats()
		if not s.get("error","").is_empty():
			check(false,s.error)
			break
		if not world.has_dynamic_water() or not current_scene.can_process(): continue
		if not first_usec:
			first_usec=Time.get_ticks_usec()
			last=first_usec
			tools.set_god(true)
			f9()
			panel=tools.get_hydro_panel()
		if s.waiting_for_tiles:
			report.wait_frames+=1
			report.max_loading_frame_ms=maxf(report.max_loading_frame_ms,(Time.get_ticks_usec()-last)*0.001)
			check(s.missing_tile_count>0 and s.waiting_steps>0 and s.actual_rate==0 and clock.get_calendar_day()==opening,
				"等待建块时物理钟偷跑")
			if panel and "等待预取分块" in panel.get_monitor_text() and "等待预取分块" in tools.get_badge_text():
				report.wait_badge=tools.get_badge_text()
				report.wait_panel=panel.get_monitor_text()
				report.wait_missing=s.missing_tile_count
		last=Time.get_ticks_usec()
		if s.ready:
			report.ready_ms=(last-start_usec)*0.001
			report.activation_ms=(last-first_usec)*0.001
			report.first=s
			break
	check(panel and tools.is_hydro_open() and report.has("first") and report.has("wait_badge") and report.wait_frames>1,
		"后台准备期间主循环、面板或角标未持续响应")
	if report.has("first") and panel:
		body_revision=report.first.body_water_revision
		report.first_query=query(origin)
		direction=Vector2(report.first_query.current_x_m_s,report.first_query.current_z_m_s).normalized()
		var untouched: Dictionary=review.stations[1]
		var remote := query(Vector2(untouched.x,untouched.z))
		check(not remote.get("dynamic_water",false) and remote.get("source_snapshot",false),"未接管区应回退天然水情")
		await process_frame
		report.monitor=panel.get_monitor_text()
		for word in ["宏观","块","缓存","MiB","岛缘外排","窗内精细","窗外宏观"]:
			check(word in report.monitor,"监控缺少 "+word)
		check(direction.length()>0.99 and report.first_query.dynamic_scope=="fine","首站流向或查询域异常")
		print("C2 ready ms=",report.ready_ms," first=",report.first.fine_current_m3," direction=",direction)
		if report.failures.is_empty():
			await sample_rate(1,4.0)
			await sample_rate(10,56.0)
			report.natural=inspect_coupled()
			report.retained=min_inventory/report.first.fine_current_m3
			report.seam_max_m=max_seam
			check(report.retained>0.90 and report.natural.reflux_in_m3>0 and report.natural.reflux_out_m3>0 and
				report.natural.artificial_in_m3==0 and report.natural.sim_time_s>=60,"自然首站未保持库存或缺少双向交换")
		if report.failures.is_empty():
			await flood()
		report.last=world.get_dynamic_water_stats()
		report.static_revision_delta=report.last.body_water_revision-body_revision
		check(report.static_revision_delta==0,"静态水情版本改变")
	if tools.is_hydro_open(): f9()
	tools.set_god(false)
	current_scene.queue_free()
	await process_frame
	await process_frame
	report.retired=not is_instance_valid(world)
	report.restored_day_seconds=clock.day_seconds
	report.restored_external=clock.is_external_pace()
	check(report.retired and clock.day_seconds==2400 and not clock.is_external_pace() and not tools.is_hydro_open(),
		"退场没有复原")
	write_report()
