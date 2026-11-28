// ============================================================================
// XtestKeys.h —— XTEST 按键兜底（Task2 内部组件，非对外契约）
//
// 通过 X11 XTest 扩展向目标窗口注入 PageDown / PageUp / Esc 按键，作为
// WPS D-Bus 翻页/结束放映调用失败时的兜底手段。
//
// targetWindow 语义：非 0 时先保证输入焦点落在放映窗口本身（或与其互为父子）——
// 已满足则完全不动焦点；焦点在别处（其它应用，或同一应用的另一个顶层窗口）时，
// 先以 `_NET_ACTIVE_WINDOW` 请 WM 正常激活，WM 未接管再直接设置焦点兜底，把焦点
// 交给放映窗口并**保持**。**不得在注入后恢复原焦点**：恢复请求会在动画进行中把
// WPS 去激活，导致其放映状态机停在"动画未完成"，现场表现为侧边栏翻页/退出按钮
// 与 WPS 自带按钮一起失效（详见 .cpp 文件头）。为 0 时退化为"发往当前焦点窗口"。
// 构建期缺少 X11/Xtst（LOONGPEN_NO_XTEST）时编译为空实现（恒返回 false）。
// 仅在主线程使用。
// ============================================================================

#pragma once

#include <QtGlobal>

namespace lp {

class XtestKeys {
public:
    XtestKeys() = delete;  // 纯静态工具类

    static bool pageDown(quint32 targetWindow = 0);  // 模拟 PageDown（下一页）
    static bool pageUp(quint32 targetWindow = 0);    // 模拟 PageUp（上一页）
    static bool escape(quint32 targetWindow = 0);    // 模拟 Esc（退出放映）
};

} // namespace lp
