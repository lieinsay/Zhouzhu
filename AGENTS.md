# 开发约定

## 协作与文档按需读取

- 中文交流、汇报与提交；主仓默认直接在 `main` 做原子中文提交（不夹带无关改动），推送须经用户当次明确要求，保留历史备份分支。
- **按需查文档，不预读无关材料**：单文件局部小修直接看源码；确实需要全局基线、源码入口或设计定案时，查 [docs/README.md](docs/README.md) 按任务领域只读对应的 1～2 份文档。
- **禁扫历史滞留目录**：`docs/water-evidence/` 仅因旧脚本固定路径依赖保留；除非用户当次明确点名，禁止主动扫描、搜索或加载其中任何内容。已废弃/被替代的旧文档直接 `git rm` 移除（历史均留存于 Git），不再在工作树囤积归档副本。
- 用户在设计讨论中说“记录”时，主仓写入 `docs/design/DISCUSS-*.md`（子模块写入其 `docs/DISCUSS-*.md`），区分已定、讨论中与待验证。

## 编码、编译与验证

- 涉及 C++ 业务规则、Godot 节点集成、异步任务、输入解析、资源替换或生命周期时，先读 [zhouzhu-coding Skill](.agents/skills/zhouzhu-coding/SKILL.md)；源码目录分工见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md#源码目录)。
- 编码红线：MSVC 保持 `/utf-8`，Godot C++ 中文用 `U"..."` 或 `String::utf8(...)`（排查乱码看原始字节）；`res://` 与 `user://` 一律经 Godot `FileAccess` / `DirAccess`；新开发者工具同步补充 `src/developer/dev_manual.cpp`（`test_dev_manual` 校验）。
- **编译与调试**（涉及时先读 [docs/BUILD-RIDER.md](docs/BUILD-RIDER.md)）：复用 Rider 既有 VS2022 MSVC x64 + Ninja + Debug 的 `cmake-build-debug`，命令行构建前按 `rules.ninja` 实际 `msvc_deps_prefix` 字节匹配 `VSLANG`（当前本机英文前缀匹配 `1033`，中文匹配 `2052`）；不切换工具链，不终止用户 Rider/Godot 进程；确认 LFS 数据非指针文件再启动。
- **最小必要验证**：只运行与本次改动直接相关的检查，文档等低影响改动不编译不跑回归；游戏 E2E 优先无头顺序执行（带超时与退出码），新开可见窗口须先征得用户同意，且不重开用户关闭的窗口。

## 数据、场景与生成器边界

- **合理性优先**：生成器负责数据成因与初始状态，游戏负责还原与运行时演变；不倒推参数、不补造河宽/水量/地貌，缺失数据明确记录。聚落遵循「地形 > 合理 > 风格」，人力搬运限几十米，FeatureMap 按实际功能与验证记录。
- **折叠与展开**遵循[任意时刻等价原则](docs/design/DISCUSS-GLOBAL-SIMULATION-FOLDING-20261218.md#任意时刻等价)。相同初态、规则和输入下，状态、事件过程、对外影响与续算都须与持续展开一致。水系统开发见[液态水折叠验收](docs/design/DISCUSS-UNIFIED-WATER-V2-20261220.md#液态水折叠验收)。
- **涉及 `extern/skyisle-gen` 时**：先读子模块 `AGENTS.md` / `CLAUDE.md`、`docs/DESIGN-NOTES.md`、`docs/DATA-GUIDE.md` 并核对实际分支与提交；子模块旧文档不覆盖主仓撤回与契约边界（见 [docs/PROJECT-CONTEXT.md](docs/PROJECT-CONTEXT.md) 与 [docs/SEED42-RIVERS.md](docs/SEED42-RIVERS.md)）。
