# 06 · 信号量与资源并发限制

[学习路线](README.md) · [实现](../src/demos/06_semaphore/semaphorewidget.cpp)

## 操作与预期

分别选 1、2、4 个许可，运行 8 个任务。进入资源区的任务数不超过许可数；完整结束时全部许可归还。中途取消，正在等待许可和已经持有许可的任务都会退出，许可仍全部归还。

## 源码阅读顺序

每次运行创建新的 PermitState → 池提交任务 → tryAcquire(1, 20) 循环中检查 stop → 成功后立即建立 QSemaphoreReleaser → 在资源区工作 → 离开时自动归还许可 → watcher 汇总结果。

线程池容量是任务执行线程的数量，信号量许可数是允许同时进入资源区的数量。8 个线程可以只有 2 个在使用资源，其他线程暂时等待。

## 工程应用与边界

适合有限连接、设备通道、同时打开文件数等资源约束。QSemaphore 不提供 mutex 那样的单一所有者语义；谁 acquire/release 由程序协议决定，本例用 RAII 将它们配对。

无限期 acquire 无法自动响应自己的 stop 标志，因此使用 20 ms 超时反复检查；获得许可后的取消也会由 RAII 归还。QSemaphoreReleaser 的寿命短于 shared_ptr 状态，信号量在归还前不会销毁。

为方便观察，资源区以短 sleep 模拟占用，不做外部网络请求。真实 I/O 仍需要超时。等待信号量会占用池线程，本例固定小批次并使用专用池；大规模生产系统可在 GUI/调度器按许可派发任务，避免大量线程等待。信号量不保证任务按提交顺序公平获得资源。

统计 active/peak 在另一把 mutex 下维护。没有把 permits.available 与 active 的采样当作同一瞬间的一致快照；只在全部任务完成后检查许可是否完整恢复。

## 验证与面试追问

测试完成数、资源峰值上限、正常与取消后的许可归还，以及等待许可时关闭页面。不要求峰值一定达到上限，也不要求获得许可的先后次序。

- 线程池上限能替代信号量吗？当任务只有一个受限资源区、并且池完全专用时可简化；多个任务阶段或不同资源约束需要独立控制。
- return 前忘记 release 会怎样？后续任务可能永久等待；立即构造 RAII 归还器覆盖提前返回。
- 为什么不在 GUI acquire？可能阻塞事件循环，界面应异步提交并接收完成通知。

参考：[QSemaphore](https://doc.qt.io/qt-6/qsemaphore.html)、[QSemaphoreReleaser](https://doc.qt.io/qt-6/qsemaphorereleaser.html)。
