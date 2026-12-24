# P2 液态水独立运行与交接

在主仓链接 `zhouzhu_liquid_water`，包含 [liquid_water/opening.h](../../src/liquid_water/opening.h)。示例宿主是 [zhouzhu_water_check](../../tools/water_check.cpp)。独立程序使用同步求解域，游戏继续通过 `DynamicWaterRuntime` 的工作线程驱动同一实现。P2 停在独立验收，不提供实验管理、HTTP 或场景界面。

## 先跑一个无头算例

按 [Rider 构建说明](../BUILD-RIDER.md) 初始化原构建环境。以下 PowerShell 命令从仓库根执行。输出目录必须尚不存在，父目录必须存在。

```powershell
cmake --build cmake-build-debug --target zhouzhu_water_check --parallel 8
$check = '.\cmake-build-debug\zhouzhu_water_check.exe'
& $check --tank build/p2-tank
$cfg = '852e5c5d867535405c61224c77ee9b9700c730c7'
$isl = '3cdf401fa9fcd039cbd3ec23219017596e6ed310'
& $check --island build/island-body-6068-hydro2/game/groups/6068 42 6068 1 85.3125 $cfg $isl ZWW1 build/p2-old
& $check --island build/p1-review-20261224/all 42 6068 1 85.3125 $cfg $isl ZWW2 build/p2-new
```

`--island` 依次接收群目录、种子、群号、岛号、开局小数历日、全配置 SHA-1、岛群配置 SHA-1、预期天气版本和新建输出目录。身份由调用方从可信清单提供。小数历日沿用制包端的双精度拆分，单岛示例用 `85.31319444444445`，不要把它截为两位小数。读取群目录的 `weather.tsv` 及 `watershed/` 下的 `config.tsv`、`island-I.zib`、`weather.bin`、`island-I.hydro`。按指定岛校验，整群清单校验仍由游戏负责。缺档或错配即失败。

程序优先选测站数最多的河段中点，无可用中点时查找母网格上的实际陆地。合成槽采用 128 × 32 m 封闭矩形、两侧不同初始水深。两种模式均先推进 0.05 s，再挂接 4 × 4 m、1 m³/s 的工程水源，推进 0.125 s。撤窗后导出已接受帧，拒绝错误水文版本和损坏的 CRC，校验原状态未变，读回并独立追算 1 s。成功后交付 `accepted.zhws`。

- 退出 0 表示成功，1 表示输入、运行或输出失败，2 表示用法错误。正常运行时标准输出为单行 JSON，诊断写标准错误。
- `opening / natural / injected / continuous / resumed` 分别是开局、自然推进、注水、连续续算、读档续算。坐标与深度用米，速度用 m/s。库存 `stock_m3` 是接管的贴床水，`flight_m3` 单列在途水。累计供水与工程注入分列。相对残差 `mass_error` 沿用完整水账，包含湖库交换、洞道和陆地列。
- `stock_delta_m3` 为恢复轨减连续轨。分别验证原 `mass_tolerance`，并用同一容差检查相对库存差。时刻、在途水、供排水、点位水深与流速、折叠状态和观测单元数逐项精确核对。另保留原始读数。ZHWS 含调度等待次数，跨次运行可能连同 CRC 变化。

## C++17 宿主

```cpp
namespace water = zhouzhu::liquid_water;
zhouzhu::island_data::PackageIdentity expected{
    {seed, node, island, island_sha1, day, seconds}, config_sha1};
std::string error;
auto opening = water::try_open_island(expected, config, zib, zww, zhy, calendar, error);
if (!opening) throw std::runtime_error(error);
JobPool pool;
pool.start(4);
auto live = opening->start(pool, 384ull << 20, x, z, 0.);
```

1. `config / zib / zww / zhy` 是原始字节。入口复用 [P1 读包](P1-NATURAL-GENERATOR-20261223.md#p2-直接使用)，返回的开局不借用字节。群历法传 `CalendarRules`。仅无历法试算显式传 `std::nullopt`，改地季温计算会沿用原标准日长。合成场地直接提供 `MacroTerrain` 的 `DynamicBedSampler` 与初始水柱，给出对应的 `WaterIdentity`。
2. `Opening::start` 对齐水窗并为实岛初始化天然在途水。任务池必须活得比域长。只在同一宿主线程调用 `advance_time`、`read`、`install`。等待瓦片时重试，按实际接受的物理秒推进。风场可传 `set_wind`，本验收不接外部风场。
3. 在接受边界获取 `snapshot()`，用 `export_state` 和 `encode_water_state` 存档。恢复时从同一床面创建空的 `TiledMacroWater`，以调用方预期身份执行 `try_read_water_state` 和 `import_state`，按是否恢复精细窗传最后一个布尔参数。改地时另保留匹配的 ZMTE，更新床面版本。运行时不可重复注入天然初态或在途水。Godot 侧保留原有异常隔离与已接受快照路径。
4. 只读观测用 `DynamicWaterRuntime::observe_domain` 取得快照提供者，不需要全局调度。渲染走 [WaterRenderFrame](../../src/terrain/water_render_frame.h) 等纯数据，节点和上传留在 [游戏适配层](../../src/world/world_dynamic_water.cpp)。

## 构建边界

[水核目标](../../cmake/liquid_water/CMakeLists.txt) 只传递 `zhouzhu_water_bed`、`zhouzhu_water_support` 和 P1 数据、配置库。床面库提供档案初态、地质、改地、地址与共享小算法。支持库提供历法、天气文本输入和折叠观测。扩展与旧基准按原宿主选项编译这三份支持实现，避免同名对象重复链接。游戏专用地形网格仍归 `zhouzhu_terrain_runtime`。独立工程配置开关为 `ZHOUZHU_WATER_ONLY`，与生成器专用模式互斥。不要在 Rider 的游戏构建目录切换模式。

复核时用缓存指定的 Ninja 执行 `-C cmake-build-debug -t graph zhouzhu_water_check` 和 `-C cmake-build-debug -t commands zhouzhu_water_check`。链接命令应只有一个工具对象、上述五个项目库及系统库。旧服务、完整生成器、Godot、总服务和核心测试不在此依赖图中。
