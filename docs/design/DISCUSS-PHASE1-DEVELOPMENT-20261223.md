# 州渚第一阶段开发与验收

2026-12-23 · [模块分工](DISCUSS-WORLD-MODULE-ARCHITECTURE-20261223.md) · [调试台规范](DISCUSS-LAB-FRAMEWORK-20261223.md) · [正式包保护](../SEED42-RIVERS.md)

**交付目标** 让液态水开发者在没有启动 Godot、世界生成器、总服务或全局调度器的情况下，用真实 Hydro2 现场发现问题、保存实验、修改算法、独立编译和复测。原有水力问题可以作为复现实验留存。P0 只保护基准、整理既有改动和确定交接方式。

P1 实施结果见[自然生成器验收与 P2 交接](P1-NATURAL-GENERATOR-20261223.md)。下文的路径和结果描述 P0 当时状态。

## P0 代码基线

- 用户确认以当前主仓为准，无其他待合入的水系统改动。起点 `main@b10ea72` 的第一父提交为 `cba1082`（V2-6B），包括 V2-6A `9bbb0dc`、存读修复 `3fcc9bc` 和更早的 V2-5C。另一父提交 `00c6b47` 引入模块整理成果。后续从包含 P0 的主线起步，不能只回到任一父提交。
- 现有 `zhouzhu_gen` 经 `zhouzhu_water_hydrology` 间接链接地形、气候。后者主要容纳生成器代码。实际动态求解、折叠、在途水和水面数据仍在 `src/terrain` 的 `zhouzhu_terrain_runtime` 对象库等目标。首次划界按实际调用、链接和数据流判定归属。
- 本轮冻结已合入的 `WorldKernel`、旧服务外壳、总控与聚落台。当前旧注册表仍检查硬依赖，旧测试反映原行为。后续独立水台不以先改完总控为前提。现有只读水面查询和 `WaterRenderFrame` 可复用，不能把静态河网查询当作动态求解。

### 遗留改动审查

原来未提交的 27 个跟踪文件（+1788 / −950）已在本机独立分支 `codex/backup-p0-antigravity-20261223` 保存，提交 `23b96f0` 的父提交为 `b10ea72`。验证原始字节归档、增量 bundle 和补丁复用后，将工作区这 27 项隔离。使用 `git diff b10ea72 23b96f0 -- <路径>` 查阅原差异。需要完整还原时在父提交的独立目录验证，避免污染后续开发。

| 备份中的文件组 | 数量 | 保留依据与处理 |
| --- | ---: | --- |
| 两份旧服务设计稿 | 2 | 五服务依赖图与数据接线两版均已被本轮三份定案替代。沿用只读观察和独立实验目标 |
| `src/kernel/module_contract.h`、`world_service_registry.*` | 3 | 保留按输入、输出契约描述数据的思路。自动匹配全部同名来源时，槽位可能被覆盖。需定义多来源选择、有效视图确认及失效处理 |
| `src/kernel/world_kernel.*`、`world_kernel_node.*` | 4 | 暂缓重接。备份中实岛包仍受地形服务开关限制。重接会再次调用创世，水和生态分支没有检查失败结果，聚落可能清空重建。后续应先验证新输入再切换，另测切换前后状态 |
| `src/human/building_settlement_service.*` 与四组 `src/services/*/*_service.*` | 10 | 保留显式选择平地、水槽等测试夹具的用例。真实场地输入缺失时禁止静默换场。水文外壳仍向具体地形和气候服务转型，不能作为解耦完成依据 |
| `tests/` 下 `kernel_registry`、`world_kernel`、`human_settlement_service`、`terrain_ecology_service`、`water_hydrology_service` 的检查 | 5 | 后续复用独立启动、断开、重接和来源可见性的场景。补充真实样本不依赖生产服务、失败不改库存及场景身份检查 |
| `tools/world_kernel_lab_main.cpp`、`kernel-lab` 和 `settlement-lab` 两个首页 | 3 | 留作界面参考。先解决重接语义，再接控制操作。既有总控与聚落台不在本阶段重做 |

## 输入与生成路径

**固定样本** [6068-1 Hydro2 V1 清单](../../tests/fixtures/p0-6068-1-hydro2-v1.json)包含可搬运的游戏输入、来源指纹和对照文件。种子 42，6068 群 1 号岛，第 85 日 07:30（27000 秒）。样板在忽略目录 `build/island-body-6068-hydro2/game/groups/6068/`。换工作目录时需单独提供样本。正式 `game/planet/seed42/` 六群只读，不能用样板覆盖。

| 文件或记录 | 用途 |
| --- | --- |
| `watershed/island-1.zib` | ZIB1 v5 连续真实岛体、地质与地表河湖拓扑 |
| `watershed/island-1.hydro` | ZHY1 天然供水，绑定同源岛体、天气、配置和开局时刻 |
| `watershed/weather.bin`、`watershed/config.tsv` | 此样板为 ZWW1，没有前一年数组。不可把其他版本的天气直接替换进来 |
| 群级 `weather.tsv`、`terrain.bin` 及其他输入 | 部分无头检查和场景加载也会读取。交付整个群目录，不能只带四个水文文件 |
| `ZHWS` | 运行态存档，另行导出。恢复时校验身份、地形和水文版本，不将天然供水档当成运行快照 |

在仓库根用 PowerShell 核验 14 个交接输入。缺失、大小或内容不符时应换回配套样本。清单中 `reference` 为 P0 溯源、发版和 Hydro1 对照，不要求水台运行时依赖它们。

```powershell
$spec = Get-Content -Raw -Encoding utf8 -LiteralPath tests/fixtures/p0-6068-1-hydro2-v1.json | ConvertFrom-Json
foreach ($item in $spec.inputs) {
    $file = Get-Item -LiteralPath $item.path -ErrorAction Stop
    if ($file.Length -ne $item.bytes -or (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash -ne $item.sha256) {
        throw "样板不匹配 $($item.path)"
    }
}
```

**三个容易混淆的来源**

1. 旧生成器子模块最后引用为 `e1ebfd8^:extern/skyisle-gen` 对应的 `4f7840771407fc57c292c2a164bb57bb6f94450c`。本机缓存 HEAD 分离，与缓存的 `origin/main` 同提交。若保留了缓存，可用 `git --git-dir=.git/modules/extern/skyisle-gen --work-tree=. show 4f78407:AGENTS.md` 查阅。按根约定同样核对 `CLAUDE.md`、`docs/DESIGN-NOTES.md`、`docs/DATA-GUIDE.md` 和 `config/watershed_group.toml`。不要恢复撤回机制或整套旧人文逻辑。现水文库下对应迁入的 152 个核心源码及头文件有 150 个内容相同，另两个为 `hydro.cpp` 宜垦和 `generate.cpp` 聚落移除。此统计不含未迁入的脚本与工具。
2. Hydro2 的来源记录指向 Phase6 原始输入、三份配置以及岛缘改进。按 `tools/terrain-sample/` 下 `prepare_body3d_rework.py`、`prepare_body3d_game.py`、`prepare_hydro1.py` 的 `--hydro2` 路径依次核对原始输入、测站与群包、同源伴生档。记录中的 `811a567` 是初始来源，旧库 `9a3ea3f` 涉及岛缘改进。脚本仍依赖已移出的 Python 包、历史输入与本机原生扩展，P0 只冻结可用成品与来源证据。
3. 主仓入口 `src/generation/gen_core.cpp` 的 `make_group` 支持常规制包及 `--visit-bytes` 逐岛路径。后者和样板走相同的 `survey_body_group` / `build_from_structural_group` 岛体构建，但前期天气、伴生档和完整群包仍须分别查验。P1 应把这条路径与旧样板对照，差异可追溯后才能升级数据版本。

## P0 复测与交接

按 [Rider 构建规范](../BUILD-RIDER.md)使用既有 `cmake-build-debug`，本机为 VS2022 MSVC x64、Ninja、Debug、英文前缀 `VSLANG=1033`。水核现有编译选项含 `/O2 /Ob2 /fp:precise /utf-8`。保留配置和浮点语义。以下用例由 `zhouzhu_core_tests.exe` 按组名运行，测试约束来自原用例。

### 2026-12-23 定向验证结果

构建了 `zhouzhu_core_tests`、`zhouzhu_gen_cli` 和 `zhouzhu_swe_bench`。下表 442 项检查均通过。未运行完整游戏回归，表外的长测、旧基准及邻群生成问题单独列出。

| 核心组名 | 检查数 | 核对内容 |
| --- | ---: | --- |
| `kernel_registry settlement_service planet_climate_service terrain_ecology_service water_hydrology_service world_kernel` | 245 | 隔离遗留修改后，旧服务、接地与总控对照 |
| `gen_format gen_seed42_planet` | 34 | 配置、编码及行星自然数据 |
| `fold_observability` | 27 | 只读快照、事件、实岛折叠观测 |
| `water_v2_5c1_core` | 26 | 控制体、带洞改地、存读和追算 |
| `swe_c1` | 64 | Hydro2 两条 480 秒河湖试验，脉冲与对照的相对残差分别约为 2.40e-15、6.41e-15 |
| `water_v2_6a_core` | 25 | 76 河段、494 个窗口、28,464 个测站，保留原断言 |
| `water_v2_6b_render_core` | 21 | 岸线、深孔和瀑布的核心几何检查，未做 GPU 画面验收 |

**行星对照。** 旧 `gen_seed42` 按整段切片报两处失败，随后整群重演在 420 秒超时。正式包比新建行星多出三个气候列和一张气候场。P0 只修正验证方法，新增 `gen_seed42_planet` 快速入口，与原长测共用同一检查。除来源行外核对头字段，公共 29 列、30 张场按记录逐字节一致。正式包额外的 `precip_mm`、`precip_eff_mm`、`arable_frac_eff`、`lift` 分别对照内存生成值的单精度字节。未改生成、导出或正式数据。完整 `gen_seed42` 的历史流域重演仍待长时验证，逐岛制包并不覆盖该路径。

**水情观察项。** V2-6A 常流河正流量陆地测站开局干点为 0，分窗追算 180 秒后有 59 个测站湿深为零，分布在 26 段。与隔离前留存的测站表按河段、站号对齐后完全一致。原测试没有断言 180 秒后全部湿润。可先查河段 4 的 36 号站，核对是否改道、测点偏离或实际断流，再决定是否需要修复。

**Hydro1 对照单列。** [swe_bench.cpp](../../tools/swe_bench.cpp) 固定使用 Hydro1，仍链接生成库，不能证明 Hydro2 或拆库已通过。本机 `build/swe-a4-verification` 留有可选 A3 对照，原命令在 `inlet-solver` 返回 1，后续综合性能项未跑完。单独使用 `zhouzhu_swe_bench.exe --worker <wet或inlet> <0或1> <线程数> 0 0` 顺序核验，0 为 solver，1 为 coupled。四个算例在 1、2、4、8 线程下分别一致。以下记录仅用于识别拆库前后变化，保留旧参考和失败判定。

| 算例 | 原 A3 | 当前 P0 |
| --- | --- | --- |
| wet-solver | `e336b92ca563ff1d` | `e336b92ca563ff1d` |
| wet-coupled | `0b16dd045e9a9946` | `0b16dd045e9a9946` |
| inlet-solver | `4aa151bf87fea625` | `edbefe7b17403daf` |
| inlet-coupled | `09e6f89bab7f76de` | `ae87af08d345256c` |

### 岛体生成对照

**单群实测。** 在仓库根运行以下命令，`--out` 选全新目录。此处预算是输出字节上限，不代表实际文件占用。

```powershell
& .\cmake-build-debug\zhouzhu_gen.exe group --config build/island-body-6068-hydro2/game/groups/6068/watershed/config.tsv --seed 42 --node 6068 --visit-bytes 536870912 --out build/p0-visit-recheck
```

P0 分别用样板配置和正式包配置生成 6068 群，两批 39 份岛体逐个相同。1 号岛与冻结的 Hydro2 岛体逐字节相同。清单里的 `island_list_sha256` 取 `watershed/island-*.zib` 的纯文件名按 ASCII 升序，每行拼成 `文件名 字节数 小写SHA256`，单空格分隔，每行末尾含 LF，再取整个 ASCII 文本的 SHA-256。

现存样本天气为 ZWW1，含 2016 天雨温。批量路径输出 ZWW2，含当年 336 天及前一年 336 天。解压核对四个标量、首年雨温和参考气温一致。批量路径没有输出任何 `.hydro`，两版天气不可混用。**P1 的首要缺口是配套数据**，需由同版本岛体、天气和时刻产出可验证的伴生档，不能复制旧档顶替。

**全星推广前的已知失败。** 上述命令换为 `--node 6067`，使用新输出目录。分别用样板配置和 `game/planet/seed42/config.tsv` 均返回 1，报 `river outlet did not reach the coast`。抛错点在 [island_body_3d.cpp（P1 后为 island_body_build.cpp）](../../src/generator/src/island/island_body_build.cpp) 的河口向岸外延伸上限。尚未定位具体岛、河段和成因。单独保留这条复现用例，先记录实测几何再处理，不放宽上限掩盖原因。该结果不阻塞冻结 6068 的独立水核工作。

**P0 本机材料。** `build/p0-20261223/` 为忽略目录，Git 不会分发大文件。换机需要另带 `hydro2-v1.zip`，按压缩包内相对路径放到独立工作目录，再核对清单。旧生成器选定源码和资料在 `skyisle-gen-4f78407.zip`，历史重建所需的部分输入在 `hydro2-regeneration-inputs.zip`。本地分支、`antigravity-27.bundle`（要求父提交）、`antigravity.patch` 和原始字节压缩包都保留，禁止将它们当当前代码使用。

## 已定 · 执行顺序与交接

各阶段在主仓按职责原子提交，不推送。共享的构建清单、数据接口和同一批水动力文件同一时段只由一方修改。交接用提交号、样本清单、命令、返回码、误差和已知问题。不同业务的独立目标不要互相拖入整套服务。

| 阶段 | 主责与任务 | 放行依据 |
| --- | --- | --- |
| P1 必要部分 | 生成器开发。先分清天然生成、读包和动态演化的依赖，保留主仓 CLI 及既有生成入口。先拆构建关系，再去重和迁目录 | 旧输入可读，既有生成结果可对照，差异逐项可解释。任意岛完整推广和历史网页恢复可继续并行 |
| P2 | 水核拆分开发。只动归属与必要适配，保留现有床面采样、折叠、在途水、状态读写、纯数据渲染帧和原编译语义。首版不重设通用容器模型 | 独立静态库与无头程序能读 Hydro2，另起合成水槽，推进、查询、存读续算。检查实际构建依赖，不可经旧外壳、测试目标或整套生成器间接拉入 Godot、地形或气候服务 |
| P3 | 总负责人协调公共部分。先做液态水需要的样本选择、实验保存与基础重放、时间、只读性能、HTTP/CLI 及基础观察 | 同一实验能由网页和命令行操作，后台任务可见，缺少输入有明确原因 |
| P4 | 原液态水开发会话参与专项台。真实 Hydro2 与快照、显式人工容器、三维观察、剖面、探针、水量和折叠、改地与注排水 | 能独立定位并重放实际问题。沿用 V2-6B 专项场景，保留真实和合成输入的区别 |
| P5 | 总负责人组织交接。选一个真实河段，在同输入下复测 | 无头复现 → 网页打开现场 → 对照实验 → 只重建相关目标 → 比较数值、画面与性能。保留异常与复现条件 |

**两个恢复节点。** P1 必要部分与 P2 通过独立只读复核后，水系统会话即可接手专项开发，与 P3 并行。P4 完成后再做一次独立复核，P5 通过即全面恢复算法开发。无需等全星球重生成、通用工具全部落地、完整世界管理、固体系统或实时直连游戏。总负责人负责整合，审查方只读。

### 下一轮开发会话任务书

**P1 生成器开发**

> 从包含 P0 的主仓开始，先校验固定输入与现有生成路径，只做自然生成归位、去重和读取边界。保留 CLI、游戏按需生成和只读发布包。先用 6068 的 39 份岛体及首年雨温对照，再单独验证新版伴生档的生成、错配拒绝和读回。6067 出岛失败独立登记，暂不改变地貌算法。交付实际依赖图、旧新入口对应关系、验收结果和 P2 可用的稳定读包入口。禁止恢复旧人文或合入整批遗留改动。

**P2 液态水核心拆分**

> 对齐 P1 接口提交，先划 CMake 目标，再决定哪些文件必须移动。保留 `DynamicBedSampler`、合成场地和已接受快照语义，隔离实际岛体读取、供水和地形修改适配。禁止改水力公式、求解顺序或浮点选项。用真实 Hydro2、人工水槽和 ZHWS 存读对照证明新目标独立可用。报告链接依赖、输入指纹、首次分歧、检查退出码和未覆盖范围。交由另一人或模型只读复核后再接专项台。

## 仍在讨论与待验证

- P1 由实际依赖决定最终目录和公共读取库的划分。生成器可复用液态水算法，液态水核心只依赖数据契约和必要公共算法，避免库之间成环。共用核心的接续验证与纯拆库分开提交。
- 实验先锁定一版岛体和一版水核。排查改动时分别替换其中之一，再联测两者。全星推广前验证不同种子、气候、河湖和无河岛。连续性与长期稳定性分别判定。
- 旧工程资料标记的阶段号、已有基准成绩、网页可见数据均不能替代本阶段实测。原有数值问题记录在案，禁止以改动正式包、重写水力公式、锁定结果或放宽容差来通过拆库验收。
