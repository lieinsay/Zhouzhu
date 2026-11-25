extends SceneTree
## 从剧情入口验证真角色、整岛查询、实际地面碰撞和原地切换水情。

var failures: Array[String] = []
var report := {}
var output := ""

func _initialize() -> void:
	call_deferred("run")

func check(ok: bool, detail: String) -> void:
	if not ok:
		failures.append(detail)
		push_error(detail)

func story_ready() -> bool:
	var deadline := Time.get_ticks_msec()+120000
	while Time.get_ticks_msec()<deadline:
		await physics_frame
		if current_scene and current_scene.scene_file_path=="res://world_seed42.tscn":
			var player=current_scene.get_node("Player")
			if current_scene.get_node("World").is_ready_at(player.global_position) and player.is_on_floor():
				return true
	return false

func source_check(session, selected: String) -> void:
	var world=current_scene.get_node("World")
	var clock=root.get_node("GameClock")
	var data: Dictionary=session.moments[selected]
	check(world.get_info().source.water_sha256==data.water_sha256,"实际场景没有加载当前水情 "+selected)
	check(world.get_info().source.surface_geometry_sha256==data.surface_geometry_sha256,"实际场景没有加载修正后的水面几何 "+selected)
	if data.get("ground_material_model","")!="":
		check(world.get_info().source.get("ground_material_model","")==data.ground_material_model,"地表岩土层与该水情包不一致 "+selected)
	var adjacent:Dictionary=world.get_river_at(data.neighbor_river_xz[0],data.neighbor_river_xz[1])
	check(adjacent.get("source_rivers",false) and not adjacent.get("source_snapshot",false),"邻岛没有使用原河网 "+selected)
	check(absf(float(clock.get_date().calendar_day)-(float(data.day)+float(data.hour)/24.))<.00001,"世界钟与源天气日期不符 "+selected)
	var worst_ground:=0.; var worst_water:=0.
	for check_point in data.probes:
		var ground: float=world.get_surface_height(check_point.x,check_point.z)
		var water: Dictionary=world.get_river_at(check_point.x,check_point.z)
		check(is_finite(ground),"源陆地没有可用地面 %s"%check_point)
		worst_ground=maxf(worst_ground,absf(ground-float(check_point.bed)))
		worst_water=maxf(worst_water,absf(float(water.get("depth",0.))-float(check_point.depth)))
	check(worst_ground<.015 and worst_water<.015,"床面/水深回读超差 %s %.5f %.5f"%[selected,worst_ground,worst_water])
	for sample in data.get("current_probes",[]):
		var river: Dictionary=world.get_river_at(sample.x,sample.z)
		if data.get("ground_material_model","")!="":
			check(river.has("ground_rock_fraction") and river.has("ground_fluvial_fraction"),"现场没有从床面读到岩土记录 "+selected)
		check(absf(float(river.get("depth",0.))-sample.depth_m)<.001,"现场水深与源值不符 "+selected)
		check(river.has("current_speed_m_s")==bool(sample.current_known),"流速观测标志与源值不符 "+selected)
		if sample.current_known and river.has("current_speed_m_s"):
			check(absf(float(river.current_x_m_s)-sample.x_m_s)<.0001 and absf(float(river.current_z_m_s)-sample.z_m_s)<.0001,"现场流速与源值不符 "+selected)
	var weather: Dictionary=world.get_weather_at(24790.,-32330.,float(data.probes[0].bed))
	var weather_file:=FileAccess.get_file_as_string("res://planet/seed42/groups/6068/weather.tsv")
	var weather_row:=PackedStringArray()
	for line in weather_file.split("\n",false):
		if line.begins_with(str(int(data.day)%336)+"\t"):
			weather_row=line.split("\t");break
	check(weather_row.size()>=8 and weather_row[3]==data.weather_label and absf(float(weather_row[1])-float(data.rain_mm))<.051,"所载年份的天气行与实测不一致 "+selected)
	report[selected]={"day":data.day,"hour":data.hour,"points":data.probes.size(),"ground_error_m":worst_ground,"water_error_m":worst_water,"source_weather":data.weather_label,"local_weather":weather.get("kind_name",""),"local_rain_mm_h":weather.get("precip_mm_h",0.)}

func switch_to(session, index: int) -> bool:
	var key:=InputEventKey.new();key.keycode=KEY_1+index;key.physical_keycode=key.keycode;key.alt_pressed=true;key.pressed=true
	Input.parse_input_event(key)
	var release:=key.duplicate() as InputEventKey;release.pressed=false;Input.parse_input_event(release)
	var deadline:=Time.get_ticks_msec()+120000
	while Time.get_ticks_msec()<deadline:
		await physics_frame
		if session.phase==session.PHASES[index] and not session.switching and current_scene and current_scene.scene_file_path==session.WORLD:
			var expected: Dictionary = session.moments[session.phase]
			var clock = root.get_node("GameClock")
			if clock.is_paused() and absf(clock.get_date().calendar_day-(expected.day+expected.hour/24.))<.00001:
				return true
	return false

func tap_key(code: Key) -> void:
	var key := InputEventKey.new()
	key.keycode = code
	key.physical_keycode = code
	key.pressed = true
	Input.parse_input_event(key)
	var release := key.duplicate() as InputEventKey
	release.pressed = false
	Input.parse_input_event(release)
	for i in 3: await process_frame

func check_weather_controls(session) -> void:
	var controls = root.get_node("DeveloperTools")
	var clock = root.get_node("GameClock")
	var before: Dictionary = current_scene.get_node("World").get_river_at(24790., -32330.)
	await tap_key(KEY_F6)
	check(controls.is_weather_open(), "F6 没有打开天气面板")
	if not controls.is_weather_open(): return
	await tap_key(KEY_1)
	check(controls.get_weather() == "clear", "天气面板数字键未切换到晴天")
	check(current_scene.get_node("Atmosphere").get_override().get("kind","")=="clear", "晴天天气没有传到实际大气节点")
	await tap_key(KEY_0)
	check(controls.get_weather()=="", "面板的自动天气没有恢复")
	await tap_key(KEY_1)
	await tap_key(KEY_UP)
	check(clock.get_date().day_of_year == 86, "天气面板没有拨动日期")
	await tap_key(KEY_P)
	check(not clock.is_paused(), "天气面板未恢复走时")
	await tap_key(KEY_F6)
	check(not controls.is_weather_open(), "天气面板没有关闭")
	await tap_key(KEY_F4)
	check(clock.is_fast_forward(), "F4 未开启快进")
	var now: Dictionary = current_scene.get_node("World").get_river_at(24790., -32330.)
	check(now.get("depth",0.) == before.get("depth",0.), "手工调天气改写了选定的水量快照")
	await switch_to(session,0)
	check(controls.get_weather() == "" and clock.is_paused() and not clock.is_fast_forward(), "重选当前水情没有回到记录的天气和时钟")
	check(absf(float(clock.get_date().calendar_day)-85.3125)<.00001, "重选当前水情没有恢复开局日期")
	report["weather_panel"] = {"manual_weather":"clear", "manual_day":86, "restored_day":clock.get_date().calendar_day}

func finish() -> void:
	report["failures"]=failures
	if not output.is_empty():
		var f=FileAccess.open(output,FileAccess.WRITE)
		if f: f.store_string(JSON.stringify(report,"  "))
	print("RIVER_ROAM_PROBE ",JSON.stringify(report))
	quit(0 if failures.is_empty() else 1)

func run() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--report="):output=arg.trim_prefix("--report=")
	var session=root.get_node("RiverRoam")
	change_scene_to_file("res://boot.tscn")
	if not await story_ready():
		check(false,"剧情出生点的角色与碰撞未就绪");finish();return
	var player=current_scene.get_node("Player")
	var initial: Vector3=player.global_position
	check(Vector2(initial.x-24790.,initial.z+32330.).length()<1.,"出生坐标不符")
	check(player.is_physics_processing() and player.is_controlled(),"角色未接受玩家输入")
	source_check(session,"opening")
	await check_weather_controls(session)
	Input.action_press("move_forward")
	for i in 45: await physics_frame
	Input.action_release("move_forward")
	for i in 5: await physics_frame
	var walked: Vector3=player.global_position
	report["walk_m"]=Vector2(initial.x-walked.x,initial.z-walked.z).length()
	check(report.walk_m>1.,"向前输入未带动角色")
	var dev=root.get_node("DeveloperTools")
	dev.set_god(true)
	Input.action_press("ascend")
	for i in 38: await physics_frame
	Input.action_release("ascend")
	var air: Vector3=player.global_position
	Input.action_press("sprint");Input.action_press("move_forward")
	for i in 100: await physics_frame
	Input.action_release("move_forward");Input.action_release("sprint")
	var flown: Vector3=player.global_position
	report["flight_m"]=Vector2(flown.x-air.x,flown.z-air.z).length()
	check(air.y>walked.y+5. and report.flight_m>128.,"飞行输入未跨过一个完整地块")
	dev.set_god(false)
	var visited: Array=[]
	var scene_id:=current_scene.get_instance_id()
	for target in [Vector2(26050.,-29150.),Vector2(29250.,-24650.),Vector2(22100.,-35300.)]:
		var world=current_scene.get_node("World");var y:float=world.get_surface_height(target.x,target.y)
		var spot:=Vector3(target.x,y+.4,target.y)
		world.set_focus(spot);world.prepare_at(spot,0.)
		player.global_position=spot;player.velocity=Vector3.ZERO
		for i in 30: await physics_frame
		var ray:=PhysicsRayQueryParameters3D.create(spot+Vector3.UP*15.,spot-Vector3.UP*15.,1)
		var hit:Dictionary=current_scene.get_world_3d().direct_space_state.intersect_ray(ray)
		check(not hit.is_empty() and world.is_ready_at(spot),"外谷地块或地面碰撞缺失 %s"%target)
		if not hit.is_empty():
			check(absf(hit.position.y-y)<.2,"外谷地面与碰撞高度不符 %s"%target)
		visited.append([target.x,target.y,y])
	report["visited_xzy"]=visited
	for i in [1,2,0]:
		var before: Vector3=current_scene.get_node("Player").global_position
		if not await switch_to(session,i):
			check(false,"水情切换超时 "+session.PHASES[i]);finish();return
		var after: Vector3=current_scene.get_node("Player").global_position
		check(current_scene.get_instance_id()==scene_id,"切换整岛水情重新加载了行星场景")
		check(Vector2(after.x-before.x,after.z-before.z).length()<1.,"切换水情后离开了原地点")
		source_check(session,session.PHASES[i])
	report["same_story_instance"]=current_scene.get_instance_id()==scene_id
	finish()
