// ============================================================================
// SettingsStatus.cpp —— 安装状态到界面徽章的纯函数映射
// ============================================================================

#include "ui/SettingsStatus.h"

namespace lp {

AddonStatusView mapAddonStatus(const AddonInstallResult& result)
{
    AddonStatusView view;
    view.wpsRestartNeeded = result.wpsRestartNeeded;

    switch (result.state) {
    case AddonInstallResult::State::AlreadyInstalled:
        view.badge = QStringLiteral("已安装");
        view.level = AddonStatusView::Level::Ok;
        view.detail = QStringLiteral("加载项文件与登记均为最新");
        break;
    case AddonInstallResult::State::Installed:
        view.badge = QStringLiteral("已安装（本次新增）");
        view.level = AddonStatusView::Level::Ok;
        view.detail = result.wpsRestartNeeded
                          ? QStringLiteral("请重启 WPS 后生效")
                          : QStringLiteral("加载项已安装");
        break;
    case AddonInstallResult::State::Updated:
        view.badge = QStringLiteral("已更新");
        view.level = AddonStatusView::Level::Ok;
        view.detail = result.wpsRestartNeeded
                          ? QStringLiteral("请重启 WPS 后生效")
                          : QStringLiteral("加载项已更新");
        break;
    case AddonInstallResult::State::Reinstalled:
        view.badge = QStringLiteral("已重新安装");
        view.level = AddonStatusView::Level::Ok;
        view.detail = QStringLiteral("加载项已按源文件重建，请重启 WPS 后生效");
        break;
    case AddonInstallResult::State::Uninstalled:
        view.badge = QStringLiteral("已卸载");
        view.level = AddonStatusView::Level::Warning;
        view.detail = QStringLiteral("加载项已移除，请重启 WPS 后生效；"
                                     "页码桥在重新安装前不可用");
        break;
    case AddonInstallResult::State::NotInstalled:
        view.badge = QStringLiteral("未安装");
        view.level = AddonStatusView::Level::Warning;
        view.detail = result.message.isEmpty()
                          ? QStringLiteral("未检测到已安装的 WPS 加载项")
                          : result.message;
        break;
    case AddonInstallResult::State::NoSource:
        view.badge = QStringLiteral("未找到加载项");
        view.level = AddonStatusView::Level::Warning;
        view.detail = QStringLiteral(
            "请使用随包版本，或手工运行 /usr/lib/loongpen/wps-addon/install-wps-addon.sh");
        break;
    case AddonInstallResult::State::SkippedRoot:
        view.badge = QStringLiteral("未安装（root 启动）");
        view.level = AddonStatusView::Level::Warning;
        view.detail = QStringLiteral(
            "请用桌面用户直接启动 loongpen（不要 sudo）");
        break;
    case AddonInstallResult::State::Failed:
        view.level = AddonStatusView::Level::Error;
        if (result.permissionIssue) {
            view.badge = QStringLiteral("安装失败（权限不足）");
            view.permissionIssue = true;
            view.detail = QStringLiteral(
                "请执行 sudo chown -R $USER ~/.local/share/Kingsoft 后重新登录");
        } else {
            view.badge = QStringLiteral("安装失败");
            view.detail = result.message.isEmpty()
                              ? QStringLiteral("详见日志或手工安装")
                              : result.message;
        }
        break;
    default:
        view.badge = QStringLiteral("未知状态");
        view.level = AddonStatusView::Level::Warning;
        view.detail = result.message;
        break;
    }

    return view;
}

CollabInstallView mapCollabInstallStatus(const CollabPluginInstallResult& result)
{
    CollabInstallView view;
    view.version = result.version;
    view.targetPath = result.targetPath;
    view.permissionIssue = result.permissionIssue;

    using State = CollabPluginInstallResult::State;
    switch (result.state) {
    case State::AlreadyInstalled:
        view.badge = QStringLiteral("已安装");
        view.level = AddonStatusView::Level::Ok;
        view.detail = QStringLiteral("插件文件均为最新版本");
        break;
    case State::Installed:
        view.badge = QStringLiteral("已安装（本次新增）");
        view.level = AddonStatusView::Level::Ok;
        view.detail = QStringLiteral("插件已安装到 ClassIsland");
        view.restartNeeded = result.classIslandRunning;
        break;
    case State::Updated:
        view.badge = QStringLiteral("已更新");
        view.level = AddonStatusView::Level::Ok;
        view.detail = QStringLiteral("插件已更新");
        view.restartNeeded = result.classIslandRunning;
        break;
    case State::Repaired:
        view.badge = QStringLiteral("已修复");
        view.level = AddonStatusView::Level::Ok;
        view.detail = QStringLiteral("插件文件已按源修复");
        view.restartNeeded = result.classIslandRunning;
        break;
    case State::Reinstalled:
        view.badge = QStringLiteral("已重新安装");
        view.level = AddonStatusView::Level::Ok;
        view.detail = QStringLiteral("插件已按源文件重建（保留 .disabled）");
        view.restartNeeded = result.classIslandRunning;
        break;
    case State::Uninstalled:
        view.badge = QStringLiteral("已卸载");
        view.level = AddonStatusView::Level::Warning;
        view.detail = QStringLiteral("插件已移除，ClassIsland 插件配置保留");
        view.restartNeeded = result.classIslandRunning;
        break;
    case State::NotInstalled:
        view.badge = QStringLiteral("未安装");
        view.level = AddonStatusView::Level::Warning;
        view.detail = result.message.isEmpty()
                          ? QStringLiteral("未检测到已安装的 ClassIsland 插件")
                          : result.message;
        break;
    case State::Outdated:
        view.badge = QStringLiteral("可更新");
        view.level = AddonStatusView::Level::Warning;
        view.detail = result.message.isEmpty()
                          ? QStringLiteral("已检测到 ClassIsland 插件，但文件不是最新版本")
                          : result.message;
        break;
    case State::NoClassIsland:
        view.badge = QStringLiteral("未检测到 ClassIsland");
        view.level = AddonStatusView::Level::Warning;
        view.detail = QStringLiteral(
            "未找到 ClassIsland 数据目录，可点击“选择目录…”手动指定");
        break;
    case State::NoSource:
        view.badge = QStringLiteral("未找到插件源");
        view.level = AddonStatusView::Level::Warning;
        view.detail = QStringLiteral(
            "请使用随包版本，或检查 /usr/lib/loongpen/classisland-plugin");
        break;
    case State::SkippedRoot:
        view.badge = QStringLiteral("未安装（root 启动）");
        view.level = AddonStatusView::Level::Warning;
        view.detail = QStringLiteral("请用桌面用户直接启动 loongpen（不要 sudo）");
        break;
    case State::Failed:
        view.level = AddonStatusView::Level::Error;
        if (result.permissionIssue) {
            view.badge = QStringLiteral("安装失败（权限不足）");
            view.permissionIssue = true;
            view.detail = result.message.isEmpty()
                              ? QStringLiteral("ClassIsland 数据目录不可写，请检查目录权限")
                              : QStringLiteral("权限不足：%1").arg(result.message);
        } else {
            view.badge = QStringLiteral("安装失败");
            view.detail = result.message.isEmpty()
                              ? QStringLiteral("详见日志或手工复制插件文件")
                              : result.message;
        }
        break;
    default:
        view.badge = QStringLiteral("未知状态");
        view.level = AddonStatusView::Level::Warning;
        view.detail = result.message;
        break;
    }

    if (view.restartNeeded && !view.detail.contains(QStringLiteral("重启 ClassIsland"))) {
        if (!view.detail.isEmpty())
            view.detail += QStringLiteral("；");
        view.detail += QStringLiteral("检测到 ClassIsland 正在运行，重启 ClassIsland 后生效");
    }
    return view;
}

} // namespace lp
