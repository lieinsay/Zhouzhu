# 周渚文档总导航

> **核心原则：没有“无论做什么都必须通读”的文档。**
> 单文件局部修改、常规 Bug 修复或明确的小改动直接看对应源码即可；仅在任务确实需要全局基线、源码入口或设计定案时，按下表**按域按需只加载对应的 1～2 份文档**，避免浪费人脑与 AI 上下文。

---

## 一、按任务领域路由（按需查阅）

| 当前要做什么 | 只读哪份文档 |
| :--- | :--- |
| 核对项目最新成果基线、只读红线与历史禁区 | [PROJECT-CONTEXT.md](PROJECT-CONTEXT.md) |
| **州渚系统管理台、三个独立系统的统一入口、启动组合和新系统接入** | [使用与接入手册](../tools/system-hub/README.md) |
| **自然世界生成器、岛体承载、群间距与版本验收** | [操作手册](NATURAL-WORLD-GENERATOR.md) · [生成原理](NATURAL-WORLD-GENERATOR.md#生成原理) · [实测结果与切换判断](NATURAL-WORLD-GENERATOR.md#实测结果与切换判断) |
| **P3 本机调试台、网页与命令行、液态水双轨实验和重启重放** | [P3 调试台与验收交接](design/P3-LAB-20261224.md) |
| **P2 液态水静态库、合成槽、实岛无头验收与 ZHWS 续算** | [P2 独立运行与交接](design/P2-LIQUID-WATER-20261224.md) |
| **P1 自然生成器、逐岛供水制包、独立读包与 P2 交接** | [P1 验收报告](design/P1-NATURAL-GENERATOR-20261223.md) |
| **第一阶段 P0 基准、遗留改动去留、拆库顺序与液态水交接** | [第一阶段计划与验收](design/DISCUSS-PHASE1-DEVELOPMENT-20261223.md) |
| **世界模块、自然生成与运行时分工、总服务和可选折叠** | [世界模块架构](design/DISCUSS-WORLD-MODULE-ARCHITECTURE-20261223.md) |
| **世界数据管理系统、三层身份、存档可靠性与 W0 现状基准** | [世界数据管理定案与 W0 基准](design/DISCUSS-WORLD-DATA-MANAGEMENT-20261225.md) |
| **世界数据管理独立服务（静态库、CLI、HTTP 控制台与验收交接）** | [世界数据管理独立服务交付](design/WORLD-DATA-SERVICE-DELIVERY-20261225.md) |
| **全系统通用模块存档与序列化/反序列化接入规范（含液态水示例）** | [通用模块持久化契约](design/MODULE-PERSISTENCE-CONTRACT-20261225.md) |
| **独立与联合调试台、实验复现、资源库、性能与 AI 操作** | [调试台规范](design/DISCUSS-LAB-FRAMEWORK-20261223.md) |
| 定位某个子系统的 C++ 源码目录、状态归属与定向测试组 | [ARCHITECTURE.md](ARCHITECTURE.md) |
| Windows Rider / CMake / Ninja 编译调试、LFS 拉取或依赖前缀排查 | [BUILD-RIDER.md](BUILD-RIDER.md) |
| **纯容器液态水底盘、十年毫秒级快进压测与跨系统可折叠开发范式（首个样板）** | [DISCUSS-CONTAINER-FOLDING-TEMPLATE-20261224.md](design/DISCUSS-CONTAINER-FOLDING-TEMPLATE-20261224.md) |
| **纯容器液态水正式接入游戏（两层解耦、`world_compose` 轻量化 DOD、单写多读 2PC 与 6068-1 零旧水样板岛）** | [DISCUSS-CONTAINER-WATER-GAME-INTEGRATION-20261225.md](design/DISCUSS-CONTAINER-WATER-GAME-INTEGRATION-20261225.md) |
| **水体统一重构（当前主线 V2：河流水力统一、L0/L1 折叠、在途自由水、统一渲染与高倍速）** | **现行 V2 定案：[DISCUSS-UNIFIED-WATER-V2-20261220.md](design/DISCUSS-UNIFIED-WATER-V2-20261220.md)** · 愿景与 `WaterParcel` 扩展参考：[DISCUSS-UNIFIED-WATER-ARCHITECTURE-20261218.md](design/DISCUSS-UNIFIED-WATER-ARCHITECTURE-20261218.md) |
| **折叠、按需展开、离岛追算与存读一致性** | [全局任意时刻等价原则](design/DISCUSS-GLOBAL-SIMULATION-FOLDING-20261218.md#任意时刻等价) · [纯容器底盘与十年快进范式](design/DISCUSS-CONTAINER-FOLDING-TEMPLATE-20261224.md) · [液态水折叠验收](design/DISCUSS-UNIFIED-WATER-V2-20261220.md#液态水折叠验收) |
| **远期可选扩展 · 河流绕石水流、漂木轨迹与乱石河段变流（非首版底盘门槛）** | [绕石水流与漂木验收](design/DISCUSS-UNIFIED-WATER-V2-20261220.md#绕石水流与漂木验收) |
| **跨系统仿真、4 类端口、`FieldGuard`、固态三态与 `DebrisPile`** | [全局多尺度仿真与跨系统折叠规范](design/DISCUSS-GLOBAL-SIMULATION-FOLDING-20261218.md) |
| **世界计算折叠观测服务（人 + AI 共用、样板岛/全星通用、纯只读快照与瓶颈归因、M1～M3 路线）** | [DISCUSS-FOLD-OBSERVABILITY-SERVICE-20261221.md](design/DISCUSS-FOLD-OBSERVABILITY-SERVICE-20261221.md) |
| 查阶段一～六不可退化基线速查卡、统一 1:1 物理钟与二期 3B 四层地质边界 | [DISCUSS-DYNAMIC-HYDRO-TERRAIN-SANDBOX-20261213.md](design/DISCUSS-DYNAMIC-HYDRO-TERRAIN-SANDBOX-20261213.md) |
| 规划三期统一物理冲击载荷、万物毁灭破坏或极端水跃破碎表现 | [DISCUSS-PHYSICAL-IMPACT-DESTRUCTION-20261215.md](design/DISCUSS-PHYSICAL-IMPACT-DESTRUCTION-20261215.md) |
| 查中长期实机工程备忘（非水图元/聚落合批警报、110–350 m 崖壁死区、未来挖矿方向、交互小修） | [DISCUSS-LIVE-AUDIT-NOTES-20261217.md](design/DISCUSS-LIVE-AUDIT-NOTES-20261217.md) |
| 人类影响解耦、统一设施/房间模型与聚落演化 | [DISCUSS-HUMAN-SETTLEMENT-ARCHITECTURE-20261222.md](design/DISCUSS-HUMAN-SETTLEMENT-ARCHITECTURE-20261222.md) |
| **统一资产管理台（2D / PBR 材质 / 3D 模型 / 音频，支持局域网与免费资产拼装）** | [tools/asset-hub/README.md](../tools/asset-hub/README.md) |
| 旧版内容工坊说明（仅因 `test_dev_manual` 暂保留，日常资产管理请用上方资产台） | [CONTENT-STUDIO.md](CONTENT-STUDIO.md) |
| 核对正式只读发布包 `game/planet/seed42` 与 6068 开局契约 | [SEED42-RIVERS.md](SEED42-RIVERS.md) |
| 确认现有生成器、旧子模块版本与 Hydro2 样板来源 | [P0 输入与生成路径](design/DISCUSS-PHASE1-DEVELOPMENT-20261223.md#输入与生成路径)。旧子模块已移出工作树，按仓库约定从指定提交查阅原文 |

---

## 二、目录结构与访问边界

```text
docs/
├── README.md                 # 本导航页
├── PROJECT-CONTEXT.md        # 现行成果基线与长期约定（精简高信噪比）
├── ARCHITECTURE.md           # 源码目录分工、核心模块入口与定向测试清单
├── BUILD-RIDER.md            # Windows Rider / MSVC / Ninja 构建与排错
├── CONTENT-STUDIO.md         # 旧版内容工坊说明（暂留供 test_dev_manual 校验）
├── SEED42-RIVERS.md          # 正式只读发布包 seed42 与 6068 开局契约
├── design/                   # B 档：现行有效设计定案、路线图与长期备忘（新讨论默认落此处）
└── water-evidence/           # 【禁止 AI 主动扫描】仅因旧工具脚本硬路径依赖滞留的 4 个数据目录
```

---

## 三、AI 检索边界与旧文档清理约定

- **`docs/water-evidence/` 禁止主动扫描**：除非用户在当次对话中明确点名查阅其中某个文件，**AI 禁止主动遍历、搜索或加载该目录下的任何内容**（根目录 `.rgignore` 已同步屏蔽）。
- 新增主仓设计讨论记录默认写入 `docs/design/DISCUSS-*.md`，写明「用户已定 / 仍在讨论 / 待验证」；**已完成或被新架构替代的旧文档直接 `git rm` 移除**（完整历史由 Git 提交与备份分支保留），不再在工作区囤积过期设计稿。
