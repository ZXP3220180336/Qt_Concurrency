# Qt 并发实验室

参照相邻 `signal_slots_demo` 的组织方式：编号页签、中文操作说明、每个实验独立目录、配套专题文档与自动验证。这里聚焦线程执行、任务管理与同步；原项目中的连接类型、网络、重入等内容仍可作为前置知识。

## 开始运行

1. 用 Qt Creator 打开本目录的 `CMakeLists.txt`。
2. 选择 Qt 6 的 Desktop Kit，例如本机 **Qt 6.11.2 MinGW 64-bit**。
3. 配置并构建，运行 `concurrency_demo`。七个实验都在同一个窗口中。
4. 按页签顺序操作，观察状态、日志和每 50 ms 更新的主线程心跳，再对照源码阅读。

要求：C++17、CMake 3.21+、Qt 6.2+（Widgets、Concurrent；开启测试时需要 Test）。使用 QPromise，**不支持 Qt 5**。最低版本按接口要求声明；实际验证工具链见下方记录。

## 实验与观察目标

| 页签 | 操作 | 重点观察 | 源码 / 说明 |
| --- | --- | --- | --- |
| 1 工作线程 | 开始 → 取消 → 再次开始 | Worker 在后台，结果回 GUI；同一线程可继续接任务 | [源码](src/demos/01_worker/workerwidget.cpp) · [讲解](docs/01-worker.md) |
| 2 线程池 | 分别用 1、3 个线程提交一批任务 | 线程复用、并发上限、校验值、结果顺序 | [源码](src/demos/02_pool/poolwidget.cpp) · [讲解](docs/02-pool.md) |
| 3 Promise | 开始 → 暂停 → 恢复 → 暂停 → 取消 | 请求暂停与确认暂停不同；暂停时心跳继续 | [源码](src/demos/03_promise/promisewidget.cpp) · [讲解](docs/03-promise.md) |
| 4 共享状态 | 依次运行三种模式 | 期望 4000；拆分读写稳定 1000，锁/原子读改写为 4000 | [源码](src/demos/04_shared/sharedwidget.cpp) · [讲解](docs/04-shared.md) |
| 5 有界队列 | 注册持续回调；比较三种负载；注销并停止 | 原始/结果各 300 条，满后丢旧；GUI 每 20 ms 至多取 20 条；退出清空残留 | [源码](src/demos/05_queue/queuewidget.cpp) · [讲解](docs/05-queue.md) |
| 6 信号量 | 许可数 1、2、4 分别运行，再试取消 | 线程数量与资源并发不同；许可最终全部归还 | [源码](src/demos/06_semaphore/semaphorewidget.cpp) · [讲解](docs/06-semaphore.md) |
| 7 服务器会话 | 登录加载 → 取消或登出；比较超时、失败、回调高负载模式 | Worker 逐步调用模拟 SDK，进度与批量展示；原子取消、版本合并、失败回滚、异步关闭 | [源码](src/demos/07_session/sessionworker.cpp) · [讲解](docs/07-session.md) |

每页禁止重复提交，运行中可切换页签；所有页面使用自己的线程/池。关闭程序时，第 7 页先异步清理服务器会话，线程退出后才允许关闭；若清理失败，保留窗口供重试。其他页面沿用各自的取消和回收流程。

这里的短 sleep 只用于放慢步骤、观察取消或模拟 SDK 等待和资源占用；第 2 页执行真实整数混合计算，第 4 页执行实际同步操作。第 7 页的 SDK、服务器数据和回调均为模拟，接入真实服务器需要替换适配器和业务协议。所有耗时、心跳和调度结果仅供观察，**不是性能基准**。日志前缀为 GUI 收到/显示消息的时间，不是跨线程精确执行时刻。

## 项目结构

```text
concurrency_demo/
├── CMakeLists.txt
├── README.md
├── src/
│   ├── app/main.cpp              # 七页装配、命令行、截图及异步关闭入口
│   ├── common/lessonwidget.*     # 公共布局、限长日志、GUI 心跳
│   └── demos/
│       ├── 01_worker/            # QObject + moveToThread
│       ├── 02_pool/              # QtConcurrent::run + QFutureWatcher
│       ├── 03_promise/           # QPromise 多结果、进度、暂停、取消
│       ├── 04_shared/            # 屏障控制交错、QMutex、atomic
│       ├── 05_queue/             # 模拟设备回调、双 300 条队列、20 ms 批量展示
│       ├── 06_semaphore/         # 资源许可与 RAII 归还
│       └── 07_session/           # 模拟 SDK、回调桥、SessionWorker、控制器和 GUI
├── docs/                        # 七个示例、Worker 深入专题、学习路线
└── tests/                       # 通用并发、双队列和服务器会话专项测试
```

共用界面不封装业务并发流程；每个实验的启动、工作函数、结果通知、取消和析构可在自己的目录内读完。添加新实验时更新 CMake、main、测试及文档索引。

## 构建和测试

在配置好 Qt、编译器和 Ninja 的终端运行（Qt Creator 的 Kit 会提供对应环境）：

```sh
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=<Qt安装目录>/<版本>/<kit>
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

`BUILD_TESTING` 默认开启，构建独立 `concurrency_tests`、`queue_tests` 和 `session_tests`。仅学习 GUI 时可设 `-DBUILD_TESTING=OFF`，不需要 Qt Test 模块。Windows 命令行运行时，PATH 需要包含 Qt 的 `bin` 和配套编译器的 `bin`；无需复制系统 DLL 到项目目录。

可直接打开指定实验或生成七张离屏截图：

```sh
./build/concurrency_demo --demo 3
./build/concurrency_demo --demo 7
./build/concurrency_demo -platform offscreen --capture build/screenshots
./build/concurrency_tests -platform offscreen
./build/queue_tests -platform offscreen
./build/session_tests -platform offscreen
ctest --test-dir build -R server_session --output-on-failure
```

测试覆盖：后台执行与主线程心跳、取消后重启、串行/并行计算、Promise 暂停/恢复/取消、三种计数语义、屏障取消、回调注销与深拷贝、双队列淘汰、20 ms 空轮询、20 条批量上限、退出清理、信号量上限与归还，以及运行中销毁。服务器会话专项另覆盖分页、多类型配置、句柄线程约束、查询重试、步骤取消、回调生命周期、版本合并、GUI 批次确认和异步关闭。CTest 通用测试设 60 秒超时，双队列专项设 30 秒，服务器会话专项 `server_session` 设 90 秒，防止退出路径挂死。

自动测试不能替代真实窗口上的交互体验检查。截图入口检查静态布局，测试使用 Qt 的真实事件循环，不依赖公网服务。

### 本机验证记录

2026-10-12，新增示例 7“Worker 服务器会话”。Qt 6.11.2 / MinGW GCC 13.1 / Debug 构建成功；CTest 3/3 通过，通用 Qt Test 15 项、双队列专项 14 项、服务器会话专项 28 项通过（均含初始化与清理）。会话专项覆盖分页、多类型配置、在途登录/订阅取消、迟到 Ready、重试取消、版本乱序、配置丢失补查、状态丢失回滚、退订失败重试、异步关闭及防御析构。报告位于 `build/session-test-results.txt`。七页截图已生成，已检查新增页面的 `build/screenshots/demo-7.png` 和运行截图 `build/session-running.png`，中文、表格和控件布局正常。验证使用模拟 SDK 和离屏平台，未接入真实服务器。

2026-10-10，示例 5 已改为回调驱动的双队列流程。Qt 6.11.2 / MinGW GCC 13.1 / Debug 构建成功；CTest 2/2 通过，通用 Qt Test 15 项通过、双队列专项 14 项通过（均含初始化与清理）。专项报告位于 `build/queue-test-results.txt`，运行中截图为 `build/queue-raw-overload.png` 和 `build/queue-fast-parser.png`，已检查布局和两处淘汰计数。

2026-10-09，Qt 6.11.2 / MinGW GCC 13.1 / Debug：构建成功；CTest 1/1 通过，Qt Test 汇总 19 passed、0 failed（含初始化与清理）。六个页面的离屏截图已逐页检查，保存在本机构建目录 `build/screenshots`，测试报告为 `build/test-results.txt`。未实测其他 Qt 版本或平台。

## 继续阅读

见 [学习路线](docs/README.md)。建议为每个实验画出“数据归谁持有、在哪个线程访问、结束时谁唤醒谁”的图，再尝试改变参数，预测结果后运行验证。
