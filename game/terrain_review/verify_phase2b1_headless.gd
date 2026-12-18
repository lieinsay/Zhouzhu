extends "res://terrain_review/verify_hydro_b3_headless.gd"
## 入参 --b1-probes=hydro_recalc_2b1 的本轮输出。只取地形、河网扫描得到的坐标和切面。
var physical:=false
var peak: Dictionary={}
var river: Dictionary={}
var probes_path: String
var worst_column:=0.
var worst_surface:=0.


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--b1-report="): output=arg.trim_prefix("--b1-report=")
		if arg.begins_with("--b1-probes="): probes_path=arg.trim_prefix("--b1-probes=")
		if arg=="--hydro2": physical=true
	if probes_path.is_empty(): probes_path=output.get_base_dir().path_join("regression.log")
	report.mode="hydro2" if physical else "phase6"
	run.call_deferred()


func locate() -> void:
	for line in FileAccess.get_file_as_string(probes_path).split("\n"):
		var record: Dictionary={}
		if not (line.begins_with("  summit x=") or line.begins_with("  river=")): continue
		for word in line.strip_edges().split(" ",false):
			var p:=word.split("=")
			if p.size()==2 and p[1].is_valid_float(): record[p[0]]=float(p[1])
		if record.has("level"): peak=record
		if record.has("river"): river=record
	check(not peak.is_empty() and not river.is_empty(),"缺少本次高峰或支流扫描日志")


func audit() -> Dictionary:
	var s:=world.get_dynamic_water_stats()
	check(s.get("error","").is_empty(),"动态水异常 "+str(s.get("error","")))
	if not s.ready: return s
	var left: float=s.hydro_column_initial_m3+s.hydro_column_rain_m3
	var right: float=s.hydro_column_loss_m3+s.hydro_column_supply_m3+s.hydro_column_current_m3+\
		s.terrain_removed_subsurface_m3+s.terrain_removed_snow_m3+s.hydro_column_returned_m3
	var surface: float=s.initial_m3+s.injected_m3-s.pumped_m3-s.current_m3-s.rim_outflow_m3-s.terrain_removed_m3
	worst_column=maxf(worst_column,maxf(absf(left-right)/maxf(1.,left),s.hydro_column_residual))
	worst_surface=maxf(worst_surface,maxf(absf(surface),s.residual_m3)/maxf(1.,s.initial_m3+s.injected_m3))
	check(worst_column<=1.e-8 and worst_surface<=1.e-8 and s.negative_depth_events==0 and
		s.nan_inf_events==0 and s.clamped_volume_m3==0 and s.body_water_revision==body_revision,"陆面、地表水账或版本异常")
	return s


func resumed(previous: int) -> Dictionary:
	var deadline:=Time.get_ticks_usec()+90000000
	while Time.get_ticks_usec()<deadline:
		await process_frame
		var s:=audit()
		if not s.get("storage_error","").is_empty():
			check(false,"水情候选拒绝 "+str(s.storage_error))
			return s
		if s.ready and s.window_id!=previous: return s
	check(false,"水情交接超时")
	return audit()


func display_columns() -> void:
	var tools:=root.get_node("DeveloperTools") as DevTools
	tools.set_hydro_open(true)
	await process_frame
	var panel:=tools.get_hydro_panel()
	var toggle:=panel.find_child("MacroToggle",true,false) as Button
	toggle.pressed.emit()
	await process_frame
	await process_frame
	var scroll:=panel.find_child("WorkScroll",true,false) as ScrollContainer
	for name in ["CutBowl","Punch","RestoreArea","SaveTerrain","LoadTerrain","MacroHydro","BuildDam","LoadWater"]:
		var item:=panel.find_child(name,true,false) as Control
		scroll.ensure_control_visible(item)
		await process_frame
		check(item.is_visible_in_tree() and scroll.get_global_rect().encloses(item.get_global_rect()),"F9 裁剪 "+name)
	var label:=panel.find_child("MacroHydro",true,false) as Label
	var rect:=panel.get_global_rect()
	check(root.get_visible_rect().encloses(rect) and "移除积雪" in label.text and "累计供水" in label.text,"F9 布局或读数缺失")
	report.panel={"viewport":root.size,"rect":rect,"status":label.text,"scroll_height":scroll.size.y}
	tools.set_hydro_open(false)


func verify_dynamic(_review: Node) -> void:
	locate()
	if not report.failures.is_empty(): return
	world.set_dynamic_water_follow(false)
	var base:=audit()
	var natural:=world.get_macro_catchment_summary()
	check(base.edited_hydro_cells==0 and natural.void_captured_m2==0,"初态并非天然")
	var stem:=output.trim_suffix(".json")
	var terrain:=stem+".zmte"
	var state:=stem+".zhws"
	var old:=stem+"-natural.zhws"
	check(world.save_dynamic_water_file(old) and FileAccess.get_file_as_bytes(old).decode_u32(4)==1,"原态未保留 v1")
	var x: float=peak.x
	var z: float=peak.z
	check(world.macro_cut_top(x-50,z-50,x+50,z+50,peak.level),"实峰削顶失败")
	var summit:=audit()
	var after:=world.get_macro_catchment_summary()
	report.summit=summit
	check(summit.edited_hydro_cells==1 and summit.terrain_removed_snow_m3>0 and
		after.columns.size()==1 and summit.hydro_effective_area_delta_m2<0,"局地产流列、积雪移除或有效面积不符")
	if after.columns.is_empty(): return
	var col: Dictionary=after.columns[0]
	report.peak=col
	check(absf(col.precipitation_scale-peak.scale)<1.e-7 and absf(col.warming_c-peak.warming)<1.e-7 and
		absf(col.runoff_ratio-peak.r1)<1.e-7 and col.runoff_ratio<col.source_runoff_ratio,"核心与运行时气候不一致")
	x=river.x
	z=river.z
	check(world.macro_punch(x-8,z-8,x+8,z+8),"支流断口凿穿失败")
	var punched:=audit()
	var catchments:=world.get_macro_catchment_summary()
	var r: Dictionary=catchments.owners[int(river.river)]
	var balance: float=catchments.land_m2+catchments.lake_m2+catchments.removed_m2-natural.land_m2-natural.lake_m2
	check(punched.edited_hydro_cells>1 and punched.terrain_removed_subsurface_m3>0 and
		r.effective_delta_m2<0 and catchments.void_captured_m2>0 and absf(balance)<1.e-5 and
		absf(catchments.effective_m2-natural.effective_m2-punched.hydro_effective_area_delta_m2)<1.e-4,"天窗未截流或归属面积不闭合")
	report.catchment={"reach":r,"void_captured_m2":catchments.void_captured_m2,"total_error_m2":balance,
		"removed_m2":catchments.removed_m2,"effective_m2":catchments.effective_m2,"columns":catchments.columns}
	await display_columns()
	print("B1 summit ",col," capture=",catchments.void_captured_m2," area_error=",balance)
	var deadline:=Time.get_ticks_usec()+90000000
	clock.set_target_rate(5.)
	var active:=punched
	while active.sim_time_s-punched.sim_time_s<1. and Time.get_ticks_usec()<deadline:
		await process_frame
		active=audit()
		if not report.failures.is_empty(): break
	clock.set_target_rate(0.)
	await process_frame
	active=audit()
	check(active.sim_time_s>punched.sim_time_s and active.hydro_column_supply_m3>0,"改地列没有向水面供水")
	report.active=active
	if not report.failures.is_empty(): return
	var columns: Array=world.get_macro_catchment_summary().columns
	check(world.save_macro_terrain_file(terrain) and world.save_dynamic_water_file(state),"配套双档写入失败")
	var raw:=FileAccess.get_file_as_bytes(state)
	check(raw.size()>12 and raw.decode_u32(4)==2,"有改地列未采用 ZHWS v2")
	raw[-1]=raw[-1]^1
	var bad:=stem+"-bad.zhws"
	var file:=FileAccess.open(bad,FileAccess.WRITE)
	file.store_buffer(raw)
	file.close()
	var rejected:=not world.load_dynamic_water_file(bad)
	check(rejected and audit().revision==active.revision and world.get_macro_catchment_summary().columns==columns,"坏档污染状态")
	check(world.macro_clear_all() and audit().edited_hydro_cells==0 and not world.load_dynamic_water_file(state),"错地形水情未拒绝")
	check(world.load_macro_terrain_file(terrain) and world.load_dynamic_water_file(state),"恢复配套文件失败")
	var restored:=await resumed(active.window_id)
	var same: bool=world.get_macro_catchment_summary().columns==columns
	check(same and restored.sim_time_s==active.sim_time_s and restored.current_m3==active.current_m3 and
		restored.terrain_removed_snow_m3==active.terrain_removed_snow_m3 and
		restored.terrain_removed_subsurface_m3==active.terrain_removed_subsurface_m3,"恢复水量或局地列不一致")
	report.archive={"bad_rejected":rejected,"same_columns":same,"zhws_bytes":raw.size(),
		"zmte_bytes":FileAccess.get_file_as_bytes(terrain).size(),"restored":restored}
	check(world.catchup_dynamic_water(60.),"离岛续算未启动")
	var final:=await resumed(restored.window_id)
	check(absf(final.sim_time_s-restored.sim_time_s-60.)<1.e-8 and
		final.hydro_column_supply_m3>restored.hydro_column_supply_m3,"离岛没有接续局地库存")
	report.final=final
	report.static_revision_delta=final.body_water_revision-body_revision
	report.max_surface_scaled_e16=worst_surface*1.e16
	report.max_column_scaled_e16=worst_column*1.e16
	print("B1 replay stock=",same," delta=",final.sim_time_s-active.sim_time_s," supply=",final.hydro_column_supply_m3)


func run() -> void:
	root.size=Vector2i(1280,720)
	if output.is_empty() or DisplayServer.get_name()!="headless" or physical==OS.get_cmdline_user_args().has("--phase6"):
		quit(2)
		return
	clock=root.get_node("GameClock") as WorldClock
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn")!=OK:
		quit(2)
		return
	while not current_scene: await process_frame
	world=current_scene.get_node("World") as World
	var review:=current_scene.get_node("Review")
	opening=clock.get_calendar_day()
	if physical: (root.get_node("DeveloperTools") as DevTools).set_speed(0)
	var end:=Time.get_ticks_usec()+90000000
	while Time.get_ticks_usec()<end:
		await process_frame
		if world.is_loaded() and current_scene.can_process() and (not physical or world.get_dynamic_water_stats().ready): break
	check(world.has_dynamic_water()==physical and clock.day_seconds==(86400. if physical else 2400.),"样板未隔离")
	body_revision=world.get_dynamic_water_stats().body_water_revision
	if physical and report.failures.is_empty():
		await verify_dynamic(review)
	elif not physical:
		var t:=clock.get_calendar_day()
		await physics_frame
		await physics_frame
		check(clock.get_calendar_day()>t and world.get_macro_catchment_summary().is_empty() and
			not world.has_node("DynamicWater") and world.get_macro_terrain_stats().chunk_count==0,"阶段六旧日历或水情异常")
	var quiet:=0
	end=Time.get_ticks_usec()+60000000
	while quiet<4 and Time.get_ticks_usec()<end:
		await physics_frame
		await process_frame
		quiet=quiet+1 if world.get_pending_count()==0 else 0
	check(quiet==4,"流式任务未清空")
	if physical and report.failures.is_empty():
		var tally:=inventory(audit().static_water_clip)
		report.scene=tally
		var falls: Dictionary=tally.groups.waterfalls
		check(falls.triangles<=3500 and falls.shadows==0 and falls.calls==1 and tally.in_range_triangles<=4500000,
			"瀑布或场景超预算")
	review=null
	last_static_node=null
	static_materials.clear()
	await physics_frame
	current_scene.queue_free()
	await process_frame
	await physics_frame
	await process_frame
	report.retired=not is_instance_valid(world)
	check(report.retired and clock.day_seconds==2400. and not clock.is_external_pace(),"退场异常")
	world=null
	await physics_frame
	await process_frame
	finish_b1.call_deferred()


func finish_b1() -> void:
	report.ok=report.failures.is_empty()
	var f:=FileAccess.open(output,FileAccess.WRITE)
	f.store_string(JSON.stringify(report,"\t",true,true)+"\n")
	f.close()
	print("phase2b1 ",report.mode," ok=",report.ok)
	quit(0 if report.ok else 1)
