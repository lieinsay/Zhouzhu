# 纯函数核心：计算与状态持有者

适用于生长、移动、计价、几何计算，以及相同规则需要被多个场景、预测或批量处理复用的情况。

## 在 Zhouzhu 中应用

- 将可以独立计算的一步表达为明确输入到结果的函数。时间增量、规则、必要查询或随机源由持有者提供，不在计算内部读取 Godot 全局状态。
- 状态、何时执行、何时停止和何时展示交给当前所有者。不要为复用一个计算复制整套 Node，也不把每个有状态模型都强行改成无状态。
- 预测使用相同计算和合适的数据副本/快照；不要先修改真实游戏再撤销来得到预览。大数据复制成本需结合实际路径判断。
- 保持单位、精度、随机序列及既有数据契约。案例中的一维运动、整数步长只是示意，不能成为物理模型或地形公式的替代品。
- 复用现有核心模块和地面查询接口。纯核心不引入 Godot 头；需要引擎对象的转换与场景应用留在适配层。
- 将新行为放进对应的核心检查。选择能够观察业务差异的检查，而不是复制函数表达式作为断言。

## 项目锚点

- [FarmModel](../../../../../src/farming/farm_model.h)：`growth_rate`、`survey_plot` 与持有地块状态的模型。
- [FlightModel](../../../../../src/ships/flight_model.h)：查看当前飞行计算及输入契约。
- [CMake 核心源文件与测试目标](../../../../../CMakeLists.txt)：核对模块边界和现有验证入口。

来源：[Mellos Coding / Unit Move](https://github.com/GuangminJu/mellos-coding/blob/1694bc84b259fdd8f54b91d3fad12e76bb2ae4e0/plugins/mellos-coding/examples/functional-core/unit-move/README.md)。本页为 Zhouzhu 适配笔记。
