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
		var reconcile:=absf(s.macro_current_m3+s.fine_current_m3-s.current_m3)/maxf(1.,s.current_m3)
		report.max_reconcile=maxf(report.get("max_reconcile",0.),reconcile)
		check(reconcile<1.e-10,"粗细域库存交接误差超限")
		if s.loaded_initial_m3==old.loaded_initial_m3:
			check(s.current_m3==old.current_m3,"无新增块的移窗改变全岛库存")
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
	# 从离站的同一接受帧派生独立精细轨，持续注水期间保留原窗口。
	var start: Dictionary=world._sample_water_reference_for_test(PackedVector2Array())
	check(start.get("t",-1.)==a.stats.sim_time_s,"精细对照起点不一致")
	await relocate(review,0)
	river("return")
	await elapse(.5)
	await relocate(review,1)
	var b:=pulse(pos)
	report.stages.restored=b
	var sites:=PackedVector2Array()
	for i in range(-3,4):
		sites.append(pos+Vector2(2*i,0))
	var reference: Dictionary=world._sample_water_reference_for_test(sites)
	report.stages.continuous=reference
	if reference.get("t",-1.)!=b.stats.sim_time_s or reference.get("samples",[]).size()!=a.samples.size():
		check(false,"持续精细对照未到达同一时刻")
		return
	var maxdv:=0.
	var maxdh:=0.
	var speed:=0.
	for i in a.samples.size():
		var p: Array=reference.samples[i]
		var q: Array=b.samples[i]
		speed=maxf(speed,Vector2(a.samples[i][1],a.samples[i][2]).length())
		maxdv=maxf(maxdv,Vector2(p[1]-q[1],p[2]-q[2]).length())
		maxdh=maxf(maxdh,absf((p[0]-reference.samples[3][0])-(q[0]-b.samples[3][0])))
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
		check(p.land and p.depth>0,"旧末站到南口出现断流")
		path.append([z,p.bed,p.depth])
		highest=maxf(highest,p.bed)
	report.stages.south={"wall":wall,"path":path,"vertices":points.size(),"outside":outside,"stats":s}
	check(wall.ground_y-wall.bottom_y>=25 and highest<1069. and outside==0 and points.size()>0,
		"南口封堵、岩壁过薄或水面穿墙")
	await elapse(1.)
	var end:=inspect()
	check(end.rim_outflow_m3>s.rim_outflow_m3,"崖口未外排")
	report.stages.outflow=end
	await block_outlet()
	# 坝床版本改变后同一站强制走无缓存的湿面斜坡重建。
	await relocate(review,0)
	var uncached:=inspect()
	check(uncached.window_cached_zones==0 and uncached.window_slope_zones>0 and uncached.window_slope_ms<.5,
		"坝床版本未清空旧形貌或斜坡重建超过 0.5 ms")
	print("uncached zones=",uncached.window_slope_zones," slope_ms=",uncached.window_slope_ms)
	river("uncached")
	var final_south:=await curtains("final_curtains")
	for f in report.stages.reopened.falls:
		if f.reach==0: check(final_south==f,"停钟切窗后崖口形貌或强度跳变")


func curtains(label: String) -> Dictionary:
	var batch:=world.get_waterfall_stats()
	var deadline:=Time.get_ticks_usec()+5000000
	while batch.render_pending and Time.get_ticks_usec()<deadline:
		await process_frame
		batch=world.get_waterfall_stats()
	check(not batch.render_pending,"最新瀑布批次未挂树")
	var node:=world.get_node_or_null("Waterfalls") as MeshInstance3D
	if not node or not node.mesh:
		check(false,"缺少合批瀑布")
		return {}
	batch.triangles=node.mesh.surface_get_array_index_len(0)/3
	batch.calls=node.mesh.get_surface_count()
	batch.shadows=node.cast_shadow
	batch.visible=node.is_visible_in_tree()
	var shader:=node.mesh.surface_get_material(0) as ShaderMaterial
	var arr:=node.mesh.surface_get_arrays(0)
	var vertices: int=arr[Mesh.ARRAY_VERTEX].size()
	check(batch.visible and batch.calls==1 and batch.triangles>0 and batch.triangles<=5500 and
		batch.shadows==GeometryInstance3D.SHADOW_CASTING_SETTING_OFF and node.get_child_count()==0 and
		shader.shader.resource_path=="res://shaders/waterfall.gdshader" and
		shader.shader.get_shader_uniform_list().size()>0 and
		arr[Mesh.ARRAY_TEX_UV] is PackedVector2Array and arr[Mesh.ARRAY_TEX_UV].size()==vertices and
		arr[Mesh.ARRAY_TEX_UV2] is PackedVector2Array and arr[Mesh.ARRAY_TEX_UV2].size()==vertices and
		arr[Mesh.ARRAY_CUSTOM0].size()==4*vertices,"瀑布挂树、属性或面数异常")
	var mist:=world.get_node_or_null("WaterfallMist") as MeshInstance3D
	if mist:
		var mat:=mist.mesh.surface_get_material(0) as ShaderMaterial
		batch.mist={"triangles":mist.mesh.surface_get_array_index_len(0)/3, "calls":mist.mesh.get_surface_count(),
			"shadows":mist.cast_shadow, "interpolation":mist.physics_interpolation_mode}
		check(batch.mist.calls==1 and batch.mist.triangles>0 and batch.mist.triangles<=1600 and
			mist.cast_shadow==GeometryInstance3D.SHADOW_CASTING_SETTING_OFF and
			mist.physics_interpolation_mode==Node.PHYSICS_INTERPOLATION_MODE_OFF and
			mat.shader.resource_path=="res://shaders/waterfall_mist.gdshader" and
			mat.shader.get_shader_uniform_list().size()>0,"雾帘挂树、材质或面数异常")
	var peaks: Dictionary=report.get("water_peaks",{})
	var total:=0
	var calls:=0
	var shadows:=0
	for key in ["DynamicWater","DynamicWaterDams","Waterfalls","WaterfallMist"]:
		var view:=world.get_node_or_null(key) as MeshInstance3D
		var tris:=0
		if view and view.mesh:
			tris=view.mesh.surface_get_array_index_len(0)/3
			calls+=view.mesh.get_surface_count()
			shadows+=int(view.cast_shadow!=GeometryInstance3D.SHADOW_CASTING_SETTING_OFF)
		total+=tris
		peaks[key]=maxi(peaks.get(key,0),tris)
	peaks.total=maxi(peaks.get("total",0),total)
	peaks.calls=maxi(peaks.get("calls",0),calls)
	peaks.shadows=maxi(peaks.get("shadows",0),shadows)
	peaks.peak_ms=batch.peak_ms
	report.water_peaks=peaks
	check(batch.peak_ms<.25,"瀑布动态更新超出 0.25 ms")
	report.stages[label]=batch
	var south: Dictionary={}
	var east:=false
	for f in batch.falls:
		if f.reach==0: south=f
		if f.reach==15: east=true
	check(east and not south.is_empty(),"缺少南口或东口")
	print(label," south=",south," triangles=",batch.triangles," peak=",batch.peak_ms)
	return south


func block_outlet() -> void:
	var before:=await curtains("open")
	if before.is_empty(): return
	check(before.measured and before.flow_m3s>0 and before.strength>0,"南口未接到动态断面")
	var normal:=Vector2(before.nx,before.nz)
	var at:=Vector2(before.x,before.z)-normal*14.
	var bed: float=world.get_river_at(at.x,at.y).natural_bed
	# 岛缘法线回退得到的坝心偏离深泓。沿闸宽每隔至多 1 m 采样，坝顶仍取原高程。
	var tangent:=Vector2(-normal.y,normal.x)
	var half_width: float=before.width_m*.5
	var steps:=maxi(1,ceili(half_width))
	var sill:=bed
	for i in range(-steps,steps+1):
		var point:=at+tangent*(half_width*i/steps)
		var column: Dictionary=world.get_river_at(point.x,point.y)
		if column.land:
			sill=minf(sill,column.natural_bed)
	report.gate={"center_bed_m":bed,"sill_m":sill,"samples":2*steps+1}
	var id:=world.add_dynamic_water_dam({"x":at.x,"z":at.y,"yaw_rad":normal.angle()+PI*.5,
		"length_m":before.width_m*3.,"thickness_m":4.,"gate_width_m":before.width_m,"gate_open":0.,
		"crest_y_m":maxf(before.y,bed)+6.,"gate_sill_y_m":sill})
	check(id>0,"南口临时坝被拒绝")
	await settled()
	var trace: Array=[]
	for i in 10:
		await elapse(2.)
		for f in world.get_waterfall_stats().falls:
			if f.reach==0: trace.append([last_t,f.flow_m3s,f.strength])
	report.discharge=trace
	var after:=await curtains("closed")
	report.stages.dammed=inspect()
	check(after.measured and after.flow_m3s<before.flow_m3s*.3 and after.strength<before.strength*.5 and
		report.stages.closed.uploads>report.stages.open.uploads,"闭闸未衰减真实外排或水幕")
	check(world.update_dynamic_water_dam(id,{"gate_open":1.}),"南口开闸失败")
	await settled()
	# 实床 10 Hz 对照中，开闸 4 s 时闸下已有水，但 14 m 坝下河段仍在回填。
	# 岛缘流量在 11.7 s 首次超过闭闸末值，取下一整秒复核出流和水幕强度。
	await elapse(12.)
	var reopened:=await curtains("reopened")
	check(reopened.flow_m3s>after.flow_m3s and reopened.strength>after.strength,"开闸未恢复飞瀑")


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
	var initial:=await curtains("initial")
	check(initial.get("strength",0.)>0 and report.stages.initial.falls.size()==14,"天然瀑布缺口")
	if physical and report.failures.is_empty(): await verify_river(review)
	if not physical:
		var day:=clock.get_calendar_day()
		for i in 30: await process_frame
		var later:=await curtains("static")
		check(clock.get_calendar_day()>day and world.get_river_at(origin.x,origin.y).wet and
			later==initial and report.stages.static.updates==0,"静态时钟、河水或常驻瀑布发生异常")
	if tools.is_hydro_open(): tools.set_hydro_open(false)
	if tools.is_weather_open(): tools.set_weather_open(false)
	# 最后一次瞬移会启动地形和水面的流式任务。待落点挂树后再验证退出树的资源回收。
	var drain:=Time.get_ticks_usec()+30000000
	var quiet:=0
	while quiet<4 and Time.get_ticks_usec()<drain:
		await physics_frame
		await process_frame
		quiet=quiet+1 if world.get_pending_count()==0 else 0
	report.pending_at_exit=world.get_pending_count()
	check(quiet==4,"退场前流式任务未稳定清空")
	await physics_frame
	current_scene.queue_free()
	await process_frame
	await physics_frame
	await process_frame
	report.retired = not is_instance_valid(world)
	report.restored_day_seconds = clock.day_seconds
	report.restored_external = clock.is_external_pace()
	check(report.retired and clock.day_seconds==2400.0 and not clock.is_external_pace() and not tools.has_input_overlay(),
		"退场后世界、物理钟或面板未复位")
	review=null
	world=null
	player=null
	finish_rim.call_deferred()


func finish_rim() -> void:
	report.ok = report.failures.is_empty()
	var file := FileAccess.open(output,FileAccess.WRITE)
	if file==null:
		quit(2)
		return
	file.store_string(JSON.stringify(report,"\t",true,true)+"\n")
	file.close()
	print("rim_fix ",report.mode," ok=",report.ok," frames=",report.frames," output=",output)
	quit(0 if report.ok else 1)
