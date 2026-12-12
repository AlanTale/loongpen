// ============================================================================
// XtestKeys.cpp —— XTEST 按键兜底（Task2 内部组件）
//
// 通过 X11 XTest 扩展向当前焦点窗口注入按键（按下 + 抬起）。
// Display 连接与 XTEST 扩展探测在首次调用时完成并缓存（进程生命周期）。
// 定义 LOONGPEN_NO_XTEST（构建环境缺 xtst/x11）时编译为空实现，恒返回 false。
// 仅在主线程使用（WpsMonitorImpl 的翻页/结束放映调用）。
//
// 焦点策略（现场缺陷修复点，改动前务必读这段）：
//   旧实现在注入前把焦点切到放映窗口，注入后**立即恢复原焦点**。实测这会在
//   按键之后约 1ms 内给放映窗口送来 WindowDeactivate —— WPS 刚开始的换页动画
//   被"半路去激活"，其状态机停在"动画进行中"，于是侧边栏翻页/退出按钮与 WPS
//   自带放映按钮一起失效（命令置灰、点击被忽略），直到用户用 WPS 自己的方式
//   （方向键/点画面）再走一次动画才恢复。因此：
//     1) 焦点已在放映窗口本身（或与其互为父子）→ 直接用当前焦点注入，
//        **完全不动焦点**；
//     2) 焦点在别处（其它应用，或同一应用的另一个顶层窗口）→ 把焦点交给放映
//        窗口并**保持**（不再恢复）。恢复请求必然发生在动画进行中，正是缺陷
//        来源；而"翻页/结束放映"本就是针对放映窗口的指令，让它保持激活是正确
//        语义。
//   注意"同一进程"不再视为焦点可用：WPS 放映窗与编辑器窗常是同进程的两个互
//   不相属顶层，键投给编辑器窗口等于翻页指令丢失（现场表现为按钮"点了没反应"）。
//   焦点外置时先以 EWMH `_NET_ACTIVE_WINDOW` 请求 WM 正常激活（同步 WM 的活动
//   窗口记账，避免带焦点防抢策略的 WM 在动画中途把焦点还给原窗口），WM 未接管
//   再直接 XSetInputFocus 兜底。
// ============================================================================

#include "wps/XtestKeys.h"

#include "common/DebugLog.h"

#ifndef LOONGPEN_NO_XTEST

// Qt 头必须在 X11 之前包含：X11/Xlib.h 的宏（Bool/None/Status 等）会污染 Qt 头
#include <QCoreApplication>   // QCoreApplication::instance()->thread()（主线程断言）
#include <QThread>            // QThread::currentThread

#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

#include <unistd.h>   // _exit

namespace lp {
namespace {

// Xlib 默认错误处理器在协议错误（如 BadWindow）时打印并 exit(1)，
// X 断连（IO 错误）同样终止进程。Qt 的 xcb 平台插件不使用 Xlib，
// 不会替这条独立连接安装处理器，必须自装以保证长驻进程不被 X 故障带崩
int lpXlibError(Display*, XErrorEvent*)
{
    return 0;   // 协议错误吞掉：XTEST 注入失败仅影响本次翻页，不应终止进程
}

int lpXlibIoError(Display*)
{
    // 退出码 1：配合 systemd 服务 Restart=on-failure，X 会话重启后自动拉起
    _exit(1);   // IO 错误处理器不可正常返回；X 已断连，静默退出
}

// 线程约束：静态 Display* 缓存无线程保护，所有对外入口仅允许主线程调用。
// 非主线程调用直接拒绝（返回 false）：Xlib 静态连接跨线程共用是数据竞争 UB，
// Release（NDEBUG）下 Q_ASSERT 编译为空，必须显式拦截而非仅告警
bool ensureOnMainThread()
{
    if (QCoreApplication::instance()
        && QThread::currentThread() != QCoreApplication::instance()->thread()) {
        qWarning("XTEST 被非主线程调用：已拒绝（Xlib 静态 Display 连接非线程安全）");
        return false;
    }
    return true;
}

// 进程内缓存 Display 连接（仅主线程使用；进程退出由系统回收）
Display* ensureXTestDisplay()
{
    static Display* dpy = nullptr;
    if (dpy)
        return dpy;
    dpy = XOpenDisplay(nullptr);
    if (!dpy)
        return nullptr;
    XSetErrorHandler(lpXlibError);
    XSetIOErrorHandler(lpXlibIoError);
    // 校验 XTEST 扩展可用
    int eventBase = 0;
    int errorBase = 0;
    int opcode = 0;
    if (!XQueryExtension(dpy, "XTEST", &opcode, &eventBase, &errorBase)) {
        LP_DEBUG("WPS", "XTEST extension not available");
        XCloseDisplay(dpy);
        dpy = nullptr;
    }
    return dpy;
}

// 父窗口；失败或已到根返回 false
bool parentOf(Display* dpy, Window win, Window* out)
{
    Window root = 0;
    Window parent = 0;
    Window* children = nullptr;
    unsigned int n = 0;
    if (!XQueryTree(dpy, win, &root, &parent, &children, &n))
        return false;
    if (children)
        XFree(children);
    if (parent == 0 || parent == win)
        return false;
    *out = parent;
    return true;
}

// descendant 是否为 ancestor 的后代（含同一窗口）
bool isSelfOrDescendant(Display* dpy, Window descendant, Window ancestor)
{
    Window cur = descendant;
    for (int depth = 0; depth < 32 && cur != 0; ++depth) {
        if (cur == ancestor)
            return true;
        Window parent = 0;
        if (!parentOf(dpy, cur, &parent))
            return false;
        cur = parent;
    }
    return false;
}

// 焦点是否已能正确接收注入键：同一窗口，或与放映窗口互为祖先/后代。
// 刻意不把"同一进程（_NET_WM_PID 相同）"视为可用：WPS 放映窗口与编辑器窗口
// 常是同进程的两个互不相属顶层，键投给编辑器等于翻页指令丢失（按钮"点了没
// 反应"）。父子关系已覆盖"放映视图嵌在主窗口内"的形态。
// None（无焦点）与 PointerRoot（焦点跟随指针，指针此刻多半压在侧边栏上）
// 都不可靠：这两种情况下键事件会被丢弃或投给无关窗口，交由上层改焦点；
// 同时避免对 PointerRoot(=1) 发 XQueryTree 产生一次 BadWindow。
bool focusWithinTarget(Display* dpy, Window focus, Window target)
{
    if (target == 0 || focus == None || focus == PointerRoot)
        return false;
    if (focus == target)
        return true;
    if (isSelfOrDescendant(dpy, focus, target))   // 焦点在放映窗口的子窗口
        return true;
    if (isSelfOrDescendant(dpy, target, focus))   // 放映窗口在焦点窗口之下
        return true;
    return false;   // 同应用但不同窗口树：仍需转移焦点（"不再恢复"故不会重现旧缺陷）
}

// 以 EWMH `_NET_ACTIVE_WINDOW` 请求 WM 激活目标窗口，并在超时内观察焦点是否
// 落到目标窗口树内；返回 true 表示 WM 已接管。
//
// 为什么不能只直接 XSetInputFocus：那只改 X 服务器的输入焦点，不更新 WM 的
// "活动窗口"记账。带焦点防抢策略的 WM（kwin/UKUI 等）在记账不一致时可能在
// 随后的事件里把焦点还给原窗口 —— 若恰好落在换页动画中途，放映窗口被去激活，
// 正是旧缺陷的现场形态。因此优先让 WM 走正常激活流程。
bool activateViaWm(Display* dpy, Window win, int timeoutMs)
{
    static Atom netActiveWindow = None;
    static bool resolved = false;
    if (!resolved) {
        netActiveWindow = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", True);
        resolved = true;
    }
    if (netActiveWindow == None)
        return false;   // 非 EWMH WM：不发请求，由调用方直接设置焦点

    XEvent ev{};
    ev.xclient.type = ClientMessage;
    ev.xclient.send_event = True;
    ev.xclient.display = dpy;
    ev.xclient.window = win;
    ev.xclient.message_type = netActiveWindow;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = 2;            // source=2：分页器/桌面工具（非用户直接点击）
    ev.xclient.data.l[1] = CurrentTime;  // 时间戳交给 WM 判定（防抢策略按需拒绝）
    ev.xclient.data.l[2] = 0;
    if (!XSendEvent(dpy, DefaultRootWindow(dpy), False,
                    SubstructureRedirectMask | SubstructureNotifyMask, &ev))
        return false;   // 无客户端监听（无 WM）：直接走焦点兜底
    XSync(dpy, False);   // 让请求先于本次焦点检查到达服务端/ WM 队列

    // 20ms 粒度观察：WM 处理 client message 有异步延迟。等待上限 60ms 是
    // 为翻页按钮的响应手感设的硬边界（主线程，不能长时间阻塞）。
    for (int waited = 0;; waited += 20) {
        Window focused = 0;
        int revertTo = RevertToNone;
        if (XGetInputFocus(dpy, &focused, &revertTo) && focused != None
            && focusWithinTarget(dpy, focused, win))
            return true;
        if (waited >= timeoutMs)
            return false;
        usleep(20000);
    }
}

// 注入一次按键（按下 + 抬起），事件经 X server 投递给当前焦点窗口。
// targetWindow 非 0 时保证焦点落在放映窗口（策略见文件头注释），
// 但绝不"临时改焦点再恢复"：那样会在动画进行中把 WPS 去激活。
bool fakeKey(KeySym keysym, quint32 targetWindow)
{
    Display* dpy = ensureXTestDisplay();
    if (!dpy)
        return false;
    const KeyCode kc = XKeysymToKeycode(dpy, keysym);
    if (kc == 0)
        return false;

    if (targetWindow != 0) {
        // 目标窗口必须可见：对不可见窗口 XSetInputFocus 会 BadMatch（被错误
        // 处理器静默吞掉），键就会落到未知的焦点窗口上。此时宁可不注入。
        XWindowAttributes attr{};
        if (!XGetWindowAttributes(dpy, static_cast<Window>(targetWindow), &attr)
            || attr.map_state != IsViewable) {
            LP_DEBUG("WPS", "XTEST 目标窗口 0x%u 不可见，放弃注入",
                     static_cast<unsigned>(targetWindow));
            return false;
        }

        Window oldFocus = 0;
        int revertIgnored = RevertToNone;   // XGetInputFocus 出参，本实现不再恢复焦点
        /* Status 0 = 查询失败，视作无焦点 */
        if (!XGetInputFocus(dpy, &oldFocus, &revertIgnored))
            oldFocus = 0;
        // 焦点落在根窗口（无活动窗口/点了桌面）不代表键能到放映窗口：
        // focusWithinTarget 会因"target 在根之下"误判可用，注入键被投给根窗口
        // 后丢弃。归零后走正常转移路径。
        if (oldFocus == DefaultRootWindow(dpy))
            oldFocus = 0;

        if (!focusWithinTarget(dpy, oldFocus, static_cast<Window>(targetWindow))) {
            // 焦点在别处（其它应用，或同一应用的另一个顶层窗口）：交给放映窗口
            // 并保持，不再恢复原焦点（见文件头）。
            // 先请 WM 正常激活放映窗口；WM 未在期限内接管（非 EWMH / 拒绝防抢 /
            // 无可监听客户端）时再直接设置焦点兜底。
            const bool wmActivated =
                activateViaWm(dpy, static_cast<Window>(targetWindow), 60);
            if (!wmActivated) {
                XSetInputFocus(dpy, static_cast<Window>(targetWindow),
                               RevertToParent, CurrentTime);
            }
            LP_DEBUG("WPS",
                     "XTEST 焦点转移到放映窗口 0x%u（原焦点 0x%u，WM 接管=%d，不恢复）",
                     static_cast<unsigned>(targetWindow),
                     static_cast<unsigned>(oldFocus), wmActivated ? 1 : 0);
        }
    }

    const Bool okPress = XTestFakeKeyEvent(dpy, kc, True, CurrentTime);
    const Bool okRelease = XTestFakeKeyEvent(dpy, kc, False, CurrentTime);
    XFlush(dpy);
    return okPress && okRelease;
}

} // namespace

bool XtestKeys::pageDown(quint32 targetWindow)
{
    if (!ensureOnMainThread())
        return false;
    return fakeKey(XK_Page_Down, targetWindow);
}

bool XtestKeys::pageUp(quint32 targetWindow)
{
    if (!ensureOnMainThread())
        return false;
    return fakeKey(XK_Page_Up, targetWindow);
}

bool XtestKeys::escape(quint32 targetWindow)
{
    if (!ensureOnMainThread())
        return false;
    return fakeKey(XK_Escape, targetWindow);
}

} // namespace lp

#else // LOONGPEN_NO_XTEST —— 空实现

namespace lp {

bool XtestKeys::pageDown(quint32) { return false; }
bool XtestKeys::pageUp(quint32) { return false; }
bool XtestKeys::escape(quint32) { return false; }

} // namespace lp

#endif // LOONGPEN_NO_XTEST
