extends SceneTree
## Vulkan 导演模式连续巡飞。三个视口共享同一 World3D、投影和帧：
## 1280×720 正常视口按需截取基线与缺陷；480×270 纯水与地形遮挡代理高速在线筛查，
## 全程平滑航线连飞无瞬移，规则先判通过/复核，零命中无需人工看图。
const WATER := 1 << 19
const SOLID := 1 << 18
const NORMAL := SOLID - 1
const NORMAL_SIZE := Vector2i(1280, 720)
const SIZE := Vector2i(480, 270)
const PINK := Color(1, 0, 1)
const LAKE := Vector2(45042, -19488)
const SHALLOW := Vector2(45202, -19786)
const RIVER := Vector2(23208, -34776)
const RIVER_BEND := Vector2(22900, -36560)
const LAYERS := ["L1_eye", "L2_wade", "L3_mid", "L4_high", "L5_cliff", "L6_under"]
const TYPES := ["terrain_pierce_water", "water_mesh_tear", "sky_spike", "bank_comb_stripes", "detached_shards", "under_island_plug"]
const SAMPLE_STRIDE := 18
const MIN_CLUSTER_PIXELS := 3

var out_dir: String
var terrain_package: String
var strict_mode := false
var world: World
var player: Player
var clock: WorldClock
var proxy_root: Node3D
var terrain_material: ShaderMaterial
var proxies := {}
var cameras: Array[Camera3D] = []
var views: Array[SubViewport] = []
var pilot: Camera3D
var route: String = "transit"
var focus: Vector3 = Vector3.ZERO
var cam_pos: Vector3 = Vector3.ZERO
var cam_look: Vector3 = Vector3.ZERO
var cam_foot: Vector2 = Vector2.ZERO
var cam_near: float = 0.2
var cam_ready := false
var tagged := 0
var stopping := false
var total_analyze_ms := 0.0
var max_analyze_ms := 0.0
var analyze_count := 0
var buf_regions := PackedByteArray()
var buf_used := PackedByteArray()
var buf_queue := PackedInt32Array()
var buf_first := PackedInt32Array()
var report := {
	"samples": [],
	"clusters": {},
	"baselines": {},
	"errors": [],
	"coverage": {},
	"hits": {},
	"subpixel_noise": {"water_mesh_tear": 0, "terrain_pierce_water": 0, "detached_shards": 0},
	"timing": {}
}


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--out-dir="):
			out_dir = arg.trim_prefix("--out-dir=").simplify_path()
		elif arg.begins_with("--terrain-package="):
			terrain_package = arg.trim_prefix("--terrain-package=").simplify_path()
		elif arg == "--strict":
			strict_mode = true
	if DisplayServer.get_name() == "headless" or RenderingServer.get_rendering_device() == null or \
			out_dir.is_empty() or terrain_package.is_empty() or not OS.get_cmdline_user_args().has("--hydro2"):
		printerr("需要 Vulkan、--hydro2、--terrain-package 和 --out-dir")
		quit(2)
		return
	if DirAccess.make_dir_recursive_absolute(out_dir) != OK:
		quit(2)
		return
	report.package = terrain_package
	report.gpu = RenderingServer.get_video_adapter_name()
	report.analysis_size = [SIZE.x, SIZE.y]
	report.normal_size = [NORMAL_SIZE.x, NORMAL_SIZE.y]
	for kind in TYPES:
		report.hits[kind] = 0
	var n := SIZE.x * SIZE.y
	buf_regions.resize(n)
	buf_used.resize(n)
	buf_queue.resize(n)
	buf_first.resize(SIZE.x)
	run.call_deferred()


func fail(reason: String) -> void:
	if not stopping:
		report.errors.append(reason)
		printerr(reason)
	stopping = true


func tag_water(node: Node) -> void:
	if not node is VisualInstance3D:
		return
	var label := str(node.name)
	if label.begins_with("River_") or label in ["DynamicWater", "WaterField", "Waterfalls", "WaterfallMist"]:
		var instance := node as VisualInstance3D
		if (instance.layers & WATER) == 0:
			tagged += 1
		instance.layers |= WATER


func hide_ui(node: Node) -> void:
	if node is CanvasLayer:
		(node as CanvasLayer).hide()
	elif node is Control:
		(node as Control).hide()


func register(node: Node) -> void:
	hide_ui(node)
	if stopping or not node is VisualInstance3D or node.get_parent() == proxy_root:
		return
	var instance := node as VisualInstance3D
	var label_name := str(node.name)
	var water := label_name.begins_with("River_") or label_name in ["DynamicWater", "WaterField", "Waterfalls", "WaterfallMist"]
	if water:
		tag_water(instance)
	else:
		instance.layers &= NORMAL
	if not node is MeshInstance3D or not world.is_ancestor_of(node):
		return
	var source := node as MeshInstance3D
	var label := str(source.get_parent().name)
	var material := source.get_active_material(0) as ShaderMaterial if source.mesh and source.mesh.get_surface_count() > 0 else null
	var terrain := material and material.shader and material.shader.resource_path.get_file() == "ground.gdshader"
	if not (terrain or label.begins_with("Tile_") or label.begins_with("Patch_") or label_name == "DynamicWaterDams"):
		return
	var id := source.get_instance_id()
	if proxies.has(id):
		return
	var proxy := MeshInstance3D.new()
	proxy.layers = SOLID
	proxy.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	proxy.physics_interpolation_mode = Node.PHYSICS_INTERPOLATION_MODE_OFF
	proxy.material_override = terrain_material
	proxy_root.add_child(proxy)
	proxies[id] = [source, proxy]
	source.tree_exiting.connect(func():
		if is_instance_valid(proxy):
			proxy.queue_free()
		proxies.erase(id)
	, CONNECT_ONE_SHOT)


func inventory(node: Node) -> void:
	register(node)
	for child in node.get_children():
		if child != proxy_root:
			inventory(child)


func setup() -> void:
	var tools := root.get_node("DeveloperTools") as DevTools
	tools.set_weather("clear") # F6 面板使用的视觉覆盖，不操作快捷栏。
	if tools.get_weather() != "clear":
		fail("晴天覆盖失败")
		return
	proxy_root = Node3D.new()
	current_scene.add_child(proxy_root)
	terrain_material = ShaderMaterial.new()
	terrain_material.shader = Shader.new()
	terrain_material.shader.code = """shader_type spatial;
render_mode unshaded, fog_disabled, cull_disabled, world_vertex_coords;
#include "res://shaders/planet_curve.gdshaderinc"
void vertex() { VERTEX = planet_visual(VERTEX); }
void fragment() { ALBEDO = vec3(1.0,0.0,1.0); }
"""
	world.child_entered_tree.connect(tag_water)
	inventory(root)
	node_added.connect(register)
	root.canvas_cull_mask = 0
	player.visible = false # 导演巡飞隐藏角色本体，避免靴子遮挡低位镜头。
	pilot = Camera3D.new()
	pilot.cull_mask = NORMAL
	pilot.physics_interpolation_mode = Node.PHYSICS_INTERPOLATION_MODE_OFF
	current_scene.add_child(pilot)
	pilot.make_current()
	var env := Environment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = PINK
	env.sky = null
	env.fog_enabled = false
	env.volumetric_fog_enabled = false
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color.WHITE
	env.ambient_light_energy = 0.65
	env.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	var specs := [[NORMAL, NORMAL_SIZE], [WATER, SIZE], [WATER | SOLID, SIZE]]
	for spec in specs:
		var mask: int = spec[0]
		var sz: Vector2i = spec[1]
		var vp := SubViewport.new()
		vp.size = sz
		vp.disable_3d = false
		vp.world_3d = world.get_world_3d()
		vp.canvas_cull_mask = 0
		vp.render_target_update_mode = SubViewport.UPDATE_DISABLED
		root.add_child(vp)
		var camera := Camera3D.new()
		camera.cull_mask = mask
		if mask != NORMAL:
			camera.environment = env
		camera.physics_interpolation_mode = Node.PHYSICS_INTERPOLATION_MODE_OFF
		vp.add_child(camera)
		camera.make_current()
		views.append(vp)
		cameras.append(camera)


func sync_terrain() -> int:
	var count := 0
	for pair in proxies.values():
		var source: MeshInstance3D = pair[0]
		var proxy: MeshInstance3D = pair[1]
		proxy.visible = source.is_visible_in_tree()
		if proxy.mesh != source.mesh:
			proxy.mesh = source.mesh
		proxy.global_transform = source.global_transform
		proxy.custom_aabb = source.custom_aabb
		if proxy.visible:
			count += 1
	return count


func keep(image: Image, relative: String) -> void:
	if image.save_png(out_dir.path_join(relative)) != OK:
		fail("写图失败 " + relative)


func index_results() -> void:
	report.tagged = tagged
	report.severe_hits = int(report.hits.bank_comb_stripes) + int(report.hits.sky_spike) + int(report.hits.under_island_plug)
	report.total_clusters = report.clusters.size()
	report.timing = {
		"analyze_samples": analyze_count,
		"avg_analyze_ms": snappedf(total_analyze_ms / maxf(1.0, float(analyze_count)), 0.01),
		"max_analyze_ms": snappedf(max_analyze_ms, 0.01)
	}
	var file := FileAccess.open(out_dir.path_join("patrol_report.json"), FileAccess.WRITE)
	if not file:
		fail("无法写入报告")
		return
	file.store_string(JSON.stringify(report, "\t", true, true) + "\n")
	file.close()
	var lines := PackedStringArray([
		"# 州渚导演模式纯水巡飞", "",
		"%s · 采样 %d 帧 · 严重告警 %d · 候选复核 %d 组 · 单次分析均值 %.1f ms（峰值 %.1f ms）" % [
			str(report.gpu), report.samples.size(), int(report.severe_hits), int(report.total_clusters),
			float(report.timing.avg_analyze_ms), float(report.timing.max_analyze_ms)], "",
		"品红表示背景，红色表示被实地表遮住的水，青色表示两视口可见水。仅当规则报出候选簇时才需人工看图复核。", "",
		"## 六层基线", ""
	])
	for label in report.baselines:
		lines.append("- [%s](%s)" % [label, report.baselines[label]])
	lines.append("\n## 分桶复核\n")
	if report.clusters.is_empty():
		lines.append("零候选告警，规则验收直接通过。\n")
	else:
		for key in report.clusters:
			var item: Dictionary = report.clusters[key]
			lines.append("### %s · %s\n" % [item.kind, item.layer])
			lines.append("落点 (%d, %d)，分析像素 %d，采样 %d\n" % [item.x, item.z, item.score, item.frame])
			for name in ["normal", "pure_water", "depth_diff"]:
				lines.append("![%s](%s/%s.png)" % [name, key, name])
			lines.append("")
	file = FileAccess.open(out_dir.path_join("index.md"), FileAccess.WRITE)
	if file:
		file.store_string("\n".join(lines))
		file.close()
	else:
		fail("无法写入索引")


func plane(pixel: Vector2, height: float) -> Vector3:
	var from := world.to_local(cameras[1].project_ray_origin(pixel))
	var dir := world.global_basis.inverse() * cameras[1].project_ray_normal(pixel)
	if absf(dir.y) < 0.00001:
		return Vector3.INF
	var t := (height - from.y) / dir.y
	return from + dir * t if t > 0.0 and t < 3000.0 else Vector3.INF


func supported(pixel: Vector2, min_depth: float = 0.08) -> bool:
	# 由一阶视线反投影再沿实测水头校正。孔心、内岛、陆地、浅滩和缺页不报穿床。
	var point := plane(pixel, focus.y)
	for _step in 3:
		if not point.is_finite():
			return false
		var q := world.get_river_at(point.x, point.z)
		if not q.get("land", false) or float(q.get("depth", 0.0)) < min_depth:
			return false
		var lv: float = q.level
		if absf(lv - point.y) < 0.06:
			var solid := world.get_surface_height(point.x, point.z)
			return is_finite(solid) and lv - solid >= min_depth
		point = plane(pixel, lv)
	return false


func supported_near(pixel: Vector2) -> bool:
	if supported(pixel, 0.02):
		return true
	for off in [Vector2(-1.5, 0.0), Vector2(1.5, 0.0), Vector2(0.0, -1.5), Vector2(0.0, 1.5)]:
		var p: Vector2 = pixel + off
		if p.x >= 0.0 and p.y >= 0.0 and p.x < SIZE.x and p.y < SIZE.y and supported(p, 0.02):
			return true
	return false


func hit(found: Array, kind: String, score: int, pixel: Vector2, box: Rect2i) -> void:
	var at := plane(pixel, focus.y)
	if not at.is_finite():
		at = focus
	var key := "%s_%d_%d" % [kind, floori(at.x / 64.0), floori(at.z / 64.0)]
	report.hits[kind] += 1
	found.append({
		"key": key,
		"frame": report.samples.size(),
		"kind": kind,
		"layer": route,
		"score": score,
		"x": at.x,
		"z": at.z,
		"box": [box.position.x, box.position.y, box.size.x, box.size.y]
	})


func mask_from(image: Image) -> PackedByteArray:
	if image.get_format() != Image.FORMAT_RGB8:
		image.convert(Image.FORMAT_RGB8)
	var rgb := image.get_data()
	var n := SIZE.x * SIZE.y
	var mask := PackedByteArray()
	mask.resize(n)
	for i in n:
		var base := 3 * i
		mask[i] = 0 if rgb[base] > 218 and rgb[base + 1] < 40 and rgb[base + 2] > 218 else 1
	return mask


func components(a: PackedByteArray, b: PackedByteArray, found: Array) -> void:
	# 连通域按像素分类。遮挡区必须完全位于 A 的内部，并在 B 中被水包围。
	var n := SIZE.x * SIZE.y
	for i in n:
		buf_regions[i] = 0 if a[i] == 0 else (1 if b[i] else 2)
	buf_used.fill(0)
	var sw := SIZE.x
	var sh := SIZE.y
	for i in n:
		if buf_used[i]:
			continue
		var mode := buf_regions[i]
		var head := 0
		var size := 1
		buf_queue[0] = i
		buf_used[i] = 1
		var left := sw
		var right := 0
		var top := sh
		var bottom := 0
		var border := false
		var shore := false
		var sx := 0.0
		var sy := 0.0
		while head < size:
			var k := buf_queue[head]
			head += 1
			var x := k % sw
			var y := k / sw
			if x < left:
				left = x
			if x > right:
				right = x
			if y < top:
				top = y
			if y > bottom:
				bottom = y
			sx += x
			sy += y
			if x == 0 or x == sw - 1 or y == 0 or y == sh - 1:
				border = true
			if x > 0:
				var j := k - 1
				if buf_regions[j] != mode:
					if buf_regions[j] == 0 or (mode == 0 and buf_regions[j] == 2):
						shore = true
				elif not buf_used[j]:
					buf_used[j] = 1
					buf_queue[size] = j
					size += 1
			if x + 1 < sw:
				var j := k + 1
				if buf_regions[j] != mode:
					if buf_regions[j] == 0 or (mode == 0 and buf_regions[j] == 2):
						shore = true
				elif not buf_used[j]:
					buf_used[j] = 1
					buf_queue[size] = j
					size += 1
			if y > 0:
				var j := k - sw
				if buf_regions[j] != mode:
					if buf_regions[j] == 0 or (mode == 0 and buf_regions[j] == 2):
						shore = true
				elif not buf_used[j]:
					buf_used[j] = 1
					buf_queue[size] = j
					size += 1
			if y + 1 < sh:
				var j := k + sw
				if buf_regions[j] != mode:
					if buf_regions[j] == 0 or (mode == 0 and buf_regions[j] == 2):
						shore = true
				elif not buf_used[j]:
					buf_used[j] = 1
					buf_queue[size] = j
					size += 1
		var w := right - left + 1
		var h := bottom - top + 1
		var box := Rect2i(left, top, w, h)
		var pixel := Vector2(sx / size, sy / size)
		if mode == 1:
			if route == "L6_under" and w >= 8 and h >= 8 and size > 0.90 * w * h and not border and w < 4 * h and h < 4 * w:
				hit(found, "under_island_plug", size, pixel, box)
			var ray := cameras[1].project_ray_normal(pixel)
			if ray.y > 0.08 and top < sh * 0.25 and h > maxi(12, 6 * w) and route != "L6_under":
				hit(found, "sky_spike", h, pixel, box)
			if not border and size <= 24 and route in ["L1_eye", "L2_wade", "L3_mid", "L4_high"]:
				var separate := true
				var margin := box.grow(3).intersection(Rect2i(Vector2i.ZERO, SIZE))
				for yy in range(margin.position.y, margin.end.y):
					for xx in range(margin.position.x, margin.end.x):
						if not box.has_point(Vector2i(xx, yy)) and a[yy * sw + xx]:
							separate = false
							break
					if not separate:
						break
				if separate and not supported_near(pixel):
					if size < MIN_CLUSTER_PIXELS:
						report.subpixel_noise.detached_shards += 1
					else:
						hit(found, "detached_shards", size, pixel, box)
		elif not border and not shore and route != "L6_under":
			var depth_req := 0.08 if mode == 0 else 0.14
			var submerged := supported(pixel, depth_req)
			for offset in [Vector2.LEFT, Vector2.RIGHT, Vector2.UP, Vector2.DOWN]:
				if not submerged:
					break
				submerged = supported(pixel + offset * Vector2(w * 0.5 + 1.0, h * 0.5 + 1.0), depth_req)
			if submerged:
				var kind := "water_mesh_tear" if mode == 0 else "terrain_pierce_water"
				if size < MIN_CLUSTER_PIXELS:
					report.subpixel_noise[kind] += 1
				else:
					hit(found, kind, size, pixel, box)


func comb(mask: PackedByteArray, vertical: bool, found: Array) -> void:
	# 相邻扫描线都出现至少五次规则的缺水，并且落点仍在实测湿区。
	var across := SIZE.y if vertical else SIZE.x
	var lines := SIZE.x if vertical else SIZE.y
	var previous := -1000
	for line in range(0, lines, 2):
		var last := 0
		var length := 0
		var period := 0
		var count := 0
		var best := -1
		for j in across:
			var k := j * SIZE.x + line if vertical else line * SIZE.x + j
			if mask[k] == 0:
				length += 1
				continue
			if length > 0 and length <= 4 and last > 0:
				var d := j - last
				count = count + 1 if d >= 2 and d <= 16 and absi(d - period) <= 1 else 0
				period = d
				if count >= 5:
					best = j - 1
					break
			if length > 0:
				last = j
			length = 0
		if best >= 0 and absi(best - previous) <= period:
			var pt := Vector2(line, best) if vertical else Vector2(best, line)
			if supported(pt):
				hit(found, "bank_comb_stripes", count * period, pt, Rect2i(Vector2i(pt), Vector2i.ONE))
		previous = best if best >= 0 else -1000


func skyline(a: PackedByteArray, b: PackedByteArray, found: Array) -> void:
	# 连在主水面上的细针不能靠连通域的总宽度识别。量两侧列共同的天际线。
	var sw := SIZE.x
	var sh := SIZE.y
	var limit_y := floori(sh * 0.45)
	buf_first.fill(sh)
	for x in sw:
		for y in limit_y:
			var i := y * sw + x
			if a[i] and b[i]:
				buf_first[x] = y
				break
	for x in range(5, sw - 5):
		var top := buf_first[x]
		var bottom := mini(buf_first[x - 4], buf_first[x + 4])
		if bottom >= sh or bottom - top < 18 or top > buf_first[x - 1] or top >= buf_first[x + 1]:
			continue
		if cameras[1].project_ray_normal(Vector2(x, top)).y <= 0.08:
			continue
		var length := 0
		for y in range(top, bottom):
			var i := y * sw + x
			if not a[i] or not b[i]:
				break
			length += 1
		if length >= 18:
			hit(found, "sky_spike", length, Vector2(x, top + length), Rect2i(x, top, 1, length))


func heatmap(a: PackedByteArray, b: PackedByteArray) -> Image:
	var pixels := PackedByteArray()
	pixels.resize(3 * a.size())
	for i in a.size():
		pixels[3 * i] = 0 if a[i] and b[i] else 255
		pixels[3 * i + 1] = 205 if b[i] else 0
		pixels[3 * i + 2] = 0 if a[i] and not b[i] else 255
	return Image.create_from_data(SIZE.x, SIZE.y, false, Image.FORMAT_RGB8, pixels)


func capture_normal() -> Image:
	cameras[0].global_transform = pilot.global_transform
	cameras[0].set_perspective(pilot.fov, pilot.near, pilot.far)
	views[0].render_target_update_mode = SubViewport.UPDATE_ONCE
	await RenderingServer.frame_post_draw
	return views[0].get_texture().get_image()


func sample_view() -> void:
	var solid_count := sync_terrain()
	if solid_count == 0 or tagged == 0:
		fail("缺少遮挡代理或水体")
		return
	for i in [1, 2]:
		cameras[i].global_transform = pilot.global_transform
		cameras[i].set_perspective(pilot.fov, pilot.near, pilot.far)
		views[i].render_target_update_mode = SubViewport.UPDATE_ONCE
	await RenderingServer.frame_post_draw
	var t0 := Time.get_ticks_usec()
	var pure := views[1].get_texture().get_image()
	var depth := views[2].get_texture().get_image()
	if pure.is_empty() or depth.is_empty():
		fail("Vulkan 回读失败")
		return
	var a := mask_from(pure)
	var b := mask_from(depth)
	var found: Array = []
	components(a, b, found)
	if route in ["L1_eye", "L2_wade", "L3_mid", "L4_high"]:
		skyline(a, b, found)
		comb(a, false, found)
		comb(a, true, found)
	var elapsed_ms := float(Time.get_ticks_usec() - t0) / 1000.0
	total_analyze_ms += elapsed_ms
	max_analyze_ms = maxf(max_analyze_ms, elapsed_ms)
	analyze_count += 1

	var need_baseline: bool = not report.baselines.has(route) and a.has(1) and b.has(1)
	var new_items: Array = []
	for item in found:
		var key: String = item.key
		if not report.clusters.has(key) or report.clusters[key].score < item.score:
			new_items.append(item)

	var normal: Image = null
	if need_baseline or not new_items.is_empty():
		normal = await capture_normal()
		if normal.is_empty():
			fail("正常视口回读失败")
			return
	if need_baseline:
		var path := route + "_baseline.png"
		keep(pure, path)
		keep(normal, route + "_normal.png")
		report.baselines[route] = path
	var diff: Image = null
	for item in new_items:
		var key: String = item.key
		if DirAccess.make_dir_recursive_absolute(out_dir.path_join(key)) != OK:
			fail("无法创建缺陷目录 " + key)
			return
		report.clusters[key] = item
		if not diff:
			diff = heatmap(a, b)
		keep(normal, key + "/normal.png")
		keep(pure, key + "/pure_water.png")
		keep(diff, key + "/depth_diff.png")
	var stats := world.get_dynamic_water_stats()
	var eye := world.to_local(pilot.global_position)
	var at := world.to_local(player.global_position)
	report.samples.append({
		"layer": route,
		"eye": [eye.x, eye.y, eye.z],
		"target": [focus.x, focus.y, focus.z],
		"player": [at.x, at.y, at.z],
		"window": stats.window_id,
		"time": stats.sim_time_s,
		"revision": stats.revision,
		"proxies": solid_count,
		"water_pixels": a.count(1),
		"visible_pixels": b.count(1),
		"hits": found.size(),
		"analyze_ms": snappedf(elapsed_ms, 0.1)
	})
	report.coverage[route] = int(report.coverage.get(route, 0)) + 1
	if not new_items.is_empty() or report.samples.size() % 12 == 0:
		print("Director ", route, " #", report.samples.size(), " ms=", snappedf(elapsed_ms, 0.1), " hits=", found.size())
	if not new_items.is_empty():
		index_results()


func place_player(pos: Vector2, y: float) -> void:
	player.velocity = Vector3.ZERO
	player.global_position = world.to_global(Vector3(pos.x, y, pos.y))


func apply_pose(eye: Vector3, look: Vector3, foot: Vector2, near_clip: float = 0.2) -> void:
	cam_pos = eye
	cam_look = look
	cam_foot = foot
	cam_near = near_clip
	focus = look
	cam_ready = true
	place_player(foot, maxf(eye.y, look.y + 1.65))
	pilot.global_position = world.to_global(eye)
	var target := world.to_global(look)
	var dir := target - pilot.global_position
	if dir.length_squared() < 0.0001:
		target = pilot.global_position + Vector3(0.0, 0.0, -1.0)
	var up := Vector3.FORWARD if absf(dir.normalized().y) > 0.995 else Vector3.UP
	pilot.look_at(target, up)
	pilot.set_perspective(70.0, near_clip, 60000.0)


func safe_cruise_y(x: float, z: float, y: float, clearance: float = 18.0) -> float:
	var h := world.get_surface_height(x, z)
	return maxf(y, h + clearance) if is_finite(h) else y


func wait_window(pos: Vector2, previous: int = -1, gentle_orbit: bool = true) -> void:
	var deadline := Time.get_ticks_msec() + 90000
	var base_eye := cam_pos
	var base_look := cam_look
	var tick := 0
	while not stopping and Time.get_ticks_msec() < deadline:
		if gentle_orbit and cam_ready:
			# 等待活跃窗就绪时保持细微平滑呼吸漂移，镜头不僵死。
			var angle := float(tick) * 0.03
			var sway := Vector3(sin(angle) * 0.45, cos(angle * 0.7) * 0.2, cos(angle) * 0.45)
			apply_pose(base_eye + sway, base_look, pos, cam_near)
			tick += 1
		await process_frame
		var s := world.get_dynamic_water_stats()
		if s.get("physics_failed", false) or s.get("render_failures", 0) > 0 or not s.follow_player:
			fail("物理、备料或跟随异常 " + str(s.get("render_error", "")))
			return
		if s.ready and s.revision > previous and pos.distance_to(Vector2(s.west_m + 256.0, s.north_m + 256.0)) <= 96.0:
			return
	if not stopping:
		fail("跟随超时 " + str(pos))


func level(pos: Vector2) -> float:
	var q := world.get_river_at(pos.x, pos.y)
	if not q.get("land", false):
		return NAN
	return float(q.get("level", world.get_surface_height(pos.x, pos.y)))


func transit_to(dst_eye: Vector3, dst_look: Vector3, dst_foot: Vector2,
		near_clip: float = 0.2, avoid_ground: bool = true, min_duration: float = 0.8) -> void:
	if stopping:
		return
	if not cam_ready:
		var intro_eye := dst_eye + Vector3(0.0, 12.0, 0.0)
		apply_pose(intro_eye, dst_look, dst_foot, near_clip)
	var src_eye := cam_pos
	var src_look := cam_look
	var src_foot := cam_foot
	var src_near := cam_near
	var dist := src_eye.distance_to(dst_eye)
	if dist < 1.5 and src_look.distance_to(dst_look) < 1.5:
		apply_pose(dst_eye, dst_look, dst_foot, near_clip)
		await wait_window(dst_foot)
		return
	var dur_s := clampf(min_duration + sqrt(dist) * 0.042, min_duration, 5.0)
	var frames := maxi(28, roundi(dur_s * 60.0))
	var lift := clampf(dist * 0.12, 3.0, 420.0) if avoid_ground else 0.0
	var mid_look := src_eye.lerp(dst_eye, 0.65) + Vector3(0.0, lift * 0.35, 0.0)
	if dist < 120.0:
		mid_look = src_look.lerp(dst_look, 0.5)
	for i in range(1, frames + 1):
		if stopping:
			return
		var t := float(i) / float(frames)
		var s := t * t * (3.0 - 2.0 * t)
		var eye := src_eye.lerp(dst_eye, s)
		eye.y += sin(PI * t) * lift
		if avoid_ground and t > 0.05 and t < 0.95:
			eye.y = safe_cruise_y(eye.x, eye.z, eye.y, 14.0 if dist > 160.0 else 2.2)
		var look_a := src_look.lerp(mid_look, s)
		var look_b := mid_look.lerp(dst_look, s)
		var look := look_a.lerp(look_b, s)
		var foot := src_foot.lerp(dst_foot, s)
		var nclip := lerpf(src_near, near_clip, s)
		apply_pose(eye, look, foot, nclip)
		await physics_frame
	await wait_window(dst_foot)


func fly_curve(layer: String, frames: int, near_clip: float, avoid_transit_ground: bool,
		pose_fn: Callable, stride: int = SAMPLE_STRIDE) -> void:
	if stopping:
		return
	var p0: Array = pose_fn.call(0.0)
	await transit_to(p0[0], p0[1], p0[2], near_clip, avoid_transit_ground)
	if stopping:
		return
	route = layer
	for i in range(frames + 1):
		if stopping:
			return
		var t := float(i) / float(frames)
		var s := t * t * (3.0 - 2.0 * t)
		var pose: Array = pose_fn.call(s)
		apply_pose(pose[0], pose[1], pose[2], near_clip)
		await physics_frame
		if i == 0 or i == frames or i % stride == 0:
			await wait_window(pose[2], -1, false)
			if not stopping:
				await sample_view()


func river_leg(center: Vector2, layer: String) -> void:
	var y := level(center)
	if not is_finite(y):
		# 先平飞靠近加载该区，再读取精确水位。
		var approx_h := safe_cruise_y(center.x, center.y, 1200.0, 40.0)
		await transit_to(Vector3(center.x, approx_h, center.y + 30.0), Vector3(center.x, approx_h - 35.0, center.y), center)
		y = level(center)
	if not is_finite(y):
		fail("缺失沿河测站 " + str(center))
		return
	var q := world.get_river_at(center.x, center.y)
	var tangent := Vector2(float(q.get("current_x_m_s", 0.0)), float(q.get("current_z_m_s", -1.0))).normalized()
	if tangent.length_squared() < 0.5:
		tangent = Vector2(0.0, -1.0)
	var normal := Vector2(-tangent.y, tangent.x)
	var height := 1.65
	var extent := 22.0
	var offset := 0.0
	if layer == "L2_wade":
		height = 0.28
		extent = 6.0
		for i in range(1, 97):
			var probe := center + normal * i * 0.25
			if world.get_river_at(probe.x, probe.y).get("depth", 0.0) < 0.10:
				break
			offset = 0.25 * i
	var start := center - tangent * extent + normal * offset
	var end := center + tangent * extent + normal * offset
	var y0 := level(start)
	var y1 := level(end)
	if not is_finite(y0):
		y0 = y
	if not is_finite(y1):
		y1 = y
	var gaze := tangent * 9.0 - normal * minf(2.0, offset)
	var p_from := Vector3(start.x, y0 + height, start.y)
	var p_to := Vector3(end.x, y1 + height, end.y)
	var l_from := Vector3(start.x + gaze.x, y0, start.y + gaze.y)
	var l_to := Vector3(end.x + gaze.x, y1, end.y + gaze.y)
	var near_clip := 0.025 if layer in ["L1_eye", "L2_wade"] else 0.2
	await fly_curve(layer, 150, near_clip, true, func(s: float) -> Array:
		return [p_from.lerp(p_to, s), l_from.lerp(l_to, s), start.lerp(end, s)]
	)


func orbit_mid(pos: Vector2, y: float, radius: float = 42.0, h0: float = 40.0, h1: float = 28.0,
		a0: float = 2.35, a1: float = 0.55) -> void:
	var target := Vector3(pos.x, y - 1.5, pos.y)
	await fly_curve("L3_mid", 162, 0.2, true, func(s: float) -> Array:
		var ang := lerpf(a0, a1, s)
		var h := lerpf(h0, h1, s)
		var eye := Vector3(pos.x + cos(ang) * radius, y + h, pos.y + sin(ang) * radius)
		var foot := Vector2(pos.x + cos(ang) * minf(radius, 34.0), pos.y + sin(ang) * minf(radius, 34.0))
		return [eye, target, foot]
	)


func dive_and_under(pos: Vector2, y: float, bank: Vector2, through_shaft: bool,
		outward: Vector2 = Vector2(-1.0, 1.0)) -> void:
	var column := world.get_geology_at(bank.x, y, bank.y)
	var floor_y := float(column.get("bottom_y", y))
	var top := Vector3(pos.x, floor_y, pos.y)
	var out_dir := outward.normalized() if outward.length_squared() > 0.01 else Vector2(-0.707, 0.707)
	var base_ang := atan2(out_dir.y, out_dir.x)
	if through_shaft:
		# 经由开放 32 m 竖孔中心平滑潜入岛底，避免穿插实岩且零瞬移。
		await transit_to(Vector3(pos.x, y + 14.0, pos.y), Vector3(pos.x, floor_y - 20.0, pos.y), bank, 0.2, false, 1.0)
		await transit_to(Vector3(pos.x, floor_y - 30.0, pos.y), Vector3(pos.x, floor_y - 60.0, pos.y), bank, 0.2, false, 1.6)
	else:
		# 沿崖外空域先平滑降到岛底以下再转入仰拍弧线，避免擦挂崖壁。
		var outside_drop := Vector3(pos.x + out_dir.x * 62.0, floor_y - 54.0, pos.y + out_dir.y * 62.0)
		await transit_to(outside_drop, top + Vector3(0.0, 8.0, 0.0), bank, 0.2, false, 1.4)
	var r := 58.0
	await fly_curve("L6_under", 144, 0.2, false, func(s: float) -> Array:
		var ang := lerpf(base_ang - 0.75, base_ang + 0.75, s)
		var h := lerpf(-64.0, -44.0, s)
		var eye := Vector3(top.x + cos(ang) * r, top.y + h, top.z + sin(ang) * r)
		var look := top + Vector3(0.0, lerpf(10.0, -8.0, s), 0.0)
		return [eye, look, bank.lerp(bank + Vector2(8.0, 0.0), s)]
	)
	if through_shaft:
		# 沿同一竖孔平滑升回湖面，保持航线完全闭合连续。
		await transit_to(Vector3(pos.x, floor_y - 26.0, pos.y), Vector3(pos.x, y, pos.y), bank, 0.2, false, 1.2)
		await transit_to(Vector3(pos.x, y + 26.0, pos.y + 18.0), Vector3(pos.x, y, pos.y), bank, 0.2, false, 1.6)
	else:
		# 仰拍完毕沿崖外拉升回高空再飞往下一处瀑布，绝不穿岛底岩层。
		var climb := Vector3(pos.x + out_dir.x * 66.0, y + 48.0, pos.y + out_dir.y * 66.0)
		await transit_to(climb, Vector3(pos.x, y, pos.y), bank, 0.2, false, 1.5)


func operation(pos: Vector2, kind: String) -> void:
	var approx_y := level(pos)
	if not is_finite(approx_y):
		approx_y = safe_cruise_y(pos.x, pos.y, 1200.0, 20.0) - 20.0
	await transit_to(Vector3(pos.x - 32.0, approx_y + 42.0, pos.y + 32.0), Vector3(pos.x, approx_y, pos.y), pos)
	if stopping:
		return
	var y := level(pos)
	if not is_finite(y):
		fail("缺失改地测站 " + str(pos))
		return
	clock.set_target_rate(0.0)
	var rev: int = world.get_dynamic_water_stats().revision
	var dam := 0
	var ok := false
	match kind:
		"dam":
			dam = world.add_dynamic_water_dam({
				"x": pos.x, "z": pos.y, "yaw_rad": 0.0, "length_m": 80.0, "thickness_m": 4.0,
				"gate_width_m": 12.0, "gate_open": 0.0, "crest_y_m": y + 6.0, "gate_sill_y_m": y - 2.0
			})
			ok = dam > 0
		"ditch":
			ok = world.macro_cut_top(pos.x - 4.0, pos.y - 2.0, pos.x + 42.0, pos.y + 2.0, y - 3.0)
		"pit":
			ok = world.macro_cut_bowl(pos.x + 8.0, pos.y, 14.0, 4.0)
		_:
			var r := 8.0 if kind == "shallow16" else 16.0
			ok = world.macro_punch(pos.x - r, pos.y - r, pos.x + r, pos.y + r)
			if ok and kind == "L":
				await wait_window(pos, rev)
				rev = world.get_dynamic_water_stats().revision
				ok = world.macro_punch(pos.x - 8.0, pos.y - 24.0, pos.x + 24.0, pos.y + 8.0)
	if not ok:
		fail("操作失败 " + kind)
		return
	await wait_window(pos, rev)
	clock.set_target_rate(1.0)
	await orbit_mid(pos, y)
	if dam:
		rev = world.get_dynamic_water_stats().revision
		if not world.update_dynamic_water_dam(dam, {"gate_open": 0.5}):
			fail("半开闸失败")
		await wait_window(pos, rev)
		await orbit_mid(pos, y, 42.0, 28.0, 38.0, 0.55, 2.35)
	if kind == "deep32":
		# 前锋真的到达岛底后再下潜仰拍。等待期间保持缓慢盘旋，不僵死画面。
		var bank := pos + Vector2(24.0, 0.0)
		var bottom: float = world.get_geology_at(bank.x, y, bank.y).bottom_y
		var start: float = world.get_dynamic_water_stats().sim_time_s
		var need_s := sqrt(2.0 * maxf(y - bottom + 70.0, 0.0) / 9.81)
		var end := Time.get_ticks_msec() + 150000
		var ang := 0.55
		clock.set_target_rate(10.0)
		while not stopping and world.get_dynamic_water_stats().sim_time_s - start < need_s:
			ang += 0.012
			var eye := Vector3(pos.x + cos(ang) * 40.0, y + 32.0, pos.y + sin(ang) * 40.0)
			apply_pose(eye, Vector3(pos.x, y - 2.0, pos.y), bank, 0.2)
			await physics_frame
			if Time.get_ticks_msec() >= end:
				fail("孔内射流下落超时")
				break
		clock.set_target_rate(1.0)
		if not stopping:
			await dive_and_under(pos, y, bank, true)
	rev = world.get_dynamic_water_stats().revision
	ok = world.remove_dynamic_water_dam(dam) if dam else world.macro_clear_all()
	if not ok:
		fail("恢复失败 " + kind)
	await wait_window(pos, rev)


func cliff(f: Dictionary) -> void:
	var n := Vector3(f.nx, 0.0, f.nz).normalized()
	var side := Vector3(-n.z, 0.0, n.x)
	var lip := Vector3(f.x, f.y, f.z)
	var anchor := lip - n * 24.0
	var foot := Vector2(anchor.x, anchor.z)
	# 一气呵成的 3D 环绕航线：崖顶俯视河瀑翻唇 → 侧翼顺飞 → 正面崖下雾帘，全程零跳切。
	await fly_curve("L5_cliff", 270, 0.2, true, func(s: float) -> Array:
		var eye: Vector3
		var look: Vector3
		if s < 0.35:
			var u := s / 0.35
			var p0 := lip + n * 16.0 - side * 14.0 + Vector3.UP * 36.0
			var p1 := lip + n * 16.0 + side * 42.0 + Vector3.UP * 8.0
			eye = p0.lerp(p1, u)
			look = lip - Vector3.UP * lerpf(6.0, 18.0, u)
		elif s < 0.72:
			var u := (s - 0.35) / 0.37
			var ang := lerpf(PI * 0.42, -PI * 0.28, u)
			eye = lip + (n * cos(ang) + side * sin(ang)) * 54.0 + Vector3.UP * lerpf(8.0, -24.0, u)
			look = lip - Vector3.UP * lerpf(18.0, 32.0, u)
		else:
			var u := (s - 0.72) / 0.28
			var p0 := lip + (n * cos(-PI * 0.28) + side * sin(-PI * 0.28)) * 54.0 - Vector3.UP * 24.0
			var p1 := lip + n * 58.0 - side * 30.0 - Vector3.UP * 40.0
			eye = p0.lerp(p1, u)
			look = lip - Vector3.UP * lerpf(32.0, 26.0, u)
		return [eye, look, foot]
	)
	await dive_and_under(Vector2(lip.x, lip.z), lip.y, foot, false, Vector2(n.x, n.z))


func run() -> void:
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn") != OK:
		quit(2)
		return
	while not current_scene:
		await process_frame
	world = current_scene.get_node("World") as World
	player = current_scene.get_node("Player") as Player
	clock = root.get_node("GameClock") as WorldClock
	clock.set_target_rate(0.0)
	var end := Time.get_ticks_msec() + 120000
	while not world.is_loaded() or not current_scene.can_process() or not world.get_dynamic_water_stats().get("ready", false):
		if Time.get_ticks_msec() >= end:
			fail("加载超时")
			break
		await process_frame
	if not stopping:
		var sites := world._water_geometry_for_test(true)
		var falls: Array = world.get_waterfall_stats().falls
		world.set_dynamic_water_follow(true)
		player.set_god_mode(true)
		setup()
		clock.set_target_rate(1.0)
		for pos in [RIVER_BEND, Vector2(22904, -36543), RIVER, Vector2(23750, -31710), Vector2(25422, -31421)]:
			await river_leg(pos, "L1_eye")
		await river_leg(RIVER, "L2_wade")
		var lake_y := level(LAKE)
		if not is_finite(lake_y):
			lake_y = safe_cruise_y(LAKE.x, LAKE.y, 1200.0, 20.0) - 20.0
		var lake_p := Vector3(LAKE.x, lake_y, LAKE.y)
		await fly_curve("L4_high", 360, 0.2, true, func(s: float) -> Array:
			var eye := (lake_p + Vector3(-680.0, 410.0, 48.0)).lerp(lake_p + Vector3(680.0, 410.0, 48.0), s)
			var look := (lake_p - Vector3(72.0, 0.0, 0.0)).lerp(lake_p + Vector3(72.0, 0.0, 0.0), s)
			var foot := (LAKE - Vector2(680.0, 0.0)).lerp(LAKE + Vector2(680.0, 0.0), s)
			return [eye, look, foot]
		)
		var fifth: Dictionary = sites.lakes[5]
		for op in [
			[LAKE, "deep32"],
			[Vector2(fifth.x, fifth.z), "lake5_32"],
			[LAKE, "L"],
			[SHALLOW, "shallow16"],
			[RIVER, "dam"],
			[RIVER, "ditch"],
			[RIVER, "pit"]
		]:
			await operation(op[0], op[1])
		for f in falls:
			if f.reach in [0, 4, 31]:
				await cliff(f)
	clock.set_target_rate(0.0)
	for label in LAYERS:
		if not report.baselines.has(label):
			fail("缺少有效基线 " + label)
	var severe := int(report.hits.bank_comb_stripes) + int(report.hits.sky_spike) + int(report.hits.under_island_plug)
	report.ok = report.errors.is_empty() and severe == 0 and (report.clusters.is_empty() if strict_mode else true)
	report.clean = report.errors.is_empty() and severe == 0 and report.clusters.is_empty()
	index_results()
	print("PATROL VERDICT: ", "CLEAN_PASS" if report.clean else ("PASS_WITH_REVIEW" if report.ok else "FAIL"),
		" samples=", report.samples.size(), " severe=", severe, " clusters=", report.clusters.size(),
		" subpixel=", report.subpixel_noise, " avg_ms=", report.timing.avg_analyze_ms, " max_ms=", report.timing.max_analyze_ms)
	if is_instance_valid(player):
		player.visible = true
	if node_added.is_connected(register):
		node_added.disconnect(register)
	for vp in views:
		vp.queue_free()
	current_scene.queue_free()
	await process_frame
	await physics_frame
	await process_frame
	quit(0 if report.ok else 1)
