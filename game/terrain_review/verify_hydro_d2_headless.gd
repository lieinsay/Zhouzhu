extends "res://terrain_review/verify_hydro_c2_headless.gd"
## 真实场景和 FileAccess 槽。三个进程分别写入、同刻读取、按物理时间离岛推进。
var stage_id := ""
var slot := ""
var atlas: WorldMap
var reference: Dictionary
var away := Vector2.ZERO
var upstream := Vector2.ZERO
var tail := Vector2.ZERO
var frames := 0
var deadline := 0
var static_revision := -1
var previous_cache := 0


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--d2-report="): output=arg.trim_prefix("--d2-report=")
		if arg.begins_with("--d2-stage="): stage_id=arg.trim_prefix("--d2-stage=")
		if arg.begins_with("--hydro-save="): slot=arg.trim_prefix("--hydro-save=")
	super._initialize()
	report.slice="D2"
	report.stage=stage_id
	report.map_depth_error=0.0
	report.map_samples=0
	report.max_clock_error=0.0
	report.migrations=[]
	report.timeline=[]
	deadline=Time.get_ticks_usec()+360000000


func active() -> Dictionary:
	var s:=world.get_dynamic_water_stats()
	check(s.get("error","").is_empty(),"求解失败 "+str(s.get("error","")))
	if not s.ready: return s
	var scale:=maxf(1.0,s.initial_m3+s.injected_m3+s.pumped_m3+s.rim_outflow_m3)
	var err:=maxf(s.residual_m3,absf(s.current_m3-s.loaded_initial_m3-s.hydro_supply_m3-s.artificial_in_m3+s.pumped_m3+s.rim_outflow_m3))
	report.max_relative=maxf(report.max_relative,err/scale)
	var diff:=absf(clock.get_seconds()-27000.0-s.sim_time_s)
	report.max_clock_error=maxf(report.max_clock_error,diff)
	check(diff<1.e-7 and err/scale<=1.e-8 and s.negative_depth_events==0 and s.negative_volume_events==0 and
		s.nan_inf_events==0 and s.clamped_volume_m3==0 and s.body_water_revision==body_revision and
		s.migration_error_m3<=1.e-12 and s.macro_coupled,"全岛水账或时钟不一致")
	check(fmod(s.west_m,32.0)==0 and fmod(s.north_m,32.0)==0,"窗口没有对齐宏观格")
	if atlas.visible and atlas.is_visible_in_tree():
		var stats:=atlas.get_dynamic_water_map_stats()
		if static_revision<0: static_revision=stats.body_map_revision
		check(stats.body_map_revision==static_revision and stats.static_cached_tiles>=previous_cache,"地图静态水缓存被清空")
		previous_cache=stats.static_cached_tiles
	return s


func settle(old: int = 0) -> Dictionary:
	var end:=Time.get_ticks_usec()+90000000
	while Time.get_ticks_usec()<end:
		await process_frame
		var s:=active()
		if not s.storage_error.is_empty():
			check(false,"存取失败 "+s.storage_error)
			return s
		if s.ready and s.window_id!=old and s.works_revision==world.get_dynamic_water_works().revision:
			await process_frame
			return active()
	check(false,"候选水情没有完成交接")
	return active()


func advance_time(seconds: float) -> Dictionary:
	var base:=active()
	var s:=base
	clock.set_target_rate(10.0)
	while s.sim_time_s-base.sim_time_s<seconds and Time.get_ticks_usec()<deadline and report.failures.is_empty():
		await process_frame
		frames+=1
		s=active()
	clock.set_target_rate(0.0)
	check(s.sim_time_s-base.sim_time_s>=seconds,"物理时间推进不足")
	report.timeline.append([s.sim_time_s,s.current_m3,s.artificial_in_m3,s.reflux_out_m3])
	return s


func location(p: Vector2) -> void:
	position_at(p)
	await process_frame
	await process_frame


func panel_mode() -> void:
	if atlas.is_visible_in_tree():
		current_scene._set_map_open(false)
		await process_frame
	if not tools.is_hydro_open():
		f9()
		await process_frame
	panel=tools.get_hydro_panel()
	check(panel and tools.is_hydro_open(),"F9 未打开")


func open_map() -> void:
	if tools.is_hydro_open(): f9()
	current_scene._set_map_open(true)
	atlas.look_at_world(origin.x,origin.y,1200)
	await process_frame
	await process_frame
	check(atlas.is_visible_in_tree(),"M 地图未打开")
	active()


func reading(pt: Vector2,scope: String) -> Dictionary:
	var q:=query(pt)
	var r:=atlas.get_water_reading(pt.x,pt.y)
	check(r.has("depth_m") and q.has("depth"),"测点没有水文数据")
	if not r.has("depth_m"): return q
	var delta:=absf(q.depth-r.depth_m)
	report.map_depth_error=maxf(report.map_depth_error,delta)
	report.map_samples+=1
	check(delta<=1.e-6 and q.bed==r.bed_m and q.wet==r.mapped and q.source_calendar_day==r.source_calendar_day and
		q.current_speed_m_s==r.current_speed_m_s and r.dynamic_scope==scope and q.dynamic_scope==scope and
		"床高" not in r.label and "流速" not in r.label and "历日" not in r.label and
		"窗内精细" not in r.label and "窗外宏观" not in r.label and
		(not q.wet or "水深" in r.label),"地图点查分歧 "+scope)
	return q


func check_move(before: Dictionary) -> Dictionary:
	var after:=await settle(before.window_id)
	var dv:=absf(after.current_m3-before.current_m3-(after.initial_m3-before.initial_m3))
	check(after.sim_time_s==before.sim_time_s and dv<=1.e-10*maxf(1,after.current_m3),"跟随切窗丢水或拨钟")
	report.migrations.append([before.window_id,after.window_id,after.west_m,after.north_m,dv])
	return after


func follow_probe() -> void:
	await panel_mode()
	await location(origin)
	var first:=active()
	check(first.follow_player and world.is_dynamic_water_follow(),"默认跟随关闭")
	for step in [20,45,-32]:
		await location(origin+Vector2(step,0))
		await create_timer(0.22).timeout
		check(active().window_id==first.window_id,"滞回圈内抖动")
	await location(origin+Vector2(144,0))
	var moved:=await check_move(first)
	check(absf(moved.west_m+256-origin.x-144)<=16,"未自动跟随")
	press("Follow")
	await location(origin-Vector2(160,0))
	await create_timer(0.35).timeout
	check(not active().follow_player and active().window_id==moved.window_id,"锁窗后仍然移动")
	press("Follow")
	var resumed:=await check_move(moved)
	check(resumed.follow_player and absf(resumed.west_m+256-origin.x+160)<=16,"解锁没有立即跟随")
	var ocean:=origin
	for d in range(512,65536,512):
		var p:=origin+Vector2(0,-d)
		if not is_finite(world.get_surface_height(p.x,p.y)):
			ocean=p
			break
	check(ocean!=origin,"没有找到岛外落点")
	player.global_position=world.to_global(Vector3(ocean.x,player.position.y,ocean.y))
	await create_timer(0.3).timeout
	check(active().window_id==resumed.window_id,"云海丢窗")
	report.cloud=[ocean.x,ocean.y]
	press("Follow")
	await location(origin)
	press("MoveWindow")
	var back:=await check_move(resumed)
	check(not back.follow_player and back.west_m==first.west_m and back.north_m==first.north_m,"手动移窗没有复位")
	print("D2 follow ",report.migrations," cloud=",report.cloud)


func checkpoint() -> Dictionary:
	var s:=active()
	var q:=reading(upstream,"fine")
	var c:=world.get_dynamic_water_cell(floori((upstream.x-s.west_m)/2),floori((upstream.y-s.north_m)/2))
	check(q.level==c.depth_m+c.bed_y and world.has_node("DynamicWater"),"3D 与实时水柱不一致")
	return {"stats":s,"works":world.get_dynamic_water_works(),"up":q,"tail":reading(tail,"fine"),
		"outside":reading(away,"macro"),"map":atlas.get_dynamic_water_map_stats(),
		"origin":[origin.x,origin.y],"direction":[direction.x,direction.y],"away":[away.x,away.y],
		"upstream":[upstream.x,upstream.y],"tail_point":[tail.x,tail.y]}


func map_settled() -> Dictionary:
	var end:=Time.get_ticks_usec()+30000000
	while Time.get_ticks_usec()<end:
		await process_frame
		var s:=active()
		var d:=atlas.get_dynamic_water_map_stats()
		if d.dynamic_revision==s.revision and d.skipped_static_tiles>0: return d
	check(false,"地图未覆盖旧静态水")
	return atlas.get_dynamic_water_map_stats()


func write_stage(review: Node) -> void:
	await follow_probe()
	if not report.failures.is_empty(): return
	player.set_look_yaw(atan2(-direction.x,-direction.y))
	player.reset_view_history()
	await process_frame
	check(atlas.get_dynamic_water_map_stats().refreshes==0,"未开地图已刷新动态层")
	await open_map()
	var natural:=await map_settled()
	var other: Dictionary=review.stations[1]
	report.remote=reading(Vector2(other.x,other.z),"natural")
	report.origin=reading(origin,"fine")
	report.map_initial=natural
	await panel_mode()
	press("Source2000")
	var start:=await settle()
	if not report.failures.is_empty(): return
	var source: Dictionary=world.get_dynamic_water_works().sources[0]
	direction=Vector2(cos(source.yaw_rad),sin(source.yaw_rad))
	var at:=Vector2(source.x,source.z)
	upstream=at+direction*10
	tail=at+direction*38
	await advance_time(3.0)
	check(atlas.get_dynamic_water_map_stats().refreshes==natural.refreshes,"合上地图仍在刷新")
	await open_map()
	var before:=atlas.get_dynamic_water_map_stats()
	var frame0:=frames
	var flooded:=await advance_time(26)
	var rate:=atlas.get_dynamic_water_map_stats()
	report.map_frames=frames-frame0
	report.map_updates=rate.refreshes-before.refreshes
	check(report.map_updates>0 and report.map_updates*3<report.map_frames,"动态水地图没有节流")
	var risen:=await map_settled()
	check(risen.wet_transitions>natural.wet_transitions and risen.fine_wet_cells>natural.fine_wet_cells,"涨水未扩张")
	report.map_flood=risen
	away=downstream(flooded)
	report.pulse=checkpoint()
	await panel_mode()
	check(panel.set_source_flow(source.id,240),"流量换档失败")
	await settle()
	# 让高流量射流通过近坝断面后，按相同的 240 m³/s 来流比较无坝与闭坝。
	var steady:=await advance_time(12)
	await open_map()
	await map_settled()
	var pre:=checkpoint()
	report.before_dam=pre
	await panel_mode()
	press("Height12")
	press("Length120")
	press("BuildDam")
	var built:=await settle()
	check(built.dam_count==1 and built.rebuilt_tiles>0 and built.current_m3==steady.current_m3,"筑坝库存改变或没有局部更新")
	await open_map()
	var first:=atlas.get_dynamic_water_map_stats()
	check(first.bed_version==built.bed_version and first.work_markers==0 and
		first.static_cached_tiles>=natural.static_cached_tiles and built.body_water_revision==0,"玩家地图叠层、静态缓存或床面版本异常")
	await advance_time(16)
	var closed:=await map_settled()
	report.map_closed=closed
	var saved:=checkpoint()
	report.saved=saved
	# JSON 的十进制显示位数不足以做 double 全等比较。另保留同一份观测值的二进制表示。
	report.exact_reference=Marshalls.raw_to_base64(var_to_bytes(saved))
	check(saved.up.level>pre.up.level and saved.tail.depth<pre.tail.depth and
		closed.dry_transitions>first.dry_transitions,"坝前未蓄水或地图未见坝后退干")
	print("D2 map frame/update ",report.map_frames,"/",report.map_updates," dry=",closed.dry_transitions,
		" up ",pre.up.level," -> ",saved.up.level," tail ",pre.tail.depth," -> ",saved.tail.depth)
	await panel_mode()
	press("SaveWater")
	var saved_stats:=active()
	check(saved_stats.storage_error.is_empty() and FileAccess.file_exists(slot),"保存失败 "+saved_stats.storage_error)
	report.file_bytes=FileAccess.get_file_as_bytes(slot).size()
	print("D2 save ",report.file_bytes," T1=",saved.stats.sim_time_s," macros=",saved.stats.macro_tiles_loaded)

func revisit() -> void:
	var past: Dictionary=bytes_to_var(Marshalls.base64_to_raw(reference.exact_reference))
	direction=Vector2(past.direction[0],past.direction[1])
	upstream=Vector2(past.upstream[0],past.upstream[1])
	tail=Vector2(past.tail_point[0],past.tail_point[1])
	away=Vector2(past.away[0],past.away[1])
	await location(origin)
	await open_map()
	await map_settled()
	var restored:=checkpoint()
	report.restored=restored
	var old: Dictionary=past.stats
	var now: Dictionary=restored.stats
	report.height_error=absf(restored.up.level-past.up.level)
	check(not now.follow_player and now.sim_time_s==old.sim_time_s and now.current_m3==old.current_m3 and
		now.works_revision==old.works_revision and now.bed_version==old.bed_version and now.dam_count==1 and now.source_count==1 and
		restored.works.sources[0].flow_m3s==past.works.sources[0].flow_m3s and
		restored.works.dams[0].crest_y_m==past.works.dams[0].crest_y_m and report.height_error<1.e-8 and
		absf(restored.outside.level-past.outside.level)<1.e-8,"跨进程同刻恢复不一致")
	print("D2 reload t=",now.sim_time_s," error=",report.height_error," current=",now.current_m3,
		" dt=",now.sim_time_s-old.sim_time_s," dV=",now.current_m3-old.current_m3,
		" crest=",restored.works.dams[0].crest_y_m-past.works.dams[0].crest_y_m)
	if not report.failures.is_empty(): return
	if stage_id=="read":
		var provider:=GroupProvider.new()
		check(provider.get_dynamic_water_path(world.get_node_id(),now.island).is_empty() and
			not provider.save_group_water(world),"空世界目录误存")
		provider.world_dir=slot.get_base_dir().path_join("isolated-world")
		var path:=provider.get_dynamic_water_path(world.get_node_id(),now.island)
		report.provider_path=path
		check(path.begins_with(provider.get_island_data_dir()+"/dynamic_water/") and path!=slot and
			provider.save_group_water(world) and FileAccess.file_exists(path),"GroupProvider 目录隔离失败")
		await panel_mode()
		press("Catchup60")
		var ahead:=await settle(now.window_id)
		check(absf(ahead.sim_time_s-now.sim_time_s-60)<1.e-8,"F9 +60 未按实算时间前进")
		# 让物理钟领先 provider 的独立存档，重访应自动补算至同一时刻。
		var accepted:=provider.restore_group_water(world)
		provider.free()
		check(accepted,"GroupProvider 未加载")
		if accepted:
			var reload:=await settle(ahead.window_id)
			report.provider_revisit=reload
			report.provider_error=absf(reload.current_m3-ahead.current_m3)
			check(absf(reload.catchup_s-60)<1.e-8 and absf(reload.sim_time_s-ahead.sim_time_s)<1.e-8 and
				report.provider_error<1.e-7,"GroupProvider 未按世界时钟自动补算")
		await panel_mode()
		var win: int=active().window_id
		press("LoadWater")
		var loaded:=await settle(win)
		check(loaded.sim_time_s==now.sim_time_s,"F9 读档时刻错误")
		# 故障注入只改验证进程刚刚创建的 provider 副本，保留原始槽位。
		var corrupt:=FileAccess.get_file_as_bytes(path)
		corrupt[corrupt.size()-1]^=1
		var temp:=FileAccess.open(path,FileAccess.WRITE)
		temp.store_buffer(corrupt)
		temp.close()
		var rejected:=not world.load_dynamic_water_file(path)
		var unchanged:=active()
		report.corrupt_rejected=rejected and unchanged.current_m3==loaded.current_m3 and unchanged.revision==loaded.revision
		check(report.corrupt_rejected and "CRC" in unchanged.storage_error,"坏档污染已验收帧")
		world.set_dynamic_water_slot(path)
		press("ClearSave")
		check(not FileAccess.file_exists(path) and FileAccess.file_exists(slot) and active().current_m3==now.current_m3,
			"清除副本影响原槽或当前水账")
		return
	# 沿下游半平面做三条横断线，在续算之前选出各断面的最深湿点。
	var sections: Array[Dictionary]=[]
	for distance in [320,384,448]:
		var best: Dictionary={}
		for i in range(-640,641,2):
			var pt:=origin+Vector2(i,signf(direction.y)*distance)
			var q:=query(pt)
			if q.get("dynamic_scope","")=="macro" and q.wet and q.level<restored.outside.level and q.depth>best.get("depth",0):
				best={"x":pt.x,"z":pt.y,"depth":q.depth,"level":q.level}
		if not best.is_empty(): sections.append(best)
	await panel_mode()
	var window: int=active().window_id
	check(world.catchup_dynamic_water(120.0),"无法启动纯宏观续算")
	if not report.failures.is_empty(): return
	var resumed:=await settle(window)
	check(resumed.catchup_s==120 and absf(resumed.sim_time_s-now.sim_time_s-120)<1.e-8,"宏观补算时长不符")
	if not report.failures.is_empty(): return
	await open_map()
	await map_settled()
	var end:=checkpoint()
	report.after=end
	var delta: float=end.stats.artificial_in_m3-now.artificial_in_m3
	var cross: float=end.outside.level-restored.outside.level
	var dam: Dictionary=end.works.dams[0]
	var blocked:=query(Vector2(dam.x,dam.z))
	report.dam=blocked
	report.artificial_delta=delta
	report.downstream_delta=cross
	for q in sections:
		var r:=reading(Vector2(q.x,q.z),"macro")
		q.end_level=r.level
		q.delta=r.level-q.level
	report.sections=sections
	check(sections.any(func(q: Dictionary) -> bool: return q.delta>0.01),"下游断面未见洪峰传播")
	print("D2 downstream sections ",sections)
	print("D2 catchup t=",end.stats.sim_time_s," input=",delta," up=",end.up.level,
		" down=",end.tail.level," macro_delta=",cross," crest=",blocked.bed)
	check(absf(delta-120*end.works.sources[0].flow_m3s)<1.e-7 and end.stats.hydro_supply_m3>now.hydro_supply_m3 and
		end.stats.dam_count==1 and absf(blocked.bed-dam.crest_y_m)<1.e-6 and end.up.depth>0.08 and
		end.up.level>end.tail.level and absf(cross)>0.01,"离岛期间供水、挡水或窗外洪峰续算失败")


func run() -> void:
	if output.is_empty() or DisplayServer.get_name()!="headless" or not stage_id in ["write","read","away","phase6"]:
		quit(2)
		return
	if stage_id in ["read","away"]:
		reference=JSON.parse_string(FileAccess.get_file_as_string(output.get_base_dir().path_join("write.json")))
	clock=root.get_node("GameClock") as WorldClock
	tools=root.get_node("DeveloperTools") as DevTools
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn")!=OK:
		quit(2)
		return
	while not current_scene:
		await process_frame
	world=current_scene.get_node("World") as World
	player=current_scene.get_node("Player") as Player
	var review:=current_scene.get_node("Review")
	probe=review.stations[0]
	origin=Vector2(probe.x,probe.z)
	opening=clock.get_calendar_day()
	var dynamic:=stage_id!="phase6"
	if dynamic: clock.set_target_rate(0)
	var end:=Time.get_ticks_usec()+90000000
	while Time.get_ticks_usec()<end:
		await process_frame
		if not world.is_loaded() or not current_scene.can_process(): continue
		var s:=world.get_dynamic_water_stats()
		if not s.get("storage_error","").is_empty() or not s.get("error","").is_empty():
			check(false,"读取异常 "+str(s))
			break
		if not dynamic or s.ready: break
	atlas=current_scene.get_map() as WorldMap
	body_revision=world.get_dynamic_water_stats().body_water_revision
	check(is_instance_valid(atlas) and world.is_loaded() and clock.is_external_pace()==dynamic and
		(not dynamic or world.get_dynamic_water_stats().ready),"样板加载失败")
	if report.failures.is_empty():
		if not dynamic:
			current_scene._set_map_open(true)
			await process_frame
			await process_frame
			var q:=query(origin)
			var mapped:=atlas.get_water_reading(origin.x,origin.y)
			report.legacy=atlas.get_dynamic_water_map_stats()
			check(not q.get("dynamic_water",false) and absf(mapped.depth_m-q.depth)<1.e-6 and
				report.legacy.refreshes==0 and clock.day_seconds==2400,"旧地图受影响")
		else:
			tools.set_god(true)
			if stage_id=="write":
				check(opening==85.3125 and active().sim_time_s==0.0,"新存档开局错误")
				var initial:=query(origin)
				direction=Vector2(initial.current_x_m_s,initial.current_z_m_s).normalized()
				await write_stage(review)
			else:
				await revisit()
			report.last=active()
	if tools.is_hydro_open(): tools.set_hydro_open(false)
	if atlas and atlas.is_visible_in_tree(): current_scene._set_map_open(false)
	tools.set_god(false)
	current_scene.queue_free()
	await process_frame
	await process_frame
	report.retired=not is_instance_valid(world)
	report.day_seconds=clock.day_seconds
	check(report.retired and clock.day_seconds==2400 and not clock.is_external_pace(),"退场异常")
	report.ok=report.failures.is_empty()
	var file:=FileAccess.open(output,FileAccess.WRITE)
	file.store_string(JSON.stringify(report,"\t",true,true)+"\n")
	file.close()
	print("D2 ",stage_id," ok=",report.ok," output=",output)
	quit(0 if report.ok else 1)
