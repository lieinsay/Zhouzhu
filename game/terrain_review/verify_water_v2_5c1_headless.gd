extends "res://terrain_review/verify_water_v2_5b_patrol_headless.gd"
## 样板岛真实编辑、跟飞、四时钟与离岛追算，沿用 5B 测站与场景退出流程。


func read_water() -> Dictionary:
	var s := world.get_dynamic_water_stats()
	if not s.get("error", "").is_empty():
		check(false, s.error)
		failed = true
	if s.get("ready", false):
		var r := absf(s.residual_m3) / maxf(1., s.initial_m3+s.injected_m3+s.conduit_initial_m3)
		r = maxf(r, s.relative_mass)
		report.relative_mass = maxf(report.relative_mass, r)
		report.max_debt_s = maxf(report.max_debt_s, s.time_debt_s)
		report.render_errors = s.render_failures
		report.rejections = s.trial_rejections
		check(r < 1.e-12 and not s.physics_failed and s.negative_volume_events == 0 and
			s.nan_inf_events == 0 and s.clamped_volume_m3 == 0., "全域守恒或正性")
		check(s.accepted_time_s <= s.requested_time_s + 1.e-8 and s.accepted_time_s <= s.solved_time_s + 1.e-8 and
			s.displayed_time_s <= s.accepted_time_s + 1.e-8, "四钟次序")
		check(s.actual_rate <= 1.02*s.target_rate+1.e-10, "主线程接受倍率过冲")
		if s.target_rate in [10.,100.]:
			var key := str(int(s.target_rate))
			report.peaks[key] = maxf(report.peaks[key], s.actual_rate)
	return s


func record(label: String) -> void:
	var s := read_water()
	var row := {"label": label}
	for k in ["sim_time_s","requested_time_s","solved_time_s","displayed_time_s","time_debt_s","current_m3",
			"relative_mass","total_stock_m3","surface_m3","conduit_current_m3","soil_m3","snow_m3",
			"vertical_m3","initial_plug_m3","flight_m3","shaft_flow_m3s","drain_shaft_count","water_fold_state",
			"fold_jumps","fold_guarded_zones","guard_events","guard_crossings_s","hydro_column_rain_m3","hydro_column_supply_m3",
			"edited_hydro_cells","residual_m3","artificial_in_m3","render_failures","trial_rejections","render_error",
			"west_m","north_m","steps","window_id","solve_rate","recovery_wall_s","snapshot_time_s"]:
		row[k] = s.get(k)
	report.events.append(row)
	print("5C1 ", label, " t=",s.sim_time_s," q=",s.shaft_flow_m3s," fold=",s.water_fold_state,
		" debt=",s.time_debt_s," residual=",report.relative_mass)
	save()


func advance_for(seconds: float, rate: float, label: String) -> void:
	if failed:
		return
	var before := read_water()
	var start := Time.get_ticks_usec()
	var frames := 0
	clock.set_target_rate(rate)
	var s := read_water()
	while not failed and s.sim_time_s < before.sim_time_s+seconds and Time.get_ticks_usec()-start<120000000:
		await process_frame
		frames += 1
		s = read_water()
	var wall := (Time.get_ticks_usec()-start)*1.e-6
	clock.set_target_rate(0.)
	check(s.sim_time_s >= before.sim_time_s+seconds, label+" 停钟")
	report.transient.append({"label":label,"frames":frames,"wall":wall,"fps":frames/wall,"target":rate,
		"rate":(s.sim_time_s-before.sim_time_s)/wall})
	record(label)


func position_at(pos: Vector2) -> void:
	player.velocity = Vector3.ZERO
	player.global_position = world.to_global(Vector3(pos.x,1900.,pos.y))
	player.reset_view_history()


func move_to(pos: Vector2, follow: bool) -> void:
	if failed:
		return
	clock.set_target_rate(0.)
	position_at(pos)
	if not follow:
		check(world.set_dynamic_water_center(pos.x,pos.y),"切窗请求")
	var end := Time.get_ticks_msec()+60000
	while not failed and Time.get_ticks_msec()<end:
		await process_frame
		var s := read_water()
		if s.ready and pos.distance_to(Vector2(s.west_m+256.,s.north_m+256.))<=96.:
			return
	check(false,"跟随移窗超时 "+str(pos))
	failed = true


func measure(rate: float) -> void:
	if failed:
		return
	clock.set_target_rate(rate)
	var good := 0
	var start := Time.get_ticks_usec()
	while good < 60 and Time.get_ticks_usec()-start < 30000000 and not failed:
		await process_frame
		var s := read_water()
		good = good+1 if s.ready and s.actual_rate>=rate*.95 and s.water_fold_state==1 else 0
	check(good>=60,"稳态预热 "+str(rate))
	var before := read_water()
	start=Time.get_ticks_usec()
	var t0 := clock.get_seconds()
	var frames := 0
	var high := 0.
	var low := INF
	var debt := 0.
	var q_min := INF
	var sum := 0.
	while Time.get_ticks_usec()-start<4000000 and not failed:
		await process_frame
		var s := read_water()
		frames+=1
		sum+=s.actual_rate
		high=maxf(high,s.actual_rate)
		low=minf(low,s.actual_rate)
		debt=maxf(debt,s.time_debt_s)
		q_min=minf(q_min,s.shaft_flow_m3s)
		check(s.ready and s.water_fold_state==1 and s.drain_shaft_count==1 and
			s.fine_substeps_last_step==0,"开放底孔稳态失锁")
	var wall := (Time.get_ticks_usec()-start)*1.e-6
	var speed := (clock.get_seconds()-t0)/wall
	var after := read_water()
	var row := {"target":rate,"wall":wall,"frames":frames,"fps":frames/wall,"actual":speed,
		"accepted":(after.sim_time_s-before.sim_time_s)/wall,"mean":sum/maxi(1,frames),
		"peak":high,"low":low,"min_flow_m3s":q_min,"max_debt_s":debt}
	print("5C1 C01 ",row)
	report.rates.append(row)
	check(speed>=rate*.95 and speed<=rate*1.005 and high<=rate*1.02 and roundi(frames/wall)>=60 and
		q_min>0. and after.fold_jumps>before.fold_jumps,"带洞持续倍率 "+str(rate))
	save()


func resume_water(previous: int) -> Dictionary:
	var deadline := Time.get_ticks_msec()+120000
	while not failed and Time.get_ticks_msec()<deadline:
		await process_frame
		var s := read_water()
		if not s.storage_busy:
			if not s.storage_error.is_empty():
				check(false,s.storage_error)
				break
			if s.ready and s.window_id!=previous:
				return s
	check(false,"离岛追算或读档失败")
	failed=true
	return read_water()


func archive() -> void:
	var slot := output.get_base_dir().path_join("C08.zhws")
	var old := read_water()
	check(old.drain_shaft_count==1 and old.edited_hydro_cells>0 and world.save_dynamic_water_file(slot),"C08 保存")
	for dt in [60.,86400.,336.*86400.]:
		var before := read_water()
		var start := Time.get_ticks_usec()
		print("C08 request ",dt," from ",before.sim_time_s)
		if not world.catchup_dynamic_water(dt):
			check(false, "C08 追算受理 "+read_water().storage_error)
			break
		var after := await resume_water(before.window_id)
		if failed:
			return
		var ms := (Time.get_ticks_usec()-start)*.001
		var row := {"seconds":dt,"end_to_end_ms":ms,"kernel_ms":after.graph_catchup_ms,
			"jumps":after.catchup_jumps,"residual_m3":after.residual_m3}
		print("5C1 C08 ",row)
		report.catchup.append(row)
		check(absf(after.sim_time_s-before.sim_time_s-dt)<1.e-7 and after.graph_catchup_ms<1000. and
			after.drain_shaft_count==1,"C08 追算时间或孔口")
		save()
	var id: int=read_water().window_id
	if world.load_dynamic_water_file(slot):
		var loaded := await resume_water(id)
		report.reload={"before":[old.current_m3,old.sim_time_s,old.shaft_flow_m3s],
			"after":[loaded.current_m3,loaded.sim_time_s,loaded.shaft_flow_m3s]}
		check(loaded.current_m3==old.current_m3 and loaded.sim_time_s==old.sim_time_s and
			loaded.shaft_flow_m3s==old.shaft_flow_m3s,"C08 回访状态")
	else:
		check(false, "C08 读档 "+read_water().storage_error)
	record("C08")


func deep() -> void:
	await move_to(LAKE,false)
	if failed:
		return
	var x := LAKE.x
	var z := LAKE.y
	check(world.macro_punch(x-16,z-16,x+16,z+16),"C11 开孔")
	await advance_for(.1,1.,"C11_plug")
	var plug := read_water()
	check(plug.initial_plug_m3>0. and world.macro_clear_all(),"C11 柱塞期间封孔")
	var closed := read_water()
	check(closed.vertical_m3==0. and absf(plug.current_m3-closed.current_m3)<1.e-6,"C11 封孔守恒")
	check(world.macro_punch(x-16,z-16,x+16,z+16),"C11 重开")
	await advance_for(1.,1.,"C01_initial")
	var start := Time.get_ticks_usec()
	var t0: float=read_water().sim_time_s
	var frames := 0
	clock.set_target_rate(10.)
	var s := read_water()
	var last := start
	while not failed and s.water_fold_state!=1 and Time.get_ticks_usec()-start<150000000:
		await process_frame
		frames+=1
		s=read_water()
		if Time.get_ticks_usec()-last>5000000:
			record("C01_transient")
			last=Time.get_ticks_usec()
	var wall := (Time.get_ticks_usec()-start)*1.e-6
	report.transient.append({"label":"C01_fold","seconds":s.sim_time_s-t0,"wall":wall,"frames":frames,
		"fps":frames/wall,"rate":(s.sim_time_s-t0)/wall})
	check(s.water_fold_state==1 and s.shaft_flow_m3s>0. and s.initial_plug_m3==0.,"C01 自动回折")
	record("C01_folded")
	await measure(10.)
	await measure(100.)
	clock.set_target_rate(0.)
	if failed:
		return
	await archive()
	check(world.macro_clear_all(),"C08 清场")


func shallow() -> void:
	await move_to(SHALLOW,false)
	if failed:
		return
	var x := SHALLOW.x
	var z := SHALLOW.y
	var initial := read_water()
	check(world.macro_punch(x-8,z-8,x+8,z+8),"C02 开孔")
	await advance_for(1.,1.,"C02_open")
	var open := read_water()
	check(open.shaft_flow_m3s>0. and open.surface_m3<initial.surface_m3,"C02 浅湖退水")
	check(world.macro_clear_all(),"C02 恢复支撑")
	await advance_for(.5,1.,"C02_recovery")
	check(read_water().drain_shaft_count==0 and world.get_river_at(x,z).depth>0.,"C02 回水")


func controls() -> void:
	await move_to(RIVER,false)
	if failed:
		return
	var x := RIVER.x
	var z := RIVER.y
	var h: float=world.get_river_at(x,z).level
	var s := read_water()
	var id := world.add_dynamic_water_dam({"x":x,"z":z,"yaw_rad":0.,"length_m":80.,"thickness_m":4.,
		"crest_y_m":h+6.,"gate_open":0.,"gate_width_m":12.,"gate_sill_y_m":h-2.})
	check(id>0,"C05 筑坝")
	s=await applied(s.revision)
	var src := world.add_dynamic_water_source({"x":x,"z":z+12.,"length_m":8.,"width_m":8.,"yaw_rad":0.,
		"flow_m3s":60.,"speed_m_s":1.,"ramp_s":.25})
	check(src>0,"C05 注水")
	s=await applied(s.revision)
	await advance_for(.5,1.,"C05_dam")
	s=read_water()
	check(s.artificial_in_m3>0. and world.update_dynamic_water_dam(id,{"gate_open":.5}),"C05 半开闸")
	s=await applied(s.revision)
	check(world.macro_cut_top(x-3,z-36,x+3,z-6,h-3.),"C05 下游挖沟")
	await advance_for(.5,10.,"C05_half")
	s=read_water()
	check(world.remove_dynamic_water_dam(id),"C05 撤坝")
	s=await applied(s.revision)
	check(world.remove_dynamic_water_source(src),"C05 停源")
	s=await applied(s.revision)
	var rain: float=s.hydro_column_rain_m3
	var supply: float=s.hydro_column_supply_m3
	for step in [1,2,1,0]:
		await move_to(RIVER+Vector2(512.*step,0.),true)
		if failed:
			return
		for rate in [1.,10.,100.]:
			await advance_for(.2,rate,"C06_%d_%d"%[step,int(rate)])
			var frozen: float=read_water().sim_time_s
			await process_frame
			check(frozen==read_water().sim_time_s,"C07 暂停漂移")
	check(world.macro_cut_bowl(x+12,z+10,8.,2.),"C07 回访继续改地")
	await advance_for(.25,1.,"C07_return")
	s=read_water()
	check(s.edited_hydro_cells>0 and s.hydro_column_rain_m3>rain and s.hydro_column_supply_m3>supply,
		"C07 非零改地降雨产流")
	check(world._inject_water_failure_for_test(true,true),"C12 注入异常")
	await advance_for(.5,10.,"C12_retry")
	var recovered := read_water()
	check(recovered.render_failures>s.render_failures and recovered.trial_rejections>s.trial_rejections and
		recovered.sim_time_s>s.sim_time_s and not recovered.physics_failed,"C12 渲染异常或试算拒绝阻塞物理钟")


func run() -> void:
	report={"failures":[],"steps":[],"events":[],"rates":[],"peaks":{"10":0.,"100":0.},"catchup":[],
		"relative_mass":0.,"max_debt_s":0.,"transient":[],"flight_peak":0}
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn")!=OK:
		quit(2)
		return
	while not current_scene:
		await process_frame
	world=current_scene.get_node("World") as World
	player=current_scene.get_node("Player") as Player
	clock=root.get_node("GameClock") as WorldClock
	clock.set_target_rate(0.)
	var deadline := Time.get_ticks_msec()+90000
	while Time.get_ticks_msec()<deadline:
		await process_frame
		if world.is_loaded() and world.get_dynamic_water_stats().get("ready",false):
			break
	if world.get_dynamic_water_stats().get("ready",false):
		player.set_god_mode(true)
		world.set_dynamic_water_follow(true)
		await deep()
		if not failed:
			await shallow()
		if not failed:
			await controls()
	else:
		check(false,"实岛加载超时")
	clock.set_target_rate(0.)
	var quiet:=0
	deadline=Time.get_ticks_msec()+30000
	while quiet<5 and Time.get_ticks_msec()<deadline:
		await physics_frame
		await process_frame
		quiet=quiet+1 if world.get_pending_count()==0 else 0
	current_scene.queue_free()
	await process_frame
	await physics_frame
	await process_frame
	check(not is_instance_valid(world),"场景未释放")
	report.ok=report.failures.is_empty()
	save()
	print("5C1 complete ",report.ok," failures=",report.failures)
	quit(0 if report.ok else 1)
