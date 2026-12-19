# 周渚文档总导航

> **核心原则：没有“无论做什么都必须通读”的文档。**
> 单文件局部修改、常规 Bug 修复或明确的小改动直接看对应源码即可；仅在任务确实需要全局基线、源码入口或设计定案时，按下表**按域按需只加载对应的 1～2 份文档**，避免浪费人脑与 AI 上下文。

---

## 一、按任务领域路由（按需查阅）

| 当前要做什么 | 只读哪份文档 |
| :--- | :--- |
| 核对项目最新成果基线、只读红线与历史禁区 | [PROJECT-CONTEXT.md](PROJECT-CONTEXT.md) |
| 定位某个子系统的 C++ 源码目录、状态归属与定向测试组 | [ARCHITECTURE.md](ARCHITECTURE.md) |
| Windows Rider / CMake / Ninja 编译调试、LFS 拉取或依赖前缀排查 | [BUILD-RIDER.md](BUILD-RIDER.md) |
| **水体统一重构（当前主线 V2：河流水力统一、L0/L1 折叠、在途自由水、统一渲染与高倍速）** | **现行 V2 定案：[DISCUSS-UNIFIED-WATER-V2-20261220.md](design/DISCUSS-UNIFIED-WATER-V2-20261220.md)** · 原始愿景：[DISCUSS-UNIFIED-WATER-ARCHITECTURE-20261218.md](design/DISCUSS-UNIFIED-WATER-ARCHITECTURE-20261218.md)（旧 S1 方案：[DISCUSS-WATER-S1-PLAN-20261219.md](design/DISCUSS-WATER-S1-PLAN-20261219.md)） |
| **跨系统架构与性能优化（全星 $O(1)$ 多尺度折叠、4 类端口、`FieldGuard`、固态三态与 `DebrisPile`）** | [DISCUSS-GLOBAL-SIMULATION-FOLDING-20261218.md](design/DISCUSS-GLOBAL-SIMULATION-FOLDING-20261218.md) |
| 查阶段一～六不可退化基线速查卡、统一 1:1 物理钟与二期 3B 四层地质边界 | [DISCUSS-DYNAMIC-HYDRO-TERRAIN-SANDBOX-20261213.md](design/DISCUSS-DYNAMIC-HYDRO-TERRAIN-SANDBOX-20261213.md) |
| 规划三期统一物理冲击载荷、万物毁灭破坏或极端水跃破碎表现 | [DISCUSS-PHYSICAL-IMPACT-DESTRUCTION-20261215.md](design/DISCUSS-PHYSICAL-IMPACT-DESTRUCTION-20261215.md) |
| 查中长期实机工程备忘（非水图元/聚落合批警报、110–350 m 崖壁死区、未来挖矿方向、交互小修） | [DISCUSS-LIVE-AUDIT-NOTES-20261217.md](design/DISCUSS-LIVE-AUDIT-NOTES-20261217.md) |
| 启动未来“按需求逐种添加生物”的生态切片讨论 | [DISCUSS-ECOLOGY.md](design/DISCUSS-ECOLOGY.md) |
| 美术风格规范（精绘日式三维）、物品图标与三维预览约束 | [ART-DIRECTION.md](ART-DIRECTION.md) |
| 内容工坊启动、资产库、正式美术绑定与实体模型版本管理 | [CONTENT-STUDIO.md](CONTENT-STUDIO.md)（脚本配套数据在 `art-assets/`） |
| 核对正式只读发布包 `game/planet/seed42` 与 6068 开局契约 | [SEED42-RIVERS.md](SEED42-RIVERS.md) |
| 修改地形/水文生成器算法或数据契约（`extern/skyisle-gen`） | 先看子模块 [CLAUDE.md](../extern/skyisle-gen/CLAUDE.md)、[DESIGN-NOTES.md](../extern/skyisle-gen/docs/DESIGN-NOTES.md) 与 [DATA-GUIDE.md](../extern/skyisle-gen/docs/DATA-GUIDE.md) |

---

## 二、目录结构与访问边界

```text
docs/
├── README.md                 # 本导航页
├── PROJECT-CONTEXT.md        # 现行成果基线与长期约定（精简高信噪比）
├── ARCHITECTURE.md           # 源码目录分工、核心模块入口与定向测试清单
├── BUILD-RIDER.md            # Windows Rider / MSVC / Ninja 构建与排错
├── ART-DIRECTION.md          # 美术规范 v1
├── CONTENT-STUDIO.md         # 内容工坊与正式美术绑定说明（test_dev_manual 校验）
├── SEED42-RIVERS.md          # 正式只读发布包 seed42 与 6068 开局契约
├── design/                   # B 档：现行有效设计定案、路线图与长期备忘（新讨论默认落此处）
├── art-assets/               # 美术工具脚本直接读写的配套数据与阶段记录（按需）
├── water-evidence/           # 【禁止 AI 主动扫描】仅因测试/旧脚本硬路径依赖滞留的 4 个证据子目录
└── archive/                  # 【禁止 AI 主动扫描】历史归档与考古证据
    ├── plans/                # 已完结/已停止的历史阶段计划
    ├── discussions/          # 已停止的七层水文讨论、已封存的阶段一～六记录等
    ├── reports/              # 2026-10～12-11 历史试算报告、旧盘点与切出的流水档案
    ├── evidence/             # 历史 JSON 快照、截图、旧河流动画与旧探针脚本
    └── claude-import/        # 2026-10-09 导入的 Claude 历史记忆归档
```

---

## 三、AI 检索禁区（强制边界）

- **`docs/archive/` 与 `docs/water-evidence/` 仅供考古追溯**：除非用户在当次对话中明确点名查阅其中某个文件或历史事件，**AI 禁止主动遍历、搜索或加载这两个目录下的任何内容**，严禁将过期的旧参数、旧测试成绩或已撤回方案当作现行事实。
- 新增主仓设计讨论记录默认写入 `docs/design/DISCUSS-*.md`，写明「用户已定 / 仍在讨论 / 待验证」；已完成或被新架构替代的旧文档应及时通过 `git mv` 移入 `docs/archive/`。
