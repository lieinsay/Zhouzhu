# water-evidence（硬路径滞留证据区 · 禁止 AI 主动扫描）

本目录仅保留 **4 个被测试或旧验证脚本直接硬读取** 的历史水域证据子目录，避免破坏既有测试与脚本路径：

- `20261128-unified-source/`：`tests/core_tests.cpp`（`test_dev_manual`）直接打开校验 `island-review.html`
- `20261124-regional-valley/`、`20261126-world-shores/`：`tools/river-roam/prepare.py` 硬读取
- `20261202-terrain-shapes/`：`tools/terrain-sample/` 与 `tools/terrain-view/` 多份校验脚本硬读取

其余 13 个无代码硬引用的纯历史证据子目录已通过 `git mv` 归档至 [../archive/evidence/water-evidence/](../archive/evidence/water-evidence/)。

**除非用户明确点名查阅，AI 禁止主动扫描或加载本目录。**
