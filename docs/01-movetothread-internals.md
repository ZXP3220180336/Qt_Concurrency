# 深入理解 moveToThread 的内在机理

[学习路线](README.md) · [工作线程专题](01-worker.md) · [本项目实现](../src/demos/01_worker/workerwidget.cpp)

本文结合 **Qt 6.11.2** 的实现解释 `QObject::moveToThread()`。`QObjectPrivate`、`QThreadData` 等属于 Qt 私有实现，可能随版本变化，业务代码不应直接依赖这些私有结构。文中的结构图和流程是对源码的简化，不是可直接编译的 Qt 实现。

## 1. 核心：改变事件处理归属

`moveToThread()` 修改 QObject 在 Qt 事件系统中的线程归属，并迁移相关事件处理状态。它不会重新创建对象、复制普通成员数据，也不会迁移当前函数的调用栈。

执行：

```cpp
worker->moveToThread(&thread);
```

内部关联可以抽象成：

```text
移动前：
worker
  └── QObjectPrivate
        └── threadData ──→ 主线程数据
                            ├── 已投递事件队列
                            └── 事件分发器

移动后：
worker
  └── QObjectPrivate
        └── threadData ──→ 工作线程数据
                            ├── 已投递事件队列
                            └── 事件分发器
```

QObject 本身没有独立的执行线程；Qt 根据对象关联的线程数据决定如何投递和分发事件。对象地址不变，原有指针仍指向同一个对象，但跨线程访问仍须遵守同步和生命周期要求。

目标参数 `&thread` 指的是 **QThread 管理的执行线程**，不是 `thread` 这个 QObject 自身归属的线程。即使 QThread 对象在主线程创建、其 `thread()` 返回主线程，也可以把 Worker 移入它管理的工作线程。

## 2. 执行前的合法性检查

Qt 6.11.2 的 `QObject::moveToThread()` 依次处理这些条件：

- 已归属目标线程时直接返回成功。
- 对象有 parent，拒绝单独移动。
- 对象是 QWidget，拒绝移动。
- 对象的属性绑定存储处于不允许迁移的状态时，拒绝移动。
- 当前调用线程通常必须是对象原来所属的线程。

假设 Worker 当前属于线程 A：

```text
线程 A 调用，把 Worker 交给线程 B：通常允许
线程 B 调用，把线程 A 的 Worker 拉过来：通常不允许
```

这项操作通常是由原所属线程“交出去”，不是由其他线程“拉过来”。特殊情况是没有线程归属的对象，可以移动到当前线程。

`moveToThread(nullptr)` 可以使对象及其子对象没有线程归属，此后无法正常接收排队调用或投递事件，直到重新关联线程。它不是暂停正在执行的函数的机制。

Qt 6.7 起该接口返回 bool；较早版本返回 void。当前项目使用的 Qt 6.11.2 可以检查返回值。内部使用了锁，也不意味着调用方可以忽略上述线程约束。

## 3. 归属改变之前：发送 ThreadChange 事件

检查通过后，Qt 调用 `QObjectPrivate::moveToThread_helper()`，通过同步事件发送向对象通知 `QEvent::ThreadChange`，并递归通知 QObject 子对象。

这个通知发生在更新线程归属之前，通常在原线程中处理，使对象有机会调整与旧线程关联的状态。例如 QObject 的默认处理会安排活动定时器的迁移。

可以通过以下片段观察，但应保留基类处理：

```cpp
bool Worker::event(QEvent *event)
{
    if (event->type() == QEvent::ThreadChange) {
        qDebug() << "即将改变线程归属"
                 << QThread::currentThread()
                 << thread();
    }

    return QObject::event(event);
}
```

不要只为记录日志就吞掉这个事件，否则可能影响 QObject 的默认迁移逻辑。该片段仅用于观察，不需要为本项目 Worker 额外重写 event。

## 4. 转移已经投递但尚未处理的事件

Qt 不只是替换一个 threadData 指针。它还会保护相关连接数据，并锁住原线程和目标线程的已投递事件队列，迁移以该对象为接收者的待处理事件。

```text
移动前，主线程事件队列：
  事件 A → window
  事件 B → worker
  事件 C → worker

移动后：
  主线程队列                  工作线程队列
    事件 A → window             事件 B → worker
                                事件 C → worker
```

内部 `setThreadData_helper()` 遍历旧队列，将匹配接收者的事件加入目标队列，并将旧条目中的事件指针清空。迁移了事件且目标已有事件分发器时，会按需唤醒目标分发器。

排队信号槽调用通过元调用事件实现，因此仍留在队列里的这类调用也属于迁移范围。这里转移的是尚未处理的事件记录，**已经执行中的槽、普通函数及其调用栈不会被搬走**。

也不能据此推导出跨线程所有事件源存在一个全局固定顺序；事件循环还会处理定时器、平台事件等来源。

## 5. 更新线程归属、连接信息和子对象

Qt 会更新对象的 `QObjectPrivate::threadData`，并调整以它为接收者的连接中缓存的线程数据。已有信号槽连接通常无须因为对象移动而断开重连。

```cpp
connect(page, &Page::request,
        worker, &Worker::doWork,
        Qt::QueuedConnection);

worker->moveToThread(&thread);
```

移动成功后，这条连接仍然有效，后续排队调用按新归属投递。

如果连接类型是 AutoConnection，移动可能改变实际派发方式：发信号时，当前执行线程与接收对象归属相同则直接调用，不同则排队。连接类型本身没有被永久修改，Qt 在发信号时作出判断。

子对象的关联也会递归更新，但 **QObject 父子关系和 C++ 成员关系不同**：

```cpp
auto *worker = new Worker;
auto *timer = new QTimer(worker); // QObject parent 是 worker
worker->moveToThread(&thread);    // timer 随之移动
```

对照：

```cpp
class Worker : public QObject
{
    Q_OBJECT
private:
    QTimer timer_; // 如果没有设置 QObject parent，就不会随 Worker 自动移动。
};
```

Qt 遍历 children()，不会遍历所有 C++ 成员或成员指针指向的对象。普通业务成员数据仍属于同一个 C++ 对象，不会因归属改变而获得自动同步保护。

## 6. 活动定时器如何迁移？

QObject 的 ThreadChange 默认处理在 Qt 6.11.2 中大致执行：

```text
取得该对象的活动定时器信息
          ↓
从旧线程的事件分发器注销定时器
          ↓
安排重新注册定时器的排队调用
          ↓
该调用随对象迁入目标线程队列
          ↓
目标线程处理调用，在其事件分发器重新注册定时器
```

因此目标线程需要具备事件处理能力。移动不是对定时器时间完全无影响的操作：定时器会按原间隔重新启动，反复移动可能推迟触发。

这是 Qt 针对定时器实现的处理，不能泛化为任意第三方资源都可以自动迁移。对于 Socket、设备和其他对象，还须遵守相应类的线程使用规则。

## 7. 迁移期间，其他线程同时 postEvent 怎么办？

`QCoreApplication::postEvent()` 的内部路径通过 `lockThreadPostEventList()` 配合迁移，逻辑可以概括为：

```text
读取接收对象的 threadData
          ↓
锁住对应线程的已投递事件队列
          ↓
再次读取并检查接收对象的 threadData
          ↓
仍相同：向该队列投递
已改变：重试，寻找新的目标队列
```

Qt 还通过原子操作协调线程数据指针的发布与读取。这样可以处理“第一次读取旧归属后，对象恰好完成移动”的情况，而不是仅依赖过时的归属信息。

这些机制保护的是 Qt 内部的事件队列和归属切换，不保护你的任意业务访问：

```cpp
worker->setBusinessData(data); // 普通调用不会因为 Qt 内部有锁就自动跨线程安全。
```

调用方仍要保证对象寿命，并按接口要求使用排队调用、线程隔离或业务同步。

## 8. 普通调用为什么不切换线程？

普通 C++ 调用：

```cpp
worker->doWork();
```

沿当前线程的调用栈直接进入函数，不会查询 QObject 的 threadData 来重新安排执行。Qt 不会拦截每一次普通成员函数调用。

排队调用则走事件路径：

```text
信号槽系统 / invokeMethod 请求排队调用
          ↓
创建元调用事件，保存调用所需的信息
          ↓
根据接收对象的 threadData 投递
          ↓
目标线程事件循环取出事件
          ↓
QObject::event() 处理 QEvent::MetaCall
          ↓
执行对应的槽或可调用对象
```

真正让业务在另一个线程执行的，是那个线程处理了元调用事件。moveToThread 提供归属和事件迁移；事件循环完成后续派发。

```cpp
void Page::setup()
{
    auto *worker = new Worker;
    worker->moveToThread(&thread_);

    // 当前调用栈仍在主线程。
    qDebug() << QThread::currentThread();
    worker->doWork(); // 仍在主线程；此处只演示调用语义，不是推荐的跨线程业务访问。
}
```

上面是省略所有权、启动和清理的说明片段，不能直接当作完整生命周期范例。正确的项目用法见 WorkerWidget：由排队信号触发 calculate，并由页面管理退出。

## 9. 三个查询，分别回答三个问题

| 查询 | 回答的问题 |
| --- | --- |
| `QThread::currentThread()` | 当前这行代码在哪个线程执行？ |
| `worker->thread()` | Worker 的排队调用和投递事件交给哪个线程？ |
| `thread_.thread()` | thread_ 这个 QThread 对象自身归属哪个线程？ |

在主线程创建 QThread、把 Worker 移入它管理的线程后，在主线程查询通常得到：

```text
QThread::currentThread() → 主线程对应的 QThread
worker->thread()         → &thread_
thread_.thread()         → 主线程对应的 QThread
```

移动成功不代表目标线程已经启动，也不代表业务槽已经执行。可以先 moveToThread 再 start；排队工作仍需等目标线程启动并分发事件。目标线程未运行事件循环时，不能期待排队槽或定时器自动得到执行。

## 10. 对照本项目和源码阅读

在本项目的 WorkerWidget 中：

1. 页面在 GUI 线程创建无 parent 的 CalculationWorker。
2. moveToThread 把它关联到 thread_ 管理的线程。
3. requested 通过 QueuedConnection 投递 calculate 调用。
4. thread_ 的默认 run 启动事件循环，由工作线程处理这次调用。
5. calculate 返回前，其所在工作线程不能继续处理其他排队槽，所以本例取消使用原子停止标志。

建议按以下函数顺序阅读 Qt 6.11.2 源码：

| 文件 / 函数 | 观察内容 |
| --- | --- |
| qobject.cpp：`QObject::moveToThread` | 合法性检查、目标线程数据、内部同步 |
| qobject.cpp：`QObjectPrivate::moveToThread_helper` | ThreadChange 通知和子对象递归 |
| qobject.cpp：`QObjectPrivate::setThreadData_helper` | 待处理事件迁移、连接数据和线程归属更新 |
| qobject.cpp：`QObject::event` | ThreadChange 定时器处理、MetaCall 派发 |
| qcoreapplication.cpp：`QCoreApplicationPrivate::lockThreadPostEventList` | 投递事件时检测并跟随对象迁移 |

源码及接口参考：

- [Qt 6.11.2 qobject.cpp](https://github.com/qt/qtbase/blob/v6.11.2/src/corelib/kernel/qobject.cpp)
- [Qt 6.11.2 qcoreapplication.cpp](https://github.com/qt/qtbase/blob/v6.11.2/src/corelib/kernel/qcoreapplication.cpp)
- [QObject::moveToThread 接口文档](https://doc.qt.io/qt-6/qobject.html#moveToThread)（该地址随 Qt 文档版本更新，私有实现以上述固定版本源码为准）
