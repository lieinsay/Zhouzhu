# 州渚现行架构

从实际入口沿调用走，一次查清三件事。谁读取输入，谁拥有状态，哪个验证能观察到结果。背景与当前工作范围见 [项目长期上下文](PROJECT-CONTEXT.md)，历史功能切片和验收入口见 [FeatureMap](../.fmap/map.json)。

## 源码目录

`src/` 的顶层是 [Godot 扩展注册入口](../src/register_types.cpp)。同一个机制的规则、状态和场景适配放在同一目录。目录内用文件名引用头文件，跨目录用从 `src/` 起算的路径，例如 `#include "items/item_slots.h"`。

| 要找的代码 | 目录 |
| --- | --- |
| 世界会话、场景装配、岛群换锚与流式加载 | [world](../src/world) |
| 行星坐标、行星表现和远景岛群 | [planet](../src/planet) |
| 源地形、河湖、网格与地面查询 | [terrain](../src/terrain) |
| 进程内生成与游戏包转换 | [generation](../src/generation) |
| 地图浏览、区域地图和行星地图 | [maps](../src/maps) |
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
| 开发者工具、手册和流式计时 | [developer](../src/developer) |
| 任务池、随机数、通用网格类型和解压 | [support](../src/support) |

## 从这里读代码

| 想查什么 | 正常入口与状态归属 | 定向验证 |
| --- | --- | --- |
| 开局、换场景、进入存档 | [项目入口](../game/project.godot)加载 [boot.gd](../game/boot.gd)，由 [DevTools](../src/developer/dev_tools.cpp) 发起换场景。[WorldSession](../src/world/world_session.h) 在请求成功后登记一次性配置，[PlanetScene](../src/world/planet_scene.cpp) 进树时按场景路径领取并装配子节点。 | [world_entry_e2e.gd](../game/tests/world_entry_e2e.gd) 验证剧情开局和失败重试，加 `-- --survival` 验证已有真实包的生存读档和重进。新建世界另查 [planet_world_e2e](../game/tests/planet_world_e2e.tscn)。 |
| 步行操作、背包和提示 | [Expedition](../src/interaction/expedition.cpp) 接 Godot 输入，[步行交互](../src/interaction/walking_interaction.cpp) 汇集候选并使用 [WalkingTargets](../src/interaction/walking_actions.h) 决定 E/X 归属和对应提示。`Expedition::refresh_panel_input` 根据当前面板与 [DevTools](../src/developer/dev_tools.cpp) 叠层应用步行输入锁、鼠标与 HUD 提示。[PlaceHand](../src/placement/place_hand.cpp) 将家具取放交给 [prop_transfer](../src/placement/prop_transfer.cpp)。背包格状态归 [ItemSlots](../src/items/item_slots.h)，合成由 [recipes](../src/items/recipes.cpp) 处理。 | 核心组 `walking_actions` 查抢占顺序，`prop_transfer` 与 `placeables` 查取放和摆放规则。[dev_group_jump_e2e.gd](../game/tests/dev_group_jump_e2e.gd) 加 `-- --panel-input-only` 可查背包、地图和 F2 之间的输入交接。[house_e2e](../game/tests/house_e2e.tscn) 和 [craft_e2e](../game/tests/craft_e2e.tscn) 加 `-- --actions-only` 可定向查门、合成与摆放。[cabin_e2e](../game/tests/cabin_e2e.tscn) 查船舱和甲板摆放，[farm_e2e](../game/tests/farm_e2e.tscn) 查长按农事。 |
| 跨群移动、瞬移和流式加载 | [GroupStream](../src/world/group_stream.cpp) 持有载入、存账、分档、锚点和瞬移请求。[GroupProvider](../src/world/group_provider.cpp) 查包、调度生成并提供同一份请求状态，C++ 读取类型化结果，行星地图与脚本读取 Godot 字典。[PlanetHost](../src/planet/planet_host.cpp) 查询码头、坐标和进度，编排在同一物理帧应用换锚和落点。[FarGroups](../src/planet/far_groups.cpp) 按分辨率和代次应用远景网格。 | [group_request_e2e.gd](../game/tests/group_request_e2e.gd) 校验请求字段、入队后失败和真实细包登记落地。[dev_group_jump_e2e.gd](../game/tests/dev_group_jump_e2e.gd) 用 `--script` 启动，可加 `-- --shipped-retry`、`-- --failure-only` 或 `-- --far-anchor-only`。 |
| 世界包、地形和河湖 | [生成器源码导览](../extern/skyisle-gen/docs/SOURCE-GUIDE.md)从正常入口追到生成规则、配置、状态和产物。[gen_core](../src/generation/gen_core.cpp) 发起岛群请求，[gen_export](../src/generation/gen_export.h) 把结果转成游戏包。[GroupWorld](../src/world/world.cpp) 用 Godot 读包，[WorldGrid](../src/terrain/world_grid.h)、[WorldLakes](../src/terrain/world_lakes.h) 解析源数据，[WorldTerrain](../src/terrain/world_terrain.h) 与[地形块](../src/terrain/terrain_tile.h)还原连续地面、网格与碰撞。 | 按改动选核心组 `gen_format`、`story_lods`、`source_rivers` 或 `world_lakes`。字段口径查 [生成器数据契约](../extern/skyisle-gen/docs/DATA-GUIDE.md)，游戏读入兼容查旧包和 PCK 路径。 |
| 精细河湖的生成、读包和续算 | 离线命令和游戏的 `GroupProvider` 都调用 `gen_core::make_group`，由同一份岛群配置和请求历日决定结果。生成器逐岛写出成熟岩土与水量检查点。玩家接近一座岛时，游戏读取该岛的源面，按当地逐日天气推进到游戏时刻。[生成入口](../src/generation/gen_core.cpp) · [流域包格式](../src/generation/watershed_archive.cpp) · [场景续算](../src/world/world_watershed.cpp) | 从空缓存逐文件比对离线包和游戏按需包，剧情开局另查实际玩家位置与水面。[按需生成对照](../game/tests/watershed_generation_parity.gd) · [剧情开局验收](../game/tests/seed42_rivers_e2e.gd) · [源数据实测](water-evidence/20261128-unified-source/README.md) |
| 本机岛屿地形调查 | [地形调查台](../tools/terrain-view/README.md) 同机位比较两份实际床面，也可按岩土指纹登记细档。[TerrainStudy](../extern/skyisle-gen/core/include/skyisle/island/terrain_study.hpp) 提供剖面、水平切面和局部出口。 | [真实成形和当天水面核对](../tools/terrain-sample/verify_creep.py)、[插值试验实测](../tools/terrain-view/evidence/profile-2.json)和[土量与接边用例](../extern/skyisle-gen/tests/test_terrain_study.py)。 |
| 河湖岸成形验收 | 同一调试服务的 `/shore.html` 按生成源指纹调取旧版和候选的原机位水深、分类、裸地形以及分别开启河岸、湖岸后的高差。 | [原生阶段观测、固定剖面、同历日水情与泥沙收支](../tools/terrain-sample/verify_shores.py) |
| 河槽跨日验收 | 地形台 `/channel.html` 在固定跨谷线上对照真实面通量、湿宽和床面，复用同一相机的源水面图；开局可比 v4、v5、v6 与独立细档。 | [实际时序回放](../tools/terrain-sample/channel_states.py)、[断面收支](../tools/terrain-sample/channel_sections.py) 与[验证入口](../tools/terrain-sample/verify_channel.py)。 |
| 内容工坊 | [目录读取器](../tools/content-studio/studio/catalog.py)解析 C++ 内容表，提供结构化目录与源码指纹。[草稿存储](../tools/content-studio/studio/store.py)在进程内读取，[模型导出](../tools/content-studio/model-export/export-models.mjs)与前端测试通过 [Node 适配](../tools/content-studio/lib/catalog.mjs)读取同一份 JSON。 | 目录、字段类型与源变动检查见 [test_server.py](../tools/content-studio/test_python/test_server.py)，模型覆盖见 [model-export.test.mjs](../tools/content-studio/test/model-export.test.mjs)。 |
| 图片与模型资产库 | [资产草稿存储](../tools/content-studio/studio/asset_drafts.py)归档图片、BLEND 和 GLB，沿用原草稿与主参考图，独立管理回收站。 | [资产库 HTTP 测试](../tools/content-studio/test_python/test_asset_drafts.py)覆盖导入下载、旧草稿与删除恢复，[GLB 预览测试](../tools/content-studio/test/glb-preview.test.mjs)检查场景坐标和模型数据。 |

## 依赖与状态

- [DevTools](../src/developer/dev_tools.cpp) 在 Godot 的 `_input` 阶段接收开发者叠层的 Esc，随后由 Expedition 根据仍打开的面板恢复输入锁和鼠标。M 地图上的编号框可保留焦点。
- Godot 节点负责输入、场景装配、物理和显示。纯 C++ 规则由具体机制持有，例如村落模拟从 [VillageState](../src/settlement/village_state.h) 读取和更新村落账，由 [village_sim](../src/settlement/village_sim.h) 推进时间。编译入口的 [`ZHOUZHU_CORE_SOURCES`](../CMakeLists.txt) 与核心测试共用源码，核心规则可以脱离 Godot 执行。
- 生成器产出地形、地貌与水文，游戏按世界包还原。包格式、缺失字段和版本兼容属于读入契约。`res://` 和 `user://` 的读写走 Godot 文件接口。
- 后台计算使用现有 [JobPool](../src/support/job_pool.h) 与任务通道，场景线程应用结果。追流式加载问题时同时核对任务身份、结果代次、取消与宿主寿命。
- 构建从 [Rider 编译调试说明](BUILD-RIDER.md)进入。定向核心验证使用 [core_tests.cpp](../tests/core_tests.cpp) 中已注册的组名。遇到未知组名时，程序会在执行任何检查前报出名称并退出 2。`.tscn` 用作测试场景，继承 `SceneTree` 的独立脚本按各自说明从 `--script` 启动。

## 沿一次家具操作读代码

1. **玩法业务**　从 [prop_transfer](../src/placement/prop_transfer.cpp) 查摆放或收回能否完成。它核对计划和选中格，协调背包 [ItemSlots](../src/items/item_slots.h) 与摆放账 [Placements](../src/placement/placeables.h)。有货的木箱或空间不足会返回原因。
2. **操作编排**　从 [walking_interaction.cpp](../src/interaction/walking_interaction.cpp) 查这次 E/X 为什么归摆放。[PlaceHand](../src/placement/place_hand.cpp) 准备目标和预览，并根据取放结果刷新背包与提示。
3. **底层 API**　从 [MapHost](../src/world/map_host.h) 和 [PlacedProps](../src/placement/placed_props.cpp) 查地面与碰撞查询。从 [WorksView](../src/construction/works_view.cpp) 查摆放账怎样变成实物，从 [Ship](../src/ships/ship.cpp) 查船上家具怎样跟船同步。
