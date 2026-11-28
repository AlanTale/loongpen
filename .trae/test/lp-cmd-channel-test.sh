#!/usr/bin/env bash
# lp-cmd-channel-test.sh —— 侧边栏「上一页/下一页/退出」命令通道回归
#
# 现场缺陷：点【上一页/下一页/退出】后三个按钮一起"点不动"，用 WPS 自己的
#   方向键/点画面走一次动画才恢复一次，再次翻页又复现；退出放映/重进都不清除，
#   必须强杀全部 WPS 进程。
# 根因：翻页/退出由本工具**外部注入键盘**（XTEST PageUp/PageDown/Esc）或
#   D-Bus 方法完成，会把 WPS 放映状态机留在"换页动画进行中"，此后 WPS 忽略
#   一切放映命令（本工具按钮与 WPS 自带按钮同时失效）。
# 修复：命令改由 WPS 进程内的加载项用官方 JSAPI（SlideShowView.Next /
#   Previous / Exit）执行，本工具通过 127.0.0.1:39674 的 GET /cmd 长轮询下发
#   命令、加载项回执 ack。命令通道**存在过**之后，超时/离线一律只丢弃，
#   绝不回退 D-Bus/XTEST（补枪会把 WPS 卡在换页动画中且不可恢复）。
#
# 本脚本用「伪 WPS 全屏窗口 + 伪加载项（Python）」复现两条路径：
#   阶段 A  加载项在线：点侧边栏 → 加载项收到 next/prev/exit 并回执；
#           全程**不得**出现 XTEST 注入（旧通道）。
#   阶段 B  命令通道存在过、加载项只发心跳不取命令：排队超时 → **只丢弃**，
#           不得补发 XTEST（补枪会落在换页动画中途，把 WPS 永久卡死）。
#   阶段 C  命令通道存在过、加载项离线：点击 → 放弃旧通道，不得注入 XTEST。
#   阶段 D  从未建立过命令通道（旧版加载项）→ 允许 D-Bus/XTEST 兜底。
#   阶段 E  命令已执行但回执丢失（2s 无 ack）→ 不得补枪，避免连翻两页/卡死。
#
# 用法: wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-cmd-channel-test.sh
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
DST=/root/lp-cmd-test
BUILD_LOG=/root/lp-cmd-build.log
APLOG=/root/lp-cmd-app.log
ADDONLOG=/root/lp-cmd-addon.log
PASS=0; FAIL=0
ok(){ echo "[OK] $1"; PASS=$((PASS+1)); }
bad(){ echo "[NG] $1"; FAIL=$((FAIL+1)); }
# 结束一个后台进程并回收。**必须判空**：`wait` 在参数为空时会退化成
# "等待全部子进程"，把 Xvfb/openbox 等常驻子进程一起等，脚本会永久卡住。
stop_pid(){
  if [ -n "${1:-}" ]; then
    kill "$1" 2>/dev/null
    wait "$1" 2>/dev/null
  fi
  return 0
}
cleanup(){
  [ -n "${ADDON:-}" ] && kill "$ADDON" 2>/dev/null
  pkill -x loongpen 2>/dev/null; pkill -x wpssim3 2>/dev/null
  pkill openbox 2>/dev/null; pkill Xvfb 2>/dev/null
  rm -rf "$HOME/.config/loongpen"; return 0
}
trap cleanup EXIT
cleanup

echo "=== 1. 编译 loongpen（RUNTIME 日志）==="
rm -rf "$DST"; mkdir -p "$DST"
cp -r "$SRC/src" "$DST/src"; cp "$SRC/CMakeLists.txt" "$DST/"
cmake -S "$DST" -B "$DST/b" -DCMAKE_BUILD_TYPE=Release -DLOONGPEN_ENABLE_DEBUG_LOG=ON \
  >>"$BUILD_LOG" 2>&1 && cmake --build "$DST/b" -j"$(nproc)" >>"$BUILD_LOG" 2>&1 \
  && ok "loongpen 编译" || { bad "loongpen 编译"; tail -30 "$BUILD_LOG"; exit 1; }
APP=$(find "$DST/b" -name loongpen -type f | head -1)

echo "=== 2. 编译伪 WPS 全屏窗口 ==="
mkdir -p "$DST/sim"
cat > "$DST/sim/main.cpp" <<'EOF'
#include <QApplication>
#include <QScreen>
#include <QWidget>

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    QWidget w;
    w.setWindowTitle("wps-sim");
    w.setWindowFlag(Qt::FramelessWindowHint);
    w.showFullScreen();
    if (auto* s = QGuiApplication::primaryScreen())
        w.setGeometry(s->geometry());
    return app.exec();
}
EOF
cat > "$DST/sim/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.16)
project(wpssim3 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_executable(wpssim3 main.cpp)
target_link_libraries(wpssim3 Qt6::Widgets)
EOF
cmake -S "$DST/sim" -B "$DST/sim/b" >>"$BUILD_LOG" 2>&1 \
  && cmake --build "$DST/sim/b" -j"$(nproc)" >>"$BUILD_LOG" 2>&1 \
  && cp "$DST/sim/b/wpssim3" "$DST/sim/wpssim3" && ok "伪 WPS 窗口编译" \
  || { bad "伪 WPS 窗口编译"; tail -30 "$BUILD_LOG"; exit 1; }

echo "=== 3. 伪加载项（心跳 + 命令长轮询 + 官方 API 模拟）==="
cat > "$DST/fake_addon.py" <<'PY'
import json, sys, threading, time, http.client

PORT = 39674
mode = sys.argv[1] if len(sys.argv) > 1 else 'full'   # full | nopoll | noack
logfile = sys.argv[2]

def log(s):
    with open(logfile, 'a') as f:
        f.write(s + '\n')

state = {'page': 1, 'show': 1}

def post(obj):
    try:
        c = http.client.HTTPConnection('127.0.0.1', PORT, timeout=2)
        c.request('POST', '/event', json.dumps(obj),
                  {'Content-Type': 'text/plain'})
        c.getresponse().read()
        c.close()
    except Exception:
        pass

def heartbeat():
    while True:
        post({'ev': 'heartbeat', 'page': state['page'],
              'playing': bool(state['show']), 'show': state['show'],
              'total': 20})
        time.sleep(1)

def poll_cmd():
    c = http.client.HTTPConnection('127.0.0.1', PORT, timeout=25)
    c.request('GET', '/cmd')
    body = c.getresponse().read().decode()
    c.close()
    return body

def cmd_loop(send_ack=True):
    while True:
        try:
            body = poll_cmd()
        except Exception:
            time.sleep(0.5)
            continue
        if not body:
            continue
        try:
            m = json.loads(body)
        except Exception:
            continue
        cmd = m.get('cmd')
        seq = m.get('seq', 0)
        log('CMD %s %s' % (cmd, seq))
        # 模拟官方 SlideShowView.Next / Previous / Exit
        if cmd == 'next':
            state['page'] += 1
        elif cmd == 'prev':
            state['page'] = max(1, state['page'] - 1)
        elif cmd == 'exit':
            state['show'] = 0
            post({'ev': 'end', 'playing': False, 'show': 0})
        if send_ack:
            post({'ev': 'ack', 'cmd': cmd, 'seq': seq, 'ok': 1})
        if state['show']:
            post({'ev': 'page', 'page': state['page'], 'show': 1, 'total': 20})

# 进入放映（真实场景由 main.js 的 SlideShowBegin 上报）
post({'ev': 'begin', 'page': 1, 'playing': True, 'show': 1, 'total': 20})
threading.Thread(target=heartbeat, daemon=True).start()
if mode in ('full', 'noack'):
    cmd_loop(mode == 'full')
else:
    while True:
        time.sleep(3600)
PY
ok "伪加载项脚本就绪"

echo "=== 4. 启动 Xvfb + openbox + loongpen + 伪 WPS ==="
export DISPLAY=:99
# 显式锁定 xcb：环境里若残留 WAYLAND_DISPLAY，Qt 会先尝试 wayland 插件。
export QT_QPA_PLATFORM=xcb
pkill Xvfb 2>/dev/null; sleep 0.5
Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 &
sleep 1
openbox >/dev/null 2>&1 &
sleep 1
: >"$APLOG"; : >"$ADDONLOG"
"$APP" >>"$APLOG" 2>&1 &
LP=$!
sleep 3
"$DST/sim/wpssim3" >/dev/null 2>&1 &
sleep 1

click_at(){ xdotool mousemove "$1" "$2" click 1; sleep 0.4; }
NEXT_X=26; NEXT_Y=$((237 + 4 + 48 + 6 + 24))     # 左栏【下一页】
PREV_Y=$((237 + 4 + 24))                          # 左栏【上一页】
EXIT_Y=$((237 + 4 + 4 * (48 + 6) + 24))           # 左栏【退出】
click_next(){ click_at $NEXT_X $NEXT_Y; }
click_prev(){ click_at $NEXT_X $PREV_Y; }
click_exit(){ click_at $NEXT_X $EXIT_Y; }

echo "=== 5. 阶段 A：加载项在线，命令走官方 API 通道 ==="
python3 "$DST/fake_addon.py" full "$ADDONLOG" >/dev/null 2>&1 &
ADDON=$!
sleep 3
grep -aq "state -> FullscreenPlaying" "$APLOG" && ok "进入放映（加载项 begin/show=1）" \
  || bad "未进入放映"
SB=$(xwininfo -root -tree 2>/dev/null | grep -c '52x326')
[ "$SB" -ge 2 ] && ok "双侧边栏已布局（52x326 ×$SB）" || bad "侧边栏未布局"

A_XTEST_BEFORE=$(grep -ac "via xtest" "$APLOG")
click_next; sleep 0.6
grep -aq "CMD next" "$ADDONLOG" && ok "A 下一页：加载项收到 next" || bad "A 下一页：加载项未收到 next"
grep -aq "命令已由加载项执行 next" "$APLOG" && ok "A 下一页：已收到回执并确认执行" \
  || bad "A 下一页：未确认执行"
click_prev; sleep 0.6
grep -aq "CMD prev" "$ADDONLOG" && ok "A 上一页：加载项收到 prev" || bad "A 上一页：加载项未收到 prev"
A_XTEST_AFTER=$(grep -ac "via xtest" "$APLOG")
[ "$A_XTEST_AFTER" -eq "$A_XTEST_BEFORE" ] \
  && ok "A 加载项在线时全程未走 XTEST 旧通道" \
  || bad "A 加载项在线时仍走了 XTEST（$A_XTEST_BEFORE → $A_XTEST_AFTER）"

click_exit; sleep 1.2
grep -aq "CMD exit" "$ADDONLOG" && ok "A 退出：加载项收到 exit" || bad "A 退出：加载项未收到 exit"
grep -aq "state FullscreenPlaying -> Idle" "$APLOG" && ok "A 退出：放映已结束、UI 已销毁" \
  || bad "A 退出：放映未结束"

echo "=== 6. 阶段 B：命令通道存在过、加载项不取命令 → 只丢弃，不补枪 ==="
# 注：阶段 A 的伪加载项已请求过 GET /cmd，桥因此认为"命令通道存在"；本阶段
# 只发心跳不取命令，用来验证"通道存在但加载项卡住"时**不得**补发 XTEST。
stop_pid "${ADDON:-}"; ADDON=
: >"$ADDONLOG"
python3 "$DST/fake_addon.py" nopoll "$ADDONLOG" >/dev/null 2>&1 &
ADDON=$!
sleep 3
B_XTEST_BEFORE=$(grep -ac "via xtest" "$APLOG")
B_REPLY_BEFORE=$(grep -ac "不补发旧通道" "$APLOG")
click_next; sleep 2.2
grep -aq "命令排队超时 next" "$APLOG" && ok "B 命令排队超时被识别" \
  || bad "B 未识别命令排队超时"
B_REPLY_AFTER=$(grep -ac "不补发旧通道" "$APLOG")
[ "$B_REPLY_AFTER" -gt "$B_REPLY_BEFORE" ] && ok "B 排队超时只留痕（不补发旧通道）" \
  || bad "B 排队超时仍尝试补发"
B_XTEST_AFTER=$(grep -ac "via xtest" "$APLOG")
[ "$B_XTEST_AFTER" -eq "$B_XTEST_BEFORE" ] \
  && ok "B 排队超时未注入 XTEST（避免卡死 WPS 放映状态机）" \
  || bad "B 排队超时仍注入 XTEST（$B_XTEST_BEFORE → $B_XTEST_AFTER）"

echo "=== 7. 阶段 C：命令通道存在过、加载项离线 → 放弃旧通道 ==="
stop_pid "${ADDON:-}"; ADDON=
sleep 4   # 等桥 online（3s）过期
C_BEFORE=$(grep -ac "放弃旧通道" "$APLOG")
C_XTEST_BEFORE=$(grep -ac "via xtest" "$APLOG")
click_next; sleep 0.8
C_AFTER=$(grep -ac "放弃旧通道" "$APLOG")
C_XTEST_AFTER=$(grep -ac "via xtest" "$APLOG")
[ "$C_AFTER" -gt "$C_BEFORE" ] && ok "C 加载项离线时放弃旧通道（保留 UI 等重试）" \
  || bad "C 加载项离线时未记录放弃旧通道"
[ "$C_XTEST_AFTER" -eq "$C_XTEST_BEFORE" ] && ok "C 加载项离线时未注入 XTEST" \
  || bad "C 加载项离线时仍注入 XTEST"

echo ""
echo "=== 8. 阶段 D：从未建立过命令通道（旧版加载项）→ 允许旧通道兜底 ==="
# 重启 loongpen：m_cmdEverSeen 复位。伪加载项只发心跳、从不请求 /cmd，
# 模拟未升级的旧版加载项 —— 这类现场没有官方执行能力，只能走旧通道。
stop_pid "${LP:-}"
stop_pid "${ADDON:-}"; ADDON=
sleep 2
: >"$ADDONLOG"
"$APP" >>"$APLOG" 2>&1 &
LP=$!
sleep 3
python3 "$DST/fake_addon.py" nopoll "$ADDONLOG" >/dev/null 2>&1 &
ADDON=$!
sleep 3
D_OLD_BEFORE=$(grep -ac "从未见过命令通道" "$APLOG")
D_XTEST_BEFORE=$(grep -ac "via xtest" "$APLOG")
click_next; sleep 1.0
D_OLD_AFTER=$(grep -ac "从未见过命令通道" "$APLOG")
D_XTEST_AFTER=$(grep -ac "via xtest" "$APLOG")
[ "$D_OLD_AFTER" -gt "$D_OLD_BEFORE" ] && ok "D 旧版加载项被判定为从未有命令通道" \
  || bad "D 未识别旧版加载项"
[ "$D_XTEST_AFTER" -gt "$D_XTEST_BEFORE" ] && ok "D 旧版加载项现场允许 XTEST 兜底" \
  || bad "D 旧版加载项现场未走兜底"

echo ""
echo "=== 9. 阶段 E：命令已执行但回执丢失 → 不得补枪 ==="
# 伪加载项取走命令并执行（页码会变），但不回 ack —— 复现"命令其实已执行，
# 只是回执丢失/迟到"的现场。2s 回执超时后只允许留痕，不得再注入 XTEST。
stop_pid "${LP:-}"
stop_pid "${ADDON:-}"; ADDON=
sleep 2
: >"$ADDONLOG"
"$APP" >>"$APLOG" 2>&1 &
LP=$!
sleep 3
python3 "$DST/fake_addon.py" noack "$ADDONLOG" >/dev/null 2>&1 &
ADDON=$!
sleep 3
E_ACK_BEFORE=$(grep -ac "命令回执超时" "$APLOG")
E_XTEST_BEFORE=$(grep -ac "via xtest" "$APLOG")
click_next; sleep 3.2
E_ACK_AFTER=$(grep -ac "命令回执超时" "$APLOG")
E_XTEST_AFTER=$(grep -ac "via xtest" "$APLOG")
[ "$E_ACK_AFTER" -gt "$E_ACK_BEFORE" ] && ok "E 回执超时被识别（命令已执行、ack 丢失）" \
  || bad "E 未识别回执超时"
[ "$E_XTEST_AFTER" -eq "$E_XTEST_BEFORE" ] && ok "E 回执超时未补发 XTEST（不连翻两页/不卡死）" \
  || bad "E 回执超时仍补发 XTEST"

echo ""
echo "=== 10. 应用日志（末尾 40 行）==="
tail -40 "$APLOG" | sed 's/^/    /'
echo "=== 伪加载项日志 ==="
sed 's/^/    /' "$ADDONLOG"

kill $LP 2>/dev/null
echo ""
echo "RESULT: PASS=$PASS FAIL=$FAIL"
[ $FAIL -eq 0 ]
