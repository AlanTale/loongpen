#!/usr/bin/env bash
# lp-dbus-page-test.sh —— 问题2 端到端验证：页码须按物理页语义来源取值
#
# 阶段一：模拟 WPS 服务同时暴露两个页码属性
#   SlideIndex  = 3   （物理页语义，立即回包）
#   PageIndex   = 99  （动画步进语义，故意延迟 150ms 才回包）
# 判定：必须取 SlideIndex=3；若仍按"谁后回包用谁"，会取到 99。
#
# 阶段二（MOCK_PAGEINDEX_ONLY=1）：模拟只暴露步进语义属性的 WPS 版本
#   GetAll/Get 只有 PageIndex = 99；SlideIndex 不存在
# 判定：必须**拒绝**该来源（日志出现"拒绝非物理页语义页码来源"），
#   不得把 99 当作真实页码 —— 否则播放动画就会切批注页，等于旧缺陷复现。
set -u
export DISPLAY=:99
# 显式锁定 xcb：环境里若残留 WAYLAND_DISPLAY，Qt 会先尝试 wayland 插件。
export QT_QPA_PLATFORM=xcb
cleanup(){ [ -n "${HB:-}" ] && kill "$HB" 2>/dev/null; HB=""
  pkill -x loongpen 2>/dev/null; pkill -x mockwps 2>/dev/null; pkill -x wpssim2 2>/dev/null; pkill openbox 2>/dev/null; pkill Xvfb 2>/dev/null;
  # 侧边栏状态自本版起只在本次放映内有效（不写 QSettings）；这里仅清理旧版本残留配置，
  # 保证"展开"基线
  rm -rf "$HOME/.config/loongpen"; return 0; }
trap cleanup EXIT
cleanup; sleep 1

# 放映判定只认加载项桥（src/wps/WpsMonitorImpl.h）：放映中超过 10s 无事件即判
# 退场。以下函数模拟加载项上报（本用例的主断言是 D-Bus 页码，与放映判定无关）。
bridge_post(){ curl -s -m 2 -X POST -H 'Content-Type: text/plain' -d "$1" \
               http://127.0.0.1:39674/event >/dev/null 2>&1; }
hb_start(){ ( while :; do bridge_post '{"ev":"heartbeat","show":1}'; sleep 1; done ) & HB=$!; }
addon_begin(){ bridge_post '{"ev":"begin","show":1}'; hb_start; }

S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
D=/root/dbus-test
rm -rf "$D"; mkdir -p "$D"
cp -r "$SRC/src" "$D/src"; cp "$SRC/CMakeLists.txt" "$D/"

# --- session 总线 ---
which dbus-daemon >/dev/null 2>&1 || apt-get install -y dbus >/dev/null 2>&1
export DBUS_SESSION_BUS_ADDRESS=$(dbus-daemon --session --print-address=1 --fork)
[ -n "$DBUS_SESSION_BUS_ADDRESS" ] || { echo "会话总线启动失败"; exit 1; }
echo "[准备] 会话总线: $DBUS_SESSION_BUS_ADDRESS"

# --- 模拟 WPS D-Bus 服务 ---
mkdir -p "$D/mock"
cat > "$D/mock/mockwps.cpp" <<'EOF'
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QThread>
#include <QVariantMap>
#include <cstdio>

// 用 QDBusVirtualObject 精确控制两条属性的回包时机：
//   GetAll 立即回包（否则探测阶段会超时）
//   Get("SlideIndex") 立即回 3（物理页语义）
//   Get("PageIndex")  延迟 150ms 回 99（动画步进语义，故意最后到）
// 这样"按回包先后取值"必然会取到 99，而"按语义优先级取值"必须取 3。
class MockWps : public QDBusVirtualObject {
public:
    QString introspect(const QString&) const override { return QString(); }

    bool handleMessage(const QDBusMessage& msg, const QDBusConnection& conn) override
    {
        if (msg.interface() != QLatin1String("org.freedesktop.DBus.Properties"))
            return false;

        if (msg.member() == QLatin1String("GetAll")) {
            QVariantMap props;
            props.insert(QStringLiteral("PageIndex"), 99);
            // MOCK_PAGEINDEX_ONLY=1：模拟只暴露步进语义属性的 WPS 版本
            if (!qEnvironmentVariableIsSet("MOCK_PAGEINDEX_ONLY"))
                props.insert(QStringLiteral("SlideIndex"), 3);
            return conn.send(msg.createReply(QVariantList{QVariant::fromValue(props)}));
        }
        if (msg.member() == QLatin1String("Get")) {
            const QString prop = msg.arguments().value(1).toString();
            int value = 0;
            if (prop == QLatin1String("PageIndex")) {
                QThread::msleep(150);
                value = 99;
            } else if (prop == QLatin1String("SlideIndex")
                       && !qEnvironmentVariableIsSet("MOCK_PAGEINDEX_ONLY")) {
                value = 3;
            } else {
                return conn.send(msg.createErrorReply(
                    QStringLiteral("org.freedesktop.DBus.Error.InvalidArgs"),
                    QStringLiteral("no such property")));
            }
            return conn.send(msg.createReply(
                QVariantList{QVariant::fromValue(QDBusVariant(value))}));
        }
        return false;
    }
};

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.registerService("org.wpsoffice.presentation")) {
        printf("MOCK_SERVICE_FAILED\n"); fflush(stdout); return 1;
    }
    MockWps obj;
    if (!bus.registerVirtualObject("/org/wpsoffice/presentation", &obj,
                                   QDBusConnection::VirtualObjectRegisterOption::SingleNode)) {
        printf("MOCK_OBJECT_FAILED\n"); fflush(stdout); return 1;
    }
    printf("MOCK_READY\n"); fflush(stdout);
    return app.exec();
}
EOF
cat > "$D/mock/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.16)
project(mockwps LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Core DBus)
add_executable(mockwps mockwps.cpp)
target_link_libraries(mockwps Qt6::Core Qt6::DBus)
EOF
cmake -S "$D/mock" -B "$D/mock-b" >/dev/null 2>&1 && cmake --build "$D/mock-b" >/dev/null 2>&1 \
  && echo "[准备] 模拟 WPS 服务编译 OK" || { echo "[准备] 模拟服务编译失败"; exit 1; }

# --- 被测程序（调试版）---
cmake -S "$D" -B "$D/b-dbg" -DCMAKE_BUILD_TYPE=Release -DLOONGPEN_ENABLE_DEBUG_LOG=ON >/dev/null 2>&1 \
  && cmake --build "$D/b-dbg" -j"$(nproc)" >/dev/null 2>&1 \
  && echo "[准备] loongpen 调试版编译 OK" || { echo "[准备] loongpen 编译失败"; exit 1; }

# --- 显示环境 ---
Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 &
sleep 1
openbox >/dev/null 2>&1 &
sleep 1
cd /root/lp-test

# --- 启动模拟服务与叠加系统 ---
"$D/mock-b/mockwps" >/root/mock.log 2>&1 &
sleep 1
grep -qa MOCK_READY /root/mock.log && echo "[准备] 模拟服务已注册 org.wpsoffice.presentation" || { echo "[准备] 模拟服务未就绪"; cat /root/mock.log; exit 1; }

"$D/b-dbg/src/loongpen" >/root/dbus-app.log 2>&1 &
LP=$!
sleep 3
./wpssim2-b/wpssim2 >/dev/null 2>&1 &     # 提供放映窗口几何（状态由加载项桥判定）
addon_begin
sleep 5

echo ""
echo "=== 观察结果 ==="
grep -a "dbus probe ok\|mode -> DBus" /root/dbus-app.log | head -2 | sed 's/^/  /'
echo "--- 页码取值 ---"
grep -a "dbus real page" /root/dbus-app.log | head -5 | sed 's/^/  /'
echo "--- 页码切换 ---"
grep -a "PAGE\] 切换到页\|PAGE\] 确认真实翻页" /root/dbus-app.log | head -4 | sed 's/^/  /'

echo ""
echo "=== 判定 ==="
if grep -qa "dbus real page -> 3" /root/dbus-app.log && ! grep -qa "dbus real page -> 99" /root/dbus-app.log; then
  echo "[PASS] 页码按物理页属性取值：SlideIndex=3（步进属性 PageIndex=99 被正确忽略）"
else
  echo "[FAIL] 页码未按物理页取值"
  grep -a "dbus real page" /root/dbus-app.log | sort -u | sed 's/^/    /'
fi

[ -n "${HB:-}" ] && kill "$HB" 2>/dev/null; HB=""
kill $LP 2>/dev/null
sleep 1

echo ""
echo "=== 阶段二：只暴露步进语义属性的 WPS 版本（语义闸门）==="
pkill -x mockwps 2>/dev/null; sleep 1
MOCK_PAGEINDEX_ONLY=1 "$D/mock-b/mockwps" >/root/mock2.log 2>&1 &
sleep 1
grep -qa MOCK_READY /root/mock2.log \
  && echo "[准备] 仅 PageIndex 的模拟服务已注册" \
  || { echo "[准备] 模拟服务未就绪"; cat /root/mock2.log; exit 1; }

"$D/b-dbg/src/loongpen" >/root/dbus-app2.log 2>&1 &
LP2=$!
sleep 3
./wpssim2-b/wpssim2 >/dev/null 2>&1 &
addon_begin
sleep 5

echo "--- 阶段二关键日志 ---"
grep -a "拒绝非物理页语义\|dbus real page\|页码来源\|切换到页" /root/dbus-app2.log | head -5 | sed 's/^/  /'

echo ""
echo "=== 阶段二判定 ==="
if grep -qa "拒绝非物理页语义页码来源" /root/dbus-app2.log \
   && ! grep -qa "dbus real page -> 99" /root/dbus-app2.log \
   && ! grep -qa "切换到页 99" /root/dbus-app2.log; then
  echo "[PASS] 步进语义属性 PageIndex=99 被拒绝，未作为真实页码（严格模式生效）"
else
  echo "[FAIL] 步进语义属性被当成真实页码 —— 动画会被误判为翻页"
fi
kill $LP2 2>/dev/null
echo "DONE"