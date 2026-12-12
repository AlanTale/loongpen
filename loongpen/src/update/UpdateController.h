#pragma once
// ============================================================================
// UpdateController.h —— 自动更新状态机
//
// 主要行为（结合 docs/auto-update.md 与产品要求）：
//   - 启动后按周期检查；发现新版本自动下载并校验；
//   - 安装与重启只允许在配置的时间窗内（默认 12:00-14:00、18:00-19:00）；
//   - 全屏放映 / 正在批注时一律延后，退出后自动继续；
//   - 安装成功即请求重启以落实更新（由 main 负责延迟拉起新进程）。
// 状态变化通过 changed() 通知 UI（UI 侧 1s 轮询，不阻塞主线程）。
// ============================================================================

#include <QObject>
#include <QString>

#include <functional>

#include "update/UpdateConfig.h"
#include "update/UpdateManifest.h"

class QTimer;

namespace lp {

class UpdateChecker;
class UpdateDownloader;
class UpdateInstaller;

class UpdateController : public QObject {
    Q_OBJECT
public:
    enum class State {
        Idle,            // 未检查 / 已关闭
        Checking,
        UpToDate,
        Available,       // 有新版本但未下载（auto_download=false）
        Downloading,
        Ready,           // 已下载并校验，可安装
        PendingInstall,  // 等待允许时间窗 / 退出放映
        Authorizing,     // 等待系统授权
        Installing,
        Installed,
        Failed
    };

    struct Snapshot {
        State state = State::Idle;
        QString currentVersion;
        QString latestVersion;
        QString notes;
        QString message;          // 一行状态
        QString detail;           // 补充说明 / 失败原因
        QString lastCheck;
        QString installWindowText;
        int progress = -1;        // 0~100；-1 表示无进度
        bool busy = false;
        bool enabled = true;
        bool canInstall = false;
        bool updateAvailable = false;
        bool slideshowActive = false;
        QString actionText;       // “下载” / “立即更新”
    };

    explicit UpdateController(const QString& currentVersion, QObject* parent = nullptr);

    void start();
    // manual=true 时用户手动触发（忽略 LOONGPEN_UPDATE_DISABLE，但仍受 enabled 约束）
    void checkNow(bool manual);
    void downloadNow();
    void installNow();            // 用户点“立即重启/下载”：立即安装并重启（跳过自动时间窗，放映/批注中拒绝）
    // 关于页总开关：写入 update.ini 的 enabled，并停止/恢复自动检查与安装调度。
    // 返回切换后的状态；安装授权进行中拒绝切换。
    bool setUpdateEnabled(bool enabled);
    bool updateEnabled() const { return m_settings.enabled; }

    // 关于页「重置」：丢弃 update.ini 与已下载的更新包，内存状态回到首次运行，
    // 并恢复自动检查排期。授权/安装进行中不处理（返回 false）。
    bool resetState();

    Snapshot snapshot() const;
    UpdateSettings settings() const { return m_settings; }

    void setSlideshowActiveFn(std::function<bool()> fn);
    void setActiveStrokesFn(std::function<bool()> fn);

signals:
    void changed();
    void restartRequested();      // 安装成功：main 延迟 2s 拉起新进程并退出

private:
    void setState(State state, const QString& message);
    void recordCheck(const QString& text);
    void scheduleAutoCheck();
    void beginDownload();
    void scheduleInstall(const QString& reason);
    void evaluatePendingInstall();
    void beginInstall();
    void failWith(const QString& message, const QString& detail);
    QString cacheDir() const;
    bool withinInstallWindow() const;
    QString nextWindowText() const;

    QString m_currentVersion;
    UpdateConfig m_config;
    UpdateSettings m_settings;

    UpdateChecker* m_checker = nullptr;
    UpdateDownloader* m_downloader = nullptr;
    UpdateInstaller* m_installer = nullptr;

    QTimer* m_autoCheckTimer = nullptr;
    QTimer* m_pendingTimer = nullptr;
    QTimer* m_retryTimer = nullptr;

    State m_state = State::Idle;
    QString m_message;
    QString m_detail;
    QString m_latestVersion;
    QString m_notes;
    QString m_debPath;
    QString m_lastCheckText;
    UpdateAsset m_asset;
    UpdateManifest m_manifest;
    int m_progress = -1;

    bool m_installArmed = false;   // 已下载完成，等待允许时段/退出放映
    bool m_blockedByMinSupported = false;   // 低于清单 min_supported：只提示不安装
    int m_downloadRetries = 0;

    std::function<bool()> m_slideshowActive;
    std::function<bool()> m_activeStrokes;
};

} // namespace lp
