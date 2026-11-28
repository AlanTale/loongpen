#!/usr/bin/env bash
# wsl-build.sh —— WSL 编译验证辅助脚本（x86_64 编译检查，非交付产物）
# 用法：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/loongpen/wsl-build.sh
set -eu
SRC=/mnt/d/.wuzhou_app/AI/PPT/loongpen
DST=/root/loongpen
LOG=/root/loongpen-build.log

# 同步源码（Windows 侧编辑后直接重跑即可；build 缓存一并清理，
# 源文件增删后陈旧 CMake 缓存会造成假失败）
mkdir -p "$DST"
rm -rf "$DST/src" "$DST/build"
cp -r "$SRC/src" "$DST/src"
cp "$SRC/CMakeLists.txt" "$DST/CMakeLists.txt"

cd "$DST"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release > "$LOG" 2>&1 || {
    echo "=== CMAKE CONFIGURE FAILED ==="
    grep -a -E -i "error" "$LOG" | head -20
    exit 2
}

code=0
cmake --build build -j"$(nproc)" >> "$LOG" 2>&1 || code=$?
echo "build exit=$code"
echo "=== errors (first 40) ==="
grep -a -E "error:|Error [0-9]" "$LOG" | head -40
echo "=== tail ==="
tail -3 "$LOG"
exit $code
