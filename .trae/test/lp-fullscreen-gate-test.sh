#!/usr/bin/env bash
# ============================================================================
# lp-fullscreen-gate-test.sh —— 放映判定回归：**只认 WPS 加载项**
#
# 策略（详见 src/wps/WpsMonitorImpl.h）：
#   放映状态唯一来源 = WPS 加载项桥：
#     · SlideShowBegin 事件 或 show=1  → 立即进入放映
#     · SlideShowEnd   事件           → 立即退出放映（官方退场事实）
#     · show=0 持续 kExitConfirmMs    → 退出放映（1.5s 确认窗口，抑制判定抖动）
#     · 放映中加载项心跳中断 > 10s     → 判定退场（WPS 崩溃兜底）
#   XCB 窗口特征（WM 声明 FULLSCREEN / 几何覆盖 ≥95%）与 D-Bus 状态属性
#   **不再参与放映判定**：前者区分不了"编辑窗口铺满整屏"与"真放映"，
#   后者各 WPS 版本不稳定；它们只保留几何（XCB）与页码（D-Bus）职责。
#
# 用例：
#   S1  编辑态窗口铺满整屏（有 WM 装饰，无加载项事件）→ 不进入放映
#   S2  铺满整屏且无装饰（旧几何回退会误判的场景）→ 仍不进入放映
#   S3  WM 声明 FULLSCREEN（旧属性判据会误判的场景）→ 仍不进入放映
#   S4  begin → 进入放映；end → 退出放映（状态只随加载项变化）
#   S5  心跳 show=1（无 begin）→ 进入；show=0 持续 → 确认窗口到期后退场
#   S6  show=3 / 缺省（=未给结论）→ 沿用既有判定，不得抖动
#   S7  show=1/0 反复交替 → 不得建/拆 UI（侧边栏闪烁抑制，现场缺陷回归）
#   S8  心跳中断 >10s（WPS 崩溃/强杀）→ 自动退场，UI 不永久残留
#
# 加载项一侧由 curl 直接 POST 模拟（协议见 src/wps/WpsBridge.h）；真机上这些
# 事件由 packaging/wps-addon/main.js 发出，show 字段来自其 probeShow() 探针。
#
# 用法：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-fullscreen-gate-test.sh
# ============================================================================
set -u
export DISPLAY=:99
# 显式锁定 xcb：环境里若残留 WAYLAND_DISPLAY（WSL/宿主透传），Qt 会先尝试
# wayland 插件；插件缺失时报错并延迟启动，本用例只验证 X11 行为。
export QT_QPA_PLATFORM=xcb
PASS=0; FAIL=0
ok(){ echo "[OK] $1"; PASS=$((PASS+1)); }
bad(){ echo "[NG] $1"; FAIL=$((FAIL+1)); }
cleanup(){ [ -n "${HB:-}" ] && kill "$HB" 2>/dev/null; HB=""
  pkill -x loongpen 2>/dev/null; pkill -x wpsfs 2>/dev/null; pkill openbox 2>/dev/null; pkill Xvfb 2>/dev/null; return 0; }
trap cleanup EXIT
cleanup; sleep 1

TESTD="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$TESTD/../.." && pwd)/loongpen"
D=/root/fsgate
APLOG=/root/fsgate-app.log
BRIDGE=http://127.0.0.1:39674
rm -rf "$D"; mkdir -p "$D"
cp -r "$SRC/src" "$D/src"; cp "$SRC/CMakeLists.txt" "$D/"

command -v xdotool >/dev/null 2>&1 || apt-get install -y xdotool >/dev/null 2>&1

# ---------------------------------------------------------------------------
# 编译：被测程序（调试日志版）+ 放映模拟窗口（二进制名含 wps → WM_CLASS 命中）
# 模拟窗口只用于"窗口特征存在"的场景与几何来源，不参与状态判定。
# ---------------------------------------------------------------------------
cmake -S "$D" -B "$D/b" -DCMAKE_BUILD_TYPE=Release -DLOONGPEN_ENABLE_DEBUG_LOG=ON >/dev/null 2>&1 \
  && cmake --build "$D/b" -j"$(nproc)" >/dev/null 2>&1 \
  && ok "loongpen 调试版编译" || { bad "loongpen 调试版编译"; exit 1; }

mkdir -p "$D/sim"
cat > "$D/sim/sim.cpp" <<'EOF'
#include <QApplication>
#include <QWidget>
#include <QString>
int main(int argc, char** argv){
    QApplication a(argc, argv);
    const QString mode = argc > 1 ? QString::fromLatin1(argv[1])
                                  : QStringLiteral("managed-cover");
    QWidget w;
    w.setWindowTitle("wps-office-gate");
    if (mode == QLatin1String("fs-atom")) {
        // WM 管理 + 请求全屏 → WM 写入 _NET_WM_STATE_FULLSCREEN
        w.setWindowFlag(Qt::FramelessWindowHint);
        w.showFullScreen();
    } else if (mode == QLatin1String("override-cover")) {
        // override-redirect：WM 完全不管理 → 无 _NET_WM_STATE、无装饰
        w.setWindowFlag(Qt::FramelessWindowHint);
        w.setWindowFlag(Qt::X11BypassWindowManagerHint);
        w.setGeometry(0, 0, 1280, 800);
        w.show();
    } else {
        // managed-cover：交给 WM 管理（有标题栏装饰），几何铺满
        w.setGeometry(0, 0, 1280, 800);
        w.show();
    }
    return a.exec();
}
EOF
cat > "$D/sim/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.16)
project(wpsfs LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_executable(wpsfs-bin sim.cpp)
target_link_libraries(wpsfs-bin Qt6::Widgets)
EOF
cmake -S "$D/sim" -B "$D/sim-b" >/dev/null 2>&1 && cmake --build "$D/sim-b" >/dev/null 2>&1 \
  && cp "$D/sim-b/wpsfs-bin" "$D/wpsfs" \
  && ok "放映模拟窗口编译" || { bad "放映模拟窗口编译"; exit 1; }

# ---------------------------------------------------------------------------
# 工具
# ---------------------------------------------------------------------------
post(){ curl -s -m 2 -X POST -H 'Content-Type: text/plain' -d "$1" "$BRIDGE/event" >/dev/null 2>&1; }
mark(){ MARK=$(( $(wc -l < "$APLOG") + 1 )); }
cnt(){ tail -n +"$MARK" "$APLOG" 2>/dev/null | grep -ac "$1"; }
launch(){ "$D/wpsfs" "$1" >>"$APLOG" 2>&1 & SIM=$!; }

# ---------------------------------------------------------------------------
# 起环境
# ---------------------------------------------------------------------------
cleanup; sleep 1
Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 & sleep 1
openbox >/dev/null 2>&1 & sleep 1

: > "$APLOG"
"$D/b/src/loongpen" >>"$APLOG" 2>&1 &
# 以日志事件为判据（最多等 10s）：固定 sleep 3 在高负载/冷启动下会偶发误判
for _ in $(seq 1 25); do
    grep -aq "AppController 已启动" "$APLOG" && break
    sleep 0.4
done
grep -aq "AppController 已启动" "$APLOG" && ok "loongpen 后台驻留启动" \
    || { bad "loongpen 启动"; tail -20 "$APLOG"; exit 1; }

echo ""
echo "########## S1 编辑态铺满整屏（有 WM 装饰，无加载项事件）##########"
mark
launch managed-cover
sleep 4
E=$(cnt "state -> FullscreenPlaying")
[ "$E" -eq 0 ] && ok "S1 编辑态铺满整屏未被判为放映（0 次进入）★只认加载项" \
    || bad "S1 编辑态铺满整屏被判为放映（$E 次）—— 仍在使用窗口特征判定"
kill $SIM 2>/dev/null; sleep 2

echo ""
echo "########## S2 铺满整屏且无装饰（旧几何回退会误判）##########"
mark
launch override-cover
sleep 4
E=$(cnt "state -> FullscreenPlaying")
[ "$E" -eq 0 ] && ok "S2 无装饰铺满窗口不再被判为放映（0 次进入）" \
    || bad "S2 无装饰铺满窗口仍被判为放映（$E 次）—— 几何回退判据未移除"

echo ""
echo "########## S3 WM 声明 FULLSCREEN（旧属性判据会误判）##########"
kill $SIM 2>/dev/null; sleep 2
mark
launch fs-atom
sleep 4
E=$(cnt "state -> FullscreenPlaying")
[ "$E" -eq 0 ] && ok "S3 WM 声明 FULLSCREEN 不再被判为放映（0 次进入）" \
    || bad "S3 WM 声明 FULLSCREEN 仍被判为放映（$E 次）—— 窗口属性判据未移除"

echo ""
echo "########## S4 begin/end：放映状态只随加载项变化 ##########"
mark
post '{"ev":"begin","show":1}'
sleep 1
E=$(cnt "state -> FullscreenPlaying")
A=$(cnt "判据=addon")
[ "$E" -ge 1 ] && ok "S4 加载项 begin → 进入放映" || bad "S4 begin 未进入放映"
[ "$A" -ge 1 ] && ok "S4 判据来源为加载项（addon-*）" || bad "S4 判据来源不是加载项"
G=$(cnt "UI 布局完成")
[ "$G" -ge 1 ] && ok "S4 进入放映后按放映窗口几何完成布局" || bad "S4 UI 未完成布局"
mark
post '{"ev":"end","show":0}'
sleep 1
X=$(cnt "FullscreenPlaying -> Idle")
[ "$X" -ge 1 ] && ok "S4 加载项 end → 退出放映" || bad "S4 end 未退出放映"

echo ""
echo "########## S5 只有心跳（无 begin 事件）也能正确进出 ##########"
mark
post '{"ev":"heartbeat","show":1}'
sleep 1
E=$(cnt "state -> FullscreenPlaying")
A=$(cnt "判据=addon")
[ "$E" -ge 1 ] && ok "S5 心跳 show=1 → 进入放映" || bad "S5 心跳 show=1 未进入放映"
[ "$A" -ge 1 ] && ok "S5 判据来源为加载项（addon-show）" || bad "S5 判据来源不是加载项"
mark
post '{"ev":"heartbeat","show":0}'
sleep 0.4
X=$(cnt "FullscreenPlaying -> Idle")
[ "$X" -eq 0 ] && ok "S5 单条 show=0 不立即拆 UI（落在退场确认窗口内）" \
    || bad "S5 单条 show=0 立即拆 UI —— 判定抖动会被放大成闪烁"
sleep 2
X=$(cnt "FullscreenPlaying -> Idle")
[ "$X" -ge 1 ] && ok "S5 show=0 持续 → 确认窗口到期后退出放映" \
    || bad "S5 show=0 持续仍未退出放映"
O=$(cnt "判据=addon-show-sustained")
[ "$O" -ge 1 ] && ok "S5 退场判据为持续确认（addon-show-sustained）" \
    || bad "S5 退场判据不是持续确认（仍是单条 show=0 即时退场）"

echo ""
echo "########## S6 非法 / 缺省 show 值不得改变判定 ##########"
post '{"ev":"heartbeat","show":1}'
sleep 1
mark
post '{"ev":"heartbeat","show":3}'      # 非法值 → 归为"未给出结论"
sleep 1
post '{"ev":"heartbeat"}'               # 缺省 show 字段 → 同上
sleep 1
X=$(cnt "FullscreenPlaying -> Idle")
[ "$X" -eq 0 ] && ok "S6 非法/缺省 show 未改变判定（保持放映中）" \
    || bad "S6 非法/缺省 show 改变了放映判定"

echo ""
echo "########## S7 show=1/0 反复交替 → 不得建/拆 UI（侧边栏闪烁抑制）##########"
# 现场缺陷形态：全屏放映后侧边栏"闪现一下就自动消失"并无限循环。
# 成因是加载项侧判定交替（多文档多加载项实例各按自己的 ActivePresentation
# 交替心跳、退场瞬间探针抖动等）。此处按 0.3s 间隔交替 8 轮（比 1s 心跳更恶劣），
# 断言：既不退场、也不重复建 UI —— 即侧边栏不再闪。
mark
post '{"ev":"heartbeat","show":1}'
sleep 0.5
for _ in $(seq 1 8); do
    post '{"ev":"heartbeat","show":0}'
    sleep 0.3
    post '{"ev":"heartbeat","show":1}'
    sleep 0.3
done
X=$(cnt "FullscreenPlaying -> Idle")
E=$(cnt "state -> FullscreenPlaying")
[ "$X" -eq 0 ] && ok "S7 交替判定未触发退场（UI 不消失）" \
    || bad "S7 交替判定触发了退场 $X 次（侧边栏闪烁）"
[ "$E" -eq 0 ] && ok "S7 未重复建 UI（无 建→拆 循环）" \
    || bad "S7 重复建 UI $E 次（侧边栏闪烁）"

echo ""
echo "########## S8 心跳中断 >10s → 自动退场（WPS 崩溃兜底）##########"
# 先显式退场，确保下面 begin 是一次真正的"进入"（S7 结束时仍在放映中）
post '{"ev":"end","show":0}'
sleep 0.5
mark
post '{"ev":"begin","show":1}'
sleep 1
E=$(cnt "state -> FullscreenPlaying")
[ "$E" -ge 1 ] && ok "S8 前置：begin 进入放映" || bad "S8 前置失败（未进入放映）"
mark
# 留足余量：阈值 10s，等待 13s —— 整套回归并行占用 CPU 时，定时器节拍可能被
# 推迟数百毫秒，1.5s 的余量曾在全量运行中出现偶发误报。
sleep 13
S=$(cnt "加载项心跳中断")
X=$(cnt "FullscreenPlaying -> Idle")
[ "$S" -ge 1 ] && ok "S8 心跳中断被判定（命中 $S 行）" || bad "S8 心跳中断未被判定"
[ "$X" -ge 1 ] && ok "S8 超时后自动退出放映（UI 不永久残留）" || bad "S8 超时后仍停留在放映中"

kill $SIM 2>/dev/null

echo ""
echo "--- 关键日志摘录 ---"
grep -a "state -> FullscreenPlaying\|FullscreenPlaying -> Idle\|判据=\|加载项心跳中断\|挂起确认" "$APLOG" | tail -16 | sed 's/^/  /'

echo ""
echo "RESULT: PASS=$PASS FAIL=$FAIL"
[ $FAIL -eq 0 ]
