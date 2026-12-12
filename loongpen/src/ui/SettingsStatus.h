#pragma once
// ============================================================================
// SettingsStatus.h —— 设置界面只读状态快照
//
// 由 AppController 填充，SettingsDialog/TutorialPage/AboutPage 只负责展示。
// 该头文件只依赖 QString/QtGlobal 与安装结果声明，不链接 lpwps。
// ============================================================================

#include <QtGlobal>
#include <QString>

#include <functional>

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

// 自动更新在 UI 侧的展示状态（由 main 从 UpdateController::Snapshot 映射，
// UI 不直接依赖更新模块，便于离屏测试与后续替换实现）。
struct UpdateView {
    QString currentVersion;
    QString latestVersion;
    QString stateText;      // 一行状态
    QString detail;         // 补充说明 / 失败原因
    QString notes;          // 更新说明（已截断）
    QString lastCheck;      // 最近检查时间与结果
    int progress = -1;      // 0~100；<0 不显示进度条
    bool busy = false;
    bool enabled = true;    // 自动更新总开关（关于页可切换）
    bool canCheck = true;
    bool canInstall = false;
    bool updateAvailable = false;
    QString actionText = QStringLiteral("立即更新");
};

struct UpdateHooks {
    std::function<void()> check;       // 手动检查
    std::function<void()> install;     // 立即重启（跳过自动时间窗；放映/批注中拒绝）
    std::function<bool()> toggleEnabled;   // 切换自动更新开关，返回新状态
    std::function<UpdateView()> status;
    std::function<void()> reset;       // 恢复初始状态（清配置与缓存、重装加载项）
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
