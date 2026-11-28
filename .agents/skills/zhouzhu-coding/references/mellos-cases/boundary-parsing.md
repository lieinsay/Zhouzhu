# 边界解析：外部内容进入程序

适用于配置、存档、工具输出和生成器产物的读取。目标是在输入边界区分“读取/解析失败”与“可以交给内部计算的数据”。

## 在 Zhouzhu 中应用

- 读取介质与解析内容分开：Godot 适配层负责 `res://`、`user://` 等路径，纯解析函数处理文本或字节。PCK 的约束见 [Godot 适配](../godot-boundaries.md)。
- 核对格式版本、字段含义、单位和集合长度等真实契约；返回能够定位文件、键或记录的错误。缺失的源数据按项目契约表达，不推算一个看似合理的值补上。
- 在局部结果中完成可能失败的解析，再交给持有者。若已有接口通过输出参数返回结果，先查清失败时是否允许部分写入；需要保持旧值的重载同时参考 [事务式更新](transactional-update.md)。
- 内部逻辑依赖已建立的约束，避免每层重复检查同一个已确认事实。运行时可变的事实、索引边界和借用寿命仍按实际需求检查，不能用“一次验证”消除这些检查。
- 保留可追溯的错误原因。项目已有 `bool + r_error` 接口时可以继续使用；不要为模仿案例引入 C++23 的 `std::expected`。

## 项目锚点

- [GenConfig 与 parse_gen_config](../../../../../src/generation/gen_config.h)：生成器配置文本到核心配置。
- [WorldSession](../../../../../src/world/world_session.h)：存档配置和场景切换输入。
- [AGENTS.md 的文件与数据约定](../../../../../AGENTS.md)：导出包读取和生成器数据边界。

以上是查阅入口，修改前阅读实际解析实现与调用方，核对当前格式和失败语义。

来源：[Mellos Coding / Server Config](https://github.com/GuangminJu/mellos-coding/blob/1694bc84b259fdd8f54b91d3fad12e76bb2ae4e0/plugins/mellos-coding/examples/boundary-parsing/server-config/README.md)。本页为 Zhouzhu 适配笔记。
