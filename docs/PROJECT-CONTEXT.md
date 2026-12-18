# 项目长期上下文

> **按需查阅**：仅在需要确认项目最新基线、只读红线或历史禁区时阅读本文件；具体模块入口与设计细则请从 [文档总导航](README.md) 按领域直达。  
> 2026-10 ～ 2026-12-11 的早期试算、撤回恢复与旧样板逐日流水已完整归档至 [历史演进流水归档](archive/reports/PROJECT-CONTEXT-HISTORY-202610-12.md)（仅供考古，默认不读）。

---

## 一、当前已验收成果基线（2026-12-18）

- **代码基线**：主仓 `main @ d7d689c`（之后为文档归整提交），生成器子模块 `extern/skyisle-gen @ 9a3ea3f`（`heads/main`）。
- **正式只读发布包（严禁随意改动）**：`game/planet/seed42/` 保持只读零改动（6 剧情群 245 岛，默认出生点为 6068 岛 1 `(24790, -32330)` 朝西、第 85 日 07:30），详细契约见 [SEED42-RIVERS.md](SEED42-RIVERS.md)。
- **阶段一～六已封存基线（`ZIB1 v5` 独立样板，`Play-Body3D.cmd --phase6`）**：
  - 锁定基线主仓 `389dd9f` / 生成器 `12d1515`（`build/island-body-6068-phase6/island-1.zib`）。
  - 覆盖：宽深河湖连通与深潭、冲积岸坡与淡水 Beer-Lambert 光学、五层三维地质与通用成因 36 暗河/5 矿脉/8 浮石空腔（三组种子 42/7/2026 `check` 全零）、`ZIB1 v5` 无损分页与 80 m `< 50 ms` 瞬移、`VisitCache` 淘汰与全星 `5～10 GB` 容量闭环、`0.5 m` 规则 `HeightMapShape3D` 河岸流畅行走及 23/23 性能与容量门禁。
  - 全部不可退化硬指标已浓缩在 [动态水文定案第 0 节速查卡](design/DISCUSS-DYNAMIC-HYDRO-TERRAIN-SANDBOX-20261213.md#0-阶段一六已封存成果速查卡一页纸--不可退化基线)，无需重读旧过程档案。
- **运行时动态水文与大尺度地形联动已落地（独立样板 `Play-Body3D.cmd --hydro1` / `--hydro2`）**：
  - **一期全套（A0–A4、B1–B3、前置 D1、C1–C2、D2）**：伴生天然水文输入 `island-1.hydro`、纯 C++17 守恒 2D SWE 核心、`512 m @ 2 m` 三圈动态水面、32 m 亚格宏观水力表与双向 Reflux 守恒耦合、统一 `1:1` 物理钟（`86,400 s/日`，支持 `暂停/1×/5×/10×/36×/100×`）、F9 动态水工调试台、跨窗持久化存档（`ZHWS`）与离岛宏观续算。
  - **1.5 期、工具拆分与岛缘样板**：同源 SWE 稳态收敛缓存与原地唤醒、2 m 水柱驱动连通湿岸与退水湿痕、`M` 地图净化回归纯粹玩家舆图 + 独立 `F10` 全局水流观测图、岛缘 `hydro2` 样板与合批瀑布。
  - **二期全套（A1/A2/B1/B2，`d72003d..1d5c001`）**：轻量化四层宏观地形削除与三维地质剖露、剖面碰撞与贯穿云海天窗守恒排水、改地后集水/海拔产流重算与土岩库存守恒、地表与有限暗河双向水账及实岛削坝泄湖。
  - **2026-12-18 首轮水体视觉抛光（`597f9ce..5521fd3`）**：瀑布立体拱壳/垂落修补、晴天假水洼天气调制、湿岸质感收束、移窗三圈平滑、水下抬头光学（`cull_disabled`）及 F10 窗外陡坡噪点过滤。
- **美术与内容工坊基线**：
  - 2026-10-26 选定「精绘日式三维」（规范见 [ART-DIRECTION.md](ART-DIRECTION.md)），正式资源经独立入口写入 `game/art/bindings.json` 与 `game/art/model-bindings.json`（已完成 101 项图片/材质绑定与 18 项三维作者实体，含 VRoid CC0 人物蒙皮、工作服 v2 与 NPC 自然动作验收），工具与流程见 [CONTENT-STUDIO.md](CONTENT-STUDIO.md)。

---

## 二、当前活跃设计方向（`docs/design/`）

- **最优先施工入口**：[全尺度统一水体架构与性能边界](design/DISCUSS-UNIFIED-WATER-ARCHITECTURE-20261218.md)（S1–S4：统一水体光学 + 通用离床自由水流 `FreeFallStream` 与高崖雾帘 → 真实表土含水/下渗/水洼 → 浅层水井/L2 人类管网 → 温度相变/泥沙冲淤/溶解物/硬质岩石交互）。
- **全局跨系统底座**：[全局多尺度仿真与跨系统折叠规范](design/DISCUSS-GLOBAL-SIMULATION-FOLDING-20261218.md)（两层折叠、4 种运行态、4 类标准端口、`FieldGuard`、固态三态转换与 `DebrisPile`，全星保持 $O(1)$ 开销）。
- **延续参考与中长期备忘**：
  - [2026-12-17～18 实机巡检与中长期工程备忘](design/DISCUSS-LIVE-AUDIT-NOTES-20261217.md)（非水图元与聚落合批性能警报、110–350 m 崖壁着色器死区、实体块挖矿方向、交互小修与 `ObjectDB` 残留技术债）；
  - [统一物理冲击载荷与世界毁灭破坏讨论记录](design/DISCUSS-PHYSICAL-IMPACT-DESTRUCTION-20261215.md)（三期统一冲击载荷与四类受体破坏方向）；
  - [运行时动态水文定案与分期执行规范](design/DISCUSS-DYNAMIC-HYDRO-TERRAIN-SANDBOX-20261213.md)（阶段一～六红线速查卡、1:1 物理钟与 3B 四层架构原则）；
  - [生态环境与生物圈：按需求逐种添加生物](design/DISCUSS-ECOLOGY.md)（生态切片方法论定案，待具体物种立项时启用）。

---

## 三、不可逾越的历史边界与长期约定

### 已撤回与已停止边界（严禁恢复）
- **删除集水核（2026-10-05/06）**：已永久移除旧 C4 额外凝结供水、凝结热温泉与云雾林字段，以及整山核心供水/无雨量上限凝水等实验；干湿分布一律由气候与降水解释，不恢复旧机制。
- **停止旧河流 P00–P12（2026-10-20）**：该轮实现已撤回并封存于两仓 `codex/archive-rivers-water-20261020` 分支，不自动继续、合并或恢复（详情存档于 [RIVERS-WATER-STOPPED.md](archive/discussions/RIVERS-WATER-STOPPED.md)）。
- **历史备份分支**：`codex/backup-before-rollback-20261005` 等备份分支仅保留备查，不推送、不强推。

### 长期工作约定（精要）
- 中文交流；主仓默认直接在 `main` 做原子中文提交，推送须经用户当次明确授权；生成器开发前核对子模块与独立仓的实际分支及提交（递归更新可能出现 detached HEAD）。
- 数据与物理成因优先：生成器负责成因与初始状态，游戏负责还原与运行时演变；不倒推参数凑数值，不在游戏端补造河宽、水量或地貌。
- 构建与验证：Windows 沿用 Rider 既有 MSVC x64 + Ninja + Debug 的 `cmake-build-debug`，命令行前须按 `rules.ninja` 实际字节匹配 `VSLANG`（见 [BUILD-RIDER.md](BUILD-RIDER.md)）；只在必要范围内定向验证，可见游戏窗口须先征得用户同意，不终止用户会话。
- 业务红线：聚落营建遵循“地形 > 合理 > 风格”；人力搬运限几十米，远距离交由船/车/设施；新开发者工具同步更新 `src/developer/dev_manual.cpp` 并通过 `test_dev_manual`；导出包 `res://` / `user://` 经 Godot 文件接口读取；MSVC `/utf-8`，Godot C++ 中文使用 `U"..."` 或 `String::utf8(...)`。
- 历史线索边界：[Claude 导入归档](archive/claude-import/README.md) 及 `docs/archive/` 内旧架构、旧路径、旧参数和旧测试成绩不能当作现状或操作授权。
