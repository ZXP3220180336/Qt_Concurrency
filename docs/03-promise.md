# 03 · QPromise 进度、暂停、取消

[学习路线](README.md) · [实现](../src/demos/03_promise/promisewidget.cpp)

## 操作与预期

默认产生 100 个累加结果，最后为 5050。点击暂停先显示请求状态，收到 suspended 后才显示已暂停；心跳仍变化。恢复会继续产生结果。暂停中也能取消，最终收到 finished。可再次开始新任务。

## 源码阅读顺序

页面在构造时连接 watcher 的进度、resultReadyAt、suspended、finished → start 提交带 `QPromise<quint64>&` 参数的函数 → 每步检查暂停及取消 → addResult / setProgressValue → GUI 读取已经就绪的 resultAt。

在 QtConcurrent Promise 模式下，不需要手动 start/finish promise。暂停是协作式的，只有工作函数到达 suspendIfRequested 才真正暂停。暂停会占用线程池中的执行线程，因而本例使用单独的单线程池。

## 工程应用与边界

适合分阶段导入、逐项计算、允许用户暂停和取消的批处理。任务颗粒度决定取消延迟；长时间不可中断的第三方函数无法靠 Promise 强制终止。

结果通知和进度不是同一个概念。watcher 可能合并进度通知，不要依赖每个进度整数都有一次 GUI 回调。取消后不保证界面收到所有先前产生的结果通知；界面保留实际已显示的部分结果，不调用 result 等待一个不存在的最终值。

析构先 cancel/resume，再 waitForDone，防止 GUI 在等待永远暂停的任务。回调以页面为上下文，后台 lambda 不引用 QWidget。

## 验证与面试追问

测试完整序列、重复运行、暂停后结果停止而心跳继续、恢复后再次产生结果、暂停中取消及销毁。

- 请求暂停后为什么还可能收到一条结果？工作线程可能尚未到暂停点，或结果通知已经排队。
- cancel 是否代表线程已经退出？不代表；完成清理由 finished / 等待退出确定。
- QPromise 和 QFuture 的关系？前者是生产结果/状态的一端，后者是观察和请求控制的一端。

参考：[QPromise](https://doc.qt.io/qt-6/qpromise.html)、[QFutureWatcher](https://doc.qt.io/qt-6/qfuturewatcher.html)。
