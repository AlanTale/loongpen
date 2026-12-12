#!/usr/bin/env bash
# qt-focal-build.sh —— 在 focal(glibc 2.31) chroot 内编译 Qt 6.2.4 qtbase
# 产物：/root/focal/opt/qt6（供低 glibc 自包含打包使用）
#
# 注意：自动更新需要 HTTPS，Qt 必须以 -openssl-runtime 配置编译，否则
# QtNetwork 会定义 QT_NO_SSL、且不会生成 plugins/tls/libqopensslbackend.so。
# 因此先用 apt 在 chroot 内安装 libssl-dev，再在全新构建目录中配置。
set -u
LOG=/root/qt-build.log

chroot /root/focal bash -c "
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq >/dev/null 2>&1
apt-get install -y -qq --no-install-recommends libssl-dev >/dev/null 2>&1
cd /root/qtbase-everywhere-src-6.2.4
# 全新构建目录：既有 build/ 的 CMakeCache 里 FEATURE_ssl=OFF，直接复用不会
# 重新评估特性，必须从干净缓存开始才能启用 OpenSSL。
rm -rf build-ssl && mkdir -p build-ssl && cd build-ssl
../configure -prefix /opt/qt6 -release -opensource -confirm-license \
    -nomake examples -nomake tests \
    -no-opengl -no-icu -no-glib -no-eglfs -no-linuxfb -no-vulkan \
    -xcb -openssl-runtime > /root/qt-configure.log 2>&1
echo CONFIGURE_EXIT=\$?
tail -5 /root/qt-configure.log
" > "$LOG" 2>&1

if ! grep -q "CONFIGURE_EXIT=0" "$LOG"; then
    echo "=== CONFIGURE FAILED ==="
    tail -20 /root/focal/root/qt-configure.log 2>/dev/null
    exit 2
fi
echo "configure OK, building..."

chroot /root/focal bash -c "
cd /root/qtbase-everywhere-src-6.2.4/build-ssl
cmake --build . -j\$(nproc) >> /root/qt-make.log 2>&1
echo MAKE_EXIT=\$?
cmake --install . >> /root/qt-make.log 2>&1
echo INSTALL_EXIT=\$?
ls /opt/qt6/lib/libQt6Widgets.so.6
ls /opt/qt6/plugins/tls/libqopensslbackend.so
" >> "$LOG" 2>&1

grep -E "MAKE_EXIT|INSTALL_EXIT" "$LOG"
if grep -q "MAKE_EXIT=0" "$LOG" && grep -q "INSTALL_EXIT=0" "$LOG" \
   && [ -f /root/focal/opt/qt6/plugins/tls/libqopensslbackend.so ]; then
    echo QT_BUILD_OK
else
    echo "=== MAKE FAILED ==="
    grep -aE "error:|Error [0-9]" /root/focal/root/qt-make.log | head -30
    exit 2
fi
