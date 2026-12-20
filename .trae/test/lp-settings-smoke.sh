#!/usr/bin/env bash
# ============================================================================
# lp-settings-smoke.sh —— 设置界面冒烟
#
#   1) 离屏 QtWidgets 断言：三页导航、主页状态、教程四步、关于版本、
#      「重新检测 / 重新安装 / 卸载 / 关闭服务 / 退出应用」回调、
#      10 种安装状态映射、关闭只隐藏；
#   2) Xvfb 冒烟：后台启动不弹设置；--show-settings 唤起已有实例/首次启动；
#      Esc 关闭后窗口隐藏且进程存活。
#
# 用法（WSL root）：
#   bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-settings-smoke.sh
# ============================================================================
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
D=/root/lp-settings-test
LOG=/root/lp-settings-build.log
APLOG=/root/lp-settings-app.log
PASS=0
FAIL=0

ok()  { echo "[OK] $1"; PASS=$((PASS + 1)); }
bad() { echo "[NG] $1"; FAIL=$((FAIL + 1)); }
cleanup() {
    pkill -x loongpen 2>/dev/null
    pkill Xvfb 2>/dev/null
    return 0
}
trap cleanup EXIT
cleanup

rm -rf "$D"
mkdir -p "$D"
: >"$LOG"
cp -r "$SRC/src" "$D/src"
cp "$SRC/CMakeLists.txt" "$D/"

echo "=== 1. 构建 ==="
cmake -S "$D" -B "$D/b" -DCMAKE_BUILD_TYPE=Release >>"$LOG" 2>&1 \
    && cmake --build "$D/b" -j"$(nproc)" >>"$LOG" 2>&1 \
    && ok "Release 构建" || { bad "Release 构建（见 $LOG）"; tail -40 "$LOG"; exit 1; }

BIN=$(find "$D/b" -name loongpen -type f | head -1)
[ -x "$BIN" ] || { bad "二进制缺失"; exit 1; }

cat > "$D/test_settings.cpp" <<'EOF'
#include <QAbstractButton>
#include <QApplication>
#include <QCoreApplication>
#include <QFile>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QTimer>

#include <cstdio>

#include "ink/PenSettingsImpl.h"
#include "ui/SettingsDialog.h"
#include "ui/SettingsStatus.h"

using lp::AddonInstallResult;
using lp::AddonStatusView;
using lp::SettingsDialog;
using lp::SettingsStatus;

static int g_fail = 0;
static void check(bool cond, const char* what)
{
    std::printf("%s %s\n", cond ? "[OK]" : "[NG]", what);
    if (!cond)
        ++g_fail;
}

static SettingsStatus makeStatus()
{
    SettingsStatus s;
    s.slideshowActive = true;
    s.uptimeSec = 5;
    s.platformName = QStringLiteral("xcb");
    s.wayland = false;
    s.version = QStringLiteral("9.9.9");
    AddonInstallResult r;
    r.state = AddonInstallResult::State::AlreadyInstalled;
    s.addon = lp::mapAddonStatus(r);
    s.bridgeOnline = true;
    s.commandChannelSeen = true;
    s.pageSource = QStringLiteral("加载项桥");
    s.bridgePort = 39674;
    s.page = 3;
    s.totalPages = 20;
    return s;
}

static void checkMapping()
{
    struct Case {
        AddonInstallResult::State state;
        const char* badge;
        AddonStatusView::Level level;
        bool permission;
    };
    const Case cases[] = {
        {AddonInstallResult::State::AlreadyInstalled, "已安装",
         AddonStatusView::Level::Ok, false},
        {AddonInstallResult::State::Installed, "已安装（本次新增）",
         AddonStatusView::Level::Ok, false},
        {AddonInstallResult::State::Updated, "已更新",
         AddonStatusView::Level::Ok, false},
        {AddonInstallResult::State::Reinstalled, "已重新安装",
         AddonStatusView::Level::Ok, false},
        {AddonInstallResult::State::Uninstalled, "已卸载",
         AddonStatusView::Level::Warning, false},
        {AddonInstallResult::State::NotInstalled, "未安装",
         AddonStatusView::Level::Warning, false},
        {AddonInstallResult::State::NoSource, "未找到加载项",
         AddonStatusView::Level::Warning, false},
        {AddonInstallResult::State::SkippedRoot, "未安装（root 启动）",
         AddonStatusView::Level::Warning, false},
        {AddonInstallResult::State::Failed, "安装失败（权限不足）",
         AddonStatusView::Level::Error, true},
        {AddonInstallResult::State::Failed, "安装失败",
         AddonStatusView::Level::Error, false},
    };
    for (const Case& c : cases) {
        AddonInstallResult r;
        r.state = c.state;
        r.permissionIssue = c.permission;
        const AddonStatusView v = lp::mapAddonStatus(r);
        const bool ok = v.badge == QString::fromUtf8(c.badge)
                        && v.level == c.level
                        && v.permissionIssue == c.permission;
        std::printf("%s mapping %s\n", ok ? "[OK]" : "[NG]", c.badge);
        if (!ok)
            ++g_fail;
        if (c.permission) {
            const bool hasCmd = v.detail.contains(QStringLiteral("chown"));
            std::printf("%s permission detail\n", hasCmd ? "[OK]" : "[NG]");
            if (!hasCmd)
                ++g_fail;
        }
    }
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    QApplication::setApplicationVersion(QStringLiteral("9.9.9"));

    checkMapping();

    int recheckCount = 0;
    int reinstallCount = 0;
    int uninstallCount = 0;
    int toggleCount = 0;
    int quitCount = 0;
    int updateCheckCount = 0;
    int updateInstallCount = 0;
    int updateToggleCount = 0;
    int resetCount = 0;
    bool installable = false;
    bool updateEnabled = true;
    bool serviceEnabled = true;
    lp::UpdateHooks updateHooks;
    updateHooks.check = [&updateCheckCount]() { ++updateCheckCount; };
    updateHooks.install = [&updateInstallCount]() { ++updateInstallCount; };
    updateHooks.toggleEnabled = [&updateToggleCount, &updateEnabled]() {
        ++updateToggleCount;
        updateEnabled = !updateEnabled;
        return updateEnabled;
    };
    updateHooks.status = [&installable, &updateEnabled]() {
        lp::UpdateView view;
        view.currentVersion = QStringLiteral("9.9.9");
        view.enabled = updateEnabled;
        view.stateText = !updateEnabled ? QStringLiteral("自动更新已关闭")
                         : installable ? QStringLiteral("新版本已下载并通过校验")
                                       : QStringLiteral("已是最新版本");
        view.notes = QStringLiteral("修复若干问题");
        view.lastCheck = QStringLiteral("12-05 12:30 已是最新版本");
        view.canInstall = installable;
        return view;
    };
    // 重置：模拟回落到初始状态（可安装的更新包随之丢弃）
    updateHooks.reset = [&resetCount, &installable]() {
        ++resetCount;
        installable = false;
    };
    SettingsDialog dlg(
        [&serviceEnabled]() {
            SettingsStatus s = makeStatus();
            s.serviceEnabled = serviceEnabled;
            return s;
        },
        [&recheckCount]() {
            ++recheckCount;
            AddonInstallResult r;
            r.state = AddonInstallResult::State::Updated;
            return lp::mapAddonStatus(r);
        },
        [&reinstallCount]() {
            ++reinstallCount;
            AddonInstallResult r;
            r.state = AddonInstallResult::State::Reinstalled;
            return lp::mapAddonStatus(r);
        },
        [&uninstallCount]() {
            ++uninstallCount;
            AddonInstallResult r;
            r.state = AddonInstallResult::State::Uninstalled;
            return lp::mapAddonStatus(r);
        },
        [&toggleCount, &serviceEnabled]() {
            ++toggleCount;
            serviceEnabled = !serviceEnabled;
            return serviceEnabled;
        },
        [&quitCount]() { ++quitCount; },
        updateHooks);
    dlg.show();
    QCoreApplication::processEvents();

    auto* nav = dlg.findChild<QListWidget*>("settingsNav");
    auto* stack = dlg.findChild<QStackedWidget*>("settingsStack");
    check(nav && nav->count() == 3, "nav has 3 items");
    check(stack && stack->count() == 3, "stack has 3 pages");

    if (nav && stack) {
        nav->setCurrentRow(1);
        QCoreApplication::processEvents();
        check(stack->currentIndex() == 1, "nav row 1 -> page 1");
        nav->setCurrentRow(2);
        QCoreApplication::processEvents();
        check(stack->currentIndex() == 2, "nav row 2 -> page 2");
        nav->setCurrentRow(0);
        QCoreApplication::processEvents();
    }

    auto* state = dlg.findChild<QLabel*>("slideStateLabel");
    auto* uptime = dlg.findChild<QLabel*>("uptimeLabel");
    auto* platform = dlg.findChild<QLabel*>("platformLabel");
    auto* version = dlg.findChild<QLabel*>("versionLabel");
    auto* page = dlg.findChild<QLabel*>("pageLabel");
    auto* badge = dlg.findChild<QLabel*>("addonBadge");
    check(state && state->text() == QStringLiteral("放映中"), "slide state label");
    check(uptime && uptime->text() == QStringLiteral("00:00:05"), "uptime label");
    check(platform && platform->text() == QStringLiteral("X11（xcb）"), "platform label");
    check(version && version->text() == QStringLiteral("9.9.9"), "version label");
    check(page && page->text() == QStringLiteral("3 / 20"), "page label");
    check(badge && badge->text() == QStringLiteral("已安装"), "addon badge");

    auto* step1 = dlg.findChild<QLabel*>("tutorialStep1");
    check(step1 && step1->text().contains(QStringLiteral("打开 WPS 并播放 PPT")),
          "tutorial step 1");

    auto* aboutVersion = dlg.findChild<QLabel*>("aboutVersion");
    check(aboutVersion && aboutVersion->text() == QStringLiteral("9.9.9"),
          "about version");

    auto* recheck = dlg.findChild<QPushButton*>("recheckButton");
    check(recheck != nullptr, "recheck button exists");
    if (recheck) {
        recheck->click();
        QCoreApplication::processEvents();
        check(recheckCount == 1, "recheck callback once");
        check(badge && badge->text() == QStringLiteral("已更新"),
              "badge updated after recheck");
    }

    auto* reinstall = dlg.findChild<QPushButton*>("reinstallButton");
    check(reinstall != nullptr, "reinstall button exists");
    if (reinstall) {
        reinstall->click();
        QCoreApplication::processEvents();
        check(reinstallCount == 1, "reinstall callback once");
        check(badge && badge->text() == QStringLiteral("已重新安装"),
              "badge updated after reinstall");
    }

    auto* uninstall = dlg.findChild<QPushButton*>("uninstallButton");
    check(uninstall != nullptr, "uninstall button exists");
    if (uninstall) {
        uninstall->click();
        QCoreApplication::processEvents();
        check(uninstallCount == 1, "uninstall callback once");
        check(badge && badge->text() == QStringLiteral("已卸载"),
              "badge updated after uninstall");
    }

    auto* service = dlg.findChild<QPushButton*>("serviceButton");
    check(service != nullptr, "service button exists");
    if (service) {
        check(service->text() == QStringLiteral("关闭服务"),
              "service button initial text");
        service->click();
        check(toggleCount == 1
                  && service->text() == QStringLiteral("开启服务"),
              "service button toggled to 开启服务");
        service->click();
        check(toggleCount == 2
                  && service->text() == QStringLiteral("关闭服务"),
              "service button toggled back to 关闭服务");
    }

    auto* quit = dlg.findChild<QPushButton*>("quitButton");
    check(quit != nullptr, "quit button exists");
    if (quit) {
        quit->click();
        check(quitCount == 1, "quit callback once");
    }

    auto* updateBtn = dlg.findChild<QPushButton*>("aboutUpdateButton");
    auto* updateStatus = dlg.findChild<QLabel*>("aboutUpdateStatus");
    auto* updateInstall = dlg.findChild<QPushButton*>("aboutUpdateInstall");
    auto* updateToggle = dlg.findChild<QPushButton*>("aboutUpdateToggle");
    auto* updateLastCheck = dlg.findChild<QLabel*>("aboutUpdateLastCheck");
    check(updateBtn && updateStatus && updateInstall, "about update widgets");
    check(updateToggle != nullptr, "about update toggle exists");
    if (nav && stack) {
        nav->setCurrentRow(2);
        QCoreApplication::processEvents();
    }
    if (updateBtn && updateStatus) {
        check(updateStatus->text().contains(QStringLiteral("已是最新版本")),
              "about update status from hook");
        check(updateLastCheck && updateLastCheck->text().contains(QStringLiteral("最近检查")),
              "about update last check");
        updateBtn->click();
        QCoreApplication::processEvents();
        check(updateCheckCount == 1, "about check callback once");
        check(!updateInstall->isVisible(), "install hidden when not ready");

        installable = true;
        dlg.refreshNow();
        QCoreApplication::processEvents();
        check(updateInstall->isVisible(), "install visible when ready");
        updateInstall->click();
        check(updateInstallCount == 1, "about install callback once");

        if (updateToggle) {
            check(updateToggle->text() == QStringLiteral("关闭自动更新"),
                  "toggle initial text");
            updateToggle->click();
            QCoreApplication::processEvents();
            dlg.refreshNow();
            QCoreApplication::processEvents();
            check(updateToggleCount == 1, "toggle callback once");
            check(updateToggle->text() == QStringLiteral("开启自动更新"),
                  "toggle text after disable");
            check(!updateBtn->isEnabled(), "check disabled when update off");
            check(!updateInstall->isVisible(), "install hidden when update off");
            check(updateStatus->text().contains(QStringLiteral("自动更新已关闭")),
                  "status shows disabled");

            updateToggle->click();
            QCoreApplication::processEvents();
            dlg.refreshNow();
            QCoreApplication::processEvents();
            check(updateToggleCount == 2
                      && updateToggle->text() == QStringLiteral("关闭自动更新"),
                  "toggle back to enabled");
            check(updateBtn->isEnabled(), "check enabled again");
        }
    }

    // —— 关于页「重置」：位置与「关闭自动更新」右对齐，点击后调用一次并刷新状态 ——
    auto* resetBtn = dlg.findChild<QPushButton*>("aboutResetButton");
    check(resetBtn != nullptr, "about reset button exists");
    if (resetBtn && updateToggle && updateInstall) {
        const QPoint resetRight =
            resetBtn->mapTo(&dlg, QPoint(resetBtn->width() - 1, 0));
        const QPoint toggleRight =
            updateToggle->mapTo(&dlg, QPoint(updateToggle->width() - 1, 0));
        check(resetRight.x() == toggleRight.x(),
              "reset right edge aligned with toggle");

        installable = true;
        dlg.refreshNow();
        QCoreApplication::processEvents();
        check(updateInstall->isVisible(), "install visible before reset");

        // 取消分支：确认框默认按钮为「取消」，点它不得执行重置
        QTimer::singleShot(100, []() {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box)
                return;
            const auto buttons = box->buttons();
            for (QAbstractButton* b : buttons) {
                if (box->buttonRole(b) == QMessageBox::RejectRole) {
                    b->click();
                    return;
                }
            }
        });
        resetBtn->click();
        QCoreApplication::processEvents();
        check(resetCount == 0, "reset skipped on cancel");
        check(updateInstall->isVisible(), "install kept after cancel");

        // 自动应答确认框：点「重置」（AcceptRole）
        QTimer::singleShot(100, []() {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box)
                return;
            const auto buttons = box->buttons();
            for (QAbstractButton* b : buttons) {
                if (box->buttonRole(b) == QMessageBox::AcceptRole) {
                    b->click();
                    return;
                }
            }
        });
        resetBtn->click();
        QCoreApplication::processEvents();
        check(resetCount == 1, "reset callback once");
        check(!updateInstall->isVisible(), "install hidden after reset");
    }

    // —— 关于页默认笔型切换：立即生效 + 写入 pen.ini 持久化 ——
    auto* penKindBtn = dlg.findChild<QPushButton*>("aboutPenKindButton");
    check(penKindBtn != nullptr, "pen kind button exists");
    if (penKindBtn) {
        auto* ps = lp::PenSettingsImpl::instance();
        check(penKindBtn->text() == QStringLiteral("硬笔"),
              "pen kind button initial 硬笔");
        check(ps->penKind() == lp::PenKind::Soft, "default pen kind soft");

        penKindBtn->click();
        QCoreApplication::processEvents();
        check(penKindBtn->text() == QStringLiteral("软笔"),
              "pen kind button becomes 软笔");
        check(ps->penKind() == lp::PenKind::Hard, "pen kind switched to hard");
        {
            QSettings store(QSettings::IniFormat, QSettings::UserScope,
                            QStringLiteral("loongpen"), QStringLiteral("pen"));
            check(store.value(QStringLiteral("pen/kind")).toString()
                      == QStringLiteral("hard"), "pen.ini persisted hard");
        }

        // 下次放映的 reset() 应沿用持久化默认值，而不是回软笔
        ps->reset();
        check(ps->penKind() == lp::PenKind::Hard,
              "reset keeps persisted default");

        penKindBtn->click();
        QCoreApplication::processEvents();
        check(penKindBtn->text() == QStringLiteral("硬笔"),
              "pen kind button back to 硬笔");
        check(ps->penKind() == lp::PenKind::Soft, "pen kind switched back to soft");
        {
            QSettings store(QSettings::IniFormat, QSettings::UserScope,
                            QStringLiteral("loongpen"), QStringLiteral("pen"));
            check(store.value(QStringLiteral("pen/kind")).toString()
                      == QStringLiteral("soft"), "pen.ini persisted soft");
        }

        // 「重置」路径：删除默认笔型配置并回到出厂软笔
        penKindBtn->click();
        QCoreApplication::processEvents();
        ps->resetToFactory();
        check(ps->penKind() == lp::PenKind::Soft, "factory reset back to soft");
        check(penKindBtn->text() == QStringLiteral("硬笔"),
              "button back to 硬笔 after factory reset");
        {
            QSettings store(QSettings::IniFormat, QSettings::UserScope,
                            QStringLiteral("loongpen"), QStringLiteral("pen"));
            check(!QFile::exists(store.fileName()), "pen.ini removed by reset");
        }
    }

    dlg.close();
    QCoreApplication::processEvents();
    check(!dlg.isVisible(), "dialog hides on close");

    std::printf("FAILED=%d\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
EOF

echo "=== 2. 离屏 UI 断言 ==="
QTINC=/usr/include/x86_64-linux-gnu/qt6
MOCBIN=$(ls /usr/lib/qt6/libexec/moc /usr/lib/x86_64-linux-gnu/qt6/libexec/moc 2>/dev/null | head -1)
[ -n "$MOCBIN" ] || { bad "未找到 moc"; exit 1; }
"$MOCBIN" "$D/src/common/Contracts.h" -o "$D/moc_Contracts.cpp" \
    || { bad "moc 生成失败"; exit 1; }
g++ -std=c++17 -fPIC -O1 "$D/test_settings.cpp" "$D/moc_Contracts.cpp" \
    -I"$D/src" -I"$QTINC" -I"$QTINC/QtCore" -I"$QTINC/QtGui" -I"$QTINC/QtWidgets" \
    "$D/b/src/ui/liblpui.a" "$D/b/src/ink/liblpink.a" \
    -lQt6Widgets -lQt6Gui -lQt6Core -lpthread \
    -o "$D/test_settings" 2>&1 | head -40
if [ ! -x "$D/test_settings" ]; then
    bad "离屏测试编译失败"
    exit 1
fi
mkdir -p "$D/home"
if HOME="$D/home" XDG_CONFIG_HOME="$D/home/.config" \
        QT_QPA_PLATFORM=offscreen "$D/test_settings"; then
    ok "离屏 UI 断言"
else
    bad "离屏 UI 断言"
fi

echo "=== 3. 后台启动：不弹设置 ==="
export DISPLAY=:99
pgrep -x Xvfb >/dev/null || { Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 & sleep 1; }
: >"$APLOG"
QT_QPA_PLATFORM=xcb "$BIN" >>"$APLOG" 2>&1 &
APP=$!
sleep 2
if kill -0 "$APP" 2>/dev/null; then
    ok "后台实例存活"
else
    bad "后台实例未存活"
fi
WID=$(xdotool search --onlyvisible --name "loongpen 设置" 2>/dev/null | head -1)
if [ -z "$WID" ]; then
    ok "后台启动不弹设置"
else
    bad "后台启动意外弹出设置"
fi

echo "=== 4. 菜单启动：唤起已有实例 ==="
QT_QPA_PLATFORM=xcb timeout 5 "$BIN" --show-settings >/root/lp-settings-second.log 2>&1
SECOND_RC=$?
if [ "$SECOND_RC" -eq 0 ]; then
    ok "第二实例静默退出"
else
    bad "第二实例退出码=$SECOND_RC"
fi
WID=""
for _ in $(seq 1 20); do
    WID=$(xdotool search --onlyvisible --name "loongpen 设置" 2>/dev/null | head -1)
    [ -n "$WID" ] && break
    sleep 0.2
done
if [ -n "$WID" ]; then
    ok "菜单启动唤起设置"
    xdotool windowfocus "$WID" 2>/dev/null
    xdotool key --window "$WID" Escape 2>/dev/null
    HIDDEN=1
    for _ in $(seq 1 10); do
        STILL=$(xdotool search --onlyvisible --name "loongpen 设置" 2>/dev/null | head -1)
        if [ -z "$STILL" ]; then
            HIDDEN=0
            break
        fi
        sleep 0.2
    done
    if [ "$HIDDEN" -eq 0 ] && kill -0 "$APP" 2>/dev/null; then
        ok "Esc 关闭设置窗且后台进程存活"
    else
        bad "Esc 后窗口未隐藏或进程退出"
        tail -20 "$APLOG"
    fi
else
    bad "菜单启动未唤起设置"
    tail -20 "$APLOG"
fi
if grep -q "已有实例在运行\|已在后台运行\|无需重复启动" /root/lp-settings-second.log 2>/dev/null; then
    bad "仍有旧的重复启动提示"
else
    ok "无旧的重复启动提示"
fi
kill "$APP" 2>/dev/null
wait "$APP" 2>/dev/null
sleep 0.5

echo "=== 5. 菜单首次启动：直接弹设置 ==="
QT_QPA_PLATFORM=xcb "$BIN" --show-settings >/root/lp-settings-first.log 2>&1 &
APP=$!
WID=""
for _ in $(seq 1 20); do
    WID=$(xdotool search --onlyvisible --name "loongpen 设置" 2>/dev/null | head -1)
    [ -n "$WID" ] && break
    sleep 0.2
done
if [ -n "$WID" ]; then
    ok "首次菜单启动弹设置"
else
    bad "首次菜单启动未弹设置"
    tail -20 /root/lp-settings-first.log
fi
if grep -q "Could not parse stylesheet" "$APLOG" 2>/dev/null; then
    bad "QSS 解析错误"
else
    ok "QSS 无解析错误"
fi
kill "$APP" 2>/dev/null

echo ""
echo "============================================================"
echo "PASS=$PASS FAIL=$FAIL"
echo "============================================================"
[ "$FAIL" -eq 0 ]
