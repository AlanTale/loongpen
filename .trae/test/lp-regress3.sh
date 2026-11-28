#!/usr/bin/env bash
# lp-regress3.sh —— 三个核心问题的回归测试（问题2 见 lp-dbus-page-test.sh）
#
# 用例：
#   R1  批注实时显示（DPR=1 与 DPR=2 都必须在画完立刻可见，不得等翻页）
#   R2  翻页往返后笔迹保留在同一物理页
#   R3  橡皮擦除实时显示（擦掉后立刻消失）
#   R4  默认模式下点击画面穿透到 WPS（栏外点击可换页的前提）
set -u
export DISPLAY=:99
# 会话里可能残留 WAYLAND_DISPLAY（WSL/宿主透传），Qt 会先尝试 wayland 插件并
# 报错/延迟启动；这些用例只验证 X11 行为，显式锁定 xcb 平台。
export QT_QPA_PLATFORM=xcb
PASS=0; FAIL=0
ok(){ echo "[OK] $1"; PASS=$((PASS+1)); }
bad(){ echo "[NG] $1"; FAIL=$((FAIL+1)); }
cleanup(){ [ -n "${HB:-}" ] && kill "$HB" 2>/dev/null; HB=""
  pkill -x loongpen 2>/dev/null; pkill -x wpssim2 2>/dev/null; pkill openbox 2>/dev/null; pkill Xvfb 2>/dev/null;
  # 侧边栏状态自本版起只在本次放映内有效（不写 QSettings）；这里仅清理旧版本残留配置，
  # 保证"展开"基线（按钮坐标依赖栏高）
  rm -rf "$HOME/.config/loongpen"; return 0; }
trap cleanup EXIT
cleanup; sleep 1

which convert >/dev/null 2>&1 || apt-get install -y imagemagick >/dev/null 2>&1
which curl >/dev/null 2>&1 || apt-get install -y curl >/dev/null 2>&1

# 向 loongpen 的 WpsBridge 推事件（等价于 WPS 加载项在真机上的真实上报，
# 协议见 src/wps/WpsBridge.h）。放映判定只认加载项（src/wps/WpsMonitorImpl.h），
# 放映中超过 10s 无事件即判退场，故放映期间持续发心跳。
bridge_post(){ curl -s -m 2 -X POST -H 'Content-Type: text/plain' -d "$1" \
               http://127.0.0.1:39674/event >/dev/null 2>&1; }
hb_start(){ ( while :; do bridge_post '{"ev":"heartbeat","show":1}'; sleep 1; done ) & HB=$!; }
hb_stop(){ if [ -n "${HB:-}" ]; then kill "$HB" 2>/dev/null; HB=""; fi; }
addon_begin(){ bridge_post '{"ev":"begin","show":1}'; hb_start; }
addon_end(){ hb_stop; bridge_post '{"ev":"end","show":0}'; }

S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
D=/root/regress3
rm -rf "$D"; mkdir -p "$D"
cp -r "$SRC/src" "$D/src"; cp "$SRC/CMakeLists.txt" "$D/"
cmake -S "$D" -B "$D/b" -DCMAKE_BUILD_TYPE=Release -DLOONGPEN_ENABLE_DEBUG_LOG=ON >/dev/null 2>&1 \
  && cmake --build "$D/b" -j"$(nproc)" >/dev/null 2>&1 \
  && ok "调试版编译" || { bad "调试版编译"; exit 1; }

# --- 会记录点击的放映模拟窗口 ---
mkdir -p "$D/wps"; cat > "$D/wps/main.cpp" <<'EOF'
#include <QApplication>
#include <QMouseEvent>
#include <QWidget>
#include <cstdio>
class W : public QWidget {
public:
    void mousePressEvent(QMouseEvent* e) override {
        printf("WPSSIM_CLICK %.0f %.0f\n", e->globalPosition().x(), e->globalPosition().y());
        fflush(stdout);
    }
};
int main(int argc, char** argv){
    QApplication a(argc, argv);
    W w; w.setWindowFlag(Qt::FramelessWindowHint);
    w.showFullScreen(); w.setWindowTitle("wps-office-wr");
    return a.exec();
}
EOF
cat > "$D/wps/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.16)
project(wpsim LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_executable(wpsim main.cpp)
target_link_libraries(wpsim Qt6::Widgets)
EOF
cmake -S "$D/wps" -B "$D/wps-b" >/dev/null 2>&1 && cmake --build "$D/wps-b" >/dev/null 2>&1 \
  && ok "放映模拟窗口编译" || bad "放映模拟窗口编译"

# 红像素均值：笔迹为红色，其所在区域裁剪后 r 明显大于 0
redness(){ convert "$1" -crop 460x240+380+280 +repage -format "%[fx:mean.r*255]" info: 2>/dev/null; }
# 比较浮点（>阈值）
gt(){ awk -v a="$1" -v b="$2" 'BEGIN{exit !(a > b)}'; }

# 侧边栏按钮在屏幕上的物理坐标：栏高 326 逻辑居中（6 按钮：5 功能 + 收起/展开），
# 按钮间距 54，首按钮偏移 28（上边距 4 + 半按钮 24）
btn_y(){ # $1=DPR  $2=按钮序号(0..4 功能按钮；5=收起/展开)
  awk -v d="$1" -v i="$2" 'BEGIN{ clientH=800/d; top=(clientH-326)/2;
    printf "%d", int((top+4+i*54+24)*d) }'
}
btn_x(){ awk -v d="$1" 'BEGIN{ printf "%d", int(26*d) }'; }

run_case(){
  local NAME="$1" DPR="$2"
  echo ""
  echo "########## $NAME ##########"
  cleanup; sleep 1
  Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 &
  sleep 1
  openbox >/dev/null 2>&1 &
  sleep 1

  QT_SCALE_FACTOR="$DPR" "$D/b/src/loongpen" >/root/r3-app.log 2>&1 &
  local LP=$!
  sleep 3
  "$D/wps-b/wpsim" >/root/r3-wps.log 2>&1 &
  local WP=$!
  addon_begin
  sleep 4

  local PX PY NEXT_Y PREV_Y ERASE_Y
  PX=$(btn_x "$DPR"); PY=$(btn_y "$DPR" 2); NEXT_Y=$(btn_y "$DPR" 1)
  PREV_Y=$(btn_y "$DPR" 0); ERASE_Y=$(btn_y "$DPR" 3)

  # R4：默认（未激活批注）点击画面应穿透到 WPS 窗口
  xdotool mousemove 640 400 click 1 >/dev/null 2>&1
  sleep 1
  grep -qa "WPSSIM_CLICK" /root/r3-wps.log && ok "R4 $NAME 点击画面穿透到 WPS（可翻页）" \
      || bad "R4 $NAME 点击画面未穿透（叠加层吞掉输入）"

  # R1：进入批注，画线后必须立刻可见
  xdotool mousemove "$PX" "$PY" click 1 >/dev/null 2>&1
  sleep 1
  xdotool mousemove 400 300 mousedown 1 >/dev/null 2>&1
  local i
  for i in 1 2 3 4 5 6 7 8 9 10; do
    xdotool mousemove $((400 + i * 40)) $((300 + i * 20)) >/dev/null 2>&1
    sleep 0.05
  done
  xdotool mouseup 1 >/dev/null 2>&1
  sleep 1.5
  convert x:root /root/r3-draw.png 2>/dev/null
  local R_DRAW; R_DRAW=$(redness /root/r3-draw.png)
  gt "$R_DRAW" 0.5 && ok "R1 $NAME 批注画完立刻可见（红像素均值 $R_DRAW）" \
      || bad "R1 $NAME 批注未实时显示（红像素均值 $R_DRAW，期望 >0.5）"

  # R2：下一页 + 上一页后，笔迹应仍在同一物理页。
  # 侧边栏按钮只发翻页指令，页码由权威来源确认（PageTracker），
  # 因此必须模拟 WPS 的真实应答，否则页码不变 —— 那样的 R2 是空断言。
  xdotool mousemove "$PX" "$NEXT_Y" click 1 >/dev/null 2>&1
  bridge_post '{"ev":"slideNext","page":1}'     # WPS 真的翻到第 1 页
  sleep 2
  xdotool mousemove "$PX" "$PREV_Y" click 1 >/dev/null 2>&1
  bridge_post '{"ev":"page","page":0}'          # WPS 真的翻回第 0 页
  sleep 2
  convert x:root /root/r3-back.png 2>/dev/null
  local R_BACK; R_BACK=$(redness /root/r3-back.png)
  gt "$R_BACK" 0.5 && ok "R2 $NAME 翻页往返后笔迹保留（红像素均值 $R_BACK）" \
      || bad "R2 $NAME 翻页往返后笔迹丢失（红像素均值 $R_BACK）"

  # R3：切到橡皮擦过笔迹后，应立刻消失
  xdotool mousemove "$PX" "$ERASE_Y" click 1 >/dev/null 2>&1
  sleep 1
  xdotool mousemove 400 300 mousedown 1 >/dev/null 2>&1
  for i in 1 2 3 4 5 6 7 8 9 10; do
    xdotool mousemove $((400 + i * 40)) $((300 + i * 20)) >/dev/null 2>&1
    sleep 0.05
  done
  xdotool mouseup 1 >/dev/null 2>&1
  sleep 1.5
  convert x:root /root/r3-erase.png 2>/dev/null
  local R_ERASE; R_ERASE=$(redness /root/r3-erase.png)
  if gt "$R_BACK" 0.5 && ! gt "$R_ERASE" 0.5; then
    ok "R3 $NAME 橡皮擦除实时生效（擦后红像素均值 $R_ERASE）"
  else
    bad "R3 $NAME 橡皮擦除未实时生效（擦前 $R_BACK → 擦后 $R_ERASE）"
  fi

  addon_end
  kill $WP 2>/dev/null; kill $LP 2>/dev/null; sleep 1
}

run_case "DPR=1" 1
run_case "DPR=2" 2

# ---------------------------------------------------------------------------
# R5：穿透必然失效的场景（-DLOONGPEN_NO_XSHAPE=ON 相当于现场"穿透没生效"）
#     此时默认模式点击画面必须由本工具代为翻页，而不是毫无反应。
# ---------------------------------------------------------------------------
echo ""
echo "########## R5 穿透失效兜底（-DLOONGPEN_NO_XSHAPE=ON） ##########"
cmake -S "$D" -B "$D/b-noshape" -DCMAKE_BUILD_TYPE=Release \
      -DLOONGPEN_ENABLE_DEBUG_LOG=ON -DLOONGPEN_NO_XSHAPE=ON >/dev/null 2>&1 \
  && cmake --build "$D/b-noshape" -j"$(nproc)" >/dev/null 2>&1 \
  && ok "无 XShape 变体编译" || bad "无 XShape 变体编译"
cleanup; sleep 1
Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 &
sleep 1
openbox >/dev/null 2>&1 &
sleep 1
"$D/b-noshape/src/loongpen" >/root/r3-noshape.log 2>&1 &
LP=$!
sleep 3
"$D/wps-b/wpsim" >/dev/null 2>&1 &
WP=$!
addon_begin
sleep 4

xdotool mousemove 640 400 click 1 >/dev/null 2>&1   # 默认模式点击画面
sleep 1.5
if grep -qa "穿透未生效" /root/r3-noshape.log; then
  ok "R5 穿透失效时点击画面仍可翻页（兜底生效）"
  grep -a "穿透未生效" /root/r3-noshape.log | head -1 | sed 's/^/    /'
else
  bad "R5 穿透失效时点击画面无任何反应"
fi
addon_end
kill $WP 2>/dev/null; kill $LP 2>/dev/null

# ---------------------------------------------------------------------------
# R6：运行期日志开关（交付包为 Release，无编译期宏，现场须能靠环境变量取证）
# ---------------------------------------------------------------------------
echo ""
echo "########## R6 运行期日志开关（Release，无编译期宏） ##########"
cmake -S "$D" -B "$D/b-rel" -DCMAKE_BUILD_TYPE=Release >/dev/null 2>&1 \
  && cmake --build "$D/b-rel" -j"$(nproc)" >/dev/null 2>&1 \
  && ok "Release 变体编译" || bad "Release 变体编译"
cleanup; sleep 1
Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 &
sleep 1

"$D/b-rel/src/loongpen" >/root/r6-off.log 2>&1 &
LP=$!; sleep 2; kill $LP 2>/dev/null; sleep 1
LOONGPEN_DEBUG=1 "$D/b-rel/src/loongpen" >/root/r6-on.log 2>&1 &
LP=$!; sleep 2; kill $LP 2>/dev/null; sleep 1

grep -qa '\[LP' /root/r6-on.log \
  && ok "R6 LOONGPEN_DEBUG=1 时输出日志（现场可取证）" \
  || bad "R6 LOONGPEN_DEBUG=1 无输出"
grep -qa '\[LP' /root/r6-off.log \
  && bad "R6 未设开关却输出日志" \
  || ok "R6 未设开关时不输出日志（保持静默）"

echo ""
echo "RESULT: PASS=$PASS FAIL=$FAIL"
[ $FAIL -eq 0 ]