# 事务式更新：准备完成再替换

适用于替换已持有的配置、资源、容器布局或加载结果。先确认失败后应保留什么，再划定允许改变状态的提交点。

## 在 Zhouzhu 中应用

- 在旧状态仍可用时完成校验和本地准备，准备失败返回明确原因。只有新状态满足实际契约后，才替换持有者的当前状态。
- C++17 的局部值、移动与交换足以表达这一流程。核对涉及类型、分配器和操作本身是否真的不会失败；仅添加 `noexcept` 并不能使可失败操作安全。
- 上游使用 `consteval` 检查字面量的写法不能直接进入本项目。运行时资源名和文件内容在实际边界处理；用 C++17 支持的类型与检查保留同等业务保证。
- Node 安装、资源加载、物理更新及文件写入含有外部副作用，不自然等于一次内存交换。划清准备和应用阶段，明确已发生副作用的失败处理；不宣称未实现的回滚或原子性。
- 多对象操作先确定其共同不变量，参考 [机制内聚](mechanism-cohesion.md)。对于明确允许部分完成的接口，遵守其现有合同。
- 后台准备完成还要验证结果属于当前请求，参考 [所有权转移](ownership-transfer.md)。旧请求成功不等于可以提交。
- 直接相关的验证应观察准备失败时原状态保持情况，以及成功后的对外结果；不要只验证某个 `swap` 被调用。

## 项目锚点

- [ItemSlots::resize](../../../../../src/items/item_slots.h)：缩容失败时不改容器的现有契约。
- [GenConfig](../../../../../src/generation/gen_config.h)：解析结果进入持有者前的输入准备。
- [GroupWorld](../../../../../src/world/world.cpp)：区分后台准备、主线程应用与宿主寿命。

来源：[Mellos Coding / Type-Safe Reload](https://github.com/GuangminJu/mellos-coding/blob/1694bc84b259fdd8f54b91d3fad12e76bb2ae4e0/plugins/mellos-coding/examples/transactional-update/type-safe-reload/README.md)。本页为 Zhouzhu 适配笔记。
