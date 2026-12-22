extends SceneTree
## 样板岛（#6068 岛 1）零偷懒全分母快速验收脚本（支持无头 --headless 与 Vulkan 实机双模式）
##
## 设计目标（2~3 分钟跑完，零死角、零摆拍作弊、极省 AI Token）：
## 1. Phase 1（~20s 后台全岛 CT 扫描，0 截图）：
##    锁定 76 条河（57 常流 + 19 季节，28464 站）、30 座湖、14 处天然瀑布、地下暗河与全岛静态水块分母，
##    临时拉满流式半径把全岛 100% 水块网格与 76 条河头/中/尾逐条过筛，杜绝 UNCOVERED 混入通过。
## 2. Phase 2（~90s 前台不暂停真移动一镜到底）：
##    - Act 1：关掉 god_mode，用真实 CharacterBody3D 重力与按键输入走入河滩涉水、跨 96m 换窗迟滞圈并核对主码头与船只；
##    - Act 2：在活河筑半开闸大坝+注水+挖引水渠、浅湖凿 16m 孔、深湖凿 32m 孔、东岸凿接岸孔——全程保留脏现场不调 macro_clear_all()；
##    - Act 3：零 wait_window() 连续变速巡飞（30 -> 1800+ m/s），串飞全部 14 处天然瀑布、季节河群、急弯峡谷与邑治村口；
##             在线核对高速飞行有无裸露干河床、动态网格坏面，以及（Vulkan 下）建筑遮挡穿模、相邻帧闪烁、过曝白框；
##    - Act 4：带着全部破损现场跨海飞往邻岛（#16 号岛）核对离岛 CPU 休眠态势，并执行 60s + 86400s（1 整日气候）追算与回访读档校验。
## 3. 三道筛子省 Token 出图策略（仅 Vulkan 模式产图，无头模式 0 图纯文字秒报）：
##    - 硬伤纯文字定位坐标；
##    - 画面异常按缺陷类型合并同类项，每类最多保留最严重的 Top-2 红框标注图 + 局部放大裁切（全局封顶 <= 8 张）；
##    - 全程顺手采集 9 个代表性机位（含晨昏逆光），自动拼成 1 张 1280x720 九宫格体检总览图 overview_3x3.png。

const LAYER_WATER := 1 << 19
const LAYER_SOLID := 1 << 18
const LAYER_NORMAL := LAYER_SOLID - 1
const NORMAL_SIZE := Vector2i(1280, 720)
const MASK_SIZE := Vector2i(480, 270)
const TILE_THUMB := Vector2i(426, 240)
const PINK := Color(1.0, 0.0, 1.0)

const ISLAND_CENTER := Vector2(32755.0, -25838.0)
const NEIGHBOR_ISLAND_16 := Vector2(51215.0, -30526.0)
const LAKE_MAIN := Vector2(45042.0, -19488.0)
const LAKE_SHALLOW := Vector2(45202.0, -19786.0)
const RIVER_MAIN := Vector2(23208.0, -34776.0)
const RIVER_BEND := Vector2(22900.0, -36560.0)
const RIVER_REACH30 := Vector2(24174.0, -34526.0)
const RIVER_CONFLUENCE := Vector2(25422.0, -31421.0)
const TOWN_SEAT := Vector2(26050.0, -33550.0)
const DOCK_MAIN := Vector2(23550.0, -36850.0)
const COAST_HOLE := Vector2(45241.8, -17285.8)

const MAX_DEFECTS_PER_KIND := 2
const MAX_TOTAL_DEFECT_IMAGES := 8
const MIN_CLUSTER_PIXELS := 4

const STAGE_B_CODES := [
	"RENDER_PREP_FAULT",
	"STATIC_ATTR_MISMATCH",
	"STATIC_MESH_DEFECT",
	"DYNAMIC_MESH_BAD_TRIS",
	"sky_spike",
	"terrain_or_building_pierce",
	"water_mesh_tear",
	"temporal_flicker_pop",
	"optical_white_glare_box"
]
const STAGE_C_CODES := [
	"STATIC_CHUNK_COVERAGE",
	"FULL_STREAM_TIMEOUT",
	"ACT1_COLLISION_WAIT_TIMEOUT",
	"STREAMING_DRY_BED",
	"STREAMING_MISSING_CHUNK",
	"OFF_ISLAND_NOT_HIBERNATED",
	"LOAD_TIMEOUT"
]

var out_dir := "D:/Project/Zhouzhu/build/island1-full-audit"
var terrain_package := ""
var quick_mode := false
var is_vulkan := false
var stopping := false

var world: World
var player: Player
var clock: WorldClock
var dev_tools: DevTools

# 全岛分母与自动索引坐标
var initial_profiles := PackedFloat32Array()
var reach_sites := {}      # reach_id -> {"min_s": float, "max_s": float, "head": Vector3, "mid": Vector3, "tail": Vector3, "wet_verts": int, "ephemeral": bool}
var lake_sites := {}       # lake_id -> {"x": float, "z": float, "stage": float, "volume": float, "verts": int}
var waterfall_sites: Array = []
var static_chunks_seen := {}
var active_dam_id := 0
var active_source_id := 0
var last_checked_mesh_rev := -1

# Vulkan 视觉筛查视口与遮挡代理
var proxy_root: Node3D
var terrain_material: ShaderMaterial
var proxies := {}
var views: Array[SubViewport] = []
var cameras: Array[Camera3D] = []
var pilot: Camera3D
var tagged_water_nodes := 0
var prev_visible_mask := PackedByteArray()
var prev_cam_pos := Vector3.INF
var prev_cam_forward := Vector3.ZERO
var buf_regions := PackedByteArray()
var buf_used := PackedByteArray()
var buf_queue := PackedInt32Array()
var buf_first := PackedInt32Array()
var nine_grid_thumbs: Array = []
var nine_grid_labels := PackedStringArray()
var defect_buckets := {}   # kind -> Array of top items (max 2)

var started_msec := 0
var report := {
	"mode": "",
	"gpu": "",
	"package": "",
	"wall_seconds": 0.0,
	"ok": false,
	"stage_ok": {
		"A_physics": false,
		"B_render": false,
		"C_streaming": false
	},
	"verdict": "RUNNING",
	"denominators": {
		"reaches_expected": 76, "reaches_covered": 0, "reaches_failed": 0, "reaches_uncovered": 76,
		"perennial_expected": 57, "perennial_covered": 0, "perennial_dry_stations": 0,
		"seasonal_expected": 19, "seasonal_covered": 0, "seasonal_wet_count": 0, "seasonal_dry_count": 0,
		"lakes_expected": 30, "lakes_covered": 0, "lakes_uncovered": 30,
		"falls_expected": 14, "falls_covered": 0, "falls_flown_near": 0, "falls_uncovered": 14,
		"static_chunks_scanned": 0, "static_tris_scanned": 0,
		"conduits_active": 0
	},
	"phase1_ct": {},
	"act1_walk_wade_ship": {},
	"act2_dirty_sites": {},
	"act3_continuous_flight": {
		"frames": 0, "max_speed_m_s": 0.0, "min_fps_window": 999.0,
		"dry_bed_exposure_frames": 0, "dyn_mesh_checks": 0, "dyn_bad_tris": 0,
		"visual_samples": 0, "flicker_events": 0, "optical_glare_events": 0
	},
	"act4_cross_island": {},
	"conservation": {
		"max_relative_mass": 0.0, "negative_volume_events": 0,
		"nan_inf_events": 0, "clamped_volume_m3": 0.0,
		"orphan_vertical_stocks_max": 0, "fold_thrashing_alerts": 0
	},
	"performance": {
		"water_main_peak_ms": 0.0, "waterfall_main_peak_ms": 0.0,
		"physics_solve_peak_ms": 0.0, "render_prep_peak_ms": 0.0
	},
	"by_stage": {
		"A_physics": {
			"hard_count": 0, "visual_count": 0, "warning_count": 0,
			"hard_failures": [], "visual_defects": [], "warnings": []
		},
		"B_render": {
			"hard_count": 0, "visual_count": 0, "warning_count": 0,
			"hard_failures": [], "visual_defects": [], "warnings": []
		},
		"C_streaming": {
			"hard_count": 0, "visual_count": 0, "warning_count": 0,
			"hard_failures": [], "visual_defects": [], "warnings": []
		}
	},
	"hard_failures": [],
	"warnings": [],
	"saved_images": []
}


func _initialize() -> void:
	started_msec = Time.get_ticks_msec()
	var args := OS.get_cmdline_user_args()
	for arg in args:
		if arg.begins_with("--out-dir="):
			out_dir = arg.trim_prefix("--out-dir=").simplify_path()
		elif arg.begins_with("--terrain-package="):
			terrain_package = arg.trim_prefix("--terrain-package=").simplify_path()
		elif arg == "--quick":
			quick_mode = true
	if not args.has("--hydro2"):
		printerr("启动参数需包含 --hydro2 及 --terrain-package=<6068群路径>")
		quit(2)
		return
	if DirAccess.make_dir_recursive_absolute(out_dir) != OK:
		printerr("无法创建输出目录: " + out_dir)
		quit(2)
		return
	is_vulkan = DisplayServer.get_name() != "headless" and RenderingServer.get_rendering_device() != null
	report.mode = "vulkan_gpu" if is_vulkan else "headless_fast"
	report.gpu = RenderingServer.get_video_adapter_name() if is_vulkan else "headless_dummy"
	report.package = terrain_package
	var n := MASK_SIZE.x * MASK_SIZE.y
	buf_regions.resize(n)
	buf_used.resize(n)
	buf_queue.resize(n)
	buf_first.resize(MASK_SIZE.x)
	nine_grid_thumbs.resize(9)
	nine_grid_labels.resize(9)
	run_all.call_deferred()


func classify_issue_stage(code: String) -> String:
	if STAGE_B_CODES.has(code):
		return "B_render"
	if STAGE_C_CODES.has(code):
		return "C_streaming"
	return "A_physics"


func fail_hard(code: String, detail: String, stage_override: String = "") -> void:
	var stage: String = stage_override if not stage_override.is_empty() else classify_issue_stage(code)
	var msg := "[%s][%s] %s" % [stage, code, detail]
	if not report.hard_failures.has(msg):
		report.hard_failures.append(msg)
		var stage_map: Dictionary = report.by_stage
		var bucket: Dictionary = stage_map[stage]
		var stage_list: Array = bucket["hard_failures"]
		stage_list.append(msg)
		bucket["hard_count"] = stage_list.size()
		print("AUDIT_FAIL ", msg)


func warn_note(code: String, detail: String, stage_override: String = "") -> void:
	var stage: String = stage_override if not stage_override.is_empty() else classify_issue_stage(code)
	var msg := "[%s][%s] %s" % [stage, code, detail]
	if not report.warnings.has(msg):
		report.warnings.append(msg)
		var stage_map: Dictionary = report.by_stage
		var bucket: Dictionary = stage_map[stage]
		var stage_list: Array = bucket["warnings"]
		stage_list.append(msg)
		bucket["warning_count"] = stage_list.size()
		print("AUDIT_WARN ", msg)


func fmt_sci(v: float) -> String:
	if not is_finite(v):
		return str(v)
	return String.num_scientific(v)


func audit_live_stats(context_tag: String) -> Dictionary:
	var s := world.get_dynamic_water_stats()
	var err_str := str(s.get("error", ""))
	if not err_str.is_empty() or bool(s.get("physics_failed", false)):
		fail_hard("PHYSICS_FAULT", "%s 动态水物理报错: %s" % [context_tag, err_str])
		stopping = true
		return s
	if int(s.get("render_failures", 0)) > 0:
		fail_hard("RENDER_PREP_FAULT", "%s 渲染备料异常: %s" % [context_tag, str(s.get("render_error", ""))])
	if bool(s.get("ready", false)) and s.has("sim_time_s"):
		var init_m3 := maxf(1.0, float(s.get("initial_m3", 1.0)) + float(s.get("injected_m3", 0.0)) + float(s.get("conduit_initial_m3", 0.0)))
		var rel := maxf(absf(float(s.get("residual_m3", 0.0))) / init_m3, float(s.get("relative_mass", 0.0)))
		report.conservation.max_relative_mass = maxf(float(report.conservation.max_relative_mass), rel)
		var neg := int(s.get("negative_volume_events", 0))
		var nan_ev := int(s.get("nan_inf_events", 0))
		var clamped := float(s.get("clamped_volume_m3", 0.0))
		var orphans := int(s.get("orphan_vertical_stocks", 0))
		report.conservation.negative_volume_events = maxi(int(report.conservation.negative_volume_events), neg)
		report.conservation.nan_inf_events = maxi(int(report.conservation.nan_inf_events), nan_ev)
		report.conservation.clamped_volume_m3 = maxf(float(report.conservation.clamped_volume_m3), clamped)
		report.conservation.orphan_vertical_stocks_max = maxi(int(report.conservation.orphan_vertical_stocks_max), orphans)
		report.performance.water_main_peak_ms = maxf(float(report.performance.water_main_peak_ms), float(s.get("water_render_peak_ms", 0.0)))
		report.performance.physics_solve_peak_ms = maxf(float(report.performance.physics_solve_peak_ms), float(s.get("physics_solve_ms", 0.0)))
		report.performance.render_prep_peak_ms = maxf(float(report.performance.render_prep_peak_ms), float(s.get("render_prep_ms", 0.0)))
		if rel >= 1.0e-12:
			fail_hard("MASS_BALANCE", "%s 全域质量守恒超限 rel=%s" % [context_tag, fmt_sci(rel)])
		if neg > 0 or nan_ev > 0 or clamped > 0.0:
			fail_hard("POSITIVITY", "%s 出现负体积(%d)/NaN(%d)/钳制体积(%.4f)" % [context_tag, neg, nan_ev, clamped])
		if orphans > 0:
			fail_hard("ORPHAN_SHAFTS", "%s 出现孤立失撑水柱 stocks=%d (疑似孔触岸拆碎)" % [context_tag, orphans])
		var acc_t := float(s.get("accepted_time_s", 0.0))
		var req_t := float(s.get("requested_time_s", 0.0))
		var sol_t := float(s.get("solved_time_s", 0.0))
		var dsp_t := float(s.get("displayed_time_s", 0.0))
		if acc_t > minf(req_t, sol_t) + 1.0e-7 or dsp_t > acc_t + 1.0e-7:
			fail_hard("FOUR_CLOCK_ORDER", "%s 四时钟序颠倒 dsp=%.4f acc=%.4f sol=%.4f req=%.4f" % [context_tag, dsp_t, acc_t, sol_t, req_t])
	return s


func audit_fold_registry(context_tag: String) -> void:
	var summary := world.get_fold_summary(8)
	if summary.is_empty():
		fail_hard("FOLD_REGISTRY_EMPTY", "%s get_fold_summary 返回为空" % context_tag)
		return
	var alerts: Array = summary.get("thrashing_alerts", [])
	report.conservation.fold_thrashing_alerts = maxi(int(report.conservation.fold_thrashing_alerts), alerts.size())
	if not alerts.is_empty():
		fail_hard("FOLD_THRASHING", "%s 检测到折叠乒乓抖动 %d 处: %s" % [context_tag, alerts.size(), str(alerts[0])])


# ==============================================================================
# Phase 1: 后台 30 秒全岛 100% 死角 CT 扫描（0 截图，锁定全部河/湖/瀑/暗河分母）
# ==============================================================================
func initial_profile_delta(profile: PackedFloat32Array, idx4: int) -> float:
	if initial_profiles.size() < 8:
		return 0.0
	var lake_cnt := int(initial_profiles[0])
	var reach_cnt := int(initial_profiles[1])
	var lake_id := int(profile[idx4 + 1])
	var reach_id := int(profile[idx4 + 2])
	if lake_id >= 0 and lake_id < lake_cnt:
		return initial_profiles[4 * (lake_id + 1)]
	if reach_id < 0 or reach_id >= reach_cnt:
		return 0.0
	var head := 4 * (1 + lake_cnt + reach_id)
	var u := maxf(0.0, profile[idx4 + 3] / 16.0 - 0.5)
	if u >= initial_profiles[head + 1]:
		return 0.0
	var a := 4 * (int(initial_profiles[head]) + int(u))
	if a + 3 >= initial_profiles.size() or initial_profiles[a + 3] <= 0.0:
		return 0.0
	if floorf(u) + 1.0 < initial_profiles[head + 1] and a + 7 < initial_profiles.size() and initial_profiles[a + 7] > 0.0:
		return lerpf(initial_profiles[a], initial_profiles[a + 4], u - floorf(u))
	return initial_profiles[a]


func is_reach_all_dry_in_initial_profile(reach_id: int) -> bool:
	if initial_profiles.size() < 8:
		return false
	var lake_cnt := int(initial_profiles[0])
	var reach_cnt := int(initial_profiles[1])
	if reach_id < 0 or reach_id >= reach_cnt:
		return false
	var head := 4 * (1 + lake_cnt + reach_id)
	if head + 1 >= initial_profiles.size():
		return false
	var start_idx := int(initial_profiles[head])
	var cnt := int(initial_profiles[head + 1])
	if cnt <= 0:
		return false
	for k in cnt:
		var a := 4 * (start_idx + k)
		if a + 3 < initial_profiles.size() and initial_profiles[a + 3] > 0.005:
			return false
	return true


func scan_static_river_chunk(node: MeshInstance3D, out_metrics: Dictionary) -> void:
	var cname := str(node.name)
	if static_chunks_seen.has(cname) or bool(node.get_meta("near_water_only", false)) or node.mesh == null:
		return
	static_chunks_seen[cname] = true
	for slot in node.mesh.get_surface_count():
		var mat := node.mesh.surface_get_material(slot) as ShaderMaterial
		if mat == null or mat.shader == null:
			continue
		var is_body := mat.shader.resource_path.get_file().begins_with("island_water")
		var arrays := node.mesh.surface_get_arrays(slot)
		var verts: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
		var indices: PackedInt32Array = arrays[Mesh.ARRAY_INDEX]
		var col: PackedFloat32Array = arrays[Mesh.ARRAY_CUSTOM0] if is_body else PackedFloat32Array()
		var prof: PackedFloat32Array = arrays[Mesh.ARRAY_CUSTOM1] if is_body else PackedFloat32Array()
		if is_body and (prof.size() != 4 * verts.size() or col.size() != prof.size()):
			fail_hard("STATIC_ATTR_MISMATCH", "静态水块属性长度失配: " + cname)
			continue
		# 采集每个顶点的河段号与湖泊号，建立全岛 76 河 + 30 湖的实测空间索引（优先湿顶点，兼顾开局自然枯水季节河床骨架）
		if is_body:
			for v_idx in verts.size():
				var p4 := 4 * v_idx
				if int(prof[p4]) != 1:
					continue
				var depth_v := col[p4 + 3]
				var is_wet: bool = depth_v > 0.005
				var world_pt := node.position + verts[v_idx]
				var lid := int(prof[p4 + 1])
				var rid := int(prof[p4 + 2])
				var s_m := prof[p4 + 3]
				if lid >= 0:
					if is_wet and lake_sites.has(lid):
						lake_sites[lid].verts = int(lake_sites[lid].verts) + 1
				elif rid >= 0:
					if not reach_sites.has(rid):
						reach_sites[rid] = {
							"min_s": s_m, "max_s": s_m, "mid_s": s_m,
							"head": world_pt, "mid": world_pt, "tail": world_pt,
							"wet_verts": 1 if is_wet else 0,
							"total_verts": 1,
							"dry_at_opening": not is_wet,
							"ephemeral": rid >= 57
						}
					else:
						var rs: Dictionary = reach_sites[rid]
						rs.total_verts = int(rs.total_verts) + 1
						var prev_wet := int(rs.wet_verts)
						if is_wet and prev_wet == 0:
							rs.min_s = s_m
							rs.max_s = s_m
							rs.mid_s = s_m
							rs.head = world_pt
							rs.mid = world_pt
							rs.tail = world_pt
							rs.wet_verts = 1
							rs.dry_at_opening = false
						elif is_wet or prev_wet == 0:
							if is_wet:
								rs.wet_verts = prev_wet + 1
							if s_m < float(rs.min_s):
								rs.min_s = s_m
								rs.head = world_pt
							if s_m > float(rs.max_s):
								rs.max_s = s_m
								rs.tail = world_pt
							var target_mid := 0.5 * (float(rs.min_s) + float(rs.max_s))
							if absf(s_m - target_mid) < absf(float(rs.mid_s) - target_mid):
								rs.mid_s = s_m
								rs.mid = world_pt
		# 扫描全部三角形拓扑异常
		for i in range(0, indices.size(), 3):
			var a := indices[i]
			var b := indices[i + 1]
			var c := indices[i + 2]
			var va := verts[a]
			var vb := verts[b]
			var vc := verts[c]
			var dy := maxf(va.y, maxf(vb.y, vc.y)) - minf(va.y, minf(vb.y, vc.y))
			if not is_body or int(prof[4 * a]) != 1:
				var span := maxf(Vector2(va.x - vb.x, va.z - vb.z).length(), maxf(
					Vector2(vb.x - vc.x, vb.z - vc.z).length(), Vector2(vc.x - va.x, vc.z - va.z).length()))
				if dy >= 11.99 or dy > maxf(1.2, 0.5 * span):
					var at := node.position + va
					if world.get_island_at(at.x, at.z) == 1:
						out_metrics.island1_legacy_steep += 1
				continue
			out_metrics.tris += 1
			var bad_jump := false
			var bad_shore := false
			for j in 3:
				var u := indices[i + j]
				var v := indices[i + (j + 1) % 3]
				var au := 4 * u
				var av := 4 * v
				if prof[au + 1] < 0.0 and prof[av + 1] < 0.0 and prof[au + 2] >= 0.0 and prof[au + 2] == prof[av + 2]:
					var edge_len := Vector2(verts[u].x - verts[v].x, verts[u].z - verts[v].z).length()
					if absf(prof[au + 3] - prof[av + 3]) > maxf(30.0, 3.0 * edge_len + 10.0):
						bad_jump = true
				if col[au + 3] <= 0.0001:
					var delta := initial_profile_delta(prof, au)
					if not is_finite(delta) or absf(delta) > 1.0e-5:
						bad_shore = true
			if bad_jump:
				out_metrics.jump_tris += 1
			if bad_shore:
				out_metrics.shore_warp_tris += 1


func phase1_full_island_ct() -> void:
	var t0 := Time.get_ticks_msec()
	print("=== Phase 1: 启动全岛 100% 水系分母 CT 扫描 ===")
	initial_profiles = world._water_profiles_for_test()
	var survey := world._water_geometry_for_test(true)
	var reaches_total := int(survey.get("reaches", 0))
	var stations_total := int(survey.get("stations", 0))
	var mismatch_cnt := int(survey.get("mismatch", -1))
	var max_err_m := float(survey.get("max_error_m", 999.0))
	var cloud_y := float(survey.get("cloud_y", 0.0))
	var lakes_arr: Array = survey.get("lakes", [])

	if reaches_total != 76 or lakes_arr.size() != 30 or stations_total < 28000:
		fail_hard("DENOMINATOR_TAMPERED", "样板岛水系总分母异常 reaches=%d lakes=%d stations=%d" % [reaches_total, lakes_arr.size(), stations_total])
	if mismatch_cnt != 0 or max_err_m > 0.005:
		fail_hard("STATIC_DYNAMIC_MISMATCH", "动静开局水位基准未对齐 mismatch=%d max_err=%.4fm" % [mismatch_cnt, max_err_m])

	for lk in lakes_arr:
		var lid := int(lk.get("lake", -1))
		lake_sites[lid] = {
			"lake": lid, "x": float(lk.get("x", 0.0)), "z": float(lk.get("z", 0.0)),
			"stage": float(lk.get("stage", 0.0)), "volume": float(lk.get("volume", 0.0)), "verts": 0
		}

	# 核对全部 14 处天然悬崖瀑布
	var wf_stats := world.get_waterfall_stats()
	var all_falls: Array = wf_stats.get("falls", [])
	waterfall_sites.clear()
	var broken_falls := 0
	for f in all_falls:
		if int(f.get("island", -1)) == 1 and int(f.get("reach", -1)) >= 0:
			waterfall_sites.append(f)
			var f_reach := int(f.get("reach", -1))
			var f_flow := float(f.get("flow_m3s", 0.0))
			var f_vol := float(f.get("flight_m3", 0.0))
			var f_front := float(f.get("front_m", 0.0))
			var f_y := float(f.get("y", 0.0))
			var tracked := bool(f.get("tracked", false))
			if not tracked or f_flow <= 0.0 or f_vol <= 0.0 or absf(f_front - (f_y - cloud_y)) > 0.05:
				broken_falls += 1
				fail_hard("NATURAL_FALL_BROKEN", "天然瀑布 reach=%d 开局断链或未满落差 flow=%.3f vol=%.2f front=%.2f y=%.2f" % [f_reach, f_flow, f_vol, f_front, f_y])
	# 按围绕岛中心的方位角排序 14 处瀑布，供 Phase 2 一笔画顺飞零绕路
	waterfall_sites.sort_custom(func(a: Dictionary, b: Dictionary) -> bool:
		var ang_a := atan2(float(a.z) - ISLAND_CENTER.y, float(a.x) - ISLAND_CENTER.x)
		var ang_b := atan2(float(b.z) - ISLAND_CENTER.y, float(b.x) - ISLAND_CENTER.x)
		return ang_a < ang_b
	)
	report.denominators.falls_covered = waterfall_sites.size() - broken_falls
	report.denominators.falls_uncovered = maxi(0, 14 - waterfall_sites.size())
	if waterfall_sites.size() != 14:
		fail_hard("FALLS_MISSING", "1 号岛天然瀑布数量不等于 14: 实见 %d" % waterfall_sites.size())

	# 核对喀斯特地下暗河账本
	var conduit_info := world.get_conduit_summary()
	var conduits: Array = conduit_info.get("conduits", [])
	report.denominators.conduits_active = conduits.size()
	for c in conduits:
		var c_res := absf(float(c.get("residual_m3", 0.0)))
		if not is_finite(c_res) or c_res > 1.0e-6:
			fail_hard("CONDUIT_BALANCE", "地下暗河 cavity=%s 账差超限 residual=%s" % [str(c.get("cavity_id", "?")), fmt_sci(c_res)])

	# 临时拉大静态水块流式半径至 36km，持续锁焦并按真实已挂水块数等待全岛 100% 静态水网就绪
	var orig_radius := world.get_river_radius()
	var orig_focus := world.get_focus()
	var orig_player_pos := player.global_position
	var orig_god := player.is_god_mode()
	var center_local := Vector3(ISLAND_CENTER.x, 1600.0, ISLAND_CENTER.y)
	player.set_god_mode(true)
	player.global_position = world.to_global(center_local)
	world.set_river_radius(36000.0)
	world.set_focus(center_local)
	var settle_deadline := Time.get_ticks_msec() + 45000
	var quiet := 0
	var last_chunks := -1
	while Time.get_ticks_msec() < settle_deadline:
		world.set_focus(center_local)
		await process_frame
		var cur_chunks := world.get_river_chunk_count()
		if cur_chunks >= 380 and cur_chunks == last_chunks and world.get_pending_count() == 0:
			quiet += 1
			if quiet >= 20:
				break
		else:
			quiet = 0
			last_chunks = cur_chunks
	if quiet < 20:
		warn_note("FULL_STREAM_TIMEOUT", "36km 全岛水块流式挂载在 45s 内未完全静默 chunks=%d pending=%d" % [world.get_river_chunk_count(), world.get_pending_count()])

	var mesh_metrics := {"tris": 0, "jump_tris": 0, "shore_warp_tris": 0, "island1_legacy_steep": 0}
	var chunk_idx := 0
	for child in world.get_children():
		if child is MeshInstance3D and str(child.name).begins_with("River_"):
			scan_static_river_chunk(child as MeshInstance3D, mesh_metrics)
			chunk_idx += 1
			if chunk_idx % 32 == 0:
				await process_frame

	report.denominators.static_chunks_scanned = static_chunks_seen.size()
	report.denominators.static_tris_scanned = int(mesh_metrics.tris)
	if static_chunks_seen.size() < 350:
		fail_hard("STATIC_CHUNK_COVERAGE", "全岛静态水块挂载不足: %d < 350" % static_chunks_seen.size())
	if int(mesh_metrics.jump_tris) > 0 or int(mesh_metrics.shore_warp_tris) > 0 or int(mesh_metrics.island1_legacy_steep) > 0:
		fail_hard("STATIC_MESH_DEFECT", "全岛静态水网坏面 jump=%d shore_warp=%d steep=%d" % [
			int(mesh_metrics.jump_tris), int(mesh_metrics.shore_warp_tris), int(mesh_metrics.island1_legacy_steep)])

	# 逐座核对 30 座湖泊在物理查询与网格上的存在性
	var lakes_ok := 0
	for lid in range(30):
		if not lake_sites.has(lid):
			continue
		var lk_info: Dictionary = lake_sites[lid]
		var q_lk := world.get_river_at(float(lk_info.x), float(lk_info.z))
		if bool(q_lk.get("land", false)) and float(q_lk.get("depth", 0.0)) > 0.05 and int(lk_info.verts) > 0:
			lakes_ok += 1
		else:
			fail_hard("LAKE_DRY_OR_MISSING", "湖泊 #%d (%.0f, %.0f) 无有效水深或无网格顶点 depth=%.3f verts=%d" % [
				lid, float(lk_info.x), float(lk_info.z), float(q_lk.get("depth", 0.0)), int(lk_info.verts)])
	report.denominators.lakes_covered = lakes_ok
	report.denominators.lakes_uncovered = 30 - lakes_ok

	# 逐条核对全部 76 条河段（0..75）的头/中/尾物理水情与常流/季节属性
	var reaches_covered := 0
	var reaches_failed := 0
	var perennial_cov := 0
	var seasonal_cov := 0
	var seasonal_wet_count := 0
	var seasonal_dry_count := 0
	var perennial_dry_cnt := 0
	var dry_examples: Array[String] = []
	for rid in range(76):
		var is_seasonal_id: bool = rid >= 57
		if not reach_sites.has(rid):
			if is_seasonal_id and is_reach_all_dry_in_initial_profile(rid):
				seasonal_cov += 1
				seasonal_dry_count += 1
				reaches_covered += 1
			else:
				warn_note("REACH_NO_STATIC_VERTS", "河段 #%d 在静态水网中未检出骨架顶点" % rid)
			continue
		var rs: Dictionary = reach_sites[rid]
		var mid_pt: Vector3 = rs.mid
		var tail_pt: Vector3 = rs.tail
		var head_pt: Vector3 = rs.head
		var q_mid := world.get_river_at(mid_pt.x, mid_pt.z)
		var q_tail := world.get_river_at(tail_pt.x, tail_pt.z)
		var q_head := world.get_river_at(head_pt.x, head_pt.z)
		var is_eph: bool = is_seasonal_id or bool(q_mid.get("ephemeral", false))
		var is_dry_opening: bool = bool(rs.get("dry_at_opening", false)) or int(rs.get("wet_verts", 0)) <= 0
		rs.ephemeral = is_eph
		if is_eph:
			reaches_covered += 1
			seasonal_cov += 1
			if is_dry_opening:
				seasonal_dry_count += 1
			else:
				seasonal_wet_count += 1
		else:
			if is_dry_opening:
				reaches_failed += 1
				perennial_dry_cnt += 1
				if dry_examples.size() < 5:
					dry_examples.append("r%d_dry_mesh(%.0f,%.0f)" % [rid, mid_pt.x, mid_pt.z])
			else:
				reaches_covered += 1
				perennial_cov += 1
				var bad_reach := false
				for probe_pair in [["mid", mid_pt, q_mid], ["tail", tail_pt, q_tail]]:
					var pair_arr: Array = probe_pair
					var tag_p: String = str(pair_arr[0])
					var pt_p: Vector3 = pair_arr[1]
					var qp: Dictionary = pair_arr[2]
					var d_m := float(qp.get("depth", 0.0))
					var lv_m := float(qp.get("level", 0.0))
					var bed_m := float(qp.get("bed", 0.0))
					if not is_finite(d_m) or not is_finite(lv_m) or lv_m < bed_m - 0.02:
						bad_reach = true
						fail_hard("REACH_INVALID_STAGE", "常流河 #%d %s (%.1f, %.1f) 水位异常 level=%.3f bed=%.3f" % [rid, tag_p, pt_p.x, pt_p.z, lv_m, bed_m])
					elif d_m <= 0.002 and bool(qp.get("land", false)):
						perennial_dry_cnt += 1
						if dry_examples.size() < 5:
							dry_examples.append("r%d_%s(%.0f,%.0f)" % [rid, tag_p, pt_p.x, pt_p.z])
				if bad_reach:
					reaches_failed += 1
		# 顺查源头水位非 NaN
		if not is_finite(float(q_head.get("level", 0.0))):
			reaches_failed += 1
			fail_hard("REACH_NAN_HEAD", "河段 #%d 源头读数含 NaN" % rid)

	report.denominators.reaches_covered = reaches_covered
	report.denominators.reaches_failed = reaches_failed
	report.denominators.reaches_uncovered = 76 - reaches_covered
	report.denominators.perennial_covered = perennial_cov
	report.denominators.seasonal_covered = seasonal_cov
	report.denominators.seasonal_wet_count = seasonal_wet_count
	report.denominators.seasonal_dry_count = seasonal_dry_count
	report.denominators.perennial_dry_stations = perennial_dry_cnt
	if perennial_cov < 57 or reaches_covered < 76:
		fail_hard("REACH_UNCOVERED", "水系未 100%% 覆盖: 常流河有效水网 %d/57, 总河段 %d/76 (季节河有水=%d 自然枯水=%d)" % [
			perennial_cov, reaches_covered, seasonal_wet_count, seasonal_dry_count])
	if perennial_dry_cnt > 0:
		fail_hard("PERENNIAL_DRY_SPOT", "常流河检出 %d 处断流干点: %s" % [perennial_dry_cnt, ", ".join(PackedStringArray(dry_examples))])

	# 恢复真实生产流式半径与玩家位置，确保后续 Phase 2 检验真实的流式加载与远近切换
	world.set_river_radius(orig_radius)
	player.global_position = orig_player_pos
	player.set_god_mode(orig_god)
	world.set_focus(orig_focus)
	await process_frame
	await process_frame

	var elapsed_s := float(Time.get_ticks_msec() - t0) / 1000.0
	report.phase1_ct = {
		"wall_s": snappedf(elapsed_s, 0.01),
		"stations_calibrated": stations_total,
		"max_baseline_err_m": max_err_m,
		"static_chunks": static_chunks_seen.size(),
		"static_tris": int(mesh_metrics.tris),
		"reaches_indexed": reaches_covered,
		"perennial_indexed": perennial_cov,
		"seasonal_wet": seasonal_wet_count,
		"seasonal_dry": seasonal_dry_count,
		"lakes_indexed": lakes_ok,
		"falls_indexed": waterfall_sites.size()
	}
	print("=== Phase 1 完成 (%.1fs): 河 %d/76 (常流 %d/57 · 季节湿 %d/枯 %d) · 湖 %d/30 · 瀑 %d/14 · 水块 %d ===" % [
		elapsed_s, reaches_covered, perennial_cov, seasonal_wet_count, seasonal_dry_count,
		lakes_ok, waterfall_sites.size(), static_chunks_seen.size()])


# ==============================================================================
# Vulkan 省 Token 视觉漏斗：地形+建筑+船遮挡代理、相邻帧闪烁、光学过曝与九宫格拼图
# ==============================================================================
func tag_water_node(node: Node) -> void:
	if not (node is VisualInstance3D):
		return
	var nm := str(node.name)
	var is_water_nm: bool = nm.begins_with("River_") or nm in ["DynamicWater", "WaterField", "Waterfalls", "WaterfallMist"]
	if is_water_nm:
		var inst := node as VisualInstance3D
		if (inst.layers & LAYER_WATER) == 0:
			tagged_water_nodes += 1
		inst.layers |= LAYER_WATER


func register_visual_proxy(node: Node) -> void:
	if node is CanvasLayer:
		(node as CanvasLayer).hide()
	elif node is Control:
		(node as Control).hide()
	if stopping or not (node is VisualInstance3D) or node.get_parent() == proxy_root:
		return
	var inst := node as VisualInstance3D
	var nm := str(node.name)
	var is_water: bool = nm.begins_with("River_") or nm in ["DynamicWater", "WaterField", "Waterfalls", "WaterfallMist"]
	if is_water:
		tag_water_node(inst)
		return
	inst.layers &= LAYER_NORMAL
	if not (node is MeshInstance3D):
		return
	var src := node as MeshInstance3D
	var parent_nm: String = str(src.get_parent().name) if src.get_parent() else ""
	var in_world: bool = world.is_ancestor_of(src)
	var site_node := current_scene.get_node_or_null("SiteStream")
	var ship_node := current_scene.get_node_or_null("Ship")
	var in_building_or_ship: bool = (site_node != null and site_node.is_ancestor_of(src)) or (ship_node != null and ship_node.is_ancestor_of(src))
	var mat: ShaderMaterial = src.get_active_material(0) as ShaderMaterial if src.mesh and src.mesh.get_surface_count() > 0 else null
	var is_ground: bool = mat != null and mat.shader != null and mat.shader.resource_path.get_file() == "ground.gdshader"
	var should_proxy: bool = (in_world and (is_ground or parent_nm.begins_with("Tile_") or parent_nm.begins_with("Patch_") or nm == "DynamicWaterDams")) or in_building_or_ship
	if not should_proxy:
		return
	var id := src.get_instance_id()
	if proxies.has(id):
		return
	var proxy := MeshInstance3D.new()
	proxy.layers = LAYER_SOLID
	proxy.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	proxy.physics_interpolation_mode = Node.PHYSICS_INTERPOLATION_MODE_OFF
	proxy.material_override = terrain_material
	proxy_root.add_child(proxy)
	proxies[id] = [src, proxy]
	src.tree_exiting.connect(func():
		if is_instance_valid(proxy):
			proxy.queue_free()
		proxies.erase(id)
	, CONNECT_ONE_SHOT)


func inventory_scene_nodes(node: Node) -> void:
	register_visual_proxy(node)
	for child in node.get_children():
		if child != proxy_root:
			inventory_scene_nodes(child)


func setup_vulkan_funnel() -> void:
	if not is_vulkan:
		return
	if dev_tools:
		dev_tools.set_weather("clear")
	proxy_root = Node3D.new()
	proxy_root.name = "AuditSolidProxies"
	current_scene.add_child(proxy_root)
	terrain_material = ShaderMaterial.new()
	terrain_material.shader = Shader.new()
	terrain_material.shader.code = """shader_type spatial;
render_mode unshaded, fog_disabled, cull_disabled, world_vertex_coords;
#include "res://shaders/planet_curve.gdshaderinc"
void vertex() { VERTEX = planet_visual(VERTEX); }
void fragment() { ALBEDO = vec3(1.0, 0.0, 1.0); }
"""
	world.child_entered_tree.connect(tag_water_node)
	inventory_scene_nodes(root)
	node_added.connect(register_visual_proxy)
	root.canvas_cull_mask = 0
	pilot = Camera3D.new()
	pilot.cull_mask = LAYER_NORMAL
	pilot.physics_interpolation_mode = Node.PHYSICS_INTERPOLATION_MODE_OFF
	current_scene.add_child(pilot)

	var mask_env := Environment.new()
	mask_env.background_mode = Environment.BG_COLOR
	mask_env.background_color = PINK
	mask_env.sky = null
	mask_env.fog_enabled = false
	mask_env.volumetric_fog_enabled = false
	mask_env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	mask_env.ambient_light_color = Color.WHITE
	mask_env.ambient_light_energy = 0.65
	mask_env.tonemap_mode = Environment.TONE_MAPPER_LINEAR

	var specs: Array = [[LAYER_NORMAL, NORMAL_SIZE], [LAYER_WATER, MASK_SIZE], [LAYER_WATER | LAYER_SOLID, MASK_SIZE]]
	for spec_item in specs:
		var spec: Array = spec_item
		var mask_bits: int = spec[0]
		var vp_size: Vector2i = spec[1]
		var vp := SubViewport.new()
		vp.size = vp_size
		vp.disable_3d = false
		vp.world_3d = world.get_world_3d()
		vp.canvas_cull_mask = 0
		vp.render_target_update_mode = SubViewport.UPDATE_DISABLED
		root.add_child(vp)
		var cam := Camera3D.new()
		cam.cull_mask = mask_bits
		if mask_bits != LAYER_NORMAL:
			cam.environment = mask_env
		cam.physics_interpolation_mode = Node.PHYSICS_INTERPOLATION_MODE_OFF
		vp.add_child(cam)
		cam.make_current()
		views.append(vp)
		cameras.append(cam)


func sync_solid_proxies() -> int:
	var active_cnt := 0
	for pair in proxies.values():
		var src: MeshInstance3D = pair[0]
		var prx: MeshInstance3D = pair[1]
		if not is_instance_valid(src):
			continue
		prx.visible = src.is_visible_in_tree()
		if prx.mesh != src.mesh:
			prx.mesh = src.mesh
		prx.global_transform = src.global_transform
		prx.custom_aabb = src.custom_aabb
		if prx.visible:
			active_cnt += 1
	return active_cnt


func mask_from_pink(image: Image) -> PackedByteArray:
	if image.get_format() != Image.FORMAT_RGB8:
		image.convert(Image.FORMAT_RGB8)
	var rgb := image.get_data()
	var n := MASK_SIZE.x * MASK_SIZE.y
	var m := PackedByteArray()
	m.resize(n)
	for i in n:
		var b := 3 * i
		m[i] = 0 if (rgb[b] > 218 and rgb[b + 1] < 40 and rgb[b + 2] > 218) else 1
	return m


func draw_red_box_on_image(img: Image, box_mask: Rect2i) -> Image:
	var out := img.duplicate() as Image
	if out.get_format() != Image.FORMAT_RGB8:
		out.convert(Image.FORMAT_RGB8)
	var sx := float(out.get_width()) / float(MASK_SIZE.x)
	var sy := float(out.get_height()) / float(MASK_SIZE.y)
	var rx := clampi(floori(box_mask.position.x * sx) - 8, 0, out.get_width() - 1)
	var ry := clampi(floori(box_mask.position.y * sy) - 8, 0, out.get_height() - 1)
	var rw := clampi(ceili(box_mask.size.x * sx) + 16, 12, out.get_width() - rx)
	var rh := clampi(ceili(box_mask.size.y * sy) + 16, 12, out.get_height() - ry)
	var red := Color(1.0, 0.12, 0.12)
	var thick := 3
	out.fill_rect(Rect2i(rx, ry, rw, mini(thick, rh)), red)
	out.fill_rect(Rect2i(rx, maxi(ry, ry + rh - thick), rw, mini(thick, rh)), red)
	out.fill_rect(Rect2i(rx, ry, mini(thick, rw), rh), red)
	out.fill_rect(Rect2i(maxi(rx, rx + rw - thick), ry, mini(thick, rw), rh), red)
	return out


func crop_around_box(img: Image, box_mask: Rect2i) -> Image:
	var sx := float(img.get_width()) / float(MASK_SIZE.x)
	var sy := float(img.get_height()) / float(MASK_SIZE.y)
	var cx := clampi(roundi((box_mask.position.x + box_mask.size.x * 0.5) * sx), 0, img.get_width() - 1)
	var cy := clampi(roundi((box_mask.position.y + box_mask.size.y * 0.5) * sy), 0, img.get_height() - 1)
	var side := 256
	var x0 := clampi(cx - side / 2, 0, maxi(0, img.get_width() - side))
	var y0 := clampi(cy - side / 2, 0, maxi(0, img.get_height() - side))
	var w := mini(side, img.get_width() - x0)
	var h := mini(side, img.get_height() - y0)
	return img.get_region(Rect2i(x0, y0, w, h))


func capture_normal_frame(cam_xform: Transform3D, fov_deg: float = 70.0, near_c: float = 0.2) -> Image:
	if not is_vulkan or views.is_empty():
		return null
	cameras[0].global_transform = cam_xform
	cameras[0].set_perspective(fov_deg, near_c, 60000.0)
	views[0].render_target_update_mode = SubViewport.UPDATE_ONCE
	await RenderingServer.frame_post_draw
	return views[0].get_texture().get_image()


func record_milestone_thumb(slot_idx: int, title: String, cam_xform: Transform3D) -> void:
	if not is_vulkan or slot_idx < 0 or slot_idx >= 9:
		return
	var img := await capture_normal_frame(cam_xform)
	if img == null or img.is_empty():
		return
	if img.get_format() != Image.FORMAT_RGB8:
		img.convert(Image.FORMAT_RGB8)
	var thumb := img.duplicate() as Image
	thumb.resize(TILE_THUMB.x, TILE_THUMB.y, Image.INTERPOLATE_BILINEAR)
	nine_grid_thumbs[slot_idx] = thumb
	nine_grid_labels[slot_idx] = title


func can_visual_defect_enter(kind: String, score: int, world_xz: Vector2) -> bool:
	if not defect_buckets.has(kind):
		return true
	var arr: Array = defect_buckets[kind]
	var cell_key := "%d_%d" % [floori(world_xz.x / 64.0), floori(world_xz.y / 64.0)]
	for idx in arr.size():
		var row: Dictionary = arr[idx]
		if str(row.cell) == cell_key:
			return score > int(row.score)
	if arr.size() < MAX_DEFECTS_PER_KIND:
		return true
	var min_score := int((arr[0] as Dictionary).score)
	for idx in range(1, arr.size()):
		min_score = mini(min_score, int((arr[idx] as Dictionary).score))
	return score > min_score


func commit_visual_defect_with_image(kind: String, score: int, box: Rect2i, world_xz: Vector2, note: String, norm_img: Image) -> void:
	if norm_img == null or norm_img.is_empty():
		return
	if not defect_buckets.has(kind):
		defect_buckets[kind] = []
	var arr: Array = defect_buckets[kind]
	# 同类问题仅保留严重度最高的前 2 处，且同 64m 网格内自动合并替换，杜绝海量截图刷爆 Token
	var cell_key := "%d_%d" % [floori(world_xz.x / 64.0), floori(world_xz.y / 64.0)]
	var entry := {
		"kind": kind, "score": score, "box": box,
		"x": world_xz.x, "z": world_xz.y, "cell": cell_key,
		"note": note, "image": norm_img
	}
	for idx in arr.size():
		var row: Dictionary = arr[idx]
		if str(row.cell) == cell_key:
			if score > int(row.score):
				arr[idx] = entry
			return
	if arr.size() >= MAX_DEFECTS_PER_KIND:
		var min_idx := 0
		for idx in range(1, arr.size()):
			if int((arr[idx] as Dictionary).score) < int((arr[min_idx] as Dictionary).score):
				min_idx = idx
		if score > int((arr[min_idx] as Dictionary).score):
			arr[min_idx] = entry
	else:
		arr.append(entry)


func register_visual_defect(kind: String, score: int, box: Rect2i, world_xz: Vector2, cam_xform: Transform3D, note: String, pre_captured: Image = null) -> void:
	if not can_visual_defect_enter(kind, score, world_xz):
		return
	var norm_img: Image = pre_captured if pre_captured != null else await capture_normal_frame(cam_xform)
	commit_visual_defect_with_image(kind, score, box, world_xz, note, norm_img)


func is_ray_near_known_waterfall(cam: Camera3D, pixel: Vector2) -> bool:
	if waterfall_sites.is_empty():
		return false
	var cam_local := world.to_local(cam.global_position)
	var ray_local := (world.global_basis.inverse() * cam.project_ray_normal(pixel)).normalized()
	var ray_xz := Vector2(ray_local.x, ray_local.z)
	var ray_xz_len := ray_xz.length()
	if ray_xz_len < 1.0e-4:
		return false
	ray_xz /= ray_xz_len
	var cos_6deg := cos(deg_to_rad(6.0))
	for wf_item in waterfall_sites:
		var wf_dict: Dictionary = wf_item
		var to_wf := Vector2(float(wf_dict.x) - cam_local.x, float(wf_dict.z) - cam_local.z)
		var dist_xz := to_wf.length()
		if dist_xz < 1.0 or (to_wf / dist_xz).dot(ray_xz) >= cos_6deg:
			return true
	return false


func evaluate_mask_flicker(mask_t0: PackedByteArray, mask_t1: PackedByteArray, cam_xform: Transform3D, focus_local: Vector3, tag: String) -> void:
	if mask_t0.size() != mask_t1.size() or mask_t0.is_empty():
		return
	var xor_cnt := 0
	var vis_union := 0
	var min_fx := MASK_SIZE.x
	var max_fx := 0
	var min_fy := MASK_SIZE.y
	var max_fy := 0
	for idx in range(0, mask_t1.size(), 2):
		var v0 := mask_t0[idx]
		var v1 := mask_t1[idx]
		if v0 or v1:
			vis_union += 1
			if v0 != v1:
				xor_cnt += 1
				var px := idx % MASK_SIZE.x
				var py := idx / MASK_SIZE.x
				min_fx = mini(min_fx, px)
				max_fx = maxi(max_fx, px)
				min_fy = mini(min_fy, py)
				max_fy = maxi(max_fy, py)
	if vis_union > 400 and float(xor_cnt) / float(vis_union) > 0.28:
		report.act3_continuous_flight.flicker_events = int(report.act3_continuous_flight.flicker_events) + 1
		var fbox := Rect2i(min_fx, min_fy, maxi(4, max_fx - min_fx + 1), maxi(4, max_fy - min_fy + 1))
		await register_visual_defect("temporal_flicker_pop", xor_cnt, fbox, Vector2(focus_local.x, focus_local.z), cam_xform,
			"%s 相邻帧水面跳变异或占比 %.1f%%" % [tag, 100.0 * float(xor_cnt) / float(vis_union)])


func sample_paired_adjacent_flicker(cam_xform: Transform3D, focus_local: Vector3, tag: String) -> void:
	if not is_vulkan or stopping or views.size() < 3:
		return
	if sync_solid_proxies() == 0 or tagged_water_nodes == 0:
		return
	cameras[2].global_transform = cam_xform
	cameras[2].set_perspective(70.0, 0.2, 60000.0)
	views[2].render_target_update_mode = SubViewport.UPDATE_ONCE
	await RenderingServer.frame_post_draw
	var occ_t0 := views[2].get_texture().get_image()
	if occ_t0.is_empty():
		return
	var mask_t0 := mask_from_pink(occ_t0)

	await physics_frame
	audit_live_stats(tag + "_pair")
	if stopping or sync_solid_proxies() == 0:
		return
	cameras[2].global_transform = cam_xform
	cameras[2].set_perspective(70.0, 0.2, 60000.0)
	views[2].render_target_update_mode = SubViewport.UPDATE_ONCE
	await RenderingServer.frame_post_draw
	var occ_t1 := views[2].get_texture().get_image()
	if occ_t1.is_empty():
		return
	var mask_t1 := mask_from_pink(occ_t1)
	report.act3_continuous_flight.visual_samples = int(report.act3_continuous_flight.visual_samples) + 1
	await evaluate_mask_flicker(mask_t0, mask_t1, cam_xform, focus_local, tag + "_pair")
	prev_visible_mask = mask_t1
	prev_cam_pos = cam_xform.origin
	prev_cam_forward = -cam_xform.basis.z


func project_ray_to_water(cam: Camera3D, pixel: Vector2, ref_y: float) -> Vector3:
	var from := world.to_local(cam.project_ray_origin(pixel))
	var dir := world.global_basis.inverse() * cam.project_ray_normal(pixel)
	if absf(dir.y) < 0.00005:
		return Vector3.INF
	var t := (ref_y - from.y) / dir.y
	return from + dir * t if (t > 0.0 and t < 3500.0) else Vector3.INF


func supported_wet_at(cam: Camera3D, pixel: Vector2, ref_y: float, min_depth: float = 0.10) -> bool:
	var pt := project_ray_to_water(cam, pixel, ref_y)
	for _k in 2:
		if not pt.is_finite():
			return false
		var q := world.get_river_at(pt.x, pt.z)
		if not bool(q.get("land", false)) or float(q.get("depth", 0.0)) < min_depth:
			return false
		var lv := float(q.get("level", pt.y))
		if absf(lv - pt.y) < 0.08:
			var solid := world.water_support_height(pt.x, pt.z)
			return is_finite(solid) and (lv - solid >= min_depth)
		pt = project_ray_to_water(cam, pixel, lv)
	return false


func sample_vulkan_frame_online(cam_xform: Transform3D, focus_local: Vector3, tag: String, check_hole_glare: bool = false) -> void:
	if not is_vulkan or stopping:
		return
	var solid_cnt := sync_solid_proxies()
	if solid_cnt == 0 or tagged_water_nodes == 0:
		return
	for i in [1, 2]:
		cameras[i].global_transform = cam_xform
		cameras[i].set_perspective(70.0, 0.2, 60000.0)
		views[i].render_target_update_mode = SubViewport.UPDATE_ONCE
	await RenderingServer.frame_post_draw
	var pure_img := views[1].get_texture().get_image()
	var occ_img := views[2].get_texture().get_image()
	if pure_img.is_empty() or occ_img.is_empty():
		return
	var a := mask_from_pink(pure_img)
	var b := mask_from_pink(occ_img)
	report.act3_continuous_flight.visual_samples = int(report.act3_continuous_flight.visual_samples) + 1

	# 1) 相邻连续帧闪烁跳变筛查（相机平滑小步位移时，可见水掩膜大面积异或突跳）
	var cam_pos_now := cam_xform.origin
	var cam_fwd_now := -cam_xform.basis.z
	if prev_visible_mask.size() == b.size() and prev_cam_pos.is_finite():
		var move_d := cam_pos_now.distance_to(prev_cam_pos)
		var rot_dot := cam_fwd_now.dot(prev_cam_forward)
		if move_d < 4.5 and rot_dot > 0.996:
			await evaluate_mask_flicker(prev_visible_mask, b, cam_xform, focus_local, tag)
	prev_visible_mask = b
	prev_cam_pos = cam_pos_now
	prev_cam_forward = cam_fwd_now

	# 2) 连通域几何与地形/建筑遮挡穿模筛查（循环内纯同步收集候选，出循环后最多拍 1 次正常图复用，杜绝错帧）
	var sw := MASK_SIZE.x
	var sh := MASK_SIZE.y
	var n := sw * sh
	for i in n:
		buf_regions[i] = 0 if a[i] == 0 else (1 if b[i] == 1 else 2)
	buf_used.fill(0)
	var frame_candidates: Array[Dictionary] = []
	var focus_xz := Vector2(focus_local.x, focus_local.z)
	for i in n:
		if buf_used[i]:
			continue
		var mode := buf_regions[i]
		var head := 0
		var sz := 1
		buf_queue[0] = i
		buf_used[i] = 1
		var left := sw
		var right := 0
		var top := sh
		var bottom := 0
		var on_border := false
		var touches_shore := false
		var sx := 0.0
		var sy := 0.0
		while head < sz:
			var k := buf_queue[head]
			head += 1
			var x := k % sw
			var y := k / sw
			left = mini(left, x)
			right = maxi(right, x)
			top = mini(top, y)
			bottom = maxi(bottom, y)
			sx += x
			sy += y
			if x == 0 or x == sw - 1 or y == 0 or y == sh - 1:
				on_border = true
			for nb in [k - 1 if x > 0 else -1, k + 1 if x + 1 < sw else -1, k - sw if y > 0 else -1, k + sw if y + 1 < sh else -1]:
				if nb < 0:
					continue
				if buf_regions[nb] != mode:
					if buf_regions[nb] == 0 or (mode == 0 and buf_regions[nb] == 2):
						touches_shore = true
				elif not buf_used[nb]:
					buf_used[nb] = 1
					buf_queue[sz] = nb
					sz += 1
		var bw := right - left + 1
		var bh := bottom - top + 1
		var box := Rect2i(left, top, bw, bh)
		var center_px := Vector2(sx / float(sz), sy / float(sz))
		if mode == 1:
			var ray := cameras[1].project_ray_normal(center_px)
			if ray.y > 0.10 and top < sh * 0.22 and bh > maxi(14, 6 * bw) and tag != "under_keel" and not tag.begins_with("fall_"):
				if not is_ray_near_known_waterfall(cameras[1], center_px):
					frame_candidates.append({
						"kind": "sky_spike",
						"score": bh,
						"box": box,
						"world_xz": focus_xz,
						"note": tag + " 天际线细长水刺"
					})
		elif not on_border and not touches_shore and sz >= MIN_CLUSTER_PIXELS and tag != "under_keel":
			var req_d: float = 0.09 if mode == 0 else 0.16
			if supported_wet_at(cameras[1], center_px, focus_local.y, req_d) and \
					supported_wet_at(cameras[1], center_px + Vector2(bw * 0.5 + 1.0, 0.0), focus_local.y, req_d) and \
					supported_wet_at(cameras[1], center_px - Vector2(bw * 0.5 + 1.0, 0.0), focus_local.y, req_d):
				var kind: String = "water_mesh_tear" if mode == 0 else "terrain_or_building_pierce"
				frame_candidates.append({
					"kind": kind,
					"score": sz,
					"box": box,
					"world_xz": focus_xz,
					"note": "%s 内部%s (%d px)" % [tag, "水面破洞撕裂" if mode == 0 else "地形或聚落穿水遮挡", sz]
				})

	var qualified_candidates: Array[Dictionary] = []
	for cand in frame_candidates:
		if can_visual_defect_enter(str(cand.kind), int(cand.score), cand.world_xz as Vector2):
			qualified_candidates.append(cand)
	var shared_norm_img: Image = null
	if not qualified_candidates.is_empty():
		shared_norm_img = await capture_normal_frame(cam_xform)
		if shared_norm_img != null and not shared_norm_img.is_empty():
			for cand in qualified_candidates:
				commit_visual_defect_with_image(
					str(cand.kind), int(cand.score), cand.box as Rect2i,
					cand.world_xz as Vector2, str(cand.note), shared_norm_img
				)

	# 3) 正常视口光学质量抽检（深孔纯白方框/大 X 过曝高光簇）
	if check_hole_glare:
		var norm: Image = shared_norm_img if shared_norm_img != null else await capture_normal_frame(cam_xform)
		if norm and not norm.is_empty():
			if norm.get_format() != Image.FORMAT_RGB8:
				norm.convert(Image.FORMAT_RGB8)
			var nw := norm.get_width()
			var nh := norm.get_height()
			var raw := norm.get_data()
			var x0 := int(nw * 0.30)
			var x1 := int(nw * 0.70)
			var y0 := int(nh * 0.30)
			var y1 := int(nh * 0.70)
			var glare_px := 0
			var total_roi := 0
			for yy in range(y0, y1, 2):
				for xx in range(x0, x1, 2):
					var off := 3 * (yy * nw + xx)
					total_roi += 1
					if raw[off] > 246 and raw[off + 1] > 246 and raw[off + 2] > 246:
						glare_px += 1
			if total_roi > 0 and float(glare_px) / float(total_roi) > 0.14:
				report.act3_continuous_flight.optical_glare_events = int(report.act3_continuous_flight.optical_glare_events) + 1
				var gbox := Rect2i(int(MASK_SIZE.x * 0.32), int(MASK_SIZE.y * 0.32), int(MASK_SIZE.x * 0.36), int(MASK_SIZE.y * 0.36))
				await register_visual_defect("optical_white_glare_box", glare_px, gbox, focus_xz, cam_xform,
					"%s 孔口中心纯白过曝面积占比 %.1f%% (疑似方框大X或法线亮脊)" % [tag, 100.0 * float(glare_px) / float(total_roi)], norm)


# ==============================================================================
# 在线无头/GPU 通用检查：动态网格拓扑坏面 + 高速飞行裸露干河床检测
# ==============================================================================
func audit_live_dynamic_meshes_once(tag: String) -> void:
	var s := world.get_dynamic_water_stats()
	var rev := int(s.get("revision", -1))
	if rev <= 0 or rev == last_checked_mesh_rev or not bool(s.get("ready", false)):
		return
	last_checked_mesh_rev = rev
	report.act3_continuous_flight.dyn_mesh_checks = int(report.act3_continuous_flight.dyn_mesh_checks) + 1
	var bad_tris := 0
	for nm in ["DynamicWater", "WaterField", "Waterfalls", "WaterfallMist"]:
		var node := world.get_node_or_null(nm) as MeshInstance3D
		if node == null or not node.visible or node.mesh == null or node.mesh.get_surface_count() == 0:
			continue
		var is_flight: bool = nm in ["Waterfalls", "WaterfallMist"]
		var arrays := node.mesh.surface_get_arrays(0)
		var p: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
		var col: PackedFloat32Array = arrays[Mesh.ARRAY_CUSTOM0]
		var flg: PackedFloat32Array = arrays[Mesh.ARRAY_CUSTOM1]
		var ids: PackedInt32Array = arrays[Mesh.ARRAY_INDEX]
		# 步进抽检避免无头 CPU 卡帧，同时覆盖首中尾全部批次
		var step_tri := maxi(3, (ids.size() / 3 / 1500) * 3)
		for i in range(0, ids.size() - 2, step_tri):
			var u := ids[i]
			var v := ids[i + 1]
			var w := ids[i + 2]
			if flg[4 * u + 3] == 0.0 and flg[4 * v + 3] == 0.0 and flg[4 * w + 3] == 0.0:
				continue
			var a := p[u]
			var b := p[v]
			var c := p[w]
			var nrm := (b - a).cross(c - a)
			var dxz := maxf(Vector2(a.x - b.x, a.z - b.z).length(), maxf(Vector2(a.x - c.x, a.z - c.z).length(), Vector2(c.x - b.x, c.z - b.z).length()))
			var dy := maxf(a.y, maxf(b.y, c.y)) - minf(a.y, minf(b.y, c.y))
			if is_flight:
				if not nrm.is_finite() or nrm.length_squared() <= 0.0 or dxz > 128.0 or dy > 4096.0:
					bad_tris += 1
				continue
			if int(flg[4 * u]) == 5:
				# 底孔遮光井壁单独绘制，无自由面水深，直接跳过
				continue
			var d_max := maxf(col[4 * u + 3], maxf(col[4 * v + 3], col[4 * w + 3]))
			if d_max < 0.02 or not nrm.is_finite() or nrm.y >= 0.0 or dy > maxf(1.2, 0.5 * dxz):
				bad_tris += 1
	if bad_tris > 0:
		report.act3_continuous_flight.dyn_bad_tris = int(report.act3_continuous_flight.dyn_bad_tris) + bad_tris
		fail_hard("DYNAMIC_MESH_BAD_TRIS", "%s 实时上传动态水网检出坏三角 %d 个 (rev=%d)" % [tag, bad_tris, rev])


func audit_streaming_no_dry_bed(player_xz: Vector2) -> void:
	# 检查玩家周边 280m 内若有已知常流河站点，场景中必须有可见的动态水面或未裁剪的静态水块覆盖，严禁高速飞行露干河床
	var s := world.get_dynamic_water_stats()
	var clip: Vector4 = s.get("static_water_clip", Vector4(0, 0, -1, -1))
	var dyn_node := world.get_node_or_null("DynamicWater") as MeshInstance3D
	var dyn_vis: bool = dyn_node != null and dyn_node.visible and dyn_node.mesh != null and dyn_node.mesh.get_surface_count() > 0
	for rid in range(57):
		if not reach_sites.has(rid):
			continue
		var rs_row: Dictionary = reach_sites[rid]
		var mid: Vector3 = rs_row.mid
		var pt := Vector2(mid.x, mid.z)
		if pt.distance_squared_to(player_xz) > 280.0 * 280.0:
			continue
		var inside_clip: bool = clip.z > clip.x and pt.x >= clip.x + 8.0 and pt.x <= clip.z - 8.0 and pt.y >= clip.y + 8.0 and pt.y <= clip.w - 8.0
		if inside_clip:
			if not dyn_vis:
				report.act3_continuous_flight.dry_bed_exposure_frames = int(report.act3_continuous_flight.dry_bed_exposure_frames) + 1
				fail_hard("STREAMING_DRY_BED", "常流河 #%d (%.0f, %.0f) 已裁剪静态块但动态水面未就绪，裸露干河床" % [rid, pt.x, pt.y])
		else:
			var cx := floori(pt.x / 512.0)
			var cz := floori(pt.y / 512.0)
			var chunk_node := world.get_node_or_null("River_%d_%d" % [cx, cz]) as MeshInstance3D
			if chunk_node == null or not chunk_node.visible:
				report.act3_continuous_flight.dry_bed_exposure_frames = int(report.act3_continuous_flight.dry_bed_exposure_frames) + 1
				fail_hard("STREAMING_MISSING_CHUNK", "高速移动下常流河 #%d 所在静态块 River_%d_%d 缺失或不可见，裸露干河床" % [rid, cx, cz])
		break


# ==============================================================================
# Phase 2 · Act 1: 真实 CharacterBody3D 重力步行、涉水、跨 96m 换窗迟滞圈与码头船只核对
# ==============================================================================
func release_all_inputs() -> void:
	for act in ["move_forward", "move_back", "move_left", "move_right", "sprint", "ascend", "fly_down", "jump"]:
		if Input.is_action_pressed(act):
			Input.action_release(act)


func run_act1_real_walk_wade_and_ship() -> void:
	var t0 := Time.get_ticks_msec()
	print("=== Phase 2 · Act 1: 真人物理步行下水、跨 96m 换窗边界与码头船只核对 ===")
	clock.set_target_rate(1.0)
	world.set_dynamic_water_follow(true)

	# 1) 从主河河心沿垂直流向步进找到紧邻水边的真实岸点，悬停等地形碰撞就绪后再自然重力落地涉水并沿河跨过 >100m 换窗迟滞圈
	var q_main := world.get_river_at(RIVER_MAIN.x, RIVER_MAIN.y)
	var main_flow := Vector2(float(q_main.get("current_x_m_s", 0.0)), float(q_main.get("current_z_m_s", -1.0)))
	if main_flow.length_squared() < 0.01:
		main_flow = Vector2(0.0, -1.0)
	main_flow = main_flow.normalized()
	var bank_perp := Vector2(-main_flow.y, main_flow.x)
	var bank_start := RIVER_MAIN + bank_perp * 12.0
	for step_d in range(4, 36, 2):
		var probe_pt := RIVER_MAIN + bank_perp * float(step_d)
		var qp := world.get_river_at(probe_pt.x, probe_pt.y)
		if bool(qp.get("land", false)) and float(qp.get("depth", 0.0)) <= 0.01:
			bank_start = RIVER_MAIN + bank_perp * float(step_d + 4)
			break
	var bank_ground := world.get_surface_height(bank_start.x, bank_start.y)
	if not is_finite(bank_ground):
		bank_ground = 1240.0
	var hover_local := Vector3(bank_start.x, bank_ground + 1.6, bank_start.y)
	player.set_god_mode(true)
	player.set_controlled(true)
	player.set_input_blocked(false)
	player.visible = true
	player.velocity = Vector3.ZERO
	player.global_position = world.to_global(hover_local)
	world.set_focus(hover_local)
	player.reset_view_history()

	var col_deadline := Time.get_ticks_msec() + 15000
	var col_quiet := 0
	while not stopping and Time.get_ticks_msec() < col_deadline and col_quiet < 3:
		await physics_frame
		col_quiet = col_quiet + 1 if world.get_pending_count() == 0 else 0
	if col_quiet < 3:
		warn_note("ACT1_COLLISION_WAIT_TIMEOUT", "Act 1 落点地形碰撞流式等待 15s 未完全静默 pending=%d" % world.get_pending_count())

	var ready_ground := world.get_surface_height(bank_start.x, bank_start.y)
	if is_finite(ready_ground):
		bank_ground = ready_ground
	player.velocity = Vector3.ZERO
	player.global_position = world.to_global(Vector3(bank_start.x, bank_ground + 1.6, bank_start.y))
	player.set_god_mode(false)
	player.reset_view_history()

	# 先让角色自然重力落稳地面
	for _i in 35:
		await physics_frame
		audit_live_stats("act1_land")

	var start_local := world.to_local(player.global_position)
	var start_win := int(world.get_dynamic_water_stats().get("window_id", 0))
	var touched_floor := player.is_on_floor()
	var max_wade_depth := 0.0
	var min_clearance_bed := 999.0
	var window_switches := 0
	var last_win := start_win

	# 先朝河心方向走入浅滩涉水，一旦踩入明显水深即转向沿河下游长距离疾跑跨过 96m 换窗圈
	var to_river := Vector2(RIVER_MAIN.x - start_local.x, RIVER_MAIN.y - start_local.z).normalized()
	var yaw_wade := atan2(-to_river.x, -to_river.y)
	player.set_look_yaw(yaw_wade)
	player.set_look_pitch(-0.18)
	Input.action_press("move_forward")
	Input.action_press("sprint")

	var walk_frames := 420 if quick_mode else 780
	var turned := false
	var turn_frame := 120
	for f in walk_frames:
		if stopping:
			break
		if not turned and (max_wade_depth >= 0.05 or f >= turn_frame):
			turned = true
			turn_frame = f
			player.set_look_yaw(atan2(-main_flow.x, -main_flow.y))
		await physics_frame
		if player.is_on_floor():
			touched_floor = true
		var p_loc := world.to_local(player.global_position)
		var q := world.get_river_at(p_loc.x, p_loc.z)
		var d_here := float(q.get("depth", 0.0))
		var bed_here := float(q.get("bed", p_loc.y))
		max_wade_depth = maxf(max_wade_depth, d_here)
		if is_finite(bed_here):
			min_clearance_bed = minf(min_clearance_bed, p_loc.y - bed_here)
		var s := audit_live_stats("act1_walk")
		var cur_win := int(s.get("window_id", 0))
		if cur_win != last_win and cur_win > 0:
			window_switches += 1
			last_win = cur_win
		if turned and f == turn_frame + 20 and is_vulkan and player.get_camera():
			await record_milestone_thumb(1, "2_真人涉水岸线", player.get_camera().global_transform)
		if turned and window_switches >= 1 and max_wade_depth >= 0.05 and f >= turn_frame + 60:
			break

	release_all_inputs()
	var end_local := world.to_local(player.global_position)
	var walked_dist := Vector2(start_local.x, start_local.z).distance_to(Vector2(end_local.x, end_local.z))

	if not touched_floor or walked_dist < 25.0:
		fail_hard("PLAYER_WALK_STUCK", "真实物理步行未正常触地或位移不足 touched=%s dist=%.1fm" % [str(touched_floor), walked_dist])
	if min_clearance_bed < -0.45:
		fail_hard("PLAYER_FALL_THROUGH_BED", "玩家涉水穿过河床地形 clearance=%.2fm" % min_clearance_bed)
	if max_wade_depth < 0.03:
		warn_note("WADE_SHALLOW", "步行路线未踩入明显水深 max_wade_depth=%.3fm" % max_wade_depth)

	# 2) 核对 1 号岛主码头泊位水情与 Ship 船只节点耦合
	var dock_idx := world.find_dock(1)
	var ship := current_scene.get_node_or_null("Ship") as Ship
	var dock_ok: bool = dock_idx >= 0 and world.is_dock_berthable(dock_idx)
	var ship_speed := -1.0
	if dock_ok and ship != null:
		var berth := world.get_dock_berth(dock_idx)
		ship.place_at(berth, false)
		await physics_frame
		var ship_loc := world.to_local(ship.global_position)
		var q_dock := world.get_river_at(ship_loc.x, ship_loc.z)
		ship_speed = ship.get_speed()
		if not is_finite(ship_loc.y):
			fail_hard("SHIP_BERTH_NAN", "主码头泊船坐标异常")
		report.act1_walk_wade_ship["dock_water_level"] = float(q_dock.get("level", 0.0))
	else:
		warn_note("SHIP_OR_DOCK_ABSENT", "未检出可用主码头或 Ship 实例 dock_idx=%d ship=%s" % [dock_idx, str(ship != null)])

	report.act1_walk_wade_ship.merge({
		"wall_s": snappedf(float(Time.get_ticks_msec() - t0) / 1000.0, 0.01),
		"touched_floor": touched_floor,
		"walked_dist_m": snappedf(walked_dist, 0.1),
		"max_wade_depth_m": snappedf(max_wade_depth, 0.001),
		"min_bed_clearance_m": snappedf(min_clearance_bed, 0.01),
		"live_window_switches": window_switches,
		"dock1_berthable": dock_ok,
		"ship_ready": ship != null and ship_speed >= 0.0
	})
	print("Act 1 完成: 真实步行 %.1fm · 最大涉水 %.3fm · 动态换窗 %d 次 · 码头泊船=%s" % [
		walked_dist, max_wade_depth, window_switches, str(dock_ok and ship != null)])


# ==============================================================================
# 连续平滑飞行推进器（零 wait_window 停顿！物理钟持续运转，边飞边在线检查）
# ==============================================================================
func fly_segment_unpaused(tag: String, dst_eye: Vector3, dst_look: Vector3, dst_foot: Vector2,
		duration_s: float, sample_visual_every: int = 8, check_glare: bool = false, pair_flicker_end: bool = true) -> void:
	if stopping:
		return
	player.set_god_mode(true)
	if is_vulkan:
		player.visible = false
		pilot.make_current()
	var cur_p := world.to_local(player.global_position)
	var src_eye: Vector3 = world.to_local(pilot.global_transform.origin) if (is_vulkan and pilot != null) else cur_p
	if not src_eye.is_finite() or src_eye.length_squared() < 1.0:
		src_eye = dst_eye + Vector3(0.0, 25.0, 25.0)
	var src_foot := Vector2(cur_p.x, cur_p.z)
	var src_look := src_eye + Vector3(0.0, -8.0, -24.0)
	if is_vulkan and pilot != null:
		src_look = src_eye - (world.global_basis.inverse() * pilot.global_transform.basis.z) * 40.0

	var frames := maxi(12, roundi(duration_s * 60.0))
	var dist := src_eye.distance_to(dst_eye)
	var arc_lift := clampf(dist * 0.08, 0.0, 360.0)
	var prev_foot := src_foot
	for i in range(1, frames + 1):
		if stopping:
			return
		var t := float(i) / float(frames)
		var s := t * t * (3.0 - 2.0 * t)
		var eye := src_eye.lerp(dst_eye, s)
		eye.y += sin(PI * t) * arc_lift
		var g_h := world.get_surface_height(eye.x, eye.z)
		if is_finite(g_h) and tag != "under_keel":
			eye.y = maxf(eye.y, g_h + 2.2)
		var look := src_look.lerp(dst_look, s)
		var foot := src_foot.lerp(dst_foot, s)
		var step_speed := foot.distance_to(prev_foot) * 60.0
		prev_foot = foot
		report.act3_continuous_flight.max_speed_m_s = maxf(float(report.act3_continuous_flight.max_speed_m_s), step_speed)
		report.act3_continuous_flight.frames = int(report.act3_continuous_flight.frames) + 1

		var foot_ground := world.get_surface_height(foot.x, foot.y)
		var py: float = maxf(eye.y, (foot_ground if is_finite(foot_ground) else look.y) + 2.0)
		player.velocity = Vector3((foot.x - cur_p.x) * 60.0, 0.0, (foot.y - cur_p.z) * 60.0)
		player.global_position = world.to_global(Vector3(foot.x, py, foot.y))
		cur_p = Vector3(foot.x, py, foot.y)

		var cam_xf := Transform3D.IDENTITY
		var g_eye := world.to_global(eye)
		var g_look := world.to_global(look)
		if g_eye.distance_squared_to(g_look) < 0.001:
			g_look = g_eye + Vector3(0.0, 0.0, -1.0)
		var up_v: Vector3 = Vector3.FORWARD if absf((g_look - g_eye).normalized().y) > 0.99 else Vector3.UP
		if is_vulkan and pilot != null:
			pilot.global_position = g_eye
			pilot.look_at(g_look, up_v)
			pilot.set_perspective(70.0, 0.15, 60000.0)
			cam_xf = pilot.global_transform

		await physics_frame
		audit_live_stats(tag)
		if i % 4 == 0:
			audit_live_dynamic_meshes_once(tag)
			audit_streaming_no_dry_bed(foot)
		if is_vulkan and sample_visual_every > 0 and (i % sample_visual_every == 0 or i == frames):
			await sample_vulkan_frame_online(cam_xf, look, tag, check_glare and i == frames)
		if is_vulkan and sample_visual_every > 0 and pair_flicker_end and i == frames and not stopping:
			await sample_paired_adjacent_flicker(cam_xf, look, tag)


# 等待活跃窗自然跟飞到位（期间时钟不停、镜头连续平滑环绕并在线抽检，非冻结停表！）
func orbit_until_window_near(center: Vector2, look_y: float, max_wait_s: float, tag: String) -> bool:
	var deadline := Time.get_ticks_msec() + roundi(max_wait_s * 1000.0)
	var ang := 0.4
	while not stopping and Time.get_ticks_msec() < deadline:
		ang += 0.035
		var eye := Vector3(center.x + cos(ang) * 38.0, look_y + 30.0, center.y + sin(ang) * 38.0)
		var look := Vector3(center.x, look_y - 1.0, center.y)
		player.global_position = world.to_global(Vector3(center.x, look_y + 28.0, center.y))
		if is_vulkan and pilot != null:
			pilot.global_position = world.to_global(eye)
			pilot.look_at(world.to_global(look), Vector3.UP)
		await physics_frame
		var s := audit_live_stats(tag)
		audit_live_dynamic_meshes_once(tag)
		if bool(s.get("ready", false)) and center.distance_to(Vector2(float(s.get("west_m", 0.0)) + 256.0, float(s.get("north_m", 0.0)) + 256.0)) <= 96.0:
			return true
	return false


# ==============================================================================
# Phase 2 · Act 2: 多处破坏施工“留着不还原”（大坝+注水+引水渠+浅湖孔+深湖孔+接岸孔共存）
# ==============================================================================
func run_act2_persistent_multi_edits() -> void:
	var t0 := Time.get_ticks_msec()
	print("=== Phase 2 · Act 2: 连续施工 4 处大型水工/底孔破坏并全程保留不还原 ===")
	clock.set_target_rate(1.0)

	# 现场 1: 主河修筑半开闸拦河大坝 + 人工水源 + 侧岸引水沟（不清除！）
	var r_lv := float(world.get_river_at(RIVER_MAIN.x, RIVER_MAIN.y).get("level", 1235.0))
	await fly_segment_unpaused("to_river_works", Vector3(RIVER_MAIN.x - 36.0, r_lv + 34.0, RIVER_MAIN.y + 36.0),
		Vector3(RIVER_MAIN.x, r_lv, RIVER_MAIN.y), RIVER_MAIN, 1.2, 10)
	await orbit_until_window_near(RIVER_MAIN, r_lv, 25.0, "river_works_focus")
	r_lv = float(world.get_river_at(RIVER_MAIN.x, RIVER_MAIN.y).get("level", r_lv))

	var pre_works_rev := int(world.get_dynamic_water_stats().get("works_revision", 0))
	active_dam_id = world.add_dynamic_water_dam({
		"x": RIVER_MAIN.x, "z": RIVER_MAIN.y, "yaw_rad": 0.0, "length_m": 80.0, "thickness_m": 4.0,
		"gate_width_m": 12.0, "gate_open": 0.45, "crest_y_m": r_lv + 6.0, "gate_sill_y_m": r_lv - 2.0
	})
	active_source_id = world.add_dynamic_water_source({
		"x": RIVER_MAIN.x, "z": RIVER_MAIN.y + 14.0, "length_m": 8.0, "width_m": 8.0, "yaw_rad": 0.0,
		"flow_m3s": 40.0, "speed_m_s": 1.0, "ramp_s": 0.25
	})
	# 等后台接受最新水工版本后再执行宏观挖渠，避免 replace_bed 因 works_revision 未对齐合法拒单
	var works_deadline := Time.get_ticks_msec() + 10000
	while not stopping and Time.get_ticks_msec() < works_deadline:
		await physics_frame
		var sw := audit_live_stats("wait_works_apply")
		if bool(sw.get("ready", false)) and int(sw.get("works_revision", 0)) >= pre_works_rev + 2:
			break
	var ditch_ok := world.macro_cut_top(RIVER_MAIN.x - 4.0, RIVER_MAIN.y - 2.0, RIVER_MAIN.x + 40.0, RIVER_MAIN.y + 2.0, r_lv - 2.8)
	if active_dam_id <= 0 or active_source_id <= 0 or not ditch_ok:
		fail_hard("ACT2_RIVER_WORKS_FAIL", "主河筑坝(%d)/注水(%d)/挖渠(%s)失败" % [active_dam_id, active_source_id, str(ditch_ok)])
	await fly_segment_unpaused("orbit_river_dam", Vector3(RIVER_MAIN.x + 36.0, r_lv + 28.0, RIVER_MAIN.y - 28.0),
		Vector3(RIVER_MAIN.x, r_lv, RIVER_MAIN.y), RIVER_MAIN, 1.4, 8)
	if is_vulkan and pilot:
		await record_milestone_thumb(2, "3_活河半开闸大坝与引水渠", pilot.global_transform)

	# 现场 2 & 3: 飞往东部湖区，在浅湖凿 16m 孔 + 在主深湖凿 32m 大孔（均保留不还原！）
	var sh_lv := float(world.get_river_at(LAKE_SHALLOW.x, LAKE_SHALLOW.y).get("level", 1250.0))
	await fly_segment_unpaused("transit_to_lakes", Vector3(LAKE_SHALLOW.x - 35.0, sh_lv + 36.0, LAKE_SHALLOW.y + 35.0),
		Vector3(LAKE_SHALLOW.x, sh_lv, LAKE_SHALLOW.y), LAKE_SHALLOW, 2.2, 12)
	await orbit_until_window_near(LAKE_SHALLOW, sh_lv, 30.0, "shallow_hole_focus")
	var sh_ok := world.macro_punch(LAKE_SHALLOW.x - 8.0, LAKE_SHALLOW.y - 8.0, LAKE_SHALLOW.x + 8.0, LAKE_SHALLOW.y + 8.0)
	if not sh_ok:
		fail_hard("ACT2_SHALLOW_HOLE_FAIL", "浅湖 16m 贯穿凿洞失败")

	var lk_lv := float(world.get_river_at(LAKE_MAIN.x, LAKE_MAIN.y).get("level", sh_lv))
	await fly_segment_unpaused("to_deep_lake_hole", Vector3(LAKE_MAIN.x - 42.0, lk_lv + 36.0, LAKE_MAIN.y + 42.0),
		Vector3(LAKE_MAIN.x, lk_lv - 1.5, LAKE_MAIN.y), LAKE_MAIN, 1.5, 8)
	await orbit_until_window_near(LAKE_MAIN, lk_lv, 25.0, "deep_hole_focus")
	var dp_ok := world.macro_punch(LAKE_MAIN.x - 16.0, LAKE_MAIN.y - 16.0, LAKE_MAIN.x + 16.0, LAKE_MAIN.y + 16.0)
	if not dp_ok:
		fail_hard("ACT2_DEEP_HOLE_FAIL", "主深湖 32m 贯穿凿洞失败")
	# 环绕深湖底孔推进并专门抽检孔口白框/大X光学过曝
	await fly_segment_unpaused("deep_hole_vortex", Vector3(LAKE_MAIN.x + 38.0, lk_lv + 26.0, LAKE_MAIN.y + 32.0),
		Vector3(LAKE_MAIN.x, lk_lv - 2.0, LAKE_MAIN.y), LAKE_MAIN + Vector2(20.0, 0.0), 1.8, 6, true)
	if is_vulkan and pilot:
		await record_milestone_thumb(3, "4_深湖32m开放底孔", pilot.global_transform)

	# 现场 4: 东岸悬崖临岸叠凿孔（专查孔触岛缘拆成 20+ 孤立悬浮短水管 Bug，保留不还原！）
	var coast_y := world.get_surface_height(COAST_HOLE.x, COAST_HOLE.y)
	if not is_finite(coast_y):
		coast_y = 1215.0
	await fly_segment_unpaused("to_coast_hole", Vector3(COAST_HOLE.x - 30.0, coast_y + 32.0, COAST_HOLE.y + 30.0),
		Vector3(COAST_HOLE.x, coast_y - 2.0, COAST_HOLE.y), COAST_HOLE, 1.8, 10)
	await orbit_until_window_near(COAST_HOLE, coast_y, 25.0, "coast_hole_focus")
	var coast_ok := world.macro_punch(COAST_HOLE.x - 8.0, COAST_HOLE.y - 8.0, COAST_HOLE.x + 8.0, COAST_HOLE.y + 8.0)
	if not coast_ok:
		fail_hard("ACT2_COAST_HOLE_FAIL", "东岸临岸孔凿穿失败")
	await fly_segment_unpaused("observe_coast_hole", Vector3(COAST_HOLE.x + 28.0, coast_y + 24.0, COAST_HOLE.y + 28.0),
		Vector3(COAST_HOLE.x, coast_y - 4.0, COAST_HOLE.y), COAST_HOLE, 1.2, 6)

	var s_after := audit_live_stats("act2_summary")
	report.act2_dirty_sites = {
		"wall_s": snappedf(float(Time.get_ticks_msec() - t0) / 1000.0, 0.01),
		"retained_without_clear": true,
		"dam_id": active_dam_id,
		"source_id": active_source_id,
		"ditch_cut": ditch_ok,
		"shallow_hole": sh_ok,
		"deep_hole": dp_ok,
		"coast_hole": coast_ok,
		"edited_hydro_cells": int(s_after.get("edited_hydro_cells", 0)),
		"orphan_vertical_stocks": int(s_after.get("orphan_vertical_stocks", 0))
	}
	print("Act 2 完成: 4 处破坏现场全部保留共存 · edited_cells=%d · orphans=%d" % [
		int(s_after.get("edited_hydro_cells", 0)), int(s_after.get("orphan_vertical_stocks", 0))])


# ==============================================================================
# Phase 2 · Act 3: 零等待全岛变速连续巡飞（14 处天然瀑布全扫 + 季节河 + 急弯 + 村落 + 对角线高速冲刺）
# ==============================================================================
func run_act3_whole_island_unpaused_tour() -> void:
	var t0 := Time.get_ticks_msec()
	print("=== Phase 2 · Act 3: 零等待变速连续巡飞（14 瀑全覆盖 + 季节河 + 村落 + 高速冲刺） ===")
	clock.set_target_rate(1.0)

	# 1) 环岛一笔画连续掠过全部 14 处天然悬崖瀑布（零白名单！含正面、侧翼厚度与代表性岛底云海仰视）
	var falls_flown := 0
	for idx in waterfall_sites.size():
		if stopping:
			break
		var f: Dictionary = waterfall_sites[idx]
		var lip := Vector3(float(f.x), float(f.y), float(f.z))
		var n := Vector3(float(f.nx), 0.0, float(f.nz)).normalized()
		if n.length_squared() < 0.1:
			n = Vector3(0.0, 0.0, 1.0)
		var side := Vector3(-n.z, 0.0, n.x)
		var foot := Vector2(lip.x - n.x * 22.0, lip.z - n.z * 22.0)
		# 从崖外侧翼切向正面俯视，同时检查液幕侧面厚度与唇口衔接
		var dur := 0.9 if quick_mode else 1.45
		await fly_segment_unpaused("fall_%d_approach" % int(f.reach),
			lip + n * 46.0 + side * 32.0 + Vector3.UP * 14.0,
			lip - Vector3.UP * 18.0, foot, dur, 5)
		falls_flown += 1
		if idx == 0 and is_vulkan and pilot:
			await record_milestone_thumb(5, "6_天然大瀑布正面", pilot.global_transform)
		elif idx == mini(4, waterfall_sites.size() - 1) and is_vulkan and pilot:
			await record_milestone_thumb(6, "7_悬崖瀑布侧翼厚度", pilot.global_transform)
		# 对首处高落差瀑布顺势下潜至岛底龙骨以下仰视云海落水，检验无假封底暗井
		if idx == 0:
			var geo := world.get_geology_at(foot.x, lip.y, foot.y)
			var bottom_y := float(geo.get("bottom_y", lip.y - 120.0))
			await fly_segment_unpaused("under_keel",
				Vector3(lip.x + n.x * 64.0, bottom_y - 48.0, lip.z + n.z * 64.0),
				Vector3(lip.x, bottom_y + 6.0, lip.z), foot, 1.3, 6)
			if is_vulkan and pilot:
				await record_milestone_thumb(7, "8_岛底龙骨仰视瀑布", pilot.global_transform)

	report.denominators.falls_flown_near = falls_flown
	if falls_flown != 14 and not stopping:
		fail_hard("FALLS_FLIGHT_INCOMPLETE", "实机连续巡飞未飞完 14 处瀑布: %d / 14" % falls_flown)

	# 2) 巡飞季节河代表群（从 Phase 1 自动索引的 19 条季节河 57..75 中抽选分布于不同象限的河段实飞，覆盖湿河段与自然枯水段）
	var seasonal_targets: Array[Vector3] = []
	for rid in [58, 62, 67, 71, 74]:
		if reach_sites.has(rid):
			var rs_pick: Dictionary = reach_sites[rid]
			seasonal_targets.append(rs_pick.mid as Vector3)
	if seasonal_targets.size() < 5:
		for rid in range(57, 76):
			if reach_sites.has(rid):
				var rs_extra: Dictionary = reach_sites[rid]
				var cand_mid: Vector3 = rs_extra.mid
				if not seasonal_targets.has(cand_mid):
					seasonal_targets.append(cand_mid)
					if seasonal_targets.size() >= 5:
						break
	for s_idx in seasonal_targets.size():
		if stopping:
			break
		var sp: Vector3 = seasonal_targets[s_idx]
		var sy := world.get_surface_height(sp.x, sp.z)
		var base_y: float = sy if is_finite(sy) else sp.y
		await fly_segment_unpaused("seasonal_reach_%d" % s_idx,
			Vector3(sp.x + 28.0, base_y + 22.0, sp.z + 28.0),
			Vector3(sp.x, base_y, sp.z), Vector2(sp.x, sp.z), 1.0 if quick_mode else 1.5, 6)
		if s_idx == 0 and is_vulkan and pilot:
			await record_milestone_thumb(4, "5_季节河谷干湿交界", pilot.global_transform)

	# 3) 贴地低飞掠过常流河急弯、30号河窄槽、支流大汇合口与邑治（村062）临水聚落
	var river_landmarks: Array = [
		["river_bend_eye", RIVER_BEND, 2.2],
		["reach30_narrow", RIVER_REACH30, 3.0],
		["river_confluence", RIVER_CONFLUENCE, 6.0],
		["town_seat_waterfront", TOWN_SEAT, 16.0]
	]
	for lm_idx in river_landmarks.size():
		if stopping:
			break
		var item: Array = river_landmarks[lm_idx]
		var pos2: Vector2 = item[1]
		var h_off: float = item[2]
		var q_lm := world.get_river_at(pos2.x, pos2.y)
		var y_lm := float(q_lm.get("level", world.get_surface_height(pos2.x, pos2.y)))
		if not is_finite(y_lm):
			y_lm = 1320.0
		await fly_segment_unpaused(str(item[0]),
			Vector3(pos2.x - 18.0, y_lm + h_off, pos2.y + 18.0),
			Vector3(pos2.x + 6.0, y_lm, pos2.y - 6.0), pos2, 1.2 if quick_mode else 1.7, 5)
		if lm_idx == 0 and is_vulkan and pilot:
			await record_milestone_thumb(0, "1_贴地急弯河面", pilot.global_transform)

	# 4) 全岛 28km 对角线高空高速冲刺（测试 ~1000+ m/s 零等待连续掠飞流式不断水 + 晨昏低角度逆光检视）
	var sun := current_scene.get_node_or_null("Sun") as DirectionalLight3D
	var orig_sun_xf: Transform3D = sun.transform if sun != null else Transform3D.IDENTITY
	if sun != null and is_vulkan:
		# 压低太阳仰角至 ~11° 晨昏逆光，专门暴露错法线亮脊与水面过曝伪影
		sun.rotation_degrees = Vector3(-11.0, -35.0, 0.0)
	await fly_segment_unpaused("high_speed_diagonal_sprint",
		Vector3(LAKE_MAIN.x + 400.0, 2250.0, LAKE_MAIN.y + 200.0),
		Vector3(LAKE_MAIN.x - 300.0, 1260.0, LAKE_MAIN.y - 200.0),
		LAKE_MAIN, 2.2 if quick_mode else 3.2, 4)
	if is_vulkan and pilot:
		await record_milestone_thumb(8, "9_高速掠飞与晨昏逆光", pilot.global_transform)
	if sun != null and is_vulkan:
		sun.transform = orig_sun_xf

	audit_fold_registry("act3_end")
	var wf_end := world.get_waterfall_stats()
	report.performance.waterfall_main_peak_ms = maxf(float(report.performance.waterfall_main_peak_ms), float(wf_end.get("peak_ms", 0.0)))
	report.act3_continuous_flight["wall_s"] = snappedf(float(Time.get_ticks_msec() - t0) / 1000.0, 0.01)
	print("Act 3 完成: 连续巡飞 %d 帧 · 最高速 %.0f m/s · 干床暴露 %d 帧 · 视觉抽检 %d 帧" % [
		int(report.act3_continuous_flight.frames), float(report.act3_continuous_flight.max_speed_m_s),
		int(report.act3_continuous_flight.dry_bed_exposure_frames), int(report.act3_continuous_flight.visual_samples)])


# ==============================================================================
# Phase 2 · Act 4: 带着全部破坏飞往邻岛（#16 号岛）核对离岛休眠 + 1 整日气候追算与回访读档
# ==============================================================================
func wait_storage_resume(prev_win: int) -> Dictionary:
	var deadline := Time.get_ticks_msec() + 120000
	while not stopping and Time.get_ticks_msec() < deadline:
		await process_frame
		var s := world.get_dynamic_water_stats()
		if not bool(s.get("storage_busy", false)):
			var st_err := str(s.get("storage_error", ""))
			if not st_err.is_empty():
				fail_hard("CATCHUP_STORAGE_ERR", "离岛追算或读档报错: " + st_err)
				return s
			if bool(s.get("ready", false)) and int(s.get("window_id", 0)) != prev_win:
				return s
	fail_hard("CATCHUP_TIMEOUT", "离岛追算或读档恢复超过 120s 超时")
	return world.get_dynamic_water_stats()


func run_act4_cross_island_sleep_and_catchup() -> void:
	var t0 := Time.get_ticks_msec()
	print("=== Phase 2 · Act 4: 飞往邻岛 (#16) 核对离岛休眠算力 + 24h 跨日气候追算回访 ===")

	# 1) 带着 1 号岛上的大坝、注水源和 3 处底孔直接跨海飞抵邻岛 #16 (51215, -30526)
	var nb_y := world.get_surface_height(NEIGHBOR_ISLAND_16.x, NEIGHBOR_ISLAND_16.y)
	if not is_finite(nb_y):
		nb_y = 420.0
	await fly_segment_unpaused("cross_sea_to_island16",
		Vector3(NEIGHBOR_ISLAND_16.x, nb_y + 65.0, NEIGHBOR_ISLAND_16.y + 40.0),
		Vector3(NEIGHBOR_ISLAND_16.x, nb_y, NEIGHBOR_ISLAND_16.y),
		NEIGHBOR_ISLAND_16, 1.8, 10)

	var landed_island := world.get_island_at(NEIGHBOR_ISLAND_16.x, NEIGHBOR_ISLAND_16.y)
	clock.set_target_rate(10.0)
	var off_frames := 90
	var unfolded_frames := 0
	var solve_ms_sum := 0.0
	var substeps_sum := 0
	for _i in off_frames:
		await physics_frame
		var s := audit_live_stats("off_island_16")
		var sub := int(s.get("fine_substeps_last_step", 0))
		substeps_sum += sub
		if sub > 0:
			unfolded_frames += 1
		solve_ms_sum += float(s.get("physics_solve_ms", 0.0))
	clock.set_target_rate(1.0)

	var dynamic_still_bound_to_1: bool = int(world.get_dynamic_water_stats().get("island", -1)) == 1
	var avg_off_solve_ms := solve_ms_sum / float(off_frames)
	if substeps_sum > 0:
		warn_note("OFF_ISLAND_NOT_HIBERNATED",
			"玩家已飞抵邻岛 #%d，但 1 号岛仍在后台执行 2D SWE 细步 (%d/%d 帧未休眠，均耗 %.2f ms)——扩至全星球前须在离岛边界自动切入休眠归档" % [
				landed_island, unfolded_frames, off_frames, avg_off_solve_ms])

	# 2) 验证带多处脏现场的 .zhws 存档 + 离岛 60s 与 86400s（1 整日气象周期）事件跃迁追算 + 回访读档一致性
	clock.set_target_rate(0.0)
	# 等待后台物理与发布帧彻底停稳：连续 3 帧 revision 与 sim_time_s 均不再变化且 ready == true 后再采集 s_pre 并立即存盘
	var align_deadline := Time.get_ticks_msec() + 20000
	var stable_frames := 0
	var last_rev := -2
	var last_sim_t := -1.0
	var s_pre: Dictionary = world.get_dynamic_water_stats()
	while Time.get_ticks_msec() < align_deadline:
		await process_frame
		s_pre = world.get_dynamic_water_stats()
		var is_rdy: bool = bool(s_pre.get("ready", false)) and not bool(s_pre.get("storage_busy", false))
		var cur_rev := int(s_pre.get("revision", -1))
		var cur_sim_t := float(s_pre.get("sim_time_s", -1.0))
		if is_rdy and cur_rev == last_rev and absf(cur_sim_t - last_sim_t) < 1.0e-12:
			stable_frames += 1
			if stable_frames >= 3:
				break
		else:
			stable_frames = 0
			last_rev = cur_rev
			last_sim_t = cur_sim_t
	s_pre = audit_live_stats("pre_archive")

	var save_slot := out_dir.path_join("island1_dirty_multi.zhws")
	var saved_ok := world.save_dynamic_water_file(save_slot)
	if not saved_ok:
		fail_hard("ZHWS_SAVE_FAIL", "带多处破坏现场保存 .zhws 失败: " + str(world.get_dynamic_water_stats().get("storage_error", "")))

	var catchup_rows: Array = []
	var catchup_spans: Array[float] = [60.0]
	if not quick_mode:
		catchup_spans.append(86400.0)
	for span_s in catchup_spans:
		var before := world.get_dynamic_water_stats()
		var prev_win := int(before.get("window_id", 0))
		var t_before := float(before.get("sim_time_s", 0.0))
		var c_t0 := Time.get_ticks_usec()
		if not world.catchup_dynamic_water(span_s):
			fail_hard("CATCHUP_REJECTED", "离岛追算 %.0fs 请求被拒: %s" % [span_s, str(before.get("storage_error", ""))])
			break
		var after := await wait_storage_resume(prev_win)
		var wall_ms := float(Time.get_ticks_usec() - c_t0) * 0.001
		var kernel_ms := float(after.get("graph_catchup_ms", 0.0))
		var dt_actual := float(after.get("sim_time_s", 0.0)) - t_before
		audit_live_stats("post_catchup_%d" % int(span_s))
		catchup_rows.append({
			"span_s": span_s, "wall_ms": snappedf(wall_ms, 0.1),
			"kernel_ms": snappedf(kernel_ms, 0.1),
			"jumps": int(after.get("catchup_jumps", 0)),
			"shafts_kept": int(after.get("drain_shaft_count", 0))
		})
		if absf(dt_actual - span_s) > 1.0e-5:
			fail_hard("CATCHUP_TIME_DRIFT", "离岛追算 %.0fs 时间偏差 actual=%.6f" % [span_s, dt_actual])
		if kernel_ms > 1500.0:
			fail_hard("CATCHUP_TOO_SLOW", "离岛追算 %.0fs 内核耗时 %.1f ms > 1500 ms，全星球多岛回访将卡顿" % [span_s, kernel_ms])

	# 飞回样板岛并读档校验水账与时间一致性（体积采用 1e-12 相对误差并容许 1e-5 m³ 底噪，时间保持 1e-9）
	var reload_match := false
	if saved_ok:
		var pre_load_win := int(world.get_dynamic_water_stats().get("window_id", 0))
		if world.load_dynamic_water_file(save_slot, false):
			var loaded := await wait_storage_resume(pre_load_win)
			var vol_after := float(loaded.get("current_m3", -1.0))
			var vol_before := float(s_pre.get("current_m3", -2.0))
			var vol_diff := absf(vol_after - vol_before)
			var vol_rel := vol_diff / maxf(1.0, absf(vol_before))
			var t_after := float(loaded.get("sim_time_s", -1.0))
			var t_before_save := float(s_pre.get("sim_time_s", -2.0))
			var t_diff := absf(t_after - t_before_save)
			var vol_ok: bool = (vol_rel < 1.0e-12) or (vol_diff < 1.0e-5)
			var time_ok: bool = t_diff < 1.0e-9
			reload_match = vol_ok and time_ok
			if not reload_match:
				fail_hard("ZHWS_RELOAD_DRIFT", "读档还原水账与存档前不一致 before=%.6f after=%.6f (diff=%s rel=%s dt=%s)" % [
					vol_before, vol_after, fmt_sci(vol_diff), fmt_sci(vol_rel), fmt_sci(t_diff)])
		else:
			fail_hard("ZHWS_LOAD_FAIL", "回访读档失败: " + str(world.get_dynamic_water_stats().get("storage_error", "")))

	clock.set_target_rate(1.0)
	var lk_y := float(world.get_river_at(LAKE_MAIN.x, LAKE_MAIN.y).get("level", 1255.0))
	await fly_segment_unpaused("return_to_island1",
		Vector3(LAKE_MAIN.x - 45.0, lk_y + 42.0, LAKE_MAIN.y + 45.0),
		Vector3(LAKE_MAIN.x, lk_y, LAKE_MAIN.y), LAKE_MAIN, 1.4, 8)
	clock.set_target_rate(0.0)

	report.act4_cross_island = {
		"wall_s": snappedf(float(Time.get_ticks_msec() - t0) / 1000.0, 0.01),
		"neighbor_island_reached": landed_island,
		"dynamic_still_bound_island1": dynamic_still_bound_to_1,
		"off_island_unfolded_frames": unfolded_frames,
		"off_island_avg_solve_ms": snappedf(avg_off_solve_ms, 0.02),
		"catchup_runs": catchup_rows,
		"zhws_save_reload_exact": reload_match
	}
	print("Act 4 完成: 邻岛 #%d 到达 · 离岛未休眠帧 %d/%d · 追算=%s · 读档一致=%s" % [
		landed_island, unfolded_frames, off_frames, str(catchup_rows), str(reload_match)])


# ==============================================================================
# 省 Token 产物落盘：最多 8 张红框故障特写 + 1 张九宫格总览拼图 + 极简中文体检单
# ==============================================================================
func flush_token_stingy_visuals_and_reports() -> void:
	report.wall_seconds = snappedf(float(Time.get_ticks_msec() - started_msec) / 1000.0, 0.1)
	var visual_defect_total := 0

	if is_vulkan:
		# 1) 汇总所有视觉缺陷桶，按严重度全局排序，封顶输出 <= 8 张红框标注图 + 256x256 放大特写
		var all_defects: Array = []
		for kind in defect_buckets:
			for item in defect_buckets[kind]:
				all_defects.append(item)
		all_defects.sort_custom(func(a: Dictionary, b: Dictionary) -> bool: return int(a.score) > int(b.score))
		visual_defect_total = all_defects.size()
		for defect_item in all_defects:
			var d_row: Dictionary = defect_item
			var d_kind := str(d_row.kind)
			var d_stage := classify_issue_stage(d_kind)
			var stage_map_v: Dictionary = report.by_stage
			var v_bucket: Dictionary = stage_map_v[d_stage]
			var v_list: Array = v_bucket["visual_defects"]
			v_list.append("[%s][%s] (%.1f, %.1f) score=%d %s" % [
				d_stage, d_kind, float(d_row.x), float(d_row.z), int(d_row.score), str(d_row.note)])
			v_bucket["visual_count"] = v_list.size()
		var kept := mini(MAX_TOTAL_DEFECT_IMAGES, all_defects.size())
		for i in kept:
			var item: Dictionary = all_defects[i]
			var item_kind := str(item.kind)
			var item_stage := classify_issue_stage(item_kind)
			var base_name := "defect_%02d_%s" % [i + 1, item_kind]
			var boxed := draw_red_box_on_image(item.image as Image, item.box as Rect2i)
			var cropped := crop_around_box(item.image as Image, item.box as Rect2i)
			var p_full := out_dir.path_join(base_name + ".png")
			var p_crop := out_dir.path_join(base_name + "_crop.png")
			if boxed.save_png(p_full) == OK and cropped.save_png(p_crop) == OK:
				report.saved_images.append({
					"file": base_name + ".png",
					"crop": base_name + "_crop.png",
					"stage": item_stage,
					"kind": item_kind,
					"score": int(item.score),
					"x": snappedf(float(item.x), 0.1),
					"z": snappedf(float(item.z), 0.1),
					"note": str(item.note)
				})

		# 2) 合成唯一 1 张 1280x720 九宫格体检总览图 overview_3x3.png（AI 仅看 1 张图即可终审全局质感）
		var sheet := Image.create(1280, 720, false, Image.FORMAT_RGB8)
		sheet.fill(Color(0.08, 0.09, 0.11))
		var valid_thumbs := 0
		for idx in 9:
			var thumb: Image = nine_grid_thumbs[idx]
			if thumb == null:
				continue
			valid_thumbs += 1
			var col_i := idx % 3
			var row_i := idx / 3
			var dst_pt := Vector2i(1 + col_i * 426, row_i * 240)
			sheet.blit_rect(thumb, Rect2i(Vector2i.ZERO, TILE_THUMB), dst_pt)
		if valid_thumbs > 0:
			var sheet_path := out_dir.path_join("overview_3x3.png")
			if sheet.save_png(sheet_path) == OK:
				report["overview_sheet"] = "overview_3x3.png"
				report["overview_tiles_filled"] = valid_thumbs

	var severe_visual: bool = defect_buckets.has("sky_spike") or defect_buckets.has("terrain_or_building_pierce") or \
		defect_buckets.has("water_mesh_tear") or defect_buckets.has("temporal_flicker_pop")
	var all_denominators_covered: bool = int(report.denominators.reaches_uncovered) == 0 and \
		int(report.denominators.lakes_uncovered) == 0 and int(report.denominators.falls_uncovered) == 0

	var stages_dict: Dictionary = report.by_stage
	var st_a: Dictionary = stages_dict["A_physics"]
	var st_b: Dictionary = stages_dict["B_render"]
	var st_c: Dictionary = stages_dict["C_streaming"]
	var ok_a: bool = int(st_a["hard_count"]) == 0 and all_denominators_covered
	var ok_b: bool = int(st_b["hard_count"]) == 0 and not severe_visual
	var ok_c: bool = int(st_c["hard_count"]) == 0
	report.stage_ok = {
		"A_physics": ok_a,
		"B_render": ok_b,
		"C_streaming": ok_c
	}

	report.ok = report.hard_failures.is_empty() and all_denominators_covered and not severe_visual
	if report.ok and visual_defect_total == 0 and report.warnings.is_empty():
		report.verdict = "CLEAN_PASS"
	elif report.ok:
		report.verdict = "PASS_WITH_NOTES"
	else:
		report.verdict = "FAIL"

	# 写机器可读 JSON（移除内存中的 Image 引用，保持纯文本轻量）
	var f_json := FileAccess.open(out_dir.path_join("audit_report.json"), FileAccess.WRITE)
	if f_json:
		f_json.store_string(JSON.stringify(report, "\t", true) + "\n")
		f_json.close()

	# 写极简中文诊断单 audit_summary.txt（AI 读取不到 800 Token 即可掌握全部结论与坐标）
	var d: Dictionary = report.denominators
	var lines := PackedStringArray([
		"# 样板岛 (#6068 岛 1) 全分母快速验收报告",
		"裁决: %s | 模式: %s (%s) | 总耗时: %.1f 秒" % [str(report.verdict), str(report.mode), str(report.gpu), float(report.wall_seconds)],
		"分阶段门禁: A_physics=%s | B_render=%s | C_streaming=%s" % [str(ok_a), str(ok_b), str(ok_c)],
		"",
		"## 1. 全岛分母覆盖账单（严禁漏测）",
		"- 河段: %d / 76 已检 (常流河 %d/57, 季节河 %d/19 [有水=%d, 自然枯水=%d], 常流干点=%d, 未覆盖=%d)" % [
			int(d.reaches_covered), int(d.perennial_covered), int(d.seasonal_covered),
			int(d.seasonal_wet_count), int(d.seasonal_dry_count), int(d.perennial_dry_stations), int(d.reaches_uncovered)],
		"- 湖泊: %d / 30 已检 (未覆盖=%d)" % [int(d.lakes_covered), int(d.lakes_uncovered)],
		"- 天然瀑布: 静态核对 %d / 14, 实机连飞 %d / 14 (未覆盖=%d)" % [
			int(d.falls_covered), int(d.falls_flown_near), int(d.falls_uncovered)],
		"- 全岛静态水网: 扫描 %d 块 / %d 三角形 | 活跃地下暗河: %d 套" % [
			int(d.static_chunks_scanned), int(d.static_tris_scanned), int(d.conduits_active)],
		"",
		"## 2. 守恒、折叠与真移动指标",
		"- 峰值相对质量账差: %s (门禁 < 1e-12) | 负体积=%d | NaN=%d | 孤立失撑水柱=%d | 折叠乒乓告警=%d" % [
			fmt_sci(float(report.conservation.max_relative_mass)), int(report.conservation.negative_volume_events),
			int(report.conservation.nan_inf_events), int(report.conservation.orphan_vertical_stocks_max),
			int(report.conservation.fold_thrashing_alerts)],
		"- 真人步行涉水: 位移 %.1f m, 最大涉水深 %.3f m, 跨迟滞圈换窗 %d 次, 码头泊船=%s" % [
			float(report.act1_walk_wade_ship.get("walked_dist_m", 0.0)),
			float(report.act1_walk_wade_ship.get("max_wade_depth_m", 0.0)),
			int(report.act1_walk_wade_ship.get("live_window_switches", 0)),
			str(report.act1_walk_wade_ship.get("ship_ready", false))],
		"- 零等待变速巡飞: %d 帧, 最高速 %.0f m/s, 裸露干河床=%d 帧, 动态网格坏面=%d, 相邻帧闪烁=%d" % [
			int(report.act3_continuous_flight.frames), float(report.act3_continuous_flight.max_speed_m_s),
			int(report.act3_continuous_flight.dry_bed_exposure_frames), int(report.act3_continuous_flight.dyn_bad_tris),
			int(report.act3_continuous_flight.flicker_events)],
		"- 跨邻岛 (#%s) 与追算: 离岛未休眠细步帧=%d/90, 追算记录=%s, 脏现场读档一致=%s" % [
			str(report.act4_cross_island.get("neighbor_island_reached", "?")),
			int(report.act4_cross_island.get("off_island_unfolded_frames", 0)),
			JSON.stringify(report.act4_cross_island.get("catchup_runs", [])),
			str(report.act4_cross_island.get("zhws_save_reload_exact", false))],
		""
	])
	lines.append("## 3. 分阶段统计 (Stage A / B / C)")
	for stage_key in ["A_physics", "B_render", "C_streaming"]:
		var sb: Dictionary = stages_dict[stage_key]
		var s_ok: bool = bool((report.stage_ok as Dictionary)[stage_key])
		lines.append("- %s [ok=%s]: 硬故障=%d, 视觉异常=%d, 风险提示=%d" % [
			stage_key, str(s_ok), int(sb["hard_count"]), int(sb["visual_count"]), int(sb["warning_count"])])
		for hf in (sb["hard_failures"] as Array):
			lines.append("  * FAIL " + str(hf))
		for vd in (sb["visual_defects"] as Array):
			lines.append("  * VISUAL " + str(vd))
		for wn in (sb["warnings"] as Array):
			lines.append("  * WARN " + str(wn))
	lines.append("")
	if report.hard_failures.is_empty():
		lines.append("## 4. 硬性故障总表 (0 项)")
		lines.append("- 无硬性数据或拓扑故障。")
	else:
		lines.append("## 4. 硬性故障总表 (%d 项 — 纯文字直接定位，0 废图)" % report.hard_failures.size())
		for item in report.hard_failures:
			lines.append("- " + str(item))
	if not report.warnings.is_empty():
		lines.append("")
		lines.append("## 5. 全星扩散风险提示 (%d 项)" % report.warnings.size())
		for w in report.warnings:
			lines.append("- " + str(w))
	if is_vulkan:
		lines.append("")
		lines.append("## 6. 限额视觉证据（防 Token 浪费）")
		if report.has("overview_sheet"):
			lines.append("- 全局九宫格终审拼图 (1 张): overview_3x3.png (含 %s)" % ", ".join(nine_grid_labels))
		if report.saved_images.is_empty():
			lines.append("- 异常红框特写: 0 张（本地规则筛查全绿灯）")
		else:
			for img_item in report.saved_images:
				var img_row: Dictionary = img_item
				lines.append("- [%s][%s] 坐标(%.0f, %.0f) 像素分=%d -> %s / %s (%s)" % [
					str(img_row.stage), str(img_row.kind), float(img_row.x), float(img_row.z), int(img_row.score),
					str(img_row.file), str(img_row.crop), str(img_row.note)])

	var summary_txt := "\n".join(lines) + "\n"
	var f_txt := FileAccess.open(out_dir.path_join("audit_summary.txt"), FileAccess.WRITE)
	if f_txt:
		f_txt.store_string(summary_txt)
		f_txt.close()
	print("\n" + summary_txt)


# ==============================================================================
# 主流程入口与无泄漏优雅退场
# ==============================================================================
func run_all() -> void:
	if change_scene_to_file("res://terrain_review/terrain_sample.tscn") != OK:
		printerr("无法加载样板场景 res://terrain_review/terrain_sample.tscn")
		quit(2)
		return
	while current_scene == null:
		await process_frame

	world = current_scene.get_node("World") as World
	player = current_scene.get_node("Player") as Player
	clock = root.get_node("GameClock") as WorldClock
	dev_tools = root.get_node_or_null("DeveloperTools") as DevTools
	clock.set_target_rate(0.0)

	var load_deadline := Time.get_ticks_msec() + 120000
	while not world.is_loaded() or not current_scene.can_process() or not bool(world.get_dynamic_water_stats().get("ready", false)):
		if Time.get_ticks_msec() >= load_deadline:
			fail_hard("LOAD_TIMEOUT", "样板岛场景与动态水在 120s 内未就绪")
			stopping = true
			break
		await process_frame

	if not stopping:
		await phase1_full_island_ct()
	if not stopping:
		setup_vulkan_funnel()
	if not stopping:
		await run_act1_real_walk_wade_and_ship()
	if not stopping:
		await run_act2_persistent_multi_edits()
	if not stopping:
		await run_act3_whole_island_unpaused_tour()
	if not stopping:
		await run_act4_cross_island_sleep_and_catchup()

	# 优雅收尾与释放校验（零 ObjectDB 泄漏、零残留按键）
	release_all_inputs()
	clock.set_target_rate(0.0)
	if is_instance_valid(player):
		player.visible = true
	if node_added.is_connected(register_visual_proxy):
		node_added.disconnect(register_visual_proxy)
	for vp in views:
		if is_instance_valid(vp):
			vp.queue_free()
	views.clear()
	cameras.clear()

	flush_token_stingy_visuals_and_reports()

	var drain_deadline := Time.get_ticks_msec() + 30000
	var quiet := 0
	while is_instance_valid(world) and quiet < 5 and Time.get_ticks_msec() < drain_deadline:
		await physics_frame
		await process_frame
		quiet = quiet + 1 if world.get_pending_count() == 0 else 0

	if current_scene != null:
		current_scene.queue_free()
	await process_frame
	await physics_frame
	await process_frame
	quit(0 if bool(report.ok) else 1)
