#!/usr/bin/env bash
# verify-selfcontained.sh —— 自包含 deb 终验（glibc 符号版本 + 架构 + 结构）
#
# 旧实现只打印符号版本、不做任何断言，缺依赖/架构不符/GLIBC 超限时仍以 0 退出
# 并把产物复制进交付目录，形成"验证通过"的假象。现在任何一项不满足即非 0 退出，
# 且**不覆盖**交付目录中的已有产物。
set -euo pipefail

FOCAL=/root/focal
DEB=/root/loongpen-selfcontained.deb
OUT_DIR=/mnt/d/.wuzhou_app/AI/PPT/loongpen/packaging
EXPECTED_ARCH="${LOONGPEN_EXPECTED_ARCH:-amd64}"
MAX_GLIBC="2.31"
fail=0

die() { echo "FAIL: $*" >&2; fail=1; }

# $1 = chroot 内路径；输出该 ELF 要求的最高 GLIBC 符号版本
max_glibc_of() {
    chroot "$FOCAL" bash -c "objdump -T '$1' 2>/dev/null" \
        | grep -oE 'GLIBC_[0-9.]+' | sed 's/^GLIBC_//' | sort -uV | tail -1 || true
}

echo "=== 1. loongpen 二进制 GLIBC 符号版本（要求 <= $MAX_GLIBC）==="
BIN_MAX="$(max_glibc_of /root/loongpen-bin)"
echo "最高 GLIBC: ${BIN_MAX:-<无>}"
if [ -z "$BIN_MAX" ]; then
    die "无法读取 /root/loongpen-bin 的 GLIBC 符号（二进制缺失或 objdump 不可用）"
else
    dpkg --compare-versions "$BIN_MAX" le "$MAX_GLIBC" \
        || die "二进制要求 GLIBC_$BIN_MAX > $MAX_GLIBC（目标机 glibc 2.31 无法运行）"
fi

echo "=== 2. 随包 Qt Core 的 GLIBC 符号版本 ==="
QTCORE="$(chroot "$FOCAL" bash -c 'ls /opt/qt6/lib/libQt6Core.so.6* 2>/dev/null | head -1' || true)"
if [ -z "$QTCORE" ]; then
    die "未找到 /opt/qt6/lib/libQt6Core.so.6*"
else
    QT_MAX="$(max_glibc_of "$QTCORE")"
    echo "$QTCORE 最高 GLIBC: ${QT_MAX:-<无>}"
    if [ -z "$QT_MAX" ]; then
        die "无法读取 Qt6Core 的 GLIBC 符号"
    else
        dpkg --compare-versions "$QT_MAX" le "$MAX_GLIBC" \
            || die "Qt6Core 要求 GLIBC_$QT_MAX > $MAX_GLIBC"
    fi
fi

echo "=== 3. deb 架构 ==="
ARCH="$(dpkg-deb -f "$DEB" Architecture)"
CHROOT_ARCH="$(chroot "$FOCAL" dpkg --print-architecture)"
echo "deb=$ARCH chroot=$CHROOT_ARCH expected=$EXPECTED_ARCH"
[ "$ARCH" = "$EXPECTED_ARCH" ] || die "deb 架构 $ARCH != 期望 $EXPECTED_ARCH"
[ "$ARCH" = "$CHROOT_ARCH" ] || die "deb 架构 $ARCH != chroot 实际架构 $CHROOT_ARCH"

echo "=== 4. 关键路径存在 ==="
LISTING="$(dpkg-deb -c "$DEB")"
for p in usr/bin/loongpen usr/lib/loongpen/bin/loongpen \
         usr/lib/loongpen/plugins/platforms/libqxcb.so \
         usr/lib/loongpen/plugins/tls/libqopensslbackend.so \
         usr/lib/loongpen/lib/libssl.so.1.1 \
         usr/lib/loongpen/lib/libcrypto.so.1.1 \
         usr/lib/loongpen/loongpen-updater \
         usr/share/polkit-1/actions/local.loongpen.updater.policy \
         usr/lib/loongpen/wps-addon/main.js \
         usr/lib/loongpen/classisland-plugin/manifest.yml \
         usr/lib/loongpen/classisland-plugin/Loongpen.ClassIsland.CourseCollab.dll \
         usr/lib/loongpen/classisland-plugin/icon.png \
         etc/xdg/autostart/loongpen.desktop; do
    if ! grep -q "\./$p$" <<<"$LISTING"; then
        die "deb 缺少 $p"
    fi
done

echo "=== 5. 元信息 ==="
dpkg-deb -f "$DEB" Package Version Architecture Depends

if [ "$fail" -ne 0 ]; then
    echo "VERIFY FAILED：产物未复制到交付目录" >&2
    exit 1
fi
cp "$DEB" "$OUT_DIR/"
ls -lh "$OUT_DIR"/*.deb
echo VERIFY_DONE
