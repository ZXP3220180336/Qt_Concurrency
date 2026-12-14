#include "sessiontypes.h"

namespace sessiondemo {
bool validOptions(const SessionOptions &o)
{
    return o.deviceCount >= 0 && o.deviceCount <= 40
        && o.scenesPerDevice >= 0 && o.scenesPerDevice <= 100
        && o.configTypes >= 0 && o.configTypes <= 8
        && o.pageSize >= 1 && o.pageSize <= 100
        && o.requestDelayMs >= 0 && o.requestDelayMs <= 1000
        && o.timeoutMs >= 1 && o.timeoutMs <= 2000
        && o.callbackIntervalMs >= 1 && o.callbackIntervalMs <= 10000
        && o.callbackBurst >= 1 && o.callbackBurst <= 1000
        && o.maxQueryRetries >= 0 && o.maxQueryRetries <= 5
        && o.failConfigOrdinal >= 1;
}
QString phaseName(Phase phase)
{
    switch (phase) {
    case Phase::Idle: return QStringLiteral("空闲");
    case Phase::ServerLogin: return QStringLiteral("服务器登录");
    case Phase::Subscribing: return QStringLiteral("注册订阅");
    case Phase::DeviceList: return QStringLiteral("获取设备列表");
    case Phase::DeviceLogin: return QStringLiteral("登录子设备");
    case Phase::SceneList: return QStringLiteral("加载设备场景");
    case Phase::ConfigurationLoad: return QStringLiteral("加载配置");
    case Phase::Reconciling: return QStringLiteral("核对订阅更新");
    case Phase::Publishing: return QStringLiteral("安装界面数据");
    case Phase::Ready: return QStringLiteral("会话就绪 / 持续订阅");
    case Phase::Stopping: return QStringLiteral("正在清理会话");
    case Phase::CleanupPending: return QStringLiteral("清理未完成，请重试");
    case Phase::Closed: return QStringLiteral("线程已退出");
    }
    return {};
}
QString endReasonName(EndReason reason)
{
    switch (reason) {
    case EndReason::Canceled: return QStringLiteral("已取消");
    case EndReason::Failed: return QStringLiteral("加载失败");
    case EndReason::LoggedOut: return QStringLiteral("已登出");
    case EndReason::Shutdown: return QStringLiteral("已关闭");
    }
    return {};
}
} // namespace sessiondemo
