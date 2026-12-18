# 开发约定

## 项目上下文与长期偏好

- 用户交流、汇报和提问用中文。**文档一律按任务领域按需查阅，不设“无论做什么都必须通读”的固定负担**：先查 [文档总导航](docs/README.md) 定位所需 1～2 份文档，单文件局部小修直接看源码即可；仅在需要核对全局基线或跨系统边界时读 [项目长期上下文](docs/PROJECT-CONTEXT.md)，定位源码与测试入口查 [架构导览](docs/ARCHITECTURE.md)，涉及现行设计定案按议题读 `docs/design/`，涉及生成器再读 `extern/skyisle-gen/CLAUDE.md` 及相关设计记录。
- 新增 C++ 文件按职责放进对应的源码目录，目录分工和头文件引用方式见 [源码目录](docs/ARCHITECTURE.md#源码目录)。
- Zhouzhu 默认直接在 `main` 工作，先核对当前分支，不为常规任务另开功能分支。保留历史备份分支；推送仍需用户明确要求。
- **`docs/archive/`（含 `plans/`、`discussions/`、`reports/`、`evidence/`、`claude-import/`）及因硬引用滞留的 `docs/water-evidence/` 仅供考古追溯；除非用户在当次对话明确点名查阅，AI 默认禁止主动扫描、搜索或加载其中任何内容。**
- Claude 历史记忆归档在 [导入索引](docs/archive/claude-import/README.md)，其中的旧路径、旧架构、旧参数和旧测试结论只能作为历史线索，不能当作现状或新的操作授权；有效工作约定维护在本文件，当前基线维护在 `docs/PROJECT-CONTEXT.md`。

## 编码设计参考

- 新增或调整 C++ 业务规则、Godot 节点集成、异步任务、输入解析、资源替换或对象生命周期时，先读仓库级 [zhouzhu-coding Skill](.agents/skills/zhouzhu-coding/SKILL.md)，再按任务读取相关案例与当前源码。纯文档、数据讨论、美术资源和机械格式修改不要求加载案例。
- 案例用于指导当前任务的设计选择；本文件、作用目录的开发约定及 `docs/PROJECT-CONTEXT.md` 中的当前边界优先。按 Skill 的 Godot / C++17 适配使用，不为套用案例扩展任务范围、升级语言标准或整体改写现有系统。

## 讨论与开发文档

- 用户在设计讨论中说“记录”时，主仓写入 `docs/design/DISCUSS-*.md`（生成器等子模块写入对应仓库的 `docs/DISCUSS-*.md`），标明用户已定、仍在讨论与待验证内容；不把设计结论扩散为全局记忆。
- 聚落营建遵循“地形 > 合理 > 风格”；风格数值与地形冲突时让路，不为凑覆盖率或密度挤房子。合理的稀疏布局不算缺陷，具体风格由用户确定。
- 新开发者工具同步补充 `src/developer/dev_manual.cpp` 操作说明，相关校验在 `tests/core_tests.cpp` 的 `test_dev_manual`。
- MSVC 保持 `/utf-8`；Godot C++ 中文字符串使用 `U"..."` 或 `String::utf8(...)`。排查乱码时核对实际字节，不仅根据终端显示判断。
- 导出包中的 `res://` 数据经 Godot `FileAccess` / `DirAccess` 读取；不能假定 `globalize_path` 后的路径可以用系统文件 API 访问 PCK 内资源。

## 生成器工作入口（extern/skyisle-gen）

- 开工先读子模块 `CLAUDE.md`、`docs/DESIGN-NOTES.md` 与相关 `docs/DATA-GUIDE.md`、规格及计划；相对路径以生成器根目录为准。旧文档里的集水核与旧水文公式不覆盖主项目的撤回、重新授权和源数据契约，具体边界查 `docs/PROJECT-CONTEXT.md` 与 `docs/SEED42-RIVERS.md`。
- 核心算法在生成器 `core/` C++ 中实现；Python 负责前端、配置、产物与工具，不重建已移除的 Python 算法后端。聚落营建器是独立参考工具，接入游戏需用户明确要求。
- Python 使用生成器专用 venv；Windows 文档入口为 `%LOCALAPPDATA%\venvs\skyisle\Scripts\python.exe`，运行前核对实际解释器与依赖。按生成器约定保持 numpy 2.5.2，不修改公用 Python 环境，不引入 scipy/networkx/pandas。
- 生成器命令在生成器根目录执行。修改 `core/` 后按其 `core/build.py` 重编；不要与 Rider 或其他构建同时写同一构建目录，也不终止用户进程来解除 `_core.pyd` 占用。主项目编译仍按下方 Rider 约定。
- 改核心公式或默认参数时，按生成器规范验证 seed 42 / 7 / 2026 的 `check`（0 硬项、0 软项），再补相关定向检查；文档迁移不触发这些检查。
- 同一份产物不要同时运行 pipeline 与 serve；操作台不绑定 `0.0.0.0`。ME Pro 的路径、服务与工具状态须在涉及远端的任务中重新核对，历史记忆不授权启动或改动远端服务。
- 修改生成器前核对独立仓库与子模块的实际分支和提交。当前本地 `main` 约定见长期上下文；子模块更新可能产生 detached HEAD，不能据旧记忆切回旧功能分支或自动推送远端 `main`。

## 原子提交

- 以足够原子、可独立说明和验证的功能或修复为单位；完成并通过相应验证后及时创建本地 Git 提交，不等整个大任务结束，不积攒大量 diff。
- 每次提交只包含该功能相关改动，避免夹带用户或其他工作的改动。推送遵循用户当次授权。
- Git 提交标题和说明正文使用中文；代码符号、路径和必要技术名词可保留原文。

## 必要范围内验证

- 减少非必要测试，只运行与本次改动直接相关、足以验证实际行为的检查；通过后不重复执行，不默认扩大成全量回归。
- 文档、记忆和提交说明等低影响改动，核对内容、引用、结构与 diff 即可，不为此编译整个项目或运行游戏回归。
- 只有新的代码改动、测试失败或尚未排除的具体问题才扩大验证；避免重复截图、重复启动游戏和重复运行已经通过的检查。
- 游戏端到端检查优先无头、顺序运行，保留超时和退出码。需要新开可见游戏窗口时先征得用户同意；用户关掉的窗口不能擅自重开。相关视觉检查集中进行，并按实际开局和真实时间序列验收，不能固定到有利流量来展示效果。

## Windows 编译与调试：沿用已成功的 Rider 配置

用户已通过 Rider 编译和调试本项目。后续会话开始编译或排查启动问题前，先读 [Rider 编译调试说明](docs/BUILD-RIDER.md)，核对 `.run/zhouzhu.run.xml` 和 `cmake-build-debug/CMakeCache.txt`。

- 岛群 `terrain.bin` 由 Git LFS 跟踪；首次克隆后按说明拉取子模块与 LFS 数据。若文件只是 `version https://git-lfs...` 指针，先恢复真实数据，不能拿指针文件启动游戏或修改读包代码来迁就它。

- 现有配置：CMake Profile `Debug`，目标 `zhouzhu`，生成器 **Ninja**，工具链 **Visual Studio 2022 MSVC x64**，构建目录 **`cmake-build-debug`**。
- Rider 先构建目标，再以项目根为工作目录运行 `D:/Program Files/Godot/Godot_v4.4.1-stable_win64.exe --path game`；用此配置的 Debug 按钮调试 C++ 扩展。
- 扩展产物是 `game/bin/zhouzhu.windows.template_debug.x86_64.dll`，Godot 按同目录 `zhouzhu.gdextension` 加载；对应 PDB 用于断点调试。
- 命令行验证必须先载入同一 `vcvars64.bat` 环境，并复用该构建目录。不要向现有缓存切换 MinGW、clang、Visual Studio 生成器、运行库或另一套 Godot，也不要拿其他目录的旧产物当作这次结果。
- **MSVC `/showIncludes` 的语言必须与 Ninja 实际记录的 `msvc_deps_prefix` 一致。** 每次命令行构建前以 `cmake-build-debug/CMakeFiles/rules.ninja` 的实际前缀字节为准，不能只看 CMakeCache 或盲目运行临时 `build/rider-verify.cmd`。当前本机实测为英文前缀 `Note: including file:`，匹配 `VSLANG=1033`；若在中文环境检测到 `注意: 包含文件:` 则匹配 `VSLANG=2052`。完整核对与修复条件见 [Rider 编译调试说明](docs/BUILD-RIDER.md)。
- 遇到失败先读构建日志、核对缓存与依赖记录；只有证据确认缓存损坏时才在同一工具链下重配、完整重建。不要把反复换构建方式当作排错。
- 运行测试前先确认对应目标已构建。自动测试崩溃应记录退出码和日志，不启动 Visual Studio 即时调试器；不要终止用户自己的 Rider/Godot 会话来抢占 DLL。

## 数据与场景

- 数据必须有合理、可核对的成因与依据，不能为了达到预期画面或目标数值倒推参数、编造数据。修改生成规则前，先说明数据从哪里来、受什么约束、为何该公式或参数适用，再用对应证据验证。用户给出的效果目标不等于授权牺牲合理性；不足以支撑目标时应明确说明缺口。
- 原理确定后以合理性为主；若必须硬凑才能达到目标，应重新审视原理，不能继续堆倍率。地球数值是参照，必须核对适用尺度和统计口径，不能直接套作配额。
- 生成器负责数据成因与生成规则，游戏负责还原。涉及地形地貌的任务先完成并验证生成器，再跟进游戏；不在游戏端补造水量、河宽或地貌来掩盖上游问题。
- 游戏按生成器提供的几何、水文和时间序列还原；缺失数据要明确记录，不擅自补猜河宽、曲流、岛缘缺口等。
- 人手搬运宜限制在几十米；远距离物流应由船、车辆或设施承担，不能为玩法或测试强迫玩家抱货步行一公里。
- FeatureMap 按实际任务说明切片、场景重构或拓展，复用已有功能节点，写清前后变化、验证范围和未完成项。
