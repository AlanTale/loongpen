#!/usr/bin/env bash
# ============================================================================
# lp-classisland-protocol-test.sh —— ClassIsland 协作协议与“下一次放映生效”回归
#
# 环境：Xvfb :97（独立 display）+ 隔离的临时 HOME/XDG 目录 + 独立 Unix Socket；
#       启动真实 Release 构建 loongpen（LOONGPEN_DEBUG=1 输出 [COLLAB] 日志），
#       通过 http://127.0.0.1:39674/event 模拟 WPS 加载项 begin/heartbeat/end，
#       通过 Unix Socket 注入单行 JSON 快照。
#
# 用例：
#   P0 预置 ~/.config/loongpen/pen.ini（[pen] kind=soft）
#   P1 放映前收到快照只缓存，不创建 UI、不应用预设
#   P2 进入放映应用数学预设（收起/批注/硬笔 8px/红/橡皮 64），pen.ini 不被改写
#   P3 放映中实际绘制后切换课程（含 eraser 预设消息），当前放映不变：
#      不应用预设、不切模式（无 批注模式=2）、不清页、不重建 UI、笔迹像素保留，
#      且继续书写仍为 pen（说明当前工具未被改）
#   P4 退出后重新进入放映应用物理预设（展开/批注/软笔 6px/蓝/橡皮 128/
#      快捷颜色开 黄/绿/黑）
#   P5 非法消息（非 JSON/v=2/非法颜色/非法模式/缺字段/超长行/超长课程名与课程键/非法 state）被丢弃，
#      缓存不变；退出重进仍应用物理预设
#   P6 nextProfile=null 后重进放映不应用任何预设、保持默认、进程存活
#   P7 课间+全局预设只更新不应用，退出重进后应用全局预设
#
# 日志：/root/lp-classisland-protocol.log（应用 stderr/stdout）
# 构建日志：/root/lp-classisland-protocol-build.log
# 用法：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-classisland-protocol-test.sh
# ============================================================================
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$S/../.." && pwd)"
SRC="$ROOT/loongpen"
D=/root/lp-classisland-protocol
BUILDLOG=/root/lp-classisland-protocol-build.log
APLOG=/root/lp-classisland-protocol.log
PASS=0
FAIL=0
ok()  { echo "[OK] $1"; PASS=$((PASS + 1)); }
bad() { echo "[NG] $1"; FAIL=$((FAIL + 1)); }

HB=""
LP_PID=""
WP_PID=""
XVFB_PID=""
cleanup() {
    if [ -n "$HB" ]; then
        kill "$HB" 2>/dev/null
        HB=""
    fi
    if [ -n "$LP_PID" ]; then
        kill "$LP_PID" 2>/dev/null
        wait "$LP_PID" 2>/dev/null
        LP_PID=""
    fi
    if [ -n "$WP_PID" ]; then
        kill "$WP_PID" 2>/dev/null
        wait "$WP_PID" 2>/dev/null
        WP_PID=""
    fi
    if [ -n "$XVFB_PID" ]; then
        kill "$XVFB_PID" 2>/dev/null
        wait "$XVFB_PID" 2>/dev/null
        XVFB_PID=""
    fi
    rm -rf "$D"
    return 0
}
trap cleanup EXIT

for c in cmake g++ curl xdotool python3 Xvfb; do
    if ! command -v "$c" >/dev/null 2>&1; then
        echo "[NG] 缺少依赖命令：$c"
        exit 1
    fi
done

rm -rf "$D"
mkdir -p "$D" "$D/home/.config/loongpen" "$D/home/.local/share" "$D/home/.cache" \
         "$D/runtime" "$D/data" "$D/cache"
chmod 700 "$D/runtime"

# —— P0：预置持久化默认笔型为 soft，后续所有阶段都不得改写 ——
PEN_INI="$D/home/.config/loongpen/pen.ini"
printf '[pen]\nkind=soft\n' > "$PEN_INI"
PEN_HASH=$(sha256sum "$PEN_INI" | awk '{print $1}')
SOCK="$D/classisland.sock"

check_pen_unchanged() {  # check_pen_unchanged 描述 [期望笔型，默认 soft]
    local h content expect
    expect="${2:-soft}"
    content=$(tr '\n' ' ' < "$PEN_INI" 2>/dev/null)
    h=$(sha256sum "$PEN_INI" 2>/dev/null | awk '{print $1}')
    if [ "$h" = "$PEN_HASH" ] && grep -q "^kind=${expect}$" "$PEN_INI"; then
        ok "$1"
    else
        bad "$1（pen.ini 被改写为：$content）"
    fi
}

echo "=== 0. 构建 loongpen（Release，-j2）与伪 WPS 放映窗口 ==="
mkdir -p "$D/build-src"
cp -r "$SRC/src" "$D/build-src/src"
cp "$SRC/CMakeLists.txt" "$D/build-src/"
: >"$BUILDLOG"
if cmake -S "$D/build-src" -B "$D/b" -DCMAKE_BUILD_TYPE=Release >>"$BUILDLOG" 2>&1 \
    && cmake --build "$D/b" -j2 >>"$BUILDLOG" 2>&1; then
    ok "loongpen Release 构建完成（-j2）"
else
    bad "loongpen 构建失败（见 $BUILDLOG）"
    tail -40 "$BUILDLOG"
    echo "RESULT: PASS=$PASS FAIL=$FAIL"
    exit 1
fi
APP=$(find "$D/b" -name loongpen -type f | head -1)
if [ ! -x "$APP" ]; then
    bad "未找到 loongpen 可执行文件"
    exit 1
fi

mkdir -p "$D/sim"
cat > "$D/sim/main.cpp" <<'EOF'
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
cat > "$D/sim/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.16)
project(lpciwps LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_executable(lpciwps-bin main.cpp)
target_link_libraries(lpciwps-bin Qt6::Widgets)
EOF
if cmake -S "$D/sim" -B "$D/sim/b" >>"$BUILDLOG" 2>&1 \
    && cmake --build "$D/sim/b" >>"$BUILDLOG" 2>&1 \
    && cp "$D/sim/b/lpciwps-bin" "$D/sim/lpciwps"; then
    ok "伪 WPS 放映窗口编译完成"
else
    bad "伪 WPS 放映窗口编译失败（见 $BUILDLOG）"
    tail -30 "$BUILDLOG"
    exit 1
fi

# —— Unix Socket 注入脚本：每条消息独立连接，发送后关闭写端 ——
cat > "$D/inject.py" <<'PY'
import socket
import sys

path = sys.argv[1]
data = sys.stdin.buffer.read()
if not data.endswith(b"\n"):
    data += b"\n"
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(3.0)
try:
    s.connect(path)
    s.sendall(data)
    s.shutdown(socket.SHUT_WR)
    try:
        s.recv(64)
    except OSError:
        pass
finally:
    s.close()
PY

# —— 模拟 WPS 加载项桥（协议见 src/wps/WpsBridge.h）——
bridge_post() {
    curl -s -m 2 -X POST -H 'Content-Type: text/plain' -d "$1" \
        http://127.0.0.1:39674/event >/dev/null 2>&1
}
hb_start() {
    ( while :; do bridge_post '{"ev":"heartbeat","show":1}'; sleep 1; done ) &
    HB=$!
}
hb_stop() {
    if [ -n "$HB" ]; then
        kill "$HB" 2>/dev/null
        HB=""
    fi
}
addon_begin() {
    bridge_post '{"ev":"begin","show":1}'
    hb_start
}
addon_end() {
    hb_stop
    bridge_post '{"ev":"end","show":0}'
}

# —— 日志等待与计数（均以应用日志事件为判据）——
MARK=1
mark() { MARK=$(( $(wc -l < "$APLOG" 2>/dev/null || echo 0) + 1 )); }
wait_for() {  # wait_for 正则 超时秒
    local pat="$1" t="${2:-10}" i=0
    while [ "$i" -lt $((t * 10)) ]; do
        grep -aqE "$pat" "$APLOG" 2>/dev/null && return 0
        sleep 0.1
        i=$((i + 1))
    done
    return 1
}
wait_new_n() {  # wait_new_n 正则 最少新增条数 超时秒
    local pat="$1" need="${2:-1}" t="${3:-10}" i=0 n=0
    while [ "$i" -lt $((t * 10)) ]; do
        n=$(tail -n +"$MARK" "$APLOG" 2>/dev/null | grep -acE "$pat" || true)
        [ "$n" -ge "$need" ] && return 0
        sleep 0.1
        i=$((i + 1))
    done
    return 1
}
wait_new() { wait_new_n "$1" 1 "${2:-10}"; }
cnt_all() { grep -aEc "$1" "$APLOG" 2>/dev/null || true; }
cnt_since() { tail -n +"$MARK" "$APLOG" 2>/dev/null | grep -acE "$1" || true; }
latest_new() { tail -n +"$MARK" "$APLOG" 2>/dev/null | grep -aE "$1" | tail -1; }

inject_line() { printf '%s\n' "$1" | python3 "$D/inject.py" "$SOCK"; }
inject_file() { python3 "$D/inject.py" "$SOCK" < "$1"; }

# 像素采样：解析 ImageMagick 的 srgba(r,g,b[,a]) 文本，判断是否为明显红色
pixel_is_red() {
    printf '%s' "$1" | sed -nE 's/^s?rgba?\(([0-9.]+),([0-9.]+),([0-9.]+).*/\1 \2 \3/p' \
        | awk '{ if (NF < 3) exit 1; exit !($1 > 160 && $2 < 120 && $3 < 120) }'
}

# —— 放映中实际绘制一条斜线（硬笔 8px 红色，经过 (600,400) 附近）——
draw_stroke() {
    xdotool mousemove 400 300 mousedown 1 >/dev/null 2>&1
    sleep 0.1
    local i
    for i in 1 2 3 4 5 6 7 8 9 10; do
        xdotool mousemove $((400 + i * 40)) $((300 + i * 20)) >/dev/null 2>&1
        sleep 0.03
    done
    sleep 0.1
    xdotool mouseup 1 >/dev/null 2>&1
}

# —— 端口 39674 占用检查：只清理同名的遗留 loongpen ——
port_busy() {
    python3 -c 'import socket,sys; s=socket.socket(); s.settimeout(0.3); sys.exit(0 if s.connect_ex(("127.0.0.1",39674))==0 else 1)'
}
if port_busy; then
    echo "检测到 127.0.0.1:39674 已被占用，尝试确认是否为遗留 loongpen…"
    STALE_PIDS=$(ss -H -ltnp 'sport = :39674' 2>/dev/null | sed -nE 's/.*pid=([0-9]+).*/\1/p' | sort -u)
    STALE_OK=0
    for p in $STALE_PIDS; do
        if [ "$(cat "/proc/$p/comm" 2>/dev/null)" = "loongpen" ]; then
            kill "$p" 2>/dev/null
            STALE_OK=1
        fi
    done
    for _ in $(seq 1 20); do
        port_busy || break
        sleep 0.2
    done
    if port_busy; then
        bad "127.0.0.1:39674 被非 loongpen 进程占用，无法进行协议测试"
        echo "RESULT: PASS=$PASS FAIL=$FAIL"
        exit 1
    fi
    [ "$STALE_OK" -eq 1 ] && echo "    已清理遗留 loongpen 进程" || echo "    端口已释放"
fi

echo ""
echo "=== 1. 启动 Xvfb :97 与 loongpen（隔离 HOME/XDG/Socket）==="
export DISPLAY=:97
Xvfb :97 -screen 0 1280x800x24 >/dev/null 2>&1 &
XVFB_PID=$!
sleep 1
if ! kill -0 "$XVFB_PID" 2>/dev/null; then
    bad "Xvfb :97 启动失败"
    exit 1
fi
ok "Xvfb :97 已启动"

: >"$APLOG"
env -i \
    PATH="$PATH" \
    HOME="$D/home" \
    XDG_CONFIG_HOME="$D/home/.config" \
    XDG_DATA_HOME="$D/home/.local/share" \
    XDG_CACHE_HOME="$D/home/.cache" \
    XDG_RUNTIME_DIR="$D/runtime" \
    DISPLAY=":97" \
    QT_QPA_PLATFORM=xcb \
    LANG=C.UTF-8 \
    LOONGPEN_DEBUG=1 \
    LOONGPEN_CLASSISLAND_SOCKET="$SOCK" \
    LOONGPEN_UPDATE_CHECK_DELAY=86400 \
    "$APP" >>"$APLOG" 2>&1 &
LP_PID=$!

if wait_for '课程预设接收器已监听' 12; then
    ok "loongpen 接收器已监听（$SOCK）"
else
    bad "loongpen 接收器未监听"
    tail -30 "$APLOG"
    exit 1
fi
if wait_for 'AppController 已启动' 12; then
    ok "loongpen 后台驻留启动"
else
    bad "loongpen 启动超时"
    tail -30 "$APLOG"
    exit 1
fi
for _ in $(seq 1 20); do
    [ -S "$SOCK" ] && break
    sleep 0.1
done
[ -S "$SOCK" ] && ok "Unix Socket 文件已创建" || bad "Unix Socket 文件缺失"

# 伪 WPS 放映窗口：仅提供客户区几何（放映状态仍只认加载项桥事件）
"$D/sim/lpciwps" >>"$APLOG" 2>&1 &
WP_PID=$!
sleep 1

echo ""
echo "=== P0 预置 pen.ini（持久化默认笔型 soft）==="
grep -q '^kind=soft$' "$PEN_INI" && ok "P0 pen.ini 预置为 soft" || bad "P0 pen.ini 预置失败"
check_pen_unchanged "P0 pen.ini 摘要记录"

echo ""
echo "=== P1 放映前收到快照只缓存、不创建 UI ==="
mark
inject_line '{"v":1,"revision":1,"state":"class","courseKey":"g:math","courseName":"数学","nextProfile":{"collapsed":true,"mode":"pen","penKind":"hard","penWidth":8,"penColor":"red","eraserSize":64},"sentAt":"2026-01-01T08:00:00"}'
if wait_new '收到快照 rev=1' 6; then
    ok "P1 接收器收到数学快照 rev=1"
else
    bad "P1 未收到数学快照 rev=1"
fi
if wait_new '收到课程快照' 6; then
    ok "P1 AppController 收到课程快照回调"
else
    bad "P1 AppController 未收到课程快照回调"
fi
sleep 0.6
[ "$(cnt_since '应用待用预设 collapsed=')" -eq 0 ] \
    && ok "P1 放映前不应用预设（只缓存）" \
    || bad "P1 放映前错误地应用了预设"
[ "$(cnt_since '进入全屏放映，创建 UI')" -eq 0 ] \
    && ok "P1 放映前不创建 UI" \
    || bad "P1 放映前创建了 UI"
check_pen_unchanged "P1 pen.ini 未被改写"

echo ""
echo "=== P2 进入放映应用数学预设 ==="
mark
addon_begin
if wait_new '应用待用预设 collapsed=' 12; then
    ok "P2 进入放映应用待用预设"
else
    bad "P2 进入放映未应用待用预设"
    tail -30 "$APLOG"
fi
APPLY1=$(latest_new '应用待用预设 collapsed=')
echo "    应用日志：${APPLY1:-<空>}"
if printf '%s' "$APPLY1" | grep -q 'collapsed=1 mode=pen kind=hard width=8 color=red eraser=64'; then
    ok "P2 应用参数为数学预设（collapsed=1/mode=pen/hard/8/red/64）"
else
    bad "P2 应用参数不符：${APPLY1:-<空>}"
fi
if wait_new 'UI 布局完成 client=' 10; then
    ok "P2 放映 UI 布局完成"
else
    bad "P2 放映 UI 未完成布局"
fi
sleep 1
check_pen_unchanged "P2 pen.ini 未被改写（仍 soft）"

# 记录应用日志中的参数，供后续“不新增应用”断言使用
APPLY_COUNT_P2=$(cnt_all '应用待用预设 collapsed=')

echo ""
echo "=== P3 放映中实际绘制后切换课程不立即生效（核心）==="
mark
draw_stroke
sleep 0.8
if wait_new '开始笔迹 id=-?[0-9]+ page=[0-9]+ role=pen' 6; then
    ok "P3 放映中实际绘制（笔模式 role=pen）"
else
    bad "P3 绘制未产生笔模式笔迹"
    tail -20 "$APLOG"
fi
if wait_new '结束笔迹 id=' 6; then
    ok "P3 笔迹正常结束"
else
    bad "P3 未记录笔迹结束"
fi

HAVE_CONVERT=0
if command -v convert >/dev/null 2>&1; then
    HAVE_CONVERT=1
    sleep 0.5
    if convert x:root "$D/after-draw.png" 2>/dev/null; then
        PIX_DRAW=$(convert "$D/after-draw.png" -format "%[pixel:p{600,400}]" info: 2>/dev/null)
        echo "    绘制后 (600,400) 像素：$PIX_DRAW"
        if pixel_is_red "$PIX_DRAW"; then
            ok "P3 像素验证：绘制后出现红色笔迹"
        else
            bad "P3 像素验证：绘制后未检测到红色笔迹（$PIX_DRAW）"
        fi
    else
        echo "    提示：截图失败，跳过像素级笔迹校验"
        HAVE_CONVERT=0
    fi
else
    echo "    提示：缺少 convert，跳过像素级笔迹校验"
fi

# 注入专门的 eraser 预设消息：绝不能切换到橡皮模式
mark
inject_line '{"v":1,"revision":2,"state":"class","courseKey":"g:chem","courseName":"化学","nextProfile":{"collapsed":true,"mode":"eraser","penKind":"hard","penWidth":10,"penColor":"green","eraserSize":32},"sentAt":"2026-01-01T08:01:00"}'
if wait_new '收到快照 rev=2' 6; then
    ok "P3 收到化学橡皮预设快照 rev=2"
else
    bad "P3 未收到化学橡皮预设快照 rev=2"
fi
if wait_new '放映中：仅更新待用预设，不应用' 6; then
    ok "P3 放映中收到橡皮预设仅更新待用（不应用）"
else
    bad "P3 放映中缺少“仅更新待用预设，不应用”日志"
fi
sleep 1.2
[ "$(cnt_since '应用待用预设 collapsed=')" -eq 0 ] \
    && ok "P3 橡皮消息未触发应用预设" \
    || bad "P3 橡皮消息错误触发了应用预设"
[ "$(cnt_since '批注模式=2')" -eq 0 ] \
    && ok "P3 未误切到橡皮模式（无 批注模式=2）" \
    || bad "P3 被误切到橡皮模式（出现 批注模式=2）"
[ "$(cnt_since '批注模式=')" -eq 0 ] \
    && ok "P3 未发生任何批注模式切换" \
    || bad "P3 发生了批注模式切换：$(tail -n +"$MARK" "$APLOG" | grep -aE '批注模式=' | tr '\n' ' ')"
[ "$(cnt_since '清页')" -eq 0 ] \
    && ok "P3 未清页/清空笔迹" \
    || bad "P3 出现清页日志"
[ "$(cnt_since '退出全屏放映')" -eq 0 ] \
    && ok "P3 未意外退出放映" \
    || bad "P3 意外退出放映"
[ "$(cnt_since 'UI 布局完成')" -eq 0 ] \
    && ok "P3 未重建 UI/重新布局" \
    || bad "P3 发生 UI 重新布局"

# 注入物理预设 B（SPEC 场景）
mark
inject_line '{"v":1,"revision":3,"state":"class","courseKey":"g:phys","courseName":"物理","nextProfile":{"collapsed":false,"mode":"pen","penKind":"soft","penWidth":6,"penColor":"blue","eraserSize":128,"quickColorEnabled":true,"quickColors":["yellow","green","black"]},"sentAt":"2026-01-01T08:02:00"}'
if wait_new '收到快照 rev=3' 6; then
    ok "P3 收到物理预设快照 rev=3"
else
    bad "P3 未收到物理预设快照 rev=3"
fi
if wait_new '放映中：仅更新待用预设，不应用' 6; then
    ok "P3 放映中切换课程仅更新待用预设"
else
    bad "P3 放映中切换课程缺少“仅更新待用预设”日志"
fi
sleep 1.5
[ "$(cnt_since '应用待用预设 collapsed=')" -eq 0 ] \
    && ok "P3 放映中切换课程未应用预设（等待 1.5s 后仍无新增）" \
    || bad "P3 放映中切换课程错误应用了预设"
[ "$(cnt_since '批注模式=')" -eq 0 ] \
    && ok "P3 切换课程后当前批注模式未变" \
    || bad "P3 切换课程导致批注模式改变"
[ "$(cnt_since '清页')" -eq 0 ] \
    && ok "P3 切换课程未清页" \
    || bad "P3 切换课程导致清页"
[ "$(cnt_since '退出全屏放映')" -eq 0 ] \
    && ok "P3 切换课程未退出放映" \
    || bad "P3 切换课程导致退出放映"
[ "$(cnt_since 'UI 布局完成')" -eq 0 ] \
    && ok "P3 切换课程未重建 UI" \
    || bad "P3 切换课程导致 UI 重建"
[ "$(cnt_since '开始笔迹')" -eq 0 ] \
    && ok "P3 切换课程未产生额外绘制/重放" \
    || bad "P3 切换课程期间出现意外笔迹日志"
check_pen_unchanged "P3 切换课程后 pen.ini 仍为 soft 未变"

if [ "$HAVE_CONVERT" -eq 1 ]; then
    sleep 0.3
    if convert x:root "$D/after-p3.png" 2>/dev/null; then
        PIX_P3=$(convert "$D/after-p3.png" -format "%[pixel:p{600,400}]" info: 2>/dev/null)
        echo "    P3 等待后 (600,400) 像素：$PIX_P3"
        if pixel_is_red "$PIX_P3"; then
            ok "P3 已有笔迹保留（像素仍为红色）"
        else
            bad "P3 已有笔迹丢失（像素=$PIX_P3）"
        fi
    fi
fi

# 仍处于笔模式：再画一笔，必须仍是 role=pen（若被误切橡皮/无工具则失败）
mark
draw_stroke
sleep 0.6
if wait_new '开始笔迹 id=-?[0-9]+ page=[0-9]+ role=pen' 6; then
    ok "P3 切换课程后当前工具仍为批注（新笔画 role=pen）"
else
    bad "P3 切换课程后当前工具被改变（新笔画非 role=pen）"
    tail -20 "$APLOG"
fi

echo ""
echo "=== P4 退出放映后重新进入应用物理预设 ==="
mark
addon_end
if wait_new '退出全屏放映，销毁 UI 并清空笔迹' 10; then
    ok "P4 退出放映销毁 UI 并清空本次笔迹"
else
    bad "P4 未记录退出放映"
fi
sleep 0.6
mark
addon_begin
if wait_new '应用待用预设 collapsed=' 12; then
    ok "P4 重新进入放映应用待用预设"
else
    bad "P4 重新进入放映未应用待用预设"
    tail -30 "$APLOG"
fi
APPLY2=$(latest_new '应用待用预设 collapsed=')
echo "    应用日志：${APPLY2:-<空>}"
if printf '%s' "$APPLY2" | grep -q 'collapsed=0 mode=pen kind=soft width=6 color=blue eraser=128 quick=1 colors=yellow,green,black'; then
    ok "P4 重进应用物理预设 B（collapsed=0/mode=pen/soft/6/blue/128/快捷色 黄绿黑）"
else
    bad "P4 重进应用参数不符：${APPLY2:-<空>}"
fi
[ "$(cnt_since '应用待用预设 collapsed=')" -eq 1 ] \
    && ok "P4 重进仅应用一次新预设" \
    || bad "P4 重进应用预设次数异常（$(cnt_since '应用待用预设 collapsed=')）"
if wait_new 'UI 布局完成 client=' 10; then
    ok "P4 重进放映 UI 布局完成"
else
    bad "P4 重进放映 UI 未完成布局"
fi
check_pen_unchanged "P4 重进后 pen.ini 仍为 soft 未变"
sleep 0.8

echo ""
echo "=== P5 非法消息被丢弃且不影响缓存 ==="
mark
DROPPED_BEFORE=$(cnt_all '丢弃非法消息')
inject_line 'not-json-at-all'
inject_line '{"v":2,"revision":20,"state":"class","courseKey":"g:x","courseName":"化学","nextProfile":{"collapsed":true,"mode":"pen","penKind":"hard","penWidth":9,"penColor":"green","eraserSize":32}}'
inject_line '{"v":1,"revision":21,"state":"class","courseKey":"g:x","courseName":"化学","nextProfile":{"collapsed":true,"mode":"pen","penKind":"hard","penWidth":9,"penColor":"purple","eraserSize":32}}'
inject_line '{"v":1,"revision":22,"state":"class","courseKey":"g:x","courseName":"化学","nextProfile":{"collapsed":true,"mode":"lasso","penKind":"hard","penWidth":9,"penColor":"green","eraserSize":32}}'
inject_line '{"v":1,"revision":23,"state":"class","courseKey":"g:x","courseName":"化学"}'
{ printf '{"v":1,"revision":24,"state":"class","courseKey":"g:x","courseName":"化学"}'; head -c 20000 /dev/zero | tr '\0' ' '; } > "$D/long.json"
inject_file "$D/long.json"
inject_line '{"v":1,"revision":25,"state":"bogus","courseKey":"g:x","courseName":"化学","nextProfile":{"collapsed":true,"mode":"pen","penKind":"hard","penWidth":9,"penColor":"green","eraserSize":32}}'
inject_line '{"v":1,"revision":26,"state":"class","courseKey":"g:x","courseName":"化学","nextProfile":{"collapsed":true,"mode":"pen","penKind":"hard","penWidth":9,"penColor":"green","eraserSize":32,"quickColorEnabled":"yes"}}'
inject_line '{"v":1,"revision":27,"state":"class","courseKey":"g:x","courseName":"化学","nextProfile":{"collapsed":true,"mode":"pen","penKind":"hard","penWidth":9,"penColor":"green","eraserSize":32,"quickColors":["red","blue"]}}'
inject_line '{"v":1,"revision":28,"state":"class","courseKey":"g:x","courseName":"化学","nextProfile":{"collapsed":true,"mode":"pen","penKind":"hard","penWidth":9,"penColor":"green","eraserSize":32,"quickColors":["red","blue","purple"]}}'
# 协议字段超长：courseName > 128 字符、courseKey > 256 字符（各一行，必须整条丢弃）
python3 - "$D/longfields.json" <<'PY'
import json, sys
profile = {"collapsed": True, "mode": "pen", "penKind": "hard", "penWidth": 9,
           "penColor": "green", "eraserSize": 32}
lines = [
    {"v": 1, "revision": 29, "state": "class", "courseKey": "g:x",
     "courseName": "长" * 200, "nextProfile": profile},
    {"v": 1, "revision": 30, "state": "class", "courseKey": "k" * 300,
     "courseName": "化学", "nextProfile": profile},
]
with open(sys.argv[1], "w", encoding="utf-8") as f:
    for item in lines:
        f.write(json.dumps(item, ensure_ascii=False) + "\n")
PY
inject_file "$D/longfields.json"

NEED_DROPPED=$((DROPPED_BEFORE + 11))
DROP_OK=0
for _ in $(seq 1 60); do
    if [ "$(cnt_all '丢弃非法消息')" -ge "$NEED_DROPPED" ]; then
        DROP_OK=1
        break
    fi
    sleep 0.1
done
if [ "$DROP_OK" -eq 1 ]; then
    ok "P5 非法消息被丢弃并记录日志（丢弃计数 $DROPPED_BEFORE → $(cnt_all '丢弃非法消息')）"
else
    bad "P5 非法消息未被正确丢弃（丢弃计数 $(cnt_all '丢弃非法消息')，期望 ≥ $NEED_DROPPED）"
fi
SIZE_OK=0
for _ in $(seq 1 30); do
    if [ "$(cnt_since '超过 16384 字节上限')" -ge 1 ]; then
        SIZE_OK=1
        break
    fi
    sleep 0.1
done
[ "$SIZE_OK" -eq 1 ] && ok "P5 超长行（>16KB）被拒绝" || bad "P5 超长行未被拒绝"
sleep 0.5
[ "$(cnt_since '收到快照 rev=')" -eq 0 ] \
    && ok "P5 非法消息未产生有效快照" \
    || bad "P5 非法消息被误认为有效快照：$(cnt_since '收到快照 rev=')"
[ "$(cnt_since '应用待用预设 collapsed=')" -eq 0 ] \
    && ok "P5 非法消息未触发应用预设" \
    || bad "P5 非法消息触发应用预设"
[ "$(cnt_since '批注模式=')" -eq 0 ] && ok "P5 非法消息未改变批注模式" || bad "P5 非法消息改变批注模式"
[ "$(cnt_since '清页')" -eq 0 ] && ok "P5 非法消息未清页" || bad "P5 非法消息导致清页"
check_pen_unchanged "P5 pen.ini 仍为 soft 未变"
kill -0 "$LP_PID" 2>/dev/null && ok "P5 非法消息后进程存活" || bad "P5 非法消息后进程退出"

# 退出重进，缓存应仍是物理预设 B
mark
addon_end
if wait_new '退出全屏放映，销毁 UI 并清空笔迹' 10; then
    ok "P5 退出放映"
else
    bad "P5 退出放映失败"
fi
sleep 0.5
mark
addon_begin
if wait_new '应用待用预设 collapsed=' 12; then
    ok "P5 重进放映应用预设"
else
    bad "P5 重进放映未应用预设"
fi
APPLY3=$(latest_new '应用待用预设 collapsed=')
if printf '%s' "$APPLY3" | grep -q 'collapsed=0 mode=pen kind=soft width=6 color=blue eraser=128 quick=1 colors=yellow,green,black'; then
    ok "P5 非法消息未影响缓存（重进仍应用物理预设 B，含快捷颜色）"
else
    bad "P5 重进应用参数异常：${APPLY3:-<空>}"
fi
[ "$(cnt_since '应用待用预设 collapsed=')" -eq 1 ] \
    && ok "P5 重进仅应用一次" \
    || bad "P5 重进应用次数异常"
wait_new 'UI 布局完成 client=' 10 >/dev/null 2>&1
check_pen_unchanged "P5 重进后 pen.ini 仍为 soft 未变"
sleep 0.6

echo ""
echo "=== P6 nextProfile=null 后重进保持默认 ==="
mark
addon_end
if wait_new '退出全屏放映，销毁 UI 并清空笔迹' 10; then
    ok "P6 退出放映"
else
    bad "P6 退出放映失败"
fi
sleep 0.5
mark
inject_line '{"v":1,"revision":100,"state":"breaking","courseKey":null,"courseName":null,"nextProfile":null,"sentAt":"2026-01-01T08:03:00"}'
if wait_new '收到快照 rev=100 state=breaking' 6; then
    ok "P6 收到 nextProfile=null 快照"
else
    bad "P6 未收到 nextProfile=null 快照"
fi
if wait_new 'next=无（null）' 6; then
    ok "P6 接收器缓存清空待用预设（next=无）"
else
    bad "P6 日志未体现待用预设清空"
fi
sleep 0.4
mark
addon_begin
if wait_new 'UI 布局完成 client=' 12; then
    ok "P6 重进放映完成 UI 布局"
else
    bad "P6 重进放映未完成布局"
fi
sleep 1.5
[ "$(cnt_since '应用待用预设 collapsed=')" -eq 0 ] \
    && ok "P6 nextProfile=null 时重进不应用任何预设（保持默认）" \
    || bad "P6 nextProfile=null 时错误应用了预设"
[ "$(cnt_since '应用待用预设')" -eq 0 ] \
    && ok "P6 无任何预设应用日志" \
    || bad "P6 出现预设应用日志"
kill -0 "$LP_PID" 2>/dev/null && ok "P6 进程存活无崩溃" || bad "P6 进程已退出"
check_pen_unchanged "P6 pen.ini 仍为 soft 未变"

echo ""
echo "=== P7 课间/全局预设只更新不应用，退出重进后生效 ==="
mark
inject_line '{"v":1,"revision":101,"state":"breaking","courseKey":null,"courseName":null,"nextProfile":{"collapsed":false,"mode":"none","penKind":"soft","penWidth":5,"penColor":"green","eraserSize":32},"sentAt":"2026-01-01T08:04:00"}'
if wait_new '收到快照 rev=101 state=breaking' 6; then
    ok "P7 放映中收到课间+全局预设快照"
else
    bad "P7 未收到课间+全局预设快照"
fi
if wait_new '放映中：仅更新待用预设，不应用' 6; then
    ok "P7 课间/全局预设只更新待用不应用"
else
    bad "P7 缺少“仅更新待用预设，不应用”日志"
fi
sleep 1.5
[ "$(cnt_since '应用待用预设 collapsed=')" -eq 0 ] && ok "P7 课间预设未应用到当前放映" || bad "P7 课间预设错误应用"
[ "$(cnt_since '批注模式=')" -eq 0 ] && ok "P7 课间预设未切换当前模式" || bad "P7 课间预设切换了当前模式"
[ "$(cnt_since '清页')" -eq 0 ] && ok "P7 课间预设未清页" || bad "P7 课间预设导致清页"
[ "$(cnt_since '退出全屏放映')" -eq 0 ] && ok "P7 课间预设未导致退出放映" || bad "P7 课间预设导致退出放映"
[ "$(cnt_since 'UI 布局完成')" -eq 0 ] && ok "P7 课间预设未重建 UI" || bad "P7 课间预设导致 UI 重建"
check_pen_unchanged "P7 pen.ini 仍为 soft 未变"

mark
addon_end
if wait_new '退出全屏放映，销毁 UI 并清空笔迹' 10; then
    ok "P7 退出放映"
else
    bad "P7 退出放映失败"
fi
sleep 0.5
mark
addon_begin
if wait_new '应用待用预设 collapsed=' 12; then
    ok "P7 退出重进后应用全局预设"
else
    bad "P7 退出重进后未应用全局预设"
    tail -30 "$APLOG"
fi
APPLY4=$(latest_new '应用待用预设 collapsed=')
echo "    应用日志：${APPLY4:-<空>}"
if printf '%s' "$APPLY4" | grep -q 'collapsed=0 mode=none kind=soft width=5 color=green eraser=32'; then
    ok "P7 全局预设 C 参数匹配（collapsed=0/mode=none/soft/5/green/32）"
else
    bad "P7 全局预设 C 参数不符：${APPLY4:-<空>}"
fi
[ "$(cnt_since '应用待用预设 collapsed=')" -eq 1 ] && ok "P7 退出重进仅应用一次全局预设" || bad "P7 退出重进应用次数异常"
wait_new 'UI 布局完成 client=' 10 >/dev/null 2>&1
check_pen_unchanged "P7 pen.ini 仍为 soft 未变"

# 清理本次放映（不等待可选的退出日志）
addon_end
sleep 0.5

echo ""
echo "=== P8 loongpen 设置页全局默认预设：恒作为放映基线（无启用开关） ==="
# 全局默认已从 ClassIsland 插件移至 loongpen 自带设置页，持久化在 pen.ini [default]
printf '[pen]\nkind=hard\n\n[default]\ncollapsed=true\nmode=pen\npenWidth=9\npenColor=blue\neraserSize=128\nquickColorEnabled=true\nquickColor1=red\nquickColor2=green\nquickColor3=blue\n' > "$PEN_INI"
PEN_HASH=$(sha256sum "$PEN_INI" | awk '{print $1}')

# 清空插件待用预设，验证没有 ClassIsland 预设时仍应用本地全局默认
inject_line '{"v":1,"revision":102,"state":"breaking","courseKey":null,"courseName":null,"nextProfile":null,"sentAt":"2026-01-01T08:05:00"}'
if wait_new '收到快照 rev=102 state=breaking' 6; then
    ok "P8 已收到清空待用预设的快照（rev=102 next=null）"
else
    bad "P8 未收到清空待用预设的快照（rev=102）"
fi

mark
addon_begin
if wait_new '应用本地默认预设 collapsed=' 12; then
    ok "P8 进入放映应用本地全局默认预设"
else
    bad "P8 进入放映未应用本地全局默认预设"
    tail -30 "$APLOG"
fi
LOCAL_APPLY=$(latest_new '应用本地默认预设 collapsed=')
echo "    应用日志：${LOCAL_APPLY:-<空>}"
if printf '%s' "$LOCAL_APPLY" | grep -q 'collapsed=1 mode=pen kind=hard width=9 color=blue eraser=128 quick=1 colors=red,green,blue'; then
    ok "P8 本地全局默认参数匹配（collapsed=1/mode=pen/hard/9/blue/128/快捷色 红绿蓝）"
else
    bad "P8 本地全局默认参数不符：${LOCAL_APPLY:-<空>}"
fi
[ "$(cnt_since '应用待用预设 collapsed=')" -eq 0 ] && ok "P8 无插件预设时不应用待用预设" || bad "P8 无插件预设时错误应用待用预设"
if wait_new 'UI 布局完成 client=' 10; then
    ok "P8 放映 UI 布局完成"
else
    bad "P8 放映 UI 未完成布局"
fi
sleep 0.8
mark
draw_stroke
sleep 0.8
if wait_new '开始笔迹 id=-?[0-9]+ page=[0-9]+ role=pen' 6; then
    ok "P8 本地默认模式为批注（绘制产生 pen 笔迹）"
else
    bad "P8 本地默认模式下未产生 pen 笔迹"
fi
if [ "$HAVE_CONVERT" -eq 1 ]; then
    sleep 0.4
    if convert x:root "$D/after-local-default.png" 2>/dev/null; then
        PIX_LOCAL=$(convert "$D/after-local-default.png" -format "%[pixel:p{600,400}]" info: 2>/dev/null)
        echo "    本地默认绘制后 (600,400) 像素：$PIX_LOCAL"
        if printf '%s' "$PIX_LOCAL" | sed -nE 's/^s?rgba?\(([0-9.]+),([0-9.]+),([0-9.]+).*/\1 \2 \3/p' \
            | awk '{ exit !($1 < 100 && $2 >= 80 && $2 <= 160 && $3 > 160) }'; then
            ok "P8 像素验证：出现蓝色笔迹（本地默认 9px 蓝色）"
        else
            bad "P8 像素验证：未检测到蓝色笔迹（$PIX_LOCAL）"
        fi
    else
        echo "    提示：截图失败，跳过 P8 像素级笔迹校验"
    fi
else
    echo "    提示：缺少 convert，跳过 P8 像素级笔迹校验"
fi
check_pen_unchanged "P8 pen.ini 未被改写（仍 hard）" hard

addon_end
sleep 0.6
# 退出放映时 PenSettingsImpl::reset() 只恢复内存运行时值，绝不持久化改写
# pen.ini（否则会把全局默认笔型 hard 回写成旧的内存默认值 soft）。
check_pen_unchanged "P8 退出放映后 pen.ini 仍为 hard 未被 reset 改写" hard

echo ""
echo "=== 8. 进程状态与日志留档 ==="
kill -0 "$LP_PID" 2>/dev/null && ok "loongpen 全程存活" || bad "loongpen 已退出"
echo "    应用日志：$APLOG（共 $(wc -l < "$APLOG") 行）"
if [ "$FAIL" -gt 0 ]; then
    echo "    ---- 关键日志片段（COLLAB / 笔迹 / 模式 / 清页）----"
    grep -aE 'COLLAB|开始笔迹|结束笔迹|批注模式=|清页|进入全屏|退出全屏' "$APLOG" | tail -60
fi

echo ""
echo "RESULT: PASS=$PASS FAIL=$FAIL"
[ "$FAIL" -eq 0 ]
