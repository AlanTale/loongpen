#!/usr/bin/env bash
# ============================================================================
# lp-classisland-install-test.sh —— ClassIsland 插件安装器回归测试
#
# 方式：用 g++ 编译临时 harness（test.cpp + src/collab/ClassIslandPluginInstaller.cpp），
#       每例使用独立隔离的临时 HOME/XDG 环境，调用显式重载或生产入口逐项断言：
#   1  自动探测 $XDG_CONFIG_HOME/ClassIsland/Data → Installed，文件/指纹完整
#   2  幂等零写入 → AlreadyInstalled，目标文件与指纹 mtime/inode 不变
#   3  删除目标文件 → Repaired，自修复恢复且内容一致
#   4  保留 .disabled + 内容变化 → Updated；强制重装 → Reinstalled，清理旧文件
#   5  目标 manifest id 不符 → Failed，拒绝覆盖原内容
#   6  手选路径 classisland.ini install/dataDir 写入/读回/探测优先级/清除回退
#   7  卸载 → Uninstalled，插件目录与指纹删除，<数据目录>/Config/Plugins/<id>/course-profiles.json
#      及其它插件保留；再次卸载 → NotInstalled
#   8  root（生产入口）→ SkippedRoot，不创建插件目录
#   9  未检测到 ClassIsland（含非 root 生产入口）→ NoClassIsland，不创建无关目录
#   10 运行中 ClassIsland 进程（文件夹版）→ 自动探测命中 <包根>/data（含 bin 布局与
#      ClassIsland_PackageRoot 环境变量）
#   11 只读探测 inspect：NotInstalled/AlreadyInstalled/Outdated，不创建目录、不写指纹
#
# 用法：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-classisland-install-test.sh
# ============================================================================
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$S/../.." && pwd)"
SRC="$ROOT/loongpen"
D=/tmp/lp-classisland-install
PASS=0
FAIL=0
CI_PID=""
ok()  { echo "[OK] $1"; PASS=$((PASS + 1)); }
bad() { echo "[NG] $1"; FAIL=$((FAIL + 1)); }
cleanup() {
    if [ -n "$CI_PID" ]; then
        kill "$CI_PID" 2>/dev/null
        wait "$CI_PID" 2>/dev/null
        CI_PID=""
    fi
    rm -rf "$D"
    return 0
}
trap cleanup EXIT

if ! command -v g++ >/dev/null 2>&1; then
    echo "[NG] 缺少 g++"
    exit 1
fi
if [ "$(id -u)" -ne 0 ]; then
    echo "[NG] 必须以 root 运行（用例 8 验证 root 跳过；其它脚本约定由 lp-final.sh 以 root 调用）"
    exit 1
fi
if ! command -v runuser >/dev/null 2>&1; then
    echo "[NG] 缺少 runuser（用例 9 需要切换到非 root 用户验证生产入口）"
    exit 1
fi
for f in "$SRC/src/collab/ClassIslandPluginInstaller.cpp" "$SRC/src/collab/ClassIslandPluginInstaller.h"; do
    [ -f "$f" ] || { echo "[NG] 缺少源码文件：$f"; exit 1; }
done

rm -rf "$D"
mkdir -p "$D"
chmod 755 "$D"

# ---------------------------------------------------------------------------
# 1. 准备源夹具：优先使用工作区插件发布目录 dist（复制到临时目录，不改工作区）
# ---------------------------------------------------------------------------
SRC_WORK="$ROOT/loongpen/classisland-plugin/dist"
ENTRY_DLL="Loongpen.ClassIsland.CourseCollab.dll"
mkdir -p "$D/src"
if [ -f "$SRC_WORK/manifest.yml" ] && [ -f "$SRC_WORK/$ENTRY_DLL" ]; then
    cp -a "$SRC_WORK/." "$D/src/"
    echo "源夹具：使用工作区 dist 副本（$SRC_WORK）"
else
    echo "源夹具：工作区 dist 缺失关键文件，构造最小伪插件源"
    cat > "$D/src/manifest.yml" <<'EOF'
id: loongpen.coursecollab
name: 课程批注协作
description: 测试用插件清单
entranceAssembly: Loongpen.ClassIsland.CourseCollab.dll
author: loongpen
version: 1.0.0.0
apiVersion: 2.0.0.0
supportedOSPlatforms:
  - Linux
icon: icon.png
readme: README.md
EOF
    printf 'fake-dll' > "$D/src/$ENTRY_DLL"
    printf 'fake-icon' > "$D/src/icon.png"
    printf '# 测试用 README\n' > "$D/src/README.md"
fi
[ -f "$D/src/manifest.yml" ] || { echo "[NG] 源夹具缺少 manifest.yml"; exit 1; }
[ -f "$D/src/$ENTRY_DLL" ] || { echo "[NG] 源夹具缺少入口 DLL"; exit 1; }
[ -f "$D/src/icon.png" ] || printf 'fake-icon' > "$D/src/icon.png"
[ -f "$D/src/README.md" ] || printf '# 测试用 README\n' > "$D/src/README.md"
# 额外放入 .cipx（安装器应跳过），验证不会被复制到插件目录
[ -f "$D/src/Loongpen.ClassIsland.CourseCollab.cipx" ] || printf 'dummy-cipx' > "$D/src/Loongpen.ClassIsland.CourseCollab.cipx"
SRC_VER=$(sed -n 's/^version:[[:space:]]*//p' "$D/src/manifest.yml" | head -1 | tr -d '\r"'"'")
[ -n "$SRC_VER" ] || SRC_VER="1.0.0.0"
chmod -R a+rX "$D/src"

# ---------------------------------------------------------------------------
# 2. 编译临时 harness
# ---------------------------------------------------------------------------
cat > "$D/test.cpp" <<'EOF'
#include <QCoreApplication>
#include <QString>
#include <cstdio>

#include "collab/ClassIslandPluginInstaller.h"

using namespace lp;

static const char* stateName(CollabPluginInstallResult::State s)
{
    switch (s) {
    case CollabPluginInstallResult::State::NoSource: return "NoSource";
    case CollabPluginInstallResult::State::AlreadyInstalled: return "AlreadyInstalled";
    case CollabPluginInstallResult::State::Installed: return "Installed";
    case CollabPluginInstallResult::State::Updated: return "Updated";
    case CollabPluginInstallResult::State::Repaired: return "Repaired";
    case CollabPluginInstallResult::State::SkippedRoot: return "SkippedRoot";
    case CollabPluginInstallResult::State::NoClassIsland: return "NoClassIsland";
    case CollabPluginInstallResult::State::Failed: return "Failed";
    case CollabPluginInstallResult::State::Reinstalled: return "Reinstalled";
    case CollabPluginInstallResult::State::Uninstalled: return "Uninstalled";
    case CollabPluginInstallResult::State::NotInstalled: return "NotInstalled";
    case CollabPluginInstallResult::State::Outdated: return "Outdated";
    }
    return "Unknown";
}

static void printResult(const CollabPluginInstallResult& r)
{
    std::printf("STATE %d %s perm=%d running=%d\n",
                static_cast<int>(r.state), stateName(r.state),
                r.permissionIssue ? 1 : 0, r.classIslandRunning ? 1 : 0);
    std::printf("VERSION %s\n", r.version.toUtf8().constData());
    std::printf("TARGET %s\n", r.targetPath.toUtf8().constData());
    std::printf("MSG %s\n", r.message.toUtf8().constData());
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (argc < 2) {
        std::fprintf(stderr, "usage: ci_test <cmd> [args...]\n");
        return 2;
    }
    const QString cmd = QString::fromLocal8Bit(argv[1]);
    auto arg = [argc, argv](int i) {
        return argc > i ? QString::fromLocal8Bit(argv[i]) : QString();
    };
    if (cmd == QLatin1String("ensure")) {
        printResult(ensureClassIslandPluginInstalled(arg(2), arg(3)));
    } else if (cmd == QLatin1String("ensure-auto")) {
        printResult(ensureClassIslandPluginInstalled(arg(2), QString()));
    } else if (cmd == QLatin1String("reinstall")) {
        printResult(reinstallClassIslandPlugin(arg(2), arg(3)));
    } else if (cmd == QLatin1String("uninstall")) {
        printResult(uninstallClassIslandPlugin(arg(2)));
    } else if (cmd == QLatin1String("prod")) {
        printResult(ensureClassIslandPluginInstalled());
    } else if (cmd == QLatin1String("inspect")) {
        printResult(inspectClassIslandPluginStatus(arg(2), arg(3)));
    } else if (cmd == QLatin1String("inspect-auto")) {
        printResult(inspectClassIslandPluginStatus(arg(2), QString()));
    } else if (cmd == QLatin1String("set-manual")) {
        setManualClassIslandDataDir(arg(2));
        std::printf("OK\n");
    } else if (cmd == QLatin1String("manual")) {
        const QString v = manualClassIslandDataDir();
        std::printf("MANUAL%s%s\n", v.isEmpty() ? "" : " ", v.toUtf8().constData());
    } else if (cmd == QLatin1String("clear-manual")) {
        clearManualClassIslandDataDir();
        std::printf("OK\n");
    } else if (cmd == QLatin1String("detect")) {
        const QString v = detectClassIslandDataDir();
        std::printf("DETECT%s%s\n", v.isEmpty() ? "" : " ", v.toUtf8().constData());
    } else {
        std::fprintf(stderr, "unknown cmd: %s\n", argv[1]);
        return 2;
    }
    return 0;
}
EOF

QTINC=/usr/include/x86_64-linux-gnu/qt6
if [ ! -d "$QTINC/QtCore" ]; then
    echo "[NG] 未找到 Qt6Core 头文件：$QTINC/QtCore"
    exit 1
fi
if ! g++ -std=c++17 -fPIC -O1 "$D/test.cpp" "$SRC/src/collab/ClassIslandPluginInstaller.cpp" \
        -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" -lQt6Core -lpthread \
        -o "$D/ci_test" 2>"$D/compile.log"; then
    echo "[NG] harness 编译失败："
    head -40 "$D/compile.log"
    exit 1
fi
chmod 755 "$D/ci_test"
echo "harness 编译完成"

# 隔离环境执行：只保留 PATH/HOME/XDG，清空 CLASSISLAND_DATA_DIR 与插件源环境变量
run_iso() {  # run_iso HOME [临时环境赋值...] -- 子命令 参数...
    local home="$1"; shift
    local -a envs=(env -i "PATH=$PATH" "HOME=$home"
                   "XDG_CONFIG_HOME=$home/.config"
                   "XDG_DATA_HOME=$home/.local/share"
                   "XDG_CACHE_HOME=$home/.cache"
                   "LANG=C.UTF-8")
    while [ $# -gt 0 ] && [ "$1" != "--" ]; do
        envs+=("$1")
        shift
    done
    [ "${1:-}" = "--" ] && shift
    "${envs[@]}" "$D/ci_test" "$@" 2>&1
}

expect_state() {  # expect_state 描述 输出 期望状态号 期望状态名
    local desc="$1" out="$2" num="$3" name="$4"
    if printf '%s\n' "$out" | grep -q "^STATE $num $name "; then
        ok "$desc（$name）"
    else
        bad "$desc（期望 STATE $num $name，实际：$(printf '%s' "$out" | tr '\n' ' ')）"
    fi
}
field_of() {  # field_of 输出 字段名
    printf '%s\n' "$1" | sed -n "s/^$2 //p" | head -1
}
stat_key() {  # stat_key 文件...
    stat -c '%i %Y' "$@" 2>/dev/null | tr '\n' ' '
}

# ===========================================================================
echo ""
echo "=== 1. 自动探测并安装 ==="
H1="$D/h1"
DR1="$H1/.config/ClassIsland/Data"
T1="$DR1/Plugins/loongpen.coursecollab"
mkdir -p "$DR1"
OUT=$(run_iso "$H1" -- ensure-auto "$D/src")
expect_state "1 自动探测到 ~/.config/ClassIsland/Data 并安装" "$OUT" 2 Installed
[ "$(field_of "$OUT" VERSION)" = "$SRC_VER" ] \
    && ok "1 返回版本号与清单一致（$SRC_VER）" \
    || bad "1 返回版本号不符（期望 $SRC_VER，实际 $(field_of "$OUT" VERSION)）"
[ -f "$T1/manifest.yml" ] && ok "1 目标目录含 manifest.yml" || bad "1 目标目录缺少 manifest.yml"
[ -f "$T1/$ENTRY_DLL" ] && cmp -s "$D/src/$ENTRY_DLL" "$T1/$ENTRY_DLL" \
    && ok "1 目标目录含入口 DLL 且内容一致" || bad "1 入口 DLL 缺失或内容不一致"
[ -f "$T1/icon.png" ] && [ -f "$T1/README.md" ] \
    && ok "1 图标与 README 已安装" || bad "1 图标或 README 缺失"
[ ! -e "$T1/Loongpen.ClassIsland.CourseCollab.cipx" ] \
    && ok "1 .cipx 被跳过未安装" || bad "1 .cipx 被错误安装到插件目录"
STATE1="$H1/.local/share/loongpen/classisland-plugin-install.state"
if [ -f "$STATE1" ]; then
    ok "1 指纹文件已写入（$STATE1）"
    grep -q "^version=$SRC_VER\$" "$STATE1" && ok "1 指纹版本正确" || bad "1 指纹版本不正确"
    grep -q '^sourceDigest=[0-9a-f]\{64\}$' "$STATE1" && ok "1 指纹含源内容摘要" || bad "1 指纹缺少源内容摘要"
    grep -qF "targetDir=$T1" "$STATE1" && ok "1 指纹目标路径正确" || bad "1 指纹目标路径不正确"
else
    bad "1 指纹文件缺失（$STATE1）"
fi
[ "$(run_iso "$H1" -- detect)" = "DETECT $DR1" ] \
    && ok "1 detectClassIslandDataDir 命中自动目录" \
    || bad "1 detectClassIslandDataDir 未命中自动目录"

echo ""
echo "=== 2. 幂等零写入 ==="
S_BEFORE=$(stat_key "$T1/manifest.yml" "$T1/$ENTRY_DLL" "$T1/icon.png" "$T1/README.md" "$STATE1")
sleep 1.1
OUT=$(run_iso "$H1" -- ensure-auto "$D/src")
expect_state "2 内容未变再次调用返回 AlreadyInstalled" "$OUT" 1 AlreadyInstalled
S_AFTER=$(stat_key "$T1/manifest.yml" "$T1/$ENTRY_DLL" "$T1/icon.png" "$T1/README.md" "$STATE1")
if [ "$S_BEFORE" = "$S_AFTER" ]; then
    ok "2 目标文件与指纹 mtime/inode 不变（零写入）"
else
    bad "2 幂等调用发生写入（前：$S_BEFORE 后：$S_AFTER）"
fi

echo ""
echo "=== 3. 目标文件缺失自修复 ==="
rm -f "$T1/$ENTRY_DLL"
OUT=$(run_iso "$H1" -- ensure-auto "$D/src")
expect_state "3 删除目标入口 DLL 后自修复" "$OUT" 4 Repaired
[ -f "$T1/$ENTRY_DLL" ] && cmp -s "$D/src/$ENTRY_DLL" "$T1/$ENTRY_DLL" \
    && ok "3 入口 DLL 已恢复且内容一致" || bad "3 入口 DLL 未正确恢复"

echo ""
echo "=== 4. 保留 .disabled、更新与强制重装 ==="
H2="$D/h2"
SRC4="$D/src4"
cp -a "$D/src" "$SRC4"
DR2="$H2/.config/ClassIsland/Data"
T2="$DR2/Plugins/loongpen.coursecollab"
mkdir -p "$DR2"
OUT=$(run_iso "$H2" -- ensure-auto "$SRC4")
expect_state "4 准备环境首次安装" "$OUT" 2 Installed
touch "$T2/.disabled"
printf 'stale-file' > "$T2/old-extra.dll"
sed -i 's/^version:.*/version: 1.0.0.1/' "$SRC4/manifest.yml"
printf '\n更新内容\n' >> "$SRC4/README.md"
sleep 1.1
OUT=$(run_iso "$H2" -- ensure-auto "$SRC4")
expect_state "4 源内容变化后更新返回 Updated" "$OUT" 3 Updated
grep -q '^version: 1.0.0.1' "$T2/manifest.yml" \
    && ok "4 目标 manifest 已更新到新版本" || bad "4 目标 manifest 未更新"
[ -f "$T2/.disabled" ] && ok "4 更新后保留 .disabled" || bad "4 更新删除了 .disabled"
[ ! -e "$T2/old-extra.dll" ] && ok "4 更新清理了不属于源的旧文件" || bad "4 更新未清理旧文件"
printf 'stale-file-2' > "$T2/old2.dll"
OUT=$(run_iso "$H2" -- reinstall "$SRC4" "$DR2")
expect_state "4 强制重装返回 Reinstalled" "$OUT" 8 Reinstalled
[ -f "$T2/.disabled" ] && ok "4 重装后保留 .disabled" || bad "4 重装删除了 .disabled"
[ ! -e "$T2/old2.dll" ] && ok "4 重装清理了旧文件" || bad "4 重装未清理旧文件"
cmp -s "$SRC4/manifest.yml" "$T2/manifest.yml" && cmp -s "$SRC4/README.md" "$T2/README.md" \
    && ok "4 重装后目标文件与源一致" || bad "4 重装后目标文件与源不一致"

echo ""
echo "=== 5. 目标目录 manifest id 不符时拒绝覆盖 ==="
H3="$D/h3"
DR3="$H3/.config/ClassIsland/Data"
T3="$DR3/Plugins/loongpen.coursecollab"
mkdir -p "$T3"
printf 'id: other.plugin\nname: 其它插件\nversion: 9.9.9.9\n' > "$T3/manifest.yml"
OUT=$(run_iso "$H3" -- ensure-auto "$D/src")
expect_state "5 目标 manifest id 不符时返回 Failed" "$OUT" 7 Failed
if grep -q '^id: other.plugin$' "$T3/manifest.yml" && ! grep -q '^id: loongpen.coursecollab$' "$T3/manifest.yml"; then
    ok "5 目标 manifest 内容未被覆盖"
else
    bad "5 目标 manifest 内容被覆盖"
fi
printf '%s' "$OUT" | grep -q '拒绝覆盖' && ok "5 失败原因说明拒绝覆盖" || bad "5 失败原因未说明拒绝覆盖"

echo ""
echo "=== 6. 手选路径持久化与探测优先级 ==="
H4="$D/h4"
DR4="$H4/.config/ClassIsland/Data"
MAN4="$H4/custom-data"
mkdir -p "$H4/.config" "$MAN4" "$DR4"
run_iso "$H4" -- set-manual "$MAN4" >/dev/null
INI4="$H4/.config/loongpen/classisland.ini"
if [ -f "$INI4" ] && grep -qF "$MAN4" "$INI4" && grep -q '^dataDir=' "$INI4"; then
    ok "6 classisland.ini 写入 install/dataDir"
else
    bad "6 classisland.ini 未正确写入（$INI4）"
fi
[ "$(run_iso "$H4" -- manual)" = "MANUAL $MAN4" ] \
    && ok "6 manualClassIslandDataDir 读回一致" \
    || bad "6 manualClassIslandDataDir 读回不一致"
[ "$(run_iso "$H4" -- detect)" = "DETECT $MAN4" ] \
    && ok "6 detect 优先手选路径（高于自动探测目录）" \
    || bad "6 detect 未优先手选路径"
run_iso "$H4" -- clear-manual >/dev/null
[ "$(run_iso "$H4" -- manual)" = "MANUAL" ] \
    && ok "6 clearManualClassIslandDataDir 后读回为空" \
    || bad "6 clearManualClassIslandDataDir 后仍有残留值"
[ "$(run_iso "$H4" -- detect)" = "DETECT $DR4" ] \
    && ok "6 清除手选后回退自动探测目录" \
    || bad "6 清除手选后未回退自动探测"
H4B="$D/h4-env-dir"
mkdir -p "$H4B"
[ "$(run_iso "$H4" "CLASSISLAND_DATA_DIR=$H4B" -- detect)" = "DETECT $H4B" ] \
    && ok "6 CLASSISLAND_DATA_DIR 优先级最高" \
    || bad "6 CLASSISLAND_DATA_DIR 未覆盖自动探测"

echo ""
echo "=== 7. 卸载仅删插件目录与指纹，保留插件配置 ==="
H5="$D/h5"
DR5="$H5/.config/ClassIsland/Data"
T5="$DR5/Plugins/loongpen.coursecollab"
mkdir -p "$DR5"
OUT=$(run_iso "$H5" -- ensure-auto "$D/src")
expect_state "7 准备环境首次安装" "$OUT" 2 Installed
PROF5="$DR5/Config/Plugins/loongpen.coursecollab/course-profiles.json"
mkdir -p "$(dirname "$PROF5")"
printf '{"schemaVersion":1,"global":{"enabled":true}}\n' > "$PROF5"
mkdir -p "$DR5/Plugins/other.plugin"
printf 'id: other.plugin\n' > "$DR5/Plugins/other.plugin/manifest.yml"
STATE5="$H5/.local/share/loongpen/classisland-plugin-install.state"
[ -f "$STATE5" ] && ok "7 安装指纹存在" || bad "7 安装指纹缺失"
OUT=$(run_iso "$H5" -- uninstall "$DR5")
expect_state "7 卸载返回 Uninstalled" "$OUT" 9 Uninstalled
[ ! -e "$T5" ] && ok "7 插件目录已删除" || bad "7 插件目录未删除"
[ ! -e "$STATE5" ] && ok "7 安装指纹已删除" || bad "7 安装指纹未删除"
if [ -f "$PROF5" ] && grep -q 'schemaVersion' "$PROF5"; then
    ok "7 course-profiles.json 保留且内容完好"
else
    bad "7 course-profiles.json 被删除或损坏"
fi
[ -f "$DR5/Plugins/other.plugin/manifest.yml" ] \
    && ok "7 其它插件目录未受影响" || bad "7 其它插件目录被误删"
OUT=$(run_iso "$H5" -- uninstall "$DR5")
expect_state "7 再次卸载返回 NotInstalled" "$OUT" 10 NotInstalled

echo ""
echo "=== 8. root 运行生产入口跳过安装 ==="
H6="$D/h6"
DR6="$H6/.config/ClassIsland/Data"
mkdir -p "$DR6"
OUT=$(run_iso "$H6" "LOONGPEN_CLASSISLAND_PLUGIN_SOURCE=$D/src" -- prod)
expect_state "8 root 下生产入口返回 SkippedRoot" "$OUT" 5 SkippedRoot
[ ! -e "$DR6/Plugins" ] && ok "8 root 跳过不创建 Plugins 目录" || bad "8 root 跳过仍创建了 Plugins 目录"
[ ! -e "$H6/.local/share/loongpen/classisland-plugin-install.state" ] \
    && ok "8 root 跳过不写安装指纹" || bad "8 root 跳过仍写入了安装指纹"
printf '%s' "$OUT" | grep -q 'root' && ok "8 提示文案说明 root 原因" || bad "8 提示文案未说明 root 原因"

echo ""
echo "=== 9. 未检测到 ClassIsland 时跳过且不创建目录 ==="
H7="$D/h7"
mkdir -p "$H7/.config" "$H7/.local/share" "$H7/.cache"
OUT=$(run_iso "$H7" -- ensure-auto "$D/src")
expect_state "9 干净 HOME 下无数据目录返回 NoClassIsland" "$OUT" 6 NoClassIsland
[ ! -e "$H7/.config/ClassIsland" ] && ok "9 未创建 ClassIsland 目录" || bad "9 创建了无关的 ClassIsland 目录"
[ ! -e "$H7/.local/share/loongpen/classisland-plugin-install.state" ] \
    && ok "9 未写入安装指纹" || bad "9 写入了安装指纹"
[ "$(run_iso "$H7" -- detect)" = "DETECT" ] \
    && ok "9 探测返回空" || bad "9 探测未返回空"

H9="$D/h9"
mkdir -p "$H9"
chmod 777 "$H9"
OUTN=$(runuser -u nobody -- env -i \
    PATH="$PATH" \
    HOME="$H9" \
    XDG_CONFIG_HOME="$H9/.config" \
    XDG_DATA_HOME="$H9/.local/share" \
    XDG_CACHE_HOME="$H9/.cache" \
    LANG=C.UTF-8 \
    "LOONGPEN_CLASSISLAND_PLUGIN_SOURCE=$D/src" \
    "$D/ci_test" prod 2>&1)
expect_state "9 非 root 生产入口无数据目录返回 NoClassIsland" "$OUTN" 6 NoClassIsland
[ ! -e "$H9/.config/ClassIsland" ] \
    && ok "9 非 root 生产入口未创建 ClassIsland 目录" || bad "9 非 root 生产入口创建了无关目录"

echo ""
echo "=== 10. 运行中 ClassIsland 进程（文件夹版）探测 ==="
CIROOT="$D/ciroot"
mkdir -p "$CIROOT/data"
cp /bin/sleep "$CIROOT/ClassIsland"
chmod 755 "$CIROOT/ClassIsland"
"$CIROOT/ClassIsland" 300 &
CI_PID=$!
sleep 0.5
if kill -0 "$CI_PID" 2>/dev/null; then
    ok "10 模拟 ClassIsland 进程已启动"
else
    bad "10 模拟 ClassIsland 进程未存活"
fi
H10="$D/h10"
mkdir -p "$H10/.config" "$H10/.local/share" "$H10/.cache"
[ "$(run_iso "$H10" -- detect)" = "DETECT $CIROOT/data" ] \
    && ok "10 运行中进程推算自动探测命中 <包根>/data" \
    || bad "10 运行中进程未命中 <包根>/data（实际：$(run_iso "$H10" -- detect)）"
OUT=$(run_iso "$H10" -- ensure-auto "$D/src")
expect_state "10 按进程推算目录自动安装" "$OUT" 2 Installed
[ -f "$CIROOT/data/Plugins/loongpen.coursecollab/manifest.yml" ] \
    && ok "10 插件安装到进程推算的 data 目录" || bad "10 插件未安装到进程推算目录"
kill "$CI_PID" 2>/dev/null
wait "$CI_PID" 2>/dev/null
CI_PID=""

# 10b) bin 布局：<包根>/bin/ClassIsland + <包根>/data（本体 packagingRoot = exeDir/..）
CIBIN="$D/ciroot-bin"
mkdir -p "$CIBIN/bin" "$CIBIN/data"
cp /bin/sleep "$CIBIN/bin/ClassIsland"
chmod 755 "$CIBIN/bin/ClassIsland"
"$CIBIN/bin/ClassIsland" 300 &
CI_PID=$!
sleep 0.5
[ "$(run_iso "$H10" -- detect)" = "DETECT $CIBIN/data" ] \
    && ok "10 bin 布局进程推算自动探测命中 <包根>/data" \
    || bad "10 bin 布局未命中 <包根>/data（实际：$(run_iso "$H10" -- detect)）"
kill "$CI_PID" 2>/dev/null
wait "$CI_PID" 2>/dev/null
CI_PID=""

# 10c) 进程环境变量 ClassIsland_PackageRoot 指定包根（exe 所在位置推算不出该 data 目录）
CIPKG="$D/ciroot-pkg"
CIPKG_BIN="$D/ciroot-pkg-bin"
mkdir -p "$CIPKG/data" "$CIPKG_BIN/bin"
cp /bin/sleep "$CIPKG_BIN/bin/ClassIsland"
chmod 755 "$CIPKG_BIN/bin/ClassIsland"
env -i PATH="$PATH" "ClassIsland_PackageRoot=$CIPKG" "$CIPKG_BIN/bin/ClassIsland" 300 &
CI_PID=$!
sleep 0.5
[ "$(run_iso "$H10" -- detect)" = "DETECT $CIPKG/data" ] \
    && ok "10 ClassIsland_PackageRoot 优先命中 <包根>/data" \
    || bad "10 ClassIsland_PackageRoot 未生效（实际：$(run_iso "$H10" -- detect)）"
kill "$CI_PID" 2>/dev/null
wait "$CI_PID" 2>/dev/null
CI_PID=""

echo ""
echo "=== 11. 只读探测 inspectClassIslandPluginStatus（启动不自动安装） ==="
H11="$D/h11"
CID="$D/ciroot-probe/data"
mkdir -p "$H11/.config" "$H11/.local/share" "$H11/.cache" "$CID"
OUT=$(run_iso "$H11" -- inspect "$D/src" "$CID")
expect_state "11 空数据目录只读探测返回 NotInstalled" "$OUT" 10 NotInstalled
[ ! -e "$CID/Plugins" ] \
    && ok "11 只读探测未创建 Plugins 目录" || bad "11 只读探测创建了 Plugins 目录"
[ ! -e "$H11/.local/share/loongpen/classisland-plugin-install.state" ] \
    && ok "11 只读探测未写安装指纹" || bad "11 只读探测写了安装指纹"

OUT=$(run_iso "$H11" -- ensure "$D/src" "$CID")
expect_state "11 手动安装基线" "$OUT" 2 Installed
OUT=$(run_iso "$H11" -- inspect "$D/src" "$CID")
expect_state "11 安装后只读探测返回 AlreadyInstalled" "$OUT" 1 AlreadyInstalled

# 删除入口 DLL 模拟旧版/不完整安装：探测应报 Outdated 且不得自动修复
rm -f "$CID/Plugins/loongpen.coursecollab/$ENTRY_DLL"
OUT=$(run_iso "$H11" -- inspect "$D/src" "$CID")
expect_state "11 文件缺失时只读探测返回 Outdated" "$OUT" 11 Outdated
[ ! -f "$CID/Plugins/loongpen.coursecollab/$ENTRY_DLL" ] \
    && ok "11 Outdated 后只读探测未自动写回文件" \
    || bad "11 Outdated 后只读探测写入了文件"

OUT=$(run_iso "$H11" "CLASSISLAND_DATA_DIR=$CID" -- inspect-auto "$D/src")
expect_state "11 自动探测命中数据目录仍返回 Outdated（只读不写盘）" "$OUT" 11 Outdated
[ ! -f "$CID/Plugins/loongpen.coursecollab/$ENTRY_DLL" ] \
    && ok "11 自动探测不安装、不写回缺失文件" || bad "11 自动探测改写了插件目录"

echo ""
echo "=== 12. 加固回归：BOM 清单 / 卸载安全校验 / dotnet 启动识别 ==="
H12="$D/h12"
SRCBOM="$D/srcbom"
cp -a "$D/src" "$SRCBOM"
printf '\357\273\277' | cat - "$SRCBOM/manifest.yml" > "$SRCBOM/manifest.yml.bom"
mv "$SRCBOM/manifest.yml.bom" "$SRCBOM/manifest.yml"
DR12="$H12/.config/ClassIsland/Data"
mkdir -p "$DR12"
OUT=$(run_iso "$H12" -- ensure-auto "$SRCBOM")
expect_state "12 带 UTF-8 BOM 的 manifest 可正常识别安装" "$OUT" 2 Installed

H12B="$D/h12b"
DR12B="$H12B/.config/ClassIsland/Data"
T12B="$DR12B/Plugins/loongpen.coursecollab"
mkdir -p "$T12B"
printf 'id: other.plugin\nname: 其它插件\n' > "$T12B/manifest.yml"
OUT=$(run_iso "$H12B" -- uninstall "$DR12B")
expect_state "12 卸载遇到其它插件清单时拒绝删除" "$OUT" 7 Failed
[ -f "$T12B/manifest.yml" ] && grep -q '^id: other.plugin$' "$T12B/manifest.yml" \
    && ok "12 其它插件目录内容未被误删" || bad "12 其它插件目录被误删或改写"

H12C="$D/h12c"
DR12C="$H12C/.config/ClassIsland/Data"
REAL12="$D/real-other-plugin"
mkdir -p "$DR12C/Plugins" "$REAL12"
printf 'id: other.plugin\n' > "$REAL12/manifest.yml"
ln -s "$REAL12" "$DR12C/Plugins/loongpen.coursecollab"
OUT=$(run_iso "$H12C" -- uninstall "$DR12C")
expect_state "12 目标为符号链接时拒绝卸载" "$OUT" 7 Failed
[ -f "$REAL12/manifest.yml" ] && ok "12 符号链接目标目录未被误删" || bad "12 符号链接目标目录被误删"
[ -L "$DR12C/Plugins/loongpen.coursecollab" ] && ok "12 符号链接本身未被删除" || bad "12 符号链接本身被删除"

CIDOT="$D/ciroot-dotnet"
mkdir -p "$CIDOT/data" "$CIDOT/bin"
: > "$CIDOT/bin/ClassIsland.dll"
python3 -c 'import sys,time; time.sleep(300)' "$CIDOT/bin/ClassIsland.dll" &
DOT_PID=$!
sleep 0.5
if kill -0 "$DOT_PID" 2>/dev/null; then
    [ "$(run_iso "$H10" -- detect)" = "DETECT $CIDOT/data" ] \
        && ok "12 dotnet ClassIsland.dll 进程推算 <包根>/data" \
        || bad "12 dotnet 启动方式未命中 <包根>/data（实际：$(run_iso "$H10" -- detect)）"
else
    bad "12 模拟 dotnet 进程未存活"
fi
kill "$DOT_PID" 2>/dev/null
wait "$DOT_PID" 2>/dev/null

echo ""
echo "RESULT: PASS=$PASS FAIL=$FAIL"
[ "$FAIL" -eq 0 ]
