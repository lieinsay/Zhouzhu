# 州渚 P1 自然世界生成器验收与 P2 交接

2026-12-23 · 起点 `main@c80a897`，含 `b9e3b21`。[P0 基准](DISCUSS-PHASE1-DEVELOPMENT-20261223.md) · [世界模块分工](DISCUSS-WORLD-MODULE-ARCHITECTURE-20261223.md) · [P1 输入清单](../../tests/fixtures/p1-6068-1-zww2-zhy1.json)

**交付范围**　主仓内只维护一套自然生成算法。6068 群 39 份 ZIB1 v5 全部匹配 P0，39 份新 ZHY1 均按交付源数据重建一致。游戏已无头加载单岛供水和全群供水两种包。P1 只准备了独立数据读取与几何查询，动态液态水仍在原运行时中。P2 未开始。

## 归属与依赖

| P0 的代码或目标 | 现在的唯一实现及调用关系 |
| --- | --- |
| `src/services/water_hydrology/{include,src,third_party}`，原来由水服务编译 | 移至 [src/generator](../../src/generator)，保留 `skyisle/...` 头文件名及命名空间。数值依赖 Eigen、PocketFFT 随核心归位。见[源文件清单](../../cmake/generator/CMakeLists.txt) |
| `gen_base` 的配置、网格、流向、JSON、随机流与采样表 | 配置及展平 TSV 解析、格式化由 `zhouzhu_generation_config` 共用。网格、流向等使用原生实现。岛体连续地质细节按种子复原，需要的随机原语编入数据层。旧 `gen_base/config.h` 仅转接类型 |
| `planet_climate` 的图、球面、阶段 ①–④、行星切片、局地气候和逐日天气 | [planet](../../src/generator/src/planet) 与 [climate.cpp](../../src/generator/src/island/climate.cpp)。保留服务导出的日长、天气缓存、采样及文件入口。原生生成保留天文历法、垂直结构、环流、板块和自然气候 |
| `terrain_geology` 的布局、群界、岛形浮高、地层、海岸、地貌、构造盆地、坡面与侵蚀算法 | [build.cpp](../../src/generator/src/island/build.cpp) 及同目录原算法。旧服务共用 `Group / NodeInputs / PlanetView`，保留现场查询和地面反馈 |
| `ecology_resources` 的矿脉、资源与地貌识别 | [resources.cpp](../../src/generator/src/island/resources.cpp) 和 [landforms.cpp](../../src/generator/src/island/landforms.cpp)。[兼容层](../../src/services/ecology_resources/resources.cpp) 在私有地形副本上临时交换所需列，正常和异常退出都归还。旧服务无水文时的覆被估算只供其原模式使用 |
| `water_hydrology` 的大段类型转换和原生生成 | 旧接口只保留服务查询和编排。水系成形用独立地形副本，沿用零预设耕地份额。整群、逐岛、历史天气和流域演化入口在 [generate.cpp](../../src/generator/src/island/generate.cpp) |
| `IslandBody3D` 构建、读档及采样混编，ZWW 解析有两份 | [构建和调查](../../src/generator/src/island/island_body_build.cpp) 归生成器，[共享几何](../../src/generator/src/island/island_body_geometry.hpp)、[编解码与采样](../../src/generator/src/island/island_body_3d.cpp)、天然水历、湖盆、[供水计算](../../src/generator/src/island/hydro_input.cpp) 和 [ZWW / ZHY1 解码](../../src/generator/src/island/hydro_archive.cpp) 归数据静态库。普通流域可读短序列，ZHY1 要求完整年份 |
| 原 CLI 经 `zhouzhu_gen → zhouzhu_water_hydrology → terrain_geology / planet_climate` | [CLI](../../tools/zhouzhu_gen.cpp) 和游戏共用 [gen_core](../../src/generation/gen_core.cpp) 和 [gen_export](../../src/generation/gen_export.cpp)。`zhouzhu_gen → zhouzhu_generator → zhouzhu_island_data → zhouzhu_generation_config`，制包另链 zlib，数据层使用 C++ 线程和已有 inflate |
| 运行时计算与旧服务 | `zhouzhu_terrain_runtime` 仍是对象库，直接引用 `zhouzhu_island_data`。游戏、旧总控、联调工具和 SWE 基准的最终链接仍可带生成器。水面快照适配仍由游戏负责。生成库不反向链接这些目标 |

四个兼容服务保留原注册及业务依赖。去重切片移除 47 个冗余文件，另将重复实现改为类型别名与适配。历史 `4f78407` 的 152 个对应文件，P0 有 150 个同 Git blob，仅 `generate.cpp`、`hydro.cpp` 撤去了聚落和宜垦调用。P1 在这 152 个路径中与 P0 有 148 个同 blob，另四个是岛体拆分、前期天气检查迁出和共用天气解码的 `island_body_3d.cpp`、`local_passages.cpp`、`hydro_archive.cpp`、`hydro_input.hpp`。没有恢复子模块、政治人口、自动开垦或旧聚落。未合入 `23b96f0`。数值对照使用 P0 和历史样板，没有执行旧 Python 全流水线。

## 复现制包与读回

从仓库根运行。按 [Rider 规范](../BUILD-RIDER.md) 核对原缓存、前缀和 LFS 后，在 cmd 执行下列构建。本机为 VS2022 MSVC 14.38.33130 x64、Ninja、Debug，`rules.ninja` 的前缀值为 ASCII `Note: including file: `（含尾空格），字节为 `4E 6F 74 65 3A 20 69 6E 63 6C 75 64 69 6E 67 20 66 69 6C 65 3A 20`。数值目标保留 `/MD /Zi /O2 /Ob2 /utf-8 /fp:precise`。Ninja 记录中岛体对象包含新几何头，状态 VALID。

```bat
chcp 65001 >nul
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
set "VSLANG=1033"
"C:\Program Files\CMake\bin\cmake.exe" --build cmake-build-debug --parallel 8 --target zhouzhu_core_tests zhouzhu_gen_cli zhouzhu_island_data_tests zhouzhu_generator zhouzhu_island_data zhouzhu zhouzhu_site_survey zhouzhu_world_kernel_lab zhouzhu_settlement_lab zhouzhu_swe_bench
```

最终构建退出 0，含游戏 DLL。此前沙箱内 MSVC 报 C1902，改用沙箱外同配置通过。去重时的旧栅格头引用和拆分时的地下通路校验头缺失已分别修正。Ninja 的 `-t graph zhouzhu_gen_cli` 仅见四个生成、数据和配置库以及 zlib。用 `-t graph zhouzhu_island_data_tests` 只见数据与配置两个项目库。新增 `ZHOUZHU_GENERATOR_ONLY` 供独立配置跳过 Godot，验收在原 Rider 配置进行，未另建工程验证此开关。

以下为 PowerShell 等价复现。新目录每次唯一。单选只限定伴生档，整群共享的岸线、布局和 39 份岛体都保留。

```powershell
$bin = 'cmake-build-debug'
$cfg = 'build/island-body-6068-hydro2/game/groups/6068/watershed/config.tsv'
$out = "build/p1-check-$([guid]::NewGuid().ToString('N'))"
$common = @('--config',$cfg,'--seed','42','--node','6068','--visit-bytes','536870912')
& "$bin/zhouzhu_gen.exe" group @common --out "$out/one" --hydro-island 1 --calendar-day 85.3125
& "$bin/zhouzhu_gen.exe" group @common --out "$out/all" --hydro-island all --calendar-day 85.3125
python tests/check_visit_6068.py "$out/all"
python tests/check_visit_hydro.py "$bin/zhouzhu_island_data_tests.exe" "$out/all" --config $cfg --seed 42 --node 6068 --hydro-island all --calendar-day 85.3125 --fixture tests/fixtures/p1-6068-1-zww2-zhy1.json
$env:ZHOUZHU_TEST_HYDRO_GROUP = "$out/one"
& "$bin/zhouzhu_core_tests.exe" visit_hydro
Remove-Item Env:ZHOUZHU_TEST_HYDRO_GROUP
```

上述检查均退出 0。C++ 入口为 `gen_core::make_group`，末参数缺省沿用原静态走访，非负岛号选择单岛，`-1` 为全群。现有游戏后台走访默认仍按原模式调用，避免自动为所有走访岛开动态水源。CLI 使用单个 `--node` 配合 `--hydro-island I|all`，开局历日默认 0，取值为 [0,336)。普通历史流域的 `--watershed-island` 和检查点仍走原路径。

1. 行星输入、原生群、认证岸线、构造和水文调查按原顺序执行。保留原走访覆盖项 `surface.alluvial_banks=1` 和 `surface.subsurface_network=1`。岛体及粗版继续用日零投影，开局时间只进入天然供水和世界元数据。
2. 同群保存一份 `config.tsv` 和 `weather.bin`。制包时先验证配置原文、散列和参数表。对选定岛用实际序列化的 ZIB1、ZWW 字节及预期身份构造 `HydroSource`，调用 `HydroInput::build().encode()` 写 `island-I.hydro`。不使用历史伴生档作为生成输入。
3. 新包在 `world.json` 的 `hydro` 中登记供水版本、岛号、配置散列和开局历日。缓存标记在 `ZIB5 群号 岛数` 后追加可选的 `ZHY1 数量 岛号…`。文件按原白名单与总字节预算检查，先写暂存目录，完成才发布。原标记和未登记清单的历史样板可读。
4. 游戏从 [GroupWorld](../../src/world/world_watershed.cpp) 用 FileAccess 读文件，先验清单，再按预期身份解码。对已声明供水清单的新包，缺档或出现清单外的岛体伴生档均会拒绝加载。既有天然水历、床面和水力初态标定继续使用同一时刻。

## P2 直接使用

只链接 `zhouzhu_island_data`，包含 [island_data/island_package.h](../../src/island_data/island_package.h)。输入可来自任意介质，无需启动 Godot、地形、气候、生成器、WorldKernel 或注册表。已有包可通过独立测试程序验证。

```cpp
namespace data = zhouzhu::island_data;
data::PackageIdentity expected{{seed, node, island, island_sha1, day, seconds}, config_sha1};
auto package = data::read_island_package(expected, config_bytes, zib_bytes, weather_bytes, hydro_bytes);
```

- 预期身份来自外部世界或固定清单。TSV 按 LF 归一化后验证全配置与 island 表两份 SHA-1。ZHY1 v1 校验长度、CRC、种子、群号、岛号、岛体与天气 SHA-256、配置、日期、日内秒、拓扑、分区和重算初态。异常时不返回半份数据。历史低层入口 `read_hydro_source`、`read_island_hydro`、`read_watershed_weather` 保留。
- 结果拥有只读 `body`、`hydro`、天气数组和整档 64 位 `terrain_version / hydro_version`。几何通过 `sample_surface`、`sample_hydraulic_surface`、`sample_geology_3d` 查询，沿用群内原坐标和米制。天然供水按 `HydroInput::initial()`、`moment`、`integrate` 读取。积分时间以天气日零起的物理秒计，区间左闭右开。前期雨温只预热陆地积雪和快慢库，不能再次纳入当年降水。
- 真正的动态库存、动量、工程和在途水由 `ZHWS` 保存。用既有 `solve_island_body_snapshot`、`MacroTerrain::island` 与 `TiledMacroWater` 的调用示例见 [visit_hydro](../../tests/visit_hydro_checks.inc)。这些运行实现还要链接现有水核。若使用群级历法、游戏加载或场景验证，带上整个群目录及 `weather.tsv`。
- 本机交接目录为 `build/p1-20261223/d-all/`，单选为 `d-one/`。可携带 `build/p1-20261223/6068-ZWW2-ZHY1-v1.zip`。压缩包内 `groups/6068/` 有 91 个文件，另附原始 SHA-256 清单和 P1 身份。大文件只存本地。冻结 [P0 清单](../../tests/fixtures/p0-6068-1-hydro2-v1.json) 仍可独立使用。

## 实测结果

以下结果均来自 Rider 的 Debug 可执行文件。生成目录位于忽略的 `build/p1-20261223/`，每次新建。独立验收的完整命令、退出码、用时、各次日志和最终提交号另存本机 `acceptance.md`、`runs.jsonl`。测试组有交叉，按命令列项，避免重复计数。

**只读保护**　开工与收尾按相对路径逐个比对正式包全部 566 个文件的 SHA-256，未发现增删或内容变化。P0 的 14 个交接输入和 8 个参考文件也都与清单匹配。

### 岛体和水账

| 观察项 | P0 Hydro2 或迁移前 | P1 |
| --- | --- | --- |
| 群包 | 走访 52 个文件，无供水 | 单选 53 个，全群 91 个。原有文件仅 `world.json`、`visit.id`、`stamp.json` 变化 |
| 39 份岛体 | 清单 SHA-256 为 `222ee6dd9ef1a2f3a15176919c25972bb2d11d57a901e5ead5c3a1a4c4486f70` | 拆库前、归位、去重、拆读包、最终单岛与全群、换正式配置均为 39/39 一致 |
| 岛 1 | ZIB1 v5，2,469,194 B | 与冻结原件逐字节相同。71,039 个集水格，76 河段，30 湖 |
| 群天气 | 冻结 ZWW1 有 2016 天，无前期数组 | ZWW2 为 336 天加前期 336 天，9,304 B。四个标量、首年雨温和参考温度逐字节相同，全年实际雨量约 923.507 mm |
| 天然供水 | ZHY1 为 2,221,382 B | ZHY1 为 2,154,182 B。少 1,680 个每日记录，每条 40 B，身份中的天气散列和初态也变化 |
| 日零等效快库 / 慢库 | 0 / 132.875 mm | 约 0.000514379 / 69.62 mm。差异来自前期天气记忆 |
| 第 85 日 07:30 天然参考河口流量 | 约 5.54074 m³/s | 约 4.44572 m³/s。水历库存不同，未用旧值校准 |
| 首次水窗推进、存读、续算 | 1.05 s 时窗口及宏观域库存约 586.893266413 m³ | 窗口及宏观域库存约 547.205547707 m³，累计供水约 0.0257830933 m³。每版存读前后各自相同。两版 ZHWS 长度为 82,272 和 81,906 B |

两次全群生成有 90 个文件逐字节相同，`stamp.json` 的生成时间和耗时不同。两次的供水列表 SHA-256 均为 `0ad99cf8858b47ac9a2838caddd8929caac6f76791e13ada2443b0ddeb2c93ff`，取纯文件名 ASCII 升序，行格式与 P0 相同。指定岛和全群模式下岛 1 的伴生档相同。换用正式包配置只读生成 `f-alt`，选岛 2、历日 42.5，通过独立解码和游戏首帧验证。该配置的天气文件头散列不同。

### 核心、独立读包与无头验证

各行第一列的组名追加到 `cmake-build-debug/zhouzhu_core_tests.exe`。除下节单列失败外均退出 0。

| 组名 | 结果 |
| --- | --- |
| `kernel_registry settlement_service planet_climate_service terrain_ecology_service water_hydrology_service world_kernel` | 245/245。去重前后 8,000 个行星节点、6068 逐日及前期天气、岛号、地表与岩层、矿脉场和地貌对照均为零差，矿区 737、采场 75。现两入口共用实现，历史独立性由迁移前实测和指纹补足 |
| `gen_format gen_seed42_planet inflate weather_pack group_weather planet_columns planet_add_lods planet_frame planet_surface terrain_normals terrain_colors terrain_island_height terrain_seams terrain_tiles source_rivers watershed_view world_lakes` | 316/316。单独运行前两个组 34/34，行星列检查 8,000 群 19 列无差异 |
| `hydro_a0 island_body_connections island_body_contacts island_body_view watershed_archive visit_cache` | 931/931。兼容普通短天气、ZWW1、ZWW2、湖盆连接和地形接触。A0 拒绝 22 类错误 |
| `visit_cache visit_hydro watershed_archive dev_manual` | 100/100，默认加载 P0 Hydro2。额外指定 `ZHOUZHU_TEST_HYDRO_GROUP=build/p1-20261223/d-one` 单跑 `visit_hydro` 为 4/4，检查真实窗口、存读、错版拒绝及续算 |
| `fold_observability water_v2_5c1_core water_v2_6b_render_core` | 74/74。含改地、追算、存读一致性和纯几何观察 |
| `water_v2_6a_core` | 25/25。494 窗、28,464 站，常流河正流量陆地点开局干点 0，分窗 180 秒后仍为 59，与 P0 相同 |
| `swe_c1` | 64/64。两条 480 秒试验，脉冲与对照相对残差约 2.40e-15、6.41e-15，与 P0 同量级 |

独立程序对两版 6068-1 都检查了种子、群、岛、配置和岛群散列、日号、秒数、ZIB/ZWW/ZHY 版本、CRC、误传 ZHWS、同身份 Hydro1 岛体和另一版天气等 14 种拒绝。对每个新岛还核对零点库存、实际降水积分、读回重播以及重新编码。独立读回命令如下，输入目录为 `watershed`。

```powershell
$h2 = 'build/island-body-6068-hydro2/game/groups/6068/watershed'
$new = 'build/p1-20261223/d-one/watershed'
$other = 'build/island-body-6068-hydro1/game/groups/6068/watershed/island-1.zib'
$spec = Get-Content -Raw tests/fixtures/p1-6068-1-zww2-zhy1.json | ConvertFrom-Json
$id = @('42','6068','1','85','27000',$spec.config_sha1,$spec.island_sha1)
& .\cmake-build-debug\zhouzhu_island_data_tests.exe $h2 @id ZWW1 $other "$new/weather.bin"
& .\cmake-build-debug\zhouzhu_island_data_tests.exe $new @id ZWW2 $other "$h2/weather.bin"
```

Godot 4.4.1 使用以下命令顺序运行，退出码均为 0。每次 200 秒超时，实测 7.25、24.05、3.88 秒。首帧为清单开局时刻，额外累计供水为零。没有可见窗口或 GPU 画面验收。

```powershell
$probe = (Resolve-Path tests/visit_hydro_headless.gd).Path
foreach ($run in @('d-one','d-all','f-alt')) {
    $island = if ($run -eq 'd-one') { 1 } else { 2 }
    $group = (Resolve-Path "build/p1-20261223/$run").Path
    & 'D:\Program Files\Godot\Godot_v4.4.1-stable_win64.exe' --headless --audio-driver Dummy --path game --script $probe -- $group $island
}
```

### 失败复现和未覆盖范围

- **拒绝路径**　基于单岛命令，分别传入岛号 `1x`、群号 `60x68`、种子 `42bad`、历日 `nan`，均返回 2。历日 336、超出本群的岛号 39、总预算 4,500,000 B 分别返回 1。均未发布目标目录或遗留暂存目录。
- **6067 既有失败**　把群号换成 6067 并使用新的输出目录，样板配置返回 1，`river outlet did not reach the coast`。在 [河口构建](../../src/generator/src/island/island_body_build.cpp) 中，延展点没达到岸外距离条件就触发步数或测站上限。影响该群整包发布，尚未定位具体河段或几何原因。未改阈值。
- **历史测试对照**　从 `c80a897` 单独导出测试和源码，使用同一 Rider 构建树临时挂接重命名的纯 C++ 测试目标，复用相同正式数据和原断言。下表为分别重跑 P0/P1 的结果，失败文本逐行相同。已移除临时构建入口。未修改现有验收规则或历史金标。
- **未验证**　没有全星球重生成、原 `gen_seed42` 整群历史重演（P0 在 420 秒超时）、跨种子推广、跨平台浮点或多年续算结论。Hydro1 的 SWE 基准只重新编译，未重跑固定输出的 A3 比较。P0 已知的两个 inlet 偏差仍单列。P1 未调整水力公式、总控注册、聚落或正式包。

| 组名 | P0 与 P1 退出码 | 实测和定位 |
| --- | --- | --- |
| `planet_weather` | 1 | 18 项有 1 项失败。旧用例四处固定坐标五个时刻要求挂场前后完全相同，实际 15/20 相同，差异成因待查 |
| `planet_data` | 1 | 28 项中 10 项失败。仍按旧开局约 34.23°、27.77° 和旧邻群、面积及粗版断言。现开局 6068 的坐标约 31.80°、23.04° |
| `world_rivers` | 3221225477（0xC0000005） | 先报四项失败。用例期望年雨量 810 mm，正式天气头为 1183 mm。只读地形、站点和天气，未装载单独的源河表，0 条河后访问空的 `trunk`。该组使首轮组合命令提前结束，已逐组复测，其余相关组另跑 |
| `island_body_pages island_body_storage` | 1 | 2 项失败。本机缺少 `build/island-body-6068-phase3/island-1.zib` 和 phase4 的群包。未用 Phase6 或 Hydro2 顶替旧归档 |

## 验收提交

按实施顺序为 `54ddbbe`（基准）、`9660a4c`（生成器归位）、`e858313`（服务去重）、`cd1b775`（独立数据层）、`9b0565e`（统一天气）、`b42124c`（供水制包、游戏及续算）、`10a996e`（固定 P1 输入）。文档提交可用 `git log --reverse --oneline c80a897..HEAD` 随代码一起核对。仅在 main 本地提交，未推送。
