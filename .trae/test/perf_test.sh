#!/bin/bash
# ============================================================================
# perf_test.sh —— 性能与稳定性采样
#   1) 空载：UI 就绪后静置，采样 CPU%（/proc/pid/stat 差值）与 VmRSS
#   2) 书写吞吐：连续 200 次微小位移的快速拖拽，统计 AddSegment 事件数与耗时
#      → 每段处理间隔 = 渲染线程可达到的笔迹段吞吐（越接近输入节拍越好）
#   3) 擦除吞吐：连续快速竖向擦除拖拽
#   4) 稳定性：全过程进程存活 + 无「丢弃任务」异常刷屏
# 运行：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/perf_test.sh
# ============================================================================
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
LOGD="$S/logs"
BUILD="$HOME/lp-build"
APP="$BUILD/src/loongpen"
LOG="$LOGD/perf.log"
mkdir -p "$LOGD"

export DISPLAY=:99
export QT_QPA_PLATFORM=xcb

cleanup() {
    [ -n "${HB:-}" ] && kill "$HB" 2>/dev/null
    pkill -x xterm 2>/dev/null
    pkill -x loongpen 2>/dev/null
    pkill -f "Xvfb :99" 2>/dev/null
}
cleanup; sleep 0.5
# 放映判定只认加载项桥（src/wps/WpsMonitorImpl.h）：放映中超过 10s 无事件即判
# 退场，性能采样期间按真机时序（1s 心跳）持续上报。
bridge_post(){ curl -s -m 2 -X POST -H 'Content-Type: text/plain' -d "$1" \
               http://127.0.0.1:39674/event >/dev/null 2>&1; }
hb_start(){ ( while :; do bridge_post '{"ev":"heartbeat","show":1}'; sleep 1; done ) & HB=$!; }
rm -f "/run/user/$(id -u)/loongpen.lock" "$HOME/.local/share/loongpen/loongpen.lock" 2>/dev/null
# 侧边栏收起态会持久化到 QSettings：清掉以免上次运行残留影响本次坐标/布局
rm -rf "$HOME/.config/loongpen"
Xvfb :99 -screen 0 1280x720x24 >/dev/null 2>&1 &
sleep 1.5

# 采样：rss(kB)  cpu%(相对单核, 基于采样窗口内的 jiffies 增量)
JPS=$(getconf CLK_TCK)
sample() {  # sample 进程 秒数
    local pid="$1" secs="$2"
    local s0 s1 rss
    s0=$(awk '{print $14+$15}' /proc/$pid/stat)
    sleep "$secs"
    s1=$(awk '{print $14+$15}' /proc/$pid/stat)
    rss=$(awk '/VmRSS/{print $2}' /proc/$pid/status)
    awk -v d=$((s1-s0)) -v j=$JPS -v t="$secs" -v r="$rss" \
        'BEGIN{printf "%.2f%% %d", (d/j)/t*100, r}'
}

: > "$LOG"
"$APP" > "$LOG" 2>&1 &
PID=$!
for i in $(seq 1 100); do grep -q "AppController 已启动" "$LOG" && break; sleep 0.1; done
xterm -class wps -geometry 216x57+0+0 -e "sleep 300" >/dev/null 2>&1 &
bridge_post '{"ev":"begin","show":1}'
hb_start
for i in $(seq 1 100); do grep -q "UI 布局完成" "$LOG" && break; sleep 0.1; done
sleep 1

echo "=== 1) 空载（无输入，5s） ==="
read -r cpu rss < <(sample $PID 5)
echo "  CPU=$cpu  VmRSS=$((rss/1024)) MB"

# 进入批注模式（展开态 6 按钮栏高 326，客户区 745 → 第 3 个按钮中心 y=345）
xdotool mousemove 26 345 click 1; sleep 0.6
grep -q "批注模式=1" "$LOG" && echo "  批注模式已激活" || { echo "  批注模式激活失败，中止"; cleanup; exit 1; }

echo "=== 2) 书写吞吐：200 段微位移快速拖拽 ==="
mark=$(( $(wc -l < "$LOG") + 1 ))
J0=$(awk '{print $14+$15}' /proc/$PID/stat)
T0=$(date +%s.%N)
xdotool mousemove 300 300 mousedown 1
for x in $(seq 305 2 700); do xdotool mousemove $x 300; done
xdotool mouseup 1
T1=$(date +%s.%N)
J1=$(awk '{print $14+$15}' /proc/$PID/stat)
SEG=$(tail -n +"$mark" "$LOG" | grep -c "AddSegment")
awk -v a="$T0" -v b="$T1" -v n="$SEG" \
    'BEGIN{printf "  位移段数=200  AddSegment=%d  实际耗时=%.3fs  → %.1f 段/秒\n", n, b-a, n/(b-a)}'
awk -v d=$((J1-J0)) -v j="$JPS" -v t="$(awk -v a="$T0" -v b="$T1" 'BEGIN{print b-a}')" \
    'BEGIN{printf "  书写期间 CPU=%.2f%%（单核占比）\n", (d/j)/t*100}'
# 逐段处理间隔：相邻事件日志时间戳差（反映渲染线程实际处理节拍）
DIFFS=$(tail -n +"$mark" "$LOG" | grep -oE '^\[LP [0-9:]+\.[0-9]{3}' | sed 's/\[LP //' \
    | awk -F'[:.]' '{ms=(($1*60+$2)*60+$3)*1000+$4; if(p)print ms-p; p=ms}')
if [ -n "$DIFFS" ]; then
    echo "$DIFFS" | sort -n | awk '{v[NR]=$1; s+=$1}
        END{printf "  逐段处理间隔：样本=%d 均值=%.2fms 中位=%.2fms 最大=%.2fms\n",
                   NR, s/NR, v[int((NR+1)/2)], v[NR]}'
else
    echo "  逐段处理间隔：样本不足"
fi
tail -n +"$mark" "$LOG" | grep "AddSegment" | tail -1 | sed 's/^/  末段: /'

echo "=== 3) 擦除吞吐：100 段微位移竖向擦除 ==="
xdotool mousemove 26 399 click 1; sleep 0.5   # 切橡皮（第 4 个按钮中心 y=399）
mark=$(( $(wc -l < "$LOG") + 1 ))
T0=$(date +%s.%N)
xdotool mousemove 400 250 mousedown 3
for y in $(seq 255 2 360); do xdotool mousemove 400 $y; done
xdotool mouseup 3
T1=$(date +%s.%N)
ER=$(tail -n +"$mark" "$LOG" | grep -c "ERASER")
CH=$(tail -n +"$mark" "$LOG" | grep -c "变更=1")
awk -v a="$T0" -v b="$T1" -v n="$ER" -v c="$CH" \
    'BEGIN{printf "  位移段数=53  橡皮事件=%d（生效 %d）  实际耗时=%.3fs  → %.1f 次/秒\n", n, c, b-a, n/(b-a)}'

echo "=== 4) 负载中资源（10s） ==="
read -r cpu rss < <(sample $PID 10)
echo "  CPU=$cpu  VmRSS=$((rss/1024)) MB"

echo "=== 5) 稳定性 ==="
kill -0 $PID 2>/dev/null && echo "  PASS: 进程存活" || echo "  FAIL: 进程崩溃"
D=$(grep -c "丢弃非当前页任务" "$LOG")
echo "  丢弃非当前页任务次数=$D（正常应仅在翻页瞬间出现）"
echo "  页缓存相关：PageSwitch 次数=$(grep -c 'PageSwitch' "$LOG")"
echo "  渲染线程投递失败/警告：$(grep -aciE 'warning|critical|QPainter' "$LOG") 条"

cleanup
echo "=== 完成（日志：$LOG） ==="