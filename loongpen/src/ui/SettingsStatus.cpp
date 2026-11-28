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

} // namespace lp
