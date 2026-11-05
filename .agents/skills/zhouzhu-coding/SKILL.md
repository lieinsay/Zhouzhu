---
name: zhouzhu-coding
description: "在 Zhouzhu 设计或修改 C++ 业务规则、Godot 节点集成、异步任务、输入解析、资源替换及对象生命周期时，按相关案例选择实现，适配 C++17 和现有开发约定。纯文档、世界设定讨论、美术资源和机械格式修改不加载案例。"
---

# 州渚编码设计

将 Mellos Coding 的设计案例用于 Zhouzhu 的新功能和局部改动。优先复用项目已有的纯算法、场景适配和任务调度边界。

## 使用边界

- 从仓库 [AGENTS.md](../../../AGENTS.md) 和 [当前项目上下文](../../../docs/PROJECT-CONTEXT.md) 确认工作范围。涉及生成器时，继续遵循其目录内的开发约定；本技能不取代这些入口。
- 项目规则和当前任务要求优先于案例建议。已有代码只是定位锚点，修改前核对实际实现及调用方；案例不构成额外功能、参数迁移或大范围重构的授权。
- 保持项目的 C++17、命名风格和既有构建方式。涉及引擎生命周期、线程或资源时，读取 [Godot 与 C++17 适配](references/godot-boundaries.md) 的相关部分。

## 按任务读取案例

先选择下表中与本次改动直接相关的案例，阅读本地笔记和其中指向的项目源码，再决定实现。组合任务可以选择多项；跨模块设计确实涉及全部主题时才通读八项。日常任务不以通读全部案例作为开工条件。

| 本次要解决的问题 | 读取的案例 |
|---|---|
| 配置、存档、文件、工具输出或生成器包进入程序 | [边界解析](references/mellos-cases/boundary-parsing.md) |
| 输入事件、业务结果、任务反馈与界面反应如何衔接 | [明确的反应路径](references/mellos-cases/explicit-reactions.md) |
| 农田、移动、计价等计算复用、预测或批量执行 | [纯函数核心](references/mellos-cases/functional-core.md) |
| 合成、交易、货物转移等操作同时修改多份状态 | [机制内聚](references/mellos-cases/mechanism-cohesion.md) |
| 进度、多个完成条件、互斥阶段或重入 | [多状态与条件](references/mellos-cases/multi-state.md) |
| 后台生成、流式加载、任务取消与结果接收 | [所有权转移](references/mellos-cases/ownership-transfer.md) |
| 重载配置、替换资源、切换已持有的数据 | [事务式更新](references/mellos-cases/transactional-update.md) |
| 对象构造、可选依赖、借用关系或作用域结束 | [构造与生命周期](references/mellos-cases/valid-by-construction.md) |

常见组合：配置重载读取“边界解析 + 事务式更新”；异步资源替换读取“所有权转移 + 事务式更新”；核心操作触发 UI 更新读取“机制内聚 + 明确的反应路径”。

## 落到项目中

- 新计算优先进入现有纯算法模块；Godot 节点负责引擎输入、数据转换、场景应用与界面编排。保持当前数据契约和单位，不能用案例的示意规则替换业务规则。
- 普通 C++ 对象尽量显式表达依赖；Godot 节点按引擎生命周期工作。保留引擎和界面边界的信号、回调及合法的可选对象。
- 后台工作沿用已有任务池与所有权约定。按当前类型的实际保证设计失败处理，不能把加上 `noexcept` 当作提交必定成功的证明。
- 验证遵循 `AGENTS.md` 的必要范围原则：纯算法走对应核心检查，引擎集成走相关检查；文档和技能说明修改只核对结构、内容与引用。构建操作仍从仓库的 Rider 说明进入。

## 案例来源与维护

案例思想来源于 [GuangminJu/mellos-coding](https://github.com/GuangminJu/mellos-coding/tree/1694bc84b259fdd8f54b91d3fad12e76bb2ae4e0)，参考版本固定为 `1694bc84b259fdd8f54b91d3fad12e76bb2ae4e0`。

本地案例是面向 Zhouzhu 的中文改写与适配笔记，不是上游源码镜像；外链用于追溯，日常使用无需下载或执行上游插件。上游要求编码前阅读所有案例，本技能有意改成按任务读取。更新案例时同时核对项目锚点、引擎边界和固定来源，不自动跟随上游 `main`。
