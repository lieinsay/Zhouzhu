# 所有权转移：后台计算与结果接收

适用于后台生成、网格备料、流式加载、任务取消及跨线程传递数据。重点是证明每份可变状态由谁访问，以及访问持续到什么时候。

## 在 Zhouzhu 中应用

- 复用当前 `JobPool`、任务分类、优先级与通道。案例的一次调用开一个线程不适用于本项目的批量任务调度。
- 输入可以按值移动，结果可以由 `std::unique_ptr<JobResult>` 转交接收者。大型只读地形或模板可使用足够长寿的不可变快照，不为追求形式上的“值传递”制造不必要复制。
- 工作线程准备计算结果；主线程依据现有流程应用到活动场景。具体引擎 API 和 Node 所有权边界见 [Godot 适配](../godot-boundaries.md)。
- 找出排队、执行中、已完成未收取的三种寿命。排队取消不会中止正在执行的代码；释放宿主或快照前，核对等待、排空或其他已经实现的同步保证。
- 接收时检查结果仍属于当前任务身份及适用的代次/序号。旧结果可能计算成功但已经失效，应按现有规则丢弃，不能覆盖替换后的数据。
- 捕获 `this` 或借用数据必须有明确寿命证明。任务池内部共享队列和锁是合法的调度设施；该案例不要求删除锁或重写成无锁结构。
- 替换现有状态的异步结果同时参考 [事务式更新](transactional-update.md)，并确认失败和取消时原状态的语义。

## 项目锚点

- [JobPool](../../../../../src/support/job_pool.h)：任务结果所有权、`collect`、`cancel_kind` 与 `drain_lane`。
- [GroupWorld](../../../../../src/world/world.cpp)：宿主清理、后台加载与主线程接收路径。
- [GroupStream](../../../../../src/world/group_stream.h)：岛群流式加载的持有与切换关系。

来源：[Mellos Coding / Background Bake](https://github.com/GuangminJu/mellos-coding/blob/1694bc84b259fdd8f54b91d3fad12e76bb2ae4e0/plugins/mellos-coding/examples/ownership-transfer/background-bake/README.md)。本页为 Zhouzhu 适配笔记。
