// ============================================================================
// TrayIndicator.cpp —— 后台驻留提示通道实现
// ============================================================================

#include "ui/TrayIndicator.h"

#include <QCursor>
#include <QGuiApplication>
#include <QLabel>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

namespace lp {

TrayIndicator::TrayIndicator(QObject* parent)
    : QObject(parent)
{
    // 后台驻留：不创建 QSystemTrayIcon，启动时不显示任何常驻图标
}

void TrayIndicator::showMessage(const QString& title, const QString& body)
{
    // 统一自绘：不走系统通知。麒麟 UKUI 的系统通知对中文多行正文经常只显示
    // 通知类型图标（任务栏图标被临时替换成蓝色 Information 圆标）而不显示正文，
    // 启动反馈/异常警告会因此"静默"。
    const QString text =
        title.isEmpty() ? body : title + QStringLiteral("\n") + body;
    showToast(text, kNoticeMs);
}

void TrayIndicator::showToast(const QString& text, int durationMs)
{
    // 全应用唯一的用户提示通道：光标所在屏幕底部居中，到时自动关闭。
    // Tool + 不抢焦点：即使 WPS 正在放映也不影响键盘操作；同时禁止本窗口获得
    // 键盘焦点（与叠加层/侧边栏同策略）—— 否则用户误点提示卡会把焦点从放映窗口
    // 夺走，放映动画进行中被去激活会让 WPS 的放映命令一起失效。
    // 连续弹出提示/重复消息时先收起上一张卡片，避免多张半透明卡片叠在一起
    if (m_toast)
        m_toast->close();

    auto* toast = new QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint
                                         | Qt::WindowStaysOnTopHint);
    toast->setAttribute(Qt::WA_TranslucentBackground);
    toast->setAttribute(Qt::WA_ShowWithoutActivating);
    toast->setAttribute(Qt::WA_X11DoNotAcceptFocus);
    toast->setAttribute(Qt::WA_DeleteOnClose);

    auto* lay = new QVBoxLayout(toast);
    lay->setContentsMargins(0, 0, 0, 0);
    auto* label = new QLabel(text, toast);
    // 多行说明文本左对齐并限宽：居中排版下每行长度不一，编号列表难以逐行阅读
    label->setWordWrap(true);
    label->setMaximumWidth(520);
    label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    label->setStyleSheet(QStringLiteral(
        "QLabel{background:rgba(28,32,38,220); color:#FFFFFF;"
        " border-radius:10px; padding:16px 24px; font-size:14px;}"));
    lay->addWidget(label);

    toast->adjustSize();
    // 跟随光标所在屏幕：多屏环境下任务栏可能不在主屏，固定投到主屏用户会看不到
    const QScreen* screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    const QRect avail = screen ? screen->availableGeometry()
                               : QRect(0, 0, 1024, 768);
    toast->move(avail.center().x() - toast->width() / 2,
                avail.bottom() - toast->height() - 48);
    toast->show();
    m_toast = toast;
    QTimer::singleShot(durationMs, toast, &QWidget::close);
}

} // namespace lp
