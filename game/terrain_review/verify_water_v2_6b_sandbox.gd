extends SceneTree
## 独立淡水摄影场。场地只消费生产帧的上传缓冲和输入地形，不在脚本中生成任何水面。
const SIZE := Vector2i(1280, 720)
const SHADERS := {"DynamicWater": preload("res://shaders/island_water.gdshader"),
	"WaterField": preload("res://shaders/island_water.gdshader"),
	"Waterfalls": preload("res://shaders/waterfall.gdshader"),
	"WaterfallMist": preload("res://shaders/waterfall_mist.gdshader")}
const LAKE := [[-28.0, 4.0], [0.0, 12.0], [32.0, 16.0]]
var report := {"failures": [], "scenes": [], "shots": [], "white_limit": 0.05, "roi_max": null}
var out_dir := ProjectSettings.globalize_path("res://../build/water-v2-6b-verification/sandbox").simplify_path()
var render := false
var camera: Camera3D
var light: DirectionalLight3D
var environment: WorldEnvironment
var coverage: Texture2DArray
var current: Dictionary
var water_triangles := PackedVector3Array()
var camera_checks := 0
var started := Time.get_ticks_msec()


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--out-dir="):
			out_dir = arg.trim_prefix("--out-dir=").simplify_path()
	if out_dir.is_empty() or DirAccess.make_dir_recursive_absolute(out_dir) != OK:
		printerr("无法建立审图输出目录 ", out_dir)
		quit(2)
		return
	render = DisplayServer.get_name() != "headless"
	report["mode"] = "vulkan" if render else "headless"
	report["gpu"] = RenderingServer.get_video_adapter_name() if render else null
	report["roi_status"] = "实拍" if render else "待 Vulkan 实拍，已检查投影范围与统计函数"
	run.call_deferred()


func expect(ok: bool, label: String) -> void:
	if not ok and not report.failures.has(label):
		report.failures.append(label)
		printerr("FAIL ", label)


func setup_light() -> void:
	camera = Camera3D.new()
	camera.near = 0.045
	camera.far = 2600.0
	camera.fov = 55.0
	root.add_child(camera)
	camera.current = true
	if not render:
		return
	root.size = SIZE
	root.content_scale_size = SIZE
	root.msaa_3d = Viewport.MSAA_4X
	var env := Environment.new()
	var sky := Sky.new()
	var atmosphere := ProceduralSkyMaterial.new()
	atmosphere.sky_top_color = Color("53799e")
	atmosphere.sky_horizon_color = Color("d4dee1")
	atmosphere.ground_horizon_color = Color("c4ced1")
	atmosphere.ground_bottom_color = Color("575a58")
	atmosphere.sun_angle_max = 4.5
	sky.sky_material = atmosphere
	env.sky = sky
	env.background_mode = Environment.BG_SKY
	env.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
	env.reflected_light_source = Environment.REFLECTION_SOURCE_SKY
	env.ambient_light_energy = 0.78
	env.tonemap_mode = Environment.TONE_MAPPER_ACES
	env.fog_enabled = true
	env.fog_density = 0.00044
	environment = WorldEnvironment.new()
	environment.environment = env
	root.add_child(environment)
	light = DirectionalLight3D.new()
	light.shadow_enabled = true
	light.directional_shadow_max_distance = 220.0
	light.light_angular_distance = 0.53
	root.add_child(light)
	RenderingServer.global_shader_parameter_set("water_time", 7.25)
	RenderingServer.global_shader_parameter_set("wx_wind", Vector4(2.3, -0.7, 0.1, 0))
	# 独立场没有异步缺页。沿用生产覆盖图的 4×4 纹理页和一圈边界。
	var layers: Array[Image] = []
	for k in 16:
		var tile := Image.create(106, 106, false, Image.FORMAT_RGBA8)
		tile.fill(Color(0, 0, 1, 0))
		layers.append(tile)
	coverage = Texture2DArray.new()
	expect(coverage.create_from_images(layers) == OK, "覆盖纹理")


func scan(data: Dictionary, course: int, grade: int) -> void:
	var row := {"course": course, "grade": grade, "triangles": {}, "draws": 0, "bad": 0,
		"bad_normals": 0, "seams": 0, "shell_edges": 0, "shell_thickness": 0.0, "white_roi": null}
	for key in ["build_ms", "joints", "runs", "curtains", "slugs", "pulses", "rock_stops", "flow", "drop"]:
		row[key] = data[key]
	var shell := {}
	var pairs := {}
	var water := {}
	var lip := {}
	var eye := INF
	var wet := 0
	var bridge := 0
	var pulse_samples := 0
	var widest_mist := 0.0
	var tip := 0.0
	var widest_core := 0.0
	water_triangles.clear()
	for name in SHADERS:
		if not data.has(name):
			continue
		var mesh: ArrayMesh = data[name]
		var a := mesh.surface_get_arrays(0)
		var pos: PackedVector3Array = a[Mesh.ARRAY_VERTEX]
		var normal: PackedVector3Array = a[Mesh.ARRAY_NORMAL]
		var col: PackedFloat32Array = a[Mesh.ARRAY_CUSTOM0]
		var flags: PackedFloat32Array = a[Mesh.ARRAY_CUSTOM1]
		var uv: PackedVector2Array = a[Mesh.ARRAY_TEX_UV]
		var ids: PackedInt32Array = a[Mesh.ARRAY_INDEX]
		var flight: bool = name in ["Waterfalls", "WaterfallMist"]
		expect(normal.size() == pos.size() and flags.size() == 4 * pos.size() and col.size() == flags.size(), "上传格式")
		row.triangles[name] = ids.size() / 3
		row.draws += 1
		for i in range(0, ids.size(), 3):
			var u := ids[i]
			var v := ids[i + 1]
			var w := ids[i + 2]
			var n := (pos[w] - pos[u]).cross(pos[v] - pos[u])
			var valid := n.is_finite() and n.length_squared() > 0
			if not flight:
				valid = valid and n.y > 0 and maxf(col[4*u+3], maxf(col[4*v+3], col[4*w+3])) >= 0.02
			if not valid:
				row.bad += 1
			for j in 3:
				var k := ids[i+j]
				var p := pos[k]
				var q := pos[ids[i+(j+1)%3]]
				if not normal[k].is_finite() or absf(normal[k].length()-1.0) > 0.001:
					row.bad_normals += 1
				var at: Vector3 = p + data.origin
				if not flight:
					water[p] = true
					water_triangles.append(at)
					if course == 1 and col[4*k+3] > 0.055 and col[4*k+3] < 0.065:
						wet += 1
					if course == 2:
						eye = minf(eye, Vector2(at.x, at.z).length())
				elif int(flags[4*k]) == 3:
					if flags[4*k+2] > 0:
						widest_mist = maxf(widest_mist, col[4*k+3])
				elif int(flags[4*k]) == 1:
					if flags[4*k+3] >= 3 and flags[4*k+3] <= 4:
						pulse_samples += 1
					if course == 3:
						widest_core = maxf(widest_core, absf(at.x - (1.0 if grade == 0 else 0.0)))
						tip = maxf(tip, flags[4*k+3]-1.0)
						var edge := [p,q] if p < q else [q,p]
						shell[edge] = shell.get(edge, 0) + 1
						if pairs.has(uv[k]):
							row.shell_thickness = maxf(row.shell_thickness, p.distance_to(pairs[uv[k]]))
						else:
							pairs[uv[k]] = p
						if uv[k].y == 0 and at.y == 0:
							lip[p] = true
					if course == 4 and (absf(p.x-q.x) > 16 or (at.x < -18 and at.y < -24.001 and at.z > 6 and at.z < 8)):
						bridge += 1
	for edge in shell:
		if shell[edge] != 2:
			row.shell_edges += 1
	for p in lip:
		if not water.has(p):
			row.seams += 1
	expect(row.bad == 0 and row.bad_normals == 0 and not water.is_empty(), "几何与法线 %d/%d" % [course,grade])
	match course:
		1:
			row["thin_samples"] = wet
			expect(wet > 0, "6 cm 窄槽")
		2:
			row["eye_radius"] = eye
			expect(eye > 0.0 and eye < 6.0 and data.curtains == 2 and data.slugs == 1, "深孔三态与开放气眼")
		3:
			row["core_half_width"] = widest_core
			row["mist_half_width"] = widest_mist
			row["end_fade"] = tip
			expect(widest_core > [1.0,2.0,4.0][grade] and widest_mist > widest_core and tip >= 0.999, "液核展宽、雾裙和末端羽化 %d" % grade)
			expect(row.shell_thickness > 0 and row.shell_edges == 0 and row.seams == 0 and lip.size() >= 2 and data.joints > 0, "翻唇、闭壳 %d" % grade)
		4:
			row["bridges"] = bridge
			row["pulse_samples"] = pulse_samples
			expect(data.pulses == 3 and pulse_samples > 0, "脉冲实体与拖尾")
			expect(data.curtains == 1 and data.slugs == 0 and data.joints == data.banks + 1 and data.runs == 4 and data.rock_stops > 0 and bridge == 0, "接岸水幕、脉冲与防穿岩")
	report.scenes.append(row)
	print("6B ", row)


# 连续床面的 25 cm 采样由 C++ 和审图地形共用。其余场地保留输入格心。
func fine_height(x: float, z: float) -> float:
	var heights: PackedFloat32Array = current.detail
	return heights[roundi((z+48.0)*4.0)*129+roundi((x+16.0)*4.0)]


func camera_clearance(eye: Vector3) -> Dictionary:
	var result := {"land": false, "ground_m": null, "water_m": null, "clearance_m": null}
	var i := floori((eye.x+256.0)*0.5)
	var j := floori((eye.z+256.0)*0.5)
	var k := 256*j+i
	result.land = i >= 0 and i < 256 and j >= 0 and j < 256 and current.land[k] != 0
	var ground: float = current.bed[k] if result.land else -INF
	if result.land and current.has("detail") and absf(eye.x) <= 16.0 and absf(eye.z) <= 48.0:
		# 保守取相机所在小格的最高角点。
		var x := floorf(eye.x*4.0)*0.25
		var z := floorf(eye.z*4.0)*0.25
		ground = -INF
		for a in [0.0,0.25]:
			for b in [0.0,0.25]:
				ground = maxf(ground, fine_height(minf(16.0,x+a),minf(48.0,z+b)))
	if result.land:
		result.ground_m = ground
		result["column_depth_m"] = current.depths[k]
	var high := ground
	# 以最终上传三角形求水位，可覆盖凹面及非整数机位。
	for t in range(0,water_triangles.size(),3):
		var a := water_triangles[t]
		var u := water_triangles[t+1]-a
		var v := water_triangles[t+2]-a
		var q := eye-a
		var det := u.x*v.z-u.z*v.x
		if det <= 0.0:
			continue
		var s := (q.x*v.z-q.z*v.x)/det
		var r := (u.x*q.z-u.z*q.x)/det
		if s >= -0.00001 and r >= -0.00001 and r+s <= 1.00001:
			var water_y := a.y+s*u.y+r*v.y
			high = maxf(high,water_y)
			result.water_m = water_y if result.water_m == null else maxf(water_y,result.water_m)
	if is_finite(high):
		result.clearance_m = eye.y-high
	return result


func detail_cell(st: SurfaceTool, noise: FastNoiseLite, start: Vector3) -> void:
	var rows := 1 if current.drop > 0 else 8
	for j in rows:
		for i in 8:
			var x := start.x+i*0.25
			var z := start.z+j*2.0/rows
			var u := x+0.25
			var v := z+2.0/rows
			var a := Vector3(x,fine_height(x,z),z)
			var b := Vector3(u,fine_height(u,z),z)
			var c := Vector3(u,fine_height(u,v),v)
			var d := Vector3(x,fine_height(x,v),v)
			rock_face(st,noise,a,b,c)
			rock_face(st,noise,a,c,d)


# 地表采自同一格网。洞沿和临空列直接落到崖壁，邻格共用角点，不在孔上方铺地。
func terrain(data: Dictionary) -> ArrayMesh:
	var bed: PackedFloat64Array = data.bed
	var land: PackedByteArray = data.land
	var st := SurfaceTool.new()
	st.begin(Mesh.PRIMITIVE_TRIANGLES)
	var corners := {}
	var noise := FastNoiseLite.new()
	noise.frequency = 0.35
	noise.seed = 6068
	for j in range(84,172):
		for i in range(84,172):
			var k := 256*j+i
			if not land[k]:
				continue
			var ring: Array[Vector3] = []
			for corner in [k,k+1,k+257,k+256]:
				if not corners.has(corner):
					var h := 0.0
					var count := 0
					for a in [corner,corner-1,corner-256,corner-257]:
						if land[a]:
							h += bed[a]
							count += 1
					corners[corner] = Vector3(2*(corner%256)-256,h/count,2*floori(float(corner)/256.0)-256)
				var p: Vector3 = corners[corner]
				if data.has("detail") and absf(p.x)<=16.0 and absf(p.z)<=48.0:
					p.y = fine_height(p.x,p.z)
				ring.append(p)
			var refine := data.has("detail") and ring[0].x >= -16.0 and ring[2].x <= 16.0 and ring[0].z >= -48.0 and ring[2].z <= 48.0
			if refine:
				detail_cell(st,noise,ring[0])
			for m in 4:
				var a := ring[m]
				var b := ring[(m+1)%4]
				var center := Vector3(2*i-255, bed[k], 2*j-255)
				if not refine:
					rock_face(st,noise,a,b,center)
				if land[k+[-256,1,256,-1][m]]:
					continue
				# 井角的两片岩壁必须共享完全相同的纵列，不能各沿面法线缩进留下亮缝。
				var prev := [a,b]
				for depth in [0.6,2.0,5.0,10.0,18.0,30.0,50.0,75.0,110.0,155.0,210.0,300.0,400.0,520.0]:
					var line: Array[Vector3] = []
					for p in [a,b]:
						var r: Vector3 = p - Vector3.UP * depth
						var relief := noise.get_noise_3dv(r)
						var recess := (0.55 + 0.45 * relief) * smoothstep(0.0,8.0,depth)
						if data.has("detail"):
							r.z -= recess
						line.append(r)
					rock_face(st,noise,prev[1],prev[0],line[0])
					rock_face(st,noise,prev[1],line[0],line[1])
					prev = line
	st.index()
	st.generate_normals()
	var mat := StandardMaterial3D.new()
	mat.vertex_color_use_as_albedo = true
	mat.roughness = 0.9
	mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	mat.uv1_triplanar = true
	mat.uv1_scale = Vector3.ONE * 0.29
	var rock := NoiseTexture2D.new()
	rock.noise = noise
	rock.seamless = true
	rock.as_normal_map = true
	rock.bump_strength = 1.8
	mat.normal_enabled = true
	mat.normal_texture = rock
	st.set_material(mat)
	return st.commit()


func rock_face(st: SurfaceTool, noise: FastNoiseLite, a: Vector3, b: Vector3, c: Vector3) -> void:
	for p in [a,b,c]:
		var grit := 0.5 + 0.5 * noise.get_noise_3dv(p)
		var clay := Color("353734").lerp(Color("82796a"),grit)
		var moss := smoothstep(0.2,2.5,p.y) * (0.64 + 0.24 * grit)
		var wet := 1.0 - smoothstep(-0.02,0.33,p.y)
		var occlusion := 0.42*smoothstep(1.0,17.0,-p.y) if not current.has("detail") else 0.0
		st.set_color(clay.lerp(Color("535c3c"),moss).darkened(wet*0.31+occlusion))
		st.add_vertex(p)


func mount(data: Dictionary) -> Node3D:
	var stage := Node3D.new()
	root.add_child(stage)
	var ground := MeshInstance3D.new()
	ground.mesh = terrain(data)
	stage.add_child(ground)
	for name in SHADERS:
		if not data.has(name):
			continue
		var view := MeshInstance3D.new()
		view.mesh = data[name]
		view.position = data.origin
		view.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
		var mat := ShaderMaterial.new()
		mat.shader = SHADERS[name]
		if name in ["DynamicWater","WaterField"]:
			mat.set_shader_parameter("water_refined", true)
			mat.set_shader_parameter("water_coverage_map", coverage)
		view.material_override = mat
		stage.add_child(view)
	return stage


func white_ratio(image: Image, rect: Rect2i) -> float:
	var count := 0
	for j in range(rect.position.y,rect.end.y):
		for i in range(rect.position.x,rect.end.x):
			var c := image.get_pixel(i,j)
			if minf(minf(c.r,c.g),c.b) >= 0.985:
				count += 1
	return float(count) / rect.get_area()


func shoot(label: String, eye: Vector3, focus: Vector3, radius := 0.0) -> void:
	var clearance := camera_clearance(eye)
	expect(clearance.clearance_m == null or clearance.clearance_m > camera.near, "机位低于地表或水面 " + label)
	if label == "01_shallow":
		expect(clearance.water_m != null and clearance.clearance_m >= 0.6 and absf(clearance.get("column_depth_m", 0.0)-0.06) < 0.001, "浅槽机位需在实水面之上")
	camera_checks += 1
	camera.position = eye
	camera.look_at(focus)
	var roi := Rect2i()
	if radius > 0.0:
		# 按孔口世界半径投影，不拿天空和远湖稀释孔缘过曝率。
		var f := SIZE.y * 0.5 / tan(deg_to_rad(camera.fov * 0.5))
		var scale := radius * f / eye.distance_to(focus)
		var half := Vector2i(mini(580, ceili(scale)), mini(320, ceili(scale*maxf(0.24,absf(camera.basis.z.y)))))
		roi = Rect2i(SIZE / 2 - half, half * 2)
		expect(roi.has_area() and Rect2i(Vector2i.ZERO,SIZE).encloses(roi), "ROI 投影 " + label)
	for elevation in [65.0,11.0]:
		var tag := label + ("_noon" if elevation > 20 else "_back11")
		var entry := {"view":tag, "sun_deg":elevation, "white_ratio":null,"camera":clearance}
		if radius > 0:
			entry["roi"] = [roi.position.x,roi.position.y,roi.size.x,roi.size.y]
		if render:
			var azimuth := (eye-focus) * Vector3(1,0,1)
			var sun := azimuth.normalized() * (1.0 if elevation > 20 else -1.0)
			sun.y = tan(deg_to_rad(elevation))
			light.look_at_from_position(focus+sun,focus)
			light.light_color = Color("fff5e1") if elevation > 20 else Color("ffd3a1")
			light.light_energy = 1.22 if elevation > 20 else 0.95
			await RenderingServer.frame_post_draw
			await RenderingServer.frame_post_draw
			var image := root.get_texture().get_image()
			expect(image.get_size() == SIZE, "实拍分辨率 " + tag)
			if image.get_size() == SIZE and radius > 0:
				var fraction := white_ratio(image,roi)
				entry.white_ratio = fraction
				report.roi_max = maxf(0.0 if report.roi_max == null else report.roi_max, fraction)
				expect(fraction < report.white_limit, "过曝 " + tag)
			expect(image.save_png(out_dir.path_join(tag + ".png")) == OK, "落盘 " + tag)
		report.shots.append(entry)


func run() -> void:
	expect(not render or RenderingServer.get_rendering_device() != null, "需要 Vulkan 渲染设备")
	var patch := Image.create(10,10,false,Image.FORMAT_RGB8)
	patch.fill(Color.BLACK)
	patch.set_pixel(2,2,Color.WHITE)
	expect(white_ratio(patch,Rect2i(0,0,5,5)) == 0.04, "ROI 计数自检")
	setup_light()
	for course in range(1,5):
		for grade in (3 if course == 3 else 1):
			var data := GroupWorld._water_review_for_test(course,grade)
			current = data
			scan(data,course,grade)
			var stage := mount(data) if render else null
			match course:
				1:
					await shoot("01_bend",Vector3(7,1.2,16),Vector3(2,0,2))
					await shoot("01_shallow",Vector3(2.75,1.75,-31),Vector3(-1.95,0.46,-25.75))
					await shoot("01_bank",Vector3(-4,2.1,-8),Vector3(5,0,6))
				2:
					for state in LAKE:
						var center := Vector3(state[0],0,0)
						var r: float = state[1] * 0.5
						var prefix := "02_%02dm_" % int(state[1])
						await shoot(prefix+"top",center+Vector3(0,4*r+6,0.27*r),center,r)
						await shoot(prefix+"oblique",center+Vector3(0,2*r+4,2*r+4),center,r)
						await shoot(prefix+"rim",center+Vector3(0,r*0.47+0.75,r*1.4),center,r)
				3:
					var h: float = data.drop
					var prefix := "03_%dm_" % int(h)
					await shoot(prefix+"full",Vector3(0,-0.42*h,1.18*h),Vector3(0,-0.49*h,0))
					await shoot(prefix+"lip",Vector3(5,1.6,7),Vector3(0,0,0))
					await shoot(prefix+"side",Vector3(11,-2.4,3),Vector3(0,-3,2))
					await shoot(prefix+"below",Vector3(8,-0.92*h,0.15*h+7),Vector3(0,-0.25*h,3))
				4:
					await shoot("04_shore",Vector3(26,18,30),Vector3(0,-5,-6))
					await shoot("04_under",Vector3(4,-34,20),Vector3(0,-6,-7))
					await shoot("04_pulse",Vector3(3,-19,52),Vector3(0,-19,2))
			if stage:
				stage.queue_free()
				await process_frame
	current = {}
	report["camera_checks"] = camera_checks
	report["ok"] = report.failures.is_empty()
	report["elapsed_ms"] = Time.get_ticks_msec()-started
	var file := FileAccess.open(out_dir.path_join("metrics.json"),FileAccess.WRITE)
	if file:
		file.store_string(JSON.stringify(report,"\t"))
		file.close()
	camera.queue_free()
	if render:
		light.queue_free()
		environment.queue_free()
	await process_frame
	await process_frame
	print("6B sandbox ",report.ok," frames=", report.shots.size(), " ms=",report.elapsed_ms)
	quit(0 if report.ok and file != null else 1)
