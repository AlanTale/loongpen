#pragma once
// ============================================================================
// InputRegionController.h —— XShape 输入穿透控制（Task3）
//
// 设计：
//   借助 XShape 扩展（XShapeCombineRegion, ShapeInput）把叠加窗口的"输入区域"
//   限定为若干矩形的并集；输入区域之外的触控/鼠标事件将穿透到下层 WPS 放映
//   窗口（点击翻页、放映菜单等），输入区域之内则由叠加窗口接收用于书写/擦除。
//
// 动态模式联动（Task7 装配时调用 updateForMode）：
//   - InkMode::None        → input region = uiRects 并集（侧边栏/箭头/面板等
//                            UI 控件），PPT 画面区域全部穿透 WPS；
//   - InkMode::Pen/Eraser  → input region = 整个客户区（叠加窗口收全部触控
//                            用于书写/擦除，轻点也画点，不做画面透传）。
//
// 降级（功能可用但画面区域不穿透，即整窗接受输入）：
//   - 编译期：无 libXext（pkg-config xext 缺失）或选项 LOONGPEN_NO_XSHAPE=ON；
//   - 运行期：X 服务端无 XShape 扩展。
//   两种情形均打 LP_DEBUG 警告（每实例仅提示一次，避免刷屏）。
//
// 线程约束：Xlib Display* 非线程安全，本类所有方法仅在 GUI 线程调用。
// 注意：本头文件不引入任何 X11 头（Xlib 的 None/Bool/True/False/Status 宏会
// 污染 lp::InkMode::None 等作用域枚举与 Qt 代码），Xlib 依赖封装在 .cpp 内部。
// ============================================================================

#include <QtGui/qwindowdefs.h> // WId
#include <QRect>
#include <QVector>

#include "common/Contracts.h" // lp::InkMode

namespace lp {

class InputRegionController
{
public:
    InputRegionController();
    ~InputRegionController();
    InputRegionController(const InputRegionController&) = delete;
    InputRegionController& operator=(const InputRegionController&) = delete;

    // 把 overlayWin 的输入区域设为 interactiveRects 的并集（窗口局部坐标）。
    // 区域外触控穿透到下层 WPS；空列表 = 整窗输入穿透。
    void applyInputRegion(WId overlayWin, const QVector<QRect>& interactiveRects);

    // 模式联动入口（Task7 在批注模式变化 / 叠加窗口几何变化后调用）。
    // clientRect 为叠加窗口客户区（屏幕坐标），内部会转为窗口局部坐标。
    void updateForMode(InkMode mode, WId win, const QRect& clientRect,
                       const QVector<QRect>& uiRects);

    // XShape 是否可用（编译期 + 运行期）；false 即"整窗接受输入"的降级模式。
    bool shapeAvailable() const;

private:
    struct Private;
    Private* d = nullptr;
};

} // namespace lp
