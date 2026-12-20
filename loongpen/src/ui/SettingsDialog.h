#pragma once
// ============================================================================
// SettingsDialog.h —— 设置窗（主页 / 全局默认 / 教程 / 关于）
//
// 非模态单例由 main.cpp 持有；关闭只隐藏。状态通过回调注入：
//   snapshot() 读内存态（不碰文件），recheck() 才重新执行加载项安装检测；
//   reinstall()/uninstall() 分别对应主页的重新安装与卸载加载项动作；
//   toggleService() 切换服务开关（返回新状态），quit() 彻底退出应用。
// ============================================================================

#include <QDialog>
#include <functional>

#include "ui/SettingsStatus.h"

class QHideEvent;
class QLabel;
class QListWidget;
class QPushButton;
class QShowEvent;
class QStackedWidget;
class QTimer;

namespace lp {

class AboutPage;

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    using SnapshotFn = std::function<SettingsStatus()>;
    using RecheckFn = std::function<AddonStatusView()>;
    using AddonActionFn = std::function<AddonStatusView()>;
    using ServiceToggleFn = std::function<bool()>;
    using QuitFn = std::function<void()>;

    SettingsDialog(SnapshotFn snapshot, RecheckFn recheck,
                   AddonActionFn reinstall, AddonActionFn uninstall,
                   ServiceToggleFn toggleService, QuitFn quit,
                   UpdateHooks update = {},
                   CollabHooks collab = {},
                   QWidget* parent = nullptr);

    // 立即取一次快照并刷新界面（测试与 showEvent 共用）
    void refreshNow();

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    QWidget* buildHomePage();
    void applyStatus(const SettingsStatus& status);
    void updateAddonCard(const AddonStatusView& view);
    void updateCollabCard(const CollabInstallView& view);
    void handleRecheck();
    void handleAddonAction(QPushButton* button, const QString& runningText,
                           const AddonActionFn& action);
    void handleCollabAction(QPushButton* button, const QString& runningText,
                            const std::function<CollabInstallView()>& action);
    void handleCollabChooseDir();

    SnapshotFn m_snapshot;
    RecheckFn m_recheck;
    AddonActionFn m_reinstall;
    AddonActionFn m_uninstall;
    ServiceToggleFn m_toggleService;
    QuitFn m_quit;
    UpdateHooks m_update;
    CollabHooks m_collab;

    QListWidget* m_nav = nullptr;
    QStackedWidget* m_stack = nullptr;
    QTimer* m_refreshTimer = nullptr;
    AboutPage* m_aboutPage = nullptr;

    QLabel* m_stateDot = nullptr;
    QLabel* m_stateText = nullptr;
    QLabel* m_pageLabel = nullptr;
    QLabel* m_uptimeLabel = nullptr;
    QLabel* m_platformLabel = nullptr;
    QLabel* m_versionLabel = nullptr;
    QLabel* m_addonBadge = nullptr;
    QLabel* m_addonDetail = nullptr;
    QLabel* m_bridgeStateLabel = nullptr;
    QLabel* m_commandChannelLabel = nullptr;
    QLabel* m_pageSourceLabel = nullptr;
    QLabel* m_bridgePortLabel = nullptr;
    QPushButton* m_recheckButton = nullptr;
    QPushButton* m_reinstallButton = nullptr;
    QPushButton* m_uninstallButton = nullptr;
    QPushButton* m_serviceButton = nullptr;      // 关闭服务 / 开启服务
    QPushButton* m_quitButton = nullptr;         // 退出应用

    // ClassIsland 协作卡片
    QLabel* m_collabBadge = nullptr;
    QLabel* m_collabVersionLabel = nullptr;
    QLabel* m_collabTargetLabel = nullptr;
    QLabel* m_collabDetail = nullptr;
    QPushButton* m_collabChooseDirButton = nullptr;
    QPushButton* m_collabRecheckButton = nullptr;
    QPushButton* m_collabReinstallButton = nullptr;
    QPushButton* m_collabUninstallButton = nullptr;
};

} // namespace lp
