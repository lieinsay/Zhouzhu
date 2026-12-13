# 地形、河道表现精修与实机性能优化：设计方案与执行规范

日期：2026-12-12  
范围：`seed42-body3d` · 6068 群 1 号岛独立 `ZIB1 v5` 样板（正式 `game/planet/seed42` 继续保持只读不动）  
承接：[项目长期上下文](PROJECT-CONTEXT.md) · [玩家核心要求总表](DISCUSS-ISLAND-TERRAIN-WATER.md)  
已封存基线：[阶段一～四返工验收封存记录](DISCUSS-TERRAIN-WATER-REWORK-20261212.md)（历史实测档案，**新会话无需通读全文**，所有不可退化约束已提炼在本文第 0 节）

---

## 0. 已验收基线速查卡（一页纸 · 严禁退化）

2026-12-12，玩家已完成 6068 群 1 号岛阶段一～四三端及实机整体验收并封存成果（锁定基线提交：主仓 `39d9a674`、文档收口 `ae38e3e`，生成器 `c4589704`）。新会话开展任何优化均不得破坏以下已通过项：

| 已通过维度 | 封存成果摘要 | 不可退化红线 |
| --- | --- | --- |
| **水系连通与深潭（阶段一）** | 24 入湖口 + 25 出湖口 × 6 日（72/85/86/87/94/177）0 干断、0 逆坡；主河 Reach 1 深潭六日深 3.048～3.873 m，第 72 天河口最小水深 0.368 m；河湖统一为单张索引水网与 `island_water.gdshader`；三端（网页/游戏/M 地图）水深误差 < 1 mm | 0 干断、0 逆坡、0 深潭截断、0 河湖硬黑线；三端读数误差 < 1 mm |
| **冲积岸坡与岛缘（阶段二）** | 不对称冲积岸坡（土质凹岸中位 30.61°、基岩凹岸 61.40°、凸岸点坝 8.42°）；地表与浮石底壳共边焊接；消除搓衣板条带、雨天莫尔纹与充气垫水纹；雨天三层积水契约落地 | 严守正向地貌因果（不造假水/假河宽）与雨天三层契约（≥8 cm 真水面 / 0.5～6 cm Shader 浅洼 / <2 mm 坡面湿润） |
| **五层地质与地下空腔（阶段三）** | 五层完整实心体（含第 ④ 层蛇纹岩透镜）支持真实 1:1 / 结构放大双模式；通用成因 36 暗河 + 36 支洞 + 5 矿脉 + 8 浮石多腔，0 硬编码；暗河分流返泉水账残差 ≤ 8.88e-16 m³/s；矿脉/浮石 0 穿模 | 严禁对任何群号/岛号/坐标/实体号硬编码；三组种子（42/7/2026）`check` 维持 0 硬项 0 软项 0 报警 |
| **分页、瞬移与全星容量（阶段四）** | `ZIB1 v5` 无损分页（2,053,513 B，首读 1,003,838 B），严格走 Godot `FileAccess`；80 m 完整碰撞同步瞬移 16.8～47.9 ms；普通群进程内 v5 按需生成 + `VisitCache` FIFO 淘汰（800 MB 常驻 + 256 MB 暂存）+ Zstd 改地存档，整星外推 4.48～5.20 GB | 正式 `game/planet/seed42` 零改动；80 m 同步瞬移 ≤ 50 ms（384/384 物理射线命中）；跨群淘汰/重建/重启存档 100% 复原；整星预算稳守 5～10 GB |

**当前复核入口**：
- 网页服务（`8676`）：`http://127.0.0.1:8676/water.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&station=4&above=1` · `http://127.0.0.1:8676/terrain3d.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000`
- 游戏样板：`.\tools\terrain-sample\Play-Body3D.cmd --phase4`（`Alt+1～4` 切站，`F3` 飞行，`M` 地图，`F6` 调天气/时间）
- 独立走访：`.\tools\terrain-sample\Play-Body3D.cmd --visits`（`F2 -> 行星 -> 选群 -> T`）

---

## 一、新会话执行规范（硬性守则）

新会话开工前须先核对仓库根目录 `AGENTS.md`、`docs/BUILD-RIDER.md` 与 `.agents/skills/zhouzhu-coding/SKILL.md`，并严格遵守以下 9 条项目与工程规范：

1. **分支与提交纪律**：
   - 主项目直接在 `main` 工作，生成器子模块核对当前分支（不擅自切旧分支）；
   - 按独立可验证的功能/修复做**原子本地提交**（中文标题与正文），**不推送远端**，不夹带无关改动；
   - 严禁修改正式 `game/planet/seed42/`（每次阶段验收必须校验 `git status --porcelain -- game/planet/seed42` 为空）。
2. **隔离样板目录与端口**：
   - 本轮新样板产物写入独立目录 `build/island-body-6068-phase5/`（保留 `phase1～phase4` 只读以便同机位对比），新网页验收服务绑定本机 **`127.0.0.1:8677`**（禁止绑定 `0.0.0.0`），并同步更新 `tools/terrain-sample/Play-Body3D.cmd` 新增 `--phase5` 入口（不破坏 `--phase1/--phase2/--phase4/--visits`）。
3. **成因诚实与反硬编码红线**：
   - 生成器管数据成因与源几何，游戏管还原与渲染；严禁为了消除折线在游戏端伪造水位/河宽或把真地形抹平成圆球；
   - 严禁针对 `node == 6068`、`island == 1`、`lake == 25`、特定坐标区间或站点编号写特判逻辑；所有修复必须基于通用几何/水文规则并在未见岛屿（如 6068 岛 2、岛 3）上同样生效。
4. **编译与环境规范（Windows Rider 配置）**：
   - C++ 主扩展构建复用 Visual Studio 2022 MSVC x64 `vcvars64.bat` + Ninja + `cmake-build-debug`（核对 `cmake-build-debug/CMakeFiles/rules.ninja` 的 `msvc_deps_prefix` 与 `VSLANG` 一致，中文前缀设 `VSLANG=2052`）；
   - 生成器 Python 严格使用 `%LOCALAPPDATA%\venvs\skyisle\Scripts\python.exe`，不修改公用 Python 环境，不引入 `scipy/networkx/pandas`；
   - 严禁终止用户已打开的 Rider / Godot / Python 服务进程，不要与并发构建写同一目录。
5. **PCK 与编码红线**：
   - 所有 `res://` 路径读写必须走 Godot `FileAccess` / `DirAccess`，禁止假设 `globalize_path` 可用标准库文件 API 访问 PCK 内资源；
   - MSVC 保持 `/utf-8`，C++ 中文字符串使用 `U"..."` 或 `String::utf8(...)`；若新增开发者调试开关或按键，同步更新 `src/developer/dev_manual.cpp` 并通过 `test_dev_manual`。
6. **无头与离屏验证规范**：
   - 游戏回归、性能探针优先无头顺序运行（带超时与退出码）；实机同机位画质对比使用既有屏外 GPU 拍摄管线（`verify_body3d_game.py --banks` 同架构），**未经用户明确同意不得擅自弹出可见游戏窗口**；
   - 视觉对照必须覆盖实际开局暴雨（第 85 天）、久旱（第 72 天）、退水（第 94 天）与涨水（第 86/87 天），禁止挑选有利流量单日摆拍。
7. **数据格式兼容约束**：
   - 优先保持 `ZIB1 v5` 二进制格式向后兼容（`island_body_lake.cpp` 对 `basin.exterior` 的成因修复与水头放宽均无需改动 `ZIB1 v5` 字节布局！）；若任何子功能确需新增持久化字段，必须保留 v1～v5 无损读取且提供逐字节往返单测。
8. **性能基准实测口径**：
   - 性能验收必须同时提交两套可复现口径：① **无头结构与 CPU 账单**（总三角面、总 Draw Calls、阴影投射节点数、`CollisionShape3D` 数、稳态 CPU `p50/p95`、切站/漫游单帧峰值 `max_ms` 及 `StreamMeter` 分项）；② **屏外/实机 GPU 帧时间**（1440×810 生产渲染器在暴雨第 85 天与晴天第 94 天 `Alt+1` / `Alt+4` 连续 120 帧渲染耗时 `p50/p95/max` 及等效 FPS）。
9. **文档与证据留档**：
   - 阶段证据写入 `tools/terrain-view/evidence/6068-phase5/`（JSON 量化账单 + 同机位对比页 `compare.html` + 网页原图），每完成一个阶段在本文件末尾追加该阶段实测结果与未完成边界，等待用户验收后再进下一阶段。

---

## 二、问题全景与已核实根因（实测基线）

本轮聚焦三大专题，所有根因均已在 `8676` 网页实拍、阶段二/四游戏原图与无头 Godot 实测中逐行定位：

### 专题 A：水系网页与游戏实机共现的“突兀多边形折线边缘”

| 编号 | 级别 | 现象（实拍核实） | 精确底层根因 |
| --- | :---: | --- | --- |
| **A1** | **P0** | `8676` `station=4&above=1` 湖湾北岸出现直角矩形缺口；`island-1.zib` 在 `station=4` 周围 300×300 m 按 2 m 扫描检出 **86 处 2 m 内水深骤降 > 0.25 m 的垂直水崖**（例如 `x=23367.9` 与 `x=23383.9` 两道精确相距 **`16.0 m`**，真实水深 **`0.871 m`** 向西 2 m 瞬间跌为 **`0.000 m`**）；游戏实机同位置因毫秒级二分裁剪而把该直角台阶刻画得更锋利 | `extern/skyisle-gen/core/src/island/island_body_3d.cpp:1891-1906, 1929-1930` 用粗糙 100 m 六角格的 `nearest_hex` 流域归属直接栅格化为 `16 m` 二值掩码 `lake.basin.exterior`；随后 `island_body_lake.cpp:29-44, 98-100, 389-391, 423-425` 与 `island_body_3d.cpp:3948, 4797` 在跨入 `exterior==1` 格时立即触发 `crosses_basin_edge` 强制拉死水头，把本应顺连续地形自然延伸的低洼湖湾按 `16 m` 方格直角斩断 |
| **A2** | **P0** | 游戏实机 `pool-day72/87.png` 前景水陆接触线像直尺切出的硬折线；距离相机 > 250 m 的中景河湖岸线出现锯齿穿插 | ① `src/terrain/island_body_view.cpp:581, 696-746` 在 `2 m` 轴对齐方格线性裁 `depth=0`；② `src/terrain/terrain_tile.cpp:925-945` 仅 `step≤4 m` 切河岸 5 线且按 2 m 弦直连，`step≥8 m` 退回单中线，粗地形与 2 m 细水面穿插；③ `game/shaders/island_water.gdshader:64` 与 `ground.gdshader:158` 直接消费 2 m 顶点线性插值水深，无亚米级微破形与毛细浸润噪波 |
| **A3** | **P0** | `water.html` `station=1` 河岸成排三角锯齿、`station=3` 满屏折纸三角面、`station=2` 岸边虚线细缝；`terrain3d.html` `station=1/4` 青/橙分类边 3～5 m 锯齿 + 20 m 硬折等高线 + 25 m 粗海岸折线 | ① `water.js:350` 地形用硬件平面法线 `cross(dFdx(pos), dFdy(pos))`；② `island_body_views.cpp:531-571` 6 道河岸流线直连站间弦、L856 细区 `!detail` 关闭约束边致空圆跨岸斜切、L370 海岸 25 m 步长、`island_body_3d.cpp:3470` 湖岸 10～28 m 步长；③ `water.js` 零深水陆共面缺偏移与软边；④ `terrain3d.js` 分类边与等高线受粗背景三角制约 |

### 专题 B：表现层细微碎片化与僵硬感

| 编号 | 级别 | 现象 | 精确底层根因 |
| --- | :---: | --- | --- |
| **B1** | **P1** | `inlet-day85/87/94.png` 浅雨洼像硬边灰蓝贴纸（晴天残留更突兀）；`pool-day87.png` 雨丝像粗白塑料棍 | `ground.gdshader:49-51, 212-215` 仅 5 mm 窄过渡（`0.005..0.010`）且糙度从 0.64 骤降 0.095、缺外圈潮泥带；`atmosphere.cpp:62, 118` 雨丝半宽 `0.012 m`、长 `0.9 m` 纯白硬条（6,000 粒子） |
| **B2** | **P1** | `pool-day72.png` 右岸砂砾与草坡界线偏等宽规整；`inlet-day94.png` 草滩像光滑塑料板 | `ground.gdshader` 除雨洼外**零微法线扰动**（无 `NORMAL_MAP`），砂砾过渡缺多尺度斑驳破形；`island_body_banks.hpp:41-52` `terrace()` 仅 3 组规则正弦波 |
| **B3** | **P1** | 深潭左岸陡坎细微竖纹；`inlet-day94.png` 远岛直柱状折棱与水平双色带；`pool-day87.png` 阔叶树冠 4×4 网格点阵 | `terrain_tile.cpp` 陡坎 2 m 跨格插值韵律；远景岛群崖壁缺岩层扰动；`scatter.gdshader:89-96` 使用规则 4×4 Bayer 矩阵做距离淡出与落叶裁剪 |
| **B4** | **P2** | 验收台留档小瑕疵 | `water.html` `station=2/3` 缺快捷视角按钮、3/7 号流域撞色、探针无水深/关闭按钮、比例尺缺暗底衬；`terrain3d.html` 窄视口提示重叠 |

### 专题 C：样板岛实机掉帧与卡顿（阶段四无头实测账单）

在 `build/island-body-6068-phase4` `Alt+1` 稳态采集（尚有 68 个后台任务排队中）：

| 子系统 | Draw Calls / 节点 | 阴影投射节点 | 三角形总数 | 单节点峰值 | 实测异常与代码定位 |
| --- | ---: | ---: | ---: | ---: | --- |
| **散布植被（`ScatterStream`）** | **1,254** | **686** | **15,096,168** | — | `scatter_stream.cpp:677-690` 细模/低模双挂同开阴影、未设 `visibility_range`（136,015 实例全送 GPU）；`scatter.gdshader:81, 89-96` 全片元 `discard` 废掉 Early-Z、每顶点算 `inverse(mat3)` |
| **地形地块（`Tile_*`）** | **166** | **166** | **2,215,554** | **68,012** | `terrain_tile.cpp:925-951` `body_cuts` 致单块膨胀至基准 8×；`world.cpp:66, 1842` 9 km 内全开阴影（太阳阴影仅 500 m）；`ground.gdshader:70-108` 逐像素 3×3 Voronoi 循环 |
| **水体分块（`River_*`）** | **58+** | 0 | **452,433+** | **32,292** | `world.h:225` `river_radius=4000 m` 且 `island_body_view.cpp:581, 847` **零距离 LOD**（4 km 内全按 2 m / 4 m 精绘）；`island_water.gdshader:4` 全距离 `cull_disabled + depth_draw_always + SCREEN/DEPTH_TEXTURE + 6×wave_band` |
| **CPU 稳态与尖峰（零 GPU）** | — | — | — | **300.7 ms** | 静止稳态 CPU 已达 **`p50=6.90 ms / p95=10.44 ms`**；切站 `SiteStream::build_village`（`site_stream.cpp:390-395`）单帧冻结 **`289.04 ms`**；未编辑叶块无条件拆 65 槽致 **`6,448` 个 `CollisionShape3D`**（`world.cpp:1424-1447`）；`update_shading`（`world.cpp:484-508`）每帧重分配并上传 `elev_texture`；主扩展 Debug 为 `/Od` |

---

## 三、详细技术设计方案

### 方案 A：彻底消除多边形折线与锯齿边缘（对应精修阶段 1）

#### A1 · 根治湖盆 16 m 直角水崖（零 `ZIB1 v5` 格式破坏）
- **涉及文件**：
  - `extern/skyisle-gen/core/src/island/island_body_3d.cpp`（`L1883-1943`、`L3942-3965`、`L4790-4840`）
  - `extern/skyisle-gen/core/src/island/island_body_lake.cpp`（`L28-152`、`L341-454`）
- **设计细节**：
  1. **生成端修正 `lake.basin.exterior` 成因来源（消除 100 m 粗六角 Voronoi 边界印痕）**：
     - 保留 `coarse_drainage` 用于识别真正的下游外泄支线（`accepts_escape`），但**禁止再将 `nearest_hex` 的粗流域边界直接当成 `lake.basin.exterior` 的硬墙**；
     - 在 `calibrate_lake_floor()` 求出精确溢流高程 `lake.spill_m` 和 `grid.flood_crest` 后，直接在连续高程格网 `grid` 上构建真实集水/淹没可达掩码：
       - 从 `rb.cells` 及 `frontier` 节点出发，沿 `grid.ground` 做连续地形淹没/汇流扩展：凡在 `natural_flood_ceiling_m() + 1.5 m` 以下且**经连续实床连通、未通过外泄鞍部跌入下游外泄谷**的网格单元，均标记为 `exterior = 0`（属于本湖盆自然岸坡与湖湾）；
       - 仅真正位于分水脊外侧或已越过 `spill_m` 鞍部且高程跌低于 `spill_m` 的下游外泄低谷标记 `exterior = 1`。
     - 同步确保 `lake.west/east/north/south` 外扩余量包住整个 `natural_flood_ceiling_m()` 连续淹没域，避免外框裁切高水湖湾。
  2. **求值端消除 `crosses_basin_edge` 断崖跳变**：
     - 修改 `island_body_lake.cpp:39-44` 的 `lake_access_head()`：删除无条件的 `|| crosses_basin_edge` 一刀切截断！保留且收紧真实物理阻隔条件：
       ```cpp
       // 仅当路径确实越过溢口高程并跌入盆外下游排泄谷时才阻断静水传播；
       // 处于湖面以下、沿实床连续上升到自然岸线的湖湾由 bed 自然收敛至 depth = 0。
       if (head > crest + 1e-9 || (exterior && crest >= lk.spill_m - 1e-4 && bed < crest - 0.03))
           return lk.natural_flood_ceiling_m() + 2.0;
       return std::max(head, bed);
       ```
     - 在 `island_body_3d.cpp:3948`（地貌 `lake_basin_w`）与 `L4797`（`evaluate_continuous_water`）中，仅当 `field >= stg + 1.15`（确实被真实高脊隔开）才快速剪枝，**不因 16 m 二值格跳变提前丢弃真实水下点**；
     - 对全岛 30 座湖泊执行重新积分与回归检查：确认 30 湖库容连续、0 串湖、0 下游干谷偷灌水、0 湖面超高。
  3. **自动化断言（新增进 `audit_connections.py` 或新脚本 `audit_shorelines.py`）**：
     - 对 `station=4` 300×300 m 窗及全岛 30 座湖泊岸线外扩 ±32 m 范围，在第 72/85/86/87/94/177 六日做 2 m 网格邻点扫描：凡相邻两点一干一湿且湿端水深 `> 0.25 m` 且局部地形坡度 `< 55°`（排除真陡崖入水），记录为“非地形水崖违规”，**目标：全岛 0 处**。

#### A2 · 游戏实机近岸柔化与按曲率自适应贴线
- **涉及文件**：
  - `src/terrain/terrain_tile.cpp`（`L918-952`）
  - `src/terrain/island_body_view.cpp`（`L613-625`、`L687-796`）
  - `game/shaders/island_water.gdshader`（`L58-96`）
  - `game/shaders/ground.gdshader`（`L153-201`）
- **设计细节**：
  1. **近景河岸曲率自适应贴线**：在 `terrain_tile.cpp` 对 `step == 2 m` 的叶块采样 `bank_profile` 时，按相邻站点的局部弯曲度（切向夹角 / 弦高矢高 `sagitta`）动态决定分段步长：弯道急转处细分至 `1.0～1.5 m`（消除肉眼折角），直段合并至 `4～6 m`（同步配合方案 B2 减面！）。
  2. **水陆交界亚米级微破形（仅表现层，不改物理水深与碰撞）**：
     - `island_water.gdshader`：在 `depth ∈ [0, 0.14 m]` 浅缘带，用双频低幅世界坐标噪波（`0.6 m` + `2.3 m`，等效扰动仅 `±0.018 m`，按 `fwidth(v_world)` 抗锯齿并在远景归零）调制 `shallow` 透明度与微毛细接触带，使水边随岸边砂砾微起伏呈有机曲线，彻底告别 2 m 网格直尺边；
     - `ground.gdshader`：对 `wet_bank` 的 `d`（带符号水深）加入同源低幅世界坐标微噪波（`±0.04 m`），让潮湿暗带与浅水接触区边缘自然波折，且保证 `d < -0.45 m` 处平滑归零。

#### A3 · 水系台（`water.html`）与地形台（`terrain3d.html`）消除锯齿、折纸与虚线缝
- **涉及文件**：
  - `extern/skyisle-gen/core/src/island/island_body_views.cpp`（`L369-437`、`L520-607`、`L827-905` 及顶点导出）
  - `extern/skyisle-gen/core/src/island/island_body_3d.cpp`（`L3466-3591` 湖岸环）
  - `extern/skyisle-gen/skyisle_gen/web/body3d_views.py`
  - `extern/skyisle-gen/skyisle_gen/web/static/water.js`、`terrain3d.js`
- **设计细节**：
  1. **`water.html` 切换连续顶点解析法线**：
     - 在 `body3d_views.py` 导出 `water.html` 地形缓冲时附带每顶点连续解析法线（仅在真实硬岩崖折线 `hard` 处允许拆法线，与 `terrain3d.html` 一致；可量化为 `int8 × 3` 或 `octahedral` 仅增极少体积）；
     - `water.js:350` 地形片元改用插值顶点法线 `normalize(vTerrainN)` 替代 `cross(dFdx(pos), dFdy(pos))`，立刻根治 `station=1` 河岸明暗锯齿与 `station=3` 满屏折纸面。
  2. **恢复细区顺岸约束与曲线加密**：
     - `island_body_views.cpp:531-571`：河道全部 7 条护肩流线（不仅是 `lane == 0`）均按样条矢高 `> 0.08 m` 自动插入加密点，消灭河弯直线折角；
     - 细区（`detail == true`）不再一刀切禁用约束边（原 `L856` `!detail`），改为先对交叉/过近约束做共点预处理与最小间距过滤，再把**深泓线、左右常流岸脚、左右平岸岸肩、湖岸线**纳入 CDT 约束边，防止空圆剖分跨岸斜切造成 3～5 m 锯齿；
     - 海岸线抽取 `gs` 由 `25.0 m` 缩至 `12.0 m`（或按曲率自适应）；湖岸环 `gs` 上限由 `28.0 m` 缩至 `12.0 m`（小湖 `≤ 6.0 m`）。
  3. **消除 `station=2` 岸边虚线缝 & `terrain3d` 等高线/分类边锯齿**：
     - `water.js` 水面层开启微小 `gl.polygonOffset(-1.0, -1.0)` 并在片元对 `depth ∈ [0, 0.02 m]` 做柔和 Alpha 渐隐，消除 `station=2` 半岛岸边共面 Z-fighting 虚线；
     - `terrain3d.js` 保持片元级连续权重混合（降低 `vMeta` 离散标签硬切造成的三角牙），高倍近景（`camera.distance < 300 m`）可平滑过渡等高线线宽与透明度，并结合上述加密后的细区网格使等高线自然顺滑。

---

### 方案 B：样板岛实机帧率与卡顿系统性治理（对应精修阶段 2）

**硬性目标**：在 6068 岛 1（暴雨第 85 天与晴天第 94 天）实现：
- GPU 提交面数：`~17.8M → ≤ 4.5M`（降幅 ≥ 75%）
- Draw Calls：`~1,478 → ≤ 550`（降幅 ≥ 60%）
- 投射阴影节点：`852 → ≤ 180`（降幅 ≥ 78%）
- `CollisionShape3D` 数：`6,448 → ≤ 400`（降幅 ≥ 93%）
- 无头稳态 CPU：`6.90 ms → ≤ 2.5 ms`，行走/切站 **0 次 > 25 ms 卡顿**（289 ms 村落冻结归零）
- 生产渲染器 1440×810 实机稳定 **≥ 60 FPS**（单帧渲染 `p95 ≤ 16.6 ms`）

#### C1 · 散布植被 GPU 减负（预计回收 50%+ GPU 开销）
- **涉及文件**：
  - `src/resources/scatter_stream.cpp`（`L45-136`、`L444-534`、`L633-695`）
  - `src/resources/scatter_meshes.h` / `scatter_meshes.cpp`
  - `game/shaders/scatter.gdshader`
- **设计细节**：
  1. **原生距离剔除（`visibility_range`）**：
     - 对所有 `MultiMeshInstance3D` 显式设置引擎级 `visibility_range_begin / end`（与着色器 `fade` 一致并各留 10 m 安全裕度），让 Godot 渲染剔除直接跳过视距外块，不再把 600 m 外的细模树与 100 m 内的低模树同时提交顶点管线：
       - 细模树：`begin = 0`, `end = NEAR_LOD_M + LOD_BAND_M + 10`（230 m）
       - 低模树：`begin = NEAR_LOD_M - LOD_BAND_M - 10`（170 m）, `end = FAR_LOD_M + FAR_BAND_M + 10`（850 m）
       - 灌丛/石块/倒木：按 `look_fade` 设精确 `end + 10`
       - 远林 `FarTrees_*`：`begin = FAR_LOD_M - FAR_BAND_M - 20`（740 m）, `end = far_radius + 50`
  2. **阴影投射严格匹配近景**：
     - 仅树细模（`≤ 230 m`）开启 `SHADOW_CASTING_SETTING_ON`；**树低模（`170～850 m`）、灌丛、石块、倒木与远林统一关闭阴影**（或低模阴影半径独立限制在 `≤ 380 m`，远于 380 m 的块关阴影）；单此一项阴影投射节点即从 `686` 砍至 `< 90`！
  3. **恢复 GPU Early-Z & 简化顶点着色器**：
     - `ScatterMeshes` 维护两份共享材质：
       - **不透明核心材质（无 `discard`）**：供树干、石块、及处于满可见/无落叶状态的主体网格使用，或将 `scatter.gdshader` 的 `bayer4` 淡出改为仅在需要淡入淡出/落叶的材质上生效，其余网格享受完整 Early-Z 深度预通；
       - 即使在启用淡出的变体中，用 **IGN（Interleaved Gradient Noise）** 替代 4×4 Bayer 并在完全不透明区跳过复杂分支；
     - `scatter.gdshader:81` 删除每顶点 `inverse(mat3(MODEL_MATRIX))`：实例变换仅为绕 Y 轴旋转 + 对角缩放，直接按基向量点积投影世界风矢量到局部坐标（省下 100% 的 3×3 矩阵求逆指令）。
  4. **降低 Draw Call 碎片**：评估把近景 `ResourceScatter` 块边长适当放大（或合并同材质近景灌丛/石块），将 `1,254` Draw Calls 压至 `≤ 350`（注意保持 `ScatterItem` 坐标、碰撞与采空账键 `scatter_key` 在测试中行为一致或同步更新对应断言）。

#### C2 · 地形减面、阴影视距对齐与 `ground.gdshader` 瘦身
- **涉及文件**：
  - `src/world/world.cpp`（`L66`、`L1820-1856`）
  - `src/terrain/terrain_tile.cpp`（`L918-999`）
  - `game/shaders/ground.gdshader`（`L70-108`、`L154-216`）
- **设计细节**：
  1. **阴影投射与太阳阴影距离严格对齐**：
     - 在 `world.cpp:update_cull_margins()` 中引入独立常量 `constexpr double SHADOW_MODE_M = 560.0;`（略大于 `world_seed42.tscn` 中 `Sun.directional_shadow_max_distance = 500.0`）；
     - 凡 `near > SHADOW_MODE_M` 的地面块一律设为 `SHADOW_CASTING_SETTING_OFF`（保留正常可见与视锥剔除不变），立刻削减 75%+ 远景地形阴影遍历（`166 → ≤ 35` 块）。
  2. **治理 `body_cuts` 8× 三角面膨胀**：
     - `terrain_tile.cpp:925`：`step == 4.0 m`（Level 10）仅切深泓线 + 左右平岸岸肩 3 条主线，跳过内部细微 `slopes` 子折线；
     - `step == 2.0 m`（叶块）：对注入每个 2 m 方格的 `segments` 做端点焊接（容差 `0.08 m`）与近共线折段合并（矢高 `< 0.03 m`），禁止把单个 2 m 方格切碎成 20+ 狭长针尖三角；
     - 目标：叶块峰值面数由 `68,012` 降至 `≤ 22,000`，全场景地形总面数由 `2.22M` 降至 **`≤ 0.95M`**，且叶块碰撞高程与源床面偏差继续保持 `< 2 cm`。
  3. **`ground.gdshader` 替换 3×3 9 次 Voronoi 循环**：
     - 将 `shore_gravel()`（`L70-108`）从每像素 9 次循环的 Voronoi 替换为**基于现有 `ground_gravel_tex`（双尺度抗平铺采样 + 1 次低频 `wx_value` 沉积浓淡权重 + 粒径缩放）**，在 `pixel > 0.18`（中远景）提前跳过全部近景砂砾/草芽细节计算，片元指令数削减 50%+ 且视觉质感更自然。

#### C3 · 水体三级距离 LOD + 轻量远景水着色器
- **涉及文件**：
  - `src/terrain/island_body_view.h` / `island_body_view.cpp`（`L579-865`、`L939-1030`、`L1118-1165`）
  - `src/world/world.h` / `src/world/world.cpp`（`L842-1133`）
  - `game/shaders/island_water.gdshader`（及新增轻量远景变体或 LOD 统一切换）
- **设计细节**：
  1. **水体三级 LOD（同源 `evaluate_continuous_water()` 裁剪，无缝衔接）**：
     - 为每个 `512 m × 512 m` `RiverChunkKey` 按到焦点距离分配 LOD 档（带 120 m 滞回避免来回抖动）：
       - **LOD0（`d ≤ 600 m`）**：现行高精度（岸线 `2 m`、深湖 `4 m`、单格编辑热更新缓存仅保留在 LOD0）；
       - **LOD1（`600 < d ≤ 1,600 m`）**：岸线 `4～8 m`、深湖 `16 m`（降面 8～16×）；
       - **LOD2（`1,600 < d ≤ 4,000 m`）**：岸线 `16 m`、深湖 `32 m`（单块仅几百面）；
     - 跨 LOD 水块接边按低级端共享坐标或向下微垂极小裙边（仅视觉遮缝、不改水面高度），确保无肉眼可见白缝；玩家近身 600 m 内始终为全精度 LOD0，M 地图及单点查询 `get_river_at()` 依然直读原生精确场不受 LOD 影响。
  2. **水着色器瘦身与开启背面剔除**：
     - `island_water.gdshader` 将 `cull_disabled` 改为 **`cull_back`**（水面严格正面朝上，可核对绕序并保留测试断言），立刻省掉背面冗余测试；
     - **LOD2（> 1,600 m）远景水体**挂接轻量 `island_water_far.gdshader`：跳过 `hint_screen_texture`、`hint_depth_texture` 和 6 层 `wave_band` 哈希，仅用顶点水深 `v_water.w` 做菲涅耳 + 天空反射 + 深浅水色渐深（视觉在 1.6 km 外几乎不可分辨，却彻底省掉远景几十万像素的屏幕抓图带宽与 ALU！）；
     - 近景 `island_water.gdshader` 中，当 `pixel > 0.4`（中景）提前跳过 `0.30 m` 短波，进一步降片元开销。

#### C4 · 消除 CPU 卡顿尖峰（289 ms 冻结、6,448 碰撞体、每帧传图与 Debug 开销）
- **涉及文件**：
  - `src/settlement/site_stream.cpp`（`L253-261`、`L378-456`）与 `src/settlement/world_village.cpp`
  - `src/world/world.cpp`（`L484-519`、`L1424-1462`、`L1557-1627`、`L2550+` 改地分支）
  - `CMakeLists.txt`（可选实机试玩优化配置）
- **设计细节**：
  1. **拆解 289 ms 村落主线程冻结**：
     - 剖析 `WorldVillage::setup()` 中耗时最大的环节（节点创建、网格提交、碰撞体生成、道路/地基构建），将其拆分为后台准备（纯 C++ 数据已在 `VillagePrepared` 中）+ **主线程受 `p_deadline_usec`（`mount_budget_usec = 3000～4000 us`）约束的分帧挂载状态机**；
     - 即使在 `SiteStream::step()` 中遇到首个待挂村落，每帧也只挂预算内的一小批建筑/地块（仅 `ensure_near()` 落点 `ENSURE_VILLAGE_M` 内紧急落脚才同步建最小碰撞），彻底消灭 289 ms 冻结帧，使 `VILLAGES` 单帧上限 `≤ 4 ms`。
  2. **未编辑叶块惰性合并碰撞体（`6,448 → ≤ 400`）**：
     - `world.cpp:1424-1447`：当叶块 `holes.empty()`（玩家从未挖填过该叶块，占场景 99%+）时，**不再预先拆成 65 个 16 m `ConcavePolygonShape3D`**！改按 `COLLISION_PART_FACES = 4096`（或 2～4 整段）合并挂载，一块叶块仅挂 **2～4 个碰撞体**；
     - 当玩家首次对该叶块任意格调用 `set_edit_step_at()` 产生洞槽时，仅将该单一叶块按既有 64 槽可挖洞模式就地重建（既有 `rebuild_tile_now` 逻辑本就已具备，单块耗时仅 ~8 ms）；
     - 保留 `TileContactWindow` 80 m 快速瞬移落地碰撞机制不变，验证 80 m 瞬移继续 `< 50 ms` 且 384/384 射线全中、改地挖填 100% 正常。
  3. **`GroupWorld::update_shading()` 节流**：
     - 记录 `last_elev_day` 与天气覆写版本号；仅当 `std::abs(day - last_elev_day) >= 0.002`（约 3 分钟游戏时）或天气覆写/历年切换/首次初始化时才重新填充并调用 `elev_texture->update(image)`，其余帧 0 分配、0 上传。
  4. **构建档位评估（保留 Rider Debug 不变）**：
     - 在不改变 Rider `cmake-build-debug` 默认 Debug 调试能力的前提下，核对稳态 CPU 在 Debug 下是否已能压入 `≤ 2.5 ms`；同时在 `CMakeLists.txt` 保持支持 `RelWithDebInfo`（或对纯热路径循环无副作用优化），并在验收报告中同时注明 Debug 实测数据。

---

### 方案 C：表现层细微碎片化与僵硬感精雕（对应精修阶段 3）

- **涉及文件**：
  - `game/shaders/ground.gdshader`、`game/shaders/scatter.gdshader`、`game/shaders/far_group.gdshader`
  - `src/environment/atmosphere.cpp`
  - `extern/skyisle-gen/core/src/island/island_body_banks.hpp`
  - `extern/skyisle-gen/skyisle_gen/web/static/water.js`、`terrain3d.js`
- **设计细节**：
  1. **浅雨洼潮泥双圈柔边 + 轻量化真实雨丝（B1）**：
     - `ground.gdshader`：`puddle_cover` 输出连续微水深 `depth ∈ [0, 0.06 m]`；`0～1.5 cm` 渲染潮泥过渡外圈（粗糙度 `0.64 → 0.26` 渐变、底色温和压暗、保留地面颗粒）；`1.5～6 cm` 渲染平滑镜面水洼（法线渐变拉平至水平、天空反射 + 柔和雨滴涟漪），拓宽边界过渡并随表土饱和度下降（晴天第 94 天）自然收干；
     - `atmosphere.cpp`：雨丝半宽由 `0.012 m` 减至 `0.0045 m`，换用两端渐隐半透雨丝材质（柔灰蓝而非刺眼纯白），暴雨粒子上限调至 `3,200`（小雨按雨强线性下调），兼顾细腻雨幕与低 Overdraw。
  2. **近景微法线质感 + 多尺度草砾互嵌 + 漫滩微起伏有机化（B2）**：
     - `ground.gdshader`：为草地、冲积土、砂砾滩与裸岩增加轻量解析微法线扰动（仅 `pixel < 0.08` 近景启用，低成本计算 `dFdx/dFdy` 或 2 拍梯度微扰 `NORMAL`，远景归零），立刻消除 `inlet-day94` 塑料反光感；砂砾滩与岸草交界用 `1.5 m + 8 m + 25 m` 三尺度权重互嵌破除等宽条带感；
     - `island_body_banks.hpp:41-52`：`terrace()` 输入坐标叠加低频域扭曲（`along' = along + 6.0 * sin(...)`），消除宽阔河漫滩上的隐约周期波纹，同时保持 C1 导数解析传播（不破坏解析法线）。
  3. **远岛崖壁自然化 + 树冠抗棋盘格（B3）**：
     - 远景浮空岛（`far_group.gdshader`）：在崖壁片元叠加低频水平/微倾岩层色差与柔和坡度过渡，打破生硬上下双色直线分界；
     - `scatter.gdshader`：用 **Interleaved Gradient Noise（IGN）** 替换 4×4 规则 Bayer 矩阵，减轻 `pool-day87.png` 阔叶树纱窗网点感。
  4. **验收台体验收口（B4）**：
     - `water.html`：`station=2/3` 补齐「岸边平视 / 局部俯瞰 / 看裸床」按钮；调整 3 号与 7 号主河流域配色区分色相；左键探针画布气泡直接显示水深并带关闭按钮；左下比例尺增加半透暗底衬；
     - `terrain3d.html`：修复 ~1000 px 窄视口下剖切浮条与底栏文字重叠。

---

## 四、分期推进路线与验收门禁

默认按 **阶段 1 → 阶段 2 → 阶段 3** 顺序执行，**每完成一阶段即停下来提交阶段性证据给用户验收，通过后再进下一阶段**（若用户临时希望优先提帧，也可先做阶段 2 再做阶段 1，二者架构解耦）。

| 阶段 | 包含专项 | 必须运行的自动化核验与证据输出 | 验收通过硬红线 |
| --- | --- | --- | --- |
| **精修阶段 1：彻底去折线** | **A1 + A2 + A3** | ① `core/build.py --test` + 三组种子 `check`；② 新增 `audit_shorelines.py` 扫全岛 30 湖 × 6 日；③ `audit_connections.py` + `audit_water_mesh.py` + `audit_banks.py`；④ `island_body_view` / `island_body_connections` / `verify_body3d_game.py`；⑤ 启 `8677` 双台 + 屏外重拍 8 组同机位实机图（存入 `evidence/6068-phase5/stage1/`） | ① `station=4` 与全岛 30 湖非陡壁边界 **0 处** 2 m 内 `> 0.25 m` 水崖骤降；② `8677` `station=1/2/3/4` 无直角阶梯、无折纸面、无岸边虚线；③ 实机前景水陆线自然柔和；④ 30 湖零串湖、49 口 0 干断、三端误差 < 1 mm、三组种子 check 全 0；⑤ `game/planet/seed42` 0 diff |
| **精修阶段 2：实机性能优化** | **C1 + C2 + C3 + C4** | ① 无头结构与 CPU 剖析脚本（`Alt+1 / Alt+4` 稳态 + 连续切站 + 步行漫游）；② 屏外 1440×810 GPU 连续 120 帧渲染计时（第 85 天暴雨 & 第 94 天晴天）；③ `verify_body3d_game.py`（80 m 瞬移 384 射线 + 单格改地 + 水工 + M 地图）+ `paged_visits_e2e.gd` 回归（确认普通群走访/淘汰不受影响）；④ 证据落 `evidence/6068-phase5/stage2/perf.json` | ① 总 GPU 面数 **≤ 4.5M**；② Draw Calls **≤ 550**，阴影投射 **≤ 180**；③ `CollisionShape3D` **≤ 400**；④ 无头稳态 CPU **≤ 2.5 ms**，切站与步行 **0 次 > 25 ms 卡顿**（289 ms 村落冻结彻底清零）；⑤ 1440×810 生产渲染器稳态 **≥ 60 FPS**（`p95 ≤ 16.6 ms`）；⑥ 80 m 瞬移继续 **≤ 50 ms**、改地与水体视觉无裂隙/闪烁 |
| **精修阶段 3：表现精雕收口** | **B1 + B2 + B3 + B4** | ① 屏外重拍 8 组同机位实机图并生成左右拖动对比页 `evidence/6068-phase5/compare.html`（对比 phase4 基线 vs phase5 最终版）；② `8677` 水系台与地形台 UI 逐项复核；③ 复跑阶段 2 性能探针确认帧率零回退；④ `test_dev_manual` 与相关核心单测全绿 | ① 雨天浅雨洼柔边自然（无贴纸感）、雨丝细腻；② 晴天草滩有微法线质感、河岸无机械等宽条带、左岸无竖纹；③ 远岛无直棱硬带、树冠无明显棋盘格；④ 帧率与内存/容量零回退（仍 ≥ 60 FPS、5～10 GB 内）；⑤ `game/planet/seed42` 0 diff |

---

## 五、新会话开场提示词（可直接复制使用）

```text
请先阅读以下两份文档（不要通读已封存的旧返工历史文档 DISCUSS-TERRAIN-WATER-REWORK-20261212.md）：
1. AGENTS.md（开发、编译、验证与原子提交规范）
2. docs/DISCUSS-TERRAIN-WATER-POLISH-PERF-20261212.md（已验收基线速查卡、本轮执行规范、新问题根因与详细设计方案）

请严格按照文档中的「精修阶段 1 → 精修阶段 2 → 精修阶段 3」推进。
先只执行【精修阶段 1：彻底消除多边形折线与锯齿边缘（A1 + A2 + A3）】：
- 产出独立样板到 build/island-body-6068-phase5/，启动 127.0.0.1:8677 验收台，并在 Play-Body3D.cmd 补充 --phase5 入口；
- 保持正式 game/planet/seed42 只读零改动、严禁任何针对 6068/岛1/湖25 的硬编码；
- 完成文档第 4 节要求的全部量化核验（含全岛 30 湖 2 m 水崖扫描 = 0）与 8 组同机位屏外实机对比图，按原子提交提交至本地 Git（不推送），然后停下来向我汇报精修阶段 1 验收结果和 8677 / 实机验收入口，等我验收通过后再进精修阶段 2。
```

---

## 六、精修阶段 1 实测记录（2026-12-13，用户已验收）

本次只做 A1、A2、A3。独立样板位于 `build/island-body-6068-phase5/`。正文第三节保留原提案，本节记录实际实现和用户确认的复查口径。阶段 2 结果见第七节。

### 入口与证据

- [水系台 · 入湖口俯瞰](http://127.0.0.1:8677/water.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&station=4&above=1) · [地形台 · 深潭](http://127.0.0.1:8677/terrain3d.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&station=1)。服务只监听本机。
- 项目根运行 `.\tools\terrain-sample\Play-Body3D.cmd --phase5`。Alt+1～4 切换深潭、半岛、裸岩崖和入湖口，F3 飞行，M 地图，F6 调天气和时间。
- [八组滑动对照与双台四站原图](../tools/terrain-view/evidence/6068-phase5/stage1/compare.html) · [汇总账单](../tools/terrain-view/evidence/6068-phase5/stage1/acceptance.json) · [逐湖逐日记录](../tools/terrain-view/evidence/6068-phase5/stage1/shorelines.json) · [全部初筛边](../tools/terrain-view/evidence/6068-phase5/stage1/shorelines.csv)。
- 使用 Godot 4.4.1 Forward+ / Vulkan / RTX 4080 屏外原图，1440 × 810。阶段四未存同组八图，基线使用已验收阶段二存档。逐张比对原哈希、眼点、目标点和岛历秒。入湖口依次拍 85 / 86 / 87 / 94 / 72 天，深潭拍 72 / 85 / 87 天，均为 07:30，保留原始天气和画面提示。

### A1 · 全岛岸线与湖盆

生成端在校准溢口后，令实际低水核心与开边界低谷在连续床面上竞争，按路径最大鞍高定分水脊。粗六角归属只参与初始出口识别。按最终实床重积分，并在越槛下泄处连续耗尽剩余水头。湖湾由当地床面收尖，干侧不能直接用粗格标签裁水。沿用 ZIB1 v5 字节布局，包长 2,370,376 B，索引 1,003,935 B，读回还原 v4 逐字节一致。

按用户确认的口径，2 m 原数全部记入 CSV。湿端水深 > 0.25 m、解析坡度 < 55°、相邻端干的边，沿实床继续二分 11 次，最后一段 ≤ 0.9765625 mm。只在该段湿端仍有 > 0.25 m 水柱时判为水崖。真实上升的岸坡也会触发双点初筛，因此两列分开报告。

| 岛历日 | 72 | 85 | 86 | 87 | 94 | 177 | 合计 |
|---|---:|---:|---:|---:|---:|---:|---:|
| 30 湖双点原数 | 1,684 | 1,676 | 1,556 | 1,164 | 1,654 | 1,396 | 9,130 |
| 30 湖复查水崖 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| 4 号站双点原数 | 12 | 3 | 0 | 0 | 3 | 0 | 18 |
| 4 号站复查水崖 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

- 30 湖所有岸环含内环，向两侧各取 32 m，以世界坐标对齐的 2 m 格检查横纵邻边。六日按湖累计 7,124,904 点、13,969,896 对邻点，复查最大湿端水深约 17.678 mm。4 号站另按机位中心对齐 300 × 300 m 方窗，累计 271,800 对邻点，复查最大 0.587 mm，未叠加进逐湖总数。
- 30 湖面积曲线不减、库容曲线严格递增。六日采样中，取最大水位前重叠静水湖计数为 0，180 个湖日无超高。4,190 个干沟探针无误灌，24 个入湖口与 25 个出湖口六日均无干断或沿程逆升。来水与尾水同时增加的日期对中，未检出同站水位反降。
- 用相同配置在内存中试生成同群的岛 2（31 湖）和岛 3（11 湖）。浅台可能因靠近湖心被选为高于首档水位的起算点，曾使前者 3 湖的低水位库容出现连续零值。改为在此情形选首档可淹的盆内低点后，42 湖曲线均通过，两个 v5 包均逐字节还原 v4。1 号岛重生成哈希不变。[跨岛结果](../tools/terrain-view/evidence/6068-phase5/stage1/blind.json)限于生成、曲线和读回，六日岸线扫描只覆盖本轮样板。

### A2 · 近景实机

- 在 2 m 叶块按五条岸线的最大弦中偏移与转角选取 1～6 m 目标步长。窄槽单独加密，湿边按共边一致的次序定位零深点。0.6 / 2.3 m 双频世界坐标扰动只作用于浅水和湿润带，水侧幅度上限 18 mm、地侧 40 mm，干侧距水面高差达到 0.45 m 时归零。
- [深潭视线复核](../tools/terrain-view/evidence/6068-phase5/stage1/pool-occlusion.json)表明，前景可见边实际是干岸肩轮廓。沿正前方水平每厘米取样，岸肩距镜头 5.13 m，第 72 / 85 / 87 天的第一处水面分别在 6.02 / 5.78 / 5.37 m。真实浅缘受遮挡，因此水侧又依据现有不透明深度缓冲，在 18 mm 投影范围、最多 4 像素内估算前景覆盖率。仅影响渲染，未挪动水面、地表或碰撞。
- [前景色差](../tools/terrain-view/evidence/6068-phase5/stage1/edge-contrast.json)使用深潭原图下半幅、中间 50% 宽度。每列取相邻像素 8 位 RGB 欧氏距离的最大值，再取各列中位数。三天分别从 84.91 / 32.51 / 23.90 降至 43.78 / 20.29 / 15.65。该指标包括砂砾与雨丝，第 85 天的上四分位数反而升高，不能据此判定整幅画质。
- [实机核验](../tools/terrain-view/evidence/6068-phase5/stage1/game_verify_report.json)中挂载 105 块，700 个湿点零缺面、零重叠，49 口全湿。18 个同点同刻游戏与网页源查询中，11 个同时核对 M 地图，水深最大差 4.89 × 10⁻¹⁵ m。这里比较查询值。画面网格相对源面的插值误差另外统计，两个截图窗口最大 0.061 mm，全岛挂块抽查最大 0.247 m，长路径测试最大 0.432 m。
- `island_body_view` 75/75，3,389,891 条水域内边全部成对，9,002 条深潭地面共边零高差。`island_body_connections` 62/62，六日 609,690 个路径点，零源干、零漏绘、零重叠、零跨块共边失配。`dev_manual` 46/46。无头与最终屏外拍摄均退出 0，前者 23.48 s / 超时 90 s，后者 116.92 s / 超时 180 s。

### A3 · 双台与剩余边界

- 六道护肩线与深泓线各自按 8 cm 矢高加密。在细区预合并过近点并共点分段，恢复深泓、岸脚、岸肩和湖岸约束。海岸提取步长 12 m，湖岸上限 12 m，小湖上限 6 m。[网格核验](../tools/terrain-view/evidence/6068-phase5/stage1/aperture-mesh.json)细区 1,299,726 面，最长边 6.980 m 以内、最小角 28.225° 以上，不合格 0。11,064 条岛缘边与 44,256 个侧壁三角形共边一致。
- 水系台用三字节解析法线、共边干湿零点、覆盖率与深度偏移，地形台连续色层按近邻边平滑岸带权重。两台等高线采用顶点切平面限幅修正，高程查询与纯色诊断保留原值。第 85 天 [双台实测](../tools/terrain-view/evidence/6068-phase5/stage1/web/report.json)各 4 站，HTTP 200，控制台及 WebGL 零报错。未复现原 16 m 直角缺口、满屏折纸或半岛共面虚线。高倍观察仍可见溢口背坡局部偏直、弯岸和个别等高线短折，深潭前景仍保留实床岸肩轮廓。
- 生成器 `core/build.py --test` 1/1，种子 42 / 7 / 2026 的 `check` 均为 0 硬项、0 软项、0 报警。行星检查沿用原配置，样板开关由独立审计覆盖。正式 `game/planet/seed42` 的工作区状态和相对本轮起点的 Git 差异均为空。
- 无头开局四站同步落地 47.53 / 21.24 / 17.14 / 37.07 ms，落地圈 192/192 射线命中。异步观察到近景水面分别为 316.91 / 88.29 / 0 / 298.50 ms，首尾两站比原基线慢。无头账单取自同一包哈希，之后的网页修正、相邻岛低水位起算和屏外水侧轮廓抗锯齿未重新计入该计时。额外的近景深度采样尚未做 GPU 帧时间验收。性能留待精修阶段 2，雨丝、雨洼边缘及远岛分带留待精修阶段 3。

## 七、精修阶段 2 实测记录（2026-12-13，用户已验收）

本阶段只做方案 B（C1 至 C4），沿用精修阶段 1 的独立 ZIB1 v5 样板、天气和站点。正式 `game/planet/seed42`、生成器提交 `586de63`、Rider 配置及 Godot 项目设置均未改动。主项目继续使用 MSVC x64、Ninja、`cmake-build-debug` 的 Debug 目标。把纯任务队列 `src/support/job_pool.cpp` 加入已有的局部 `/O2` 与 PDB 编译组，未全局开启优化。

[验收账单与证据索引](../tools/terrain-view/evidence/6068-phase5/stage2/perf.json) · [四个工况的同机位实机图](../tools/terrain-view/evidence/6068-phase5/stage2/compare.html) · [无头原始帧](../tools/terrain-view/evidence/6068-phase5/stage2/after-cpu.json) · [生产渲染原始帧](../tools/terrain-view/evidence/6068-phase5/stage2/after-gpu.json)

### 7.1 覆盖范围和测量方法

- 第 85 天和第 94 天均取开局 07:30，使用样板气象数据的 `heavy_rain`（界面显示大雨）和 `clear`。同历日同站的两组画面核对相机位置与水深，保留玩家、界面、雨丝、阴影和阶段 1 的近岸水侧抗锯齿。无头稳态取 85 天两站各 120 帧，开钟后再切 2、3、4、1 并步行 360 帧，实走 29.84 m。
- 实机为 Godot 4.4.1 Vulkan Forward+，RTX 4080，1440 × 810 屏外运行，关闭垂直同步，每组稳态连续 120 帧。墙钟计时包含主线程和帧间等待。等效 FPS 取 1000 除以平均帧时。另存设备 GPU 及渲染 CPU 计时。帧流水线会重叠，三个时间不能相加。证据来自本机单次运行。
- 以引擎整帧计数检验提交图元及绘制，逐帧核对可见、阴影和 Canvas 三类之和。阴影节点按启用投影的实例计，多级阴影可能反复绘制同一实例。碰撞按场景树实际 `CollisionShape3D` 计。保留驻留、原生视距内和实绘三种统计。
- 同机优化前基准为 `1ec062c`，在已验收样板上加探针后采集。旧探针每次切站采 120 帧。最终探针将前两站延长到完成落地、地形待挂归零、水块数稳定 60 帧，并检测首批近水已完成交接。两个版本稳态窗口一致，切站采样时长不同。

| 整帧或场景指标 | 同机优化前 | 本轮实测 | 门槛 |
|---|---:|---:|---:|
| 稳态整帧提交图元峰值 | 18,593,629 | 3,299,819 | ≤ 4,500,000 |
| 稳态 Draw Calls 峰值（含界面） | 1,595 | 470 | ≤ 550 |
| 稳态投影节点峰值 | 1,332 | 120 | ≤ 180 |
| 稳态 CollisionShape3D 峰值 | 3,421 | 57 | ≤ 400 |
| 两站无头稳态 CPU p95 较高值 | 2.760 ms | 1.656 ms | ≤ 2.5 ms |
| 无头切站与步行峰值 | 501.525 ms | 16.988 ms | ≤ 25 ms |
| 无头村落挂载峰值 | 492.103 ms | 3.104 ms | ≤ 4 ms |

出生点额外盘点最多 162 个投影节点。包含出生点转场在内，实机切站整帧最高 4,384,931 图元、513 次绘制。无头 6,754 个切站与步行帧、实机 4,829 个切站帧均为 0 次超过 25 ms，后者峰值 23.265 ms。每帧记录未剔除异常值。中间版本曾在物理步进前后及渲染等待中出现慢帧，部分超限样本保留在 `intermediate_runs`，最终版本在本次窗口内没有复现。

| 历日和机位 | 墙钟 p50 / p95 / max（ms） | 设备 GPU p95（ms） | 等效 FPS | 整帧图元 / 绘制峰值 |
|---|---:|---:|---:|---:|
| 85 大雨 · 1 深潭 | 2.283 / 3.317 / 4.012 | 2.983 | 443.6 | 3,186,112 / 458 |
| 85 大雨 · 4 入湖口 | 1.744 / 2.833 / 3.711 | 2.475 | 533.3 | 2,710,620 / 412 |
| 94 晴 · 1 深潭 | 1.608 / 3.038 / 3.941 | 2.659 | 515.0 | 3,299,819 / 470 |
| 94 晴 · 4 入湖口 | 1.508 / 2.704 / 3.170 | 2.284 | 588.2 | 2,659,331 / 395 |

### 7.2 关键实现和边界

- 散布按逐株距离和视距范围双重剔除，范围考虑实例包围盒。非投影植被按相邻块合批，投影树按长轴和株数分割，远林合并批次。沿用原资源位置、采空键与树干碰撞。高频界面绘制也纳入整帧预算，共用中英数字体和快捷栏批次，天气移到第二行，稳态 Canvas 峰值由 258 降至 37 次。
- 地面保持近景 2 m 实床与解析法线。4 m 档只保留三条主线，近格内焊接和合并近共线段，不移动共享边。地面 560 m 外关闭投影。岸滩双尺度纹理以固定米制坐标采样，粒径和沉积调混合比例，避免大坐标放大纹理导数。前景砾石的明暗比旧程序圆斑柔和。
- 叶块峰值 19,450 面，地面投影最多 34 块。**辅助设计目标有一处超出**。1 号站全部驻留地面 966,413 面，超过方案 B 的 950,000 面估计 16,413 面。4 号站为 943,216 面。两站原生视距内分别为 886,503 和 785,999 面。没有为缩减驻留量移除落地圈或接缝面。
- 水块按距最近边约 600 / 1,600 m 分三级，提前一个重选周期升档，向外保留 120 m 滞回。最外圈共同落在 2 m 网格，窄水道按实测湿宽继续细化，所以窄口远档仍有 7,755 面。三档正面绕序、交界坐标及水位核对一致。保留水侧轮廓抗锯齿，远景使用轻量材质。水账、单点查询、地图不走渲染 LOD。
- 村壳、代理、建筑、家具及村民按预算分步进树。异步资源准备和近场碰撞分开处理。海拔表按 0.002 历日、换年及天气覆写等变化刷新。未编辑叶块以一份形状挂载，首次开洞按 8 × 8 个地表槽与独立固定底壳拆分，恢复后可重新合批。
- 落地碰撞、实床上的树干清单和请求当秒水情并发准备。散布只依赖天然床面和天然高水带。领取过期工作结果时核对版本，旧近水计算可在子窗边界退出。首批近水按落点每边一块 128 m 叶块向外对齐子窗，完整水块复用首批原始面并在原节点换网格。首批不作为热编辑底图。三处 33,063 面与整块相应区域的顶点、绕序、水深、流速和湖河混合权重逐值一致，补齐后与一次生成的整块也逐面一致。

### 7.3 同步落地、近水和走访

[开局与改地回归](../tools/terrain-view/evidence/6068-phase5/stage2/game_verify.json)和[真实走时回归](../tools/terrain-view/evidence/6068-phase5/stage2/landings.json)均从新进程直接同步调用，不经热键预读。四站各查半径 40 m、79.99 m 两圈，每圈 48 条物理射线，每轮 384/384 命中，脚下最大误差 6.82 mm。交互热键在原位置继续运行，后台准备完才提交，另见 `response_ms` 和 `visit_ms`。无头热键最长请求到落地 61.57 ms，实机最长 33.09 ms，不能把后台等待当成同步冻结时间。

| 站号 | 阶段 1 开局同步 | 本轮开局同步 | 本轮真实走时同步 | 阶段 1 首次见水 | 本轮首次见水 | 本轮完整水块 |
|---|---:|---:|---:|---:|---:|---:|
| 1 | 47.53 | 21.33 | 22.19 | 316.91 | 153.41 | 306.01 |
| 2 | 21.24 | 10.97 | 21.92 | 88.29 | 47.45 | 78.09 |
| 3 | 17.14 | 10.73 | 20.16 | 干站 | 干站 | 干站 |
| 4 | 37.07 | 21.73 | 25.96 | 298.50 | 134.37 | 288.00 |

表中单位均为 ms。近水计时自请求起，到对应湿点被实挂三角形覆盖。测量地点为站点观测坐标，4 号站观测点与玩家相距 144 m。全块接手前检查节点未丢失，接手后再验湿点。仍可能看见短暂的异步铺水过程。冷启动单列，本轮开局 1.50 s，最长加载帧 51.67 ms。

六日实测、单格下挖 3 m 及恢复、干地深挖、水工、M 地图均通过。单格下挖 18.89 ms，邻近未编辑点碰撞高差为零。105 块实挂水面、700 个湿点，漏绘和重叠均为零。18 条实机与网页、11 条地图与网页水深核对差均小于 1 mm。以上水深来自同一源场。另有离散网格内插误差，整岛探针最高约 0.247 m，近窗最高约 0.061 mm，详见 `island_regression`。

[首次走访及淘汰](../tools/terrain-view/evidence/6068-phase5/stage2/visit.json)与[进程重启复访](../tools/terrain-view/evidence/6068-phase5/stage2/restart.json)各自退出码为 0。独立测试档限额 24,000,000 B，走访 6 跳、累计淘汰 2 次，重启 2 跳均读缓存。重建 29 个有效文件的散列一致，记忆和改地存档散列复核通过，挖掘保留 −2 步，田地仍为已翻耕。

跨群耗时单列。首次生成两个未缓存群到落地分别用时 31.31 s、25.99 s。重建首群 24.67 s，重启命中缓存后 0.89 s。跨群切换最慢一帧 53.53 ms，离群记录最高 85.64 ms。该项验证数据恢复与淘汰，岛内的无卡顿结论不涵盖跨群或冷启动。

采样所用游戏代码为 `e91fff4`。原始无头账单保留了一次退出时的 ObjectDB 警告，额外详细日志指向 1 个 `RefCounted`，没有报告残留场景节点。后续 `119bf0c` 仅在探针落盘后显式退树并等待延迟释放。详细模式复查退出码 0、无警告，峰值 18.49 ms。该次复查没有覆盖原记录，见 `probe_exit_check`。实机渲染、同步落地和跨群验证来自同一 DLL。

### 7.4 复验入口

以项目根为工作目录，使用现有编译好的扩展和阶段 1 的独立样板，各命令顺序执行。脚本的无头与 GPU 结果写到 `build/island-body-6068-phase5/perf/`，自选新标签避免覆盖原始记录。

```powershell
$python = "$env:LOCALAPPDATA\venvs\skyisle\Scripts\python.exe"
& $python -B tools/terrain-sample/profile_body3d.py --label review
& $python -B tools/terrain-sample/profile_body3d.py --label review --gpu
& $python -B tools/terrain-sample/verify_body3d_game.py --phase5
& $python -B tools/terrain-sample/verify_body3d_game.py --phase5 --landings-only
.\tools\terrain-sample\Play-Body3D.cmd --phase5
```

普通群在 `build/island-body-6068-phase5/perf/` 下另建空目录作为参数，沿用验证工具的五份 `edit-fixtures`。通过 `verify_body3d_visits.py` 中的 `launch` 和 `verified_leg` 分两次运行 `res://tests/paged_visits_e2e.gd`，第二次使用同一目录并追加 `--restart`。两次均限时 420 秒。定向核心检查包括 `island_body_contacts` 67 项、`scatter` 28 项、`job_pool` 32 项与 `dev_manual` 47 项，均无失败。编译核心测试时已有的 `tests/watershed_archive_checks.inc` 第 240 行 double 转 float 警告仍在。

## 八、精修阶段 3 实测记录（2026-12-13，待用户验收）

[八组同机位滑动对照](../tools/terrain-view/evidence/6068-phase5/compare.html) · [验收账单](../tools/terrain-view/evidence/6068-phase5/stage3/perf.json) · [无头原始帧](../tools/terrain-view/evidence/6068-phase5/stage3/profile/materials3-cpu.json) · [生产渲染原始帧](../tools/terrain-view/evidence/6068-phase5/stage3/profile/materials3-gpu.json)

### 8.1 画面与样板边界

- **B1**　实床微凹和表土饱和度控制可蓄深度。前 1.5 cm 让潮泥逐渐变暗，按像素足迹放宽外缘。水膜从 1.5 至 6 cm 逐渐拉平法线，保留天空反射和雨滴涟漪。第 94 天权重约 0.222 时水深上限约 13.3 mm，低于镜面起点。对照入湖口第 85、86、87 天的湿泥和第 94 天退水草滩，旧亮蓝斑已消退。未增加雨洼网格或改变水量。[雨丝实测](../tools/terrain-view/evidence/6068-phase5/stage3/checks/rain_review.txt)为全宽 9 mm、半宽 4.5 mm，灰蓝半透，两端透明，开局 3,200 粒子。
- **B2**　草、冲积土、砂砾与裸岩从同一套颗粒色纹解析梯度，像素足迹到 8 cm 时微法线归零。岸草和砂砾以 1.5、8、25 m 三尺度混合。第 72 天深潭凸岸的露砾宽度沿弯道变化，第 94 天入湖口湿泥与草坡间可见断续斑块。这些机位未见需要重塑床面的周期波列，保留现有 `terrace()`，没有改动生成器核心或源几何。该判断只覆盖归档视角。
- **B3**　同群地块和邻群远景共用微倾岩层色差与坡脚受光过渡。晴、雨天均核对原 IGN 树冠淡出，未见规则 4×4 棋盘格。仅将散布重筛步长及其预留距离从 10 m 同步改为 4 m，保持原淡出端点。晴天远崖仍能辨出局部明暗小平面，深潭左岸弯道尚有少量短折痕，远处细雨有亚像素断点。
- 八组图片来自 `verify_body3d_game.py --phase5 --banks` 屏外原图，岛历 0 年 07:30，1440 × 810，视场角 38°。入湖口拍第 72、85、86、87、94 天，深潭拍第 72、85、87 天。左图沿用精修阶段 1 的基线，与原阶段二的八张存档逐字节相符。原阶段四没有同组归档。右图在 `c2d5f77` 的画面代码上拍摄，后续仅调整村落加载调度与材质准备。最终 DLL 的四组带界面原图另存于 `stage3/profile/`。[机位与散列](../tools/terrain-view/evidence/6068-phase5/stage3/frames.json)和[滑动测试](../tools/terrain-view/evidence/6068-phase5/stage3/comparison-check.json)覆盖 1440、390 px 两种宽度。
- 子模块 `d1a371b` 只修改网页静态文件。独立样板 `build/island-body-6068-phase5/` 中的 ZIB1 v5 仍为 2,370,376 B，SHA-256 与精修阶段 1、2 一致。未重制样板，未重复三种子生成器检查或阶段 1 的全岛 2 m 双点扫描。游戏端对精减时遗漏的近景原断面点补了保护，详见 8.4。

### 8.2 8677 双台与实机入口

- [2 号站湖岸](http://127.0.0.1:8677/water.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&station=2) · [3 号站陡崖](http://127.0.0.1:8677/water.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&station=3) · [地形与地下](http://127.0.0.1:8677/terrain3d.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000)。服务仅监听本机。
- [水系台实测](../tools/terrain-view/evidence/6068-phase5/stage3/web/water.json)覆盖四站岸边平视及局部俯瞰。新增站点按站位偏移与实床检查视线，2、3 号均可看裸床。3 号流域玫红、7 号蓝。探针气泡和侧栏同为 1.766 m，可关闭，比例尺暗底不透明度 0.78。[剖切实测](../tools/terrain-view/evidence/6068-phase5/stage3/web/terrain3d.json)覆盖 860、1000、1520 px，状态条与底栏无交叠。两台均无脚本或 WebGL 错误，七张截图与记录同目录。
- 实机从项目根目录运行 `.\tools\terrain-sample\Play-Body3D.cmd --phase5`，用 Alt+1 至 Alt+4 切站。复测命令沿用 7.4，另选标签保存新记录。

### 8.3 最终构建与性能

主项目 `fede6f1`，Rider 既有 MSVC x64、Ninja、Debug。使用 `profile_body3d.py --label materials3` 和同标签 `--gpu` 顺序实测。生产渲染为 Godot 4.4.1 Vulkan Forward+、RTX 4080、1440 × 810，四组各连续 120 帧，保留天气、界面、阴影和近水轮廓抗锯齿。各站眼点、历日、天气及水深与阶段 2 原始记录核对一致。下表时间单位为 ms。

| 天气与站点 | FPS | 帧时 p50 | 帧时 p95 | 最慢帧 | 设备 p95 | 整帧图元峰值 | 绘制次数峰值 |
|---|---:|---:|---:|---:|---:|---:|---:|
| 85 天大雨 1 号 | 208.84 | 5.214 | 7.322 | 7.665 | 6.325 | 3,184,322 | 459 |
| 85 天大雨 4 号 | 256.13 | 4.480 | 6.782 | 22.010 | 5.859 | 2,609,764 | 408 |
| 94 天晴天 1 号 | 208.59 | 5.039 | 7.358 | 7.948 | 6.288 | 3,279,387 | 470 |
| 94 天晴天 4 号 | 269.20 | 4.061 | 6.652 | 6.824 | 5.844 | 2,560,539 | 391 |

- 含切站全部 2,719 个渲染帧，图元峰值 4,298,685，绘制峰值 514。逐帧核对可见、阴影、Canvas 分项，0 处失配。投影节点按开局及稳态快照最高 136，稳态最高 118。碰撞形状最高 57。切站 2,239 帧，峰值 19.329 ms，超过 25 ms 的帧为零。
- 无头 85 天 1、4 号站 CPU p50 分别为 1.009、0.993 ms，p95 为 1.487、1.466 ms。两站驻留网格分别为 5,232,146、5,043,330 面，材质面提交储备 1,020、949 次。含预读直至稳定、开钟连续切站及 360 帧步行 29.83 m，共 6,139 帧，峰值 14.675 ms，无帧超过 25 ms。
- 村落避开重碰撞挂载帧，连续繁忙时至多让一帧。资源交接与多材质家具分步准备，落脚碰撞入口不变。村落峰值无头 1.585 ms、屏外 1.771 ms。[逐面核对](../tools/terrain-view/evidence/6068-phase5/stage3/checks/check_furniture.gd)覆盖实挂 6 种、7 件、32 个材质面，与同步实例的着色器、纹理路径、参数和可见距离一致。
- 本机并行运行另一款游戏，最终生产渲染前后 GPU 利用率为 63% 和 83%。阶段 2 最低 443.64 FPS、最差帧时 p95 为 3.317 ms。本轮达到门槛，绝对帧率低于上次记录，现有数据不能分离并发负载与着色开销。早期另有 GPU 接近满载的慢帧、两帧图元超限及村落超时，原始记录见 `stage3/intermediate/`。最终采样保留整段，无抽帧。
- 四种工况的驻留总面数均低于阶段 2。1 号站地面驻留 967,059 面，仍高于 950,000 面的设计细项，原生视距内 837,157 面。无头探针退出时出现一次 ObjectDB 警告，单独用 `--verbose` 核对未复现，诊断进程工作集峰值 1,137,696,768 B。未取得阶段 2 同口径内存及显存峰值，无法据此判定字节级变化。生产渲染、开局和走时验证均未报该警告。

### 8.4 水系、落地与容量

[开局完整验证](../tools/terrain-view/evidence/6068-phase5/stage3/game_verify_report.json)与[真实走时落地](../tools/terrain-view/evidence/6068-phase5/stage3/landings_report.json)均退出 0，各命中 384/384 条物理射线。按 1 至 4 号顺序，80 m 同步开局为 27.34 / 13.42 / 13.04 / 26.18 ms，走时为 25.30 / 26.37 / 23.11 / 28.88 ms。开局 1、2、4 号站首批见水为 178.72 / 52.25 / 157.86 ms，完整接管为 356.67 / 82.79 / 347.00 ms。3 号站为干站。近水仍会异步晚到。两次冷启动约 1.64 s，加载最长帧 62.22 ms，另计于岛内切站之外。

六日实机、改地挖填、水工与地图回归通过。单格下挖 19.04 ms，邻点碰撞高差 0。实挂 105 块、30 湖、49 处湿河湖口、700 湿点，干断、漏绘和重叠均为零。18 个游戏和 11 个地图同源水深与网页之差均小于 1 mm。离散网格插值误差另计，整岛最大约 0.247 m，近窗最大约 0.061 mm。

核心定向 9 组共 290 项，失败 0，含 `test_dev_manual` 47 项。[岸线检查](../tools/terrain-view/evidence/6068-phase5/stage3/checks/island_body_view.txt)发现原近景精减会丢失五线原始约束点，现保留 50/50 个站点，9,002 条共边均配对且高差为零。全岛 142 块、5,762 湿点无漏绘重叠。[落地碰撞检查](../tools/terrain-view/evidence/6068-phase5/stage3/checks/island_body_contacts.txt)覆盖 14 块、41,068 面，41,002 个必需面无遗漏。

正式 `game/planet/seed42` 为 2,041,773,463 B，Git 状态及本轮差异均为空。独立样板目录 15,452,300 B。沿用[原阶段四容量账单](../tools/terrain-view/evidence/6068-phase4/visits.json)的缓存和改地分布，仅更新样板目录实测值，稀疏 4096 情形约 4.477 GB，最分散情形约 5.196 GB，后者超过 5 GB，仍在 10 GB 内。本轮未改变持久化、缓存或普通群生成路径，未重跑跨群走访。

本轮停在精修阶段 3，等待用户验收。
