#pragma once
// ============================================================================
// SettingsStatus.h —— 设置界面只读状态快照
//
// 由 AppController 填充，SettingsDialog/TutorialPage/AboutPage 只负责展示。
// 该头文件只依赖 QString/QtGlobal 与安装结果声明，不链接 lpwps。
// ============================================================================

#include <QtGlobal>
#include <QString>

#include "wps/WpsAddonInstaller.h"

namespace lp {

struct AddonStatusView {
    enum class Level { Ok, Warning, Error };
    QString badge;
    Level level = Level::Warning;
    QString detail;
    bool wpsRestartNeeded = false;
    bool permissionIssue = false;
};

struct SettingsStatus {
    bool slideshowActive = false;
    // 服务开关：false = 用户已「关闭服务」，进程继续运行但不再随放映弹出侧边栏
    bool serviceEnabled = true;
    qint64 uptimeSec = 0;
    QString platformName;
    bool wayland = false;
    QString version;
    AddonStatusView addon;
    bool bridgeOnline = false;
    bool commandChannelSeen = false;
    QString pageSource;
    quint16 bridgePort = 0;
    int page = 0;
    int totalPages = 0;
};

// 加载项安装结果 → 展示视图（纯函数，供 UI 与测试共用）
AddonStatusView mapAddonStatus(const AddonInstallResult& result);

} // namespace lp
