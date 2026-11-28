# 明确的反应路径：业务结果与界面

适用于一次业务操作需要触发其他规则、提示、动画或界面刷新的情况。目标是让规则所在层、反应顺序和数据来源可查。

## 在 Zhouzhu 中应用

- 核心操作接收其需要的数据并返回操作结果；核心不持有 UI 或向场景层反向调用。相关业务规则留在其机制中，上层根据结果组织表现。
- 涉及多个数据对象的规则放到合适的共同机制，参考 [机制内聚](mechanism-cohesion.md)。编排层组织调用，不重复实现核心规则。
- 连续显示的库存、进度等状态读取权威模型；单次发生的事实可以作为结果传递。避免 UI 再保存一份会独立变化的业务状态。
- 输入、按钮、场景通知和资源就绪可以继续使用 Godot 信号与回调，将其视为引擎适配边界。保留已有正常连接；不因采用本案例批量改成直接调用，也不新增全局事件总线。
- 新增结果时核对每个实际反应点。C++17 可以使用结果枚举和 `[[nodiscard]]`，但是否采用要结合接口兼容性和既有编译检查。
- 信号连接、绑定与生命周期细节见 [Godot 适配](../godot-boundaries.md)。

## 项目锚点

- [Farm 的宿主就绪连接](../../../../../src/farming/farm.cpp)：异步宿主通知属于合法的框架边界。
- [Expedition](../../../../../src/interaction/expedition.cpp)：输入、地图和界面编排的现有调用路径。
- [recipes::craft](../../../../../src/items/recipes.h)：返回结果，由调用层展示原因。

来源：[Mellos Coding / Monster Hit](https://github.com/GuangminJu/mellos-coding/blob/1694bc84b259fdd8f54b91d3fad12e76bb2ae4e0/plugins/mellos-coding/examples/explicit-reactions/monster-hit/README.md)。本页为 Zhouzhu 适配笔记。
