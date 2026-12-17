extends "res://terrain_review/verify_hydro_b3_headless.gd"
## 先运行 macro_geo_2a1 macro_geo_2a2，以 --a2-probes=日志 交入同一 ZIB1 的实岛扫描结果。
## 三条读数分别取自场景 ArrayMesh、Godot 物理空间、源地质接口。

var player: Player
var probes_file := ""
var package := ""
var physical := false
var cuts: Array[Dictionary] = []
var cave_probe: Dictionary = {}
var palette: Dictionary = {}


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--a2-report="): output=arg.trim_prefix("--a2-report=")
		if arg.begins_with("--a2-probes="): probes_file=arg.trim_prefix("--a2-probes=")
		if arg.begins_with("--terrain-package="): package=arg.trim_prefix("--terrain-package=")
		if arg=="--hydro2": physical=true
	if probes_file.is_empty(): probes_file=output.get_base_dir().path_join("regression.log")
	report.cuts=[]
	report.mode="hydro2" if physical else "phase6"
	report.landing_ms=[]
	report.max_error_m=0.
	run.call_deferred()


func load_probes() -> void:
	var sha:=FileAccess.get_sha256(package.path_join("watershed/island-1.zib"))
	var matched:=false
	for line in FileAccess.get_file_as_string(probes_file).split("\n"):
		var v: Dictionary={}
		for word in line.strip_edges().split(" ",false):
			var pair:=word.split("=")
			if pair.size()==2: v[pair[0]]=pair[1]
		if v.has("sha256") and v.sha256==sha: matched=true
		if v.has("mat") and v.has("cut") and v.mat in ["marine_limestone","marl_aquiclude","gabbro_bedrock",
				"serpentinite","pumice_skeleton","fault_ore_vein"]:
			cuts.append({"x":float(v.x),"z":float(v.z),"y":float(v.top),"mat":v.mat})
		if v.get("kind","")=="0" and v.has("floor"):
			cave_probe={"x":float(v.x),"z":float(v.z),"y":float(v.candidate),"floor":float(v.reference),"id":int(v.id)}
		if v.has("rgb") and v.has("mat"):
			var rgb:=str(v.rgb).split(",")
			palette[int(v.mat)]=Vector3i(int(rgb[0]),int(rgb[1]),int(rgb[2]))
	report.sha256=sha
	check(matched and cuts.size()==6 and palette.size()==6 and not cave_probe.is_empty(),"缺少同源实岛扫描日志")


func visit(q: Vector2) -> void:
	var pos:=Vector3(q.x,0.,q.y)
	var end:=Time.get_ticks_usec()+60000000
	while not world.prefetch_landing(pos) and Time.get_ticks_usec()<end: await process_frame
	var start:=Time.get_ticks_usec()
	var ok: bool=current_scene.teleport_to(pos)
	var cost:=(Time.get_ticks_usec()-start)*.001
	report.landing_ms.append(cost)
	print("A2 landing ",q," ms=",cost)
	check(ok and cost<50.,"未编辑落点未在 50 ms 内交接 "+str(cost))
	await physics_frame
	await process_frame


func shoot(q: Vector2,high: float,low: float) -> Dictionary:
	var query:=PhysicsRayQueryParameters3D.create(Vector3(q.x,high,q.y),Vector3(q.x,low,q.y),1,[player.get_rid()])
	return player.get_world_3d().direct_space_state.intersect_ray(query)


func visual(q: Vector2) -> Dictionary:
	var result: Dictionary={}
	for tile in world.get_children():
		if not str(tile.name).begins_with("Tile_"): continue
		if not (tile is Node3D and tile.is_visible_in_tree()): continue
		for node in tile.get_children():
			if not node is MeshInstance3D or not node.mesh: continue
			var p: Vector3=node.to_local(Vector3(q.x,0,q.y))
			var box: AABB=node.get_aabb()
			if p.x<box.position.x or p.z<box.position.z or p.x>box.end.x or p.z>box.end.z: continue
			var arr: Array=node.mesh.surface_get_arrays(0)
			var verts: PackedVector3Array=arr[Mesh.ARRAY_VERTEX]
			var ix: PackedInt32Array=arr[Mesh.ARRAY_INDEX]
			var colors: PackedColorArray=arr[Mesh.ARRAY_COLOR]
			for i in range(0,ix.size(),3):
				var a:=verts[ix[i]]
				var b:=verts[ix[i+1]]-a
				var c:=verts[ix[i+2]]-a
				var det:=b.x*c.z-c.x*b.z
				if absf(det)<1.e-9: continue
				var u:=((p.x-a.x)*c.z-(p.z-a.z)*c.x)/det
				var v:=((p.z-a.z)*b.x-(p.x-a.x)*b.z)/det
				if u<0. or v<0. or u+v>1.: continue
				var y:=a.y+u*b.y+v*c.y-p.y
				if result.is_empty() or y>result.y:
					result={"y":y,"rgb":colors[ix[i]].to_html(false),"tile":str(tile.name)}
	return result


func verify_cut(row: Dictionary) -> void:
	var q:=Vector2(row.x,row.z)
	await visit(q+Vector2(20,0))
	var source:=world.get_geology_at(q.x,row.y-.0001,q.y)
	var cavern:=row.has("floor")
	check(source.inside_island and (source.cavity_id==row.id if cavern else source.mat_name==row.mat),
		"试切点与源柱不匹配")
	var ok:=world.macro_cut_top(q.x-8,q.y-8,q.x+8,q.y+8,row.y)
	var stats:=world.get_macro_terrain_stats()
	check(ok,"削顶失败 "+str(stats))
	await physics_frame
	await process_frame
	var now:=world.get_geology_at(q.x,row.y+.1,q.y)
	var sample:=world.get_landscape_at(q.x,q.y)
	check(sample.macro_edited and sample.surface_mat==now.surface_mat and sample.top==now.ground_y,
		"WorldTerrain 与三维求值不同源")
	var lith:=world.get_geology_at(q.x,now.ground_y-.0001,q.y)
	var ray:=shoot(q,source.ground_y+10.,source.bottom_y-10.)
	var mesh:=visual(q)
	var target: float=row.floor if cavern else row.y
	var hit: float=ray.position.y if ray.has("position") else -1.e8
	var shown: float=mesh.get("y",-1.e8)
	var error:=maxf(absf(now.ground_y-target),maxf(absf(hit-shown),maxf(absf(hit-target),absf(shown-target))))
	report.max_error_m=maxf(report.max_error_m,error)
	row.merge({"resolved":now,"surface":lith.mat_name,"ray":hit,"visual":mesh,"error":error,"stats":stats})
	report.cuts.append(row)
	print("A2 cut ",q," target=",target," ray=",hit," mesh=",mesh," err=",error)
	check(error<=.05 and now.mat==0 and not now.inside_island and lith.mat==now.surface_mat and
		lith.inside_island and now.macro_edited and now.valid_land,"地质、射线、视觉不一致 "+str(q))
	if cavern:
		check(now.exposed_cavity and now.exposed_cavity_id==row.id and row.id in stats.exposed_cavities and
			now.ground_y<row.y,"溶洞上方仍有顶盖")
	else:
		check(lith.mat_name==row.mat,"切面材质没有还原")
		if not mesh.is_empty():
			var color:=Color.from_string(mesh.rgb,Color.BLACK)
			var delta: Vector3i=(Vector3i(color.r8,color.g8,color.b8)-palette[lith.mat]).abs()
			check(maxi(delta.x,maxi(delta.y,delta.z))<=1,"实际顶点色与核心岩性表不一致")
	check(world.macro_clear_all(),"恢复失败")
	await physics_frame


func check_void(q: Vector2,high: float,low: float) -> void:
	var ray:=shoot(q,high,low)
	var mesh:=visual(q)
	var geo:=world.get_geology_at(q.x,high-10,q.y)
	check(geo.through_void and not geo.inside_island and not geo.valid_land and geo.mat==0 and ray.is_empty() and mesh.is_empty(),
		"天窗有残余盖子 "+str(ray)+" "+str(mesh))
	report.void_ray_hits=ray.size()
	report.void_mesh_hits=mesh.size()


func inspect_drain(q: Vector2) -> Dictionary:
	var s:=world.get_dynamic_water_stats()
	inspect(s)
	for x in range(-8,8,2):
		for z in range(-8,8,2):
			var p:=world.get_river_at(q.x+x,q.y+z)
			check(not p.land and p.depth==0.,"天窗储水")
	return s


func wet_trial() -> void:
	# 开局首站附近逐格寻找有水的低河床。保留站点周围的原有水深，不加人工源。
	var lowest:=INF
	var q:=Vector2.ZERO
	for x in range(-48,49,2):
		for z in range(-48,49,2):
			var p:=Vector2(floorf(probe.x/2)*2+1+x,floorf(probe.z/2)*2+1+z)
			if p.distance_to(origin)<20.: continue
			var r:=world.get_river_at(p.x,p.y)
			if r.land and r.depth>0. and r.bed<lowest:
				lowest=r.bed
				q=p
	check(is_finite(lowest),"首站未找到实水")
	await visit(q+Vector2(24,0))
	var base:=world.get_geology_at(q.x,lowest,q.y)
	var before:=world.get_dynamic_water_stats()
	var removed:=0.
	for x in range(-8,8,2):
		for z in range(-8,8,2):
			removed+=4.*world.get_river_at(q.x+x,q.y+z).depth
	var near:=q+Vector2(12,0)
	var kept:=world.get_river_at(near.x,near.y)
	check(world.macro_punch(q.x-8,q.y-8,q.x+8,q.y+8),"凿穿失败 "+str(world.get_macro_terrain_stats()))
	await physics_frame
	await process_frame
	var punched:=inspect_drain(q)
	check_void(q,base.ground_y+10.,base.bottom_y-20.)
	var after:=world.get_river_at(near.x,near.y)
	check(punched.bed_version!=before.bed_version and after.depth==kept.depth and
		absf((punched.terrain_removed_m3-before.terrain_removed_m3)-removed)<1.e-8 and removed>0. and
		absf(before.current_m3-punched.current_m3-removed)<1.e-7 and punched.window_cache_slots==0,
		"原水柱没有守恒交接")
	report.water={"center":q,"removed":removed,"before":before,"punched":punched}
	# 邻岸另开碗，保持原河水通向天窗。
	var hill:=q+Vector2(64,0)
	var old_h:=world.get_surface_height(hill.x,hill.y)
	check(world.macro_cut_bowl(hill.x,hill.y,48,30),"邻岸削山失败")
	var file:=output+".zmte"
	check(world.save_macro_terrain_file(file),"改地写档失败")
	var saved:=world.get_macro_terrain_stats()
	check(world.macro_clear_all(),"改地清空失败")
	await physics_frame
	await process_frame
	var natural:=shoot(q,base.ground_y+10.,base.bottom_y-20.)
	var err:=absf(natural.position.y-base.ground_y) if natural.has("position") else INF
	check(err<=.01 and world.get_macro_terrain_stats().chunk_count==0,"清空后天然射线未恢复 "+str(err))
	check(world.load_macro_terrain_file(file),"读取改地失败 "+str(world.get_macro_terrain_stats()))
	await physics_frame
	await process_frame
	check_void(q,base.ground_y+10.,base.bottom_y-20.)
	var restored:=world.get_macro_terrain_stats()
	var restored_h:=world.get_surface_height(hill.x,hill.y)
	var hill_ray:=shoot(hill,old_h+10.,restored_h-100.)
	var height_error:=absf(hill_ray.position.y-restored_h) if hill_ray.has("position") else INF
	check(saved.revision==restored.revision and saved.chunk_count==restored.chunk_count and
		absf(old_h-restored_h-30.)<.01 and height_error<.05,"切面或版次未恢复")
	var bytes:=FileAccess.get_file_as_bytes(file)
	bytes[-1]=bytes[-1]^1
	var f:=FileAccess.open(file+".bad",FileAccess.WRITE)
	f.store_buffer(bytes)
	f.close()
	var rejected:=not world.load_macro_terrain_file(file+".bad")
	check(rejected and world.get_macro_terrain_stats().revision==saved.revision and
		world.get_surface_height(hill.x,hill.y)==restored_h,"坏档污染当前地形")
	report.archive={"bytes":bytes.size(),"bad_rejected":rejected,"natural_error_m":err,
		"restored_error_m":height_error,"restored":restored,"bad_reason":world.get_macro_terrain_stats().last_error}
	var start:=inspect_drain(q)
	clock.set_target_rate(5.)
	var end:=Time.get_ticks_usec()+90000000
	var s:=start
	while s.sim_time_s-start.sim_time_s<1.5 and Time.get_ticks_usec()<end:
		await process_frame
		s=inspect_drain(q)
	clock.set_target_rate(0.)
	report.water.final=s
	report.water.delta=s.rim_outflow_m3-start.rim_outflow_m3
	check(s.sim_time_s>start.sim_time_s and report.water.delta>0.,"天窗未外排")
	var outlets: Array=[]
	for fall in world.get_waterfall_stats().falls:
		if fall.reach<0 and Vector2(fall.x,fall.z).distance_to(q)<14. and fall.flow_m3s>0.: outlets.append(fall)
	report.water.outlets=outlets
	check(not outlets.is_empty(),"未产生来自新洞边的水幕")
	var drain_end:=Time.get_ticks_usec()+60000000
	while world.get_pending_count()>0 and Time.get_ticks_usec()<drain_end: await process_frame
	report.pending_at_budget=world.get_pending_count()
	check(report.pending_at_budget==0,"场景流式任务未收齐")
	var tally:=inventory(s.static_water_clip)
	report.scene=tally
	report.max_relative_scaled_e16=report.max_relative*1.e16
	var falls: Dictionary=tally.groups.get("waterfalls",{})
	check(falls.get("triangles",0)>0 and falls.triangles<=3500 and falls.calls==1 and falls.shadows==0 and
		tally.in_range_triangles<=4500000,"瀑布或总面数超预算")
	report.static_revision_delta=s.body_water_revision-body_revision
	check(report.static_revision_delta==0,"改地不应重发全岛静态水情")
	print("A2 outflow=",report.water.delta," waterfalls=",outlets.size()," residual=",report.max_relative)


func run() -> void:
	root.size=Vector2i(1280,720)
	if output.is_empty() or DisplayServer.get_name()!="headless":
		quit(2)
		return
	clock=root.get_node("GameClock") as WorldClock
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn")!=OK:
		quit(2)
		return
	while not current_scene: await process_frame
	world=current_scene.get_node("World") as World
	player=current_scene.get_node("Player") as Player
	var review:=current_scene.get_node("Review")
	probe=review.stations[0]
	origin=Vector2(probe.x,probe.z)
	opening=clock.get_calendar_day()
	var tools:=root.get_node("DeveloperTools") as DevTools
	if physical: tools.set_speed(0)
	var end:=Time.get_ticks_usec()+90000000
	while Time.get_ticks_usec()<end:
		await process_frame
		if world.is_loaded() and current_scene.can_process() and (not physical or world.get_dynamic_water_stats().ready): break
	check(world.has_dynamic_water()==physical and clock.day_seconds==(86400. if physical else 2400.),"样板隔离失败")
	body_revision=world.get_dynamic_water_stats().body_water_revision
	if physical:
		load_probes()
		world.set_dynamic_water_follow(false)
		tools.set_hydro_open(true)
		await process_frame
		var panel:=tools.get_hydro_panel()
		var toggle:=panel.find_child("MacroToggle",true,false) as Button
		toggle.pressed.emit()
		await process_frame
		await process_frame
		report.panel_rect=panel.get_global_rect()
		var scroll:=panel.find_child("WorkScroll",true,false) as ScrollContainer
		report.scroll_height=scroll.size.y
		for id in ["CutBowl","Punch","RestoreArea","RestoreIsland","SaveTerrain","LoadTerrain","SaveWater","BuildDam"]:
			var b:=panel.find_child(id,true,false) as Button
			check(b!=null and b.is_visible_in_tree() and not b.disabled and b.size.x>0,"F9 操作不可达 "+id)
			scroll.ensure_control_visible(b)
			await process_frame
			check(scroll.get_global_rect().encloses(b.get_global_rect()),"F9 按钮被裁剪 "+id)
		report.viewport=root.size
		check(panel.get_global_rect().position.x>=0. and panel.get_global_rect().end.x<=root.get_visible_rect().size.x and
			panel.get_global_rect().end.y<=root.get_visible_rect().size.y,"F9 溢出")
		tools.set_hydro_open(false)
		if report.failures.is_empty():
			for row in cuts: await verify_cut(row)
			await verify_cut(cave_probe)
			await wet_trial()
	else:
		var t:=clock.get_calendar_day()
		await visit(origin)
		var water:=world.get_river_at(origin.x,origin.y)
		check(world.get_macro_terrain_stats().chunk_count==0 and clock.get_calendar_day()>t and
			water.wet and not water.get("dynamic_water",false) and not world.has_node("DynamicWater"),"阶段六未编辑行为退化")
		report.legacy=water
	# 任务池偶尔在两次提交之间短暂空闲。等连续几次物理/渲染交接都无待挂块再退场。
	var drain:=Time.get_ticks_usec()+30000000
	var quiet:=0
	while quiet<4 and Time.get_ticks_usec()<drain:
		await physics_frame
		await process_frame
		quiet=quiet+1 if world.get_pending_count()==0 else 0
	report.pending_at_exit=world.get_pending_count()
	check(quiet==4,"还有未交回的流式任务")
	last_static_node=null
	static_materials.clear()
	review=null
	await physics_frame
	current_scene.queue_free()
	await process_frame
	await physics_frame
	await process_frame
	report.retired=not is_instance_valid(world)
	check(report.retired and clock.day_seconds==2400. and not clock.is_external_pace(),"退场异常")
	world=null
	player=null
	# 等释放节点发出的延迟通知和物理资源引用全部交回。
	await physics_frame
	await process_frame
	finish.call_deferred()


func finish() -> void:
	report.ok=report.failures.is_empty()
	var f:=FileAccess.open(output,FileAccess.WRITE)
	f.store_string(JSON.stringify(report,"\t",true,true)+"\n")
	f.close()
	print("phase2a2 ",report.mode," ok=",report.ok)
	quit(0 if report.ok else 1)
