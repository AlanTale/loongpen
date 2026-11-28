#!/usr/bin/env bash
# lp-debcheck.sh —— deb 冒烟测试：解包后在 Xvfb 下运行解包二进制
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PKG="$(cd "$S/../.." && pwd)/loongpen/packaging"
export DISPLAY=:99
# 显式锁定 xcb：环境里若残留 WAYLAND_DISPLAY，Qt 会先尝试 wayland 插件。
export QT_QPA_PLATFORM=xcb

pkill Xvfb 2>/dev/null; pkill loongpen 2>/dev/null; sleep 1
Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 &
sleep 1

FAIL=0
smoke() {  # smoke 名称 解包目录 二进制 deb
    local name="$1" dir="$2" bin="$3" deb="$4" log
    log="/root/debcheck-$name.log"
    rm -rf "$dir"; mkdir -p "$dir"
    dpkg -x "$deb" "$dir"
    "$bin" >"$log" 2>&1 &
    local pid=$!
    sleep 4
    if kill -0 "$pid" 2>/dev/null; then
        echo "[OK] $name 二进制可运行（4s 存活）"
    else
        echo "[NG] $name 二进制启动失败"; cat "$log"; FAIL=$((FAIL+1))
    fi
    kill "$pid" 2>/dev/null
}

shopt -s nullglob
NORM=("$PKG"/loongpen_[0-9]*.deb)
shopt -u nullglob
if [ ${#NORM[@]} -eq 0 ]; then
    echo "[跳过] 未找到普通 deb：$PKG/loongpen_*.deb"
else
    echo "--- 普通deb内容 ---"
    dpkg -c "${NORM[0]}" | awk '{print $6}' | head -12
    smoke "普通deb" /root/debcheck /root/debcheck/usr/bin/loongpen "${NORM[0]}"
fi

SC="$PKG/loongpen-selfcontained.deb"
[ -f "$SC" ] || SC=/root/loongpen-selfcontained.deb
if [ -f "$SC" ]; then
    smoke "自包含deb" /root/sccheck /root/sccheck/usr/bin/loongpen "$SC"
    echo "--- 自包含deb内容（lib 计数）---"
    ls /root/sccheck/usr/lib/loongpen/lib | wc -l
else
    echo "[跳过] 未找到自包含 deb：$SC"
fi

pkill loongpen 2>/dev/null
pkill Xvfb 2>/dev/null
[ "$FAIL" -eq 0 ] && echo DONE || { echo "FAIL=$FAIL"; exit 1; }
