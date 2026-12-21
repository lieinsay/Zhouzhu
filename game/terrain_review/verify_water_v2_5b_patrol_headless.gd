extends SceneTree
## 实际 Player 跟随、接受帧和 RenderingServer 的 CPU 镜像。只在无头模式运行。
const HOT := ["River_46_-63", "River_49_-62", "River_46_-62", "River_54_-54", "River_84_-39", "River_49_-58"]
const LAKE := Vector2(45042, -19488)
const SHALLOW := Vector2(45202, -19786)
const RIVER := Vector2(23208, -34776)
const COUNTERS := ["dyn_all_dry_tris", "dyn_inverted_tris", "dyn_steep_wall_tris", "dyn_float_over_bank_tris", "wf_weird_tris"]
var world: World
var player: Player
var clock: WorldClock
var output := ""
var initial := PackedFloat32Array()
var seen := {}
var failed := false
var report := {"failures": [], "steps": [], "rates": [], "events": [], "geometry": [],
	"chunks": {}, "legacy": {}, "lod": [0,0,0], "river_station_jump_tris": 0, "river_shore_warp_tris": 0,
	"shore_vertices": 0, "static_tris": 0, "flight_peak": 0, "relative_mass": 0.0, "alerts": 0}


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--out="):
			output = arg.trim_prefix("--out=")
	if output.is_empty() or not OS.get_cmdline_user_args().has("--hydro2") or DisplayServer.get_name() != "headless":
		quit(2)
		return
	run.call_deferred()


func check(ok: bool, label: String) -> void:
	if not ok and not report.failures.has(label):
		report.failures.append(label)
		print("FAIL ", label)


func save() -> void:
	DirAccess.make_dir_recursive_absolute(output.get_base_dir())
	var file := FileAccess.open(output, FileAccess.WRITE)
	if not file:
		quit(2)
		return
	file.store_string(JSON.stringify(report, "\t", true, true) + "\n")
	file.close()


func stats() -> Dictionary:
	var s := world.get_dynamic_water_stats()
	check(s.follow_player, "跟随异常关闭")
	if not s.get("error","").is_empty():
		check(false, s.error)
		failed = true
	if not s.has("sim_time_s"):
		return s
	var mass := float(s.residual_m3) / maxf(1.0, s.initial_m3 + s.injected_m3)
	report.relative_mass = maxf(report.relative_mass, mass)
	report.flight_peak = maxi(report.flight_peak, s.flight_packets)
	check(mass <= 1.e-10 and s.negative_volume_events == 0 and s.nan_inf_events == 0, "全岛库存或非负性")
	check(s.flight_packets <= 256, "在途段数超过 256")
	return s


func mouths() -> Dictionary:
	var result := {}
	for f in world.get_waterfall_stats().falls:
		if f.island != 1 or not f.reach in [0,4,31]:
			continue
		result[str(f.reach)] = {"top": f.top_m, "front": f.front_m, "y": f.y, "flow": f.flow_m3s, "volume": f.flight_m3}
		check(f.tracked and f.top_m == 0 and absf(f.front_m - f.y) <= 0.001 and f.flight_m3 > 0, "天然断链 %d" % f.reach)
	check(result.size() == 3, "天然口缺失")
	return result


func alerts(label: String) -> void:
	var summary := world.get_fold_summary(4)
	var list: Array = summary.get("thrashing_alerts", [])
	check(summary.has("thrashing_alerts") and list.is_empty(), "折叠乒乓 " + label)
	report.alerts = maxi(report.alerts, list.size())
	if not list.is_empty():
		if not report.has("first_alert"):
			report.first_alert = list[0]
		if not report.has("alert_detail"):
			report.alert_detail = {}
		report.alert_detail[label] = list
		var events = JSON.parse_string(world.get_fold_events_json(0,512))
		if events is Dictionary:
			var timeline := []
			for entry in events.get("events",[]):
				if entry is Dictionary and entry.get("scope_path","")==list[0].scope_path:
					timeline.append(entry)
			report.alert_detail[label+"_events"] = timeline


func fly_to(target: Vector2, label: String) -> void:
	if failed:
		return
	var local := world.to_local(player.global_position)
	var start := Vector2(local.x, local.z)
	var count := ceili(start.distance_to(target) / 242.0)
	var prev := start
	for step in range(1, count + 1):
		var pos := start.lerp(target, float(step) / count)
		var y := world.get_surface_height(pos.x,pos.y)
		var inside := world.get_island_at(pos.x,pos.y) == 1 and is_finite(y)
		player.velocity = Vector3.ZERO
		player.global_position = world.to_global(Vector3(pos.x, maxf(1900.0, y + 40.0) if inside else 1900.0, pos.y))
		player.reset_view_history()
		var deadline := Time.get_ticks_msec() + 45000
		var s: Dictionary
		var frames := 0
		while Time.get_ticks_msec() < deadline:
			await process_frame
			frames += 1
			s = stats()
			if failed:
				return
			if not s.ready or frames < 3:
				continue
			if not inside or pos.distance_to(Vector2(s.west_m+256.0,s.north_m+256.0)) <= 96.0:
				break
		if Time.get_ticks_msec() >= deadline:
			check(false, "跟随超时 %s %s" % [label,pos])
			failed = true
			save()
			return
		var distance := pos.distance_to(prev)
		if count>1:
			check(distance >= 150.0 and distance <= 250.0, "步距 " + label)
		report.steps.append({"leg":label,"step":step,"x":pos.x,"z":pos.y,"distance":distance,
			"inside":inside,"window":s.window_id,"time":s.sim_time_s,"rate":s.actual_rate,"segments":s.flight_packets,
			"state":s.water_fold_state,"tiles":s.macro_tiles_loaded,"falls":mouths()})
		prev = pos
		if step % 24 == 0 and step < count and label in ["east","return","cliff"]:
			await static_area()
		if step % 12 == 0 or step == count:
			print("5B ", label, " ", step, "/", count, " t=", s.sim_time_s, " segments=", s.flight_packets, " tiles=", s.macro_tiles_loaded)
			save()


func stabilize(label: String, rate: float, seconds: float) -> void:
	if failed:
		return
	clock.set_target_rate(rate)
	var deadline := Time.get_ticks_msec()+30000
	var good := 0
	var last_sample:=Time.get_ticks_msec()
	var s: Dictionary
	while Time.get_ticks_msec()<deadline and good<90:
		await process_frame
		s=stats()
		if failed:
			return
		if Time.get_ticks_msec()-last_sample>=5000:
			print("5B waiting ",label," t=",s.sim_time_s," state=",s.water_fold_state,
				" rate=",s.actual_rate," pending=",s.pending_s," steps=",s.fine_substeps_last_step,
				" jumps=",s.fold_jumps," solve=",s.physics_solve_ms," capture=",s.snapshot_capture_ms,
				" prep=",s.render_prep_ms," segments=",s.flight_packets)
			last_sample=Time.get_ticks_msec()
		good = good+1 if s.ready and s.water_fold_state in [0,1] and s.actual_rate>=rate*.95 and s.pending_s<rate*.2 else 0
	check(good>=90, "未持续收敛 " + label)
	var start := Time.get_ticks_usec()
	var t: float = s.sim_time_s
	var frames := 0
	var rates := 0.0
	var min_rate := INF
	var max_steps := 0
	while Time.get_ticks_usec()-start < seconds*1000000:
		await process_frame
		s=stats()
		if failed:
			return
		frames+=1
		rates+=s.actual_rate
		min_rate=minf(min_rate,s.actual_rate)
		max_steps=maxi(max_steps,s.fine_substeps_last_step)
		check(s.ready and s.water_fold_state in [0,1], "稳态失锁 "+label)
		if label in ["river","south","east","lake","cliff"]:
			mouths()
	var wall := (Time.get_ticks_usec()-start)*1.e-6
	var actual := (float(s.sim_time_s)-t)/wall
	var row := {"label":label,"wall":wall,"frames":frames,"fps":frames/wall,"target":rate,"actual_rate":actual,
		"reported_mean":rates/frames,"reported_min":min_rate,"substeps":max_steps,"state":s.water_fold_state}
	report.rates.append(row)
	print("5B ",row)
	check(actual>=rate*.95 and rates/frames>=rate*.95 and min_rate>=rate*.95, "实际倍率 "+label)
	check(roundi(frames/wall)>=60, "帧率 "+label)
	check(max_steps==0, "稳态仍在精算 "+label)
	alerts(label)
	save()


# 直接读取开局上传的 RGBAF 图层。用与 vertex 相同的 16 m 采样位置，两端必须同属一条河。
func initial_delta(k: PackedFloat32Array, i: int) -> float:
	var lake:=int(k[i+1])
	var reach:=int(k[i+2])
	if lake>=0 and lake<int(initial[0]):
		return initial[4*(lake+1)]
	if reach<0 or reach>=int(initial[1]):
		return 0.
	var head:=4*(1+int(initial[0])+reach)
	var u:=maxf(0.,k[i+3]/16.-.5)
	if u>=initial[head+1]:
		return 0.
	var a:=4*(int(initial[head])+int(u))
	if initial[a+3]<=0:
		return 0.
	if floorf(u)+1.<initial[head+1] and initial[a+7]>0.:
		return lerpf(initial[a],initial[a+4],u-floorf(u))
	return initial[a]


func scan_chunk(node: MeshInstance3D) -> void:
	var name:=str(node.name)
	var lod:=int(node.get_meta("water_lod",0))
	var key:=name+"/"+str(lod)
	if seen.has(key) or node.get_meta("near_water_only",false) or not node.mesh:
		return
	seen[key]=true
	for slot in node.mesh.get_surface_count():
		var mat:=node.mesh.surface_get_material(slot) as ShaderMaterial
		if not mat or not mat.shader:
			continue
		var body:=mat.shader.resource_path.get_file().begins_with("island_water")
		var arrays:=node.mesh.surface_get_arrays(slot)
		var p: PackedVector3Array=arrays[Mesh.ARRAY_VERTEX]
		var ids: PackedInt32Array=arrays[Mesh.ARRAY_INDEX]
		var profile: PackedFloat32Array=arrays[Mesh.ARRAY_CUSTOM1] if body else PackedFloat32Array()
		var col: PackedFloat32Array=arrays[Mesh.ARRAY_CUSTOM0] if body else PackedFloat32Array()
		var hits:=0
		var steep:=0
		var jump:=0
		var warp:=0
		var island:=-1
		if body:
			check(profile.size()==4*p.size() and col.size()==profile.size(), "静态属性 "+name)
			if profile.size()!=4*p.size() or col.size()!=profile.size():
				continue
		for i in range(0,ids.size(),3):
			var a:=ids[i]
			var b:=ids[i+1]
			var c:=ids[i+2]
			var dy:=maxf(p[a].y,maxf(p[b].y,p[c].y))-minf(p[a].y,minf(p[b].y,p[c].y))
			if not body or int(profile[4*a])!=1:
				var span:=maxf(Vector2(p[a].x-p[b].x,p[a].z-p[b].z).length(),maxf(
					Vector2(p[b].x-p[c].x,p[b].z-p[c].z).length(),Vector2(p[c].x-p[a].x,p[c].z-p[a].z).length()))
				if dy>=11.99 or dy>maxf(1.2,.5*span):
					steep+=1
					var at:=node.position+p[a]
					island=world.get_island_at(at.x,at.z)
				continue
			hits+=1
			var bad:=false
			var raised:=false
			for j in 3:
				var u:=ids[i+j]
				var v:=ids[i+(j+1)%3]
				var au:=4*u
				var av:=4*v
				if profile[au+1]<0 and profile[av+1]<0 and profile[au+2]>=0 and profile[au+2]==profile[av+2]:
					var length:=Vector2(p[u].x-p[v].x,p[u].z-p[v].z).length()
					bad=bad or absf(profile[au+3]-profile[av+3])>maxf(30.,3.*length+10.)
				if col[au+3]<=.0001:
					report.shore_vertices+=1
					var delta:=initial_delta(profile,au)
					raised=raised or not is_finite(delta) or delta!=0.
			jump+=int(bad)
			warp+=int(raised)
		if hits:
			report.chunks[name]=hits
			report.lod[lod]+=1
			report.static_tris+=hits
			report.river_station_jump_tris+=jump
			report.river_shore_warp_tris+=warp
		if steep:
			report.legacy[key+"_"+str(slot)]={"island":island,"steep":steep,"shader":mat.shader.resource_path}
			check(island!=1,"活动岛静态陡面 "+name)


func static_area() -> void:
	var deadline:=Time.get_ticks_msec()+45000
	var quiet:=0
	while quiet<5 and Time.get_ticks_msec()<deadline:
		await process_frame
		quiet=quiet+1 if world.get_pending_count()==0 else 0
	for node in world.get_children():
		if node is MeshInstance3D and str(node.name).begins_with("River_"):
			scan_chunk(node)
			if seen.size()%12==0:
				await process_frame
	print("5B static count=",report.chunks.size()," tris=",report.static_tris," jumps=",report.river_station_jump_tris," shore=",report.river_shore_warp_tris)
	save()


func inspect_mesh(label: String) -> void:
	var row:={"label":label, "surface_tris":0, "flight_tris":0}
	for key in COUNTERS:
		row[key]=0
	for name in ["DynamicWater","WaterField","Waterfalls","WaterfallMist"]:
		var node:=world.get_node_or_null(name) as MeshInstance3D
		if not node or not node.visible or not node.mesh:
			continue
		var arrays:=node.mesh.surface_get_arrays(0)
		var p: PackedVector3Array=arrays[Mesh.ARRAY_VERTEX]
		var col: PackedFloat32Array=arrays[Mesh.ARRAY_CUSTOM0]
		var flags: PackedFloat32Array=arrays[Mesh.ARRAY_CUSTOM1]
		var ids: PackedInt32Array=arrays[Mesh.ARRAY_INDEX]
		var flight: bool=name in ["Waterfalls","WaterfallMist"]
		for i in range(0,ids.size(),3):
			var u:=ids[i]
			var v:=ids[i+1]
			var w:=ids[i+2]
			var a:=p[u]
			var b:=p[v]
			var c:=p[w]
			if flags[4*u+3]==0 and flags[4*v+3]==0 and flags[4*w+3]==0:
				check(a==b and b==c, "无效上传填充 "+name)
				continue
			var normal:=(b-a).cross(c-a)
			var dxz:=maxf(Vector2(a.x-b.x,a.z-b.z).length(),maxf(Vector2(a.x-c.x,a.z-c.z).length(),Vector2(c.x-b.x,c.z-b.z).length()))
			var dy:=maxf(a.y,maxf(b.y,c.y))-minf(a.y,minf(b.y,c.y))
			if flight:
				row.flight_tris+=1
				if not normal.is_finite() or normal.length_squared()<=0 or dxz>128. or dy>4096.:
					row.wf_weird_tris+=1
				continue
			if int(flags[4*u])==5: # 遮光井壁单独绘制，无自由面水深
				continue
			row.surface_tris+=1
			var ha:=col[4*u+3]
			var hb:=col[4*v+3]
			var hc:=col[4*w+3]
			if maxf(ha,maxf(hb,hc))<.02:
				row.dyn_all_dry_tris+=1
			if not normal.is_finite() or normal.y>=0:
				row.dyn_inverted_tris+=1
			if dy>maxf(1.2,.5*dxz):
				row.dyn_steep_wall_tris+=1
				if not row.has("steep"):
					row.steep=[name,a,b,c,ha,hb,hc]
			if (ha+hb+hc)/3.<.08:
				var at:=node.position+(a+b+c)/3.
				var ground:=world.get_river_at(at.x,at.z)
				if ground.get("land",false) and at.y-float(ground.bed)>.5:
					row.dyn_float_over_bank_tris+=1
					if not row.has("float"):
						row["float"]=[name,at,ground.bed,a,b,c,ha,hb,hc]
	for key in COUNTERS:
		report[key]+=row[key]
		check(row[key]==0,label+" "+key)
	check(row.surface_tris>0 and row.flight_tris>0,"无有效几何 "+label)
	report.geometry.append(row)
	print("5B geometry ",row)
	save()


func applied(revision: int) -> Dictionary:
	var end:=Time.get_ticks_msec()+45000
	var next:=stats()
	while not failed and Time.get_ticks_msec()<end:
		if next.ready and next.revision>revision and next.works_revision==world.get_dynamic_water_works().revision:
			return next
		await process_frame
		next=stats()
	check(false,"等待改动接受帧超时")
	failed=true
	return next


func edit(kind: String) -> void:
	if failed:
		return
	clock.set_target_rate(0.)
	var before:=stats()
	var y: float=world.get_river_at(RIVER.x,RIVER.y).level
	var dam:=0
	var ok:=false
	match kind:
		"deep","shallow":
			var at:=LAKE if kind=="deep" else SHALLOW
			var r:=6. if kind=="deep" else 8.
			ok=world.macro_punch(at.x-r,at.y-r,at.x+r,at.y+r)
		"gate":
			dam=world.add_dynamic_water_dam({"x":RIVER.x,"z":RIVER.y,"yaw_rad":0.,"length_m":80.,"thickness_m":4.,
				"gate_width_m":12.,"gate_open":0.,"crest_y_m":y+6.,"gate_sill_y_m":y-2.})
			ok=dam>0
		"cut":
			ok=world.macro_cut_top(RIVER.x-4,RIVER.y-2,RIVER.x+42,RIVER.y+2,y-3)
		"pit":
			ok=world.macro_cut_bowl(RIVER.x+8,RIVER.y,14.,4.)
	check(ok, "未能执行 "+kind+" "+str(world.get_macro_terrain_stats().get("last_error","")))
	if not ok:
		return
	var changed:=await applied(before.revision)
	check(changed.water_fold_state==3 and changed.sim_time_s==before.sim_time_s,"编辑同刻未展开 "+kind)
	inspect_mesh(kind+"_immediate")
	var s:=changed
	var until:=Time.get_ticks_msec()+60000
	clock.set_target_rate(1.)
	while not failed and Time.get_ticks_msec()<until and s.sim_time_s-changed.sim_time_s<.25:
		await process_frame
		s=stats()
	clock.set_target_rate(0.)
	check(s.steps>changed.steps and s.sim_time_s>changed.sim_time_s, "未发生局部 CFL "+kind)
	inspect_mesh(kind+"_active")
	if dam:
		check(world.update_dynamic_water_dam(dam,{"gate_open":1.}),"开闸")
		s=await applied(s.revision)
		check(s.water_fold_state==3,"开闸未解码")
		check(world.remove_dynamic_water_dam(dam),"撤坝")
	else:
		check(world.macro_clear_all(),"清除 "+kind)
	var clear:=await applied(s.revision)
	var start:=Time.get_ticks_usec()
	var previous:=start
	var peak_segments:=int(clear.flight_packets)
	var peak_substeps:=int(clear.fine_substeps_last_step)
	var initial_time:float=clear.sim_time_s
	until=Time.get_ticks_msec()+420000
	clock.set_target_rate(1.)
	s=clear
	while not failed and Time.get_ticks_msec()<until and s.water_fold_state==3:
		await process_frame
		s=stats()
		peak_segments=maxi(peak_segments,s.flight_packets)
		peak_substeps=maxi(peak_substeps,s.fine_substeps_last_step)
		if Time.get_ticks_usec()-previous>5000000:
			print("5B recovering ",kind," t=",s.sim_time_s-clear.sim_time_s," rate=",s.actual_rate,
				" margin=",s.fold_guard_margin," cooldown=",s.fold_cooldown_s," sub=",s.fine_substeps_last_step)
			previous=Time.get_ticks_usec()
	var row:={"type":kind,"initial":changed.water_fold_state,"active_time":initial_time-changed.sim_time_s,
		"peak_segments":peak_segments,"peak_substeps":peak_substeps,
		"refold_s":s.sim_time_s-clear.sim_time_s,"refold_wall_s":(Time.get_ticks_usec()-start)*1.e-6,
		"state":s.water_fold_state,"segments":s.flight_packets,"guards":s.fold_guarded_zones,
		"stage_error":s.fold_stage_error,"flux_error":s.fold_flux_error}
	report.events.append(row)
	print("5B event ",row)
	check(s.water_fold_state in [0,1] and s.fold_guarded_zones==0,"未回折 "+kind)
	mouths()
	save()
	if s.water_fold_state in [0,1]:
		await stabilize(kind+"_refold",100.,3.)


func run() -> void:
	for key in COUNTERS:
		report[key]=0
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn")!=OK:
		quit(2)
		return
	while not current_scene:
		await process_frame
	world=current_scene.get_node("World") as World
	player=current_scene.get_node("Player") as Player
	clock=root.get_node("GameClock") as WorldClock
	clock.set_target_rate(0.)
	var deadline:=Time.get_ticks_msec()+90000
	while Time.get_ticks_msec()<deadline:
		await process_frame
		if world.is_loaded() and current_scene.can_process() and world.get_dynamic_water_stats().get("ready",false):
			break
	if not world.get_dynamic_water_stats().get("ready",false):
		check(false,"未加载")
		await finish()
		return
	player.set_god_mode(true)
	check(player.is_god_mode() and stats().island==1,"飞行模式或岛号错误")
	initial=world._water_profiles_for_test()
	report.opening_time=stats().sim_time_s
	report.opening_nonzero=[]
	for i in range(4,initial.size(),4):
		if i>=4*(1+int(initial[0])) and i<4*(1+int(initial[0])+int(initial[1])):
			continue
		if initial[i+3]==1. and initial[i]!=0. and report.opening_nonzero.size()<8:
			report.opening_nonzero.append([i,initial[i]])
	check(initial.size()>4 and int(initial[1])>0,"缺少开局图集")
	var program:=FileAccess.get_file_as_string("res://shaders/water_field.gdshaderinc")
	check(program.contains("pos.y += delta") and program.contains("column.w = depth + delta") and
		not program.contains("pos.y = field.x"),"静态水位增量着色契约")
	if initial.size()<4:
		await finish()
		return
	await static_area()
	inspect_mesh("river")
	await stabilize("river",10.,3.)
	# 各口落点取自实测唇口的陆侧，保留自动跟随的 96 m 迟滞圈。
	for item in [["south",0],["east",4],["lake",-1]]:
		var at:=LAKE
		for f in world.get_waterfall_stats().falls:
			if f.island==1 and f.reach==item[1] and item[1]>=0:
				at=Vector2(f.x,f.z)-Vector2(f.nx,f.nz)*24.
		if item[0]=="east":
			await fly_to(Vector2(27800,-27300),"basin")
			await static_area()
		await fly_to(at,item[0])
		if failed:
			break
		await static_area()
		inspect_mesh(item[0])
		await stabilize(item[0],100. if item[1]<0 else 10.,6. if item[1]<0 else 3.)
	if not failed:
		await edit("deep")
		await fly_to(SHALLOW,"shallow")
		await edit("shallow")
		clock.set_target_rate(10.)
		await fly_to(Vector2(34595,-12350),"cliff")
		if not failed:
			await static_area()
			inspect_mesh("cliff")
			await stabilize("cliff",100.,3.)
		clock.set_target_rate(10.)
		await fly_to(RIVER,"return")
		for kind in ["gate","cut","pit"]:
			await edit(kind)
	await finish()


func finish() -> void:
	clock.set_target_rate(0.)
	report.blocks=report.chunks.size()
	check(report.blocks>=250 and report.shore_vertices>0 and report.static_tris>0,"全岛水块覆盖不足")
	for key in HOT:
		check(report.chunks.has(key),"缺少热点 "+key)
	check(report.river_station_jump_tris==0 and report.river_shore_warp_tris==0,"静态水块异常")
	check(report.events.size()==5 and report.rates.size()>=10,"未完成全部操作")
	var wf:=world.get_waterfall_stats()
	var s:=world.get_dynamic_water_stats()
	report.water_peak_ms=s.get("water_render_peak_ms",0.)
	report.peak_detail=[s.get("water_peak_when",0.),s.get("water_peak_bed_ms",0.),s.get("water_peak_shore_ms",0.),s.get("water_peak_profile_ms",0.)]
	report.wf_peak_ms=wf.get("peak_ms",0.)
	check(report.water_peak_ms<=1. and report.wf_peak_ms<.25,"水面或瀑布峰值超限")
	var end:=Time.get_ticks_msec()+30000
	var quiet:=0
	while quiet<5 and Time.get_ticks_msec()<end:
		await physics_frame
		await process_frame
		quiet=quiet+1 if world.get_pending_count()==0 else 0
	check(quiet==5,"退场仍在生成水块")
	current_scene.queue_free()
	await process_frame
	await physics_frame
	await process_frame
	check(not is_instance_valid(world),"场景未释放")
	report.ok=report.failures.is_empty()
	save()
	print("5B complete ",report.ok," blocks=",report.blocks," failures=",report.failures)
	quit(0 if report.ok else 1)
