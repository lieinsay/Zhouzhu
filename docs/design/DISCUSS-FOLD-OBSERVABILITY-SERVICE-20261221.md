# 世界计算折叠观测服务（Fold Observability Service）：设计讨论记录

日期：2026-12-21  
关联：承接 [全局多尺度仿真与跨系统折叠规范](DISCUSS-GLOBAL-SIMULATION-FOLDING-20261218.md) 与 [全尺度统一水系统 V2 架构定案与实施路线](DISCUSS-UNIFIED-WATER-V2-20261220.md)  
文档状态：**服务定位、纯只读红线、跨场景通用架构、旁路耗时拆解与 M1～M3 落地节奏已由用户拍板定案；具体阈值标定、端口策略与局部汇报粒度待 M1/M2 实现阶段验证锁定**

---

## 一、定位与出发点

折叠算法的本质是“让玩家无感”——后台在 L0/L1/3D 在途等不同表示之间切换、按 `Dormant / Steady / Periodic / Unfolded` 四态跳步、并在全星 ~8,000 个岛群上用有界帧预算维持 60 FPS 与高倍速。但折叠越“无感”，对开发者与协作 AI 就越是一个**黑盒**：

- 某片平静水域为什么没折叠起来，或者为什么反复展开/重折（乒乓抖动）？
- 想跑 `×100` 倍速却卡在 `×12`，究竟是哪个局部单元、哪条守卫、还是哪一步 CFL 子步拖慢了世界？
- 帧时间偏高时，到底是“折叠算法没折住”，还是物理早已折叠、实际卡在“渲染上传或主线程同步”？
- 离岛再回访或长时追算时，后台到底发生了几次事件跃迁、是否触发了局部展开？

本设计定义一个**跨子系统、面向“开发者 + AI”双消费者的运行时只读观测服务（Fold Observability Service）**，用一套统一协议解决以下目标：

1. **人机共用**：既支持人类通过面板/叠层/看板直觉看清世界是怎么折的，也支持 AI 与自动化测试以低上下文、结构化方式直接拉取瓶颈归因与定点下钻证据；
2. **样板岛与全星球一套直通**：今天在独立样板岛（`Play-Body3D.cmd --hydro1/--hydro2`）及纯 C++ 核心单测里直接可用，明天切到完整 8,000 群行星模式与电路/热力/刚体/生态等未来子系统时**零接口改造直接复用**。

---

## 二、用户已定：核心原则与工程红线

### 2.1 严格纯只读（Read-Only by Construction）
- 观测服务本体**不提供任何修改物理状态、强制展开/折叠、改倍速或注入扰动的控制接口**；
- 一切主动调试干扰操作（改倍速、造源/筑坝、改地形、测试注入）仍由既有开发者工具（如 `F9` [HydroPanel](../../src/developer/hydro_panel.h)）或测试脚本发起，观测服务只负责**如实、无副作用地报告折叠态势与性能归因**。

### 2.2 “零反噬”性能与状态红线
观测服务本身绝不能破坏折叠的收益或改变系统行为：
1. **禁止唤醒休眠体**：查询 `Dormant` 远群或已折叠单元时，只能读取其代理账本与元数据，严禁触发惰性求值、重算或解包；
2. **无消费者近零开销**：未打开面板、未开启探针且无脚本拉取时，各子系统只在状态切换时写入极轻量计数/事件，不分配字符串、不拼装 JSON；
3. **非阻塞并发模型**：物理求解常运行在后台工作线程（如 `DynamicWaterRuntime` 求解线程或 `JobPool`），各 Provider 通过不可变快照指针（`std::shared_ptr<const ProviderFoldSnapshot>`）或固定容量环形事件缓冲发布数据，查询线程拉取（pull）时只做轻量原子读与脱锁聚合，**绝不在物理热循环里加全局大锁**；
4. **全星 $O(1)$ 聚合约束**：面向 ~8,000 岛群时，严禁把未激活的远方岛群展平为 8,000 条明细对象；所有静止/同态远群必须按 **聚合桶（Aggregate Bucket）** $O(1)$ 上报（如 `dormant_groups: 7994`），仅活跃群、异常群或被定向下钻的群展开明细。

### 2.3 样板岛与全星球通用的“注册制 + 层级作用域”架构
- 服务核心落在纯 C++17 目录 `src/sim/`（归属 `ZHOUZHU_CORE_SOURCES`，紧邻 [fold_contract.h](../../src/sim/fold_contract.h) 与 [sim_ports.h](../../src/sim/sim_ports.h)，**零 Godot 依赖、零 `PlanetHost` 依赖**）；
- 任何具备折叠逻辑的模块启动时向服务注册为 `IFoldProvider`，卸载时反注册：
  - **独立样板岛（`--hydro1/--hydro2`）**：仅注册当前岛的水系统（及渲染/同步旁路计时），层级树只有 `planet/g6068/i1/water/...` 一支子树，服务全部能力直接生效；
  - **纯 C++ 单测 / 双轨对拍**：无需启动 Godot 场景树，核心测试可直接从同一服务读取快照与事件流做断言；
  - **完整行星模式**：额外挂载 `GroupStream`（以聚合桶汇报全星远群）、`WorldWatershed`、`VillageSim` 以及未来热力、管网、机械、电路、废墟堆与生态 Provider，上层查询与看板无需修改。

---

## 三、统一数据模型（节点、守卫、旁路耗时与跃迁事件）

### 3.1 统一层级路径（Scope Path）
每个折叠单元以 `/` 分隔的稳定路径标识：

```text
planet
├── far_groups/dormant_bucket                  # 全星休眠远群 O(1) 聚合桶
├── far_groups/steady_catchup_bucket           # 离岛稳态追算聚合桶
└── g6068/i1
    ├── water
    │   ├── l0_lake/lake_0                     # 湖库控制体（兼 Decoupling Buffer）
    │   ├── l0_river/reach_4                   # 1D Saint-Venant 河段
    │   ├── l1_swe/window                      # 2D 局地浅水求解窗（可进一步挂活跃分区）
    │   ├── flight/stream_bundle               # 3D 在途自由水与底孔竖向控制体
    │   └── macro_grid/32m_tiles               # 32 m 宏观漫滩/洼地分块汇总或活跃块
    └── <future: circuit / debris / thermal / ecology ...>
```

> 样板岛模式下，`planet/far_groups/*` 不注册，仅呈现 `planet/g6068/i1/...`；上层消费端天然兼容。

### 3.2 折叠单元只读描述（`FoldUnitRecord`）
每个上报单元（明细单元或聚合桶）共用统一字段：

| 分类 | 字段 | 说明 |
| :--- | :--- | :--- |
| **身份与规模** | `scope_path`, `system`, `is_aggregate`, `aggregated_count` | 路径、所属子系统（`water` / `group_stream` / `circuit`…）、是否聚合桶及覆盖实体数 |
| **折叠表示** | `representation` | 子系统内具体物理表示（如 `L0_Lake`、`L0_River1D`、`L1_SWE2D`、`Flight3D`、`DrainShaft`、`SteadyCache`、`GroupAggregate`） |
| **折叠层级** | `fold_layer` | `None`（未折叠）/ `Exact`（无损等价编译）/ `Bounded`（有界宏观近似代理） |
| **运行态** | `fold_state` | 直接复用 `sim::FoldState`：`Dormant` / `Steady` / `Periodic` / `Unfolded` |
| **因果与归因** | `state_reason`, `state_age_s` | 当前态原因枚举 + 简短细节标签（见 3.3），以及停留在当前态的模拟时长 |
| **守卫与跃迁** | `next_event_s`, `tightest_guard`, `guard_margin`, `cooldown_remaining_s` | 预计下一次撞线时刻 $t_{\text{next}}$（无则为 `null`/无穷）、最近一条守卫名、归一化安全余量、防乒乓冷却剩余秒数 |
| **算力开销** | `cpu_us_ema`, `substeps_last_frame`, `active_elements` | 平滑 CPU 耗时（微秒）、最近一帧子步数（如 CFL 拆分步数）、活跃网格/粒子/实体数 |
| **拓扑与空间** | `is_decoupling_buffer`, `cluster_id`, `bounds_min`, `bounds_max` | 是否解耦防火墙、所属联合反馈簇 ID、世界坐标 AABB（供 3D/地图叠层着色） |

### 3.3 标准化状态原因枚举（`FoldStateReason`）
为方便 AI 自动化归类，禁止把原因只写成自由文本，统一采用 **核心枚举 + 可选明细键**：
- 折叠态原因：`IdleZeroFlux`（零通量静息）、`SteadyConverged`（单调准稳态收敛）、`PeriodicLocked`（周期极限环锁定）、`ExactCompiled`（无损等价编译态）、`FarDistanceFolded`（远距/离岛自动再折叠）；
- 展开/阻折原因：`GuardTripped`（守卫越界，附守卫名如 `overflow` / `dryout` / `bed_version` / `field_guard`）、`UnconvergedTransient`（瞬态未收敛，附指标如 `cv=8.2%`）、`PlayerEditing`（玩家正在施工/改地/编辑）、`CooldownWaiting`（已回安全区但冷却期未满）、`BudgetThrottled`（受帧预算限制降速/滞留）、`ForcedFineNearPlayer`（近身可观测需保留精细态）。

### 3.4 帧级全局摘要与旁路耗时拆解（用户已定）
除折叠单元本身外，全局帧级摘要必须记录**物理折叠之外的相邻管线耗时**，避免人和 AI 把渲染或主线程同步瓶颈误判为“折叠算法失效”：

- **时钟与倍速**：`sim_time_s`、`target_time_scale`、`actual_time_scale`、`paused`、`frame_budget_ms`；
- **分阶段耗时拆解（ms，平滑值 + 最近峰值）**：
  - `physics_solve_ms`：折叠求解与精细物理步进；
  - `fold_transition_ms`：L0↔L1 转换、守卫扫描、重编与切窗重构；
  - `snapshot_sync_ms`：后台线程到主线程快照交付、床面/拓扑版本同步；
  - `render_prep_ms`：候选帧渲染数据准备（如 `PrepareWaterRender`、水面/湿岸/瀑布网格生成）；
  - `render_submit_ms`：主线程 Godot 纹理上传与场景节点提交；
  - `gpu_water_ms`（可选，能采集时填，无头模式为 `null`）；
- **自动倍速封顶归因（`rate_bottleneck`）**：当 `actual_time_scale < target_time_scale * 0.95` 时，服务按规则直接标注主因类型（`PhysicsUnfoldedBudget` / `SubstepCflCap` / `FoldTransitionSpike` / `WaitingForTiles` / `RenderSyncBackpressure` / `SchedulerBacklogCap`）并指向对应 `scope_path`。

### 3.5 状态跃迁环形缓冲与乒乓检测
- 维护固定容量（如最近 `512` 条）环形事件队列，记录每次关键切换：
  `seq`、`sim_time_s`、`scope_path`、`from_state -> to_state`、`from_repr -> to_repr`、`reason`、`guard_name`、`transition_us`、`mass_residual_m3`、`energy_delta_j`；
- **内置乒乓抖动检测器（Thrash Detector）**：统计每个 `scope_path` 在滑动窗口内（如最近 `10 s` 模拟时间或 `5 s` 墙钟时间）的展开↔重折往返次数；超阈值（如 $\ge 4$ 次）自动进入摘要的 `thrashing_alerts` 列表，第一时间暴露迟滞回差或冷却配置缺陷。

---

## 四、面向“人 + AI”的三层查询视图与消费通道

### 4.1 三层分层视图（防上下文爆炸，先总览后下钻）

1. **L1 态势摘要与瓶颈榜（`summary` + `hotspots`，目标体积 $\le 8\text{ KB}$ JSON）**
   - AI 排查性能与折叠问题的**默认第一入口**；
   - 包含：全局时钟/倍速/分阶段耗时、`rate_bottleneck` 直接归因、按子系统与按四态汇总的单元数/耗时占比、Top-K（默认 `K=8`）最耗时单元、Top-K 子步最多单元、Top-K 久展未折单元、以及 `thrashing_alerts` 乒乓告警榜。
2. **L2 跃迁事件流（`events`，支持 `since_seq` 增量拉取）**
   - 仅返回变化事件，用于追踪“某次开闸/挖沟/飞走再回来后，哪些单元依次被唤醒、何时重新收敛折叠、转换有没有守恒漂移”。
3. **L3 定点下钻与空间筛选（`unit` / `query`）**
   - 按 `scope_path` 查单个单元的完整守卫列表、端口通量与最近事件；
   - 按 `system` / `fold_state` / `bounds` 批量过滤单元列表（返回精简坐标与状态，供游戏内 3D/2D 热力着色叠层使用）。

### 4.2 多端消费通道（共享同一数据源）

| 消费通道 | 主要对象 | 触发与开销 | 典型用途 |
| :--- | :--- | :--- | :--- |
| **C++ 只读 API** | 核心单测、双轨对拍 | 进程内直调，零网络/串口开销 | 自动化断言（如“静湖 60 s 后必入 `Steady/Dormant`、乒乓次数 `== 0`”） |
| **GDScript 只读桥接** | 无头 E2E 脚本、游戏内面板 | 经 GDExtension 暴露只读快照/摘要字典 | E2E 定时采集与验收门禁、游戏内开发者工具读取 |
| **JSON 报告落盘** | AI 离线诊断、CI/E2E 回归归档 | 测试结束或每隔 $N$ 秒输出标准 JSON | AI 直接读取一次跑测的汇总、热点、跃迁时间线定位回归 |
| **本地只读 HTTP/JSON（`127.0.0.1`）** | 实机运行中的 AI 探针 + 人类副屏 Web 看板 | **默认关闭**，仅开发态开关或命令行参数启用，仅绑定回环地址 | 运行中实时 `GET /summary`、`/hotspots`、`/events`、`/unit?path=...`；搭配单页静态看板在副屏无遮挡盯盘 |
| **游戏内空间染色叠层** | 人类实景直觉排查 | 开发者工具内开关（同步登记 [dev_manual.cpp](../../src/developer/dev_manual.cpp)） | 在 3D 世界或 `F10` [HydroView](../../src/developer/hydro_view.h) 上按四态染色（绿 `Dormant` / 蓝 `Steady` / 黄 `Periodic` / 红 `Unfolded`），点选单元直看展开原因 |

---

## 五、首批样板岛水系统映射表（无缝衔接 V2-2 ～ V2-5）

当前 `DynamicWaterSnapshot`（[dynamic_water_runtime.h](../../src/terrain/dynamic_water_runtime.h)）已具备相当一部分底层字段，M1 阶段可直接映射并随 V2-5 补齐四态与守卫：

| 水系统物理组件 | `scope_path` 示例 | `representation` | M1 立即可观测指标 | V2-5 补齐指标 |
| :--- | :--- | :--- | :--- | :--- |
| 湖库控制体（V2-2） | `planet/g6068/i1/water/l0_lake/<id>` | `L0_Lake` | 蓄量、水位、`is_decoupling_buffer=true`、转换误差 | 四态、满溢/干涸/水头敏感度守卫余量、$t_{\text{next}}$ |
| 1D Saint-Venant 河段（V2-2） | `planet/g6068/i1/water/l0_river/reach_<id>` | `L0_River1D` | 河段流量、是否已切至 2D 改道、`BankPort` 漫滩状态、耗时 | 稳态/周期判据、河段级四态与 $t_{\text{next}}$ |
| 2D SWE 局地求解窗（V2-1/V2-2） | `planet/g6068/i1/water/l1_swe/win`（及活跃分区） | `L1_SWE2D` | 活跃水柱数、子步数、稳态缓存（`steady_dormant` / `steady_wake_count`）、`last_step_ms` | 分区级休眠/唤醒、`GuardBound` 越界原因与冷却剩余 |
| 3D 在途自由水与底孔（V2-3） | `planet/g6068/i1/water/flight/bundle`、`.../drain/<id>` | `Flight3D` / `DrainShaft` | `flight_m3`、活跃 `FlightPacket` 与瀑布流束数、底孔泄流状态 | 稳态解析延迟段合并态（`Steady`）vs 瞬态发射态（`Unfolded`） |
| 32 m 宏观漫滩块 | `planet/g6068/i1/water/macro_grid` | `Macro32m` | `sloped_macro_zones` / `flat_macro_zones`、`macro_tiles_loaded`、`waiting_for_tiles`、`coupled_step_ms` | 离岛事件跃迁步数与追算误差 |
| 渲染与主线程同步旁路 | 归入帧级旁路耗时 | — | `PrepareWaterRender` 耗时、快照提交间隔、主线程网格/纹理提交耗时 | 高倍速下渲染降频/解耦后的帧预算占比 |

---

## 六、用户已定：分阶段落地路线与验收门禁

### M1 · 核心服务 + 水系统接入 + AI 诊断闭环（紧贴 V2-5，样板岛立即可用）
- **交付**：
  1. `src/sim/fold_observability.h/.cpp`（纯 C++17，归属 `ZHOUZHU_CORE_SOURCES`）：`FoldRegistry`、`IFoldProvider`、不可变快照聚合、环形跃迁缓冲、乒乓检测器、旁路耗时槽、以及稳定 JSON 序列化器（`summary` / `hotspots` / `events` / `unit`）；
  2. 为 `DynamicWaterRuntime` 与 `WorldDynamicWater` 接入水系统 Provider，覆盖现有 V2-2～V2-4 空间表示与渲染/同步旁路耗时，并在 V2-5 落地时无缝填入四态与 `GuardBound` 归因；
  3. 暴露 GDScript 只读查询接口与无头测试 JSON 导出（可供 V2-5 `×10 / ×100` 验收脚本和 AI 直接读取瓶颈归因）。
- **门禁**：
  - 核心单测覆盖：无订阅近零开销、只读不唤醒休眠体、多线程并发发布/查询无竞态、乒乓检测触发准确、聚合桶 $O(1)$ 行为；
  - 样板岛 `--hydro2` 无头跑测可导出 $\le 8\text{ KB}$ 的 `summary + hotspots` JSON，能准确指认当前耗时热点与倍速卡点。

### M2 · 实机实时探针、副屏 Web 看板与游戏内染色叠层
- **交付**：
  1. 开发态可选本地回环只读 HTTP/JSON 端点（`127.0.0.1`，默认关闭，命令行参数或开发选项开启），支持 AI 与脚本在线轮询；
  2. 轻量本地单页 Web 看板（放 `tools/` 下，零重型构建依赖），实时展示全星/单岛折叠树、分阶段耗时条、Top-K 热点、守卫余量与跃迁事件时间线；
  3. 游戏内折叠态染色叠层（挂入 `F10` [HydroView](../../src/developer/hydro_view.h) 或独立开发者视图，并同步补充 [dev_manual.cpp](../../src/developer/dev_manual.cpp) 与通过 `test_dev_manual`），支持按 `Dormant / Steady / Periodic / Unfolded` 或表示层着色与点选查因。
- **门禁**：开启观测面板/HTTP 探针时主线程额外开销 $\le 0.2\text{ ms}$（采样频率 2–5 Hz）；关闭时与基线帧耗时无统计显著差异。

### M3 · 全星 8,000 群聚合与跨子系统扩展
- **交付**：
  1. 接入 `GroupStream` / `WorldWatershed` / `VillageSim` Provider，以 $O(1)$ 聚合桶汇报全星远群（休眠群、离岛追算队列、当前加载群），支持点击或下钻单个活跃/追算群；
  2. 随 V2-6 及后续系统立项，将管网/微水、热力学、泥沙、`DebrisPile` 废墟堆、机械传动与玩家电路统一接入同一套 `IFoldProvider`，并补全 `Coupled Cluster` 耦合簇可视化。

---

## 七、仍在讨论与待验证项

1. **L1 SWE 内部汇报粒度**：`512 m` 窗口内是按单一 `l1_swe/win` 单元汇报（加活跃分区计数），还是按 `32 m` 或 `64 m` 分块上报以便游戏内精细染色？需在 V2-5 敲定 L1 局地休眠分块大小后一并对齐（避免上报单元过多拉高快照组装耗时）。
2. **乒乓检测默认窗口与阈值**：暂拟“10 s 模拟时间或 5 s 墙钟时间内切换 $\ge 4$ 次触发告警”，需在 V2-5 实岛高倍速实测中结合 `min_refold_cooldown_s` 标定，既能抓出真实抖动，又不对正常短周期 `Periodic` 辨识期误报。
3. **本地 HTTP 探针端口与多实例隔离**：采用固定默认端口加自动顺延并写入运行时信息文件（供 AI/脚本自动发现当前运行的样板岛或主游戏端口），还是由启动参数显式指定，待 M2 实现时按本机 Windows 调试习惯定案。
4. **JSON 体积与高频事件截断策略**：当一次大规模溃坝或改道瞬间唤醒大量单元时，环形缓冲溢出计数（`dropped_events`）须显式暴露在摘要中，并保证 `summary + hotspots` 体积上限不失控。
