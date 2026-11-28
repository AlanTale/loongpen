// ============================================================================
// InputRegionController.cpp —— XShape 输入穿透控制（Task3）
// Xlib + XShape(ShapeInput)；降级路径见头文件说明。
// ============================================================================

#include "x11/InputRegionController.h"

#include "common/DebugLog.h"

// 包含顺序说明（必须严格遵守）：Xlib 头（经 X11/X.h）会把 None/Bool/Status/
// True/False/KeyPress/KeyRelease 等定义为宏，若在任何 Qt 头之前包含，会污染
// Qt 的 QEvent::Type 枚举（"KeyPress = 6" 报 numeric constant）与 lp::InkMode::None
// 等作用域枚举。因此必须先把下述 Qt 头包含完毕，再包含 Xlib。
// 文件头 InputRegionController.h 只引入 QtGui/qwindowdefs.h（不够使 qcoreevent 提前
// 完整展开），故这里显式前置 QGuiApplication/QScreen。
#include <QGuiApplication>
#include <QScreen>

#include <X11/Xlib.h>
#ifndef LOONGPEN_NO_XSHAPE
#include <X11/extensions/shape.h>
#endif

#undef None
#undef Bool
#undef Status
#undef True
#undef False
#undef KeyPress
#undef KeyRelease

#include <unistd.h>   // _exit

namespace lp {

namespace {
// Xlib 默认错误处理器在协议错误（如 overlay 销毁/重建竞态导致的 BadWindow）
// 时打印并 exit(1)，会让整个批注应用随机崩溃；X 断连同理。必须自装处理器
int lpShapeXError(::Display*, ::XErrorEvent*)
{
    return 0;   // BadWindow/BadMatch 等静默忽略，输入区域下轮重算会自愈
}

int lpShapeXIoError(::Display*)
{
    // 退出码 1：配合 systemd 服务 Restart=on-failure，X 会话重启后自动拉起
    _exit(1);   // IO 错误处理器不可正常返回；X 已断连，静默退出
}

// HiDPI：调用方（AppController）传入的客户区/矩形为 Qt 逻辑坐标，
// 而 XShape（X server）作用于 X 窗口的物理像素坐标，须乘回 DPR。
// 取客户区中心所在屏的 DPR，屏查询失败按 1.0 处理。
qreal screenDpr(const QRect& clientRect)
{
    const QScreen* screen = clientRect.isNull()
                                ? QGuiApplication::primaryScreen()
                                : QGuiApplication::screenAt(clientRect.center());
    return screen ? screen->devicePixelRatio() : 1.0;
}

QRect logicalToPhys(const QRect& r, qreal dpr)
{
    return QRect(qRound(r.x() * dpr), qRound(r.y() * dpr),
                 qRound(r.width() * dpr), qRound(r.height() * dpr));
}
} // namespace

struct InputRegionController::Private
{
    ::Display* display = nullptr;
    bool shapeAvailable = false;
    bool warnedNoShape = false;
};

InputRegionController::InputRegionController()
    : d(new Private)
{
    // 独立 Xlib 连接即可操作 XShape（X 服务端状态全局生效）
    d->display = XOpenDisplay(nullptr);
    if (!d->display) {
        LP_DEBUG("WIN", "XOpenDisplay 失败，输入区域控制不可用（整窗接受输入）");
        return;
    }
    XSetErrorHandler(lpShapeXError);
    XSetIOErrorHandler(lpShapeXIoError);
#ifndef LOONGPEN_NO_XSHAPE
    int eventBase = 0;
    int errorBase = 0;
    d->shapeAvailable = XShapeQueryExtension(d->display, &eventBase, &errorBase);
    if (!d->shapeAvailable)
        LP_DEBUG("WIN", "XShape 扩展不可用，输入穿透降级为整窗接受输入");
#endif
}

InputRegionController::~InputRegionController()
{
    if (d) {
        if (d->display)
            XCloseDisplay(d->display);
        delete d;
        d = nullptr;
    }
}

bool InputRegionController::shapeAvailable() const
{
    return d && d->display && d->shapeAvailable;
}

void InputRegionController::applyInputRegion(WId overlayWin,
                                             const QVector<QRect>& interactiveRects)
{
    if (overlayWin == 0)
        return;
#ifndef LOONGPEN_NO_XSHAPE
    if (!d->display)
        return;
    if (!d->shapeAvailable) {
        // 运行期降级：不设置输入区域 = 整窗接受输入（功能可用但画面不穿透）
        if (!d->warnedNoShape) {
            d->warnedNoShape = true;
            LP_DEBUG("WIN", "XShape 不可用：输入区域未设置，整窗接受输入");
        }
        return;
    }
    const Window win = static_cast<Window>(overlayWin);
    Region region = XCreateRegion();
    // XRectangle 字段为 short/unsigned short：多屏拼接时坐标可能超过 32767，
    // 直接强转会截断成负值，故先 clamp 到各字段可表示范围
    auto clampToShort = [](int v) -> short {
        return static_cast<short>(qBound(-32768, v, 32767));
    };
    auto clampToUShort = [](int v) -> unsigned short {
        return static_cast<unsigned short>(qBound(0, v, 65535));
    };
    for (const QRect& r : interactiveRects) {
        if (r.isEmpty())
            continue;
        XRectangle rect;
        rect.x = clampToShort(r.x());
        rect.y = clampToShort(r.y());
        rect.width = clampToUShort(r.width());
        rect.height = clampToUShort(r.height());
        XUnionRectWithRegion(&rect, region, region);
    }
    // ShapeInput：仅影响输入命中区域，不影响窗口显示内容
    XShapeCombineRegion(d->display, win, ShapeInput, 0, 0, region, ShapeSet);
    XDestroyRegion(region);
    XFlush(d->display);
    LP_DEBUG("WIN", "输入区域已更新: 窗口=0x%lx, 交互矩形=%d",
             static_cast<unsigned long>(win), int(interactiveRects.size()));
#else
    // 编译期降级：无 libXext（LOONGPEN_NO_XSHAPE）
    LP_DEBUG("WIN", "LOONGPEN_NO_XSHAPE：输入区域未设置（整窗接受输入），矩形=%d",
             int(interactiveRects.size()));
#endif
}

void InputRegionController::updateForMode(InkMode mode, WId win,
                                          const QRect& clientRect,
                                          const QVector<QRect>& uiRects)
{
    if (win == 0)
        return;
    // 逻辑坐标（Qt）→ 物理像素（XShape）：见 anonymous namespace 内 screenDpr。
    // 叠加窗口与客户区重合，窗口局部坐标原点即 (0,0)；uiRects 已在装配层
    // 按客户区原点换算为窗口局部逻辑坐标，此处统一乘回 DPR。
    const qreal dpr = screenDpr(clientRect);
    if (mode == InkMode::None) {
        // 未激活批注/橡皮：仅 UI 控件（侧边栏/箭头/面板）可交互，
        // PPT 画面区域触控穿透 WPS（点击翻页 / 放映菜单）。
        QVector<QRect> phys;
        phys.reserve(uiRects.size());
        for (const QRect& r : uiRects)
            phys.append(logicalToPhys(r, dpr));
        applyInputRegion(win, phys);
        return;
    }
    // Pen / Eraser：叠加窗口收全部触控用于书写/擦除（轻点也画点）。
    if (!clientRect.isEmpty())
        applyInputRegion(win, { logicalToPhys(QRect(QPoint(0, 0), clientRect.size()), dpr) });
    else
        applyInputRegion(win, {});
}

} // namespace lp
