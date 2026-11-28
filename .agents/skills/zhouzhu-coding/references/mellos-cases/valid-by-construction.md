# 构造与生命周期：明确可用条件和借用关系

适用于普通业务对象的必需依赖、可选对象、资源获取、跨帧借用以及阶段切换。

## 在 Zhouzhu 中应用

- 普通 C++ 业务对象在获得必需依赖后尽量即可使用。可失败的获取在边界返回成功对象或错误，避免让调用方反复猜测是否完成初始化。
- 先区分真正必需的依赖、业务上可选的对象、引擎尚未装配的连接和可以显式重置的服务。合法的空值、默认构造和初始化阶段不因案例偏好而被全部删除。
- Godot Node 的导出属性、树连接与异步宿主就绪不属于普通构造合同，按 [Godot 适配](../godot-boundaries.md) 的生命周期处理，保留必要的就绪检查和信号。
- 引用表达必需借用的前提是被引用者寿命足够长；跨帧、卸载和场景切换需要实际证明。把裸指针改成引用不会自动解决悬空问题。
- 新阶段可以通过新对象与作用域表达；若当前系统通过重入或复用对象保留身份，则先核对其外部合同，避免仅为形式一致而重建 Node。
- 结果判断与对象结束由合适的持有者协调，参考 [多状态与条件](multi-state.md)。资源和后台任务的结束按实际所有权清理，不根据一个完成标志推断所有访问已经结束。

## 项目锚点

- [FarmModel 的地面借用](../../../../../src/farming/farm_model.h)：查询对象与数据持有者的寿命关系。
- [Farm](../../../../../src/farming/farm.cpp)：Node 装配与宿主异步就绪的例外。
- [GroupWorld](../../../../../src/world/world.cpp)：卸载前排空任务及释放通道的实际路径。

来源：[Mellos Coding / Online Match](https://github.com/GuangminJu/mellos-coding/blob/1694bc84b259fdd8f54b91d3fad12e76bb2ae4e0/plugins/mellos-coding/examples/valid-by-construction/online-match/README.md)。本页为 Zhouzhu 适配笔记。
