extends "res://terrain_review/verify_hydro_d1_headless.gd"
## 复用真实测站瞬移、物理钟和 D1 逐帧审计。所有位置只用于样板验收。


func elapse(seconds: float) -> void:
	var start: float = inspect().sim_time_s
	var end := Time.get_ticks_usec()+90000000
	clock.set_target_rate(10.0)
	while last_t-start < seconds and Time.get_ticks_usec()<end:
		await process_frame
		inspect()
	clock.set_target_rate(0.0)
	check(last_t-start>=seconds,"推进物理钟超时")


func relocate(review: Node, station: int) -> void:
	var old := inspect()
	if station>=0:
		review.request_station(station)
	else:
		check(world.set_dynamic_water_center(22904,-36573),"移窗至南口失败")
	var end := Time.get_ticks_usec()+60000000
	while Time.get_ticks_usec()<end:
		await process_frame
		var s := inspect()
		if not s.ready or s.window_id==old.window_id: continue
		if station>=0 and review.request_serial!=review.completed_request: continue
		check(s.sim_time_s==old.sim_time_s and s.window_zone_error_m3<1.e-11 and s.window_cache_bytes<=4194304,
			"移窗改钟、缓存越界或分区库存传递异常")
		print("window ",station," t=",last_t," cached=",s.window_cached_zones," slope=",s.window_slope_zones)
		return
	check(false,"换站超时")


func river(label: String) -> void:
	var line: Array=[]
	var dry:=0
	var minimum:=INF
	var s:=inspect()
	# 32 m 格内逐行按地面最低点跟踪深泓，另沿原生样条向上游跨过北侧格界。
	for z in range(-34783,-34751,2):
		var low: Dictionary={}
		for x in range(23201,23232,2):
			var p:=world.get_river_at(x,z)
			if low.is_empty() or p.bed<low.bed:
				low={"x":x,"z":z,"bed":p.bed,"depth":p.depth}
		line.append(low)
	for xz in [Vector2(23231,-34751),Vector2(23231,-34749),Vector2(23231,-34747),Vector2(23231,-34745),
			Vector2(23233,-34743),Vector2(23233,-34741),Vector2(23235,-34739),Vector2(23235,-34737),Vector2(23237,-34735)]:
		var p:=world.get_river_at(xz.x,xz.y)
		line.append({"x":xz.x,"z":xz.y,"bed":p.bed,"depth":p.depth})
	for p in line:
		if p.depth<=0: dry+=1
		minimum=minf(minimum,p.depth)
	check(dry==0 and line[-1].bed-line[0].bed>4.,"首站陡坡断流 "+label)
	report.stages[label]={"line":line,"dry":dry,"min_depth":minimum,"stats":s}
	print(label," dry=",dry," min_depth=",minimum," t=",last_t)


func pulse(pos: Vector2) -> Dictionary:
	var samples: Array=[]
	for i in range(-3,4):
		var p:=world.get_river_at(pos.x+2*i,pos.y)
		samples.append([p.level,p.current_x_m_s,p.current_z_m_s,p.depth])
	return {"samples":samples,"stats":inspect()}


func verify_river(review: Node) -> void:
	check(inspect().sim_time_s==0,"首帧未停在零秒")
	river("opening")
	await relocate(review,1)
	var lake: Dictionary=review.stations[1]
	var pos:=Vector2(lake.x,lake.z)
	report.stages.before=pulse(pos)
	var source:=world.add_dynamic_water_source({"x":pos.x,"z":pos.y,"yaw_rad":0.,
		"width_m":8.,"length_m":8.,"flow_m3s":240.,"speed_m_s":5.,"ramp_s":.25})
	check(source>0,"二站放源失败")
	await settled()
	await elapse(2.)
	var a:=pulse(pos)
	report.stages.pulse=a
	await relocate(review,0)
	river("return")
	await elapse(.5)
	await relocate(review,1)
	var b:=pulse(pos)
	report.stages.restored=b
	var maxdv:=0.
	var maxdh:=0.
	var speed:=0.
	for i in a.samples.size():
		var p: Array=a.samples[i]
		var q: Array=b.samples[i]
		speed=maxf(speed,Vector2(p[1],p[2]).length())
		maxdv=maxf(maxdv,Vector2(p[1]-q[1],p[2]-q[2]).length())
		maxdh=maxf(maxdh,absf((p[0]-a.samples[3][0])-(q[0]-b.samples[3][0])))
	report.continuity={"peak_speed":speed,"velocity_error":maxdv,"shape_error":maxdh}
	print("pulse ",report.continuity)
	check(b.stats.window_cached_zones>0 and speed>.1 and maxdv<.001 and maxdh<.001 and
		a.samples[3][0]>report.stages.before.samples[3][0]+.1,"水包重播或局部速度丢失")
	await relocate(review,0)
	river("second_return")
	await relocate(review,-1)
	var s:=inspect()
	var mesh:=world.get_node("DynamicWater") as MeshInstance3D
	var points: PackedVector3Array=mesh.mesh.surface_get_arrays(0)[Mesh.ARRAY_VERTEX]
	var outside:=0
	for v in points:
		var x:=clampi(floori(v.x/2),0,255)
		var z:=clampi(floori(v.z/2),0,255)
		if not world.get_dynamic_water_cell(x,z).land: outside+=1
	var wall:=world.get_geology_at(22904.,1066.,-36573.)
	var path: Array=[]
	var highest:=-INF
	for z in range(-36543,-36574,-2):
		var p:=world.get_river_at(22901+(-36543-z)*.09,z)
		path.append([z,p.bed,p.depth])
		highest=maxf(highest,p.bed)
	report.stages.south={"wall":wall,"path":path,"vertices":points.size(),"outside":outside,"stats":s}
	check(wall.ground_y-wall.bottom_y>=25 and highest<1069. and outside==0 and points.size()>0,
		"南口封堵、岩壁过薄或水面穿墙")
	await elapse(1.)
	var end:=inspect()
	check(end.rim_outflow_m3>s.rim_outflow_m3,"崖口未外排")
	report.stages.outflow=end


func run() -> void:
	var args := OS.get_cmdline_user_args()
	var physical := args.has("--hydro2")
	for arg in args:
		if arg.begins_with("--rim_fix-report="):
			output=arg.trim_prefix("--rim_fix-report=")
	if output.is_empty() or DisplayServer.get_name()!="headless" or physical==args.has("--phase6"):
		quit(2)
		return
	# 与 dev_tools_e2e 使用同一无头布局视口，避免默认的 64×64 根窗口挤掉控件。
	root.size = Vector2i(1280,720)
	tools = root.get_node("DeveloperTools") as DevTools
	clock = root.get_node("GameClock") as WorldClock
	report.mode = "hydro2" if physical else "phase6"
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
	if physical and report.failures.is_empty(): await verify_river(review)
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
	print("rim_fix ",report.mode," ok=",report.ok," frames=",report.frames," output=",output)
	quit(0 if report.ok else 1)
