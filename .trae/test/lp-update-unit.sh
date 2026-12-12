#!/usr/bin/env bash
# ============================================================================
# lp-update-unit.sh —— 自动更新模块单元测试（不联网）
#
#   U1 版本比较（语义化；预发布低于正式版）
#   U2 清单解析严格性（schema/URL/sha256/size/notes/file 路径）
#   U3 资产选择（按安装形态精确匹配，不跨 kind 回退）
#   U4 安装时间窗（默认 12:00-14:00、18:00-19:00；边界与下一个窗口文案）
#   U5 root 助手安全边界（白名单路径、哈希不匹配、dpkg 失败退出码）
#   U6 关于页「重置」：update.ini 与已下载更新包被清除，状态回到首次运行
#
# 用法（WSL root）：bash .trae/test/lp-update-unit.sh
# ============================================================================
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$S/../.." && pwd)"
SRC="$ROOT/loongpen"
D=/root/lp-update-unit
LOG=/root/lp-update-unit.log
PASS=0
FAIL=0

ok()  { echo "[OK] $1"; PASS=$((PASS + 1)); }
bad() { echo "[NG] $1"; FAIL=$((FAIL + 1)); }

rm -rf "$D"
mkdir -p "$D"
: >"$LOG"

cat > "$D/test_update.cpp" <<'EOF'
#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QString>

#include <cstdio>

#include "update/UpdateConfig.h"
#include "update/UpdateManifest.h"

using namespace lp;

static int g_fail = 0;
static void check(bool cond, const char* what)
{
    std::printf("%s %s\n", cond ? "[OK]" : "[NG]", what);
    if (!cond) ++g_fail;
}

static void testVersion()
{
    check(compareVersions("1.0.0", "1.0.1") < 0, "1.0.0 < 1.0.1");
    check(compareVersions("1.0.1", "1.10.0") < 0, "1.0.1 < 1.10.0");
    check(compareVersions("1.10.0", "1.9.9") > 0, "1.10.0 > 1.9.9");
    check(compareVersions("1.0.0", "1.0.0") == 0, "1.0.0 == 1.0.0");
    check(compareVersions("1.0.0-beta.2", "1.0.0") < 0, "beta < release");
    check(compareVersions("1.0.0-beta.2", "1.0.0-beta.10") < 0,
          "beta.2 < beta.10");
    check(compareVersions("v1.2.0", "1.1.0") > 0, "leading v tolerated");
    check(!isValidVersion("1.0.x") && !isValidVersion(""),
          "invalid version rejected");
}

static QByteArray goodManifest()
{
    return R"({
      "schema": 1,
      "version": "1.1.0",
      "tag": "v1.1.0",
      "channel": "stable",
      "published_at": "2026-12-01T08:00:00Z",
      "min_supported": "1.0.0",
      "notes": "修复若干问题",
      "assets": [
        {"kind": "system-qt", "arch": "amd64",
         "file": "loongpen_1.1.0_amd64.deb",
         "url": "https://example.com/loongpen_1.1.0_amd64.deb",
         "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
         "size": 304000},
        {"kind": "selfcontained", "arch": "amd64",
         "file": "loongpen_1.1.0_amd64.deb",
         "url": "https://example.com/selfcontained.deb",
         "sha256": "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210",
         "size": 11460000}
      ]
    })";
}

static void testManifest()
{
    UpdateManifest m;
    QString err;
    check(parseUpdateManifest(goodManifest(), &m, &err), "valid manifest parsed");
    check(m.version == "1.1.0" && m.assets.size() == 2, "manifest fields");
    check(m.assets.at(0).sha256.size() == 64, "sha256 normalized");

    auto expectFail = [](const QByteArray& json, const char* what) {
        UpdateManifest tmp;
        QString error;
        const bool okParse = parseUpdateManifest(json, &tmp, &error);
        std::printf("%s %s\n", okParse ? "[NG]" : "[OK]", what);
        if (okParse) ++g_fail;
    };

    QByteArray bad = goodManifest();
    expectFail(bad.replace("\"schema\": 1", "\"schema\": 2"), "schema!=1 rejected");
    expectFail(bad.replace("https://example.com/loongpen_1.1.0_amd64.deb",
                           "http://example.com/x.deb"), "http url rejected");
    expectFail(bad.replace("\"channel\": \"stable\"", "\"channel\": \"nightly\""),
               "unknown channel rejected");
    expectFail(bad.replace("\"assets\": [", "\"assets_x\": ["), "missing assets rejected");
    expectFail(bad.replace("\"size\": 304000", "\"size\": -1"), "negative size rejected");
    {
        QByteArray j = goodManifest();
        j.replace("\"size\": 304000", "\"size\": 304000.5");
        expectFail(j, "fractional size rejected");
    }
    {
        QByteArray j = goodManifest();
        j.replace("\"size\": 304000", "\"size\": 0");
        expectFail(j, "zero size rejected");
    }
    {
        QByteArray j = goodManifest();
        j.replace("\"size\": 304000", "\"size\": 1e19");
        expectFail(j, "oversized size rejected");
    }
    expectFail(bad.replace("\"file\": \"loongpen_1.1.0_amd64.deb\"",
                           "\"file\": \"../escape.deb\""), "path traversal in file rejected");
    expectFail(bad.replace(
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
        "abc"), "short sha256 rejected");
    expectFail(bad.replace("\"notes\": \"修复若干问题\"",
                           "\"notes\": \"" + QByteArray(5000, 'x') + "\""),
               "oversized notes rejected");
}

static void testSelect()
{
    UpdateManifest m;
    QString err;
    parseUpdateManifest(goodManifest(), &m, &err);

    UpdateAsset asset;
    check(selectUpdateAsset(m, "system-qt", "amd64", &asset)
              && asset.kind == "system-qt", "select system-qt/amd64");
    check(selectUpdateAsset(m, "selfcontained", "amd64", &asset)
              && asset.kind == "selfcontained", "select selfcontained/amd64");
    check(!selectUpdateAsset(m, "selfcontained", "arm64", &asset),
          "no fallback on arch mismatch");
    check(!selectUpdateAsset(m, "portable", "amd64", &asset),
          "no fallback on kind mismatch");
}

static void testMirror()
{
    const QString gh = QStringLiteral(
        "https://github.com/AlanTale/loongpen/releases/latest/download/version.json");
    const QString asset = QStringLiteral(
        "https://github.com/AlanTale/loongpen/releases/download/v1.0.0/x.deb");
    check(mirrorAssetUrl(gh, asset) == asset, "official source keeps asset url");

    const QString proxy = QStringLiteral(
        "https://gh-proxy.com/https://github.com/AlanTale/loongpen/"
        "releases/latest/download/version.json");
    check(mirrorAssetUrl(proxy, asset)
              == QStringLiteral("https://gh-proxy.com/") + asset,
          "gh-proxy prefixes asset url");

    const QString proxy2 = QStringLiteral(
        "https://ghfast.top/https://github.com/AlanTale/loongpen/"
        "releases/latest/download/version.json");
    check(mirrorAssetUrl(proxy2, asset)
              == QStringLiteral("https://ghfast.top/") + asset,
          "ghfast prefixes asset url");

    const QString intranet = QStringLiteral(
        "https://update.school.edu.cn/loongpen/version.json");
    check(mirrorAssetUrl(intranet, asset) == asset,
          "plain intranet source keeps asset url");
    check(mirrorAssetUrl(proxy, QStringLiteral("https://cdn.example.com/x.deb"))
              == QStringLiteral("https://cdn.example.com/x.deb"),
          "non-github asset untouched");
    check(mirrorAssetUrl(QStringLiteral("http://gh-proxy.com/https://github.com/a/b"),
                         asset) == asset,
          "http mirror source rejected");

    const QStringList defaults = defaultUpdateSources();
    check(defaults.size() == 3, "three default sources");
    check(defaults.at(1).contains(QStringLiteral("gh-proxy.com")),
          "gh-proxy default fallback");
}

static void testConfigToggle()
{
    UpdateConfig cfg;
    cfg.setEnabled(false);
    check(!cfg.load().enabled, "setEnabled(false) persists");
    check(QFile::exists(cfg.filePath()), "update.ini created");
    cfg.setEnabled(true);
    check(cfg.load().enabled, "setEnabled(true) persists");
}

static void testWindows()
{    bool okParse = false;
    const QVector<TimeWindow> w = parseTimeWindows(
        QStringLiteral("12:00-14:00, 18:00-19:00"), &okParse);
    check(okParse && w.size() == 2, "parse two windows");
    check(formatTimeWindows(w) == QStringLiteral("12:00-14:00、18:00-19:00"),
          "format windows");

    check(isWithinInstallWindow(w, QTime(12, 0)), "12:00 inside");
    check(isWithinInstallWindow(w, QTime(13, 59)), "13:59 inside");
    check(!isWithinInstallWindow(w, QTime(14, 0)), "14:00 outside (half-open)");
    check(isWithinInstallWindow(w, QTime(18, 30)), "18:30 inside");
    check(!isWithinInstallWindow(w, QTime(19, 0)), "19:00 outside");
    check(!isWithinInstallWindow(w, QTime(15, 0)), "15:00 outside");

    check(nextInstallWindowText(w, QTime(15, 0)).contains(QStringLiteral("18:00")),
          "next window 18:00");
    check(nextInstallWindowText(w, QTime(23, 0)).contains(QStringLiteral("12:00")),
          "next window 12:00");
    check(nextInstallWindowText(w, QTime(12, 30)) == QStringLiteral("现在"),
          "inside window -> now");

    const QVector<TimeWindow> shortForm = parseTimeWindows(QStringLiteral("12-14"));
    check(shortForm.size() == 1 && isWithinInstallWindow(shortForm, QTime(13, 0)),
          "HH-HH form accepted");
    const QVector<TimeWindow> defaults = parseTimeWindows(QString());
    check(defaults.size() == 2, "empty text -> default windows");
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testVersion();
    testManifest();
    testSelect();
    testMirror();
    testConfigToggle();
    testWindows();
    std::printf("FAILED=%d\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
EOF

echo "=== 1. 编译单元测试 ==="
QTINC=/usr/include/x86_64-linux-gnu/qt6
if ! g++ -std=c++17 -fPIC -O1 "$D/test_update.cpp" \
        "$SRC/src/update/UpdateManifest.cpp" \
        "$SRC/src/update/UpdateConfig.cpp" \
        -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" \
        -lQt6Core -o "$D/test_update" >>"$LOG" 2>&1; then
    bad "单元测试编译失败（见 $LOG）"
    tail -30 "$LOG"
    exit 1
fi
ok "单元测试编译"

echo "=== 2. 版本/清单/资产/时间窗/开关持久化 ==="
mkdir -p "$D/home"
if QT_QPA_PLATFORM=offscreen HOME="$D/home" "$D/test_update"; then
    ok "纯函数断言"
else
    bad "纯函数断言"
fi

echo "=== 3. root 助手安全边界 ==="
HELPER="$SRC/packaging/debian/loongpen-updater"
if [ ! -f "$HELPER" ]; then
    bad "助手脚本缺失"
else
    room=/var/tmp/loongpen-update
    mkdir -p "$room"
    fake="$room/lp-update-unit.deb"
    printf 'this is not a deb\n' > "$fake"
    chmod 644 "$fake"
    wrong=0000000000000000000000000000000000000000000000000000000000000000
    true_sha=$(sha256sum "$fake" | awk '{print $1}')

    sh "$HELPER" /etc/passwd "$true_sha" >/dev/null 2>&1
    [ $? -eq 3 ] && ok "非白名单路径 → 退出码 3" || bad "非白名单路径未拒绝"

    sh "$HELPER" "$fake" "$wrong" >/dev/null 2>&1
    [ $? -eq 2 ] && ok "哈希不匹配 → 退出码 2" || bad "哈希不匹配未拒绝"

    sh "$HELPER" "$fake" "$true_sha" >/dev/null 2>&1
    [ $? -eq 1 ] && ok "无效 deb → dpkg 失败退出码 1" || bad "dpkg 失败退出码不符"

    rm -f "$fake"
fi

echo "=== 4. 重置：清配置与缓存 ==="
UPD_LIB="$SRC/build/src/update/liblpupdate.a"
# 用增量构建保证验证的是当前源码（只编 lpupdate 目标，很快）
BUILD_OK=1
if [ ! -f "$SRC/build/CMakeCache.txt" ]; then
    cmake -S "$SRC" -B "$SRC/build" -DCMAKE_BUILD_TYPE=Release >>"$LOG" 2>&1 || BUILD_OK=0
fi
if [ "$BUILD_OK" -eq 1 ]; then
    cmake --build "$SRC/build" --target lpupdate -j"$(nproc)" >>"$LOG" 2>&1 || BUILD_OK=0
fi
if [ "$BUILD_OK" -eq 0 ] || [ ! -f "$UPD_LIB" ]; then
    bad "lpupdate 构建失败（见 $LOG）"
else
    cat > "$D/test_reset.cpp" <<'EOF'
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QString>

#include <cstdio>

#include "update/UpdateConfig.h"
#include "update/UpdateController.h"

using namespace lp;

static int g_fail = 0;
static void check(bool cond, const char* what)
{
    std::printf("%s %s\n", cond ? "[OK]" : "[NG]", what);
    if (!cond) ++g_fail;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // 先落一份“用户改过的”配置，再加一个已下载的更新包
    UpdateConfig cfg;
    cfg.setEnabled(false);
    cfg.setLastCheckText(QStringLiteral("12-12 10:00 已是最新版本"));
    check(QFile::exists(cfg.filePath()), "update.ini exists before reset");

    const QString cacheDir =
        QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
        + QStringLiteral("/update");
    QDir().mkpath(cacheDir);
    const QString deb = cacheDir + QStringLiteral("/loongpen_9.9.9_amd64.deb");
    QFile f(deb);
    const bool wrote = f.open(QIODevice::WriteOnly) && f.write("deb") == 3;
    f.close();
    check(wrote && QFile::exists(deb), "cached deb created");

    UpdateController controller(QStringLiteral("9.9.9"));
    controller.start();
    check(!controller.updateEnabled(), "disabled setting loaded");

    check(controller.resetState(), "resetState accepted");
    check(!QFile::exists(cfg.filePath()), "update.ini removed");
    check(!QFile::exists(deb), "cached deb removed");
    check(controller.updateEnabled(), "auto update re-enabled");
    check(controller.snapshot().lastCheck.isEmpty(), "last check cleared");
    check(controller.snapshot().state == UpdateController::State::Idle,
          "state back to idle");
    check(controller.snapshot().installWindowText.contains(QStringLiteral("12:00")),
          "install window back to default");

    std::printf("FAILED=%d\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
EOF
    if g++ -std=c++17 -fPIC -O1 "$D/test_reset.cpp" \
            -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" -I"$QTINC/QtNetwork" \
            "$UPD_LIB" -lQt6Network -lQt6Core -o "$D/test_reset" >>"$LOG" 2>&1; then
        ok "重置测试编译"
        mkdir -p "$D/reset-home"
        if HOME="$D/reset-home" XDG_CACHE_HOME="$D/reset-home/.cache" \
                QT_QPA_PLATFORM=offscreen "$D/test_reset"; then
            ok "重置清空配置与缓存"
        else
            bad "重置清空配置与缓存"
        fi
    else
        bad "重置测试编译失败（见 $LOG）"
        tail -20 "$LOG"
    fi
fi

echo ""
echo "============================================================"
echo "PASS=$PASS FAIL=$FAIL"
echo "============================================================"
[ "$FAIL" -eq 0 ]
