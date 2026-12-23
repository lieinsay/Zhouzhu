# 周渚现行架构

从实际入口沿调用走，一次查清三件事：谁读取输入，谁拥有状态，哪个验证能观察到结果。文档总览见 [文档总导航](README.md)，项目基线与长期边界见 [项目长期上下文](PROJECT-CONTEXT.md)，历史功能切片见 [FeatureMap](../.fmap/map.json)。

## 源码目录

`src/` 的顶层是 [Godot 扩展注册入口](../src/register_types.cpp)。同一个机制的规则、状态和场景适配放在同一目录。目录内用文件名引用头文件，跨目录用从 `src/` 起算的路径，例如 `#include "items/item_slots.h"`。

| 要找的代码 | 目录 |
| --- | --- |
| 世界会话、场景装配、岛群换锚与流式加载 | [world](../src/world) |
| 行星坐标、行星表现和远景岛群 | [planet](../src/planet) |
| 源地形、河湖、动态水文、宏观地质与网格 | [terrain](../src/terrain) |
| 自然行星、岛群、地质、水系、天气与资源的形成 | [generator](../src/generator) · [静态库划分](../cmake/generator/CMakeLists.txt) |
| 进程内生成、游戏包转换与逐岛供水制包 | [generation](../src/generation) |
| 岛体、天气、天然供水的独立读包与版本校验 | [island_data](../src/island_data/island_package.h) · [读包测试](../tests/island_data_tests.cpp) |
| 既有世界服务适配与总控 | [services](../src/services) · [kernel](../src/kernel) |
| 地图浏览、区域地图、动态水图层和行星地图 | [maps](../src/maps) |
| 时钟、历法、季节、天气、海面和天空 | [environment](../src/environment) |
| 玩家与步行操作、输入归属和暂停菜单 | [interaction](../src/interaction) |
| 物品目录、背包和合成 | [items](../src/items) |
| 家具与容器的摆放、收回、预览和实物 | [placement](../src/placement) |
| 搭建、挖垒、建筑与室内模板 | [construction](../src/construction) |
| 农事、作物生长与地块账 | [farming](../src/farming) |
| 村址、村庄模拟、村民和远处结算 | [settlement](../src/settlement) |
| 空艇、停泊、改装和货运 | [ships](../src/ships) |
| 采集、资源点与散布物 | [resources](../src/resources) |
| 共享材质、模型绑定和角色外观 | [art](../src/art) |
| 开发者工具、手册、水工调试台与全局水流图 | [developer](../src/developer) |
| 任务池、随机数、通用网格类型和解压 | [support](../src/support) |

## 从这里读代码

| 想查什么 | 正常入口与状态归属 | 定向验证 |
| --- | --- | --- |
| 开局、换场景、进入存档 | [项目入口](../game/project.godot) 加载 [boot.gd](../game/boot.gd)，由 [DevTools](../src/developer/dev_tools.cpp) 发起换场景。[WorldSession](../src/world/world_session.h) 在请求成功后登记一次性配置，[PlanetScene](../src/world/planet_scene.cpp) 进树时按场景路径领取并装配子节点。 | [world_entry_e2e.gd](../game/tests/world_entry_e2e.gd) 验证剧情开局和失败重试，加 `-- --survival` 验证生存读档和重进；新建世界查 [planet_world_e2e](../game/tests/planet_world_e2e.tscn)。 |
| 步行操作、背包和提示 | [Expedition](../src/interaction/expedition.cpp) 接 Godot 输入，[步行交互](../src/interaction/walking_interaction.cpp) 汇集候选并由 [WalkingTargets](../src/interaction/walking_actions.h) 决定 E/X 归属与提示。`Expedition::refresh_panel_input` 协调面板、输入锁与 [DevTools](../src/developer/dev_tools.cpp)。[PlaceHand](../src/placement/place_hand.cpp) 经 [prop_transfer](../src/placement/prop_transfer.cpp) 处理家具取放；背包归 [ItemSlots](../src/items/item_slots.h)，合成由 [recipes](../src/items/recipes.cpp) 处理。 | 核心组 `walking_actions`、`prop_transfer`、`placeables`；[dev_group_jump_e2e.gd](../game/tests/dev_group_jump_e2e.gd) `-- --panel-input-only`；[house_e2e](../game/tests/house_e2e.tscn)、[craft_e2e](../game/tests/craft_e2e.tscn)、[cabin_e2e](../game/tests/cabin_e2e.tscn)、[farm_e2e](../game/tests/farm_e2e.tscn)。 |
| 跨群移动、瞬移和流式加载 | [GroupStream](../src/world/group_stream.cpp) 持有载入、存账、分档、锚点和瞬移请求；[GroupProvider](../src/world/group_provider.cpp) 查包并调度生成；[VisitCache](../src/world/visit_cache.h) 负责走访群包的 FIFO 淘汰与重访。[PlanetHost](../src/planet/planet_host.cpp) 编排换锚落点，[FarGroups](../src/planet/far_groups.cpp) 按代次更新远景。 | 核心组 `visit_cache`、`story_lods`；[group_request_e2e.gd](../game/tests/group_request_e2e.gd)、[dev_group_jump_e2e.gd](../game/tests/dev_group_jump_e2e.gd) 与 [paged_visits_e2e.gd](../game/tests/paged_visits_e2e.gd)。 |
| 世界包、源地形与静态河湖 | [行星入口](../src/generator/src/planet/stage4.cpp) 和[岛群入口](../src/generator/src/island/generate.cpp) 组织自然生成。[gen_core](../src/generation/gen_core.cpp) 发起岛群生成，[gen_export](../src/generation/gen_export.h) 转游戏包；[watershed_archive](../src/generation/watershed_archive.cpp) 与 [world_watershed](../src/world/world_watershed.cpp) 管流域包与续算。[GroupWorld](../src/world/world.cpp) 读包，[WorldGrid](../src/terrain/world_grid.h)、[WorldLakes](../src/terrain/world_lakes.h)、[WorldTerrain](../src/terrain/world_terrain.h) 与 [TerrainTile](../src/terrain/terrain_tile.h) 还原地面、网格与碰撞。 | 核心组 `gen_format`、`source_rivers`、`world_lakes`、`watershed_archive`；字段口径查 [逐岛包与读取契约](design/P1-NATURAL-GENERATOR-20261223.md)；E2E 查 [watershed_generation_parity.gd](../game/tests/watershed_generation_parity.gd) 与 [seed42_rivers_e2e.gd](../game/tests/seed42_rivers_e2e.gd)。 |
| `ZIB1 v5` 连续三维岛体与河岸行走 | [IslandBodyView](../src/terrain/island_body_view.h) 承载 `ZIB1 v5` 无损分页读取、河湖水面与五层三维地质采样；内陆叶块与 80 m 落地窗用 `0.5 m` 规则 `HeightMapShape3D`（海岸/开挖回退 2 m 双三角）配合物理插值保障河岸流畅行走。 | 核心组 `island_body_connections`、`island_body_pages`、`island_body_contacts`、`island_body_storage`、`island_body_view`；无头 E2E 查 [riverbank_walk_e2e.gd](../game/tests/riverbank_walk_e2e.gd) 与 [verify_body3d_headless.gd](../game/terrain_review/verify_body3d_headless.gd)；样板启动 [Play-Body3D.cmd](../tools/terrain-sample/Play-Body3D.cmd)（`--phase6` / `--visits`）。 |
| 运行时动态水文、湿岸与瀑布 | [island_package](../src/island_data/island_package.h) 校验整套天然输入，[island_hydro](../src/generation/island_hydro.h) 保留兼容入口；纯 C++17 核心包括 2D 浅水 [shallow_water](../src/terrain/shallow_water.h)、亚格水力表 [hydraulic_table](../src/terrain/hydraulic_table.h)、全岛 32 m 宏观分块与双向 Reflux 耦合 [tiled_macro_water](../src/terrain/tiled_macro_water.h)、稳态收敛缓存 [steady_water](../src/terrain/steady_water.h) 与水工覆写 [water_works](../src/terrain/water_works.h)。场景桥接在 [dynamic_water_runtime](../src/terrain/dynamic_water_runtime.h) 与 [world_dynamic_water](../src/world/world_dynamic_water.cpp)，三圈水面/湿岸/瀑布渲染在 [dynamic_water_mesh](../src/terrain/dynamic_water_mesh.h)、[wet_shore](../src/terrain/wet_shore.h)、[waterfall_mesh](../src/terrain/waterfall_mesh.h) 及 [island_water.gdshader](../game/shaders/island_water.gdshader)、[water_optics.gdshaderinc](../game/shaders/water_optics.gdshaderinc)、[waterfall.gdshader](../game/shaders/waterfall.gdshader)。 | 核心组 `hydro_a0`、`swe_a1`..`swe_a4`、`swe_b1`..`swe_b3`、`swe_c1`、`swe_c2`、`swe_d2`、`swe_15a`、`swe_15b`、`swe_rim_fix`；无头 E2E 查 `game/terrain_review/verify_hydro_*_headless.gd`；样板启动 `Play-Body3D.cmd --hydro1` / `--hydro2`。 |
| 宏观改地、三维地质与暗河水账 | 四层轻量化宏观削除账本在 [macro_terrain_edits](../src/terrain/macro_terrain_edits.h)，地质剖露与贯穿判定在 [macro_geology](../src/terrain/macro_geology.h)，改地后集水/海拔产流重算在 [hydro_recalc](../src/terrain/hydro_recalc.h)，地表与有限暗河双向水力连接在 [conduit](../src/terrain/conduit.h)，场景接入在 [world_macro_terrain](../src/world/world_macro_terrain.cpp)。开发者交互与观测在 `F9` [HydroPanel](../src/developer/hydro_panel.h) 与 `F10` [HydroView](../src/developer/hydro_view.h)，玩家地图动态水层在 [water_map_layer](../src/maps/water_map_layer.h)。 | 核心组 `macro_geo_2a1`、`macro_geo_2a2`、`hydro_recalc_2b1`、`hydro_conduit_2b2`；无头 E2E 查 [verify_phase2a2_headless.gd](../game/terrain_review/verify_phase2a2_headless.gd)、[verify_phase2b1_headless.gd](../game/terrain_review/verify_phase2b1_headless.gd)、[verify_phase2b2_headless.gd](../game/terrain_review/verify_phase2b2_headless.gd) 与 [verify_hydro_view_headless.gd](../game/terrain_review/verify_hydro_view_headless.gd)。 |
| 内容工坊与资产库 | [目录读取器](../tools/content-studio/studio/catalog.py) 解析 C++ 内容表与源码指纹；[草稿存储](../tools/content-studio/studio/store.py) 管玩法草稿；[资产草稿存储](../tools/content-studio/studio/asset_drafts.py) 管图片/BLEND/GLB 资产库；[模型导出](../tools/content-studio/model-export/export-models.mjs) 经 [Node 适配](../tools/content-studio/lib/catalog.mjs) 共读目录 JSON。正式美术绑定见 [CONTENT-STUDIO.md](CONTENT-STUDIO.md)。 | [test_server.py](../tools/content-studio/test_python/test_server.py)、[test_asset_drafts.py](../tools/content-studio/test_python/test_asset_drafts.py)、[model-export.test.mjs](../tools/content-studio/test/model-export.test.mjs)、[glb-preview.test.mjs](../tools/content-studio/test/glb-preview.test.mjs) 与核心组 `dev_manual`。 |
| 历史本地地貌调查台（按需参考） | 早期床面/河岸本地调查工具位于 [terrain-view](../tools/terrain-view/README.md) 与 [terrain-sample](../tools/terrain-sample/README.md)（依赖生成器 [TerrainStudy](../src/generator/include/skyisle/island/terrain_study.hpp)）。 | 旧仓 4f78407 的 test_terrain_study.py 及 `tools/terrain-sample/verify_*.py`。 |

## 依赖与状态

- [DevTools](../src/developer/dev_tools.cpp) 在 Godot `_input` 阶段接收开发者叠层（含 `F2`、`F6`、`F8`、`F9`、`F10`）的 Esc，随后由 `Expedition` 根据仍打开的面板恢复输入锁和鼠标。`M` 地图编号框保留输入焦点；工程级全岛水流观测已剥离至 `F10`，`M` 地图保持纯粹玩家舆图。
- Godot 节点负责输入、场景装配、物理和显示；纯 C++ 规则由具体机制持有（如 [VillageState](../src/settlement/village_state.h) / [village_sim](../src/settlement/village_sim.h) 与全部 SWE / 宏观水文核心）。[`ZHOUZHU_CORE_SOURCES`](../CMakeLists.txt) 与核心测试共用源码，核心规则可脱离 Godot 执行。
- 生成器产出初始地形、地质与水文；游戏负责还原与运行时演变。包格式、缺失字段和版本兼容属于读入契约；`res://` 与 `user://` 读写一律走 Godot `FileAccess` / `DirAccess`。
- 后台计算使用 [JobPool](../src/support/job_pool.h) 与任务通道，场景线程应用快照/结果。排查流式加载或动态水异步问题时，同时核对任务身份、结果代次、取消与宿主寿命。
- 构建从 [Rider 编译调试说明](BUILD-RIDER.md) 进入。定向核心验证使用 [core_tests.cpp](../tests/core_tests.cpp) 中已注册的组名；未知组名会在执行前报错并退出 2。`.tscn` 用作测试场景，继承 `SceneTree` 的脚本按各自入口经 `--script` 启动。

## 沿一次家具操作读代码

1. **玩法业务**：从 [prop_transfer](../src/placement/prop_transfer.cpp) 查摆放或收回能否完成，核对背包 [ItemSlots](../src/items/item_slots.h) 与摆放账 [Placements](../src/placement/placeables.h)。
2. **操作编排**：从 [walking_interaction.cpp](../src/interaction/walking_interaction.cpp) 查这次 E/X 为何归摆放，由 [PlaceHand](../src/placement/place_hand.cpp) 准备预览并刷新背包与提示。
3. **底层 API**：从 [MapHost](../src/world/map_host.h) 与 [PlacedProps](../src/placement/placed_props.cpp) 查地面与碰撞查询；从 [WorksView](../src/construction/works_view.cpp) 查实物生成，从 [Ship](../src/ships/ship.cpp) 查船上家具同步。
