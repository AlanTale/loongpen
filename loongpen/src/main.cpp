// ============================================================================
// main.cpp —— loongpen 入口
// 职责：DPI 策略、平台环境检测、单实例锁；模块装配（AppController）。
// ============================================================================

#include <QApplication>
#include <QGuiApplication>
#include <QDir>
#include <QFile>
#include <QIcon>
#include <QLockFile>
#include <QByteArray>
#include <QPointer>
#include <QProcess>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTimer>
#include <QtGlobal>

#include <unistd.h>   // getuid：/tmp 回退目录按用户隔离

#include "common/Contracts.h"
#include "common/DebugLog.h"
#include "collab/ClassIslandPluginInstaller.h"
#include "core/AppController.h"
#include "ink/PenSettingsImpl.h"
#include "ui/SettingsDialog.h"
#include "ui/TrayIndicator.h"
#include "update/UpdateController.h"
#include "update/UpdateManifest.h"
#include "wps/WpsAddonInstaller.h"

// 构建期由 CMake 注入；源码树外直接编译时给一个可运行的兜底版本
#ifndef LP_VERSION
#define LP_VERSION "0.0.0"
#endif

namespace {

// 更新状态机快照 → UI 展示视图（UI 不直接依赖更新模块）
lp::UpdateView toUpdateView(const lp::UpdateController::Snapshot& snap)
{
    lp::UpdateView view;
    view.currentVersion = snap.currentVersion;
    view.latestVersion = snap.latestVersion;
    view.stateText = snap.message;
    view.detail = snap.detail;
    view.notes = lp::shortenUpdateNotes(snap.notes);
    view.lastCheck = snap.lastCheck;
    view.progress = snap.progress;
    view.busy = snap.busy;
    view.enabled = snap.enabled;
    view.canCheck = true;
    view.canInstall = snap.canInstall;
    view.updateAvailable = snap.updateAvailable;
    view.actionText = snap.actionText;
    return view;
}

} // namespace

int main(int argc, char* argv[])
{
    // DPI：PassThrough 不做取整缩放，保证触控坐标与 WPS 放映客户区映射一致。
    // 必须在 QApplication 构造之前调用。
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);

    // 平台环境检测：Wayland 下窗口跟踪/XTEST 等 X11 能力受限，
    // 打印降级提示后仍继续运行（startswith 兼容 wayland-0/wayland-1 等取值）
    const QByteArray platform = qgetenv("QT_QPA_PLATFORM");
    bool onWayland = platform.toLower().startsWith("wayland");
    if (onWayland) {
        qWarning("loongpen: 检测到 Wayland 平台（QT_QPA_PLATFORM=wayland），"
                 "窗口跟踪/XTEST 能力受限，建议改用 X11（QT_QPA_PLATFORM=xcb）。");
    }

    QApplication app(argc, argv);
    // 后台驻留应用：设置窗是唯一普通窗口，关闭它不得结束进程
    QApplication::setQuitOnLastWindowClosed(false);
    QApplication::setApplicationName("loongpen");
    QApplication::setOrganizationName("loongpen");
    QApplication::setApplicationVersion(QStringLiteral(LP_VERSION));
    // 窗口/任务栏图标：与菜单图标同一张位图（内嵌资源，见 src/CMakeLists.txt）
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icons/loongpen.png")));

    // 菜单/桌面快捷方式入口带 --show-settings；登录自启不带该参数
    const bool manualLaunch =
        app.arguments().contains(QStringLiteral("--show-settings"));

    // 运行期兜底：未显式指定 QT_QPA_PLATFORM 时 Qt 可能自动选中 wayland
    // 插件，此时按环境变量判定会漏掉降级提示（spec 要求 Wayland 下必须提示）
    if (!onWayland
        && QGuiApplication::platformName().contains(
               QLatin1String("wayland"), Qt::CaseInsensitive)) {
        onWayland = true;
        qWarning("loongpen: Qt 自动选定平台=%s（Wayland），窗口跟踪/XTEST 受限，"
                 "建议改用 X11：QT_QPA_PLATFORM=xcb loongpen",
                 QGuiApplication::platformName().toUtf8().constData());
    }

    // 单实例锁 + 设置请求通道（均在 QtCore 内完成，不引入 QtNetwork）。
    // 锁文件优先放 RuntimeLocation（/run/user/<uid>，仅本用户可写）：
    // /tmp 为世界可写粘滞位目录，任意本地用户可预建同名文件造成
    // 永久性本地拒绝服务（单实例判定误报）。
    QString runtimeDir = QStandardPaths::writableLocation(
        QStandardPaths::RuntimeLocation);
    if (runtimeDir.isEmpty()) {
        // RuntimeLocation 不可用：回退用户数据目录（仅本用户可写）
        runtimeDir = QStandardPaths::writableLocation(
            QStandardPaths::AppLocalDataLocation);
    }
    if (runtimeDir.isEmpty()) {
        // 极端环境（无 XDG_RUNTIME_DIR 且无用户数据目录）：/tmp 世界可写，
        // 直接落 loongpen.lock 会被任意本地用户预建同名文件造成永久性本地
        // 拒绝服务（单实例判定误报、进程静默退出）。退回"按 uid 隔离的子目录"，
        // 并收紧到 0700，其它用户无法预建/占用该路径。
        runtimeDir = QDir::tempPath()
                     + QStringLiteral("/loongpen-%1").arg(::getuid());
    }
    QDir().mkpath(runtimeDir);
    // RuntimeLocation/用户数据目录本身已是 0700；显式收紧可兜住 /tmp 回退与
    // 异常 umask，确保锁文件与设置请求通道只有本用户可访问。
    QFile::setPermissions(runtimeDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                          | QFileDevice::ExeOwner);

    const QString lockPath = runtimeDir + QStringLiteral("/loongpen.lock");
    const QString requestPath =
        runtimeDir + QStringLiteral("/loongpen.show-settings");

    // 清理上一次崩溃/无主实例留下的设置请求（必须在拿锁之前，避免误删
    // 新实例在拿锁成功后写入的请求）
    QFile::remove(requestPath);

    QLockFile instanceLock(lockPath);
    if (!instanceLock.tryLock(0)) {
        // 已有实例：登录自启/重复启动静默退出；从菜单或快捷方式启动时
        // 写一个请求文件，让已有实例把设置页唤到前台（不再弹旧提示卡）。
        if (manualLaunch) {
            QFile request(requestPath);
            if (request.open(QIODevice::WriteOnly | QIODevice::Truncate))
                request.close();
        }
        return 0;
    }

    LP_DEBUG("WPS", "startup, platform=%s", platform.constData());

    // WPS 加载项自动安装：进程此时以桌面用户身份运行（登录自启），HOME 正确，
    // 无需 root；安装/合并失败不影响批注主功能，只记录日志。
    const lp::AddonInstallResult addon = lp::ensureWpsAddonInstalled();

    // 模块装配：AppController 串接 WPS 状态同步/窗口跟踪/笔迹渲染/双侧 UI，
    // 全程后台驻留，WPS 进入全屏放映时自动创建 UI。
    auto* controller = new lp::AppController(&app);
    // 启动安装结果缓存到控制器，供设置页「主页」展示与「重新检测」复用
    controller->setStartupAddonResult(addon);
    // 用户提示通道：启动后完全后台静默，不显示托盘图标；
    // 仅在加载项安装异常 / Wayland 降级等需要用户处理的场景弹出提示卡
    auto* tray = new lp::TrayIndicator(&app);

    // —— 自动更新 ——
    // 放映/批注状态由 AppController 提供：放映中或笔迹进行中一律延后安装，
    // 安装与重启只落在配置的时间窗内（默认 12:00-14:00、18:00-19:00）。
    auto* updater = new lp::UpdateController(QCoreApplication::applicationVersion(), &app);
    updater->setSlideshowActiveFn([controller]() { return controller->slideshowActive(); });
    updater->setActiveStrokesFn([controller]() { return controller->hasActiveStrokes(); });
    updater->start();

    // 安装成功 → 延迟 2s 拉起新进程再退出，避免单实例锁竞争（docs 第 10 节）
    QObject::connect(updater, &lp::UpdateController::restartRequested, &app, []() {
        QTimer::singleShot(1500, qApp, []() {
            const QString exe = QCoreApplication::applicationFilePath();
            QProcess::startDetached(
                QStringLiteral("/bin/sh"),
                { QStringLiteral("-c"),
                  QStringLiteral("sleep 2; exec \"%1\"").arg(exe) });
            QCoreApplication::quit();
        });
    });

    // 设置页更新入口
    lp::UpdateHooks updateHooks;
    updateHooks.check = [updater]() { updater->checkNow(true); };
    updateHooks.install = [updater]() { updater->installNow(); };
    updateHooks.toggleEnabled = [updater]() {
        return updater->setUpdateEnabled(!updater->updateEnabled());
    };
    updateHooks.status = [updater]() { return toUpdateView(updater->snapshot()); };
    // 关于页「重置」：更新配置与缓存清空、默认笔型回软笔、服务开关恢复开启、
    // 加载项重装为当前版本
    updateHooks.reset = [controller, updater]() {
        updater->resetState();
        lp::PenSettingsImpl::instance()->resetToFactory();
        controller->setServiceEnabled(true);
        controller->reinstallAddon();
    };

    // ClassIsland 协作卡片入口
    lp::CollabHooks collabHooks;
    collabHooks.recheck = [controller]() { return controller->recheckCollab(); };
    collabHooks.reinstall = [controller]() { return controller->reinstallCollab(); };
    collabHooks.uninstall = [controller]() { return controller->uninstallCollab(); };
    collabHooks.setDataDir = [controller](const QString& dir) {
        return controller->setCollabDataDir(dir);
    };

    // 设置窗：懒创建、非模态单例；关闭只隐藏，进程退出时释放
    bool uiActive = false;
    QPointer<lp::SettingsDialog> settingsDialog;
    auto openSettings = [&]() -> bool {
        if (uiActive)
            return false;   // 放映中不弹设置页，避免抢 WPS 焦点
        if (!settingsDialog) {
            settingsDialog = new lp::SettingsDialog(
                [controller]() { return controller->statusSnapshot(); },
                [controller]() { return controller->recheckAddon(); },
                [controller]() { return controller->reinstallAddon(); },
                [controller]() { return controller->uninstallAddon(); },
                [controller]() {
                    return controller->setServiceEnabled(
                        !controller->serviceEnabled());
                },
                []() { QCoreApplication::quit(); },
                updateHooks, collabHooks);
        }
        settingsDialog->show();
        settingsDialog->raise();
        settingsDialog->activateWindow();
        return true;
    };
    // 放映中禁用设置入口；若放映开始时设置窗正开着，直接隐藏，避免抢焦点
    QObject::connect(controller, &lp::AppController::uiActiveChanged, &app,
                     [&](bool active) {
                         uiActive = active;
                         if (active && settingsDialog)
                             settingsDialog->hide();
                     });
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &app,
                     [&settingsDialog]() { delete settingsDialog.data(); });

    // 手动启动请求通道：菜单/快捷方式的第二实例写请求文件，由本实例
    // 把设置页唤到前台；登录自启不带 --show-settings，不会触发该请求。
    auto* settingsRequestTimer = new QTimer(&app);
    settingsRequestTimer->setInterval(500);
    QObject::connect(settingsRequestTimer, &QTimer::timeout, &app,
                     [&, requestPath]() {
                         if (!QFile::exists(requestPath))
                             return;
                         // 放映中 openSettings 会拒绝（避免抢焦点）：此时保留请求
                         // 文件，退出放映后下一拍再消费，而不是静默丢弃用户的点击
                         if (!openSettings())
                             return;
                         QFile::remove(requestPath);
                     });
    settingsRequestTimer->start();

    controller->start();

    // ClassIsland 插件自动安装：延迟低优先级执行，不阻塞启动；仅在后台记录日志，
    // 失败不弹提示卡打断课堂，设置页「ClassIsland 协作」卡片可查看状态与手动修复。
    QTimer::singleShot(1500, controller, [controller]() {
        const lp::CollabPluginInstallResult res = lp::ensureClassIslandPluginInstalled();
        controller->setStartupCollabResult(res);
        const bool wrote = res.state == lp::CollabPluginInstallResult::State::Installed
            || res.state == lp::CollabPluginInstallResult::State::Updated
            || res.state == lp::CollabPluginInstallResult::State::Reinstalled
            || res.state == lp::CollabPluginInstallResult::State::Repaired;
        LP_DEBUG("COLLAB",
                 "启动插件安装：state=%d wrote=%d classIslandRunning=%d %s",
                 static_cast<int>(res.state), wrote ? 1 : 0,
                 res.classIslandRunning ? 1 : 0, qPrintable(res.message));
        if (wrote && res.classIslandRunning) {
            LP_DEBUG("COLLAB", "检测到 ClassIsland 正在运行，请重启 ClassIsland 后生效");
        }
    });

    // 更新检查调度：启动后 120s + 0~10min 随机抖动（避开登录高峰）。
    // 排障入口 --check-update 立即检查；LOONGPEN_UPDATE_CHECK_DELAY 可覆盖延迟（秒）。
    {
        const bool immediate = app.arguments().contains(QStringLiteral("--check-update"));
        int delaySec = 120 + QRandomGenerator::global()->bounded(600);
        const QByteArray envDelay = qgetenv("LOONGPEN_UPDATE_CHECK_DELAY");
        bool envOk = false;
        const int envSec = envDelay.toInt(&envOk);
        if (envOk && envSec >= 0)
            delaySec = qBound(0, envSec, 7 * 24 * 3600);   // 防 int 溢出（毫秒换算）
        QTimer::singleShot(immediate ? 0 : delaySec * 1000, updater,
                           [updater, immediate]() { updater->checkNow(immediate); });
    }

    // 首次手动启动（尚无后台实例）直接弹设置；登录自启保持后台静默
    if (manualLaunch)
        openSettings();
    // 加载项安装状态必须现场可见：SkippedRoot / NoSource 同样会让页码桥缺失，
    // 不能因为“不是 Failed”就静默——现场最常见的成因是 sudo 启动、普通 deb 无源
    // 文件。Failed 且判定为权限问题时，直接给出可执行的 chown 修复命令。
    QString startupBody;
    switch (addon.state) {
    case lp::AddonInstallResult::State::SkippedRoot:
        qWarning("loongpen: %s", qPrintable(addon.message));
        startupBody = QStringLiteral(
            "检测到以 root 运行，WPS 加载项未安装，页码桥不可用。"
            "请用桌面用户直接启动 loongpen（不要 sudo）。");
        break;
    case lp::AddonInstallResult::State::NoSource:
        qWarning("loongpen: %s", qPrintable(addon.message));
        // 两种 deb 都已随包携带加载项，命中此分支通常是源码构建/手工拷贝运行时
        // 没把 packaging/wps-addon 放到可执行文件同级的 ../wps-addon。
        startupBody = QStringLiteral(
            "未找到 WPS 加载项文件，页码桥不可用。"
            "请改用随包版本，或手工运行 "
            "/usr/lib/loongpen/wps-addon/install-wps-addon.sh。");
        break;
    case lp::AddonInstallResult::State::Failed:
        // 自动安装失败不阻断主功能，但必须在现场可见（否则页码桥悄悄缺失）
        qWarning("loongpen: %s", qPrintable(addon.message));
        if (addon.permissionIssue) {
            startupBody = QStringLiteral(
                "WPS 加载项安装失败：权限不足。请执行 "
                "sudo chown -R $USER \"%1\" 后重新登录。")
                .arg(QDir::homePath() + QStringLiteral("/.local/share/Kingsoft"));
        } else {
            startupBody = QStringLiteral(
                "WPS 页码加载项安装失败（批注功能不受影响），详见日志或手工安装。");
        }
        break;
    default:
        // 静默启动：正常启动不再弹提示卡（登录自启时更是噪音），
        // 后台驻留不显示任何常驻图标；只有本次启动真的写入了
        // 加载项、需要用户重启 WPS 才生效时，才给一次必要提示。
        if (addon.wpsRestartNeeded)
            startupBody = QStringLiteral("已自动安装 WPS 页码加载项，重启 WPS 后生效。");
        break;
    }
    // 启动期的两条提示合并成一张卡片：showMessage 会先关闭上一张卡，连续两次
    // 调用时第一张（往往是加载项安装失败原因与 chown 修复命令）在首次绘制前
    // 就被关掉，现场只能看到平台警告。
    if (onWayland) {
        // Wayland 下窗口跟踪/XTEST 全部失效（放映侧边栏永不出现），
        // 除日志外给出可见警告，避免用户"完全无反应"却不知原因
        const QString waylandText =
            QStringLiteral("当前为 Wayland 会话，放映检测不可用。"
                           "请改用 X11：QT_QPA_PLATFORM=xcb loongpen");
        if (!startupBody.isEmpty())
            startupBody += QStringLiteral("\n\n") + waylandText;
        else
            startupBody = waylandText;
        tray->showMessage(QStringLiteral("平台警告"), startupBody);
    } else if (!startupBody.isEmpty()) {
        tray->showMessage(QStringLiteral("loongpen"), startupBody);
    }

    return app.exec();
}
