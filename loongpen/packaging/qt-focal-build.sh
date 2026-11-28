#!/usr/bin/env bash
# qt-focal-build.sh —— 在 focal(glibc 2.31) chroot 内编译 Qt 6.2.4 qtbase
# 产物：/root/focal/opt/qt6（供低 glibc 自包含打包使用）
set -u
LOG=/root/qt-build.log

chroot /root/focal bash -c "
cd /root/qtbase-everywhere-src-6.2.4
mkdir -p build && cd build
../configure -prefix /opt/qt6 -release -opensource -confirm-license \
    -submodules qtbase -nomake examples -nomake tests \
    -no-opengl -no-icu -no-glib -no-eglfs -no-linuxfb -no-vulkan \
    -xcb > /root/qt-configure.log 2>&1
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
cd /root/qtbase-everywhere-src-6.2.4/build
cmake --build . -j\$(nproc) >> /root/qt-make.log 2>&1 && \
cmake --install . >> /root/qt-make.log 2>&1
echo MAKE_EXIT=\$?
echo INSTALL_EXIT=\$?
ls /opt/qt6/lib/libQt6Widgets.so.6
" >> "$LOG" 2>&1

grep -E "MAKE_EXIT|INSTALL_EXIT" "$LOG"
if grep -q "MAKE_EXIT=0" "$LOG" && grep -q "INSTALL_EXIT=0" "$LOG"; then
    echo QT_BUILD_OK
else
    echo "=== MAKE FAILED ==="
    grep -aE "error:|Error [0-9]" /root/focal/root/qt-make.log | head -30
    exit 2
fi
