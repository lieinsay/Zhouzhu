# 世界服务模块化、生成器分步吸收与总服务依赖图架构定案

日期：2026-12-23  
分支：`extend-settlements`  
关联：[人类影响解耦与聚落演化设计](DISCUSS-HUMAN-SETTLEMENT-ARCHITECTURE-20261222.md) · [全局多尺度仿真与跨系统折叠规范](DISCUSS-GLOBAL-SIMULATION-FOLDING-20261218.md)  
文档状态：**用户已定核心方向——将游戏引擎（Godot）彻底退化为纯粹的渲染表现与输入外壳；逐步拆解并吸收旧生成器子模块（`extern/skyisle-gen`），把全部创世生成与运行期推演统一拆分为独立纯 C++17 业务服务模块 + 各自独立轻量调试台（Lab），由顶层总服务（`WorldServiceRegistry`）统一管理模块启停、校验并输出「必须硬依赖 vs 可选数据借用」依赖图、对接全局折叠调度。分 6 步由独立开发会话逐块实施、主控会话逐块卡关验收。**

---

## 一、核心架构原则

1. **游戏客户端只做表现壳**：Godot 仅负责最终三维网格/材质光影渲染、音频与玩家键鼠输入转发；任何物理、地貌、水文、生态与建筑聚落权威逻辑均为零 Godot 依赖的纯 C++17 服务模块。
2. **创世生成与运行时同源模块化**：废除“包办一切的上帝黑盒生成器”。创世生成只是各独立服务模块按拓扑依赖顺序依次执行的开局前演化/构建阶段；最终完全吸收 `extern/skyisle-gen/core` 中的纯自然 C++ 算法并移除该子模块（已废弃的旧诸邦政治 ⑤–⑨ 与旧死盒聚落/农田彻底淘汰，严禁恢复早年已撤回的集水核与额外凝结水）。
3. **显式区分「必须依赖（Hard Dependency）」与「可选数据借用（Optional Borrow）」**：
   - **必须依赖（`required = true`）**：缺少该上游模块则本模块无法成立（例如水系、建筑群、生态均必须依赖地形底片提供空间高程尺子），总服务在启动自检时严厉拦截报错；
   - **可选数据借用（`required = false`）**：上游模块在场时自动接通只读数据契约或 `sim_ports.h` 端口（如建筑群借用水系的水深避洪与水力功率、借用气候算淋雨霉变）；上游不在场时自动安全降级独立运行——从而保证**每个单模块调试台（Lab）只需挂载 `地形底片 + 自身` 即可 1～2 秒增量编译、毫秒级秒开调试**。
4. **唯一地形高度尺子与零悬空接地**：地形服务对外暴露极薄的只读采样契约 `ITerrainSurfaceView`（支持 1 ms 人造测试斜坡/河沟试块与真实 `#6068` 岛体无缝切换）。建筑台基四角与吊脚木桩必须逐角探底扎入该高度场，由独立实验台剖面尺与 CLI 自动巡检卡死 `悬空格数 == 0`、`埋土格数 == 0`。
5. **唯一真身与独立调试台（Lab）双职责长期准则**（当前已落地模块与后续所有新系统一律遵守）：
   - **零副本唯一真身**：每个业务模块只有唯一一份纯 C++17 服务核心，挂上 Godot 外壳就是正式游戏，挂上本机 HTTP/HTML 实验台外壳就是调试工具，严禁维护“游戏一套、调试工具另一套副本”；
   - **职责一（真实运行态的单科透视观察）**：实验台必须支持加载真实岛群包或运行态存档快照，原样呈现游戏运行时该特定功能的完整状态，剥离其他系统与重型 3D 渲染干扰，支持随时暂停、切横纵剖面、查内部细账与折叠状态机；
   - **职责二（脱离大世界的任意极端情况调试）**：实验台必须支持 1 ms 人造几何试块与任意注入/破坏操作，穷举调试真实地图上未必凑齐的极端边界组合，并提供 `--audit` CLI JSON 自动巡检接口（增量编译 1～2 秒，HTTP 仅绑定 `127.0.0.1`）。

---

## 二、五大业务服务与顶层总服务依赖图

- 实线 `==>`：**必须依赖（Hard Dependency）**
- 虚线 `-.->`：**可选数据借用（Optional Borrow）**

```mermaid
flowchart TD
    Kernel["总服务 WorldServiceRegistry + 全局折叠监控\n(模块注册 / 防环拓扑自检 / 依赖图导出 / FoldRegistry)"]
    Climate["1. 行星与气候服务\nplanet_climate"]
    Terrain["2. 地形与五层岩土服务\nterrain_geology"]
    Water["3. 水系与水动力服务\nwater_hydrology"]
    Ecology["4. 生态与天然矿脉服务\necology_resources"]
    Settlement["5. 建筑群与聚落服务\nbuilding_settlement"]

    Kernel --> Climate
    Kernel --> Terrain
    Kernel --> Water
    Kernel --> Ecology
    Kernel --> Settlement

    Terrain -.->|"创世风化参数(可选)"| Climate
    Climate -.->|"削山局地地形雨重算(可选)"| Terrain

    Water ==>|"必须依赖：床面高程与岩层孔隙"| Terrain
    Water -.->|"可选借用：逐日降水与融雪"| Climate

    Ecology ==>|"必须依赖：地面高程坡度与岩性"| Terrain
    Ecology -.->|"可选借用：湿岸水深与潜水面"| Water
    Ecology -.->|"可选借用：季相温度与雪线"| Climate

    Settlement ==>|"必须依赖：地面高程与坡度尺子"| Terrain
    Settlement -.->|"可选借用：水深避洪/架桥/水车功率"| Water
    Settlement -.->|"可选借用：林矿储量扣减与选址"| Ecology
    Settlement -.->|"可选借用：降雨霉变与气温取暖"| Climate

    Terrain -.->|"可选叠加：台基挖填与水工改地贴片"| Settlement
    Ecology -.->|"可选叠加：清树掩码与踩踏路痕"| Settlement
```

| 服务 ID | 中文名 | 必须依赖 (`required=true`) | 可选数据借用 (`required=false`) | 对外核心只读契约 / 端口 |
| :--- | :--- | :--- | :--- | :--- |
| `planet_climate` | 行星与气候服务 | 无 | `terrain_geology` | 历法、大气垂直标高、四季与逐日雨温 `IClimateForcingView` |
| `terrain_geology` | 地形与五层岩土服务 | 无 | `planet_climate`, `water_hydrology`, `building_settlement` | 薄地面与岩层采样 `ITerrainSurfaceView`（含人造试块与实岛适配） |
| `water_hydrology` | 水系与水动力服务 | `terrain_geology` | `planet_climate`, `building_settlement` | 水深/水位/流速查询 `IWaterSurfaceView`、`sim::FluxPort / PowerTransfer / SpatialLoad` |
| `ecology_resources` | 生态与天然矿脉服务 | `terrain_geology` | `water_hydrology`, `planet_climate`, `building_settlement` | 林草覆被与天然矿脉/泉眼查询 `IEcologyResourceView` |
| `building_settlement` | 建筑群与聚落服务 | `terrain_geology` | `water_hydrology`, `ecology_resources`, `planet_climate` | 构件房间/三形态设施/地表留痕贴片/跨岛脉冲贸易快照 |
| `world_kernel`（总服务） | 模块总服务与折叠编排 | 无具体业务耦合 | 动态接管任意已注册子集 | `WorldServiceRegistry`、拓扑校验、依赖图 JSON/Mermaid 导出、`sim::FoldRegistry` 汇总 |

---

## 三、六步单会话拆分路线与验收门禁

每一步由独立开发会话完成并做原子中文提交，由主控验收会话逐项核验通过后再进入下一步：

1. **Step 1：清理游戏内临时 `F2` 页 + 建立 `src/kernel/` 总服务、依赖图引擎与 `ITerrainSurfaceView` 薄地形契约**
   - *交付*：撤除 `game/human_review/` 并还原 `game/dev_tools.tscn` 与 `src/developer/dev_manual.cpp`；实现 `src/kernel/`（`IWorldModule`、硬依赖/可选借用拓扑排序与环路拦截、JSON/Mermaid 依赖图导出、`FoldRegistry` 自动汇总、`SyntheticTerrainSurface` 人造斜坡/河沟试块与 `WorldTerrainSurfaceAdapter` 实岛适配器）及 `tests/kernel_registry_checks.inc`。
   - *验收门禁*：`src/kernel/` 零 Godot 头文件；全 5 模块拓扑排序、单模块最小子集（仅挂地形+建筑）降级运行、缺硬依赖报错、循环依赖拦截、人造斜坡与 `#6068` 实岛采样单测 100% 通过；`dev_manual` 与既有核心单测全绿。
2. **Step 2：建筑群与聚落模块接入总服务 + 独立 `zhouzhu_settlement_lab.exe` 网页解剖台 + 彻底修死斜坡建筑悬空**
   - *交付*：将建筑聚落系统封装为标准 `building_settlement` 模块挂入 `WorldServiceRegistry`（硬依赖 `terrain_geology`）；实现不链 Godot 的极速本机 HTTP/CLI 实验台 `zhouzhu_settlement_lab.exe` 与纯 HTML/JS 前端 `tools/settlement-lab/`（全岛选址/折叠图、任意画线横纵剖面尺、2D 掀顶户型图、局部 3D 几何/线框）；修复实心台基四角裙边与吊脚木桩逐角探底扎入地形。
   - *验收门禁*：增量编译几秒完成；CLI 与 HTTP 自动巡检在 `15°/28°` 人造斜坡与 `#6068` 真实山坡聚落上实测 **`悬空格数 == 0`、`一楼地板埋土格数 == 0`**。
3. **Step 3：从 `extern/skyisle-gen/core` 拆分吸收独立 `planet_climate` 服务**
   - *交付*：将行星历法、垂直大气、全球环流与岛群逐日雨温纯 C++ 算法吸收至主仓独立模块并挂入总服务，淘汰旧政治人口阶段（⑤–⑨）。
   - *验收门禁*：与 `seed42` 行星气候与逐日天气包金标对拍一致，零外部 Python 依赖。
4. **Step 4：从 `extern/skyisle-gen/core` 拆分吸收独立 `terrain_geology` 与 `ecology_resources` 服务**
   - *交付*：将岛群布局、岛形、五层三维岩层与天然林草/16 类矿脉纯 C++ 生成核吸收至主仓独立模块并挂入总服务，清理旧聚落开垦死代码。
   - *验收门禁*：独立生成与读包双路径通过，`ITerrainSurfaceView` 与 `IEcologyResourceView` 契约单测全过，`game/planet/seed42/` 保持只读零改动。
5. **Step 5：吸收水文初态生成核至 `water_hydrology` 服务并彻底移除 `extern/skyisle-gen` 子模块**
   - *交付*：吸收 `ZHY1 / ZIB1` 水文伴生与河湖初态纯 C++ 核心并挂入 `water_hydrology` 服务契约；解除 `CMakeLists.txt` 对 `extern/skyisle-gen` 的全部引用并 `git rm` 移除子模块。
   - *验收门禁*：全工程在无 `extern/skyisle-gen` 目录下完整编译，核心测试、岛群体检与 `seed42` 读包全部达标。
6. **Step 6：全局总控调试台 `zhouzhu_world_kernel_lab`（可视化实时依赖图 + 跨模块折叠总控 + 影子双轨对拍）**
   - *交付*：纯 HTML/JS 总控页实时渲染模块依赖图（实线硬依赖、虚线可选借用及当前接通态）、支持勾选任意模块组合启停、展示 `FoldRegistry` 排行榜/乒乓警报与一键影子双轨对拍。
