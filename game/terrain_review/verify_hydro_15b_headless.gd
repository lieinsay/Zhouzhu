extends "res://terrain_review/verify_hydro_b1_headless.gd"
## 使用真实热键入口、落地圆及已挂树地皮。帧的主线程上传耗时与落地提交、后台计算分别采样。

const INVALID := Vector4(0,0,-1,-1)
const OUTLET := Vector2(25960,-21040)
var ground: ShaderMaterial
var review: Node
var player: Player
var steady := false
var timings: Array[float] = []
var background: Array[float] = []
var texture_id := 0
var first_visits := {}


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--15b-report="): output=arg.trim_prefix("--15b-report=")
	steady=OS.get_cmdline_user_args().has("--hydro-steady")
	report.mode="hydro1" if OS.get_cmdline_user_args().has("--hydro1") else "phase6"
	report.slice="1.5B"
	report.steady=steady
	report.visits=[]
	report.max_upload_ms=0.0
	report.max_revision_delta=0
	report.bindings=[]
	super._initialize()


func state() -> Dictionary:
	var s:=world.get_dynamic_water_stats()
	check(s.get("error","").is_empty(),"水动力后台失败 "+str(s.get("error","")))
	if not s.ready: return s
	var scale:=maxf(1.,s.initial_m3+s.injected_m3+s.pumped_m3+s.boundary_out_m3)
	var relative:=absf(s.residual_m3)/scale
	report.max_relative=maxf(report.max_relative,relative)
	report.max_revision_delta=maxi(report.max_revision_delta,absi(s.body_water_revision))
	check(relative<=1.e-8 and s.nan_inf_events==0 and s.negative_volume_events==0 and
		s.negative_depth_events==0 and s.clamped_volume_m3==0 and s.body_water_revision==0,"水账或静态版本异常")
	check(s.wet_shore_enabled and s.wet_shore_revision==s.revision and s.steady_cache_enabled==steady,
		"湿岸版本未同步")
	if s.revision!=last_revision:
		last_revision=s.revision
		last_sim=s.sim_time_s
		report.snapshots+=1
		if s.wet_shore_upload_ms>0: timings.append(s.wet_shore_upload_ms)
		background.append(s.wet_shore_compute_ms)
		report.max_upload_ms=maxf(report.max_upload_ms,s.wet_shore_max_upload_ms)
	return s


func ground_meshes() -> Dictionary:
	var meshes: Dictionary={}
	for tile in world.get_children():
		if not str(tile.name).begins_with("Tile_"): continue
		for node in tile.get_children():
			var view:=node as MeshInstance3D
			if not view or not view.mesh or view.mesh.get_surface_count()==0: continue
			var material:=view.mesh.surface_get_material(0) as ShaderMaterial
			if not material or not material.shader or material.shader.resource_path!="res://shaders/ground.gdshader": continue
			ground=material
			meshes[tile.name]=[view.mesh.get_instance_id(),view.mesh.get_surface_count()]
	return meshes


func binding(s: Dictionary,label: String) -> void:
	var rect:=Vector4(s.west_m,s.north_m,s.west_m+512.,s.north_m+512.)
	var tex:=ground.get_shader_parameter("dynamic_wet_shore") as ImageTexture
	check(ground.get_shader_parameter("dynamic_wet_rect")==rect and rect==s.dynamic_wet_rect and
		tex!=null and tex.get_width()==256 and tex.get_height()==256 and tex.get_format()==Image.FORMAT_RG8,"地皮湿岸绑定错误")
	if not tex: return
	if texture_id==0: texture_id=tex.get_instance_id()
	check(texture_id==tex.get_instance_id(),"湿岸纹理重复分配")
	report.bindings.append({"station":label,"rect":[rect.x,rect.y,rect.z,rect.w],"width":tex.get_width(),
		"height":tex.get_height(),"format":tex.get_format(),"revision":s.wet_shore_revision})
	var middle:=world.get_dynamic_wet_shore_at(rect.x+16,rect.y+256)
	check(middle.blend==0.5 and world.get_dynamic_wet_shore_at(rect.x+32,rect.y+256).blend==1 and
		world.get_dynamic_wet_shore_at(rect.x,rect.y+256).blend==0 and
		world.get_dynamic_wet_shore_at(rect.z,rect.y+256).is_empty(),"湿岸边缘过渡或框外采样错误")


func rays(foot: Vector3) -> int:
	var hit:=0
	var space:=player.get_world_3d().direct_space_state
	for radius in [20.,40.,60.,79.99]:
		for i in 96:
			var theta:=TAU*i/96.
			var p: Vector3=foot+Vector3(cos(theta)*radius,0.,sin(theta)*radius)
			if not world.is_ready_at(p): continue
			var h:=world.get_surface_height(p.x,p.z)
			if not is_finite(h): continue
			var ray:=PhysicsRayQueryParameters3D.create(Vector3(p.x,h+2.,p.z),
				Vector3(p.x,h-2.,p.z),0xffffffff,[player.get_rid()])
			if not space.intersect_ray(ray).is_empty(): hit+=1
	return hit


func wait_ready() -> Dictionary:
	var deadline:=Time.get_ticks_usec()+600000000
	while Time.get_ticks_usec()<deadline:
		var s:=state()
		if s.ready: return s
		if not s.get("error","").is_empty(): break
		await process_frame
	check(false,"等待接受帧超时")
	return {}


func changed(old: Dictionary) -> Dictionary:
	var deadline:=Time.get_ticks_usec()+90000000
	while Time.get_ticks_usec()<deadline:
		await process_frame
		var s:=state()
		if s.ready and s.revision>old.revision and s.works_revision==world.get_dynamic_water_works().revision:
			return s
		if not s.get("error","").is_empty(): break
	check(false,"未收到编辑或唤醒帧")
	return old


func scan_outlet() -> void:
	# 精确对应核心的 81 × 81 格。点查读 RG8 的格心值，并保留逐格样本供独立复核。
	var data:=PackedByteArray()
	var half_error:=0.0
	var wet:=0
	var thin:=0
	var prior:=0.
	for j in 81:
		for i in 81:
			var x:=OUTLET.x-81+2*i
			var z:=OUTLET.y-79+2*j
			var q:=world.get_dynamic_wet_shore_at(x,z)
			check(q.blend==1 and q.revision==last_revision,"台地未完全由动态湿岸接管")
			if q.depth_m>0 and q.depth_m<0.08 and q.target>0: thin+=1
			if q.wet_bank>0: wet+=1
			if i>0 and j==40:
				var middle:=world.get_dynamic_wet_shore_at(x-1,z)
				half_error=maxf(half_error,absf(middle.wet_bank-.5*(prior+q.wet_bank)))
			prior=q.wet_bank
			data.append(roundi(q.wet_bank*255.))
	var center:=world.get_dynamic_wet_shore_at(25959,-21039)
	var file:=FileAccess.open(output+".r8",FileAccess.WRITE)
	check(file!=null,"无法记录湿岸采样")
	if file:
		file.store_buffer(data)
		file.close()
	report.outlet={"center":center,"thin":thin,"wet":wet,"n":data.size(),"linear_error":half_error}
	check(data.size()==6561 and thin>0 and wet>0 and half_error<1.e-12,"台地薄水或双线性采样异常")


func visit(i: int) -> void:
	var revisit:=first_visits.has(i)
	var point: Dictionary=review.stations[i]
	var start:=Time.get_ticks_usec()
	review.request_station(i)
	var serial: int=review.request_serial
	while review.completed_request!=serial and Time.get_ticks_usec()-start<90000000:
		await process_frame
	if review.completed_request!=serial:
		check(false,"预读或落地超时 "+point.name)
		return
	var foot:=player.global_position
	var ready:=world.is_ready_at(foot)
	var committed:=world.get_dynamic_water_stats()
	await physics_frame
	await physics_frame
	var hits:=rays(foot)
	var s:=await wait_ready()
	if s.is_empty(): return
	var wall_ms: float=(Time.get_ticks_usec()-start)*.001
	var p:=world.get_dynamic_wet_shore_at(point.x,point.z)
	var label: String="Alt+"+str(i+1) if i<4 else "outlet"
	check(ready and hits==384 and review.last_visit_ms<=50.,"同步落地或射线不达标 "+label)
	check(s.sim_time_s==0 and p.blend==1 and s.body_water_revision==0,"停钟切站改变时刻或采样错误")
	if steady: check(s.steady_last_hit==revisit,"冷热缓存命中状态不符 "+label)
	var item:={"station":label,"x":point.x,"z":point.z,"revisit":revisit,"visit_ms":review.last_visit_ms,
		"response_ms":review.last_response_ms,"water_ready_at_commit":committed.ready,
		"observed_ms":wall_ms,"hits":hits,"hit":s.steady_last_hit,"window":s.window_id,
		"shore_ms":s.wet_shore_upload_ms,"cpu_ms":s.wet_shore_compute_ms,
		"cells":s.wet_shore_wet_cells,"receding":s.wet_shore_receding_cells,"query":p}
	report.visits.append(item)
	print("15B ",label," revisit=",revisit," visit_ms=",item.visit_ms," hits=",hits,
		" observed_ms=",wall_ms," upload_ms=",item.shore_ms," cpu_ms=",item.cpu_ms," cells=",item.cells)
	binding(s,label)
	if revisit:
		item.wet_delta=absf(p.wet_bank-first_visits[i].wet_bank)
		if steady: check(item.wet_delta==0,"热命中湿岸跳变")
		return
	first_visits[i]=p
	if i==4: scan_outlet()
	if i==1:
		for k in 60: await process_frame
		var idle:=state()
		var q:=world.get_dynamic_wet_shore_at(point.x,point.z)
		check(idle.wet_shore_revision==s.revision and q.moisture==p.moisture,"停钟湖湾湿岸漂移")
		report.idle={"frames":60,"wet_delta":absf(q.wet_bank-p.wet_bank),"dormant":idle.steady_dormant_tiles}
		if steady:
			var before:=world.get_river_at(point.x,point.z)
			check(idle.steady_dormant_tiles==1 and world.wake_dynamic_water(),"无法原地唤醒湖湾")
			var awake:=await changed(idle)
			var after:=world.get_river_at(point.x,point.z)
			var next:=world.get_dynamic_wet_shore_at(point.x,point.z)
			report.jump={"level":absf(after.level-before.level),"depth":absf(after.depth-before.depth),
				"vx":absf(after.current_x_m_s-before.current_x_m_s),"vz":absf(after.current_z_m_s-before.current_z_m_s),
				"inventory":absf(awake.current_m3-idle.current_m3),"wet":absf(next.moisture-p.moisture)}
			for v in report.jump.values(): check(v<=1.e-12,"原地唤醒跳变")


func advance(seconds: float) -> Dictionary:
	var target:=last_sim+seconds
	var deadline:=Time.get_ticks_usec()+150000000
	clock.set_target_rate(10.)
	while last_sim<target and Time.get_ticks_usec()<deadline:
		await process_frame
		state()
		if not report.failures.is_empty(): break
	clock.set_target_rate(0.)
	check(last_sim>=target,"物理时间推进超时")
	return state()


func sample_bank(points: Array[Vector2]) -> Array:
	var result: Array=[]
	for p in points:
		var q:=world.get_dynamic_wet_shore_at(p.x,p.y)
		result.append([q.depth_m,q.target,q.moisture,q.wet_bank])
	return result


func flood() -> void:
	# 始终依据本轮实岛水流方向布设横坝。固定下游格心集，先取涨水前读数。
	var origin:=Vector2(review.stations[0].x,review.stations[0].z)
	var river:=world.get_river_at(origin.x,origin.y)
	var direction:=Vector2(river.current_x_m_s,river.current_z_m_s).normalized()
	var src:=origin-direction*12.
	var dam:=origin+direction*8.
	var points: Array[Vector2]=[]
	var grid:=origin.snapped(Vector2(2,2))+Vector2.ONE
	for j in range(-50,51):
		for i in range(-50,51):
			var p:=grid+Vector2(i,j)*2
			var along:=direction.dot(p-origin)
			if along>=12 and along<=80 and absf(direction.cross(p-origin))<48: points.append(p)
	var previous:=sample_bank(points)
	var meshes:=ground_meshes()
	var s:=state()
	var id:=world.add_dynamic_water_source({"x":src.x,"z":src.y,"yaw_rad":direction.angle(),
		"width_m":16.,"length_m":12.,"speed_m_s":5.,"flow_m3s":800.,"ramp_s":.5})
	check(id>0,"放置水源失败")
	if id<=0: return
	await changed(s)
	s=await advance(14.)
	var crest:=sample_bank(points)
	var top: float=world.get_river_at(origin.x,origin.y).level+4.
	check(world.remove_dynamic_water_source(id),"停止人工来水失败")
	s=await changed(s)
	var dam_id:=world.add_dynamic_water_dam({"x":dam.x,"z":dam.y,"yaw_rad":direction.angle()+PI*.5,
		"length_m":80.,"thickness_m":4.,"gate_open":0.,"gate_width_m":12.,"crest_y_m":top,
		"gate_sill_y_m":world.get_river_at(dam.x,dam.y).natural_bed+.5})
	check(dam_id>0,"闭坝失败")
	if dam_id<=0: return
	s=await changed(s)
	var closed: float=s.sim_time_s
	var history: Array=[crest,sample_bank(points)]
	var times: Array=[closed,closed]
	for duration in [8.,12.,20.,20.]:
		s=await advance(duration)
		history.append(sample_bank(points))
		times.append(s.sim_time_s)
		if not report.failures.is_empty(): return
	var new_wet:=0
	var traced:=0
	var thin:=0
	var below_mm:=0
	var retreat:=0
	var min_depth:=INF
	var best:=-1
	var drop:=0.
	for k in points.size():
		if previous[k][0]>=.08 or crest[k][0]<.08: continue
		new_wet+=1
		var end: Array=history[-1][k]
		min_depth=minf(min_depth,end[0])
		if end[0]<.001: below_mm+=1
		# 流过之后须退到低于 1 cm 满湿厚度，并与连通湿润目标拉开差距。
		if end[0]>=.01: continue
		thin+=1
		if end[2]<=0 or end[2]<=end[1] or end[2]>=crest[k][2]: continue
		retreat+=1
		var monotone:=true
		for step in range(1,history.size()):
			monotone=monotone and history[step][k][2]<=history[step-1][k][2]
		if not monotone: continue
		traced+=1
		if crest[k][2]-end[2]>drop:
			drop=crest[k][2]-end[2]
			best=k
	report.flood={"sampled":points.size(),"flooded":new_wet,"thin":thin,"below_mm":below_mm,
		"min_depth":min_depth,"retreat":retreat,"traced":traced,"close_s":closed,
		"input_m3":s.artificial_in_m3,"receding":s.wet_shore_receding_cells,"peak_decay":drop}
	print("15B flood ",report.flood)
	check(best>=0 and s.dam_count==1 and s.source_count==0 and s.wet_shore_receding_cells>0,"未测得先漫滩后退水的连续风干过程")
	if best<0: return
	var spot:=points[best]
	report.flood.point=[spot.x,spot.y]
	report.flood.before=previous[best]
	report.flood.curve=[]
	for step in history.size():
		report.flood.curve.append([times[step]-closed]+history[step][best])
	var q0:=world.get_dynamic_wet_shore_at(spot.x,spot.y)
	for frame in 60: await process_frame
	var q1:=world.get_dynamic_wet_shore_at(spot.x,spot.y)
	report.flood.pause_delta=absf(q0.moisture-q1.moisture)
	check(q0.revision==q1.revision and q0.moisture==q1.moisture,"停钟湿痕风干")
	var after:=ground_meshes()
	var preserved:=0
	var replaced:=0
	for key in meshes:
		if after.has(key):
			preserved+=1
			if after[key]!=meshes[key]: replaced+=1
	report.ground={"before":meshes.size(),"after":after.size(),"common":preserved,"replaced":replaced}
	check(preserved>0 and replaced==0,"存续地皮被重烘或增加表面")
	var path:=output+".zhws"
	check(world.save_dynamic_water_file(path) and world.load_dynamic_water_file(path),"ZHWS 写入或读取失败")
	var restored:=await changed(s)
	var q2:=world.get_dynamic_wet_shore_at(spot.x,spot.y)
	report.restored={"time":restored.sim_time_s,"volume_delta":absf(restored.current_m3-s.current_m3),
		"depth_delta":absf(q2.depth_m-q1.depth_m),"wet_delta":absf(q2.moisture-q1.moisture),
		"query":q2,"receding":restored.wet_shore_receding_cells}
	check(restored.sim_time_s==s.sim_time_s and restored.current_m3==s.current_m3 and
		report.restored.depth_delta<=1.e-12 and report.restored.wet_delta<=1.e-12 and
		q2.wet_bank==q1.wet_bank and q2.receding,"同刻读档的水柱或湿痕跳变")
	binding(restored,"restored")


func run() -> void:
	if output.is_empty() or DisplayServer.get_name()!="headless":
		quit(2)
		return
	clock=root.get_node("GameClock") as WorldClock
	report.version=Engine.get_version_info().string
	report.renderer=DisplayServer.get_name()
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn")!=OK:
		quit(2)
		return
	while not current_scene: await process_frame
	world=current_scene.get_node("World") as World
	review=current_scene.get_node("Review")
	player=current_scene.get_node("Player") as Player
	var dynamic: bool=report.mode=="hydro1"
	if dynamic:
		clock.set_target_rate(0.)
		world.set_dynamic_water_follow(false)
	var deadline:=Time.get_ticks_usec()+120000000
	while Time.get_ticks_usec()<deadline:
		await process_frame
		if not world.is_loaded() or not current_scene.can_process(): continue
		if dynamic and not world.has_dynamic_water(): continue
		if not ground_meshes().is_empty(): break
	check(ground!=null and review.paged_package and world.has_dynamic_water()==dynamic,"地皮、分页或水动力模式错误")
	if ground and not dynamic:
		var older:=clock.get_seconds()
		for j in 60: await physics_frame
		var s:=world.get_dynamic_water_stats()
		report.legacy={"rect":ground.get_shader_parameter("dynamic_wet_rect"),"revision":s.wet_shore_revision,
			"enabled":s.wet_shore_enabled,"elapsed":clock.get_seconds()-older}
		check(report.legacy.rect==INVALID and not report.legacy.enabled and s.wet_shore_revision==0 and
			ground.get_shader_parameter("dynamic_wet_shore")==null and report.legacy.elapsed>0,"旧包湿岸或时钟受影响")
	elif ground:
		# 与 B3 一样先确认开局地皮已挂齐。这里只等初始场景一次，
		# 不等动态水就绪，不在站间插入等待，也不截短 request_station 的提交计时。
		var started:=Time.get_ticks_usec()
		var stable:=0
		while stable<30 and Time.get_ticks_usec()-started<90000000:
			await process_frame
			stable=stable+1 if world.get_pending_count()==0 else 0
		var initial:=world.get_dynamic_water_stats()
		report.startup={"stable_frames":stable,"ms":(Time.get_ticks_usec()-started)*.001,
			"water_ready":initial.ready,"building":initial.steady_building}
		print("15B startup ",report.startup)
		check(stable>=30,"开局地皮尚未齐备")
		check(review.stations.size()==4,"实岛站点列表变化")
		review.stations.append({"name":"西北溢口","x":OUTLET.x,"z":OUTLET.y})
		for station in [0,1,2,3,4,1,2,3,4,0]:
			if not report.failures.is_empty(): break
			await visit(station)
		if report.failures.is_empty(): await flood()
		timings.sort()
		background.sort()
		report.uploads=timings.size()
		check(not timings.is_empty(),"未观测到纹理更新")
		if not timings.is_empty():
			report.p50_upload_ms=timings[timings.size()>>1]
			report.p95_upload_ms=timings[mini(timings.size()-1,int(floor(timings.size()*0.95)))]
			report.p50_compute_ms=background[background.size()>>1]
			report.max_compute_ms=background.back()
			check(report.p95_upload_ms<2. and report.max_upload_ms<15.,"湿岸主线程上传超时")
		print("15B timings p50=",report.get("p50_upload_ms",0.)," p95=",report.get("p95_upload_ms",0.)," max=",report.max_upload_ms)
	current_scene.queue_free()
	await process_frame
	await physics_frame
	await process_frame
	report.retired=not is_instance_valid(world)
	report.reset=ground!=null and ground.get_shader_parameter("dynamic_wet_rect")==INVALID and ground.get_shader_parameter("dynamic_wet_shore")==null
	check(report.reset and report.retired and not clock.is_external_pace() and clock.day_seconds==2400.,"退场湿岸、节点或时钟未还原")
	# 先完成退出树、物理帧及本协程，再让 SceneTree 退出。
	ground=null
	world=null
	player=null
	review=null
	first_visits.clear()
	write_report.call_deferred()
