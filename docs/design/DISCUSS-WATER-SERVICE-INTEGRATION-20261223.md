# 水系统服务（`water_hydrology`）与独立水态调试台接入规范

- 日期：2026-12-23
- 分支基线：`extend-settlements`（关联总架构定案：[DISCUSS-MODULAR-WORLD-SERVICES-20261223.md](DISCUSS-MODULAR-WORLD-SERVICES-20261223.md)）
- 状态：**已定（供并行水系统 V2 研发与合入对齐）**

---

## 一、核心理念：水系统只管“各种状态的水”，地形只是外部容器

在完成生成器拆解与五大独立服务化后，旧的“大一统生成器（`extern/skyisle-gen`）”已被物理移除。现在每个领域都是独立的纯 C++17 服务，Godot 游戏本体只是消费几何帧的薄渲染外壳。

对水系统而言，边界非常纯粹：

1. **水系统服务的核心是“水本身的各种物理状态与水账守恒”**：
   - **坡面薄层漫流（Sheet / Overland Flow）**：降雨或注水落在表面后的汇集与漫流；
   - **沟槽河道流（Channel / River Flow）**：顺沟谷床面流动的明渠水流（水深、流速矢量、流量、天然水力功率、漫滩风险）；
   - **洼地静水蓄积 / 湖泊（Ponded / Lake Water）**：在闭合地形洼地或坝体上游蓄水成池/湖，蓄满后翻越鞍部溢流口继续下泄；
   - **底孔 / 竖井泄流（Vertical Drain / Shaft）**：经天然落水洞或人工凿穿底孔向下的管流/竖井漩涡泄流；
   - **崖唇脱离与空中自由落水（Flight Water / Waterfall）**：水流抵达陡坎、浮空岛崖唇或底孔下口脱离床面，按抛物线弹道形成立体瀑布水舌与水雾；下方若有下层台地则按 `landed_m3` 砸回床面形成跌水潭继续流动，冲出岛界则记入出岛总水账。
2. **水系统绝不自己耦合或复制一套地形实现，而是接入地形模块的只读契约**：
   - 水系统通过必须硬依赖 `ITerrainSurfaceView`（`src/kernel/terrain_surface_view.h`）向地形模块借用“床面几何与介质属性”（高程、坡度梯度、是否出岛悬空 `land == false`、岩层硬度与覆土厚度）；
   - **同一套水状态核心**：
     - 接上 `SyntheticTerrainSurface`（1 ms 合成斜坡沟槽、闭合盆地、阶梯断崖、带孔水池），就能在独立调试台里直接跑出河、湖、瀑布与底孔泄流；
     - 接上 `TerrainGeologyService`（原生造山地形或 `#6068` 自然岛包），就自动在真实山谷、洼地与浮空崖口形成全岛江河、高山湖泊与悬崖瀑布。

---

## 二、接入总服务 `WorldKernel` 的四项标准契约

总服务注册表 `src/kernel/world_service_registry.h` 与总控 `src/kernel/world_kernel.h` 已就绪，水系统服务统一收口于 `src/services/water_hydrology/`（模块 ID：`MOD_WATER_HYDROLOGY = "water_hydrology"`）：

### 1. 模块依赖声明（必须依赖 vs 可选借用）

直接实现 `zhouzhu::kernel::IWorldModule`（`src/kernel/module_contract.h`），依赖关系已在 `make_water_hydrology_descriptor()` 固化：

| 依赖目标模块 | 依赖性质 | 契约接口 | 用途与缺省降级行为 |
| :--- | :--- | :--- | :--- |
| `terrain_geology` | **必须硬依赖**（`required = true`） | `ITerrainSurfaceView`<br>(`src/kernel/terrain_surface_view.h`) | **缺此模块总服务直接拦截启动**。提供床面高程 `effective_elevation_m`、梯度 `(grad_x, grad_z)`、悬崖岛界 `land` 与岩土参数。 |
| `planet_climate` | **可选借用**（`required = false`） | `IClimateForcingView`<br>(`src/kernel/climate_forcing_view.h`) | 已接通时按实时雨强 `rain_intensity_mm_h` / 融雪向床面补水；未启用气候模块时安全降级为无天雨（仅靠初始蓄水、固定泉眼或实验台手动注水演化）。 |
| `building_settlement` | **可选借用·反馈**（`required = false, is_feedback = true`） | `ISettlementOverlayView`<br>(`src/kernel/settlement_overlay_view.h`) | 已接通时读取人工改地/筑坝高程修正与水车取水点；未启用建筑模块时在 100% 纯自然地形上流动。 |

### 2. 对外导出只读水面契约（`IWaterSurfaceView`）

实现 `src/kernel/water_surface_view.h`（`CONTRACT_WATER_SURFACE`）：
- `sample_water(x_m, z_m)`：返回 `has_water`、`water_surface_y_m`、`water_depth_m`、`flow_speed_mps`、`(flow_dir_x, flow_dir_z)`、`floodplain_risk_01`、`available_stream_power_kw`；
- `find_nearest_channel(x_m, z_m, radius_m, r_out)`：供下游生态模块（河漫滩植被/砂矿）、建筑聚落模块（避洪选址、跨河架木桥净空校验、水车水力选址）及总控联合横纵剖面（`WorldKernel::sample_combined_profile`）零耦合查询；
- 纯几何表现数据（水面岸线网格、深孔圆滑口、立体瀑布抛物线水舌与水雾包络，即 `WaterRenderFrame`）保持 **100% 纯 C++17 数据结构（严禁 `#include <godot_cpp/...>`）**，同时喂给独立网页调试台（画剖面与 3D 线框）和 Godot 薄渲染壳（`DynamicWaterMesh` / `WaterfallMesh`）。

### 3. 接入统一折叠观测（`sim::IFoldProvider`）

通过 `IWorldModule::fold_provider()` 接入总控 `sim::FoldRegistry`（`src/sim/fold_observability.h`）：
- 汇报各流域/宏块单元处于 `Steady`（稳态代数流）、`Guarded`（守卫折叠跳跃）还是 `Active`（精细浅水+瀑布弹道实时解算）；
- 汇报跨状态切换耗时、边界乒乓抖动计数，以及全岛总水账（含空中飞水与 `landed_m3` 回注水账）的守恒残差；
- 接入后无需额外写总控前端，直接在 `zhouzhu_world_kernel_lab`（`.\tools\kernel-lab\Start-KernelLab.ps1`）与气候、地形、生态、建筑聚落同屏联调。

### 4. 与现有代码的无冲突合入路径

为保证主分支水系统 V2 零冲突合入，`extend-settlements` 分支在拆分五大服务时**未触碰** `src/terrain/dynamic_water_*`、`tiled_macro_water*`、`flight_water*`、`vertical_drain*`、`waterfall_mesh*`、`water_render_frame*`：
- 当前 `src/services/water_hydrology/water_hydrology_service.h/.cpp` 已搭好 `IWorldModule + IWaterSurfaceView + IFoldProvider` 标准外壳及创世静态水文河网/湖泊基线；
- 合入水系统 V2 时，将纯 C++17 的动态水与瀑布/底孔演化核心挂入 `WaterHydrologyService::runtime_step(dt_s)`，用创世水文给初始河湖水体，用运行时动态水接棒演进河、湖、瀑布、凿洞与筑坝，Godot 节点层只保留纯渲染网格提交。

---

## 三、独立水系统调试台（`zhouzhu_water_lab.exe`）双职责规范

所有世界服务模块（已落地的 `zhouzhu_world_kernel_lab`、`zhouzhu_settlement_lab` 及后续水系统等所有模块）统一遵守 **“唯一 C++ 真身 + 两大法定职责”** 准则——服务本身不写副本代码，与游戏运行时共享 100% 同一份纯 C++17 核心，其独立调试台必须同时承担以下两项职责：

- **职责一：真实游戏运行态的单科透视观察**（加载 `#6068` / `hydro2` 真实岛包或运行态快照，原样重现游戏里的完整水系统状态，剥离重型渲染与无关系统干扰，针对性切剖面、查每笔水账与折叠切换）；
- **职责二：脱离大世界的任意极端情况调试**（基于 1 ms 人造地形试块与任意凿洞/筑坝/注水/暴雨操作，穷举测试真实地图上未必刚好同时出现的极端流态组合）。

具体形态要求：

1. **纯 C++17 后端可执行程序（零 `godot-cpp` 链接，增量编译 1～2 秒，仅绑定 `127.0.0.1`）**：
   - **合成地形四态考场（1 ms 秒开）**：基于 `ITerrainSurfaceView` 内置斜坡沟槽（测河）、闭合洼地（测蓄水成湖与漫溢）、悬崖/阶梯台地（测翻唇瀑布抛物线与 `landed_m3` 跌水潭）、带底孔水池（测竖井泄流与漩涡）；
   - **真实岛群地形考场**：加载 `#6068` 或 `hydro2` 自然地形底片，支持实时步进/快进、移动精细窗、凿洞/筑坝/定点注水与暴雨注入。
2. **纯 HTML/Canvas 前端 + `--audit` CLI 自检**：
   - **2D 水态与折叠状态图**：分色显示河道流、静水湖、瀑布脱离唇口、底孔及 `Active / Guarded / Steady` 折叠态与乒乓报警；
   - **任意画线切剖面**：同框画出地形床面、水面贴合线、底孔剖面与崖口翻唇抛物线水舌（一眼查出水体悬空、穿床或岸线爬坡伪影）；
   - **局部 3D 纯几何线框视图**：直接透视 `WaterRenderFrame` 线框，排查凹角自交、折线锯齿与孤立水块；
   - **`--audit` 命令行自动化巡检**：输出 JSON 水账守恒残差、各水态体积与退出码，供人工与 AI 秒级回归验收。
