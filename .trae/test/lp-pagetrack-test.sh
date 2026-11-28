#!/usr/bin/env bash
# ============================================================================
# lp-pagetrack-test.sh —— 换页识别重构的端到端回归（页 vs 动画）
#
# 被验证的两个核心问题：
#   问题1  点侧边栏"下一页"但 WPS 只播页内动画（没真翻页）时，
#          当前页批注**不得**被切走（旧实现无条件把页码 +1，批注整片消失）
#   问题2  非本工具触发的翻页（红外遥控 = 键盘、未批注时点击画面穿透给 WPS、
#          WPS 自带工具栏等）必须被识别，批注必须跟着走
#
# 手法：用 curl 向 loongpen 的 WpsBridge（127.0.0.1:39674）推事件，
#       等价于 WPS 加载项在真机上推送的内容（协议见 src/wps/WpsBridge.h）。
#       真机上这些事件由 packaging/wps-addon/main.js 发出。
#
# 用例：
#   S1  无任何页码来源时，点"下一页"→ 严格模式：批注页保持不变 + 告警日志
#   S2  加载项桥连通（GET /ping）
#   S3  ★问题2：桥上报真实翻页 → 批注页跟随（不点任何按钮）
#   S4  页内动画步进（buildNext / 页码不变）→ 批注页零变更
#   S5  ★问题1：点"下一页" + 桥上报同一页码 → 批注页零变更
#   S6  批注与物理页绑定：画线 → 翻页（空）→ 翻回（笔迹重现）
#   S7  退出放映清空，重入放映无残留
#   S10 总页数（官方 Slides.Count）读取 / 去抖 / 退出复位
#   S8  从第 N>1 页进入放映：会话起点不得回落页 0
#   S9  桥拒绝非回环 Host（页面伪造防护）
#
# 用法：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-pagetrack-test.sh
# ============================================================================
set -u
export DISPLAY=:99
# 显式锁定 xcb：环境里若残留 WAYLAND_DISPLAY，Qt 会先尝试 wayland 插件。
export QT_QPA_PLATFORM=xcb
PASS=0; FAIL=0
ok(){ echo "[OK] $1"; PASS=$((PASS+1)); }
bad(){ echo "[NG] $1"; FAIL=$((FAIL+1)); }
cleanup(){ pkill -x loongpen 2>/dev/null; pkill -x wpssim 2>/dev/null; pkill openbox 2>/dev/null; pkill Xvfb 2>/dev/null;
  # 侧边栏状态自本版起只在本次放映内有效（不写 QSettings）；这里仅清理旧版本残留配置，
  # 保证"展开"基线（按钮坐标依赖栏高）
  rm -rf "$HOME/.config/loongpen"; return 0; }
trap cleanup EXIT
cleanup; sleep 1

S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
D=/root/pagetrack
APLOG=/root/pt-app.log
BRIDGE=http://127.0.0.1:39674
rm -rf "$D"; mkdir -p "$D"
cp -r "$SRC/src" "$D/src"; cp "$SRC/CMakeLists.txt" "$D/"

which convert >/dev/null 2>&1 || apt-get install -y imagemagick >/dev/null 2>&1

# ---------------------------------------------------------------------------
# 编译：被测程序（调试日志版）+ 全屏放映模拟窗口（WM_CLASS 含 wps）
# ---------------------------------------------------------------------------
cmake -S "$D" -B "$D/b" -DCMAKE_BUILD_TYPE=Release -DLOONGPEN_ENABLE_DEBUG_LOG=ON >/dev/null 2>&1 \
  && cmake --build "$D/b" -j"$(nproc)" >/dev/null 2>&1 \
  && ok "loongpen 调试版编译" || { bad "loongpen 调试版编译"; exit 1; }

mkdir -p "$D/wps"
cat > "$D/wps/wpssim.cpp" <<'EOF'
#include <QApplication>
#include <QWidget>
int main(int argc, char** argv){
    QApplication a(argc, argv);
    QWidget w; w.setWindowFlag(Qt::FramelessWindowHint);
    w.showFullScreen(); w.setWindowTitle("wps-office-wr");
    return a.exec();
}
EOF
cat > "$D/wps/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.16)
project(wpssim LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_executable(wpssim-bin wpssim.cpp)
target_link_libraries(wpssim-bin Qt6::Widgets)
EOF
cmake -S "$D/wps" -B "$D/wps-b" >/dev/null 2>&1 && cmake --build "$D/wps-b" >/dev/null 2>&1 \
  && cp "$D/wps-b/wpssim-bin" "$D/wpssim" \
  && ok "放映模拟窗口编译" || { bad "放映模拟窗口编译"; exit 1; }

# ---------------------------------------------------------------------------
# 工具
# ---------------------------------------------------------------------------
# 向 WpsBridge 推一条事件（等价于 WPS 加载项 main.js 的 post）
post(){ curl -s -m 2 -X POST -H 'Content-Type: text/plain' \
        -d "$1" "$BRIDGE/event" >/dev/null 2>&1; }
# 放映判定只认加载项桥（src/wps/WpsMonitorImpl.h）：放映中超过 10s 无事件即判
# 退场。以下函数模拟加载项的放映上报与 1s 心跳。
hb_start(){ ( while :; do post '{"ev":"heartbeat","show":1}'; sleep 1; done ) & HB=$!; }
hb_stop(){ if [ -n "${HB:-}" ]; then kill "$HB" 2>/dev/null; HB=""; fi; }
addon_begin(){ post '{"ev":"begin","show":1}'; hb_start; }
addon_end(){ hb_stop; post '{"ev":"end","show":0}'; }
# 日志自 MARK 行起的匹配计数
mark(){ MARK=$(( $(wc -l < "$APLOG") + 1 )); }
cnt(){ tail -n +"$MARK" "$APLOG" 2>/dev/null | grep -ac "$1"; }
cntall(){ grep -ac "$1" "$APLOG" 2>/dev/null; }
# 笔迹红像素均值（裁剪画面中部区域）
redness(){ convert "$1" -crop 460x240+380+280 +repage -format "%[fx:mean.r*255]" info: 2>/dev/null; }
gt(){ awk -v a="$1" -v b="$2" 'BEGIN{exit !(a > b)}'; }

# 侧边栏按钮物理坐标（栏高 326 逻辑居中，按钮间距 54，首按钮偏移 4+24；DPR=1）
BTN_X=26   # 左侧栏按钮中心 x（栏宽 52 的一半，DPR=1）
btn_y(){ awk -v i="$1" 'BEGIN{ clientH=800; top=(clientH-326)/2; printf "%d", int(top+4+i*54+24) }'; }
PREV_Y=$(btn_y 0); NEXT_Y=$(btn_y 1); PEN_Y=$(btn_y 2)
click_sidebar(){ xdotool mousemove "$BTN_X" "$1" click 1 >/dev/null 2>&1; }

# ---------------------------------------------------------------------------
# 起环境
# ---------------------------------------------------------------------------
cleanup; sleep 1
Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 & sleep 1
openbox >/dev/null 2>&1 & sleep 1

: > "$APLOG"
"$D/b/src/loongpen" >>"$APLOG" 2>&1 & LP=$!
sleep 3
"$D/wpssim" >>"$APLOG" 2>&1 & WP=$!
addon_begin
sleep 4

grep -aq "state -> FullscreenPlaying" "$APLOG" && ok "进入全屏放映被检测" || { bad "进入全屏放映被检测"; exit 1; }
grep -aq "UI 布局完成" "$APLOG" && ok "侧边栏/叠加层就绪" || bad "侧边栏/叠加层就绪"

echo ""
echo "########## S1 点翻页但未确认（不误切页）##########"
# 本用例加载项持续心跳（放映态判定需要），桥属于"有权威来源"：
# 点按钮只发指令并等待确认，绝不自行切页。
mark
click_sidebar "$NEXT_Y"
sleep 2
R1=$(cnt "翻页指令已发出")
R2=$(cnt "切换到页")
[ "$R1" -ge 1 ] && ok "S1 翻页指令已发出并等待权威确认（命中 $R1 行）" \
    || bad "S1 未记录翻页指令"
[ "$R2" -eq 0 ] && ok "S1 未确认真实翻页时批注页保持不变（0 次切页）" \
    || bad "S1 未确认翻页却切了页（$R2 次）—— 旧缺陷复现"

echo ""
echo "########## S2 加载项桥连通 ##########"
mark
curl -s -m 2 "$BRIDGE/ping" >/dev/null 2>&1
sleep 2
grep -aq "WPS 加载项桥已连通" "$APLOG" && ok "S2 桥连通被识别（GET /ping）" \
    || bad "S2 桥连通未识别"

echo ""
echo "########## S3 真实翻页（非按钮触发，对应红外遥控/穿透点击）##########"
mark
post '{"ev":"page","page":1,"playing":true}'
sleep 1
post '{"ev":"slideNext","page":2}'
sleep 1
cnt "确认真实翻页 → 2（来源 wps-addon）" | grep -q '^[1-9]' \
  && ok "S3 桥上报真实翻页被确认为第 2 页" || bad "S3 真实翻页未被确认"
P2=$(cnt "切换到页 2")
[ "$P2" -ge 1 ] && ok "S3 批注页跟随到第 2 页（★问题2 修复）" \
    || bad "S3 批注页未跟随（★问题2 未修复）"

echo ""
echo "########## S4 页内动画步进不得切页 ##########"
mark
for i in 1 2 3 4 5 6 7; do
  post "{\"ev\":\"buildNext\",\"page\":2,\"playing\":true,\"click\":$i}"
  post '{"ev":"heartbeat","page":2,"playing":true}'
  sleep 0.3
done
sleep 1
B=$(cnt "页内动画步进")
C=$(cnt "切换到页")
[ "$B" -ge 1 ] && ok "S4 页内动画被识别为步进（命中 $B 行）" || bad "S4 页内动画未被识别"
[ "$C" -eq 0 ] && ok "S4 7 次动画步进期间批注页零变更" \
    || bad "S4 动画步进导致切页 $C 次"

echo ""
echo "########## S5 点'下一页'但未真翻页（★问题1 主场景）##########"
mark
click_sidebar "$NEXT_Y"
sleep 1
post '{"ev":"heartbeat","page":2,"playing":true}'   # 页码未变 = WPS 只播了动画
sleep 2
W=$(cnt "翻页指令已发出")
C=$(cnt "切换到页")
[ "$W" -ge 1 ] && ok "S5 翻页指令已发出并等待权威确认（命中 $W 行）" || bad "S5 未记录翻页指令"
[ "$C" -eq 0 ] && ok "S5 未真翻页时批注页保持不变（0 次切页）★问题1 修复" \
    || bad "S5 未真翻页却切页 $C 次 ★问题1 复现"

echo ""
echo "########## S6 批注与物理页绑定（画→翻走→翻回）##########"
click_sidebar "$PEN_Y"      # 进入批注
sleep 1
xdotool mousemove 400 300 mousedown 1 >/dev/null 2>&1
for i in 1 2 3 4 5 6 7 8 9 10; do
  xdotool mousemove $((400 + i * 40)) $((300 + i * 20)) >/dev/null 2>&1
  sleep 0.05
done
xdotool mouseup 1 >/dev/null 2>&1
sleep 1.5
convert x:root /root/pt-draw.png 2>/dev/null
R_DRAW=$(redness /root/pt-draw.png)
gt "$R_DRAW" 0.5 && ok "S6 第 2 页批注写入并可见（红像素均值 $R_DRAW）" \
    || bad "S6 批注不可见（红像素均值 $R_DRAW）"

post '{"ev":"slideNext","page":3}'      # 翻到第 3 页（空页）
sleep 2
convert x:root /root/pt-p3.png 2>/dev/null
R_P3=$(redness /root/pt-p3.png)
! gt "$R_P3" 0.5 && ok "S6 翻到第 3 页后画面无第 2 页笔迹（均值 $R_P3）" \
    || bad "S6 第 3 页残留第 2 页笔迹（均值 $R_P3）★问题2 复现"

post '{"ev":"page","page":2}'           # 翻回第 2 页
sleep 2
convert x:root /root/pt-back.png 2>/dev/null
R_BACK=$(redness /root/pt-back.png)
gt "$R_BACK" 0.5 && ok "S6 翻回第 2 页笔迹重现（均值 $R_BACK）" \
    || bad "S6 翻回后笔迹丢失（均值 $R_BACK）"

echo ""
echo "########## S7 退出放映清空 + 重入无残留 ##########"
mark
addon_end
kill $WP 2>/dev/null; sleep 3
cnt "FullscreenPlaying -> Idle" | grep -q '^[1-9]' \
  && ok "S7 退出放映被检测" || bad "S7 退出放映未检测"
"$D/wpssim" >>"$APLOG" 2>&1 & WP=$!
addon_begin
sleep 4
grep -aq "state -> FullscreenPlaying" "$APLOG" && ok "S7 重入放映被检测" || bad "S7 重入放映未检测"
convert x:root /root/pt-reenter.png 2>/dev/null
R_RE=$(redness /root/pt-reenter.png)
! gt "$R_RE" 0.5 && ok "S7 重入放映无残留笔迹（均值 $R_RE）" \
    || bad "S7 重入放映残留笔迹（均值 $R_RE）"

echo ""
echo "########## S10 总页数（官方 Slides.Count）：读取 / 去抖 / 复位 ##########"
# 验证点：桥的 total 字段（= WPS 官方 ActivePresentation.Slides.Count）
# 必须被 loongpen 读取并同步；同值不重复发布；退出放映后复位为 0。
mark
post '{"ev":"heartbeat","page":1,"total":20,"show":1}'
sleep 1
T=$(cnt "放映总页数 → 20")
[ "$T" -ge 1 ] && ok "S10 总页数被读取并实时同步（命中 $T 行）" \
    || bad "S10 总页数未被读取（官方 Slides.Count 通道缺失）"
mark
post '{"ev":"heartbeat","page":1,"total":20,"show":1}'
sleep 1
TD=$(cnt "放映总页数 → 20")
[ "$TD" -eq 0 ] && ok "S10 同值总页数不重复发布（去抖生效）" \
    || bad "S10 总页数同值重复发布 $TD 次"
mark
addon_end
sleep 2
Z=$(cnt "放映总页数 → 0")
[ "$Z" -ge 1 ] && ok "S10 退出放映后总页数复位为 0（查询值与信号一致）" \
    || bad "S10 退出放映未复位总页数 —— 观察者缓存与查询值长期不一致"

echo ""
echo "########## S8 从第 N>1 页进入放映：会话起点不得回落页 0 ##########"
# 真实时序：WPS 的 SlideShowBegin 事件（带真实页码）总是先于本工具的全屏检测
# 到达（加载项 POST 在毫秒级，全屏轮询最长 500ms）。旧实现进入放映时无条件
# 复位为页 0，会把已确认的起始页改成 0 —— 用户随后立刻书写的笔迹落到页 0，
# 要等下一次心跳（≤1s）才纠正，表现为"刚写的笔迹消失"。
cleanup; sleep 1
Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 & sleep 1
openbox >/dev/null 2>&1 & sleep 1
: > "$APLOG"
"$D/b/src/loongpen" >>"$APLOG" 2>&1 & LP=$!
sleep 3                       # 只起本程序（不起放映模拟窗口）：进放映前保持 Idle
mark
post '{"ev":"begin","page":3,"show":1}'
# 真机加载项每秒发心跳（packaging/wps-addon/main.js HEARTBEAT_MS=1000）；
# 放映中超过 10s 无事件才会被判退场（WpsMonitorImpl::kAddonExitMs）。这里按
# 真机时序持续心跳，断言聚焦"进入放映瞬间不回落页 0"。
for _i in 1 2 3 4; do
    sleep 0.5
    post '{"ev":"heartbeat","page":3,"total":20,"show":1}'
done
A=$(cnt "确认真实翻页 → 3")
K=$(cnt "保留已确认的页 3")
Z=$(cnt "切换到页 0")
[ "$A" -ge 1 ] && ok "S8 桥先确认起始页为第 3 页" || bad "S8 桥页码未被确认"
[ "$K" -ge 1 ] && ok "S8 会话起点保留已确认页码（命中 $K 行）" \
    || bad "S8 进入放映时未保留已确认页码"
[ "$Z" -eq 0 ] && ok "S8 进入放映未回落页 0 ★起始页不丢失" \
    || bad "S8 进入放映回落页 0（$Z 次）—— 起始页被丢弃，旧缺陷复现"

echo ""
echo "########## S9 桥拒绝非回环 Host（页面伪造防护）##########"
mark
curl -s -m 2 -o /dev/null -X POST -H 'Content-Type: text/plain' \
     -H 'Host: evil.example.com' -d '{"ev":"begin","page":7,"show":1}' \
     "$BRIDGE/event" >/dev/null 2>&1
sleep 1
H=$(cnt "拒绝非回环 Host")
P=$(cnt "确认真实翻页 → 7")
[ "$H" -ge 1 ] && ok "S9 非回环 Host 被拒（命中 $H 行）" || bad "S9 非回环 Host 未被拒绝"
[ "$P" -eq 0 ] && ok "S9 被拒请求未产生任何页码效果（页面无法伪造事件）" \
    || bad "S9 被拒请求仍改动了页码"
# S9b：伪装成回环的域名 Host 必须同样被拒 —— 旧实现用 startsWith("127.") 判回环，
# 127.0.0.1.evil.com（可解析到 127.0.0.1 做 DNS rebinding）会被误判为回环而放行
mark
curl -s -m 2 -o /dev/null -X POST -H 'Content-Type: text/plain' \
     -H 'Host: 127.0.0.1.evil.com' -d '{"ev":"begin","page":8,"show":1}' \
     "$BRIDGE/event" >/dev/null 2>&1
sleep 1
H=$(cnt "拒绝非回环 Host")
P=$(cnt "确认真实翻页 → 8")
[ "$H" -ge 1 ] && ok "S9b 伪装回环域名 Host 被拒（命中 $H 行）" \
    || bad "S9b 127.0.0.1.evil.com 未被拒绝（前缀式回环判定被绕过）"
[ "$P" -eq 0 ] && ok "S9b 被拒请求未产生页码效果" || bad "S9b 被拒请求仍改动了页码"
# S9c：回环 IPv6 字面量 Host 必须放行 —— 旧实现按"最后一个 ':' 之前"截断，
# 把 "[::1]:39674" 截成 "[:"、把不带端口的 "::1" 截成 ":"，合法回环客户端被 403 误拒。
mark
curl -s -m 2 -o /dev/null -X POST -H 'Content-Type: text/plain' \
     -H 'Host: [::1]:39674' -d '{"ev":"begin","page":9,"show":1}' \
     "$BRIDGE/event" >/dev/null 2>&1
sleep 1
H=$(cnt "拒绝非回环 Host")
P=$(cnt "确认真实翻页 → 9")
[ "$P" -ge 1 ] && ok "S9c 回环 IPv6 Host [::1]:39674 被放行" \
    || bad "S9c 回环 IPv6 Host 被误拒（Host 端口解析截断回归）"
[ "$H" -eq 0 ] && ok "S9c 放行请求未记入拒绝日志" \
    || bad "S9c 回环 IPv6 Host 仍被拒绝（$H 行）"
# S9d：不带端口/方括号的 IPv6 回环字面量同样必须放行（多冒号不得当作端口分隔）
mark
curl -s -m 2 -o /dev/null -X POST -H 'Content-Type: text/plain' \
     -H 'Host: ::1' -d '{"ev":"begin","page":10,"show":1}' \
     "$BRIDGE/event" >/dev/null 2>&1
sleep 1
H=$(cnt "拒绝非回环 Host")
P=$(cnt "确认真实翻页 → 10")
[ "$P" -ge 1 ] && ok "S9d 回环 IPv6 Host ::1 被放行" \
    || bad "S9d 无端口 IPv6 回环 Host 被误拒"
[ "$H" -eq 0 ] && ok "S9d 放行请求未记入拒绝日志" || bad "S9d 回环 Host 仍被拒绝（$H 行）"
kill $LP 2>/dev/null

echo ""
echo "--- 关键日志摘录 ---"
grep -a "确认真实翻页\|页内动画步进\|无权威页码来源\|加载项桥\|切换到页" "$APLOG" | tail -12 | sed 's/^/  /'

echo ""
echo "RESULT: PASS=$PASS FAIL=$FAIL"
[ $FAIL -eq 0 ]
