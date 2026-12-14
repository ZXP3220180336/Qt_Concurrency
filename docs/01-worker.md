# 01 · QThread 与工作对象

[学习路线](README.md) · [实现](../src/demos/01_worker/workerwidget.cpp)

进一步阅读：[moveToThread 内在机理](01-movetothread-internals.md)，从 Qt 6.11.2 源码解释线程归属、待处理事件迁移、定时器重新注册，以及普通调用为何不会切换线程。

业务实战：[示例 7：Worker 服务器会话——设计与实现](07-session.md)。将带短超时的同步 SDK 调用拆成 Worker 的多个步骤，维护长期会话，并处理进度、取消、加载期回调及有序清理；设计原因、操作方法和源码导航已合并在同一文档中。

## 操作与预期

点击开始，默认计算 1 到 80 的和，完整结果是 3240。日志同时显示发送请求和 Worker 执行的位置；主线程心跳继续。中途取消会保留已完成步数与部分和。再次开始仍使用同一个工作线程。

## 源码阅读顺序

1. `WorkerControl` 用 atomic 保存当前任务的停止请求。
2. 页面构造函数创建无 parent 的 Worker，移动到 QThread 管理的线程。
3. `requested → calculate` 显式使用 QueuedConnection。
4. Worker 只计算和发信号，GUI 回调才更新控件。
5. 析构先设置停止标志和线程中断请求，再 quit/wait。

QThread 对象是页面的成员，归属于创建页面的 GUI 线程。Worker 的归属改变了，但普通 `worker->calculate()` 调用不会切换线程。默认 QThread::run 进入事件循环；当前长槽执行期间，工作线程的其他排队槽仍不能分发。

## 工程应用与边界

适合长期存在、串行接收命令的后台服务。本例限制每次一个任务，因此可以在结果收到后重置 stop。若允许排队多个请求，需要任务 ID 或每任务独立取消状态，不能随意共用一个 stop。

每步最多 sleep 100 ms，以便退出有界；真实设备 I/O 要有超时或主动唤醒方式。quit 只影响事件循环，不中断普通函数。Worker 不等待 GUI 的回复，所以 GUI 析构时 wait 不形成循环等待。更复杂的界面可先异步收尾，再允许关闭。

Worker 通过 `QThread::finished → deleteLater` 清理，不从主线程直接删除正在使用中的对象。线程对象析构前已 wait。

## 深入理解：继承 QThread、run、exec 与排队槽

**继承 QThread，把业务写进 run，是合理的用法。** 不应把“QThread 子类的排队槽通常在主线程执行”理解成“不允许继承 QThread 执行业务”。需要区分以下三件事：

| 概念 | 决定什么 |
| --- | --- |
| `QThread::start()` 启动的线程 | Qt 会在这个新线程中执行 `run()` |
| QThread 对象的线程归属 | 排队调用这个对象的槽时，由哪个线程处理 |
| `run()` 中的 `exec()` | 启动当前子线程的事件循环，处理归属该线程的对象的事件 |

### 为什么 run 在子线程，新增槽却可能在主线程？

下面是说明调用关系的片段，不是完整程序；省略头文件和外部管理者的退出、等待与释放代码。

```cpp
class TaskThread : public QThread
{
    Q_OBJECT

protected:
    void run() override
    {
        qDebug() << "run:" << QThread::currentThread();
        exec();
    }

public slots:
    void doWork()
    {
        qDebug() << "doWork:" << QThread::currentThread();
    }
};

// 页面在主线程创建对象。
auto *taskThread = new TaskThread;
connect(this, &Page::workRequested,
        taskThread, &TaskThread::doWork,
        Qt::QueuedConnection);
taskThread->start();
emit workRequested();
```

这里 `run()` 在子线程执行，`doWork()` 却通过主线程事件循环执行。因为接收对象 `taskThread` 在主线程创建，仍归属主线程。`start()` 不会把这个 QObject 对象自动移到它管理的线程。

```text
主线程：TaskThread 对象 → 接收排队的 doWork 调用
              │ 管理
              ▼
子线程：执行 run() → exec() 分发子线程的事件
```

子线程运行了 exec，也不会接管归属主线程的 TaskThread 对象的排队调用。排队连接首先看接收对象的线程归属，不看其 C++ 类名，也不看这个对象管理哪个线程。

### 在 run 内直接调用业务函数是另一回事

```cpp
void TaskThread::run()
{
    doWork(); // 普通函数调用，沿当前调用栈在子线程执行。
}
```

这种写法适合一次性计算或自行管理的阻塞任务循环。无须处理事件时，也不必调用 exec。即使 doWork 声明为槽，直接调用时仍遵守普通 C++ 调用规则；`slots` 不会赋予函数固定的执行线程。

假设 TaskThread 对象在主线程创建，且没有移动：

| 调用方式 | doWork 的执行线程 |
| --- | --- |
| 页面直接 `taskThread->doWork()` | 主线程 |
| `run()` 内直接 `doWork()` | 子线程 |
| QueuedConnection 调用 TaskThread 对象的 doWork | 主线程 |
| DirectConnection 调用 doWork | 发出信号时正在执行的线程 |

AutoConnection 则在发信号时比较当前执行线程与接收对象归属：相同则直接调用，不同则排队。判断依据不是发送对象的归属。

如果同一个业务函数既在 run 中直接调用，又通过页面排队调用，就可能从两个线程访问同一份成员状态。构造函数与 run 也处于不同线程；两边都会访问的成员需要明确的同步或初始化边界。

### run + exec 如何正确服务子线程对象？

例如在 run 中创建一个定时器，让它归属于子线程：

```cpp
void TaskThread::run()
{
    QTimer timer; // 在子线程创建，归属子线程；不是 TaskThread 的子对象。
    timer.setSingleShot(true);

    connect(&timer, &QTimer::timeout, &timer, [] {
        qDebug() << "timeout:" << QThread::currentThread();
        QThread::currentThread()->quit();
    });

    timer.start(100);
    exec(); // 分发 timer 的事件；timeout 请求退出后返回。
} // timer 在子线程中析构。
```

也可以在 run 内创建局部 Worker，再为它建立连接。排队调用这个 Worker 时，才会由子线程事件循环处理。不要把主线程中的 QThread 对象作为这个局部对象的 parent。若要让外部提交请求，应提供就绪通知或其他初始化协议，避免外部在连接尚未建立时发送请求。

**exec 解决“线程是否有事件循环”；QObject 的线程归属解决“哪个事件循环处理这个对象的排队调用”。** 两者需要配合。

执行顺序同样重要：

```cpp
void TaskThread::run()
{
    longCalculation(); // 返回前，下面的事件循环尚未启动。
    exec();
}
```

如果 longCalculation 是不退出的循环，exec 永远不会执行。若把计算放在 exec 后面，则计算要等事件循环退出后才开始。事件循环已经启动后，一个长槽同样会阻碍当前线程继续分发其他事件。

### 如何选择？

- 有限计算或阻塞循环：继承 QThread，在 run 中执行即可，任务应有自己的退出机制。
- 持续接收命令、使用定时器或异步 I/O：独立 Worker 移入工作线程，职责和对象归属更直观。
- 继承 QThread，在 run 内创建工作对象并 exec：也可行，但要自己安排就绪通知、对象寿命和退出流程。

本项目采用 Worker 模式，是为了展示排队请求和协作取消，而不是因为 QThread 子类化本身错误。

## 设计辨析：Worker 内部持有 QThread 并移动自己

有些项目把线程封装进 Worker，让页面只需创建一个对象：

```cpp
class Worker : public QObject
{
    Q_OBJECT
public:
    explicit Worker(QObject *parent = nullptr) : QObject(parent)
    {
        moveToThread(&thread_);
        thread_.start();
    }
private:
    QThread thread_;
};
```

这是用于分析的片段，未提供安全的退出和析构协议。无 parent 时移动可以成功，Qt 不禁止这种封装，但它把业务执行者与线程管理者绑定在一起，以下问题需要逐项处理：

| 问题 | 原因与影响 |
| --- | --- |
| 页面传入 `new Worker(this)` | Worker 有 parent，不能移动到另一个线程 |
| thread_ 是否随 Worker 移动？ | 普通 C++ 成员不是 QObject 子对象；这里 thread_ 仍归属创建线程 |
| 构造函数后续代码在哪里执行？ | 仍在调用构造函数的线程，moveToThread 不迁移当前调用栈 |
| 移动后在构造函数 `new QTimer(this)` | 当前线程与父对象归属不同，不能这样创建父子对象 |
| 构造期间启动后台执行 | 后台可能访问尚未完成初始化的对象；派生类初始化也可能尚未完成 |
| 页面直接调用业务方法 | 不会自动切换到工作线程，接口仍需明确排队或线程安全语义 |

最大的难点是销毁。若页面在主线程直接 delete Worker，可能与工作线程的执行或事件分发冲突；若使用 deleteLater 让 Worker 在工作线程析构，再在析构中执行 `thread_.wait()`，就会变成等待当前线程自己结束。删除 Worker 又会连带析构其 QThread 值成员，因此不能让对应线程仍处于运行状态。

不要把“在主线程管理者中 quit/wait”原样搬进这个 Worker 的析构函数。把 QThread 改成指针只改变所有权表达方式，也不会自动解决退出协议。给 QThread 设置 Worker 为 parent，还会让线程管理对象随 Worker 一起移动，进一步增加归属与销毁的复杂度。

若希望页面调用简单，可增加留在主线程的 WorkerService：

```text
主线程：Page → WorkerService → 持有 QThread、转发请求、管理退出
                                      │
                                      ▼
子线程：                         独立的 Worker
```

WorkerService 可以成为页面子对象；submit 在主线程执行，内部发送排队请求；实际 Worker 只管业务。退出时由主线程管理者请求停止、退出并等待，Worker 不负责等待执行自己的线程。本例页面暂时承担了 WorkerService 的角色，可以按这一结构提取复用。

## 验证与面试追问

测试验证求和、后台执行、重复提交拒绝、取消后重启、运行时销毁。

- 能不能继承 QThread 执行业务？可以，run 在 start 启动的子线程执行；新增槽的排队调用则按 QThread 对象归属执行，通常仍在主线程。两者不能混为一谈。
- run 中调用 exec 后，新增槽就会去子线程吗？不会；exec 不改变 QThread 对象的线程归属，它处理归属当前线程的对象的事件。
- 为什么取消不用排队槽？长槽未返回，取消槽可能一直等不到执行。
- 为什么使用原子标志？主线程写、工作线程读，必须同步；volatile 不能提供该保证。

参考：[QThread](https://doc.qt.io/qt-6/qthread.html)、[Threads and QObjects](https://doc.qt.io/qt-6/threads-qobject.html)。

## 专题补充：任务取消、线程退出与线程收尾

这部分补充说明 `quit()`、`wait()`、`run()`、`finished` 和对象删除之间的关系。阅读时先区分三个结果：**当前任务完成、执行线程退出、QThread 管理对象销毁**。它们可以发生在不同时间。

### 1. 正常结束线程，最终要让 run 返回

对由 `QThread::start()` 启动的线程，正常执行路径的关键是 `run()` 返回。默认实现调用 `exec()`，因此默认模式下的退出关系是：

```text
控制方调用 quit() / exit()
    ↓
当前正在执行的槽或事件处理函数返回
    ↓
exec() 结束事件循环并返回
    ↓
默认 run() 随之返回
    ↓
Qt 执行线程收尾
    ↓
本次线程执行结束
```

所以“`quit()` 只退出事件循环”并不意味着它不能结束线程。**默认 `run() → exec()` 模式下，退出事件循环会使 run 返回，从而间接结束线程。** `exit(code)` 可指定事件循环的返回值，`quit()` 等价于 `exit(0)`；这不是结束整个进程，也不是强行中断当前 C++ 调用栈。[QThread::run](https://doc.qt.io/qt-6.11/qthread.html#run)、[QThread::exit](https://doc.qt.io/qt-6.11/qthread.html#exit)

如果自行重写了 `run()`，则要看它实际做什么：

```cpp
// 说明调用顺序的片段，省略 TaskThread 类定义。
void TaskThread::run()
{
    prepare();
    exec();
    saveFinalState();
}
```

这里 `quit()` 让 `exec()` 返回后，还要执行完 `saveFinalState()`，`run()` 才返回。若这一步长时间阻塞，线程也不会马上结束。若自定义 `run()` 根本不调用 `exec()`，则 `quit()` 无法替它结束普通计算循环。

### 2. 本项目取消一次任务，并不关闭可复用线程

本页的 `CalculationWorker::calculate()` 是排队到工作线程执行的槽，**它不是 QThread::run()**。它因完成或取消而返回后，控制权回到工作线程的事件循环，线程继续等待下一次求和请求。

| 操作 | 当前实现做了什么 | 最终状态 |
| --- | --- | --- |
| 点击“协作取消” | `control_->stop.store(true)`，计算循环在下一步边界检查并退出 | 当前任务结束，线程和 Worker 仍可复用 |
| 再次开始 | 收到上次结果、确认没有重叠任务后，把 `stop` 重置为 false 并发送新请求 | 同一工作线程执行新任务 |
| 页面析构 | 设置任务停止标志，`requestInterruption()`，再 `quit()`、`wait()` | 计算槽退出，事件循环退出，线程收尾并清理 Worker |

页面析构中的停止标志和中断请求负责让业务槽尽快返回，`quit()` 负责让事件循环退出，`wait()` 负责等待结束；三者承担不同工作。

本项目没有在每次点击“取消”时调用 `requestInterruption()`：该请求针对本次线程运行，不是某个任务的局部状态，没有用于本次运行的公开“清除请求”接口。保持线程运行并继续提交任务时，使用本例可重置的每任务 `atomic` 标志更合适；仍须保证没有重叠任务，以免新任务重置标志影响旧任务。[QThread::requestInterruption](https://doc.qt.io/qt-6.11/qthread.html#requestInterruption)

### 3. 没有事件循环的自定义任务，应如何停止？

有限计算可以自然执行完并从 `run()` 返回。需要提前取消的循环，则应提供协作停止点，例如：

```cpp
// 片段：processOneStep() 每次都应在有限时间内返回。
void TaskThread::run()
{
    while (!isInterruptionRequested()) {
        processOneStep();
    }
} // 正常返回，随后进入 Qt 的线程收尾。

// 控制方请求停止；该调用只设置请求，不强制终止循环。
thread.requestInterruption();
```

也可以使用由双方共享的 `std::atomic<bool>` 停止标志。主线程写、工作线程读必须同步，普通 `bool` 或 `volatile bool` 不能替代正确的线程同步。`requestInterruption()` 和原子标志都要求工作代码主动检查；既不检查又不返回的循环不会因此自行结束。

**如果任务正阻塞在 I/O、条件变量或外部 SDK 中，仅设置停止标志还不够。** 应按具体 API 设计超时、取消或唤醒机制，使阻塞调用能够返回，再检查停止条件。条件变量通常需要在正确的互斥与谓词协议下设置停止状态并唤醒等待者，防止丢失唤醒；设备 I/O 应使用该 API 明确支持的取消方式，不能假定从其他线程随意关闭对象就安全。

本例每次 `msleep` 最多 100 ms，下一次循环边界就会重新检查停止条件，因此不会永久等在一次睡眠里；这不是“立刻取消”或精确的 100 ms 实时保证。实际工程的退出时延还取决于调度以及每一步业务操作。

### 4. 长槽为什么连“停止槽”都可能等不到？

排队连接需要接收线程继续处理事件。如果 `calculate()` 一直占据当前事件处理调用栈，另一个排队到同一 Worker 的 `stop()` 槽就只能等待。

```text
工作线程正在 calculate() 中执行长循环
    ├─ GUI 排队 stop()：等待工作线程分发，不能插入当前调用栈
    └─ GUI 设置原子标志：工作循环下一次检查时可以发现
```

同理，`quit()` 不会抢占已经进入的槽。必须先让槽通过返回、取消或解除阻塞退出，事件循环才能结束。调用 `processEvents()` 把事件处理嵌进长槽会带来重入，也不能代替清晰的停止协议。长期服务可将工作拆成较短步骤，让事件循环在步骤之间处理其他命令。[线程中的事件循环](https://doc.qt.io/qt-6.11/threads-qobject.html#per-thread-event-loop)

### 5. wait 是等待与同步，不是强制结束指令

`wait()` 不会替任务设置停止条件，也不负责唤醒任意业务阻塞。它等待线程执行结束；调用前应先发出合适的停止请求。

需要区分这些结果：

- `wait()` 返回 `true`：等待条件已经满足；尚未启动的线程也会返回 true，因此不要脱离上下文把它理解成“任务必然执行过”。
- 有限时间的 `wait(timeout)` 返回 `false`：没有确认线程结束；线程可能仍在运行，不能随后无条件删除 QThread、销毁其业务状态或退出包含运行中 QThread 值成员的作用域。应保留管理者，继续取消、等待或采用异步关闭流程。
- 不能在目标线程内部等待自身；这不会让自己退出。Qt 会报告这种错误并返回 false。
- 等待不要求调用方必须恰好是 QThread 对象的亲和线程。其他线程也可在确保 QThread 对象仍有效、避免循环等待的前提下等待；这不代表 QThread 的所有成员函数都可以随意跨线程调用。

本页原实现的析构函数调用无超时 `thread_.wait()`，源码没有读取其返回值。这个示例由 GUI 等待独立 worker，worker 不依赖 GUI 回复，也不会永久阻塞，因此设计上可以完成等待。复用到需要超时的工程关闭流程时，应显式检查返回值；不能简单把它换成有限超时，然后继续销毁仍被后台访问的对象。[QThread::wait](https://doc.qt.io/qt-6.11/qthread.html#wait)、[Qt 6.11.2 的 wait 实现](https://github.com/qt/qtbase/blob/v6.11.2/src/corelib/thread/qthread.cpp#L884-L895)

在本项目使用的 Windows 平台，针对已经启动的线程，成功等待用于确认其执行退出并同步清理结果。**这与删除 QThread 管理对象不同**：本例的 `thread_` 是页面成员，等待完成后它仍存在，到页面成员析构时才销毁。`wait()` 不会执行 `delete &thread_`，也不会删除所有与工作线程有关的业务对象。

主线程调用 `wait()` 时也会阻塞自己的事件处理。本例的 worker 不等 GUI 响应，所以可以用于析构收尾；若 worker 结束还依赖 GUI 的排队回调或双方互相等待，就应改用不会形成循环等待的关闭协议。

### 6. finished 与线程收尾：以 Qt 6.11.2 Windows 实现为例

下面是特定版本、特定平台的内部实现说明，不是应用程序应直接调用的公开 API。正常路径中，Windows 线程入口执行 `run()`，返回后调用 `QThreadPrivate::finish()`。`quit()` 本身并不直接调用该收尾函数。[正常入口源码](https://github.com/qt/qtbase/blob/v6.11.2/src/corelib/thread/qthread_win.cpp#L140-L187)

该版本 `finish()` 的主要顺序为：

1. 在内部锁保护下进入 `Finishing` 状态，重置内部优先级记录。
2. 正常路径临时解锁，发出 `finished` 信号。
3. 显式投递该线程已经排队的 `DeferredDelete` 事件，使已请求的延迟删除得到执行。
4. 调用 `QThreadStoragePrivate::finish()`，处理 Qt 的线程局部存储。
5. 关闭并删除该线程的事件分派器。
6. 标记内部状态为 `Finished`，清除中断标志；如果没有等待者，此处关闭线程句柄，否则由等待路径配合释放。

因此 `finished` 在收尾的前段发出，并不是“所有收尾操作都已经结束”的通知。GUI 的排队回调收到它时，也不能仅凭信号就假定所有清理已经完成；需要同步确认时应调用 `wait()` 并检查成功。[finish 源码](https://github.com/qt/qtbase/blob/v6.11.2/src/corelib/thread/qthread_win.cpp#L228-L258)

这里的 Qt 线程局部存储清理，**不能等同于“所有 C++ `thread_local` 对象都在这一行析构完”**。原生线程退出还可能执行 C++ 运行时的其他 TLS 析构。Qt 文档明确指出 `finished` 后仍可能继续执行清理，并建议使用成功的 `wait()` 同步线程效果；`wait()` 文档也专门说明 Windows、Linux、Apple 平台的原生线程退出语义。[finished 后仍可执行清理的说明](https://github.com/qt/qtbase/blob/v6.11.2/src/corelib/thread/qthread.cpp#L437-L447)、[wait 的平台说明](https://github.com/qt/qtbase/blob/v6.11.2/src/corelib/thread/qthread.cpp#L857-L880)

这个内部收尾函数在 Windows 还有特殊入口，不能全部当作正常返回：

| 实际调用入口 | 含义与边界 |
| --- | --- |
| `terminate()` 调用 Win32 `TerminateThread` 后调用 `finish(false)` | 强制终止路径，不是正常退出业务栈 |
| `wait()` 等到 OS 线程已结束，但 Qt 内部状态尚未完成时补调 `finish(false)` | 对外部终止的补充处理；不是每次调用 wait 都会执行 finish |
| 曾禁止终止，重新启用时发现延期的终止请求 | 执行 `finish(false)`，随后 `_endthreadex()`；仍属于强制终止 |
| 非 QThread 启动、但被 Qt 接纳的线程退出时，其 TLS 清理对象析构 | `destroy_current_thread_data()` 对 adopted 线程调用 finish；该版本的实际入口是 TLS 析构，不能照旧注释概括成 watcher 线程 |

这些入口分别见 [terminate / wait / setTerminationEnabled 实现](https://github.com/qt/qtbase/blob/v6.11.2/src/corelib/thread/qthread_win.cpp#L421-L485)和 [adopted 线程 TLS 入口](https://github.com/qt/qtbase/blob/v6.11.2/src/corelib/thread/qthread_win.cpp#L46-L90)。它们说明 Qt 有额外的状态清理路径，不意味着强杀会安全地销毁所有业务对象。也不能保证任意 C++ 异常逃出 `run()` 后仍正常收尾：这个 Windows 入口是 `noexcept`，没有捕获该异常并确保继续调用 finish 的保护。

### 7. 线程归属不等于对象所有权

`worker->moveToThread(&thread_)` 表示 Worker 的排队槽和事件在该工作线程处理，并没有把 Worker 设为 `thread_` 的 QObject 子对象，也没有把删除责任交给它。

- 局部对象由正常的 C++ 作用域退出负责析构。
- QObject 子对象由其 parent 的销毁负责清理。
- 智能指针管理的对象按独占或共享所有权规则清理；QObject 仍须遵守合适的销毁线程与时机。
- 本例无 parent 的动态 Worker，由 `finished → deleteLater` 明确安排在线程结束时清理。

不能把 GUI 创建的 QThread 对象直接当成将移入工作线程的 Worker 的 parent：有 parent 的 QObject 不能这样移动，而父子对象的线程亲和性必须一致。QThread 管理哪个执行线程，与 QThread 对象自身属于哪个线程，是两件事。[QObject 的线程亲和性约束](https://doc.qt.io/qt-6.11/qobject.html#thread-affinity)

任务结束也不必等于所有业务数据结束。例如计算线程生成一个普通 C++ `Result`，用 `shared_ptr` 交给 GUI 保存；线程完成后 GUI 仍需要显示结果，结果应继续存在，直到最后一个拥有者释放。这里的 `Result` 不是 QObject，例子只说明共享所有权，不表示可以任意跨线程访问 QObject 或并发修改结果。

因此 Qt 线程收尾会处理**已经明确请求的延迟删除**，而不会扫描并无条件删除所有归属于该线程的 QObject 或所有在其中分配的内存。`finished → deleteLater` 表达的是本例 Worker 的生命周期选择，不是所有对象唯一可用的删除方式。

关于停环后如何同步投递 `DeferredDelete`、默认连接为什么能调用 `deleteLater`，以及为何不能把这条连接强制改成排队连接，见配套项目的 [QObject 与 deleteLater 专题](../../memory_lifecycle_manager/docs/07-deferred.md)。

### 8. terminate 不应作为常规退出方案

`terminate()` 是强制终止，可能发生在对象状态修改到一半、互斥锁仍被持有、业务资源尚未释放的时候；不能依赖正常栈展开或 RAII 析构完成清理。即使 Qt 仍走到某些内部收尾步骤，也不会自动修复这些业务状态。

强制终止时，`finished` 从哪个线程发出也没有保证，因此前面关于正常退出时同线程直接连接的推理，不能无条件套到强杀路径。通常应选择有限任务自然返回、协作停止、解除阻塞、退出事件循环，再成功等待；不要因为出现超时就把 `terminate()` 当作通用的下一步。[QThread::terminate](https://doc.qt.io/qt-6.11/qthread.html#terminate)、[QThread::finished](https://doc.qt.io/qt-6.11/qthread.html#finished)
