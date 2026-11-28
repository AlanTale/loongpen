#!/usr/bin/env bash
# ============================================================================
# lp-addon-perm-test.sh —— WPS 加载项安装器的**权限加固**回归
#
# 背景：现场最常见的加载项安装失败是权限/身份问题（历史 sudo 遗留 root 属主、
#       只读家目录、以 root 启动）。本脚本以非 root 用户（nobody）调用安装器，
#       验证 AddonInstallResult::permissionIssue 能把“权限不足”与其它失败区分开，
#       从而让 main.cpp 给出可执行的 chown 修复命令；同时验证手工脚本拒绝 root。
#
# 用例：
#   P1 正常目录                                   → Installed(2) / perm=0
#   P2 jsaddons 目录不可写（管理员 0555）          → Failed(5)    / perm=1
#   P3 publish.xml 属于 root（目录可写、文件 644） → Failed(5)    / perm=1
#   P4 publish.xml 不可读（0000）                  → Failed(5)    / perm=1
#   P5 生产入口以 root 运行                        → SkippedRoot(4)/ perm=0
#   P6 userData 根落在只读路径                     → Failed(5)    / perm=1
#   P7 install-wps-addon.sh 以 root 运行           → 退出码 2 且给出 sudo 提示
#
# 用法：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-addon-perm-test.sh
# ============================================================================
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
D=/tmp/lp-addon-perm
PASS=0; FAIL=0
ok(){ echo "[OK] $1"; PASS=$((PASS+1)); }
bad(){ echo "[NG] $1"; FAIL=$((FAIL+1)); }

command -v runuser >/dev/null 2>&1 || { echo "缺少 runuser"; exit 1; }
id nobody >/dev/null 2>&1 || { echo "缺少 nobody 用户"; exit 1; }

rm -rf "$D"; mkdir -p "$D/src"
cp "$SRC/packaging/wps-addon/index.html" "$SRC/packaging/wps-addon/manifest.xml" "$SRC/packaging/wps-addon/main.js" "$SRC/packaging/wps-addon/ribbon.xml" "$D/src/"

cat > "$D/test.cpp" <<'EOF'
#include <QCoreApplication>
#include <cstdio>
#include <unistd.h>

#include "wps/WpsAddonInstaller.h"

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    lp::AddonInstallResult r;
    if (argc >= 3) {
        r = lp::ensureWpsAddonInstalled(QString::fromLocal8Bit(argv[1]),
                                        QString::fromLocal8Bit(argv[2]));
    } else {
        r = lp::ensureWpsAddonInstalled();   // 生产入口：走 euid/HOME 判定
    }
    std::printf("euid=%d state=%d perm=%d\n%s\n", static_cast<int>(::geteuid()),
                static_cast<int>(r.state), r.permissionIssue ? 1 : 0,
                r.message.toUtf8().constData());
    return 0;
}
EOF

QTINC=/usr/include/x86_64-linux-gnu/qt6
g++ -std=c++17 -fPIC -O1 "$D/test.cpp" "$SRC/src/wps/WpsAddonInstaller.cpp" \
    -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" -lQt6Core -lpthread \
    -o "$D/test_addon" 2>&1 | head -20
[ -x "$D/test_addon" ] || { echo "编译失败"; exit 1; }
chmod 755 "$D" "$D/src" "$D/test_addon"
chmod 644 "$D/src/index.html" "$D/src/manifest.xml" "$D/src/main.js" "$D/src/ribbon.xml"

run_nobody(){ runuser -u nobody -- "$D/test_addon" "$D/src" "$1" 2>&1; }
expect(){ # expect 描述 输出 期望state 期望perm
    local desc=$1 out=$2 st=$3 pm=$4
    if printf '%s\n' "$out" | grep -q "^euid=.* state=$st perm=$pm$"; then
        ok "$desc（state=$st perm=$pm）"
    else
        bad "$desc（期望 state=$st perm=$pm，实际：$(printf '%s' "$out" | tr '\n' ' ')）"
    fi
}

echo "=== P1 正常（用户目录可写）==="
mkdir -p "$D/A/Kingsoft/wps/jsaddons"
chmod 755 "$D/A" "$D/A/Kingsoft" "$D/A/Kingsoft/wps"
chown -R nobody:nogroup "$D/A" 2>/dev/null || chown -R nobody:nobody "$D/A"
expect "P1 正常安装成功" "$(run_nobody "$D/A")" 2 0

echo ""
echo "=== P2 jsaddons 目录不可写（管理员 0555）==="
mkdir -p "$D/B/Kingsoft/wps/jsaddons"
chmod 755 "$D/B" "$D/B/Kingsoft" "$D/B/Kingsoft/wps"; chmod 555 "$D/B/Kingsoft/wps/jsaddons"
expect "P2 目录不可写被判为权限问题" "$(run_nobody "$D/B")" 5 1

echo ""
echo "=== P3 publish.xml 属于 root（目录可写、文件 644）==="
U3="$D/C/Kingsoft/wps/jsaddons"
mkdir -p "$U3"; chmod 777 "$D/C" "$D/C/Kingsoft" "$D/C/Kingsoft/wps" "$U3"
printf '<jsplugins>\n  <jsplugin name="other" version="1.0" type="wpp" url="other_1.0"/>\n</jsplugins>\n' > "$U3/publish.xml"
chmod 644 "$U3/publish.xml"; chown root:root "$U3/publish.xml"
expect "P3 文件属主 root 导致不可写 → 权限问题" "$(run_nobody "$D/C")" 5 1
grep -q 'name="other"' "$U3/publish.xml" && ok "P3 其它加载项条目未丢失" || bad "P3 其它加载项条目被破坏"

echo ""
echo "=== P4 publish.xml 不可读（0000）==="
U4="$D/D/Kingsoft/wps/jsaddons"
mkdir -p "$U4"; chmod 777 "$D/D" "$D/D/Kingsoft" "$D/D/Kingsoft/wps" "$U4"
printf '<jsplugins/>\n' > "$U4/publish.xml"; chmod 000 "$U4/publish.xml"; chown root:root "$U4/publish.xml"
expect "P4 文件不可读 → 权限问题" "$(run_nobody "$D/D")" 5 1

echo ""
echo "=== P5 生产入口以 root 运行 ==="
OUT=$("$D/test_addon" 2>&1)
expect "P5 root 运行被跳过（SkippedRoot）" "$OUT" 4 0
printf '%s\n' "$OUT" | grep -q "不要使用 sudo\|以 root 运行" && ok "P5 提示文案包含 root 原因" \
    || bad "P5 提示文案未说明 root 原因"

echo ""
echo "=== P6 userData 根落在只读路径 ==="
expect "P6 只读路径 → 权限问题" "$(run_nobody /proc/lp-addon-perm-not-writable)" 5 1

echo ""
echo "=== P7 install-wps-addon.sh 拒绝 root ==="
OUT=$(bash "$SRC/packaging/wps-addon/install-wps-addon.sh" 2>&1); RC=$?
[ "$RC" -eq 2 ] && ok "P7 脚本以 root 运行返回 2" || bad "P7 脚本退出码=$RC（期望 2）"
printf '%s\n' "$OUT" | grep -q "不要使用 sudo" && ok "P7 提示用户改用桌面用户" \
    || bad "P7 未给出 sudo 提示"

echo ""
echo "=== P8 jsaddons 目录 0555 但目标文件 0666（父目录不可写的漏判场景）==="
# QSaveFile 先在目标同目录建临时文件再 rename：目录不可写时，文件本身的 0666
# 无济于事。只看文件可写位的判定会漏掉这一常见组合（root 属主 + 管理员锁目录）。
U8="$D/E/Kingsoft/wps/jsaddons"
mkdir -p "$U8/loongpen_1.0.0"
cp "$D/src/index.html" "$D/src/manifest.xml" "$D/src/main.js" "$D/src/ribbon.xml" "$U8/loongpen_1.0.0/"
chmod 666 "$U8/loongpen_1.0.0/index.html" "$U8/loongpen_1.0.0/manifest.xml" "$U8/loongpen_1.0.0/main.js" "$U8/loongpen_1.0.0/ribbon.xml"
printf '<jsplugins/>\n' > "$U8/publish.xml"; chmod 666 "$U8/publish.xml"
chown -R root:root "$D/E"
chmod 755 "$D/E" "$D/E/Kingsoft" "$D/E/Kingsoft/wps"
chmod 555 "$U8"
expect "P8 父目录不可写 → 仍判权限问题" "$(run_nobody "$D/E")" 5 1

echo ""
echo "RESULT: PASS=$PASS FAIL=$FAIL"
[ $FAIL -eq 0 ]
