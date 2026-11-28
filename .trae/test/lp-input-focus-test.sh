#!/usr/bin/env bash
# lp-input-focus-test.sh —— 翻页后输入/焦点状态回归
#
# 现场症状：点侧边栏【上一页/下一页/退出】后，本工具按钮与 WPS 自带按钮一起失效，
# 直到用 WPS 自己的方式（键盘换页 / 点击画面）再走一次动画才恢复。
# 排查假设：翻页走 XTEST 兜底时会临时改 X 输入焦点再恢复，命令执行瞬间制造
#   FocusOut/FocusIn + 激活态抖动；若 WPS 动画进行中被去激活，会停在"动画未完成"
#   状态（命令置灰、点击被忽略）。
#
# 本脚本测的是**兜底路径**（XTEST）：现行实现首选加载项命令通道。本脚本的
#   伪加载项只发心跳、从不请求 GET /cmd，桥据此判定为"旧版加载项"，翻页/退出
#   直接走兜底（无额外等待）。命令通道本身由 lp-cmd-channel-test.sh 覆盖。
#
# 本脚本用伪 WPS 全屏窗口（WM_CLASS 含 wps）+ openbox 复现两条路径：
#   阶段 A：WPS 已聚焦时翻页 —— 不得出现任何焦点/激活抖动；
#   阶段 B：焦点在其它窗口时翻页 —— 焦点须交给放映窗口并保持（不恢复）；
#   阶段 D：焦点在 WPS 同进程的另一个顶层窗口 —— 按键仍须送到放映窗口本身；
#   阶段 C：翻页后 WPS 工具栏按钮/画面点击是否仍可达。
# 用法: wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-input-focus-test.sh
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
DST=/root/lp-focus-test
BUILD_LOG=/root/lp-focus-build.log
APLOG=/root/lp-focus-app.log
SIMLOG=/root/lp-focus-sim.log
PASS=0; FAIL=0
ok(){ echo "[OK] $1"; PASS=$((PASS+1)); }
bad(){ echo "[NG] $1"; FAIL=$((FAIL+1)); }
cleanup(){
  [ -n "${HB:-}" ] && kill "$HB" 2>/dev/null
  pkill -x loongpen 2>/dev/null; pkill -x wpssim2 2>/dev/null
  pkill -x otherwin 2>/dev/null; pkill openbox 2>/dev/null
  pkill Xvfb 2>/dev/null; rm -rf "$HOME/.config/loongpen"; return 0
}
trap cleanup EXIT
cleanup

# 放映判定只认加载项桥（src/wps/WpsMonitorImpl.h）：放映中超过 10s 无事件即判
# 退场，故测试期间按真机时序（1s 心跳）持续上报。
bridge_post(){ curl -s -m 2 -X POST -H 'Content-Type: text/plain' -d "$1" \
               http://127.0.0.1:39674/event >/dev/null 2>&1; }
hb_start(){ ( while :; do bridge_post '{"ev":"heartbeat","show":1}'; sleep 1; done ) & HB=$!; }

echo "=== 1. 编译 loongpen（DebugLog）==="
rm -rf "$DST"; mkdir -p "$DST"
cp -r "$SRC/src" "$DST/src"; cp "$SRC/CMakeLists.txt" "$DST/"
cmake -S "$DST" -B "$DST/b" -DCMAKE_BUILD_TYPE=Release -DLOONGPEN_ENABLE_DEBUG_LOG=ON \
  >>"$BUILD_LOG" 2>&1 && cmake --build "$DST/b" -j"$(nproc)" >>"$BUILD_LOG" 2>&1 \
  && ok "loongpen 编译" || { bad "loongpen 编译"; tail -30 "$BUILD_LOG"; exit 1; }
APP=$(find "$DST/b" -name loongpen -type f | head -1)

echo "=== 2. 编译伪 WPS 窗口 wpssim2（放映窗 + 其它焦点窗口 + 事件日志）==="
mkdir -p "$DST/sim"
cat > "$DST/sim/main.cpp" <<'EOF'
#include <QApplication>
#include <QDateTime>
#include <QFile>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QTextStream>
#include <QWidget>

static QFile* g_log = nullptr;
static void L(const QString& who, const QString& s)
{
    if (!g_log) return;
    QTextStream ts(g_log);
    ts << QDateTime::currentDateTime().toString("hh:mm:ss.zzz")
       << " [" << who << "] " << s << "\n";
    ts.flush();
}

// 通用事件日志：窗口激活 / 焦点 / 键 / 画面点击
class Logged : public QWidget {
public:
    Logged(const QString& who, QWidget* parent = nullptr) : QWidget(parent), m_who(who) {}
protected:
    void mousePressEvent(QMouseEvent* e) override
    {
        L(m_who, QStringLiteral("canvas press x=%1 y=%2")
                   .arg(int(e->position().x())).arg(int(e->position().y())));
        QWidget::mousePressEvent(e);
    }
    void keyPressEvent(QKeyEvent* e) override
    {
        L(m_who, QStringLiteral("key=%1 text=%2").arg(e->key()).arg(e->text()));
        QWidget::keyPressEvent(e);
    }
    bool event(QEvent* e) override
    {
        switch (e->type()) {
        case QEvent::WindowActivate:   L(m_who, "WindowActivate"); break;
        case QEvent::WindowDeactivate: L(m_who, "WindowDeactivate"); break;
        case QEvent::FocusIn:          L(m_who, "FocusIn"); break;
        case QEvent::FocusOut:         L(m_who, "FocusOut"); break;
        default: break;
        }
        return QWidget::event(e);
    }
private:
    QString m_who;
};

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    g_log = new QFile(qEnvironmentVariable("SIM_LOG"));
    g_log->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);

    // 放映窗（WM_CLASS 含 wps）+ 左下角工具栏按钮（模拟 WPS 自带按钮）
    Logged show("wps");
    show.setObjectName("wps-show");
    show.setWindowTitle("wps-sim");
    show.setWindowFlag(Qt::FramelessWindowHint);
    auto* btn = new QPushButton(QStringLiteral("toolbtn"), &show);
    btn->setObjectName("toolbtn");
    QObject::connect(btn, &QPushButton::clicked, &show,
                     []() { L("wps", "toolbtn clicked"); });
    show.showFullScreen();
    if (auto* s = QGuiApplication::primaryScreen())
        show.setGeometry(s->geometry());
    if (auto* b = show.findChild<QPushButton*>("toolbtn"))
        b->setGeometry(20, show.height() - 70, 120, 50);

    // 同一进程的另一个顶层窗口：模拟"被聚焦的 WPS 主窗口与放映窗口互不相属"的
    // 现场形态（旧实现正是对这种情况每次翻页都改焦点再恢复）
    Logged mainWin("wpsmain");
    mainWin.setObjectName("wps-main");
    mainWin.setWindowTitle("wps-main");
    mainWin.setGeometry(500, 620, 260, 120);
    mainWin.show();
    return app.exec();
}
EOF
# 独立进程的"其它应用"窗口：WM_CLASS 与 WPS 无关，用来造出"焦点不在放映应用"的现场
cat > "$DST/sim/other.cpp" <<'EOF'
#include <QApplication>
#include <QWidget>

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    QWidget w;
    w.setWindowTitle("other-win");
    w.setGeometry(900, 80, 260, 120);
    w.show();
    return app.exec();
}
EOF
cat > "$DST/sim/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.16)
project(wpssim2 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_executable(wpssim2 main.cpp)
target_link_libraries(wpssim2 Qt6::Widgets)
add_executable(otherwin other.cpp)
target_link_libraries(otherwin Qt6::Widgets)
EOF
cmake -S "$DST/sim" -B "$DST/sim/b" >>"$BUILD_LOG" 2>&1 \
  && cmake --build "$DST/sim/b" -j"$(nproc)" >>"$BUILD_LOG" 2>&1 \
  && cp "$DST/sim/b/wpssim2" "$DST/sim/wpssim2" \
  && cp "$DST/sim/b/otherwin" "$DST/sim/otherwin" && ok "wpssim2/otherwin 编译" \
  || { bad "wpssim2 编译"; tail -30 "$BUILD_LOG"; exit 1; }

echo "=== 3. 启动 Xvfb + openbox + 伪 WPS + loongpen ==="
export DISPLAY=:99
# 显式锁定 xcb：环境里若残留 WAYLAND_DISPLAY，Qt 会先尝试 wayland 插件。
export QT_QPA_PLATFORM=xcb
pkill Xvfb 2>/dev/null; sleep 0.5
Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 &
sleep 1
openbox >/dev/null 2>&1 &
sleep 1
: >"$APLOG"; : >"$SIMLOG"
"$APP" >>"$APLOG" 2>&1 &
LP=$!
sleep 3
SIM_LOG="$SIMLOG" "$DST/sim/wpssim2" >/dev/null 2>&1 &
sleep 1
bridge_post '{"ev":"begin","show":1}'
hb_start
sleep 4
"$DST/sim/otherwin" >/dev/null 2>&1 &
sleep 2
grep -aq "state -> FullscreenPlaying" "$APLOG" && ok "放映检测（伪 WPS 全屏窗口）" \
  || bad "放映检测失败"

echo "=== 4. 定位窗口与侧边栏 ==="
SIMWIN=$(xdotool search --name "wps-sim" 2>/dev/null | head -1)
OTHERWIN=$(xdotool search --name "other-win" 2>/dev/null | head -1)
MAINWIN=$(xdotool search --name "wps-main" 2>/dev/null | head -1)
echo "    伪 WPS 放映窗=$SIMWIN WPS 主窗口=$MAINWIN 其它应用=$OTHERWIN"
xdotool windowactivate "$SIMWIN" 2>/dev/null
sleep 0.8
SB=$(xwininfo -root -tree 2>/dev/null | grep -c '52x326')
[ "$SB" -ge 2 ] && ok "双侧边栏已布局（52x326 ×$SB）" || bad "侧边栏未布局"

NEXT_X=26; NEXT_Y=$((237 + 4 + 54 + 24))     # 左栏【下一页】
TOOLBTN_X=80; TOOLBTN_Y=755                  # 伪 WPS 左下角工具栏按钮
CANVAS_X=640; CANVAS_Y=300                   # 画面中部

focus_now(){ xdotool getwindowfocus 2>/dev/null | head -1; }
active_now(){ xdotool getactivewindow 2>/dev/null | head -1; }
COUNT_TOOL(){ local c; c=$(grep -c "toolbtn clicked" "$SIMLOG" 2>/dev/null); echo "${c:-0}"; }
COUNT_CANVAS(){ local c; c=$(grep -c "canvas press" "$SIMLOG" 2>/dev/null); echo "${c:-0}"; }

echo "=== 5. 阶段 A：WPS 聚焦时翻页，不得有焦点/激活抖动 ==="
sleep 0.5
A_START=$(wc -l <"$SIMLOG")
xdotool mousemove $NEXT_X $NEXT_Y click 1; sleep 1.2
if grep -aq "navigate next via xtest" "$APLOG"; then ok "翻页指令已发出（XTEST 兜底）";
  else bad "翻页指令未发出"; fi
A_NEW=$(tail -n +"$((A_START+1))" "$SIMLOG" | grep -c "WindowDeactivate\|FocusOut")
[ "$A_NEW" -eq 0 ] && ok "阶段 A：翻页过程未去激活 WPS（抖动=0）" \
  || bad "阶段 A：翻页过程 WPS 被去激活（抖动=$A_NEW 行，见下）"
tail -n +"$((A_START+1))" "$SIMLOG" | sed 's/^/    /'
F1=$(focus_now)
[ "$F1" = "$SIMWIN" ] && ok "阶段 A：翻页后焦点仍在 WPS" || bad "阶段 A：焦点漂移 → $F1"

echo "=== 6. 阶段 B：焦点在其它应用时翻页 ==="
xdotool windowactivate "$OTHERWIN" 2>/dev/null; sleep 0.6
echo "    翻页前焦点=$(focus_now) 激活窗口=$(active_now)"
B_START=$(wc -l <"$SIMLOG")
xdotool mousemove $NEXT_X $NEXT_Y click 1; sleep 1.2
B_SLICE=$(tail -n +"$((B_START+1))" "$SIMLOG")
B_NEW=$(echo "$B_SLICE" | grep -c "WindowActivate\|WindowDeactivate\|FocusIn\|FocusOut")
echo "    翻页过程 WPS 视角事件（抖动=$B_NEW 行）："
echo "$B_SLICE" | sed 's/^/    /'
# 按键必须送达放映窗口本身（不是"同一进程的任意窗口"）
if echo "$B_SLICE" | grep -aqF '[wps] key='; then
  ok "阶段 B：焦点不在 WPS 时按键仍送达放映窗口"
else
  bad "阶段 B：焦点不在 WPS 时按键未送达放映窗口"
fi
# 缺陷点：注入后立刻恢复原焦点 → 按键之后紧跟 WindowDeactivate
if echo "$B_SLICE" | grep -aqF '[wps] WindowDeactivate'; then
  bad "阶段 B：翻页把 WPS 原地去激活（动画会被打断，现场按钮失效）"
else
  ok "阶段 B：翻页后 WPS 未被去激活（动画可正常走完）"
fi
F2=$(focus_now)
[ "$F2" = "$SIMWIN" ] && ok "阶段 B：翻页后焦点停在放映窗口" \
  || bad "阶段 B：翻页后焦点异常（应为 $SIMWIN，实际 $F2）"

echo "=== 6b. 阶段 D：焦点在 WPS 另一个顶层窗口（同进程、不同窗口树）时翻页 ==="
xdotool windowactivate "$MAINWIN" 2>/dev/null; sleep 0.6
echo "    翻页前焦点=$(focus_now)（WPS 主窗口 $MAINWIN，放映窗 $SIMWIN）"
D_START=$(wc -l <"$SIMLOG")
AP_START=$(wc -l <"$APLOG")
xdotool mousemove $NEXT_X $NEXT_Y click 1; sleep 1.2
D_SLICE=$(tail -n +"$((D_START+1))" "$SIMLOG")
echo "    翻页过程 WPS 视角事件："
echo "$D_SLICE" | sed 's/^/    /'
# 同进程不同顶层窗口不再视为"焦点可用"：按键必须落到放映窗口本身，
# 投给同进程的编辑器窗口等于翻页指令丢失（现场表现为按钮"点了没反应"）
if echo "$D_SLICE" | grep -aqF '[wps] key='; then
  ok "阶段 D：按键送达放映窗口本身（未投给编辑器窗口）"
else
  bad "阶段 D：按键未送达放映窗口（被投给了同进程的其它窗口）"
fi
if echo "$D_SLICE" | grep -aqF '[wps] WindowDeactivate'; then
  bad "阶段 D：放映窗口在翻页过程中被去激活（动画会被打断）"
else
  ok "阶段 D：放映窗口未被去激活"
fi
if tail -n +"$((AP_START+1))" "$APLOG" | grep -aq "XTEST 焦点转移"; then
  ok "阶段 D：同进程不同窗口树不再被视为可用，焦点已交给放映窗口"
else
  bad "阶段 D：未转移焦点，按键会投给编辑窗口"
fi
F3=$(focus_now)
[ "$F3" = "$SIMWIN" ] && ok "阶段 D：焦点停在放映窗口" \
  || bad "阶段 D：焦点异常（应为 $SIMWIN，实际 $F3）"
xdotool windowactivate "$SIMWIN" 2>/dev/null; sleep 0.5

echo "=== 7. 阶段 C：翻页后 WPS 工具栏按钮/画面是否仍可达 ==="
C_BEFORE=$(COUNT_TOOL)
xdotool mousemove $TOOLBTN_X $TOOLBTN_Y click 1; sleep 0.6
C_AFTER=$(COUNT_TOOL)
[ "$C_AFTER" -gt "$C_BEFORE" ] && ok "翻页后 WPS 工具栏按钮可点击" \
  || bad "翻页后 WPS 工具栏按钮失效（$C_BEFORE → $C_AFTER）"
P_BEFORE=$(COUNT_CANVAS)
xdotool mousemove $CANVAS_X $CANVAS_Y click 1; sleep 0.6
P_AFTER=$(COUNT_CANVAS)
[ "$P_AFTER" -gt "$P_BEFORE" ] && ok "翻页后画面点击可达 WPS" || bad "翻页后画面点击被吞"

echo "=== 8. 伪 WPS 视角全量事件日志 ==="
sed 's/^/    /' "$SIMLOG"

kill $LP 2>/dev/null
echo ""
echo "RESULT: PASS=$PASS FAIL=$FAIL"
[ $FAIL -eq 0 ]
