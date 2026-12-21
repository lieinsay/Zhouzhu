extends "res://terrain_review/verify_water_v2_5b_patrol_headless.gd"
## 在同一接受帧回读实际上传的两批水面、液幕、雾层与编辑后的地表。
const ROUTE := {
	"图1": Vector2(22900,-36560), "中游": RIVER, "峡谷": Vector2(23750,-31710),
	"汇合": Vector2(25422,-31421), "陡河": Vector2(27662,-27484),
	"东岸": Vector2(45310,-17446), "高崖": Vector2(34639,-12493)
}
const HARD := ["wet_wet_zero_depth_seams","water_below_solid_terrain_tris","vertical_seam_cracks",
	"detached_sliver_components","all_dry_tris","inverted_tris","steep_wall_tris","float_over_bank_tris",
	"wf_weird_tris","well_cap_tris","static_dynamic_baseline_mismatch_count","rate_overshoot_events","runtime_errors"]
var samples := 0
var survey: Dictionary
var edges := {}
var heights := {}
var faces: Array = []


func observe() -> Dictionary:
	var s := world.get_dynamic_water_stats()
	if s.get("physics_failed",false) or s.get("render_failures",0)>0 or not s.get("error","").is_empty():
		report.runtime_errors += 1
		check(false, "运行时故障 %s %s" % [s.get("error",""),s.get("render_error","")])
		failed=true
	if s.ready:
		check(s.follow_player and s.accepted_time_s<=minf(s.solved_time_s,s.requested_time_s)+1.e-8 and
			s.displayed_time_s<=s.accepted_time_s+1.e-8, "跟随或四钟顺序")
		check(s.relative_mass<1.e-12 and s.negative_volume_events==0 and s.nan_inf_events==0 and
			s.clamped_volume_m3==0., "守恒与水柱正性")
		if s.actual_rate>s.target_rate+1.e-8:
			report.rate_overshoot_events+=1
		report.relative_mass=maxf(report.relative_mass,s.relative_mass)
	return s


func move(pos: Vector2) -> bool:
	if failed:
		return false
	clock.set_target_rate(0.)
	player.velocity=Vector3.ZERO
	player.global_position=world.to_global(Vector3(pos.x,1900.,pos.y))
	player.reset_view_history()
	if not world.set_dynamic_water_center(pos.x,pos.y):
		check(false,"移窗被拒绝 "+str(pos))
		return false
	var end:=Time.get_ticks_msec()+90000
	while Time.get_ticks_msec()<end and not failed:
		await process_frame
		var s:=observe()
		if s.ready and pos.distance_to(Vector2(s.west_m+256.,s.north_m+256.))<=96.:
			return true
	check(false,"移窗超时 "+str(pos))
	failed=true
	return false


func tick(seconds: float,rate: float) -> void:
	var s:=observe()
	var goal: float=s.sim_time_s+seconds
	var end:=Time.get_ticks_msec()+120000
	clock.set_target_rate(rate)
	while not failed and Time.get_ticks_msec()<end and s.sim_time_s<goal:
		await process_frame
		s=observe()
	clock.set_target_rate(0.)
	check(s.sim_time_s>=goal,"物理推进超时")
	await process_frame


func record_defect(row: Dictionary, kind: String, data: Array) -> void:
	row[kind]+=1
	report[kind]+=1
	if not row.examples.has(kind):
		row.examples[kind]=data
		print("5C2 ",row.label," ",kind," ",data)


func penetration(origin: Vector3, p: Vector3) -> float:
	var h:=world.water_support_height(float(origin.x)+p.x,float(origin.z)+p.z)
	samples+=1
	return h-float(origin.y)-p.y if is_finite(h) else -INF


func connected(p: Vector3, mask: PackedByteArray) -> bool:
	var ix:=floori((p.x-1.)*.5)
	var iz:=floori((p.z-1.)*.5)
	if ix<0 or iz<0 or ix>=256 or iz>=256:
		return false
	var flags:=mask[iz*256+ix]
	return ((flags&1)!=0 and p.z==2*iz+1 and p.x<2*ix+3) or ((flags&2)!=0 and p.x==2*ix+1 and p.z<2*iz+3)


func scan_surface(row: Dictionary,node: MeshInstance3D,slot: int,mask: PackedByteArray,flight: bool) -> void:
	var arrays:=node.mesh.surface_get_arrays(slot)
	var p: PackedVector3Array=arrays[Mesh.ARRAY_VERTEX]
	var ids: PackedInt32Array=arrays[Mesh.ARRAY_INDEX]
	var col: PackedFloat32Array=arrays[Mesh.ARRAY_CUSTOM0]
	var flag: PackedFloat32Array=arrays[Mesh.ARRAY_CUSTOM1]
	check(p.size()*4==col.size() and col.size()==flag.size() and ids.size()%3==0,"上传格式 "+str(node.name))
	for i in range(0,ids.size(),3):
		var u:=ids[i]
		var v:=ids[i+1]
		var w:=ids[i+2]
		var a:=p[u]
		var b:=p[v]
		var c:=p[w]
		if flag[4*u+3]==0 and flag[4*v+3]==0 and flag[4*w+3]==0:
			check(a==b and b==c,"非退化填充面")
			continue
		var cross:=(b-a).cross(c-a)
		var span:=maxf(Vector2(a.x-b.x,a.z-b.z).length(),maxf(Vector2(a.x-c.x,a.z-c.z).length(),Vector2(c.x-b.x,c.z-b.z).length()))
		var dy:=maxf(a.y,maxf(b.y,c.y))-minf(a.y,minf(b.y,c.y))
		if int(flag[4*u])==5:
			record_defect(row,"well_cap_tris",[a,b,c])
		if flight:
			row.flight_tris+=1
			if not cross.is_finite() or cross.length_squared()<=0 or span>128. or dy>4096.:
				record_defect(row,"wf_weird_tris",[a,b,c])
			continue
		row.surface_tris+=1
		var d0:=col[4*u+3]
		var d1:=col[4*v+3]
		var d2:=col[4*w+3]
		if maxf(d0,maxf(d1,d2))<.02:
			record_defect(row,"all_dry_tris",[a,b,c])
		if not cross.is_finite() or cross.y>=0.:
			record_defect(row,"inverted_tris",[a,b,c])
		if dy>maxf(1.2,.5*span):
			record_defect(row,"steep_wall_tris",[a,b,c,dy])
		var center:=(a+b+c)/3.
		var below:=maxf(maxf(penetration(node.position,center),penetration(node.position,(a+b)*.5)),
			maxf(penetration(node.position,(b+c)*.5),penetration(node.position,(a+c)*.5)))
		if below>.10:
			record_defect(row,"water_below_solid_terrain_tris",[node.position,a,b,c,below])
		if (d0+d1+d2)/3.<.08:
			# 斜岸的重心与半开格心可隔 1.4 米。穿床与悬空均取同一点的实地表。
			var ground:=world.water_support_height(float(node.position.x)+center.x,float(node.position.z)+center.z)
			if is_finite(ground) and float(node.position.y)+center.y-ground>.5:
				record_defect(row,"float_over_bank_tris",[node.position,a,b,c,ground,d0,d1,d2])
		var links: Array=[]
		var anchored:=false
		for j in 3:
			var id:=ids[i+j]
			var x:=p[id]
			var y:=p[ids[i+(j+1)%3]]
			var key:=Vector2(x.x,x.z)
			if heights.has(key) and absf(heights[key]-x.y)>.10:
				record_defect(row,"vertical_seam_cracks",[x,heights[key]])
			heights[key]=x.y
			if col[4*id+3]==0. and connected(x,mask):
				record_defect(row,"wet_wet_zero_depth_seams",[x,node.position])
			if col[4*id+3]>=.02 and absf(fmod(x.x,2.))==1. and absf(fmod(x.z,2.))==1.:
				anchored=true
			var edge:=[x,y] if x<y else [y,x]
			links.append(edge)
			if not edges.has(edge):
				edges[edge]=[]
			edges[edge].append(faces.size())
		faces.append([links,anchored,-cross.y*.5,center])


func inspect(label: String) -> void:
	if failed:
		return
	var s:=observe()
	var audit:=world._water_geometry_for_test(false)
	check(audit.revision==s.revision,"异版回读")
	var row:={"label":label,"x":s.west_m+256.,"z":s.north_m+256.,"examples":{},"surface_tris":0,
		"flight_tris":0,"time":s.snapshot_time_s,"holes":s.drain_shaft_count,"shaft_q":s.shaft_flow_m3s,
		"prep_ms":s.render_prep_ms,"mass":s.relative_mass,"supply":s.hydro_supply_m3,"columns":s.hydro_column_supply_m3}
	for k in HARD:
		row[k]=0
	heights.clear()
	edges.clear()
	faces.clear()
	for name in ["DynamicWater","WaterField","Waterfalls","WaterfallMist"]:
		var node:=world.get_node_or_null(name) as MeshInstance3D
		if not node or not node.visible or not node.mesh:
			continue
		for slot in node.mesh.get_surface_count():
			scan_surface(row,node,slot,audit.connected,name in ["Waterfalls","WaterfallMist"])
	# 跨两批做边连通分量。真实小水洼有实测柱，三角化后分成多片的孤立耳片也要计入。
	var visited:=PackedByteArray()
	visited.resize(faces.size())
	var queue:=PackedInt32Array()
	queue.resize(faces.size())
	for first in faces.size():
		if visited[first]:
			continue
		var anchored:=false
		var head:=0
		var size:=1
		var area:=0.
		queue[0]=first
		visited[first]=1
		while head<size:
			var face: Array=faces[queue[head]]
			head+=1
			anchored=anchored or face[1]
			area+=face[2]
			for edge in face[0]:
				for adjacent in edges[edge]:
					if not visited[adjacent]:
						visited[adjacent]=1
						queue[size]=adjacent
						size+=1
		if not anchored:
			record_defect(row,"detached_sliver_components",[size,area,faces[first][3],faces[first][0]])
	check(row.flight_tris>0 and row.surface_tris>0,"缺失水面或在途水幕 "+label)
	for k in HARD:
		check(row[k]==0,label+" "+k)
	report.geometry.append(row)
	print("5C2 ",label," tris=",row.surface_tris," flight=",row.flight_tris," holes=",row.holes," prep_ms=",row.prep_ms)
	save()


func edit_at(pos: Vector2,kind: String) -> void:
	if not await move(pos):
		return
	var s:=observe()
	var y: float=world.get_river_at(pos.x,pos.y).level
	var dam:=0
	var ok:=false
	match kind:
		"dam":
			dam=world.add_dynamic_water_dam({"x":pos.x,"z":pos.y,"yaw_rad":0.,"length_m":80.,"thickness_m":4.,
				"gate_width_m":12.,"gate_open":0.,"crest_y_m":y+6.,"gate_sill_y_m":y-2.})
			ok=dam>0
		"ditch":
			ok=world.macro_cut_top(pos.x-4,pos.y-2,pos.x+42,pos.y+2,y-3.)
		"pit":
			ok=world.macro_cut_bowl(pos.x+8,pos.y,14.,4.)
		_:
			var r:=8. if kind=="shallow16" else 16.
			ok=world.macro_punch(pos.x-r,pos.y-r,pos.x+r,pos.y+r)
			if ok and kind=="L":
				await applied(s.revision)
				s=observe()
				ok=world.macro_punch(pos.x-8,pos.y-24,pos.x+24,pos.y+8)
	check(ok,"改地失败 "+kind)
	if not ok:
		return
	s=await applied(s.revision)
	inspect(kind+"_immediate")
	await tick(.3,1.)
	inspect(kind+"_active")
	if dam>0:
		s=observe()
		check(world.update_dynamic_water_dam(dam,{"gate_open":.5}),"半开闸")
		await applied(s.revision)
		await tick(.3,1.)
		inspect("half_gate")
	if kind in ["deep32","lake5_32","L","shallow16"]:
		check(observe().drain_shaft_count>0,"孔口未激活 "+kind)
	if kind=="deep32":
		clock.set_target_rate(10.)
		for i in range(1,6):
			player.global_position=world.to_global(Vector3(pos.x-i*168.,1900.,pos.y))
			player.reset_view_history()
			var deadline:=Time.get_ticks_msec()+60000
			while Time.get_ticks_msec()<deadline:
				await process_frame
				s=observe()
				if failed or (s.ready and absf(s.west_m+256.-pos.x+i*168.)<=96.):
					break
			check(Time.get_ticks_msec()<deadline and s.drain_shaft_count>0,"留孔跟飞")
			if failed:
				return
		await tick(10.,10.)
		inspect("away_10x")
		if not await move(pos+Vector2(24,0)):
			return
		inspect("return_10x")
	s=observe()
	if dam>0:
		check(world.remove_dynamic_water_dam(dam),"撤坝")
	else:
		check(world.macro_clear_all(),"恢复地形 "+kind)
	await applied(s.revision)
	await tick(.25,1.)
	inspect(kind+"_restored")
	check(observe().drain_shaft_count==0,"封孔恢复 "+kind)
	report.events.append(kind)


func run() -> void:
	for k in HARD:
		report[k]=0
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn")!=OK:
		quit(2)
		return
	while not current_scene:
		await process_frame
	world=current_scene.get_node("World") as World
	player=current_scene.get_node("Player") as Player
	clock=root.get_node("GameClock") as WorldClock
	clock.set_target_rate(0.)
	var end:=Time.get_ticks_msec()+90000
	while Time.get_ticks_msec()<end:
		await process_frame
		if world.is_loaded() and current_scene.can_process() and world.get_dynamic_water_stats().get("ready",false):
			break
	if not world.get_dynamic_water_stats().get("ready",false):
		check(false,"加载超时")
		await finish()
		return
	player.set_god_mode(true)
	survey=world._water_geometry_for_test(true)
	survey.erase("connected")
	report.survey=survey
	report.static_dynamic_baseline_mismatch_count=survey.mismatch
	check(survey.reaches==76 and survey.stations>28000 and survey.max_error_m<=.005 and survey.lakes.size()==30,"全岛标定")
	var natural: Array=[]
	for f in world.get_waterfall_stats().falls:
		if f.reach>=0:
			natural.append(f)
	check(natural.size()==14,"天然瀑布清单")
	for key in ROUTE:
		if await move(ROUTE[key]):
			inspect(key)
	for lake in survey.lakes:
		if await move(Vector2(lake.x,lake.z)):
			inspect("lake_%d"%lake.lake)
	for f in natural:
		check(f.tracked and absf(f.front_m-f.y+survey.cloud_y)<=.001,"天然瀑布前锋 "+str(f.reach))
		if await move(Vector2(f.x,f.z)-Vector2(f.nx,f.nz)*24.):
			inspect("fall_%d"%f.reach)
	var fifth: Dictionary=survey.lakes[5]
	for op in [["deep32",LAKE],["lake5_32",Vector2(fifth.x,fifth.z)],["L",LAKE],
			["shallow16",SHALLOW],["dam",RIVER],["ditch",RIVER],["pit",RIVER]]:
		if failed:
			break
		await edit_at(op[1],op[0])
	await finish()


func finish() -> void:
	clock.set_target_rate(0.)
	report.terrain_samples=samples
	report.water_peak_ms=world.get_dynamic_water_stats().get("water_render_peak_ms",0.)
	report.wf_peak_ms=world.get_waterfall_stats().get("peak_ms",0.)
	for k in HARD:
		check(report[k]==0,"累计 "+k)
	check(report.events.size()==7 and report.geometry.size()>=75 and samples>0,"巡检未完成")
	var end:=Time.get_ticks_msec()+30000
	while world.get_pending_count()>0 and Time.get_ticks_msec()<end:
		await process_frame
	current_scene.queue_free()
	await process_frame
	await physics_frame
	await process_frame
	check(not is_instance_valid(world),"场景未释放")
	report.ok=report.failures.is_empty()
	print("5C2 complete ",report.ok," terrain_samples=",samples," failures=",report.failures)
	save()
	quit(0 if report.ok else 1)
