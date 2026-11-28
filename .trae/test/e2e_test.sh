#!/bin/bash
# ============================================================================
# e2e_test.sh —— loongpen 端到端功能测试（Xvfb + xdotool 模拟 WPS 放映与鼠标输入）
# 用途：审查阶段复现问题；修复后作为回归测试。
# 运行：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/e2e_test.sh
# 注意：所有等待均以日志事件为准（waitfor），不使用固定 sleep，避免竞态误报。
#       侧边栏按钮坐标一律由实测栏几何推算（不写死），栏高变化/DPI 变化均自适应。
# ============================================================================
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
LOGD="$S/logs"
BUILD="$HOME/lp-build"
APP="$BUILD/src/loongpen"
LOG="$LOGD/e2e.log"
mkdir -p "$LOGD"

now() { date +%H:%M:%S.%3N; }

# 构建（缓存于 Linux 侧家目录，避免 /tmp 随 WSL 关停被清）
# 只要 src/ 或 CMakeLists 中有文件比二进制新就增量重建（查找范围过窄会漏改）
if [ ! -x "$APP" ] || [ -n "$(find "$SRC/src" "$SRC/CMakeLists.txt" -newer "$APP" -print -quit 2>/dev/null)" ]; then
    cmake -S "$SRC" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release \
        -DLOONGPEN_ENABLE_DEBUG_LOG=ON > "$LOGD/cfg.log" 2>&1 || { echo "CFG FAIL"; tail -20 "$LOGD/cfg.log"; exit 1; }
    cmake --build "$BUILD" -j4 > "$LOGD/build.log" 2>&1 || { echo "BUILD FAIL"; grep -aE "error:" "$LOGD/build.log" | head -20; exit 1; }
fi

export DISPLAY=:99
export QT_QPA_PLATFORM=xcb

cleanup() {
    [ -n "${HB:-}" ] && kill "$HB" 2>/dev/null
    pkill -x xterm 2>/dev/null
    pkill -x loongpen 2>/dev/null
    pkill -f "Xvfb :99" 2>/dev/null
}
cleanup; sleep 0.5
rm -f "/run/user/$(id -u)/loongpen.lock" "$HOME/.local/share/loongpen/loongpen.lock" 2>/dev/null
# 侧边栏状态不再持久化：清掉历史版本可能残留的配置，保证"展开"基线
rm -rf "$HOME/.config/loongpen"

Xvfb :99 -screen 0 1280x720x24 >/dev/null 2>&1 &
sleep 1.5
: > "$LOG"
"$APP" > "$LOG" 2>&1 &
APP_PID=$!

PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS+1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL+1)); }
chk() { # chk 描述 正则
    if grep -qE "$2" "$LOG"; then pass "$1"; else fail "$1"; fi
}
mark() { MARK=$(( $(wc -l < "$LOG") + 1 )); }
waitfor() { # waitfor 正则 超时秒 -> 0 命中 / 1 超时
    local t=$2 i=0
    while [ "$i" -lt $(( t * 20 )) ]; do
        if grep -qE "$1" "$LOG"; then return 0; fi
        sleep 0.05; i=$((i+1))
    done
    return 1
}
waitf() { # waitf 正则 超时秒 -> 等待 mark() 之后的【新增】日志命中
    local t=$2 i=0
    while [ "$i" -lt $(( t * 20 )) ]; do
        if tail -n +"${MARK:-1}" "$LOG" | grep -qE "$1"; then return 0; fi
        sleep 0.05; i=$((i+1))
    done
    return 1
}
asrt() { # asrt 描述 正则 超时秒：等待新增日志命中
    if waitf "$2" "$3"; then pass "$1"; else fail "$1"; fi
}
click() { xdotool mousemove "$1" "$2" click 1; sleep 0.4; }
# 向 loongpen 的 WpsBridge 推事件（等价于 WPS 加载项在真机上的真实上报，
# 协议见 src/wps/WpsBridge.h）。翻页判定改为"权威来源确认"后，侧边栏按钮
# 只负责发指令，必须由本函数模拟 WPS 的应答才算一次真实翻页。
bridge_post(){ curl -s -m 2 -X POST -H 'Content-Type: text/plain' -d "$1" \
               http://127.0.0.1:39674/event >/dev/null 2>&1; }
# 放映判定只认加载项桥（src/wps/WpsMonitorImpl.h）：真机加载项每 1s 一条心跳，
# 放映中超过 10s 无事件即判退场。长用例期间必须持续心跳，否则 UI 会被超时销毁。
hb_start(){ ( while :; do bridge_post '{"ev":"heartbeat","show":1}'; sleep 1; done ) & HB=$!; }
hb_stop(){ if [ -n "${HB:-}" ]; then kill "$HB" 2>/dev/null; HB=""; fi; }
addon_begin(){ bridge_post '{"ev":"begin","show":1}'; hb_start; }
addon_end(){ hb_stop; bridge_post '{"ev":"end","show":0}'; }
drag() { # drag x1 y1 x2 y2 [按钮=1]
    xdotool mousemove "$1" "$2" mousedown "${5:-1}"
    sleep 0.15
    xdotool mousemove --sync "$3" "$4"
    sleep 0.15
    xdotool mouseup "${5:-1}"
    sleep 0.4
}
tree() { xwininfo -root -tree 2>/dev/null | grep -E '"[^"]*": \("loongpen"' ; }
# 当前【可见】的 loongpen 顶层窗口数。
# 注意：xwininfo -root -tree 会把已隐藏（IsUnMapped）的窗口也列出来，
# 不能直接用它计数；必须逐窗口查 Map State 才能反映真实显隐（面板收起=不计）。
visible_count() {
    local n=0 id
    for id in $(xdotool search --class loongpen 2>/dev/null); do
        case "$(xwininfo -id "$id" 2>/dev/null | awk -F': *' '/Map State/{print $2}')" in
            IsViewable*) n=$((n + 1));;
        esac
    done
    echo "$n"
}
# ---------------------------------------------------------------------------
# 侧边栏几何：按实测窗口位置推算按钮/箭头/面板坐标，避免写死（栏高 326、DPI 变化自适应）
#   侧边栏为 52 宽的顶层窗口；x 最小者为左栏，最大者为右栏
#   按钮序号 0上一页 1下一页 2批注 3橡皮 4退出 5收起/展开
# ---------------------------------------------------------------------------
bar_lines() {   # 输出全部 52 宽窗口 "x y w h"（按 x 升序）
    local id g
    for id in $(xdotool search --class loongpen 2>/dev/null); do
        g=$(xwininfo -id "$id" 2>/dev/null | awk '
            /Width:/{w=$2} /Height:/{h=$2}
            /Absolute upper-left X:/{x=$NF} /Absolute upper-left Y:/{y=$NF}
            END{ if (w==52) print x, y, w, h }')
        [ -n "$g" ] && echo "$g"
    done | sort -n -k1
}
lbar() { bar_lines | head -1; }   # 左栏 x y w h
rbar() { bar_lines | tail -1; }   # 右栏 x y w h
# 展开态按钮中心：上边距 4 + 序号×间距 54 + 半按钮 24
btn_xy() {   # $1=侧边栏几何行  $2=按钮序号
    local x y w h
    read -r x y w h <<<"$1"
    echo "$((x + w / 2)) $((y + 4 + $2 * 54 + 24))"
}
# 凸出标签中心：栏外沿内侧压入 2px + 标签半宽 10（标签 20×48，垂直与按钮居中对齐）
arrow_xy_left()  { local x y w h; read -r x y w h <<<"$(lbar)"; echo "$((x + w + 9)) $((y + 4 + $1 * 54 + 24))"; }
arrow_xy_right() { local x y w h; read -r x y w h <<<"$(rbar)"; echo "$((x - 8)) $((y + 4 + $1 * 54 + 24))"; }
# 面板（按宽度定位，取最左者）：橡皮 180 宽，【清页】在面板底部（下边距 10 + 半按钮 24）
panel_line() {   # $1=面板宽度
    local id g
    for id in $(xdotool search --class loongpen 2>/dev/null); do
        g=$(xwininfo -id "$id" 2>/dev/null | awk -v W="$1" '
            /Width:/{w=$2} /Height:/{h=$2}
            /Absolute upper-left X:/{x=$NF} /Absolute upper-left Y:/{y=$NF}
            END{ if (w==W) print x, y, w, h }')
        [ -n "$g" ] && echo "$g"
    done | sort -n -k1 | head -1
}
erase_clear_xy() { local x y w h; read -r x y w h <<<"$(panel_line 180)"; echo "$((x + w / 2)) $((y + h - 34))"; }
# 收起态单按钮中心（栏高 56：上边距 4 + 半按钮 24）
collapsed_toggle_xy() { local x y w h; read -r x y w h <<<"$(lbar)"; echo "$((x + w / 2)) $((y + 28))"; }

echo "=== T1 启动与全屏识别 ==="
if waitfor "AppController 已启动" 10; then pass "启动完成"; else fail "启动超时"; fi
kill -0 $APP_PID 2>/dev/null && pass "进程存活" || fail "崩溃"

# 模拟 WPS 放映窗口（仅为叠加层提供客户区几何）＋ 模拟加载项上报 begin
echo "[$(now)] 启动模拟 WPS 放映窗口"
xterm -class wps -geometry 216x57+0+0 -e "sleep 600" >/dev/null 2>&1 &
addon_begin

asrt "识别全屏放映" "state -> FullscreenPlaying" 15
asrt "UI 布局完成" "UI 布局完成 client=" 10
chk "None 模式输入区=双侧边栏" "交互矩形=2"
sleep 0.5   # 等叠加层完成 map，避免首个点击落在未映射窗口上
# 展开基线：双侧栏高应贴合 6 按钮内容（48×6 + 6×5 + 4×2 = 326）
LBAR_H=$(echo "$(lbar)" | awk '{print $4}')
RBAR_H=$(echo "$(rbar)" | awk '{print $4}')
[ "$LBAR_H" -eq 326 ] && [ "$RBAR_H" -eq 326 ] \
    && pass "展开基线：双侧栏高 326（L=$LBAR_H R=$RBAR_H）" \
    || fail "展开基线栏高异常（L=$LBAR_H R=$RBAR_H，期望 326）"

echo "=== T2 左栏【批注】激活软笔 ==="
mark; click $(btn_xy "$(lbar)" 2)
asrt "左侧栏激活批注" "侧边栏激活工具 btnId=2" 5
asrt "全局模式=Pen" "批注模式=1" 5
asrt "Pen 模式收整客户区输入" "交互矩形=1" 5

echo "=== T3 画布书写（水平线 y=300） ==="
mark; drag 500 300 900 300 1
asrt "笔迹开始（pen）" "开始笔迹 id=-1 page=0 role=pen" 5
asrt "笔迹结束" "结束笔迹 id=-1" 5
# 回归断言（脏矩形退化缺陷）：书写脏区必须覆盖整段笔迹；退化为末点小方块时宽度仅个位数
asrt "书写脏区覆盖整段（宽≥100px）" "AddSegment 页=0 点数=[0-9]+ 脏区=[0-9]+,[0-9]+ [0-9]{3,}x[0-9]+" 5
# 回归断言（rawPrev2 未初始化缺陷）：末段脏区须为水平窄带；用 (0,0) 当控制点
# 会把笔迹拉向左上角，脏区高度变为三位数
asrt "末段脏区为水平窄带（高≤99px）" "AddSegment 页=0 点数=[0-9]+ 脏区=[0-9]+,[0-9]+ [0-9]+x[0-9]{1,2}$" 5

echo "=== T4 右键擦除：竖向划过笔迹（真实相交） ==="
mark; drag 700 250 700 360 3
asrt "橡皮路径已提交并生效" "page=0 原=1 保留=[0-9]+ 变更=1" 5
grep -E "ERASER" "$LOG" | tail -2 | sed 's/^/  /'

echo "=== T5 翻页：权威确认 + 页隔离与翻回重建 ==="
# 翻页判定已改为"权威来源确认"（src/wps/PageTracker.h）：侧边栏按钮只发指令，
# 必须由 WPS 侧（真机为加载项，此处用 curl 模拟）上报真实页码才算翻页。
# 本用例中加载项持续发送心跳（放映态判定需要它），因此桥已被视为在线、
# 属于"有权威来源"：点按钮后只应记录翻页指令并等待确认，不得自行切页。
mark; click $(btn_xy "$(lbar)" 1)          # 侧边栏【下一页】
asrt "翻页指令已发出，等待权威确认（不自行切页）" "翻页指令已发出" 5
bridge_post '{"ev":"slideNext","page":1}'   # 桥：WPS 确认已翻到第 1 页
asrt "确认真实翻页 → 1" "确认真实翻页 → 1" 5
asrt "页缓存切到 1（空页）" "PageSwitch → 1 .重建 0 笔." 5
mark; click $(btn_xy "$(lbar)" 0)          # 侧边栏【上一页】
bridge_post '{"ev":"page","page":0}'        # 桥：WPS 确认已翻回第 0 页
asrt "翻回页 0（笔迹保留，擦除后子段数）" "PageSwitch → 0 .重建 [0-9]+ 笔." 5
grep -E "PageSwitch|确认真实翻页" "$LOG" | tail -4 | sed 's/^/  /'

echo "=== T6 橡皮面板与【清页】 ==="
mark; click $(btn_xy "$(lbar)" 3)
asrt "左栏激活橡皮" "侧边栏激活工具 btnId=3" 5
asrt "全局模式=Eraser" "批注模式=2" 5
mark; click $(arrow_xy_left 3)             # 凸出标签中心（20×48，与橡皮按钮居中对齐）
sleep 0.6
echo "  --- 左栏浮出组件几何 ---"; tree | sed 's/^/  /'
mark; click $(erase_clear_xy)              # 橡皮面板【清页】
asrt "清页已执行" "清页 0" 5
asrt "清页后自动切回批注选中态" "批注模式=1" 5
sleep 0.6
N=$(visible_count)
[ "$N" -eq 5 ] && pass "清页后自动收起橡皮二级菜单（可见窗口=$N 期望5：双箭头保留）" \
    || fail "清页后二级菜单未收起（可见窗口=$N 期望5）"
mark; click $(btn_xy "$(lbar)" 1)          # 下一页
bridge_post '{"ev":"slideNext","page":1}'
asrt "跳转到空页 1" "PageSwitch → 1 .重建 0 笔." 5
mark; click $(btn_xy "$(lbar)" 0)          # 上一页
bridge_post '{"ev":"page","page":0}'
asrt "清页后页 0 无笔迹残留" "PageSwitch → 0 .重建 0 笔." 5
# 清页已自动切回【批注】：输入应立即按 Pen 接管，可直接落笔（无需再点按钮）
mark; drag 400 420 640 420 1
asrt "清页后直接书写生效（已自动切到批注模式）" "开始笔迹 id=-1 page=0 role=pen" 5

echo "=== T7 双侧边栏状态同步（任一侧触发，两侧同时切换/显隐） ==="
# 可见窗口数基线：叠加层 1 + 双侧边栏 2 = 3；每侧激活工具 +1 个箭头；面板展开 +1 个/侧。
# 因此 无工具=3、弹箭头=5、展开面板=7（两侧同步时计数成对出现；单向切换会破坏该值）。
# T6 清页后已自动切回【批注】且面板收起；先点【橡皮】建立"切换"基线
# （直接再点【批注】会按 toggle 语义取消选中）。
mark; click $(btn_xy "$(lbar)" 3)          # 左栏【橡皮】：T7 切换基线（面板关闭、箭头保留=5）
asrt "左侧栏激活橡皮（T7 基线）" "侧边栏激活工具 btnId=3" 5
mark; click $(btn_xy "$(lbar)" 2)          # 左栏【批注】：切到批注并收面板（两侧应同步）
asrt "左侧栏激活批注" "侧边栏激活工具 btnId=2" 5
sleep 0.6
N=$(visible_count)
[ "$N" -eq 5 ] && pass "左栏触发批注 → 两侧同时弹箭头并同收面板（可见窗口=$N 期望5）" \
    || fail "左栏触发后两侧不同步（可见窗口=$N 期望5）"
mark; click $(arrow_xy_left 2)             # 左箭头：两侧应同时展开软笔面板
sleep 0.6
N=$(visible_count)
[ "$N" -eq 7 ] && pass "左栏点箭头 → 两侧面板同步展开（可见窗口=$N 期望7）" \
    || fail "左栏点箭头后两侧不同步（可见窗口=$N 期望7）"
echo "  --- 双侧浮出组件几何 ---"; tree | sed 's/^/  /'

# 反向：从右栏触发切换，左栏必须同步（消除"单向切换"错位）
mark; click $(btn_xy "$(rbar)" 3)          # 右栏【橡皮】：两侧应同步切橡皮并收面板
asrt "右侧栏激活橡皮" "侧边栏激活工具 btnId=3" 5
sleep 0.6
N=$(visible_count)
[ "$N" -eq 5 ] && pass "右栏触发橡皮 → 两侧同步切橡皮并收面板（可见窗口=$N 期望5）" \
    || fail "右栏触发后两侧不同步（可见窗口=$N 期望5）"
mark; click $(arrow_xy_right 3)            # 右箭头：两侧同时展开橡皮面板
sleep 0.6
N=$(visible_count)
[ "$N" -eq 7 ] && pass "右栏点箭头 → 两侧面板同步展开（可见窗口=$N 期望7）" \
    || fail "右栏点箭头后两侧不同步（可见窗口=$N 期望7）"
echo "  --- 右栏浮出组件几何 ---"; tree | sed 's/^/  /'

echo "=== T7b 收起/展开（双侧联动 + 栏高收缩 + 内容栏同步 + 不持久化） ==="
# 基线：当前为橡皮已激活、两侧面板展开（可见窗口=7）
mark; click $(btn_xy "$(lbar)" 5)          # 左栏【收起】
asrt "收起生效" "侧栏状态：收起" 5
sleep 0.8
LBAR_H=$(echo "$(lbar)" | awk '{print $4}'); RBAR_H=$(echo "$(rbar)" | awk '{print $4}')
[ "$LBAR_H" -eq 56 ] && [ "$RBAR_H" -eq 56 ] \
    && pass "收起后两侧栏高同步收缩为 56（L=$LBAR_H R=$RBAR_H）" \
    || fail "收起后栏高未同步收缩（L=$LBAR_H R=$RBAR_H，期望 56）"
N=$(visible_count)
[ "$N" -eq 3 ] && pass "收起后内容栏（箭头/面板）两侧同步隐藏（可见窗口=$N 期望3）" \
    || fail "收起后内容栏未同步隐藏（可见窗口=$N 期望3）"
! grep -qa "collapsed" "$HOME/.config/loongpen/loongpen.conf" 2>/dev/null \
    && pass "收起态未写入本地存储（无 collapsed 键）" \
    || fail "收起态被写入本地存储（状态不应跨放映保存）"
echo "  --- 收起态几何 ---"; tree | sed 's/^/  /'

# 收起态拖动「展开」按钮：整栏应上下移动，且不得误触发展开
LY0=$(echo "$(lbar)" | awk '{print $2}')
read -r TX TY <<<"$(collapsed_toggle_xy)"
drag "$TX" "$TY" "$TX" "$((TY - 40))"
sleep 0.5
LY1=$(echo "$(lbar)" | awk '{print $2}'); RY1=$(echo "$(rbar)" | awk '{print $2}')
[ "$LY1" -eq "$((LY0 - 40))" ] \
    && pass "拖动「展开」按钮：整栏上移 40px（L=$LY0→$LY1）" \
    || fail "拖动「展开」按钮无效（L=$LY0→$LY1，期望 $((LY0 - 40))）"
[ "$RY1" -eq "$LY1" ] \
    && pass "拖动后右侧边栏同步到同一高度（R=$RY1）" \
    || fail "拖动后左右不同步（L=$LY1 R=$RY1）"
[ "$(visible_count)" -eq 3 ] \
    && pass "拖动未误触发展开（仍为收起态，可见窗口=3）" \
    || fail "拖动误触发了展开（可见窗口=$(visible_count) 期望3）"
echo "  --- 拖动后几何 ---"; tree | sed 's/^/  /'

mark; click $(collapsed_toggle_xy)         # 收起态唯一按钮【展开】
asrt "展开生效" "侧栏状态：展开" 5
sleep 0.8
LBAR_H=$(echo "$(lbar)" | awk '{print $4}'); RBAR_H=$(echo "$(rbar)" | awk '{print $4}')
[ "$LBAR_H" -eq 326 ] && [ "$RBAR_H" -eq 326 ] \
    && pass "展开后两侧栏高同步复原为 326（L=$LBAR_H R=$RBAR_H）" \
    || fail "展开后栏高未同步复原（L=$LBAR_H R=$RBAR_H，期望 326）"
N=$(visible_count)
[ "$N" -eq 7 ] && pass "展开后内容栏（箭头/面板）两侧同步恢复（可见窗口=$N 期望7）" \
    || fail "展开后内容栏未同步恢复（可见窗口=$N 期望7）"
! grep -qa "collapsed" "$HOME/.config/loongpen/loongpen.conf" 2>/dev/null \
    && pass "展开态同样不写本地存储（无 collapsed 键）" \
    || fail "展开态被写入本地存储（状态不应跨放映保存）"

# 展开态拖动后收起：栏中心必须保持同一视觉锚点。
# 若位置按"顶边比例"存储，收起时栏高从 326 变 56，整条栏会明显跳位；
# 按"中心比例"存储则中心不动（本用例专门防该回归）。
read -r BX BY <<<"$(btn_xy "$(lbar)" 2)"      # 按住【批注】按钮拖动整栏
drag "$BX" "$BY" "$BX" "$((BY - 60))"
sleep 0.6
L1_Y=$(echo "$(lbar)" | awk '{print $2}'); L1_H=$(echo "$(lbar)" | awk '{print $4}')
C1=$((L1_Y + L1_H / 2))
mark; click $(btn_xy "$(lbar)" 5)             # 收起
sleep 0.8
L2_Y=$(echo "$(lbar)" | awk '{print $2}'); L2_H=$(echo "$(lbar)" | awk '{print $4}')
C2=$((L2_Y + L2_H / 2))
D=$((C2 - C1)); [ "$D" -lt 0 ] && D=$((0 - D))
[ "$D" -le 1 ] && pass "收起后栏中心保持同一锚点（中心 $C1→$C2）" \
    || fail "收起后栏中心跳位 $D px（$C1→$C2，位置应按中心比例保存）"
mark; click $(collapsed_toggle_xy)            # 复原为展开，保持后续用例基线
sleep 0.8

echo "=== T8 退出全屏清理与重入 ==="
mark; addon_end; pkill -x xterm
asrt "退出全屏并清空" "退出全屏放映，销毁 UI 并清空笔迹" 10
kill -0 $APP_PID 2>/dev/null && pass "进程驻留存活" || fail "进程崩溃"
sleep 0.5
W=$(tree | wc -l)
[ "$W" -eq 0 ] && pass "退出后残留 loongpen 窗口=0" || fail "退出后残留窗口 $W 个（应为 0）"
mark
xterm -class wps -geometry 216x57+0+0 -e "sleep 600" >/dev/null 2>&1 &
addon_begin
asrt "重入后重建 UI" "进入全屏放映，创建 UI" 15
N=$(grep -c "state -> FullscreenPlaying" "$LOG")
[ "$N" -ge 2 ] && pass "重入放映（次数=$N）" || fail "重入放映（次数=$N）"
kill -0 $APP_PID 2>/dev/null && pass "重入后进程存活" || fail "重入后崩溃"

cleanup
echo "=== 结果：PASS=$PASS FAIL=$FAIL ==="
echo "=== 日志尾部 ==="
tail -12 "$LOG"
