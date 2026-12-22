extends "res://terrain_review/verify_water_v2_5c1_headless.gd"
## 读取实际接受帧。开孔测点在湖泊回水区，向南（-Z）为正，负号表示下游回水。

const CUT := Vector2(23390., -34580.)
const COAST := Vector2(45241.8, -17285.8)


func cell(s: Dictionary, p: Vector2) -> Dictionary:
	return world.get_dynamic_water_cell(floori((p.x-s.west_m)*.5),floori((p.y-s.north_m)*.5))


func section(s: Dictionary, z: float) -> float:
	var total := 0.
	var j := roundi((z-s.north_m)*.5)-1
	var start := roundi((CUT.x-64.-s.west_m)*.5)
	var row: Dictionary=world.get_dynamic_water_cell(-1,j)
	if not row.has("south_row_m3s"):
		check(false,"缺少接受帧细面流量")
		return 0.
	var flux: PackedFloat64Array=row.south_row_m3s
	if start<0 or start+80>flux.size():
		check(false,"实测断面越过整窗")
		return 0.
	for i in range(start,start+80):
		total-=flux[i]
	return total


func survey() -> void:
	await move_to(Vector2(24174.,-34526.),false)
	if failed:
		return
	var s := read_water()
	for pos in [Vector2(24179.34,-34531.95),Vector2(24174.03,-34525.88),Vector2(24168.23,-34520.38)]:
		var c := cell(s,pos)
		report.depths_30.append(c.depth_m)
		check(c.land and c.depth_m>0., "30 河段 508 至 510 站应有水")
	record("reach30")


func live() -> void:
	await move_to(CUT,false)
	if failed:
		return
	check(world.macro_punch(CUT.x-8.,CUT.y-8.,CUT.x+8.,CUT.y+8.),"河侧开孔")
	var s := read_water()
	var id: int=s.window_id
	var t0: float=s.sim_time_s
	var last: float=t0
	var start := Time.get_ticks_usec()
	var frames := 0
	var inlet := 0.
	var outlet := 0.
	var drained := 0.
	var previous := 0.
	var jump := 0.
	clock.set_target_rate(1.)
	while not failed and last<t0+40. and Time.get_ticks_usec()-start<180000000:
		var here := world.to_local(player.global_position)
		if Vector2(here.x,here.z).distance_to(CUT)>1.:
			position_at(CUT)
		await process_frame
		frames+=1
		s=read_water()
		if not s.ready or s.sim_time_s<=last:
			continue
		check(s.window_id==id,"40 秒期间观察窗不离开孔口")
		var dt: float=s.sim_time_s-last
		last=s.sim_time_s
		var a := section(s,CUT.y+48.)
		var b := section(s,CUT.y+16.)
		var c := section(s,CUT.y-32.)
		var q: float=s.shaft_flow_m3s
		report.series.append([last-t0,a,b,q,c,s.relative_mass,s.physics_solve_ms,s.water_render_ms])
		drained+=dt*q
		if last-t0>20.:
			inlet+=a*dt
			outlet+=c*dt
			jump=maxf(jump,absf(q-previous))
		previous=q
	clock.set_target_rate(0.)
	var wall := (Time.get_ticks_usec()-start)*1.e-6
	report.live={"seconds":last-t0,"wall":wall,"fps":frames/wall,"drained_m3":drained,
		"upstream_m3":inlet,"downstream_m3":outlet,"max_late_jump":jump}
	check(last>=t0+40. and drained>0. and inlet>0. and outlet<inlet and jump<1.,"40 秒连续汇流")
	record("live")


func coast() -> void:
	await move_to(COAST,false)
	if failed:
		return
	var p := COAST
	var before := read_water()
	check(world.macro_punch(p.x-8.,p.y-8.,p.x+8.,p.y+8.),"东岸接岸孔")
	var s := read_water()
	report.coast={"shafts_added":s.drain_shaft_count-before.drain_shaft_count,
		"stocks":s.vertical_stock_count,"orphans":s.orphan_vertical_stocks,"plug":s.initial_plug_m3}
	check(report.coast.shafts_added==1 and s.initial_plug_m3>0. and s.orphan_vertical_stocks==0,"接岸失撑水柱单一交割")
	await advance_for(1.,1.,"coast")
	check(read_water().orphan_vertical_stocks==0,"接岸孔没有孤立柱")


func close_mouth() -> void:
	var target: Dictionary={}
	var s := read_water()
	for f in world.get_waterfall_stats().falls:
		if f.island==1 and f.reach>=0 and f.reach!=4 and s.natural_mouths.get(f.reach,{}).get("remote",false):
			target=f
			if f.reach==0:
				break
	check(not target.is_empty(),"找到未接管的天然口")
	if target.is_empty():
		return
	await move_to(Vector2(target.x,target.z),false)
	if failed:
		return
	s=read_water()
	var before: Dictionary=s.natural_mouths[target.reach]
	check(before.remote and before.rate>0.,"筑坝前存在天然口负时历史")
	var id := world.add_dynamic_water_dam({"x":target.x,"z":target.z,
		"length_m":maxf(64.,target.width_m*4.),"thickness_m":24.,"yaw_rad":atan2(target.nx,-target.nz),
		"gate_width_m":0.,"gate_open":0.,"crest_y_m":target.y+12.})
	check(id>0,"在岸缘筑坝")
	await applied(s.revision)
	await advance_for(2.,1.,"closed")
	var after: Dictionary=read_water().natural_mouths[target.reach]
	report.shutoff={"reach":target.reach,"before":before,"after":after}
	check(not after.remote and after.rate==0. and after.volume>0.,"关断停止发射且仍有在途水")


func recover() -> void:
	var s := read_water()
	check(world._inject_water_failure_for_test(false,true),"注入库存账差")
	await advance_for(.5,1.,"recovered")
	var a := read_water()
	report.rollback={"before":s.sim_time_s,"after":a.sim_time_s,"retries":a.trial_rejections-s.trial_rejections}
	check(not a.physics_failed and report.rollback.retries==1 and a.sim_time_s>s.sim_time_s,"回滚重试后时钟推进")


func run() -> void:
	report={"failures":[],"events":[],"peaks":{"10":0.,"100":0.},"relative_mass":0.,"max_debt_s":0.,
		"transient":[],"flight_peak":0,"depths_30":[],"series":[],"columns":["t","Q_A","Q_B","Q_hole","Q_C","relative_mass","solve_ms","render_ms"]}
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
		if world.is_loaded() and current_scene.can_process() and world.get_dynamic_water_stats().get("ready",false):
			break
	if current_scene.can_process() and world.get_dynamic_water_stats().get("ready",false):
		player.set_god_mode(true)
		world.set_dynamic_water_follow(true)
		await survey()
		if not failed:
			await live()
		if not failed:
			await coast()
		if not failed:
			await close_mouth()
		if not failed:
			await recover()
	else:
		check(false,"加载超时")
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
	check(not is_instance_valid(world),"场景释放")
	report.ok=not failed and report.failures.is_empty() and report.relative_mass<1.e-12
	save()
	print("6A complete ",report.ok," failures=",report.failures)
	quit(0 if report.ok else 1)
