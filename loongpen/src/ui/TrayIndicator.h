#pragma once
// ============================================================================
// TrayIndicator.h —— 后台驻留提示通道
//
// 应用为"后台驻留、放映时才浮现 UI"的设计（无主窗口）。启动后完全静默：
// 不创建系统托盘图标，右下角不显示任何常驻图标。本类只负责用户可见反馈：
//   - 正常启动       → 静默，不弹任何提示；
//   - 异常/需用户动作（加载项安装失败、需重启 WPS 生效、Wayland 降级等）
//                    → 应用自绘提示卡。
//
// 所有用户提示一律走应用自绘提示卡，不使用系统通知：
// 麒麟 UKUI 等桌面的系统通知对中文正文/多行内容经常只显示通知类型图标
// （任务栏图标被临时替换成蓝色 Information 圆标）而不显示正文，现场表现为
// "提示没反应"，且不同发行版的通知服务行为不可控。
// ============================================================================

#include <QObject>
#include <QPointer>

class QWidget;

namespace lp {

class TrayIndicator : public QObject {
    Q_OBJECT
public:
    // 普通提示卡的标准展示时长（ms）；需要更长展示的调用方自行传值。
    static constexpr int kNoticeMs = 5000;

    explicit TrayIndicator(QObject* parent = nullptr);

    // 用户可见反馈：一律自绘提示卡（title 为空时只显示 body）
    void showMessage(const QString& title, const QString& body);

private:
    // 应用自绘提示卡（text 支持多行），durationMs 后自动关闭；不依赖桌面通知服务
    void showToast(const QString& text, int durationMs);

    QPointer<QWidget> m_toast;              // 当前自绘提示卡（WA_DeleteOnClose，自动置空）
};

} // namespace lp
