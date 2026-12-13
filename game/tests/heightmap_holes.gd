# GodotPhysics3D 4.4 空洞能力探针。--headless --script res://tests/heightmap_holes.gd
# 中央 3×3 个 NaN 顶点。16 m 改地槽按矩形交接，四角不能残留半格碰撞。
extends SceneTree

func _initialize() -> void:
	call_deferred("probe")

func probe() -> void:
	var floor_body := StaticBody3D.new()
	var cs := CollisionShape3D.new()
	var map := HeightMapShape3D.new()
	map.map_width = 17
	map.map_depth = 17
	var data := PackedFloat32Array()
	data.resize(17 * 17)
	for z in range(7, 10):
		for x in range(7, 10):
			data[z * 17 + x] = NAN
	map.map_data = data
	cs.shape = map
	floor_body.add_child(cs)
	root.add_child(floor_body)
	var probes := []
	for x in [-5., -2.5, 0., 2.5, 5.]:
		var body := CharacterBody3D.new()
		var collider := CollisionShape3D.new()
		var capsule := CapsuleShape3D.new()
		capsule.radius = .35
		capsule.height = 1.8
		collider.shape = capsule
		collider.position.y = .9
		body.add_child(collider)
		body.position = Vector3(x, .5, 0)
		body.collision_layer = 4
		body.collision_mask = 1
		root.add_child(body)
		probes.append(body)
	await physics_frame
	var space := floor_body.get_world_3d().direct_space_state
	var incorrect := 0
	var hits := 0
	var corners := 0
	for z in range(-28, 28):
		for x in range(-28, 28):
			var p := Vector3((x+.5)/4., 0, (z+.5)/4.)
			# 连同四角一起检查，避免角落半个三角与补丁重叠。
			var hit := space.intersect_ray(PhysicsRayQueryParameters3D.create(p+Vector3.UP, p+Vector3.DOWN, 1))
			hits += int(not hit.is_empty())
			if (not hit.is_empty()) != (max(abs(p.x), abs(p.z)) > 2) or (hit and not hit.position.is_finite()):
				incorrect += 1
				if 1 < abs(p.x) and abs(p.x) < 2 and 1 < abs(p.z) and abs(p.z) < 2 and hit:
					corners += 1
	var failed := 0
	var heights := []
	for step in 60:
		for body in probes:
			body.velocity = Vector3(0, -4, 0)
			body.move_and_slide()
		await physics_frame
	for body in probes:
		heights.append(body.position.y)
		if not body.position.is_finite() or body.is_on_floor() != (abs(body.position.x) > 2) or (
				abs(body.position.x) < 2 and body.position.y > -3):
			failed += 1
	print(JSON.stringify({"rays":3136, "hits":hits, "wrong":incorrect, "feet_y":heights, "wrong_motion":failed,
		"supports_nan_holes":failed == 0 and incorrect == 0}))
	# 4.4 角格残面走规则格回退。引擎升级后若精确支持矩形洞，重新审查该分支。
	quit(int(failed > 0 or incorrect != corners or corners == 0))
