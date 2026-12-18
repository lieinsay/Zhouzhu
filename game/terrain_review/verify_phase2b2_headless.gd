extends "res://terrain_review/verify_phase2b1_headless.gd"
## 复用 B1 的开局、静态版本、场景预算、阶段六隔离和退场验证。坐标只来自同轮核心扫描。
var bore: Dictionary
var dry: Dictionary
var lake: Dictionary
var worst_pipe:=0.
var deep: Array[Vector2i]=[]
var banks: Array[Vector2]=[]
var basin: Array[Vector2]=[]
var floors:=PackedFloat64Array()
var floor_sum:=0.


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--b2-report="): output=arg.trim_prefix("--b2-report=")
		if arg.begins_with("--b2-probes="): probes_path=arg.trim_prefix("--b2-probes=")
		if arg=="--hydro2": physical=true
	if probes_path.is_empty(): probes_path=output.get_base_dir().path_join("regression.log")
	report.mode="hydro2" if physical else "phase6"
	report.slice="B2"
	report.budgets=[]
	run.call_deferred()


func locate() -> void:
	for line in FileAccess.get_file_as_string(probes_path).split("\n"):
		if not (line.begins_with("  karst id=") or line.begins_with("  lake=") or
				line.begins_with("  nonkarst_wet_nodes=")): continue
		var record: Dictionary={}
		for word in line.strip_edges().split(" ",false):
			var p:=word.split("=")
			if p.size()==2 and p[1].is_valid_float(): record[p[0]]=float(p[1])
		if record.has("sx"): bore=record
		if record.has("dry_id"): dry=record
		if record.has("section") and record.has("gx"): lake=record
	check(not bore.is_empty() and not dry.is_empty() and not lake.is_empty(),"缺少实岛扫描记录")
	report.probes=[bore,dry,lake]


func audit() -> Dictionary:
	var s:=world.get_dynamic_water_stats()
	check(s.get("error","").is_empty(),"动态水异常 "+str(s.get("error","")))
	if not s.ready: return s
	var total: float=s.initial_m3+s.conduit_initial_m3+s.injected_m3
	var balance: float=total-s.pumped_m3-s.current_m3-s.conduit_current_m3-s.rim_outflow_m3-\
		s.terrain_removed_m3-s.conduit_removed_m3
	var supplied: float=s.conduit_initial_m3+s.conduit_in_m3
	var underground: float=supplied-s.conduit_out_m3-s.conduit_removed_m3-s.conduit_current_m3
	worst_surface=maxf(worst_surface,maxf(absf(balance),s.residual_m3)/maxf(1.,total))
	worst_pipe=maxf(worst_pipe,maxf(absf(underground)/maxf(1.,supplied),s.conduit_residual))
	check(worst_surface<=1.e-8 and worst_pipe<=1.e-8 and s.hydro_column_residual<=1.e-8 and
		s.artificial_in_m3==0 and s.pumped_m3==0 and s.conduit_current_m3>=0 and s.negative_depth_events==0 and
		s.nan_inf_events==0 and s.clamped_volume_m3==0 and s.body_water_revision==body_revision,"水账、正性或静态版本异常")
	return s


func move_window(x: float,z: float) -> void:
	var old: int=audit().window_id
	check(world.set_dynamic_water_center(x,z),"移窗未受理")
	if report.failures.is_empty(): await resumed(old)


func advance_seconds(seconds: float) -> Dictionary:
	var s:=audit()
	var end: float=s.sim_time_s+seconds
	var deadline:=Time.get_ticks_usec()+120000000
	var rate:=5. if seconds<=1. else 36.
	clock.set_target_rate(rate)
	check(clock.get_target_rate()==rate,"物理钟未接受倍率")
	while s.sim_time_s<end and report.failures.is_empty() and Time.get_ticks_usec()<deadline:
		await process_frame
		s=audit()
	clock.set_target_rate(0.)
	await process_frame
	s=audit()
	check(s.sim_time_s>=end,"实时时钟未推进到目标")
	return s


func system_at(id: int) -> Dictionary:
	for c in world.get_conduit_summary().conduits:
		if c.cavity_id==id: return c
	check(false,"未激活腔体 "+str(id))
	return {}


func mouth(c: Dictionary,kind: String) -> Dictionary:
	for p in c.portals:
		if p.type==kind: return p
	check(false,"缺少连接口 "+kind)
	return {}


func cut_cell(x: float,z: float,y: float,id: int) -> void:
	check(world.macro_cut_top(x-1,z-1,x+1,z+1,y),"切露失败")
	var g:=world.get_geology_at(x,y,z)
	check(g.exposed_cavity and g.exposed_cavity_id==id,"剖露不属于扫描腔体")


func reload_water(file: String) -> Dictionary:
	var old:=audit()
	if not world.load_dynamic_water_file(file):
		check(false,"水情恢复失败 "+str(audit().storage_error))
		return old
	return await resumed(old.window_id)


func panels() -> void:
	await display_columns()
	check("暗河" in report.panel.status and "管库" in report.panel.status and "连接口" in report.panel.status and
		root.size==Vector2i(1280,720),"F9 管库或视口不符")
	var tools:=root.get_node("DeveloperTools") as DevTools
	tools.set_hydro_view_open(true)
	await process_frame
	var view:=tools.get_hydro_view()
	view.look_at_world(bore.x,bore.z,1500.)
	await process_frame
	var deadline:=Time.get_ticks_usec()+10000000
	while view.get_stats().dynamic_revision!=audit().revision and Time.get_ticks_usec()<deadline: await process_frame
	var initial:=view.get_stats()
	check(initial.conduit_markers>0 and initial.dynamic_revision==audit().revision,"F10 无初始管道帧")
	var s:=await advance_seconds(.25)
	deadline=Time.get_ticks_usec()+10000000
	while view.get_stats().dynamic_revision!=s.revision and Time.get_ticks_usec()<deadline: await process_frame
	var live:=view.get_stats()
	view.set_layer_visible("conduits",false)
	await process_frame
	var hidden:=view.get_stats()
	view.set_layer_visible("conduits",true)
	check(live.conduit_segments>0 and live.conduit_markers==s.conduit_portals and live.dynamic_revision==s.revision and
		live.dynamic_revision>initial.dynamic_revision and hidden.conduit_markers==0 and hidden.conduit_segments==0 and
		view.get_stats().conduit_markers==live.conduit_markers,"F10 未刷新或图层开关错误")
	report.flow={"segments":live.conduit_segments,"markers":live.conduit_markers,"before":initial.dynamic_revision,
		"after":live.dynamic_revision,"hidden":hidden.conduit_markers}
	tools.set_hydro_view_open(false)
	current_scene._set_map_open(true)
	var atlas:=current_scene.get_map() as WorldMap
	await process_frame
	atlas.look_at_world(bore.x,bore.z,1200.)
	await process_frame
	deadline=Time.get_ticks_usec()+10000000
	var d:=atlas.get_dynamic_water_map_stats()
	while (d.dynamic_revision!=s.revision or d.covered_tiles==0) and Time.get_ticks_usec()<deadline:
		await process_frame
		d=atlas.get_dynamic_water_map_stats()
	check(current_scene.is_map_open() and d.covered_tiles>0 and d.dynamic_revision==s.revision and
		d.work_markers==0 and not d.window_outline and not d.has("conduit_markers"),"玩家地图出现调试标记或未刷新")
	report.map={"covered":d.covered_tiles,"works":d.work_markers,"outline":d.window_outline,"revision":d.dynamic_revision}
	current_scene._set_map_open(false)
	await process_frame


func scene_sample(stage: String) -> void:
	var s:=audit()
	var tally:=inventory(s.static_water_clip)
	var falls: Dictionary=tally.groups.get("waterfalls",{})
	check(tally.in_range_triangles<=4500000 and falls.get("triangles",0)<=3500 and
		falls.get("shadows",0)==0 and falls.get("calls",0)<=1,"场景或瀑布超预算")
	report.budgets.append({"stage":stage,"t":s.sim_time_s,"dynamic":tally.dynamic_triangles,
		"visible":tally.in_range_triangles,"waterfalls":falls})


func branching(stem: String) -> void:
	await move_window(bore.sx,bore.sz)
	await move_window(bore.x,bore.z)
	if not report.failures.is_empty(): return
	var initial:=await advance_seconds(.25)
	var old:=system_at(int(bore.id))
	if old.is_empty(): return
	var base:=mouth(old,"spring")
	var original:=stem+"-natural.zhws"
	check(world.save_dynamic_water_file(original),"天然口水情保存失败")
	var control:=await advance_seconds(1.)
	var natural:=mouth(system_at(int(bore.id)),"spring")
	var restored:=await reload_water(original)
	check(restored.current_m3==initial.current_m3 and restored.sim_time_s==initial.sim_time_s,"对照起点不一致")
	if not report.failures.is_empty(): return
	cut_cell(bore.x,bore.z,bore.y,int(bore.id))
	var changed:=await advance_seconds(1.)
	var c:=system_at(int(bore.id))
	if not report.failures.is_empty(): return
	var branch:=mouth(c,"cut")
	var spring:=mouth(c,"spring")
	if not report.failures.is_empty(): return
	check(c.kind==0 and branch.fine and not spring.fine and branch.out_m3>0 and natural.out_m3>base.out_m3 and
		spring.out_m3<natural.out_m3 and spring.flow_m3s>natural.flow_m3s,"断口未守恒分流")
	report.branch={"initial":base,"control":natural,"control_s":control.sim_time_s-initial.sim_time_s,
		"cut_s":changed.sim_time_s-restored.sim_time_s,"portals":c.portals,"stored":c.current_m3,"active":changed.active_conduits}
	print("B2 cut=",branch.out_m3," spring=",spring.out_m3-base.out_m3," control=",natural.out_m3-base.out_m3)
	await panels()
	if not report.failures.is_empty(): return
	scene_sample("karst")
	var active:=audit()
	var systems: Array=world.get_conduit_summary().conduits
	var terrain:=stem+".zmte"
	var state:=stem+".zhws"
	check(world.save_macro_terrain_file(terrain) and world.save_dynamic_water_file(state),"配套档写入失败")
	var raw:=FileAccess.get_file_as_bytes(state)
	var marker:=-1
	for i in range(raw.size()-8,0,-1):
		if raw[i]==67 and raw.decode_u32(i)==0x31444e43:
			marker=i
			break
	check(raw.decode_u32(4)==2 and marker>0,"缺少 CND1")
	check(world.macro_clear_all() and not world.load_dynamic_water_file(state),"地形版本错配未拒绝")
	check(world.load_macro_terrain_file(terrain),"ZMTE 恢复失败")
	if not report.failures.is_empty(): return
	var loaded:=await reload_water(state)
	var same: bool=systems==world.get_conduit_summary().conduits
	check(same and loaded.current_m3==active.current_m3 and loaded.sim_time_s==active.sim_time_s,"逐段库存或口历史不一致")
	check(world.catchup_dynamic_water(2.),"离岛续算未受理")
	var away:=await resumed(loaded.window_id)
	check(absf(away.sim_time_s-loaded.sim_time_s-2.)<1.e-8 and away.conduit_in_m3>loaded.conduit_in_m3 and
		away.conduit_out_m3>loaded.conduit_out_m3,"离岛续算未交换")
	report.archive={"same":same,"cnd1_offset":marker,"size":raw.size(),"before":loaded,"away":away}


func scan_basin(pos: Vector3) -> void:
	# 此时精细窗仍在开局首站，可用未接管湖区的天然 lake_id 确定原湖湿足迹。
	var source:=world.find_lake_near(pos.x,pos.z,1024.,lake.area*.5)
	if source.is_empty() or (int(source.id)&0xffffffff)!=int(lake.lake):
		check(false,"源湖与核心扫描不一致")
		return
	var radius: float=source.radius
	var west:=floori((source.x-radius)/2.)*2+1
	var north:=floori((source.z-radius)/2.)*2+1
	for z in range(north,ceili(source.z+radius),2):
		for x in range(west,ceili(source.x+radius),2):
			if x>=lake.w and x<lake.e and z>=lake.n and z<lake.s: continue
			var q:=world.get_river_at(x,z)
			if q.get("lake_id",-1)!=int(lake.lake): continue
			basin.append(Vector2(x,z))
			floors.append(q.bed)
			floor_sum+=q.bed
	floors.sort()
	check(not basin.is_empty(),"源湖湿足迹为空")
	report.basin={"source":source,"cells":basin.size(),"area_m2":4*basin.size()}
	print("B2 basin ",report.basin)


func basin_level(volume: float) -> float:
	# 截止水位以上的原床不再持水。对固定原湖域的 Σ4 max(H-y,0) 分段线性反解。
	var n:=floors.size()
	var total:=floor_sum+volume/4.
	while n>1 and floors[n-1]>total/n:
		n-=1
		total-=floors[n]
	return total/n


func lake_sample(start: float) -> Dictionary:
	scene_sample("breach")
	var s:=audit()
	var h:=0.
	for cell in deep:
		var water:=world.get_dynamic_water_cell(cell.x,cell.y)
		h+=water.bed_y+water.depth_m
	var volume:=0.
	for q in basin: volume+=4.*world.get_river_at(q.x,q.y).depth
	var wet:=0
	var submerged:=0
	for q in banks:
		var shore:=world.get_dynamic_wet_shore_at(q.x,q.y)
		if shore.is_empty() or shore.revision!=s.revision:
			check(false,"湿岸版本与动态帧错位")
			break
		if shore.wet_bank>0: wet+=1
		if shore.depth_m>=.08: submerged+=1
	var g:=world.get_dynamic_water_cell(floori((lake.gx-s.west_m)/2),floori((lake.gz-s.north_m)/2))
	return {"t":s.sim_time_s-start,"level":h/deep.size(),"volume_m3":volume,"basin_level":basin_level(volume),
		"downstream":g.bed_y+g.depth_m,
		"speed":Vector2(g.vx_m_s,g.vz_m_s).length(),"wet":wet,"submerged":submerged,"tiles":s.macro_tiles_loaded}


func breach() -> void:
	var pos:=Vector3(lake.west+256,0,lake.north+256)
	scan_basin(pos)
	if not report.failures.is_empty(): return
	var end:=Time.get_ticks_usec()+60000000
	while not world.prefetch_landing(pos) and Time.get_ticks_usec()<end: await process_frame
	await physics_frame
	check(current_scene.teleport_to(pos),"湖区真实场景落点失败")
	await physics_frame
	await process_frame
	world.set_dynamic_water_follow(false)
	if audit().west_m!=lake.west or audit().north_m!=lake.north: await move_window(pos.x,pos.z)
	var before:=audit()
	check(before.west_m==lake.west and before.north_m==lake.north,"湖区精细窗不符")
	if not report.failures.is_empty(): return
	# 固定开局深水测站和下游河谷条带。排除切槽，涨水后也不迁移测点。
	for j in 256:
		var z: float=before.north_m+2*j+1
		for i in 256:
			var x: float=before.west_m+2*i+1
			if i%4==0 and j%4==0 and (x<lake.w or x>=lake.e or z<lake.n or z>=lake.s):
				var q:=world.get_dynamic_water_cell(i,j)
				if q.depth_m>=4. and absf(q.bed_y+q.depth_m-lake.lip)<.25: deep.append(Vector2i(i,j))
			var along: float=x-lake.gx if lake.axis else z-lake.gz
			var side: float=z-lake.gz if lake.axis else x-lake.gx
			if lake.sign*along>2. and absf(side)<64.: banks.append(Vector2(x,z))
	check(not deep.is_empty() and not banks.is_empty(),"湖面或下游测站为空")
	check(world.macro_cut_top(lake.w,lake.n,lake.e,lake.s,lake.level),"降低真实湖唇失败")
	await process_frame
	if not report.failures.is_empty(): return
	var first:=lake_sample(before.sim_time_s)
	print("B2 lake start ",first)
	var last:=first
	report.flood=[first]
	report.stations=[deep.size(),banks.size()]
	for i in range(1,7):
		await advance_seconds(10.*i-last.t)
		var now:=lake_sample(before.sim_time_s)
		print("B2 breach ",now)
		report.flood.append(now)
		check(now.level<last.level,"原湖深水区未持续下降")
		check(now.volume_m3<last.volume_m3 and now.basin_level<last.basin_level,"原湖库存或等效水位未下降")
		last=now
		if not report.failures.is_empty(): return
	check(last.downstream>first.downstream+.2 and last.wet>first.wet and last.submerged>first.submerged,
		"下游未涨水或动态湿岸未扩张")
	# 核心对照及上述同口径检查到 60 s。再跟踪一分钟洪峰传播，单列实测站点与回水振荡。
	var minute:=last
	for i in range(7,13):
		await advance_seconds(10.*i-last.t)
		var now:=lake_sample(before.sim_time_s)
		check(now.volume_m3<last.volume_m3 and now.basin_level<last.basin_level,"第二分钟原湖库存或等效水位未下降")
		last=now
		report.flood.append(last)
		print("B2 downstream ",last)
		if not report.failures.is_empty(): return
	check(last.volume_m3<minute.volume_m3 and last.basin_level<minute.basin_level and
		last.downstream>first.downstream,"第二分钟未继续泄湖")


func verify_dynamic(_review: Node) -> void:
	locate()
	if not report.failures.is_empty(): return
	world.set_dynamic_water_follow(false)
	var base:=audit()
	var stem:=output.trim_suffix(".json")
	var plain:=stem+"-opening.zhws"
	check(base.active_conduits==0 and base.macro_tiles_loaded==4 and world.save_dynamic_water_file(plain) and
		FileAccess.get_file_as_bytes(plain).decode_u32(4)==1,"首站未保持 v1")
	report.opening=base
	await branching(stem)
	if not report.failures.is_empty(): return
	check(world.macro_clear_all(),"恢复天然地表失败")
	await reload_water(plain)
	await move_window(dry.dry_x,dry.dry_z)
	if not report.failures.is_empty(): return
	cut_cell(dry.dry_x,dry.dry_z,dry.dry_y,int(dry.dry_id))
	await advance_seconds(.5)
	var cave:=system_at(int(dry.dry_id))
	if not report.failures.is_empty(): return
	check(cave.kind==2 and cave.initial_m3==0 and cave.out_m3==0,"干洞产生无源出水")
	report.dry={"id":cave.cavity_id,"initial":cave.initial_m3,"out":cave.out_m3,"portals":cave.portals}
	scene_sample("dry")
	check(world.macro_clear_all(),"恢复干洞失败")
	await reload_water(plain)
	if report.failures.is_empty(): await breach()
	report.final=audit()
	report.static_revision_delta=report.final.body_water_revision-body_revision
	report.max_combined_scaled_e16=worst_surface*1.e16
	report.max_conduit_scaled_e16=worst_pipe*1.e16


func finish_b1() -> void:
	report.ok=report.failures.is_empty()
	var f:=FileAccess.open(output,FileAccess.WRITE)
	f.store_string(JSON.stringify(report,"\t",true,true)+"\n")
	f.close()
	print("phase2b2 ",report.mode," ok=",report.ok)
	quit(0 if report.ok else 1)
