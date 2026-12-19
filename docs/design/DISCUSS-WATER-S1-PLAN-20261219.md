# 切片 S1 开发方案：统一水体光学、通用离床水流与高崖雾帘

日期：2026-12-19  
承接：[全尺度统一水体架构](DISCUSS-UNIFIED-WATER-ARCHITECTURE-20261218.md) · [全局多尺度折叠规范](DISCUSS-GLOBAL-SIMULATION-FOLDING-20261218.md) · [美术规范 v1](../ART-DIRECTION.md)  
开发协作方式：**分 `S1A → 验收 → S1B → 验收` 两步推进**（Codex 实现、主控逐段验收，通过后再开下一段）。  
范围红线：只改 S1 明确列出的模块；**不改** SWE 守恒核（`shallow_water.cpp` / `tiled_macro_water.cpp`）、**不改** `ZHWS`/`ZMTE` 存档格式、**不动** `extern/skyisle-gen` 与 `game/planet/seed42/`。

---

## 一、全局渲染与特效边界（已定案，S1 严格遵守）

1. **归水体着色器（共享 `water_optics.gdshaderinc`）**：屏幕折射、Beer-Lambert 吸收、淡水/预留含沙 `turbidity` 散射、菲涅尔、水下仰视、连续物理卷气度 `aeration (0→1)`（透明液态 → 乳青微泡 → 白沫拉丝）。常规河湖严守 `aeration = 0`，仅临崖超临界加速带（$Fr > 1.1$）给克制微泡过渡。
2. **归轻量独立层**：高崖雾帘限 **1 层**轻量外雾带（严禁多层叠加爆 Overdraw）；大气降雨与未来飞溅水花不走三维流体几何。
3. **禁忌与红线**：禁止河水/瀑布“两张皮”、平顶直管、零厚度漏天纸片、高频斑点噪点、刺眼纯白平涂与低掠角银白假反光；未饱和湿土严守哑光、湿硬岩呈深色微润薄水膜。
4. **性能封顶（RTX 4070 `1440×810`）**：全动态水 Draw Calls `≤ 8`（S1 封顶 `4`）、零额外全屏拷屏、关闭投影；总面数 `≤ 28,000`（`DynamicWater ≤ 20,736`、`Waterfalls ≤ 5,500`、`WaterfallMist ≤ 1,600`、`Dams < 200`，稳守旧 B3 `30,000` 与总纲 `35,000`）；主线程瀑布更新 `< 0.25 ms`、S1 GPU 增量 `≤ 0.35 ms`。
5. **不写死项（留待实机调优）**：对照 `ART-DIRECTION.md` 的水色饱和度/白沫柔和度/微泡具体强度、弹道细节阻尼与噪声参数、后处理与 S2–S4 内部逻辑。

---

## 二、子阶段 S1A：跨系统轻契约 + 几何消缝 + 通用离床水流（纯 C++17）

> 目标：在不动着色器的前提下，落好跨系统底层数据契约、修掉河面临空潜床根因、把瀑布升级为通用 `FreeFallStream` 与单层高崖雾帘几何核，全部由纯 C++ 单测锁死（同时保证 `zhouzhu` DLL 正常编译、旧测试不破）。

### 2.1 文件清单与核心设计

| 文件 | 动作 | 核心实现要求 |
| :--- | :--- | :--- |
| `src/sim/water_parcel.h` | 新增 | `SoluteHandle`（`uint32_t raw=0`，纯水零分配）、`WaterParcel`（`volume_m3`、`enthalpy_m3_c`、`sediment_m3`、`solutes` 及守恒 `mix`/`split`/`temp_c`/`turbidity`）、`WaterFlux`（`flow_m3s`、`enthalpy_rate_m3_c_s`、`sediment_m3s`、`solutes` 及 `integrate(dt)`）。**不改** `swe::State` 布局。 |
| `src/sim/sim_ports.h`<br>`src/sim/fold_contract.h` | 新增 | 4 类端口极轻纯值契约（`FluxProposal`/`FluxAllocation`、`PowerTransfer`、`SignalValue`+`ActuatorRamp`、`SpatialLoad`+`FieldGuard`）与 `FoldState`（`Dormant/Steady/Periodic/Unfolded`）+ 带迟滞回差 `GuardBound`。**不做**调度器或溶质池。 |
| [CMakeLists.txt](../../CMakeLists.txt) | 修改 | 将 `src/sim/*.h` 纳入 `ZHOUZHU_CORE_SOURCES`（纯 C++17，无 Godot 依赖）。 |
| [dynamic_water_mesh.cpp](../../src/terrain/dynamic_water_mesh.cpp) | 修改 | 修复 `corner()`（L66–85）：**真干岸**（`s.land[k] && !wet[k]`）保持 `depth=0` 柔淡不变；**临空湿边**（`!s.land[k]` 且 `d² <= 2` 紧邻湿格 `nearest`）顶点仍落在湿陆格心 `(nearest%n+0.5)*dx, (nearest/n+0.5)*dx`，但写入 `nearest` 的真实 `level`、`depth`、`vx`、`vz`（消除临崖/天窗提前 1–2 m 潜床淡出）。 |
| [waterfall_mesh.h](../../src/terrain/waterfall_mesh.h)<br>[waterfall_mesh.cpp](../../src/terrain/waterfall_mesh.cpp) | 重构 | ① 通用 `FreeFallStream`（`StreamKind`: `CliffMouth / RimSpill / SpillwayJet / CircularJet`；逐列轮廓 `std::vector<StreamLipPoint>`；`radius_m`；`sim::WaterFlux`；`Landing { CloudSea, WaterSurface, Ground, Pending }` 落点坐标；兼容保留 `island/reach/x/z/y/nx/nz/width/flow/strength/lift/measured` 汇总字段供统计与渐进迁移）。<br>② **精细窗内轮廓提取**：将活动 `RimOutlet` 对应的 2 m 湿陆边建有向边图，共享角点（含 90° 天窗拐角与斜切阶梯）且水位差 `≤ 2.5 m` 即连成**单条连续流带**（整圈支持 `closed_loop`）；`lip[k]` 严格锚定 `DynamicWaterMesh` 湿格中心，左右岸端自然收薄至 `thickness → 0`；平滑外法向，并对天窗探测对壁距离限制抛距（不穿对壁）；起段以半格曲率平滑翻唇再切入重力+风阻弹道。<br>③ **精细窗外天然口**：`add_island` 保留已有 0.5 m 断面扫描的多列真实变深轮廓与岸线曲率，不再坍缩成平顶直管；`CircularJet` 复用同一建网管线生成连续收缩闭合圆管。<br>④ **建网与预算**：闭合双壳液柱上限放宽至 **`5,500` 面**（按宽×落差加权分配）；新增世界米制 `uvs (u_m, fall_dist_m)` 与 `uv2s (thickness_m, liquid_end_frac)`；`attributes` 保持 `[2]=strength`、`[3]=lift` 兼容；新增单层高崖雾帘网格 `WaterfallMistMesh`（`drop_m >= 25 m` 且达流量门槛生成，上限 **`1,600` 面**，含风偏展宽参数）。 |
| [tests/swe_rim_fix_checks.inc](../../tests/swe_rim_fix_checks.inc)<br>[tests/core_tests.cpp](../../tests/core_tests.cpp) | 修改 | 同步瀑布面数上限断言 `3500 → 5500`；新增 S1A 专项测试（U 口逐列贴合与 `DynamicWaterMesh` 湿边高程/坐标咬合、天窗 90° 拐角与斜边合链不断缝且不穿对壁、`CircularJet` 圆管建网、`WaterParcel`/`WaterFlux` 守恒混合与零分配、雾帘触发阈值与面数封顶）。 |

### 2.2 S1A 必须避开的源码坑位

- `swe_rim_fix_checks.inc` L90 断言斜崖顶点满足 `3*(p.x-1)+2*(p.z-1) < 1248`，因此 `DynamicWaterMesh` 临空湿边顶点**只能停在湿格心 `(i+0.5)*2`**，不可越过格心外推。
- `verify_hydro_b3_headless.gd` L195 对所有 `depth > 0` 顶点回查 `world.get_river_at(x, z)` 校验水位/流速/水深一致；落回湿格心并取该格真值误差恒为 `0`。
- `swe_rim_fix_checks.inc` L132/L137 断言 `attributes.front()[2]` 为 `strength`，保持通道位不变。

### 2.3 S1A 验收门禁

1. `cmake --build` 编译 `zhouzhu_core_tests` 与 `zhouzhu` DLL 零错误、无新增严重告警（遵守 `docs/BUILD-RIDER.md` 的 `VSLANG` 规则）；
2. `zhouzhu_core_tests`：`swe_b3`、`swe_rim_fix`、`swe_c2`、`swe_d2`、`hydro_conduit_2b2` 及新增 S1A 组全绿；
3. 核查 `git diff`：`shallow_water.*`、`tiled_macro_water.*`、`dynamic_water_state.*`、`extern/skyisle-gen` 零改动。

---

## 三、子阶段 S1B：统一水体光学 + 单层雾帘 + 崖壁受雾打湿 + 全套 E2E

> 目标：在 S1A 验收通过后，接通统一水体光学底座、单层高崖雾帘与 3D 崖壁喷雾打湿，跑通全套无头 E2E，并交付 RTX 4070 实机同机位审图验收。

### 3.1 文件清单与核心设计

| 文件 | 动作 | 核心实现要求 |
| :--- | :--- | :--- |
| [water_optics.gdshaderinc](../../game/shaders/water_optics.gdshaderinc) | 修改 | 保留旧函数签名（保 `river.gdshader` / `lake.gdshader` 零回归）；新增统一入口 `water_optics_shade(...)`：支持连续 `aeration (0→1)`、预留 `turbidity (0→1)`、离床物理液厚光程 $L = \min(\text{ray\_gap}_{\text{scene}}, \text{thickness}/\max(0.25, |\mathbf{N}\cdot\mathbf{V}|))$（反向 Z 天空深度 `<= 1e-6` 防 NaN/Inf）与折射后前景深度防穿透检查。**注意**：存在折射 UV 偏移时，全部透射背景由 `EMISSION` 输出、`ALPHA` 仅作边缘覆盖，杜绝折射与未折射双影。 |
| [island_water.gdshader](../../game/shaders/island_water.gdshader) | 修改 | 接入 `water_optics_shade`；常规河湖与静水严格 `aeration = 0`（画面零退化）；仅超临界临崖加速区（$Fr = |\mathbf{v}|/\sqrt{gh} > 1.1$）叠加极克制 `0 → 0.15` 淡青微泡，自然衔接瀑布翻唇。 |
| [waterfall.gdshader](../../game/shaders/waterfall.gdshader) | 重写 | `#define ISLAND_FRESHWATER` + `#include "res://shaders/water_optics.gdshaderinc"`（与 `island_water` 复用单次 `hint_screen_texture` **零额外拷屏**）；读世界米制 `UV` 与液厚 `UV2`；翻唇段保持透明折射淡水，随速度/落差平滑递增 `aeration` 过渡到乳青水丝与白沫拉丝；高崖在 `liquid_end_frac` 附近平滑消隐交接给雾帘；压低掠射硬边、无高频斑点。 |
| `game/shaders/waterfall_mist.gdshader` | 新增 | `blend_mix, cull_disabled, depth_draw_never`；**不采样 `hint_screen_texture`**，仅用 `hint_depth_texture` 做软深度羽化防硬截线；单层轻雾带顶点吃 `wx_wind.xy` 顺风飘摆，片元复用 `weather.gdshaderinc` 廉价双层米制噪声 + 视角羽化 + 昼夜柔和散射照明。 |
| [ground.gdshader](../../game/shaders/ground.gdshader) | 修改 | 新增 `spray_zone_count`（`≤ 8`）与 `spray_zone_a/b[8]` 3D 喷雾胶囊 Uniform，在 `v_bank.y >= 1.0` 分支**之外**结算（覆盖垂直陡崖 `v_bank.y < 0.5` 与窗口外远景）；严格要求像素处于落差垂直区间、贴近水流/顺风雾帘且**面朝瀑布一侧**才打湿；硬岩（`v_surface.r` 高）暗润薄水膜，泥土严守哑光。 |
| [world.h](../../src/world/world.h)<br>[world_dynamic_water.cpp](../../src/world/world_dynamic_water.cpp) | 修改 | ① `Waterfalls` 挂载 `UV` + `UV2` + `CUSTOM0`；动态属性局部更新必须经 `RenderingServer::mesh_surface_get_format_attribute_stride` / `offset` 查询真实交错步长，禁止硬编码 16 字节。<br>② 挂载独立兄弟节点 `World/WaterfallMist`（单批、关闭投影与物理插值、带曲率 AABB 余量），退场时随 `Waterfalls` 一起回收。<br>③ 选取距焦点最近且活跃的 ≤8 条瀑布，带 `300 s` 风干平滑更新 `ground_material` 的 `spray_zone_*`。 |
| [verify_hydro_b3_headless.gd](../../game/terrain_review/verify_hydro_b3_headless.gd)<br>[verify_hydro_rim_fix_headless.gd](../../game/terrain_review/verify_hydro_rim_fix_headless.gd) | 修改 | B3：`category()` 与 `inventory()` 将 `WaterfallMist` 诚实计入 `tris_dynamic` 与 `calls`（总面仍卡 `≤ 30,000`、Calls `≤ 8`、`shadows == 0`）。<br>RimFix：同步 `Waterfalls` 子上限至 `5,500`，保持 `calls == 1`、`child_count == 0`、`peak_ms < 0.25` 与双模式检查。 |

### 3.2 S1B 验收门禁

1. **全套无头 E2E 顺序跑通（带退出码 0）**：
   - `verify_hydro_b3_headless.gd`
   - `verify_hydro_rim_fix_headless.gd`（`--hydro2` 与 `--phase6` 双模式）
   - `verify_phase2b2_headless.gd`
2. **RTX 4070 实机同机位视觉与性能验收**（需用户确认或授权开窗复核）：
   - 南口 `reach 0`（U 口翻唇一体无缝、前段透明折射、仰视无漏天、近处朝向崖壁湿润）；
   - 503 m 高崖 `reach 31`（摆脱细棍/塑料感，单层风吹雾帘柔和融入云海、贴崖无硬截线）；
   - 人工挖穿天窗（直边/斜边/90° 拐角无提前潜床干坡、无裂口、不穿对壁）；
   - `reach 0` 筑坝闭闸/开闸：液柱、雾帘、崖壁湿润联动消退与恢复；
   - GPU 增量 `≤ 0.35 ms`，水系统 Draw Calls `≤ 4`，零额外全屏拷屏。
