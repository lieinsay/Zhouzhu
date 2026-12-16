extends "res://terrain_review/verify_hydro_b3_headless.gd"
## 使用 B3 实际挂树网格和验收帧点查。冷建表期间只轮询，不在主线程推进数值步。
var first_point: Vector2
var bay: Vector2
var outlet := Vector2(25960,-21040)
var sample := Vector2.ZERO


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--15a-report="):
			output=arg.trim_prefix("--15a-report=")
	super._initialize()
	root.size=Vector2i(1280,720)
	report.slice="1.5A"
	report.mode="hydro1"
	report.version=Engine.get_version_info().string
	report.renderer=DisplayServer.get_name()
	report.visits=[]
	report.jumps=[]


func reading(where: Vector2) -> Dictionary:
	var q:=world.get_river_at(where.x,where.y)
	check(q.get("dynamic_scope","")=="fine","测点未落入精细区")
	return q


func verify_mesh() -> Dictionary:
	var s:=inspect_frame()
	check(s.steady_cache_enabled and s.steady_cache_bytes<=s.steady_cache_budget_bytes and
		s.body_water_revision==body_revision and s.steady_max_residual<=1.e-8,"缓存、静态水版本或参考态水账异常")
	var node:=world.get_node_or_null("DynamicWater") as MeshInstance3D
	if node: verify_vertices(node,s)
	return s


func visit(label: String,at: Vector2,initial: bool=false) -> Dictionary:
	var start:=Time.get_ticks_usec()
	var previous:=start
	var frames:=0
	var gap:=0.0
	var building:=0
	var id: int=world.get_dynamic_water_stats().requested_window
	if not initial:
		check(world.set_dynamic_water_center(at.x,at.y),"无法切站 "+label)
		id=world.get_dynamic_water_stats().requested_window
	var s: Dictionary={}
	while Time.get_ticks_usec()-start<600000000:
		await process_frame
		frames+=1
		var now:=Time.get_ticks_usec()
		gap=maxf(gap,(now-previous)*0.001)
		previous=now
		s=world.get_dynamic_water_stats()
		if s.steady_building: building+=1
		if not s.get("error","").is_empty():
			check(false,"冷构建失败 "+s.error)
			return {}
		if s.ready and s.window_id==id: break
	if not s.get("ready",false):
		check(false,"切站超时 "+label)
		return {}
	var wall_ms: float=(Time.get_ticks_usec()-start)*0.001
	s=verify_mesh()
	var q:=reading(at)
	report.visits.append({"station":label,"x":at.x,"z":at.y,"wall_ms":wall_ms,"frames":frames,
		"building_frames":building,"longest_frame_ms":gap,"stats":s,"query":q})
	print("15A ",label," ready_ms=",wall_ms," cold=",s.steady_last_build_ms," hit=",s.steady_last_hit,
		" hit_ms=",s.steady_last_hit_ms," bytes=",s.steady_cache_bytes," converged=",s.steady_converged,
		" sleeping=",s.steady_dormant_tiles," drift=",s.steady_max_drift_m_s)
	check(s.sim_time_s==0.0 and s.steady_reference and s.steady_steps>0 and s.steady_cache_entries>0 and
		s.steady_converged==(s.steady_dormant_tiles>0),"参考态拨钟或未达标就休眠")
	check(s.steady_last_hit or (building>0 and frames>2),"冷建表没有异步响应帧")
	return s


func delta(label: String,a: Dictionary,b: Dictionary,first: Dictionary,second: Dictionary) -> void:
	var diff := {"event":label,"H":absf(a.level-b.level),"h":absf(a.depth-b.depth),
		"vx":absf(a.current_x_m_s-b.current_x_m_s),"vz":absf(a.current_z_m_s-b.current_z_m_s),
		"inventory":absf(first.current_m3-second.current_m3),"fine":absf(first.fine_current_m3-second.fine_current_m3)}
	report.jumps.append(diff)
	for field in ["H","h","vx","vz","inventory","fine"]:
		check(diff[field]<=1.e-12,label+" 唤醒跳变 "+field)


func wait_change(previous: Dictionary) -> Dictionary:
	var start:=Time.get_ticks_usec()
	while Time.get_ticks_usec()-start<90000000:
		await process_frame
		var s:=world.get_dynamic_water_stats()
		if s.ready and s.revision>previous.revision and s.works_revision==world.get_dynamic_water_works().revision:
			return verify_mesh()
		if not s.get("error","").is_empty() or not s.storage_error.is_empty(): break
	check(false,"未收到接受帧")
	return world.get_dynamic_water_stats()


func verify_wake(s: Dictionary) -> void:
	sample=bay
	for j in range(-32,33,4):
		for i in range(-32,33,4):
			var p:=bay+Vector2(i,j)
			if reading(p).depth>0.5:
				sample=p
				break
		if sample!=bay: break
	check(reading(sample).depth>0.08,"湖湾无湿格")
	var q0:=reading(sample)
	for i in 60:
		await process_frame
	var idle:=world.get_dynamic_water_stats()
	check(s.steady_dormant_tiles>0 and idle.revision==s.revision and idle.coupled_steps==0 and
		idle.steps==0 and idle.current_m3==s.current_m3,"休眠有空转或库存改变")
	report.idle_frames=60
	check(world.wake_dynamic_water(),"显式唤醒被拒绝")
	var awake:=await wait_change(idle)
	delta("explicit",q0,reading(sample),idle,awake)
	check(awake.steady_dormant_tiles==0 and awake.steady_wake_count==idle.steady_wake_count+1,"未显式唤醒")
	await visit("outlet_revisit",outlet)
	var hot:=await visit("bay_revisit",bay)
	if not report.failures.is_empty(): return
	check(hot.steady_last_hit and hot.steady_dormant_tiles==1,"湖湾热命中后未休眠")
	var before:=reading(sample)
	var source:=world.add_dynamic_water_source({"x":sample.x,"z":sample.y,"yaw_rad":0.0,"length_m":12.0,
		"width_m":16.0,"flow_m3s":240.0,"speed_m_s":5.0,"ramp_s":0.5})
	check(source>0,"放置人工源失败")
	var active:=await wait_change(hot)
	delta("source",before,reading(sample),hot,active)
	check(not active.steady_reference and active.steady_dormant_tiles==0 and
		active.steady_wake_count==hot.steady_wake_count+1 and active.sim_time_s==0.0,"编辑没有原地唤醒")
	clock.set_target_rate(10)
	var end:=Time.get_ticks_usec()+90000000
	while last_sim<3 and Time.get_ticks_usec()<end and report.failures.is_empty():
		await process_frame
		inspect_frame()
	clock.set_target_rate(0)
	var after:=verify_mesh()
	var wave:=reading(sample)
	report.source_rise=wave.depth-before.depth
	report.active=after
	check(report.source_rise>0 and after.artificial_in_m3>0 and after.hydro_supply_m3>active.hydro_supply_m3 and
		after.steady_dormant_tiles==0,"唤醒后水柱没有响应")
	check(world.clear_dynamic_water_works(),"撤源失败")
	var cleared:=await wait_change(after)
	check(world.set_dynamic_water_center(first_point.x,first_point.y),"撤源后切站失败")
	var moved:=await wait_change(cleared)
	check(world.set_dynamic_water_center(bay.x,bay.y),"受干预湖湾重访失败")
	var back:=await wait_change(moved)
	check(back.steady_cache_hits==hot.steady_cache_hits and not back.steady_reference and
		back.artificial_in_m3==after.artificial_in_m3 and back.sim_time_s==after.sim_time_s and
		absf(back.current_m3-after.current_m3-(back.initial_m3-after.initial_m3))<1.e-6,"受干预库存被缓存回滚")
	report.returned=back
	var path:=output+".zhws"
	check(world.save_dynamic_water_file(path) and world.load_dynamic_water_file(path),"D2 存读失败")
	var loaded:=await wait_change(back)
	check(not loaded.steady_reference and loaded.steady_dormant_tiles==0 and loaded.steady_cache_hits==0 and
		loaded.sim_time_s==back.sim_time_s and loaded.current_m3==back.current_m3 and
		loaded.artificial_in_m3==back.artificial_in_m3,"读档命中天然参考或改变库存")
	report.restored=loaded
	print("15A wake ",report.jumps," rise=",report.source_rise," retained=",loaded.current_m3)


func run() -> void:
	if output.is_empty() or not OS.get_cmdline_user_args().has("--hydro1") or DisplayServer.get_name()!="headless":
		quit(2)
		return
	clock=root.get_node("GameClock") as WorldClock
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn")!=OK:
		quit(2)
		return
	while not current_scene: await process_frame
	clock.set_target_rate(0)
	world=current_scene.get_node("World") as World
	var review:=current_scene.get_node("Review")
	first_point=Vector2(review.stations[0].x,review.stations[0].z)
	bay=Vector2(review.stations[1].x,review.stations[1].z)
	world.set_dynamic_water_steady_cache(true)
	world.set_dynamic_water_follow(false)
	var end:=Time.get_ticks_usec()+90000000
	while Time.get_ticks_usec()<end and not world.has_dynamic_water(): await process_frame
	body_revision=world.get_dynamic_water_stats().body_water_revision
	check(body_revision==0 and clock.get_calendar_day()==85.3125,"开局水情或时钟错误")
	var first:=await visit("first",first_point,true)
	if report.failures.is_empty(): await visit("outlet",outlet)
	if report.failures.is_empty():
		var back:=await visit("first_revisit",first_point)
		if report.failures.is_empty():
			check(back.steady_cache_hits>first.steady_cache_hits and back.steady_last_hit,"首站没有热命中")
			delta("revisit",report.visits[0].query,reading(first_point),first,back)
	if report.failures.is_empty():
		var lake:=await visit("bay",bay)
		if report.failures.is_empty(): await verify_wake(lake)
	report.static_revision_delta=world.get_dynamic_water_stats().body_water_revision-body_revision
	current_scene.queue_free()
	await process_frame
	await process_frame
	report.retired=not is_instance_valid(world)
	report.restored_day_seconds=clock.day_seconds
	check(report.retired and clock.day_seconds==2400 and not clock.is_external_pace(),"退场未复原")
	write_report()
