extends SceneTree
## Vulkan 复拍。三个视口共享同一 World3D、投影和帧，仅地形代理写品红遮挡。
const WATER := 1 << 19
const SOLID := 1 << 18
const NORMAL := SOLID-1
const SIZE := Vector2i(1280,720)
const PINK := Color(1,0,1)
const LAKE := Vector2(45042,-19488)
const SHALLOW := Vector2(45202,-19786)
const RIVER := Vector2(23208,-34776)
const RIVER_BEND := Vector2(22900,-36560)
const LAYERS := ["L1_eye","L2_wade","L3_mid","L4_high","L5_cliff","L6_under"]
const TYPES := ["terrain_pierce_water","water_mesh_tear","sky_spike","bank_comb_stripes","detached_shards","under_island_plug"]
var out_dir: String
var terrain_package: String
var world: World
var player: Player
var clock: WorldClock
var proxy_root: Node3D
var terrain_material: ShaderMaterial
var proxies := {}
var cameras: Array[Camera3D]=[]
var views: Array[SubViewport]=[]
var pilot: Camera3D
var route: String
var focus: Vector3
var tagged := 0
var report := {"samples":[],"clusters":{},"baselines":{},"errors":[],"coverage":{},"hits":{}}
var stopping := false


func _initialize() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--out-dir="):
			out_dir=arg.trim_prefix("--out-dir=").simplify_path()
		if arg.begins_with("--terrain-package="):
			terrain_package=arg.trim_prefix("--terrain-package=").simplify_path()
	if DisplayServer.get_name()=="headless" or RenderingServer.get_rendering_device()==null or \
			out_dir.is_empty() or terrain_package.is_empty() or not OS.get_cmdline_user_args().has("--hydro2"):
		printerr("需要 Vulkan、--hydro2、--terrain-package 和 --out-dir")
		quit(2)
		return
	if DirAccess.make_dir_recursive_absolute(out_dir)!=OK:
		quit(2)
		return
	report.package=terrain_package
	report.gpu=RenderingServer.get_video_adapter_name()
	for kind in TYPES:
		report.hits[kind]=0
	run.call_deferred()


func fail(reason: String) -> void:
	if not stopping:
		report.errors.append(reason)
		printerr(reason)
	stopping=true


func tag_water(node: Node) -> void:
	if not node is VisualInstance3D:
		return
	var label:=str(node.name)
	if label.begins_with("River_") or label in ["DynamicWater","WaterField","Waterfalls","WaterfallMist"]:
		var instance:=node as VisualInstance3D
		if (instance.layers&WATER)==0:
			tagged+=1
		instance.layers|=WATER


func hide_ui(node: Node) -> void:
	if node is CanvasLayer:
		(node as CanvasLayer).hide()
	elif node is Control:
		(node as Control).hide()


func register(node: Node) -> void:
	hide_ui(node)
	if stopping or not node is VisualInstance3D or node.get_parent()==proxy_root:
		return
	var instance:=node as VisualInstance3D
	var water:=str(node.name).begins_with("River_") or str(node.name) in ["DynamicWater","WaterField","Waterfalls","WaterfallMist"]
	if water:
		tag_water(instance)
	else:
		instance.layers&=NORMAL
	if not node is MeshInstance3D or not world.is_ancestor_of(node):
		return
	var source:=node as MeshInstance3D
	var label:=str(source.get_parent().name)
	var material:=source.get_active_material(0) as ShaderMaterial if source.mesh and source.mesh.get_surface_count()>0 else null
	var terrain:=material and material.shader and material.shader.resource_path.get_file()=="ground.gdshader"
	if not (terrain or label.begins_with("Tile_") or label.begins_with("Patch_") or str(source.name)=="DynamicWaterDams"):
		return
	var id:=source.get_instance_id()
	if proxies.has(id):
		return
	var proxy:=MeshInstance3D.new()
	proxy.layers=SOLID
	proxy.cast_shadow=GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	proxy.physics_interpolation_mode=Node.PHYSICS_INTERPOLATION_MODE_OFF
	proxy.material_override=terrain_material
	proxy_root.add_child(proxy)
	proxies[id]=[source,proxy]
	source.tree_exiting.connect(func():
		if is_instance_valid(proxy):
			proxy.queue_free()
		proxies.erase(id)
	,CONNECT_ONE_SHOT)


func inventory(node: Node) -> void:
	register(node)
	for child in node.get_children():
		if child!=proxy_root:
			inventory(child)


func setup() -> void:
	var tools:=root.get_node("DeveloperTools") as DevTools
	tools.set_weather("clear") # F6 面板使用的视觉覆盖，不操作快捷栏。
	if tools.get_weather()!="clear":
		fail("晴天覆盖失败")
		return
	proxy_root=Node3D.new()
	current_scene.add_child(proxy_root)
	terrain_material=ShaderMaterial.new()
	terrain_material.shader=Shader.new()
	terrain_material.shader.code="""shader_type spatial;
render_mode unshaded, fog_disabled, cull_disabled, world_vertex_coords;
#include "res://shaders/planet_curve.gdshaderinc"
void vertex() { VERTEX = planet_visual(VERTEX); }
void fragment() { ALBEDO = vec3(1.0,0.0,1.0); }
"""
	world.child_entered_tree.connect(tag_water)
	inventory(root)
	node_added.connect(register)
	root.canvas_cull_mask=0
	pilot=Camera3D.new()
	pilot.cull_mask=NORMAL
	pilot.physics_interpolation_mode=Node.PHYSICS_INTERPOLATION_MODE_OFF
	current_scene.add_child(pilot)
	pilot.make_current()
	var env:=Environment.new()
	env.background_mode=Environment.BG_COLOR
	env.background_color=PINK
	env.sky=null
	env.fog_enabled=false
	env.volumetric_fog_enabled=false
	env.ambient_light_source=Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color=Color.WHITE
	env.ambient_light_energy=.65
	env.tonemap_mode=Environment.TONE_MAPPER_LINEAR
	for mask in [NORMAL,WATER,WATER|SOLID]:
		var vp:=SubViewport.new()
		vp.size=SIZE
		vp.disable_3d=false
		vp.world_3d=world.get_world_3d()
		vp.canvas_cull_mask=0
		vp.render_target_update_mode=SubViewport.UPDATE_DISABLED
		root.add_child(vp)
		var camera:=Camera3D.new()
		camera.cull_mask=mask
		if mask!=NORMAL:
			camera.environment=env
		camera.physics_interpolation_mode=Node.PHYSICS_INTERPOLATION_MODE_OFF
		vp.add_child(camera)
		camera.make_current()
		views.append(vp)
		cameras.append(camera)


func sync_terrain() -> int:
	var count:=0
	for pair in proxies.values():
		var source: MeshInstance3D=pair[0]
		var proxy: MeshInstance3D=pair[1]
		proxy.visible=source.is_visible_in_tree()
		if proxy.mesh!=source.mesh:
			proxy.mesh=source.mesh
		proxy.global_transform=source.global_transform
		proxy.custom_aabb=source.custom_aabb
		if proxy.visible:
			count+=1
	return count


func keep(image: Image,relative: String) -> void:
	if image.save_png(out_dir.path_join(relative))!=OK:
		fail("写图失败 "+relative)


func index_results() -> void:
	report.tagged=tagged
	var file:=FileAccess.open(out_dir.path_join("patrol_report.json"),FileAccess.WRITE)
	if not file:
		fail("无法写入报告")
		return
	file.store_string(JSON.stringify(report,"\t",true,true)+"\n")
	file.close()
	var lines:=PackedStringArray(["# 州渚纯水巡飞","",str(report.gpu)+" · 采样 "+str(report.samples.size())+" 帧 · 候选 "+str(report.clusters.size())+" 组","",
		"品红表示背景，红色表示被实地表遮住的水，青色表示两视口可见水。候选需结合正常画面复核。","","## 六层基线",""])
	for label in report.baselines:
		lines.append("- [%s](%s)"%[label,report.baselines[label]])
	lines.append("\n## 分桶复核\n")
	for key in report.clusters:
		var item: Dictionary=report.clusters[key]
		lines.append("### %s · %s\n"%[item.kind,item.layer])
		lines.append("落点 (%d, %d)，像素数 %d，采样 %d\n"%[item.x,item.z,item.score,item.frame])
		for name in ["normal","pure_water","depth_diff"]:
			lines.append("![%s](%s/%s.png)"%[name,key,name])
		lines.append("")
	file=FileAccess.open(out_dir.path_join("index.md"),FileAccess.WRITE)
	if file:
		file.store_string("\n".join(lines))
		file.close()
	else:
		fail("无法写入索引")


func plane(pixel: Vector2,height: float) -> Vector3:
	var from:=world.to_local(cameras[1].project_ray_origin(pixel))
	var dir:=world.global_basis.inverse()*cameras[1].project_ray_normal(pixel)
	if absf(dir.y)<.00001:
		return Vector3.INF
	var t:=(height-from.y)/dir.y
	return from+dir*t if t>0. and t<3000. else Vector3.INF


func supported(pixel: Vector2) -> bool:
	# 由一阶视线反投影再沿实测水头校正。孔心、内岛、陆地、浅滩和缺页不报穿床。
	var point:=plane(pixel,focus.y)
	for step in 3:
		if not point.is_finite():
			return false
		var q:=world.get_river_at(point.x,point.z)
		if not q.get("land",false) or float(q.get("depth",0.))<.08:
			return false
		var level: float=q.level
		if absf(level-point.y)<.05:
			var solid:=world.get_surface_height(point.x,point.z)
			return is_finite(solid) and level-solid>=.08
		point=plane(pixel,level)
	return false


func hit(found: Array,kind: String,score: int,pixel: Vector2,box: Rect2i) -> void:
	var at:=plane(pixel,focus.y)
	if not at.is_finite():
		at=focus
	var key:="%s_%d_%d"%[kind,floori(at.x/64.),floori(at.z/64.)]
	report.hits[kind]+=1
	found.append({"key":key,"frame":report.samples.size(),"kind":kind,"layer":route,"score":score,
		"x":at.x,"z":at.z,"box":[box.position.x,box.position.y,box.size.x,box.size.y]})


func mask_from(image: Image) -> PackedByteArray:
	image.convert(Image.FORMAT_RGB8)
	var rgb:=image.get_data()
	var mask:=PackedByteArray()
	mask.resize(SIZE.x*SIZE.y)
	for i in mask.size():
		var base:=3*i
		mask[i]=0 if rgb[base]>218 and rgb[base+1]<40 and rgb[base+2]>218 else 1
	return mask


func components(a: PackedByteArray,b: PackedByteArray,found: Array) -> void:
	# 连通域按像素分类。遮挡区必须完全位于 A 的内部，并在 B 中被水包围。
	var regions:=PackedByteArray()
	regions.resize(a.size())
	for i in regions.size():
		regions[i]=0 if a[i]==0 else 1 if b[i] else 2
	var used:=PackedByteArray()
	used.resize(a.size())
	var queue:=PackedInt32Array()
	queue.resize(a.size())
	var moves:=[-1,1,-SIZE.x,SIZE.x]
	for i in regions.size():
		if used[i]:
			continue
		var mode:=regions[i]
		var head:=0
		var size:=1
		queue[0]=i
		used[i]=1
		var left:=SIZE.x
		var right:=0
		var top:=SIZE.y
		var bottom:=0
		var border:=false
		var shore:=false
		var sx:=0.
		var sy:=0.
		while head<size:
			var k:=queue[head]
			head+=1
			var x:=k%SIZE.x
			var y:=floori(float(k)/SIZE.x)
			left=mini(left,x)
			right=maxi(right,x)
			top=mini(top,y)
			bottom=maxi(bottom,y)
			sx+=x
			sy+=y
			for step: int in moves:
				var j:=k+step
				if j<0 or j>=a.size() or (x==0 and step==-1) or (x==SIZE.x-1 and step==1):
					border=true
					continue
				if regions[j]!=mode:
					if regions[j]==0 or (mode==0 and regions[j]==2):
						shore=true
					continue
				if not used[j]:
					used[j]=1
					queue[size]=j
					size+=1
		var w:=right-left+1
		var h:=bottom-top+1
		var box:=Rect2i(left,top,w,h)
		var pixel:=Vector2(sx/size,sy/size)
		if mode==1:
			if route=="L6_under" and w>=18 and h>=18 and size>.90*w*h and not border and w<4*h and h<4*w:
				hit(found,"under_island_plug",size,pixel,box)
			var ray:=cameras[1].project_ray_normal(pixel)
			if ray.y>0.08 and top<SIZE.y*.25 and h>maxi(24,8*w) and route!="L6_under":
				hit(found,"sky_spike",h,pixel,box)
			if not border and size<=36 and route in ["L1_eye","L2_wade","L3_mid","L4_high"]:
				var separate:=true
				var margin:=box.grow(5).intersection(Rect2i(Vector2i.ZERO,SIZE))
				for y in range(margin.position.y,margin.end.y):
					for x in range(margin.position.x,margin.end.x):
						if not box.has_point(Vector2i(x,y)) and a[y*SIZE.x+x]:
							separate=false
				if separate and not supported(pixel):
					hit(found,"detached_shards",size,pixel,box)
		elif not border and not shore and route!="L6_under":
			var submerged:=supported(pixel)
			for offset in [Vector2.LEFT,Vector2.RIGHT,Vector2.UP,Vector2.DOWN]:
				if not submerged:
					break
				submerged=supported(pixel+offset*Vector2(w*.5+1.,h*.5+1.))
			if submerged:
				hit(found,"water_mesh_tear" if mode==0 else "terrain_pierce_water",size,pixel,box)


func comb(mask: PackedByteArray,vertical: bool,found: Array) -> void:
	# 相邻扫描线都出现至少五次规则的缺水，并且落点仍在实测湿区。
	var across:=SIZE.y if vertical else SIZE.x
	var lines:=SIZE.x if vertical else SIZE.y
	var previous:=-1000
	for line in range(0,lines,2):
		var last:=0
		var length:=0
		var period:=0
		var count:=0
		var best:=-1
		for j in across:
			var k:=j*SIZE.x+line if vertical else line*SIZE.x+j
			if mask[k]==0:
				length+=1
				continue
			if length>0 and length<=8 and last>0:
				var d:=j-last
				count=count+1 if d>=3 and d<=36 and absi(d-period)<=1 else 0
				period=d
				if count>=5:
					best=j-1
					break
			if length>0:
				last=j
			length=0
		if best>=0 and absi(best-previous)<=period:
			var pt:=Vector2(line,best) if vertical else Vector2(best,line)
			if supported(pt):
				hit(found,"bank_comb_stripes",count*period,pt,Rect2i(Vector2i(pt),Vector2i.ONE))
		previous=best if best>=0 else -1000


func skyline(a: PackedByteArray,b: PackedByteArray,found: Array) -> void:
	# 连在主水面上的细针不能靠连通域的总宽度识别。量两侧列共同的天际线。
	var first:=PackedInt32Array()
	first.resize(SIZE.x)
	first.fill(SIZE.y)
	for x in SIZE.x:
		for y in floori(SIZE.y*.45):
			var i:=y*SIZE.x+x
			if a[i] and b[i]:
				first[x]=y
				break
	for x in range(10,SIZE.x-10):
		var top:=first[x]
		var bottom:=mini(first[x-8],first[x+8])
		if bottom>=SIZE.y or bottom-top<40 or top>first[x-1] or top>=first[x+1]:
			continue
		if cameras[1].project_ray_normal(Vector2(x,top)).y<=.08:
			continue
		var length:=0
		for y in range(top,bottom):
			var i:=y*SIZE.x+x
			if not a[i] or not b[i]:
				break
			length+=1
		if length>=40:
			hit(found,"sky_spike",length,Vector2(x,top+length),Rect2i(x,top,1,length))


func heatmap(a: PackedByteArray,b: PackedByteArray) -> Image:
	var pixels:=PackedByteArray()
	pixels.resize(3*a.size())
	for i in a.size():
		pixels[3*i]=0 if a[i] and b[i] else 255
		pixels[3*i+1]=205 if b[i] else 0
		pixels[3*i+2]=0 if a[i] and not b[i] else 255
	return Image.create_from_data(SIZE.x,SIZE.y,false,Image.FORMAT_RGB8,pixels)


func sample_view() -> void:
	var solid_count:=sync_terrain()
	if solid_count==0 or tagged==0:
		fail("缺少遮挡代理或水体")
		return
	for i in views.size():
		cameras[i].global_transform=pilot.global_transform
		cameras[i].set_perspective(pilot.fov,pilot.near,pilot.far)
		views[i].render_target_update_mode=SubViewport.UPDATE_ONCE
	await RenderingServer.frame_post_draw
	var normal:=views[0].get_texture().get_image()
	var pure:=views[1].get_texture().get_image()
	var depth:=views[2].get_texture().get_image()
	if normal.is_empty() or pure.is_empty() or depth.is_empty():
		fail("Vulkan 回读失败")
		return
	var a:=mask_from(pure)
	var b:=mask_from(depth)
	var found: Array=[]
	components(a,b,found)
	if route in ["L1_eye","L2_wade","L3_mid","L4_high"]:
		skyline(a,b,found)
		comb(a,false,found)
		comb(a,true,found)
	if not report.baselines.has(route) and a.has(1) and b.has(1):
		var path:=route+"_baseline.png"
		keep(pure,path)
		report.baselines[route]=path
	var diff: Image
	for item in found:
		var key: String=item.key
		if report.clusters.has(key) and report.clusters[key].score>=item.score:
			continue
		if DirAccess.make_dir_recursive_absolute(out_dir.path_join(key))!=OK:
			fail("无法创建缺陷目录 "+key)
			return
		report.clusters[key]=item
		if not diff:
			diff=heatmap(a,b)
		keep(normal,key+"/normal.png")
		keep(pure,key+"/pure_water.png")
		keep(diff,key+"/depth_diff.png")
	var stats:=world.get_dynamic_water_stats()
	var eye:=world.to_local(pilot.global_position)
	var at:=world.to_local(player.global_position)
	report.samples.append({"layer":route,"eye":[eye.x,eye.y,eye.z],"target":[focus.x,focus.y,focus.z],
		"player":[at.x,at.y,at.z],"window":stats.window_id,"time":stats.sim_time_s,
		"revision":stats.revision,"proxies":solid_count,"water_pixels":a.count(1),"visible_pixels":b.count(1),
		"hits":found.size()})
	report.coverage[route]=int(report.coverage.get(route,0))+1
	print("Vulkan ",route," ",report.samples.size()," ",focus," hits=",found.size())
	index_results()


func place_player(pos: Vector2,y: float) -> void:
	player.velocity=Vector3.ZERO
	player.global_position=world.to_global(Vector3(pos.x,y,pos.y))


func wait_window(pos: Vector2,previous: int=-1) -> void:
	var deadline:=Time.get_ticks_msec()+90000
	while not stopping and Time.get_ticks_msec()<deadline:
		await process_frame
		var s:=world.get_dynamic_water_stats()
		if s.get("physics_failed",false) or s.get("render_failures",0)>0 or not s.follow_player:
			fail("物理、备料或跟随异常 "+str(s.get("render_error","")))
			return
		if s.ready and s.revision>previous and pos.distance_to(Vector2(s.west_m+256.,s.north_m+256.))<=96.:
			return
	if not stopping:
		fail("跟随超时 "+str(pos))


func approach(pos: Vector2) -> void:
	if stopping:
		return
	var here:=world.to_local(player.global_position)
	var start:=Vector2(here.x,here.z)
	var n:=maxi(1,ceili(start.distance_to(pos)/180.))
	for j in range(1,n+1):
		var point:=start.lerp(pos,float(j)/n)
		place_player(point,1900.)
		await physics_frame
		if stopping:
			return
	await wait_window(pos)


func level(pos: Vector2) -> float:
	var q:=world.get_river_at(pos.x,pos.y)
	if not q.get("land",false):
		return NAN
	return float(q.get("level",world.get_surface_height(pos.x,pos.y)))


func flight(layer: String,from: Vector3,to: Vector3,look0: Vector3,look1: Vector3,
		foot0: Vector2,foot1: Vector2,steps: int=8) -> void:
	if stopping:
		return
	route=layer
	# 每段在物理帧逐步移动，按弧长等距取样。仰视时跟随点留在孔旁实体岸上。
	var frames:=steps*6
	for i in range(frames+1):
		if stopping:
			return
		var t:=float(i)/frames
		var eye:=from.lerp(to,t)
		focus=look0.lerp(look1,t)
		var foot:=foot0.lerp(foot1,t)
		place_player(foot,maxf(eye.y,focus.y+1.65))
		pilot.global_position=world.to_global(eye)
		var target:=world.to_global(focus)
		var up:=Vector3.FORWARD if absf((target-pilot.global_position).normalized().y)>.995 else Vector3.UP
		pilot.look_at(target,up)
		pilot.set_perspective(70.,.025 if layer in ["L1_eye","L2_wade"] else .2,60000.)
		await physics_frame
		if i%6==0:
			await wait_window(foot)
			if not stopping:
				await sample_view()


func river_leg(center: Vector2,layer: String) -> void:
	await approach(center)
	if stopping:
		return
	var q:=world.get_river_at(center.x,center.y)
	var tangent:=Vector2(float(q.get("current_x_m_s",0.)),float(q.get("current_z_m_s",-1.))).normalized()
	if tangent.length_squared()<.5:
		tangent=Vector2(0,-1)
	var normal:=Vector2(-tangent.y,tangent.x)
	var height:=1.65
	var extent:=20.
	var offset:=0.
	if layer=="L2_wade":
		height=.28
		extent=5.
		for i in range(1,97):
			var probe:=center+normal*i*.25
			if world.get_river_at(probe.x,probe.y).get("depth",0.)<.10:
				break
			offset=.25*i
	var start:=center-tangent*extent+normal*offset
	var end:=center+tangent*extent+normal*offset
	var y:=level(center)
	if not is_finite(y):
		fail("缺失沿河测站 "+str(center))
		return
	var y0:=level(start)
	var y1:=level(end)
	if not is_finite(y0):
		y0=y
	if not is_finite(y1):
		y1=y
	var gaze:=tangent*8.-normal*minf(2.,offset)
	await flight(layer,Vector3(start.x,y0+height,start.y),Vector3(end.x,y1+height,end.y),
		Vector3(start.x+gaze.x,y0,start.y+gaze.y),Vector3(end.x+gaze.x,y1,end.y+gaze.y),start,end)


func mid(pos: Vector2,y: float) -> void:
	var target:=Vector3(pos.x,y,pos.y)
	await flight("L3_mid",target+Vector3(-34,45,30),target+Vector3(34,32,26),
		target-Vector3(5,0,0),target+Vector3(5,0,0),pos+Vector2(-34,30),pos+Vector2(34,26))


func under(pos: Vector2,y: float,bank: Vector2) -> void:
	var column:=world.get_geology_at(bank.x,y,bank.y)
	var floor_y:=float(column.get("bottom_y",y))
	var top:=Vector3(pos.x,floor_y,pos.y)
	await flight("L6_under",top+Vector3(-52,-67,33),top+Vector3(52,-44,31),
		top+Vector3(0,10,0),top-Vector3(0,10,0),bank,bank+Vector2(8,0))


func operation(pos: Vector2,kind: String) -> void:
	await approach(pos)
	if stopping:
		return
	var y:=level(pos)
	clock.set_target_rate(0.)
	if not is_finite(y):
		fail("缺失改地测站 "+str(pos))
		return
	var rev: int=world.get_dynamic_water_stats().revision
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
				await wait_window(pos,rev)
				rev=world.get_dynamic_water_stats().revision
				ok=world.macro_punch(pos.x-8,pos.y-24,pos.x+24,pos.y+8)
	if not ok:
		fail("操作失败 "+kind)
		return
	await wait_window(pos,rev)
	clock.set_target_rate(1.)
	await mid(pos,y)
	if dam:
		rev=world.get_dynamic_water_stats().revision
		if not world.update_dynamic_water_dam(dam,{"gate_open":.5}):
			fail("半开闸失败")
		await wait_window(pos,rev)
		await mid(pos,y)
	if kind=="deep32":
		# 前锋真的到达岛底后再仰拍。保持玩家跟随与物理推进，禁止外推未发射的水。
		var bank:=pos+Vector2(24,0)
		var bottom: float=world.get_geology_at(bank.x,y,bank.y).bottom_y
		var start: float=world.get_dynamic_water_stats().sim_time_s
		var end:=Time.get_ticks_msec()+150000
		clock.set_target_rate(10.)
		while world.get_dynamic_water_stats().sim_time_s-start<sqrt(2.*maxf(y-bottom+70.,0.)/9.81):
			await process_frame
			if Time.get_ticks_msec()>=end:
				fail("孔内射流下落超时")
				break
		clock.set_target_rate(1.)
		await under(pos,y,bank)
	rev=world.get_dynamic_water_stats().revision
	ok=world.remove_dynamic_water_dam(dam) if dam else world.macro_clear_all()
	if not ok:
		fail("恢复失败 "+kind)
	await wait_window(pos,rev)


func cliff(f: Dictionary) -> void:
	var n:=Vector3(f.nx,0,f.nz).normalized()
	var side:=Vector3(-n.z,0,n.x)
	var lip:=Vector3(f.x,f.y,f.z)
	var anchor:=lip-n*24.
	var foot:=Vector2(anchor.x,anchor.z)
	await approach(foot)
	if stopping:
		return
	for offset in [n*55.-Vector3.UP*22.,side*42.+n*12.,n*12.+Vector3.UP*42.]:
		await flight("L5_cliff",lip+offset-side*12.,lip+offset+side*12.,
			lip-Vector3.UP*12.,lip-Vector3.UP*30.,foot-Vector2(5,0),foot+Vector2(5,0),5)
	await under(Vector2(lip.x,lip.z),lip.y,foot)


func run() -> void:
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn")!=OK:
		quit(2)
		return
	while not current_scene:
		await process_frame
	world=current_scene.get_node("World") as World
	player=current_scene.get_node("Player") as Player
	clock=root.get_node("GameClock") as WorldClock
	clock.set_target_rate(0.)
	var end:=Time.get_ticks_msec()+120000
	while not world.is_loaded() or not current_scene.can_process() or not world.get_dynamic_water_stats().get("ready",false):
		if Time.get_ticks_msec()>=end:
			fail("加载超时")
			break
		await process_frame
	if not stopping:
		var sites:=world._water_geometry_for_test(true)
		var falls: Array=world.get_waterfall_stats().falls
		world.set_dynamic_water_follow(true)
		player.set_god_mode(true)
		setup()
		clock.set_target_rate(1.)
		for pos in [RIVER_BEND,Vector2(22904,-36543),RIVER,Vector2(23750,-31710),Vector2(25422,-31421)]:
			await river_leg(pos,"L1_eye")
		await river_leg(RIVER,"L2_wade")
		await approach(LAKE)
		if not stopping:
			var y:=level(LAKE)
			var p:=Vector3(LAKE.x,y,LAKE.y)
			await flight("L4_high",p+Vector3(-680,410,48),p+Vector3(680,410,48),
				p-Vector3(72,0,0),p+Vector3(72,0,0),LAKE-Vector2(680,0),LAKE+Vector2(680,0),24)
		var fifth: Dictionary=sites.lakes[5]
		for op in [[LAKE,"deep32"],[Vector2(fifth.x,fifth.z),"lake5_32"],[LAKE,"L"],[SHALLOW,"shallow16"],
				[RIVER,"dam"],[RIVER,"ditch"],[RIVER,"pit"]]:
			await operation(op[0],op[1])
		for f in falls:
			if f.reach in [0,4,31]:
				await cliff(f)
	clock.set_target_rate(0.)
	for label in LAYERS:
		if not report.baselines.has(label):
			fail("缺少有效基线 "+label)
	report.ok=report.errors.is_empty()
	index_results()
	if node_added.is_connected(register):
		node_added.disconnect(register)
	for vp in views:
		vp.queue_free()
	current_scene.queue_free()
	await process_frame
	await physics_frame
	await process_frame
	quit(0 if report.ok else 1)
