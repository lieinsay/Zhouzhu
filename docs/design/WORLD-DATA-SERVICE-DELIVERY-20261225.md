# 世界数据管理独立服务交付与交接

2026-12-25 · 基于 `main @ 34b954ea` 开发。本服务采用纯 C++17 独立静态库 `zhouzhu_world_data`、独立命令行程序 `zhouzhu_world_data_cli` 与本机 HTTP 中文控制台 `tools/world_data_lab/`，与自然世界生成器、液态水模块保持同等独立边界：**零 Godot、零 `WorldKernel`、零液态水、零完整生成器依赖**。

> 设计背景与 W0 现状反例见 [世界数据管理定案与 W0 基准](DISCUSS-WORLD-DATA-MANAGEMENT-20261225.md)。

---

## 一、一键构建与启动

复用 Rider 既有 VS2022 MSVC x64 + Ninja + Debug 的 `cmake-build-debug`（英文依赖前缀匹配 `VSLANG=1033`，详见 [BUILD-RIDER.md](../BUILD-RIDER.md)）：

```bat
cd /d D:\Project\My\Zhouzhu
chcp 65001 >nul
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
set VSLANG=1033
"C:\Program Files\CMake\bin\cmake.exe" --build cmake-build-debug --target zhouzhu_world_data zhouzhu_world_data_cli zhouzhu_world_data_service_tests zhouzhu_world_data_tests --parallel 8
```

启动本机独立 HTTP 中文控制台（Python 3.11+ 标准库，默认绑定 `127.0.0.1:4207`，未指定 `--port` 且被占时自动顺移到下一个空闲端口；工作区位于 `build/world-data-lab/`）：

```powershell
python tools/world_data_lab/world_data_lab.py serve
# 浏览器打开 http://127.0.0.1:4207/（以启动输出的地址为准）
```

同协议命令行调用示例（可另开终端执行）：

```powershell
$lab = 'tools/world_data_lab/world_data_lab.py'
python $lab schema
python $lab create demo-a --name "测试世界甲" --seed 42
python $lab list
python $lab inspect demo-a
python $lab advance demo-a --days 2
python $lab fork demo-a demo-a-exp
python $lab check-equivalence
python $lab check-faults
python $lab check-seed42
```

> 独立构建模式：另提供互斥开关 `-DZHOUZHU_WORLD_DATA_ONLY=ON`，用于脱离 Godot/游戏工程单独配置和构建 `zhouzhu_world_data`（请勿在 Rider 原游戏 `cmake-build-debug` 目录切换此开关）。

---

## 二、C++17 宿主接入

链接静态库 `zhouzhu_world_data`，头文件位于 `src/world_data/`：

- [crypto_json.h](../../src/world_data/crypto_json.h)：FIPS 180-4 SHA-256、IEEE 754 `double` 0 ULP 位模式互转、确定性键序严格 JSON 解析/序列化。
- [world_identity.h](../../src/world_data/world_identity.h)：三层身份（`GenesisId` / `WorldId` / `Revision`）、`NaturalBaselineSpec`、`WorldManifest`、`inspect_planet_package_baseline`（只读核验行星包）。
- [storage_backend.h](../../src/world_data/storage_backend.h)：`IStorageBackend`、`LocalFsStorage`（Windows `MoveFileExW` 原子落盘与路径穿越防护）、`FaultInjector`、`RebuildableCache`（预算控制 / `pinned` 保护 / FIFO 淘汰 / 安全全清）。
- [world_state.h](../../src/world_data/world_state.h)：微秒整数权威时间轴 `WorldTimeUs`、精确空间地址 `SpatialAddress`、逻辑/生成/表现分离的 `RegionClockState`、稳定实体与天然对象墓碑 `EntityRecord`、权威在途货物 `TransitShipment`、自动转发规则 `ForwardingRule` 与 `WorldSnapshotState::logical_canonical_digest()`。
- [world_data_service.h](../../src/world_data/world_data_service.h)：`create_world`、`open_world`（绝不消费原档、损坏自动隔离并回溯最近完整提交）、`commit_transaction`、`advance_time_to`、`fork_experiment`、`verify_natural_source`、`run_cross_island_equivalence_check`、`run_fault_injection_suite`、`run_module_persistence_check`。
- [binary_codec.h](../../src/world_data/binary_codec.h)：通用纯 C++17 小端二进制编解码底座（0 ULP `f64`、防畸形 OOM 上限、原生含 `\0` 字节流、IEEE CRC32）。
- [module_persistence.h](../../src/world_data/module_persistence.h)：面向全系统的通用模块持久化契约（`SaveScope`、`ModuleRecordMeta`、`SchemaMigrationRegistry`、`IModuleSaveParticipant`、`WorldSaveCoordinator`），接入指南与液态水 `.zzcw` 示例见 [通用模块持久化契约](MODULE-PERSISTENCE-CONTRACT-20261225.md)。
- [legacy_importer.h](../../src/world_data/legacy_importer.h)：`import_legacy_world_copy`（旧存档只读副本迁移，核对源目录迁移前后 SHA-256 不变，显式标注缺失字段）。

---

## 三、CLI 与 HTTP API 契约

### `zhouzhu_world_data_cli.exe`（stdout 单行 JSON，stderr 诊断）
- 退出码：`0`=成功、`1`=运行/业务/校验失败、`2`=参数错误。
- 子命令：`create`、`inspect`、`history`、`op`、`advance`、`fork`、`inspect-planet`、`verify-source`、`migrate-legacy`、`check-equivalence`、`check-faults`、`check-module-persistence`。

### 本机 HTTP API（`tools/world_data_lab/world_data_lab.py`）
- 安全边界：仅绑定 `127.0.0.1`，校验 `Host` 与同源 `Origin`（跨源返回 403），严格白名单正则限制世界目录名，响应带 `Cache-Control: no-store`、`X-Content-Type-Options: nosniff`、`Content-Security-Policy`。
- 路由：`GET /api`、`GET /api/worlds`、`POST /api/worlds`、`GET /api/worlds/{slug}`、`POST /api/worlds/{slug}/op`、`POST /api/worlds/{slug}/advance`、`POST /api/worlds/{slug}/fork`、`POST /api/checks/equivalence`、`POST /api/checks/faults`、`POST /api/checks/module-persistence`、`POST /api/checks/seed42`、`POST /api/checks/migrate-demo`。
- 底层 100% 调用 `zhouzhu_world_data_cli.exe`，保证网页、CLI 与 AI 接入行为同源。

---

## 四、已核实构建边界与验收结果（2026-12-25）

### 1. 构建边界审计（Ninja `-t graph` / `-t commands`）
- `cmake-build-debug/CMakeFiles/rules.ninja` 的 `msvc_deps_prefix = Note: including file: `（与 `VSLANG=1033` 严格匹配）。
- `zhouzhu_world_data_cli.exe` 实际链接命令仅包含：
  `world_data_cli.cpp.obj` + `cmake\world_data\zhouzhu_world_data.lib` + Windows 系统库。
- 依赖图中禁入关键词命中数：**0**（`godot`、`liquid_water`、`world_kernel`、`skyisle`、`zhouzhu_gen`、`water_hydrology` 均不在依赖图中）。

### 2. 自动化测试实测

| 检查项 | 命令 | 结果 |
| --- | --- | --- |
| 独立服务核心单测 | `cmake-build-debug\zhouzhu_world_data_service_tests.exe` | **10/10 通过**（含 6 项故障注入全通过、三路径 5 时刻等价对拍一致、实体 0 ULP 与墓碑防复生、可重建缓存隔离、实验分支隔离、旧档只读迁移、通用二进制编解码边界校验、6 项多模块 2PC/休眠欠账/迁移验收全通过） |
| W0 基准 + 联合互操作 | `cmake-build-debug\zhouzhu_world_data_tests.exe` | **8/8 通过**（保留全部 7 项 W0 基准/反例，新增 `w0_service_interop_legacy_and_seed42` 验证真实 `GroupMemory`/`GroundWorks` 迁入与 `game/planet/seed42` 只读基线 `gen_a809aeb8fe3614e1...`） |
| CTest 回归 | `ctest --test-dir cmake-build-debug -R "^world_data" --output-on-failure` | **2/2 通过**（`world_data_w0` 2.83 s、`world_data_service` 0.42 s） |
| 开发者手册校验 | `cmake-build-debug\zhouzhu_core_tests.exe dev_manual` | **57 项检查，0 项失败** |
| 本机 HTTP + 同协议 CLI E2E | `python -X utf8 tools/world_data_lab/test_world_data_lab.py` | **通过**：`equivalence=consistent`, `faults=6/6`, `seed42_genesis=gen_a809aeb8fe3614e1`, `migration_source_untouched=true`；验证跨源 403、服务重启持久化、实验分支隔离、临时目录与服务自动回收 |

### 3. 故障注入恢复语义实测说明
- `BeforeBlobWrite` / `TruncateBlob` / `CorruptBlobByte` / `TruncateCommitManifest` / `CorruptCommitManifest`：提交均被拒绝，内存权威态不变，`CURRENT` 仍指向完整的 `rev-2`，只读重开磁盘零写入。
- `TruncateCurrentPointer`：因 `rev-3.json` 及其全部引用 blob 已先完成写入并通过 SHA-256 回读校验，`open_world` 隔离损坏的 `CURRENT` 到 `quarantine/` 后，安全前滚恢复到完整校验通过的新提交 `rev-3`（摘要与预期 `rev-3` 精确匹配）。

---

## 五、未覆盖范围与后续工作

- 本独立服务已完成 **W1（身份与基线）/ W2（事务与故障恢复）/ W4 逻辑核心（时间轴、稳定实体、跨岛转运三路径等价）/ W5 旧档只读副本迁移**。
- 尚未接入真实 Godot 游戏运行时（**W3**：玩家背包/船上摆件落盘、替换 `GroupProvider::restore_home` 普通模式读后清档、`WorldKernel` 接入权威时间轴）以及 8000 群规模内存/IO 压测（**W5**）。
- 本次交付未修改液态水系统、`game/planet/seed42` 正式发布包或任何旧存档。
