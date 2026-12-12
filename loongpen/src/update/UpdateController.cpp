// ============================================================================
// UpdateController.cpp —— 自动更新状态机实现
// ============================================================================

#include "update/UpdateController.h"

#include "common/DebugLog.h"
#include "update/UpdateChecker.h"
#include "update/UpdateDownloader.h"
#include "update/UpdateInstaller.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QSysInfo>
#include <QTimer>
#include <QUrl>

namespace lp {

namespace {

constexpr int kPendingTickMs = 30 * 1000;   // 等待安装期间的复查间隔

QString currentAssetArch()
{
    const QString arch = QSysInfo::currentCpuArchitecture();
    if (arch == QStringLiteral("x86_64"))
        return QStringLiteral("amd64");
    if (arch == QStringLiteral("aarch64"))
        return QStringLiteral("arm64");
    if (arch == QStringLiteral("loongarch64"))
        return QStringLiteral("loongarch64");
    return arch;
}

QString currentAssetKind()
{
    // 自包含包内置 Qt 运行时；据此判断本机安装形态（docs 5.4）
    if (QFile::exists(QStringLiteral("/usr/lib/loongpen/lib/libQt6Core.so.6")))
        return QStringLiteral("selfcontained");
    return QStringLiteral("system-qt");
}

} // namespace

UpdateController::UpdateController(const QString& currentVersion, QObject* parent)
    : QObject(parent),
      m_currentVersion(currentVersion)
{
    m_checker = new UpdateChecker(this);
    m_downloader = new UpdateDownloader(this);
    m_installer = new UpdateInstaller(this);

    m_autoCheckTimer = new QTimer(this);
    m_autoCheckTimer->setSingleShot(true);
    connect(m_autoCheckTimer, &QTimer::timeout, this, [this]() { checkNow(false); });

    m_pendingTimer = new QTimer(this);
    m_pendingTimer->setInterval(kPendingTickMs);
    connect(m_pendingTimer, &QTimer::timeout, this,
            &UpdateController::evaluatePendingInstall);

    m_retryTimer = new QTimer(this);
    m_retryTimer->setSingleShot(true);
    connect(m_retryTimer, &QTimer::timeout, this, [this]() {
        // 只重试“下载失败”这一确定状态；期间用户手动检查/已就绪则放弃本次重试
        if (m_installArmed || m_asset.url.isEmpty() || m_state != State::Failed)
            return;
        beginDownload();
    });

    connect(m_checker, &UpdateChecker::updateFound, this,
            [this](const UpdateManifest& manifest, const QString& source) {
                m_manifest = manifest;
                m_latestVersion = manifest.version;
                m_notes = manifest.notes;
                m_downloadRetries = 0;
                m_blockedByMinSupported = !manifest.minSupported.isEmpty()
                                          && isValidVersion(manifest.minSupported)
                                          && compareVersions(m_currentVersion,
                                                             manifest.minSupported) < 0;
                recordCheck(QStringLiteral("发现新版本 %1").arg(manifest.version));

                if (m_blockedByMinSupported) {
                    // 文档 5.3：低于 min_supported 的客户端只提示、不自动安装
                    setState(State::Available,
                             QStringLiteral("发现新版本 %1（当前版本过旧）")
                                 .arg(manifest.version));
                    m_detail = QStringLiteral("该版本要求至少 %1，请手动升级")
                                   .arg(manifest.minSupported);
                    m_progress = -1;
                    emit changed();
                    return;
                }

                if (!selectUpdateAsset(manifest, currentAssetKind(), currentAssetArch(),
                                       &m_asset)) {
                    failWith(QStringLiteral("该版本暂不支持当前安装形态"),
                             QStringLiteral("未找到 %1/%2 的安装包")
                                 .arg(currentAssetKind(), currentAssetArch()));
                    return;
                }
                // 清单来自 ghproxy 等镜像时，包地址仍指向 github.com：
                // 沿用镜像前缀，避免学校网络下载阶段再次被墙。
                const QString mirrored = mirrorAssetUrl(source, m_asset.url);
                if (mirrored != m_asset.url) {
                    LP_DEBUG("UPDATE", "event=download mirror=%s",
                             QUrl(mirrored).host().toUtf8().constData());
                    m_asset.url = mirrored;
                }
                setState(State::Available,
                         QStringLiteral("发现新版本 %1").arg(manifest.version));
                m_detail = QStringLiteral("安装包 %1").arg(m_asset.file);
                m_progress = -1;
                if (m_settings.autoDownload)
                    beginDownload();
                emit changed();
            });

    connect(m_checker, &UpdateChecker::upToDate, this,
            [this](const QString& source, const QString& version) {
                Q_UNUSED(source);
                recordCheck(QStringLiteral("已是最新版本"));
                m_latestVersion = version;   // 设置页“最新版本”要显示源站版本
                m_notes.clear();
                m_manifest = UpdateManifest();
                m_asset = UpdateAsset();
                m_debPath.clear();
                m_blockedByMinSupported = false;
                setState(State::UpToDate, QStringLiteral("已是最新版本"));
                m_detail = version.isEmpty()
                               ? QString()
                               : QStringLiteral("源站版本 %1").arg(version);
                emit changed();
            });

    connect(m_checker, &UpdateChecker::failed, this, [this](const QString& error) {
        recordCheck(QStringLiteral("检查失败"));
        failWith(QStringLiteral("检查更新失败"), error);
    });

    connect(m_downloader, &UpdateDownloader::progress, this,
            [this](qint64 received, qint64 total) {
                if (total > 0)
                    m_progress = static_cast<int>(received * 100 / total);
                else
                    m_progress = -1;
            });

    connect(m_downloader, &UpdateDownloader::finished, this, [this](const QString& path) {
        m_debPath = path;
        m_downloadRetries = 0;
        m_progress = -1;
        recordCheck(QStringLiteral("已下载 %1").arg(m_latestVersion));
        setState(State::Ready,
                 QStringLiteral("新版本 %1 已下载并通过校验").arg(m_latestVersion));
        m_detail = m_settings.autoInstall
                       ? QStringLiteral("点「立即重启」立即安装，或将在 %1 自动安装")
                             .arg(m_settings.installWindows.isEmpty()
                                      ? QStringLiteral("允许时段")
                                      : formatTimeWindows(m_settings.installWindows))
                       : QStringLiteral("点「立即重启」安装并重启生效");
        emit changed();
        if (m_settings.autoInstall)
            scheduleInstall(QStringLiteral("下载完成"));
    });

    connect(m_downloader, &UpdateDownloader::failed, this, [this](const QString& reason) {
        if (m_settings.autoDownload && m_downloadRetries < 1) {
            ++m_downloadRetries;
            setState(State::Failed, QStringLiteral("下载失败，稍后自动重试"));
            m_detail = reason;
            m_progress = -1;
            emit changed();
            m_retryTimer->start(60 * 1000);
            return;
        }
        failWith(QStringLiteral("下载失败"), reason);
    });

    connect(m_installer, &UpdateInstaller::finished, this,
            [this](int code, const QString& message) {
                if (code == 0) {
                    recordCheck(QStringLiteral("已安装 %1").arg(m_latestVersion));
                    setState(State::Installed,
                             QStringLiteral("已更新到 %1，正在重启生效")
                                 .arg(m_latestVersion));
                    m_installArmed = false;
                    m_pendingTimer->stop();
                    LP_DEBUG("UPDATE", "event=restart version=%s",
                             m_latestVersion.toUtf8().constData());
                    emit changed();
                    emit restartRequested();
                    return;
                }
                if (code == 4) {
                    // 已移交系统安装器：结果不可知，不自动重启
                    setState(State::Installed,
                             QStringLiteral("已移交系统安装器，请按提示完成"));
                    m_installArmed = false;
                    m_pendingTimer->stop();
                    emit changed();
                    return;
                }
                if (code == 126 || code == 127) {
                    // 取消授权 / 助手缺失：回到可重试状态，不弹错误框
                    setState(State::Ready, message);
                    m_detail = QStringLiteral("可稍后重试");
                    m_pendingTimer->stop();
                    m_installArmed = false;
                    emit changed();
                    return;
                }
                m_pendingTimer->stop();
                m_installArmed = false;
                failWith(QStringLiteral("安装失败"), message);
            });

    m_settings = m_config.load();
    m_lastCheckText = m_config.lastCheckText();
    m_message = QStringLiteral("尚未检查更新");
    m_detail = m_lastCheckText;
}

void UpdateController::setSlideshowActiveFn(std::function<bool()> fn)
{
    m_slideshowActive = std::move(fn);
}

void UpdateController::setActiveStrokesFn(std::function<bool()> fn)
{
    m_activeStrokes = std::move(fn);
}

void UpdateController::start()
{
    m_settings = m_config.load();
    scheduleAutoCheck();
    LP_DEBUG("UPDATE", "event=start version=%s sources=%d windows=%s auto_install=%d",
             m_currentVersion.toUtf8().constData(), m_settings.sources.size(),
             formatTimeWindows(m_settings.installWindows).toUtf8().constData(),
             m_settings.autoInstall ? 1 : 0);
}

void UpdateController::scheduleAutoCheck()
{
    if (!m_settings.enabled)
        return;
    m_autoCheckTimer->start(qMax(1, m_settings.checkIntervalHours) * 3600 * 1000);
}

void UpdateController::checkNow(bool manual)
{
    m_settings = m_config.load();   // 先刷新配置：忙碌分支也要用最新周期重新排期

    if (m_state == State::Checking || m_state == State::Downloading
        || m_state == State::Authorizing || m_state == State::Installing) {
        // 本次检查被下载/安装占用。自动检查用的是单次定时器，
        // 不重新排期会导致 24h 后自动检查永久停摆。
        scheduleAutoCheck();
        return;
    }
    if (m_installArmed) {
        // 已下载待安装：不要用一轮检查覆盖掉已就绪的安装包
        scheduleAutoCheck();
        evaluatePendingInstall();
        return;
    }

    if (!m_settings.enabled) {
        setState(State::Idle, QStringLiteral("自动更新已关闭"));
        emit changed();
        return;
    }
    m_blockedByMinSupported = false;
    if (!manual && updateDisabledByEnv()) {
        LP_DEBUG("UPDATE", "event=check skipped(LOONGPEN_UPDATE_DISABLE)");
        scheduleAutoCheck();
        return;
    }

    setState(State::Checking, QStringLiteral("正在检查更新…"));
    m_detail.clear();
    emit changed();
    LP_DEBUG("UPDATE", "event=check start manual=%d sources=%d",
             manual ? 1 : 0, m_settings.sources.size());
    m_checker->check(m_settings.sources, m_settings.channel, m_currentVersion);
    scheduleAutoCheck();
}

void UpdateController::downloadNow()
{
    if (m_blockedByMinSupported)
        return;
    if (m_state != State::Available)
        return;
    beginDownload();
}

void UpdateController::beginDownload()
{
    if (m_blockedByMinSupported)
        return;
    if (m_asset.url.isEmpty())
        return;
    setState(State::Downloading, QString());   // 进度由进度条与百分比呈现
    m_detail.clear();
    m_progress = 0;
    emit changed();
    m_downloader->start(m_asset, cacheDir());
}

void UpdateController::installNow()
{
    m_settings = m_config.load();   // 让 update.ini 的安装密码等改动立即生效
    if (!m_settings.enabled || m_blockedByMinSupported)
        return;
    if (m_state == State::Available) {
        // auto_download=false 时按钮语义为“下载”
        beginDownload();
        return;
    }
    if (m_state != State::Ready && m_state != State::PendingInstall)
        return;
    if (m_debPath.isEmpty())
        return;

    // 用户显式点「立即重启」：跳过自动安装时间窗，立即授权安装，成功后自动重启；
    // 放映/批注中仍拒绝，避免打断课堂。
    if (m_slideshowActive && m_slideshowActive()) {
        m_detail = QStringLiteral("正在全屏放映，退出放映后可立即重启");
        emit changed();
        return;
    }
    if (m_activeStrokes && m_activeStrokes()) {
        m_detail = QStringLiteral("正在批注，笔迹结束后可立即重启");
        emit changed();
        return;
    }
    m_installArmed = true;
    LP_DEBUG("UPDATE", "event=install immediate");
    beginInstall();
}

bool UpdateController::setUpdateEnabled(bool enabled)
{
    // 授权/安装进行中不打断，避免用户看到“已关闭”但 dpkg 仍在执行
    if (m_state == State::Authorizing || m_state == State::Installing)
        return m_settings.enabled;

    m_settings = m_config.load();
    if (m_settings.enabled == enabled)
        return m_settings.enabled;
    m_settings.enabled = enabled;
    // 只落 enabled 一个键：sources 等可能来自 LOONGPEN_UPDATE_SOURCE，
    // 不能把排障用的临时值写进用户配置。
    m_config.setEnabled(enabled);

    if (!enabled) {
        m_checker->abort();
        m_downloader->abort();
        m_autoCheckTimer->stop();
        m_pendingTimer->stop();
        m_retryTimer->stop();
        m_installArmed = false;
        m_progress = -1;
        m_detail = QStringLiteral("可随时在关于页重新开启");
        setState(State::Idle, QStringLiteral("自动更新已关闭"));
        LP_DEBUG("UPDATE", "event=toggle enabled=0");
        emit changed();
        return m_settings.enabled;
    }

    m_detail.clear();
    setState(State::Idle, QStringLiteral("自动更新已开启"));
    LP_DEBUG("UPDATE", "event=toggle enabled=1");
    emit changed();
    checkNow(false);   // 开启后立即做一次检查，给用户明确反馈
    return m_settings.enabled;
}

bool UpdateController::resetState()
{
    // 授权/安装进行中不打断：否则用户会看到“已重置”但 dpkg 仍在执行
    if (m_state == State::Authorizing || m_state == State::Installing)
        return false;

    m_checker->abort();
    m_checker->resetFailureHistory();   // 源失败冷却也一并清空，回到首次尝试顺序
    m_downloader->abort();
    m_autoCheckTimer->stop();
    m_pendingTimer->stop();
    m_retryTimer->stop();

    // 配置文件与已下载的安装包都丢弃，等同首次运行
    QFile::remove(m_config.filePath());
    QDir(cacheDir()).removeRecursively();

    // 配置文件已删除：重新 load 得到与首次运行完全一致的默认设置
    //（UpdateSettings 默认构造的 sources / installWindows 为空，不能直接沿用）
    m_settings = m_config.load();
    m_state = State::Idle;
    m_message.clear();
    m_detail.clear();
    m_latestVersion.clear();
    m_notes.clear();
    m_debPath.clear();
    m_lastCheckText.clear();
    m_asset = UpdateAsset();
    m_manifest = UpdateManifest();
    m_progress = -1;
    m_installArmed = false;
    m_blockedByMinSupported = false;
    m_downloadRetries = 0;

    scheduleAutoCheck();
    LP_DEBUG("UPDATE", "event=reset");
    emit changed();
    return true;
}

void UpdateController::scheduleInstall(const QString& reason)
{
    if (m_debPath.isEmpty())
        return;
    m_installArmed = true;
    setState(State::PendingInstall,
             QStringLiteral("等待安装 %1").arg(m_latestVersion));
    m_detail = QStringLiteral("%1；点「立即重启」可立即安装，否则将在允许时段（%2）自动安装并重启")
                   .arg(reason, m_settings.installWindows.isEmpty()
                                    ? QStringLiteral("未配置")
                                    : formatTimeWindows(m_settings.installWindows));
    m_pendingTimer->start();
    emit changed();
}

void UpdateController::evaluatePendingInstall()
{
    if (!m_installArmed || m_debPath.isEmpty())
        return;
    if (m_state != State::Ready && m_state != State::PendingInstall)
        return;

    if (m_slideshowActive && m_slideshowActive()) {
        m_detail = QStringLiteral("正在全屏放映，退出放映后自动安装");
        emit changed();
        return;
    }
    if (m_activeStrokes && m_activeStrokes()) {
        m_detail = QStringLiteral("正在批注，笔迹结束后自动安装");
        emit changed();
        return;
    }
    if (!withinInstallWindow()) {
        m_detail = QStringLiteral("将在 %1 自动安装（允许时段：%2）")
                       .arg(nextWindowText(), formatTimeWindows(m_settings.installWindows));
        emit changed();
        return;
    }
    beginInstall();
}

void UpdateController::beginInstall()
{
    // 自动安装路径可能距上次检查已久：重新读取配置，确保使用最新的
    // install_password / install_mode（手工改 update.ini 后无需重启）
    m_settings = m_config.load();
    if (m_debPath.isEmpty())
        return;
    const qint64 size = QFileInfo(m_debPath).size();
    const qint64 needed = qMax<qint64>(size, 1) * 3;
    QStorageInfo storage(QStringLiteral("/var/tmp"));
    if (storage.isValid() && storage.bytesAvailable() > 0
        && storage.bytesAvailable() < needed) {
        failWith(QStringLiteral("磁盘空间不足"),
                 QStringLiteral("安装需要约 %1 MB 可用空间")
                     .arg(needed / (1024 * 1024)));
        return;
    }

    m_pendingTimer->stop();
    setState(State::Authorizing, QStringLiteral("等待系统授权…"));
    m_detail = QStringLiteral("请输入管理员密码完成安装");
    emit changed();
    LP_DEBUG("UPDATE", "event=install begin version=%s",
             m_latestVersion.toUtf8().constData());

    if (m_settings.installMode == QStringLiteral("software_center"))
        m_installer->installViaSoftwareCenter(m_debPath);
    else
        m_installer->install(m_debPath, m_asset.sha256, m_settings.installPassword);
}

void UpdateController::failWith(const QString& message, const QString& detail)
{
    setState(State::Failed, message);
    m_detail = detail;
    m_progress = -1;
    m_installArmed = false;
    m_pendingTimer->stop();
    emit changed();
}

void UpdateController::setState(State state, const QString& message)
{
    m_state = state;
    m_message = message;
}

void UpdateController::recordCheck(const QString& text)
{
    const QString stamp =
        QDateTime::currentDateTime().toString(QStringLiteral("MM-dd HH:mm"));
    m_lastCheckText = QStringLiteral("%1 %2").arg(stamp, text);
    m_config.setLastCheckText(m_lastCheckText);
}

QString UpdateController::cacheDir() const
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (dir.isEmpty())
        dir = QDir::homePath() + QStringLiteral("/.cache/loongpen");
    dir += QStringLiteral("/update");
    QDir().mkpath(dir);
    return dir;
}

bool UpdateController::withinInstallWindow() const
{
    return isWithinInstallWindow(m_settings.installWindows, QTime::currentTime());
}

QString UpdateController::nextWindowText() const
{
    return nextInstallWindowText(m_settings.installWindows, QTime::currentTime());
}

UpdateController::Snapshot UpdateController::snapshot() const
{
    Snapshot snap;
    snap.state = m_state;
    snap.currentVersion = m_currentVersion;
    snap.latestVersion = m_latestVersion;
    snap.notes = m_notes;
    snap.message = m_message;
    snap.detail = m_detail;
    snap.lastCheck = m_lastCheckText;
    snap.installWindowText = formatTimeWindows(m_settings.installWindows);
    snap.progress = m_progress;
    snap.busy = (m_state == State::Checking || m_state == State::Downloading
                 || m_state == State::Authorizing || m_state == State::Installing);
    snap.enabled = m_settings.enabled;
    snap.canInstall = !m_blockedByMinSupported
                      && (((m_state == State::Ready || m_state == State::PendingInstall)
                           && !m_debPath.isEmpty())
                          || m_state == State::Available);
    snap.actionText = (m_state == State::Available)
                          ? QStringLiteral("下载")
                          : (m_state == State::Ready || m_state == State::PendingInstall)
                                ? QStringLiteral("立即重启")
                                : QStringLiteral("立即更新");
    snap.updateAvailable = !m_latestVersion.isEmpty()
                           && compareVersions(m_latestVersion, m_currentVersion) > 0;
    snap.slideshowActive = m_slideshowActive && m_slideshowActive();
    return snap;
}

} // namespace lp
