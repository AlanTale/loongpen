#!/usr/bin/env bash
# lp-functest.sh —— loongpen 功能测试（Xvfb 无头环境，两种几何来源场景）
# 场景 A：openbox WM，放映窗口由 _NET_WM_STATE EWMH 全屏属性定位
# 场景 B：无 WM，放映窗口由几何回退定位（对应不设置 _NET_WM_STATE 的 WM）
# 注意：这两种路径只决定"放映窗口客户区几何"（叠加层/侧边栏贴合用），
#       **不参与放映状态判定** —— 进/出放映只由 WPS 加载项桥上报（见
#       src/wps/WpsMonitorImpl.h）。本脚本通过 curl 模拟加载项事件。
# 用法: wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-functest.sh
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
DST=/root/lp-test
LOG=/root/lp-test.log
APLOG=/root/lp-app.log
PASS=0; FAIL=0
ok(){ echo "[OK] $1"; PASS=$((PASS+1)); }
bad(){ echo "[NG] $1"; FAIL=$((FAIL+1)); }
cleanup(){ [ -n "${HB:-}" ] && kill "$HB" 2>/dev/null; HB=""
  pkill -x loongpen 2>/dev/null; pkill -x wpssim 2>/dev/null; pkill openbox 2>/dev/null; pkill Xvfb 2>/dev/null;
  # 侧边栏状态自本版起只在本次放映内有效（不写 QSettings）；这里仅清理旧版本可能残留的配置，
  # 保证每次都是"展开"基线布局
  rm -rf "$HOME/.config/loongpen"; return 0; }
trap cleanup EXIT
cleanup

# 放映判定只认加载项桥（src/wps/WpsMonitorImpl.h）：真机加载项每 1s 一条心跳，
# 放映中超过 10s 无事件即判退场。以下函数模拟加载项的上报。
bridge_post(){ curl -s -m 2 -X POST -H 'Content-Type: text/plain' -d "$1" \
               http://127.0.0.1:39674/event >/dev/null 2>&1; }
hb_start(){ ( while :; do bridge_post '{"ev":"heartbeat","show":1}'; sleep 1; done ) & HB=$!; }
hb_stop(){ if [ -n "${HB:-}" ]; then kill "$HB" 2>/dev/null; HB=""; fi; }
addon_begin(){ bridge_post '{"ev":"begin","show":1}'; hb_start; }
addon_end(){ hb_stop; bridge_post '{"ev":"end","show":0}'; }

echo "=== 1. 编译（Release + DebugLog 两种变体）==="
rm -rf "$DST"; mkdir -p "$DST"
cp -r "$SRC/src" "$DST/src"
cp "$SRC/CMakeLists.txt" "$DST/"
cd "$DST"
cmake -S . -B b-rel -DCMAKE_BUILD_TYPE=Release >>"$LOG" 2>&1 \
  && cmake --build b-rel -j"$(nproc)" >>"$LOG" 2>&1 \
  && ok "Release 编译" || bad "Release 编译"
cmake -S . -B b-dbg -DCMAKE_BUILD_TYPE=Release -DLOONGPEN_ENABLE_DEBUG_LOG=ON >>"$LOG" 2>&1 \
  && cmake --build b-dbg -j"$(nproc)" >>"$LOG" 2>&1 \
  && ok "DebugLog 编译" || bad "DebugLog 编译"

REL=$(find b-rel -name loongpen -type f | head -1)
DBG=$(find b-dbg -name loongpen -type f | head -1)
[ -x "$REL" ] && [ -x "$DBG" ] || { bad "二进制缺失"; echo "PASS=$PASS FAIL=$FAIL"; exit 1; }

echo "=== 2. 全屏模拟窗口 wpssim（WM_CLASS 含 wps）==="
rm -rf wpssim-src wpssim-build wpssim
mkdir -p wpssim-src
cat > wpssim-src/wpssim.cpp <<'EOF'
#include <QApplication>
#include <QScreen>
#include <QWidget>
#include <cstdlib>
int main(int argc, char** argv){
    QApplication app(argc, argv);
    QWidget w; w.setWindowFlag(Qt::FramelessWindowHint);
    w.showFullScreen();
    // 无 WM 环境：showFullScreen 无人执行，手动铺满屏幕模拟放映客户区
    //（走轮询器的几何回退全屏判定路径）
    if (qEnvironmentVariableIsSet("WPSSIM_FORCE_GEOM")) {
        if (auto* s = QGuiApplication::primaryScreen())
            w.setGeometry(s->geometry());
    }
    w.setWindowTitle("wps-office-wr");
    return app.exec();
}
EOF
cat > wpssim-src/CMakeLists.txt <<'EOF'
cmake_minimum_required(VERSION 3.16)
project(wpssim LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_executable(wpssim-bin wpssim.cpp)
target_link_libraries(wpssim-bin Qt6::Widgets)
EOF
cmake -S wpssim-src -B wpssim-build >>"$LOG" 2>&1 && cmake --build wpssim-build >>"$LOG" 2>&1 \
  && cp wpssim-build/wpssim-bin ./wpssim && ok "wpssim 编译" || bad "wpssim 编译"

# ---------------------------------------------------------------------------
# run_scenario <名称> <是否启动openbox> <是否强制几何> <模拟程序名>
# 程序名决定 WM_CLASS instance（Qt 取 argv[0] 基名）：
#   wpssim → "wps"、wppsim → "wpp"（WPS 演示真实类名）
# ---------------------------------------------------------------------------
run_scenario(){
  local NAME="$1" WITH_WM="$2" FORCE="$3" EXE="${4:-wpssim}"
  echo ""
  echo "########## 场景 $NAME ##########"
  export DISPLAY=:99
  # 显式锁定 xcb：环境里若残留 WAYLAND_DISPLAY，Qt 会先尝试 wayland 插件。
  export QT_QPA_PLATFORM=xcb
  pkill -x loongpen 2>/dev/null; pkill -x "$EXE" 2>/dev/null; pkill openbox 2>/dev/null
  pgrep -x Xvfb >/dev/null || { Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 & sleep 1; }
  [ "$WITH_WM" = "yes" ] && { openbox >/dev/null 2>&1 & sleep 1; }

  echo "--- 4. 驻留启动稳定性 ---"
  : >"$APLOG"
  "$DBG" >>"$APLOG" 2>&1 &
  local LP=$!
  sleep 4
  if kill -0 $LP 2>/dev/null; then ok "$NAME 后台驻留启动（4s 存活）"; else bad "$NAME 后台驻留启动"; fi
  echo "    驻留内存 RSS=$(ps -o rss= -p $LP 2>/dev/null | tr -d ' ')KB"

  echo "--- 5. 单实例锁（静默退出，无提示卡）---"
  local OUT RC
  OUT=$(timeout 3 "$DBG" 2>&1); RC=$?
  if [ "$RC" -eq 0 ] && ! echo "$OUT" | grep -q "已有实例在运行\|已在后台运行"; then
    ok "$NAME 单实例静默退出"
  else
    bad "$NAME 单实例退出异常(RC=$RC 输出:$OUT)"
  fi

  echo "--- 6. 全屏放映检测（加载项判定；WM_CLASS=$EXE 仅供几何）---"
  if [ "$FORCE" = "yes" ]; then WPSSIM_FORCE_GEOM=1 "./$EXE" >>"$APLOG" 2>&1 &
  else "./$EXE" >>"$APLOG" 2>&1 & fi
  local WP=$!
  addon_begin
  sleep 4
  grep -aq "state -> FullscreenPlaying" "$APLOG" && ok "$NAME 全屏放映自动检测" || bad "$NAME 全屏放映自动检测"
  grep -aq "UI 布局完成" "$APLOG" && ok "$NAME 侧边栏/叠加层布局完成" || bad "$NAME 侧边栏/叠加层布局完成"
  grep -a "fullscreen wps win\|client geometry" "$APLOG" | head -1 | sed 's/^/    /'

  # 侧边栏高度必须贴合按钮内容（52x326 = 6 按钮：5 功能 + 收起/展开），
  # 不得再按客户区比例拉伸出上下空白
  local GEO
  GEO=$(xwininfo -root -tree 2>/dev/null | grep -c '52x326')
  xwininfo -root -tree 2>/dev/null | grep -o '52x[0-9]*' | sort -u | head -3 | sed 's/^/    实测栏宽高: /'
  if [ "$GEO" -ge 2 ]; then ok "$NAME 侧边栏高度贴合内容（无上下空白）"; else bad "$NAME 侧边栏高度异常（命中 $GEO，期望 ≥2）"; fi

  echo "--- 7. 放映中资源占用 ---"
  echo "    放映态内存 RSS=$(ps -o rss= -p $LP 2>/dev/null | tr -d ' ')KB CPU=$(ps -o %cpu= -p $LP 2>/dev/null | tr -d ' ')%"

  echo "--- 8. 进出放映 3 循环稳定性 ---"
  local CYC_OK=1 i NEW
  for i in 1 2 3; do
    addon_end
    kill $WP 2>/dev/null; sleep 2
    grep -aq "FullscreenPlaying -> Idle" "$APLOG" || CYC_OK=0
    if [ "$FORCE" = "yes" ]; then WPSSIM_FORCE_GEOM=1 "./$EXE" >>"$APLOG" 2>&1 &
    else "./$EXE" >>"$APLOG" 2>&1 & fi
    WP=$!
    addon_begin
    sleep 3
    NEW=$(grep -ac "state -> FullscreenPlaying" "$APLOG")
    [ "$NEW" -ge $((i+1)) ] || CYC_OK=0
  done
  addon_end
  kill $WP 2>/dev/null; sleep 2
  [ $CYC_OK -eq 1 ] && ok "$NAME 3 次进出放映循环稳定" || bad "$NAME 3 次进出放映循环稳定"
  kill -0 $LP 2>/dev/null && ok "$NAME 循环后主进程存活" || bad "$NAME 循环后主进程存活"
  echo "    循环后内存 RSS=$(ps -o rss= -p $LP 2>/dev/null | tr -d ' ')KB"

  echo "--- 9. 干净退出 ---"
  kill $LP 2>/dev/null
  local t
  for t in $(seq 20); do kill -0 $LP 2>/dev/null || break; sleep 0.3; done
  if kill -0 $LP 2>/dev/null; then bad "$NAME SIGTERM 后 6s 未退出"; else ok "$NAME SIGTERM 干净退出"; fi
  pkill -x "$EXE" 2>/dev/null; pkill openbox 2>/dev/null
}

run_scenario "A(openbox/EWMH, class=wps)" yes no wpssim
run_scenario "B(无WM/几何回退, class=wps)" no yes wpssim
cp wpssim wppsim
run_scenario "C(麒麟wpp类名, openbox)" yes no wppsim

echo ""
echo "=== 场景 D：负向控制（非 WPS 全屏窗口不得误检）==="
export DISPLAY=:99
export QT_QPA_PLATFORM=xcb
pgrep -x Xvfb >/dev/null || { Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 & sleep 1; }
openbox >/dev/null 2>&1 & sleep 1
cp wpssim othersim
"$DBG" >"$APLOG" 2>&1 & LP=$!
sleep 3
./othersim >>"$APLOG" 2>&1 & sleep 4
if grep -aq "state -> FullscreenPlaying" "$APLOG"; then bad "D 非 WPS 全屏窗口被误检"; else ok "D 非 WPS 全屏窗口不误检"; fi
kill $LP 2>/dev/null; pkill -x othersim 2>/dev/null; pkill openbox 2>/dev/null

echo ""
echo "RESULT: PASS=$PASS FAIL=$FAIL"
[ $FAIL -eq 0 ]
