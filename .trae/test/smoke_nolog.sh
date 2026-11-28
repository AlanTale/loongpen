#!/bin/bash
# ============================================================================
# smoke_nolog.sh —— 无调试日志构建的运行时冒烟
# 由于 LP_DEBUG 被编译为空，无法用日志判定，改用「窗口树 + 进程状态」验证：
#   1) 启动后驻留存活
#   2) 出现模拟 WPS 全屏窗口后，叠加层与双侧边栏窗口被创建（UI 生效）
#   3) 模拟 WPS 窗口消失后，叠加层被销毁且进程仍存活
# 运行：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/smoke_nolog.sh
# ============================================================================
set -u
APP="$HOME/lp-build-nolog/src/loongpen"
[ -x "$APP" ] || { echo "缺少无日志二进制，请先运行 build_variants.sh"; exit 2; }

export DISPLAY=:99
export QT_QPA_PLATFORM=xcb
PASS=0; FAIL=0
ok()   { echo "  PASS: $1"; PASS=$((PASS+1)); }
bad()  { echo "  FAIL: $1"; FAIL=$((FAIL+1)); }
tree() { xwininfo -root -tree 2>/dev/null | grep -cE '"[^"]*": \("loongpen"'; }

cleanup() {
    [ -n "${HB:-}" ] && kill "$HB" 2>/dev/null
    pkill -x xterm 2>/dev/null
    pkill -x loongpen 2>/dev/null
    pkill -f "Xvfb :99" 2>/dev/null
}
cleanup; sleep 0.5
# 放映判定只认加载项桥（src/wps/WpsMonitorImpl.h）：放映中超过 10s 无事件即判
# 退场，冒烟期间按真机时序上报 begin + 1s 心跳。
bridge_post(){ curl -s -m 2 -X POST -H 'Content-Type: text/plain' -d "$1" \
               http://127.0.0.1:39674/event >/dev/null 2>&1; }
hb_start(){ ( while :; do bridge_post '{"ev":"heartbeat","show":1}'; sleep 1; done ) & HB=$!; }
rm -f "/run/user/$(id -u)/loongpen.lock" "$HOME/.local/share/loongpen/loongpen.lock" 2>/dev/null
# 侧边栏收起态持久化在 QSettings：清掉以保证"展开"基线（UI 窗口计数/栏高）
rm -rf "$HOME/.config/loongpen"
Xvfb :99 -screen 0 1280x720x24 >/dev/null 2>&1 &
sleep 1.5

"$APP" >/dev/null 2>&1 &
PID=$!
sleep 1
kill -0 $PID 2>/dev/null && ok "无日志构建启动后驻留存活" || bad "无日志构建启动即退出"

echo "  --- 启动模拟 WPS 全屏放映窗口 ---"
xterm -class wps -geometry 216x57+0+0 -e "sleep 600" >/dev/null 2>&1 &
bridge_post '{"ev":"begin","show":1}'
hb_start
W=0
for i in $(seq 1 60); do
    W=$(tree)
    [ "$W" -ge 3 ] && break
    sleep 0.25
done
[ "$W" -ge 3 ] && ok "全屏识别后 UI 窗口数=$W（叠加层+双侧边栏）" || bad "UI 窗口数=$W（应≥3）"

echo "  --- 关闭模拟 WPS 窗口 ---"
[ -n "${HB:-}" ] && kill "$HB" 2>/dev/null; HB=""
bridge_post '{"ev":"end","show":0}'
pkill -x xterm
W=0
for i in $(seq 1 60); do
    W=$(tree)
    [ "$W" -eq 0 ] && break
    sleep 0.25
done
[ "$W" -eq 0 ] && ok "退出全屏后 UI 已销毁（残留窗口=0）" || bad "退出后残留窗口 $W 个"
kill -0 $PID 2>/dev/null && ok "退出后进程驻留存活" || bad "退出后进程崩溃"

cleanup
echo "=== 结果：PASS=$PASS FAIL=$FAIL ==="
[ "$FAIL" -eq 0 ]