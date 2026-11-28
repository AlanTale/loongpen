// ============================================================================
// ArrowBubble.cpp —— 凸出圆角标签实现
// ============================================================================

#include "ui/ArrowBubble.h"
#include "ui/Icons.h"

#include <QPainter>
#include <QMouseEvent>

namespace lp {

ArrowBubble::ArrowBubble(bool pointRight, QWidget* parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint
                        | Qt::X11BypassWindowManagerHint)
    , m_pointRight(pointRight)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_X11DoNotAcceptFocus);    // 不夺 WPS 键盘焦点
    setAttribute(Qt::WA_ShowWithoutActivating);  // 不抢 WPS 焦点
    setFixedSize(kWidth, kHeight);
}

void ArrowBubble::setPointRight(bool pointRight)
{
    if (m_pointRight != pointRight) {
        m_pointRight = pointRight;
        update();
    }
}

void ArrowBubble::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    // 独立磁吸贴片：完整圆角矩形，四周 1px 中性浅灰描边（不用栏体的蓝色描边）。
    // 内缩半个描边，保证描边完整落在窗口内，不被边缘裁掉。
    constexpr qreal kHalf = 0.5;
    const QRectF body(kHalf, kHalf,
                      width() - 2 * kHalf, height() - 2 * kHalf);
    p.setPen(QPen(QColor(0xC9, 0xD3, 0xE0), 1.0));
    p.setBrush(QColor(255, 255, 255, 246));
    p.drawRoundedRect(body, kRadius, kRadius);

    // 展开图标：单 chevron（与栏内上一页/下一页同笔触），左右按侧镜像；
    // 整体向凸出方向让 1px 做光学居中。
    const QRectF iconBox((width() - 24) * 0.5 + (m_pointRight ? 1.0 : -1.0),
                         (height() - 24) * 0.5, 24, 24);
    icons::drawExpandChevron(p, iconBox, m_pointRight);
}

void ArrowBubble::mousePressEvent(QMouseEvent* event)
{
    // 整块贴片都是热区（圆角外的透明角落极小，不再做圆内判定）
    if (rect().contains(event->position().toPoint())) {
        emit clicked();
        event->accept();
    } else {
        event->ignore();
    }
}

} // namespace lp
