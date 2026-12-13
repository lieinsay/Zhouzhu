extends SceneTree
var staging := Node3D.new()
var kinds: Dictionary = {}
var bad: Array = []
var total := 0
var count := 0

func digest(node:Node, out:Array):
    if node is MeshInstance3D and node.mesh:
        for i in node.mesh.get_surface_count():
            var mat = node.get_active_material(i)
            var record := {"type":mat.get_class() if mat else "none","visibility":node.visibility_range_end}
            if mat is ShaderMaterial:
                record["shader"] = mat.shader.resource_path
                for field in mat.get_property_list():
                    if not str(field.name).begins_with("shader_parameter/"): continue
                    var item = mat.get(field.name)
                    record[field.name] = item.resource_path if item is Resource else str(item)
            out.append(record)
    for c in node.get_children():digest(c,out)

func inspect_models(node:Node):
    var key: String = node.get_meta("art_model_id","")
    if key.begins_with("furniture."):
        if not kinds.has(key):
            var model = ArtSurface.model_instance(key)
            var expected := []
            if model:
                staging.add_child(model)
                digest(model,expected)
            kinds[key]=expected
        var got := []
        digest(node,got)
        if got.is_empty() or got!=kinds[key]:bad.append([key,got,kinds[key]])
        count+=1
        total+=got.size()
        return
    for c in node.get_children():inspect_models(c)

func _initialize() -> void:
    run.call_deferred()

func run() -> void:
    var output := ""
    for arg in OS.get_cmdline_user_args():
        if arg.begins_with("--perf-output="):
            output = arg.trim_prefix("--perf-output=")
    var clock = root.get_node("GameClock")
    clock.paused = true
    if change_scene_to_file("res://terrain_review/terrain_sample.tscn")!=OK:
        quit(1)
        return
    while current_scene==null:
        await process_frame
    var world = current_scene.get_node("World")
    var review = current_scene.get_node("Review")
    while not (world.is_loaded() and current_scene.can_process()):
        await process_frame
    await process_frame
    review.request_station(0)
    while review.completed_request != review.request_serial or world.get_pending_count()!=0:
        await process_frame
    for j in 180:
        await process_frame
    staging.visible = false
    root.add_child(staging)
    inspect_models(current_scene)
    for i in 4: await process_frame
    staging.queue_free()
    await process_frame
    await process_frame
    var summary = {"objects":count, "surfaces":total, "kinds":kinds.keys(),"errors":bad.size(),"first_error":bad.slice(0,1)}
    var f=FileAccess.open(output,FileAccess.WRITE)
    f.store_string(JSON.stringify(summary,"  ")+"\n")
    f.close()
    print("furniture: ", count, " surfaces ", total, " mismatches ",bad.size())
    current_scene.queue_free()
    await process_frame
    await process_frame
    quit(1 if not bad.is_empty() or count==0 else 0)
