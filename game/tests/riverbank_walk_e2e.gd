extends SceneTree
## Run with --headless --fixed-fps 60 --script res://tests/riverbank_walk_e2e.gd
## -- --terrain-package=.../game/groups/6068 --probe-output=<absolute report prefix>
## Reproducible camera-independent routes in the survey package, in metres (east, south).
# 新岸线加测。保留原轨迹，另取同向、横跨实际干湿边界的岸坡。
const SHORES := {
	"pool_shore":[Vector2(23213.84,-34760.32),Vector2(-.87,-.49)],
	"outlet_shore":[Vector2(23044.52,-35833.3),Vector2(-1.,.04)],
	"inlet_shore":[Vector2(23475.2,-34602.6),Vector2(1.,1.)]
}
const ROUTES := {
	"pool_bank":[Vector2(23215.8,-34763.8),Vector2(-.87,-.49)],
	"pool_bed":[Vector2(23220.0,-34769.8),Vector2(-.88,-.475)],
	"flat":[Vector2(23211.0,-34756.9),Vector2(-.87,-.49)],
	"outlet_bank":[Vector2(23045.0,-35821.3),Vector2(-1.,.04)],
	"inlet_bank":[Vector2(23495.2,-34582.6),Vector2(1.,1.)]
}
const FRAMES := 360
const STEP := 1.0 / 60.0
const MAX_GAP := 0.05
var world: World
var player: Player
var report := {"routes":{}, "jumps":[], "failures":[]}
var prefix := ""
var triangles := {}
var space: PhysicsDirectSpaceState3D

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, what: String) -> void:
	if not ok:
		report.failures.append(what)

func run() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--probe-output="):
			prefix = arg.trim_prefix("--probe-output=")
	var clock := root.get_node("GameClock") as WorldClock
	clock.paused = true
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn") != OK:
		quit(2)
		return
	while not current_scene:
		await process_frame
	player = current_scene.get_node("Player")
	world = current_scene.get_node("World")
	var review := current_scene.get_node("Review")
	while not (world.is_loaded() and current_scene.can_process()):
		await process_frame
	await process_frame
	space = player.get_world_3d().direct_space_state
	report.interpolation = is_physics_interpolation_enabled()
	report.physics = ProjectSettings.get_setting("physics/3d/physics_engine","DEFAULT")
	check(report.interpolation and Engine.physics_ticks_per_second == 60, "physics settings")
	for i in [0, 1, 2, 3]:
		await process_frame
		check(review.visit_station(i), "station %d" % i)
		check_jump("station %d" % (i+1))
	var routes := ROUTES.duplicate()
	if "--shore-routes" in OS.get_cmdline_user_args():
		routes.merge(SHORES)
	for label in routes:
		await walk(label, routes[label][0], routes[label][1].normalized())
	check(report.routes.size() == routes.size(),"missing routes")
	await check_modes()
	report.ok = report.failures.is_empty()
	if not prefix.is_empty():
		var file := FileAccess.open(prefix+".json",FileAccess.WRITE)
		file.store_string(JSON.stringify(report,"\t"))
		file.close()
	print(report.failures)
	current_scene.queue_free()
	await process_frame
	await process_frame
	quit(int(not report.ok))

func check_modes() -> void:
	for i in 40:
		await physics_frame
	var y := player.position.y
	Input.action_press("jump")
	await physics_frame
	Input.action_release("jump")
	for i in 10:
		await physics_frame
	report.jump_m = player.position.y-y
	check(report.jump_m > .2 and not player.is_on_floor(),"jump")
	for i in 90:
		await physics_frame
	check(player.is_on_floor(),"jump landing")
	player.set_carrying(true)
	var start := player.position
	Input.action_press("jump")
	Input.action_press("move_forward")
	for i in 60:
		await physics_frame
	Input.action_release("jump")
	Input.action_release("move_forward")
	report.carry_m = start.distance_to(player.position)
	check(player.is_on_floor() and report.carry_m > .7*player.carry_speed and report.carry_m <= player.carry_speed+.2,"carry")
	player.set_carrying(false)
	var dev := root.get_node("DeveloperTools")
	dev.toggle_god()
	check(player.is_god_mode(),"F3 on")
	y = player.position.y
	Input.action_press("ascend")
	for i in 15:
		await physics_frame
	Input.action_release("ascend")
	report.fly_m = player.position.y-y
	check(report.fly_m > .3,"flight")
	dev.toggle_god()
	check(not player.is_god_mode(),"F3 off")

func check_jump(label: String) -> void:
	# Immediately after the transaction, before another physics tick can hide trailing transforms.
	var errors := {}
	for node in [player, player.get_node("CameraPivot"), player.get_camera().get_parent(), player.get_camera()]:
		var pose: Transform3D = node.get_global_transform_interpolated()
		var actual: Transform3D = node.global_transform
		var distance := pose.origin.distance_to(actual.origin)
		errors[str(node.name)] = distance
		check(distance <= .001 and pose.basis.is_equal_approx(actual.basis), label+" "+str(node.name))
	var rid := player.get_rid()
	var body: Transform3D = PhysicsServer3D.body_get_state(rid,PhysicsServer3D.BODY_STATE_TRANSFORM)
	errors["physics"] = body.origin.distance_to(player.global_position)
	check(PhysicsServer3D.body_get_mode(rid) == PhysicsServer3D.BODY_MODE_KINEMATIC
		and errors.physics <= .001 and body.basis.is_equal_approx(player.global_basis),label+" physics")
	report.jumps.append({"label":label,"position_error_m":errors})

# Measure against installed visual triangles, not WorldTerrain's smooth analytic bed.
# Tile-local coordinates avoid subtracting almost equal world-space cross products.
func index_mesh(start: Vector2) -> void:
	triangles.clear()
	for tile in world.get_children():
		if not str(tile.name).begins_with("Tile_") or tile.get_child_count() < 2 or not tile.get_child(1) is StaticBody3D:
			continue
		var corner := Vector2(tile.position.x,tile.position.z)
		var local := start-corner
		if local.x < -35 or local.y < -35 or local.x > 163 or local.y > 163:
			continue
		var mesh: Mesh = tile.get_child(0).mesh
		var arrays := mesh.surface_get_arrays(0)
		var vs: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
		var ids: PackedInt32Array = arrays[Mesh.ARRAY_INDEX]
		for i in range(0,ids.size(),3):
			var a := vs[ids[i]]
			if abs(a.x-local.x) > 38. or abs(a.z-local.y) > 38.:
				continue
			var b := vs[ids[i+1]]
			var c := vs[ids[i+2]]
			var origin := Vector2(a.x,a.z)
			var u := Vector2(b.x,b.z)-origin
			var v := Vector2(c.x,c.z)-origin
			var det := u.cross(v)
			if det < 1.e-8:
				continue
			var tri := [corner,origin,a.y,u,v,det,b.y-a.y,c.y-a.y]
			for x in range(floori((corner.x+minf(a.x,minf(b.x,c.x)))/2),floori((corner.x+maxf(a.x,maxf(b.x,c.x)))/2)+1):
				for z in range(floori((corner.y+minf(a.z,minf(b.z,c.z)))/2),floori((corner.y+maxf(a.z,maxf(b.z,c.z)))/2)+1):
					var key := Vector2i(x,z)
					if not triangles.has(key):
						triangles[key] = []
					triangles[key].append(tri)

func visual(p: Vector2) -> float:
	for tri in triangles.get(Vector2i((p/2.).floor()),[]):
		var q: Vector2 = (p-tri[0])-tri[1]
		var s: float = q.cross(tri[4])/tri[5]
		var t: float = tri[3].cross(q)/tri[5]
		if s >= -1.e-5 and t >= -1.e-5 and s+t <= 1.00001:
			return tri[2]+tri[6]*s+tri[7]*t
	return NAN

func walk(label: String, start: Vector2, dir: Vector2) -> void:
	await process_frame
	check(current_scene.teleport_to(Vector3(start.x,0,start.y)), label+" teleport")
	check_jump(label)
	var deadline := Time.get_ticks_msec()+15000
	while world.get_pending_count() > 0 or not world.is_ready_at(player.position) or world.find_child("Landing_*",false,false):
		if Time.get_ticks_msec() > deadline:
			check(false,label+" timeout")
			return
		await process_frame
	for i in 30:
		await physics_frame
	index_mesh(start)
	print(label, " start ",player.position, " bins ",triangles.size())
	var stats := {"start":str(start),"dir":str(dir),"frames":FRAMES,"pops":0,"max_pop":0.0,
		"ghost_d":0,"max_depth":0.0,"bad_n":0,"vdrop":0,"min_speed":INF,"air":0,"max_slope":0.,
		"max_gap_m":0.,"max_gap_at":"","max_source_delta_m":0.,"miss":0,"max_wet":0.,"min_wet":INF,"shapes":{}}
	player.set_look_yaw(atan2(-dir.x,-dir.y))
	player.set_input_blocked(false)
	Input.action_press("move_forward")
	# Begin at normal cruise speed. Do not move or correct the player during the measured run.
	player.velocity = Vector3(dir.x,0.,dir.y)*player.walk_speed
	for i in FRAMES:
		var prev := player.position
		await physics_frame
		var p := player.position
		var delta := p-prev
		var speed := Vector2(delta.x,delta.z).dot(dir)/STEP
		if speed < .5*player.walk_speed or speed > 1.5*player.walk_speed:
			print("motion ",label," ",i," ",delta," ",player.get_floor_normal()," ",player.velocity)
		stats.max_pop = maxf(stats.max_pop,delta.y)
		stats.pops += int(delta.y > .12)
		stats.air += int(not player.is_on_floor())
		stats.bad_n += int(player.is_on_floor() and player.get_floor_normal().y <= 0.)
		stats.vdrop += int(speed < .5*player.walk_speed)
		stats.min_speed = minf(stats.min_speed,speed)
		for k in player.get_slide_collision_count():
			var col := player.get_slide_collision(k)
			stats.ghost_d += int(col.get_depth() > .04)
			stats.max_depth = maxf(stats.max_depth,col.get_depth())
			for j in col.get_collision_count():
				stats.bad_n += int(col.get_normal(j).y <= 0.)
				if (col.get_normal(j).y <= 0. or speed < 2.5) and stats.bad_n < 5:
					print("diag ",label," ",i," ",speed," ",col.get_normal(j)," ",col.get_depth()," ",col.get_position(j)," ",player.get_floor_normal())
		var hit := space.intersect_ray(PhysicsRayQueryParameters3D.create(p+Vector3.UP*2,p-Vector3.UP*3,1))
		var y := visual(Vector2(p.x,p.z))
		if hit.is_empty() or not is_finite(y):
			stats.miss += 1
			continue
		var shape: String = hit.collider.shape_owner_get_owner(hit.collider.shape_find_owner(hit.shape)).shape.get_class()
		stats.shapes[shape] = stats.shapes.get(shape,0)+1
		stats.max_slope = maxf(stats.max_slope,rad_to_deg(hit.normal.angle_to(Vector3.UP)))
		stats.bad_n += int(hit.normal.y <= 0.)
		# A floor snap need not generate a slide. Check the capsule bottom independently too.
		stats.max_penetration_m = maxf(stats.get("max_penetration_m",0.),hit.position.y-p.y)
		stats.max_feet_above_m = maxf(stats.get("max_feet_above_m",0.),p.y-hit.position.y)
		var gap := absf(y-hit.position.y)
		if gap > stats.max_gap_m:
			stats.max_gap_m = gap
			stats.max_gap_at = str(p)
		stats.max_source_delta_m = maxf(stats.max_source_delta_m,absf(world.get_surface_height(p.x,p.z)-hit.position.y))
		var depth: float = world.get_river_at(p.x,p.z).get("depth",0.)
		stats.max_wet = maxf(stats.max_wet,depth)
		stats.min_wet = minf(stats.min_wet,depth)
	Input.action_release("move_forward")
	stats.end = str(player.position)
	if label in SHORES:
		check(stats.min_wet == 0. and stats.max_wet > .08,label+" missed shoreline")
	report.routes[label] = stats
	print(label, " ", JSON.stringify(stats))
	for key in ["pops","ghost_d","bad_n","vdrop","miss","air"]:
		check(stats[key] == 0,label+" "+key)
	check(stats.max_gap_m <= MAX_GAP,label+" visual gap")
	check(stats.get("max_penetration_m",INF) <= .04,label+" penetration")
	check(stats.shapes.get("HeightMapShape3D",0) == FRAMES,label+" missing floor")
	check(stats.max_slope < rad_to_deg(player.floor_max_angle),label+" unwalkable")
