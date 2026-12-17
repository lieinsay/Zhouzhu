extends "res://terrain_review/verify_hydro_d1_headless.gd"
## 共享 D1 的按键、F9 控件及物理钟/水账检查。--view-stage=map / flow，旧样板自动走拒绝路径。

var atlas: WorldMap
var view: HydroView
var badge: Label
var remote: Vector2
var outside: Vector2
var stage_id: String
var base_tiles:=0


func settle_pages(engineering: bool) -> Dictionary:
	var until:=Time.get_ticks_usec()+32000000
	var d: Dictionary={}
	while Time.get_ticks_usec()<until:
		await process_frame
		var s:=inspect()
		d=view.get_stats() if engineering else atlas.get_dynamic_water_map_stats()
		if not d.macro_pending and d.dynamic_revision==s.revision and d.covered_tiles>0 and (engineering or d.skipped_static_tiles>0):
			await process_frame
			return view.get_stats() if engineering else atlas.get_dynamic_water_map_stats()
	check(false,"未等到同一水情版本的地图页")
	return d


func compare_readings(engineering: bool) -> void:
	for scope in ["fine","macro","natural"]:
		var at:=origin if scope=="fine" else outside if scope=="macro" else remote
		var q:=world.get_river_at(at.x,at.y)
		var r:=view.get_probe_reading(at.x,at.y) if engineering else atlas.get_water_reading(at.x,at.y)
		if not r.has("depth_m") or not q.has("depth"):
			check(false,"缺少实岛水柱 "+scope)
			continue
		var diff:=maxf(absf(q.bed-r.bed_m),absf(q.depth-r.depth_m))
		for k in ["current_speed_m_s","current_x_m_s","current_z_m_s","source_calendar_day"]:
			diff=maxf(diff,absf(q[k]-r[k]))
		if engineering:
			diff=maxf(diff,absf(world.get_dynamic_water_natural_bed_at(at.x,at.y)-r.natural_bed_m))
			diff=maxf(diff,absf(q.level-r.level_m))
			for term in ["原生床高","当前床高","水位","水深","流速","历日"]:
				check(term in r.label,"工程探针缺少 "+term)
		else:
			check(r.mapped==q.wet and r.has("lake_id") and (not q.wet or "水深" in r.label),"地理水情字段错误")
			for term in ["窗内精细","窗外宏观","床高","流速","历日","湿面"]:
				check(term not in r.label,"地理舆图混入工程读数 "+term)
		check(diff<=1.e-6 and q.dynamic_scope==scope and r.dynamic_scope==scope and r.dynamic_water==q.dynamic_water,
			"三维点查与水图不一致 "+scope)
		report.max_probe_error=maxf(report.max_probe_error,diff)
		report.probes.append({"x":at.x,"z":at.y,"tool":"F10" if engineering else "M","scope":scope,"reading":r,"error":diff})


func find_macro() -> Vector2:
	var s:=inspect()
	var fallback:=Vector2.ZERO
	var deepest:=-1.
	for d in range(5,256,8):
		for i in range(5,512,8):
			for p in [Vector2(s.west_m-d,s.north_m+i),Vector2(s.west_m+512+d,s.north_m+i),
					Vector2(s.west_m+i,s.north_m-d),Vector2(s.west_m+i,s.north_m+512+d)]:
				var q:=world.get_river_at(p.x,p.y)
				if q.get("dynamic_scope","")!="macro": continue
				if q.depth>deepest:
					deepest=q.depth
					fallback=p
				if q.wet and q.current_speed_m_s>=.05: return p
	check(deepest>=.08,"窗外宏观测点没有选到实际湿格")
	return fallback


func motion(p: Vector2,delta:=Vector2.ZERO) -> void:
	var e:=InputEventMouseMotion.new()
	e.position=p
	e.global_position=p
	e.relative=delta
	root.push_input(e)


func mouse(p: Vector2,code: MouseButton,down: bool) -> void:
	var e:=InputEventMouseButton.new()
	e.position=p
	e.global_position=p
	e.button_index=code
	e.pressed=down
	root.push_input(e)


func timed(engineering: bool) -> void:
	var start:=Time.get_ticks_usec()
	var s:=inspect()
	var d:=view.get_stats() if engineering else atlas.get_dynamic_water_map_stats()
	var old: int=d.refreshes
	var times: Array=[]
	tools.set_speed(10)
	while Time.get_ticks_usec()-start<30000000:
		await process_frame
		var current:=inspect()
		var now:=Time.get_ticks_usec()
		var stat:=view.get_stats() if engineering else atlas.get_dynamic_water_map_stats()
		if stat.refreshes>old:
			times.append((now-start)*.000001)
			old=stat.refreshes
		if current.sim_time_s-s.sim_time_s>=6 and now-start>=1800000: break
	tools.set_speed(0)
	var elapsed: float=(Time.get_ticks_usec()-start)*.000001
	var end:=await settle_pages(engineering)
	var key_name: String="flow" if engineering else "map"
	report[key_name+"_rate"]={"observed_s":elapsed,"physical_s":last_t-s.sim_time_s,
		"refreshes":times.size(),"times_s":times}
	check(times.size()>1 and times.size()<=ceili(elapsed/.30)+1 and last_t>s.sim_time_s,"未按 0.30 s 节流 "+key_name)
	if not engineering:
		check(end.static_cached_tiles>=base_tiles and end.body_map_revision==d.body_map_revision and
			end.macro_changed_pixels>d.macro_changed_pixels and end.macro_page_side>16 and
			end.macro_partial_pixels>0 and end.bed_reuses>0,"窗外地形水页没有随水位更新或未复用床面")
	report[key_name+"_end"]=end
	print("view rate ",key_name," renders=",times.size()," elapsed=",elapsed," sim=",last_t-s.sim_time_s)


func hover_map() -> void:
	var p:=origin
	var name_length:=0
	for id in world.get_resource_ids():
		var resource:=world.get_resource_site(id)
		if resource.island!=world.get_island_at(origin.x,origin.y): continue
		if resource.name.length()>name_length:
			name_length=resource.name.length()
			p=Vector2(resource.face.x,resource.face.z)
	if atlas.has_resource_layer(): atlas.set_resource_layer(true)
	atlas.look_at_world(p.x,p.y,1800.)
	await process_frame
	motion(atlas.global_position+atlas.world_to_screen(p.x,p.y))
	await process_frame
	await process_frame
	var d:=atlas.get_dynamic_water_map_stats()
	report.footer={"width":d.hover_width,"longest":d.hover_longest,"text":d.hover_text,"rect":d.hover_rect,"lines":d.hover_lines}
	check(d.hover_width>600 and d.hover_longest>0 and d.hover_longest<=d.hover_width and
		d.hover_rect.position.x>=0 and d.hover_rect.end.x<=atlas.size.x and d.hover_rect.end.y<=atlas.size.y,
		"悬停栏测宽或边界不合格")
	if name_length>0: check("品" in d.hover_text,"资源名称或品位未进入整行读数")
	print("view footer ",report.footer)
	atlas.set_resource_layer(false)
	atlas.look_at_world(origin.x,origin.y,1200.)


func check_map(dynamic: bool) -> void:
	var hidden:=atlas.get_dynamic_water_map_stats()
	check(hidden.refreshes==0,"M 未打开已刷新")
	key(KEY_M)
	await process_frame
	await process_frame
	atlas.look_at_world(origin.x,origin.y,1200.)
	check(current_scene.is_map_open() and atlas.is_visible_in_tree() and not badge.is_visible_in_tree(),"M 打开或角标避让失败")
	report.badge_in_map=badge.is_visible_in_tree()
	if dynamic:
		var start:=await settle_pages(false)
		base_tiles=start.static_cached_tiles
		report.map_initial=start
		check(start.work_markers==0 and not start.window_outline and base_tiles>0 and
			start.fine_wet_cells>0 and start.macro_wet_cells>0,"M 地图工程叠层或水域覆盖异常")
		compare_readings(false)
		check("河道流水" in atlas.get_water_reading(origin.x,origin.y).label and
			"湖盆蓄水" in atlas.get_water_reading(remote.x,remote.y).label,"河潭与湖湾的名称不符")
	else:
		var old:=atlas.get_water_reading(origin.x,origin.y)
		report.legacy=old
		check(old.mapped and old.depth_m>0 and not old.get("dynamic_water",false) and
			atlas.get_dynamic_water_map_stats().refreshes==0,"旧地图静态水异常")
	await hover_map()
	if dynamic: await timed(false)
	key(KEY_M)
	await process_frame
	await process_frame
	report.badge_after_map=badge.is_visible_in_tree()
	check(not current_scene.is_map_open() and report.badge_after_map,"M 关闭后角标未复位")
	if dynamic:
		var old: int=atlas.get_dynamic_water_map_stats().refreshes
		await create_timer(.4).timeout
		check(atlas.get_dynamic_water_map_stats().refreshes==old,"关图后仍刷新")
		tools.open_planet_map()
		await process_frame
		await process_frame
		report.badge_in_planet=badge.is_visible_in_tree()
		check(tools.is_planet_open() and not report.badge_in_planet,"行星地图角标覆盖")
		tools.close_planet_map()
		await process_frame
		await process_frame
		check(badge.is_visible_in_tree(),"行星地图后角标未复位")

func controls() -> void:
	var area:=Vector2(392,300)
	var before:=view.screen_to_world(area)
	var scale0: float=view.get_stats().pixels_per_m
	mouse(area,MOUSE_BUTTON_WHEEL_UP,true)
	mouse(area,MOUSE_BUTTON_WHEEL_UP,false)
	await process_frame
	var after:=view.screen_to_world(area)
	check(view.get_stats().pixels_per_m>scale0 and before.distance_to(after)<.01,"滚轮偏离光标")
	var drag:=Vector2(70,24)
	mouse(area,MOUSE_BUTTON_RIGHT,true)
	motion(area+drag,drag)
	mouse(area+drag,MOUSE_BUTTON_RIGHT,false)
	await process_frame
	check(view.screen_to_world(area+drag).distance_to(after)<.01,"右键平移方向错误")
	for n in ["Player","Overview","Window"]:
		press(view,n)
		await process_frame
		var d:=view.get_stats()
		report[n]={"scale":d.pixels_per_m,"center":d.center}
	check(report.Overview.scale<report.Window.scale and report.Overview.scale<report.Player.scale,"概览没有覆盖全岛")
	for flag in ["vectors","grid","window","works"]:
		var button:=view.find_child(flag,true,false) as Button
		button.button_pressed=false
		var stat:=view.get_stats()
		check(not stat[flag],"图层按钮未关 "+flag)
		match flag:
			"vectors": check(stat.arrow_count==0,"矢量仍在")
			"grid": check(stat.grid_boxes==0,"网格仍在")
			"window": check(not stat.window_outline,"窗框仍在")
			"works": check(stat.work_markers==0,"水工仍在")
		view.set_layer_visible(flag,true)
		check(button.button_pressed and view.get_stats()[flag],"图层未复位 "+flag)
	report.navigation=true
	view.look_at_world(origin.x,origin.y,1400.)
	motion(view.world_to_screen(origin.x,origin.y))
	await process_frame
	await process_frame


func check_flow() -> void:
	var q:=world.get_river_at(origin.x,origin.y)
	direction=Vector2(q.current_x_m_s,q.current_z_m_s).normalized()
	if direction.length()<.99: direction=Vector2.LEFT
	position_player(origin-direction*12.)
	player.set_look_yaw(atan2(-direction.x,-direction.y))
	player.reset_view_history()
	await physics_frame
	key(KEY_F9)
	await process_frame
	panel=tools.get_hydro_panel()
	if not panel:
		check(false,"F9 未打开")
		return
	press(panel,"Source240")
	await settled()
	position_player(origin)
	press(panel,"Pump50")
	await settled()
	press(panel,"Height8")
	press(panel,"Length80")
	press(panel,"BuildDam")
	await settled()
	var works:=world.get_dynamic_water_works()
	report.works=works
	check(works.sources.size()==2 and works.sources[0].flow_m3s==240 and works.sources[1].flow_m3s==-50 and
		works.dams.size()==1,"水工源登记错误")
	press(panel,"GlobalFlow")
	await process_frame
	await process_frame
	view=tools.get_hydro_view()
	check(view and tools.is_hydro_view_open() and not tools.is_hydro_open() and player.is_input_blocked() and
		not badge.is_visible_in_tree() and tools.has_input_overlay(),"F9 转入 F10 或输入接管错误")
	if not view: return
	report.badge_in_view=badge.is_visible_in_tree()
	report.mouse_in=Input.mouse_mode
	var first:=await settle_pages(true)
	report.flow_initial=first
	key(KEY_ESCAPE)
	await process_frame
	await process_frame
	check(not tools.has_input_overlay() and not player.is_input_blocked() and badge.is_visible_in_tree(),"Esc 未合上 F10 或输入未恢复")
	report.mouse_out=Input.mouse_mode
	var closed: int=view.get_stats().refreshes
	tools.set_speed(10.)
	await create_timer(.65).timeout
	tools.set_speed(0.)
	report.hidden_delta=view.get_stats().refreshes-closed
	check(report.hidden_delta==0,"隐藏仍刷新 F10")
	key(KEY_F10)
	await process_frame
	await process_frame
	check(tools.is_hydro_view_open() and player.is_input_blocked(),"F10 键打开失败")
	await settle_pages(true)
	await controls()
	await timed(true)
	var d:=view.get_stats()
	var max_arrow_error:=0.
	var arrow_samples:=view.get_arrow_samples()
	for sample in arrow_samples:
		var at: Vector2=sample.position
		var current:=world.get_river_at(at.x,at.y)
		var expected:=Vector2(current.current_x_m_s,current.current_z_m_s)
		check(current.wet and expected.length()>=.05,"流向箭头指向干格或静水")
		if current.dynamic_scope=="macro": outside=at
		max_arrow_error=maxf(max_arrow_error,expected.distance_to(sample.velocity))
	report.arrow_error=max_arrow_error
	check(arrow_samples.size()==d.arrow_count and max_arrow_error<=1.e-5,"箭头与实际水流不一致")
	compare_readings(true)
	report.flow_display=d
	check(d.terrain_ready and d.covered_tiles>0 and d.grid_boxes==d.covered_tiles and d.window_outline and
		d.fine_wet_cells>0 and d.macro_wet_cells>0 and d.arrow_count>0 and d.min_arrow_speed>=.049999 and
		d.fine_arrows>0 and d.macro_arrows>0,"底图、水深热图或湿区流向异常")
	check(d.sources==1 and d.pumps==1 and d.dams==1 and d.work_markers==3 and
		d.works_revision==works.revision,"水工类型或版本不符")
	for term in ["物理钟","历日","模拟","预热","休眠","总库存","精细","宏观","A0","人工注入","实际抽排","岛缘外排","归一化残差","负深","非有限","钳位","MiB","水源","临时坝"]:
		check(term in d.summary,"水账缺少 "+term)
	check(d.probe_width>600 and d.probe_longest>0 and d.probe_longest<=d.probe_width and d.probe_lines<=2 and
		"水深" in d.probe and "当前床高" in d.probe,"工程悬停栏发生截断")
	check(d.telemetry.artificial_in_m3>0 and d.telemetry.pumped_m3>0 and
		d.telemetry.relative_residual<=1.e-8,"注排或残差错误")
	print("view flow ",d.arrow_count," fine=",d.fine_arrows," macro=",d.macro_arrows," works=",d.work_markers,
		" footer=",d.probe_width,"/",d.probe_longest)
	# 由外部测试驱动编辑并移窗，F10 本身只观察。暂停时不依赖普通刷新周期。
	var prior: int=d.refreshes
	check(world.update_dynamic_water_dam(works.dams[0].id,{"gate_open":.5}),"切换闸门失败")
	var applied:=await settled()
	var edited:=view.get_stats()
	check(edited.refreshes>prior and edited.bed_version==applied.bed_version and
		edited.works_revision==applied.works_revision,"闸门变更后没有立即更新")
	check(world.set_dynamic_water_center(origin.x+64.,origin.y),"移窗失败")
	var shifted:=await settled()
	var moved:=view.get_stats()
	check(moved.refreshes>edited.refreshes and moved.window_id==shifted.window_id,"移窗没有立即更新")
	report.transitions=[prior,edited.refreshes,moved.refreshes]
	key(KEY_F10)
	await process_frame
	await process_frame
	check(not tools.is_hydro_view_open() and not player.is_input_blocked(),"F10 键关闭失败")
	key(KEY_F9)
	await process_frame
	check(panel.set_source_enabled(works.sources[0].id,false),"未停用水源")
	await settled()
	key(KEY_F10)
	await process_frame
	await process_frame
	check(view.get_stats().disabled_sources==1,"停用标记没有跟随登记")
	press(view,"Close")
	await process_frame
	await process_frame
	check(not tools.has_input_overlay() and badge.is_visible_in_tree() and not player.is_input_blocked(),"顶栏关闭未还原输入")
	# 带着打开的视图退出场景，校验 ObjectID 失效路径。
	key(KEY_F10)
	await process_frame


func run() -> void:
	var args:=OS.get_cmdline_user_args()
	var dynamic:=args.has("--hydro1")
	for arg in args:
		if arg.begins_with("--view-report="): output=arg.trim_prefix("--view-report=")
		if arg.begins_with("--view-stage="): stage_id=arg.trim_prefix("--view-stage=")
	if output.is_empty() or DisplayServer.get_name()!="headless" or dynamic==args.has("--phase6"):
		quit(2)
		return
	if stage_id.is_empty(): stage_id="both" if dynamic else "legacy"
	root.size=Vector2i(1280,720)
	tools=root.get_node("DeveloperTools") as DevTools
	clock=root.get_node("GameClock") as WorldClock
	badge=tools.get_node("DevToolsHud/Badge") as Label
	report.stage=stage_id
	report.probes=[]
	report.max_probe_error=0.
	report.version=Engine.get_version_info().string
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn")!=OK:
		quit(2)
		return
	while not current_scene: await process_frame
	world=current_scene.get_node("World") as World
	player=current_scene.get_node("Player") as Player
	var review:=current_scene.get_node("Review")
	origin=Vector2(review.stations[0].x,review.stations[0].z)
	remote=Vector2(review.stations[1].x,review.stations[1].z)
	if dynamic:
		tools.set_speed(0)
		world.set_dynamic_water_follow(false)
	var deadline:=Time.get_ticks_usec()+75000000
	var stable:=0
	while Time.get_ticks_usec()<deadline:
		await process_frame
		if not world.is_loaded() or not current_scene.can_process(): continue
		if dynamic and not world.get_dynamic_water_stats().ready: continue
		stable=stable+1 if world.get_pending_count()==0 else 0
		if stable>=30: break
	atlas=current_scene.get_map() as WorldMap
	tools.set_god(true)
	await process_frame
	await process_frame
	body_revision=world.get_dynamic_water_stats().body_water_revision
	report.viewport=root.get_visible_rect().size
	check(world.is_loaded() and atlas and world.has_dynamic_water()==dynamic and badge.is_visible_in_tree(),"开局状态异常")
	if dynamic:
		check(body_revision==0,"开局静态水版本异常")
		outside=find_macro()
		check(outside!=Vector2.ZERO,"没有宏观测点")
	else:
		key(KEY_F10)
		await process_frame
		report.notice=tools.get_notice()
		check(not tools.has_input_overlay() and not tools.is_hydro_view_open() and "--hydro1" in report.notice,
			"旧包没有拒绝 F10")
	if report.failures.is_empty() and stage_id!="flow": await check_map(dynamic)
	if report.failures.is_empty() and dynamic and stage_id!="map": await check_flow()
	report.revision_delta=world.get_dynamic_water_stats().body_water_revision-body_revision
	check(report.revision_delta==0,"水图触发静态水重建")
	if current_scene.is_map_open(): current_scene._set_map_open(false)
	tools.set_god(false)
	current_scene.queue_free()
	await process_frame
	await physics_frame
	await process_frame
	report.retired=not is_instance_valid(world)
	check(report.retired and not tools.has_input_overlay() and clock.day_seconds==2400 and not clock.is_external_pace(),"未安全退场")
	report.ok=report.failures.is_empty()
	var file:=FileAccess.open(output,FileAccess.WRITE)
	if file==null:
		quit(2)
		return
	file.store_string(JSON.stringify(report,"\t",true,true)+"\n")
	file.close()
	print("hydro view ",stage_id," ok=",report.ok," output=",output)
	quit(0 if report.ok else 1)
