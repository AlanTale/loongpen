// ============================================================================
// Icons.cpp —— QPainter 矢量线条图标实现
//
// 规格（全部图标共用，保证视觉一致）：
//   · 24×24 逻辑网格，内容区 18×18（四边各留 3px 安全边距）
//   · 描边 1.8px、圆头笔帽、圆角连接、45° 斜线
//   · 只使用直线段（不依赖 QtSvg / 字体 / 位图资源），任意 DPI 清晰
//   · 造型参照 Lucide 线性图标风格（ISC 许可），按 24 网格重绘并做光学居中
//
// 与旧实现的差异（旧图标被反馈"丑"）：
//   下一页/上一页：由"外轮廓三角 + 横杆"改为单 chevron（现代、识别度高）
//   批注：由"双线笔杆 + 三角笔尖"改为 45° 铅笔轮廓 + 笔箍线
//   橡皮：由"菱形 + 断线擦痕"改为倾斜橡皮块 + 套箍分割线 + 底面直线
//   退出：由"电源符号"改为 log-out（门框 + 右箭头），语义=结束放映
//   收起/展开：保留双箭头语义，但重排到 24 网格并光学居中
// ============================================================================

#include "ui/Icons.h"

#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QTransform>

#include <functional>

namespace lp {
namespace icons {

QColor inkColor() { return QColor(0x1A, 0x4B, 0x8C); }
// 24px 网格下 1.8px：线条更精致，且在 2x/3x 下按倍数增长仍清晰
qreal inkStrokeWidth() { return 1.8; }

// 统一设置画笔的辅助函数
static void setupPen(QPainter& p)
{
    p.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(inkColor(), inkStrokeWidth());
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
}

namespace {

// 所有图标都先在 24×24 网格上描述路径，再等比映射到调用方给的矩形：
//   · 几何按 24 网格设计，视觉重心与安全边距天然一致；
//   · 描边宽度乘以同一比例 k（24px 时 1.8px，30px 时 2.25px），
//     不同尺寸下的"线条占比"保持一致，不会忽粗忽细。
void drawGridPath(QPainter& p, const QRectF& r,
                  const std::function<void(QPainterPath&)>& build)
{
    const qreal k = qMin(r.width(), r.height()) / 24.0;
    if (k <= 0.0)
        return;

    QPainterPath path;
    build(path);

    QTransform t;
    t.translate(r.left() + (r.width() - 24.0 * k) * 0.5,
                r.top() + (r.height() - 24.0 * k) * 0.5);
    t.scale(k, k);

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(inkColor(), inkStrokeWidth() * k);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    p.drawPath(t.map(path));
    p.restore();
}

// 实心图标：与 drawGridPath 共用 24×24 网格与等比映射，但填充而非描边。
// 笔型按钮的「笔触样本」需要实心形状（硬笔恒宽胶囊 / 软笔起粗收尖），
// 用描边会丢失粗细对比。
void drawGridFill(QPainter& p, const QRectF& r,
                  const std::function<void(QPainterPath&)>& build)
{
    const qreal k = qMin(r.width(), r.height()) / 24.0;
    if (k <= 0.0)
        return;

    QPainterPath path;
    build(path);

    QTransform t;
    t.translate(r.left() + (r.width() - 24.0 * k) * 0.5,
                r.top() + (r.height() - 24.0 * k) * 0.5);
    t.scale(k, k);

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.fillPath(t.map(path), inkColor());
    p.restore();
}

} // namespace

// —— 上一页 / 下一页：单 chevron（内容 8×15，左右对称） ——
// 单 chevron 天然窄小：取 8×15（比 Lucide 默认的 6×12 稍大），
// 在 48px 按钮里与笔/橡皮/退出的视觉重量更接近。
void drawPrevPage(QPainter& p, const QRectF& r)
{
    drawGridPath(p, r, [](QPainterPath& path) {
        path.moveTo(16.0, 4.5);
        path.lineTo(8.0, 12.0);
        path.lineTo(16.0, 19.5);
    });
}

void drawNextPage(QPainter& p, const QRectF& r)
{
    drawGridPath(p, r, [](QPainterPath& path) {
        path.moveTo(8.0, 4.5);
        path.lineTo(16.0, 12.0);
        path.lineTo(8.0, 19.5);
    });
}

// —— 批注：45° 铅笔（笔身轮廓 + 笔箍线），外接盒关于 (12,12) 对称 ——
void drawPen(QPainter& p, const QRectF& r)
{
    drawGridPath(p, r, [](QPainterPath& path) {
        path.moveTo(5.15, 18.85);    // 笔尖
        path.lineTo(6.45, 15.35);
        path.lineTo(16.65, 5.15);    // 笔尾上沿
        path.lineTo(18.85, 7.35);    // 笔尾端面
        path.lineTo(8.65, 17.55);
        path.closeSubpath();
        path.moveTo(15.3, 6.5);      // 笔箍（分隔笔杆与笔尖）
        path.lineTo(17.5, 8.7);
    });
}

// —— 橡皮：倾斜块 + 套箍分割线 + 底面直线（读作"在桌面上擦"） ——
void drawEraser(QPainter& p, const QRectF& r)
{
    drawGridPath(p, r, [](QPainterPath& path) {
        // 以 (12,12) 为中心、沿 45° 旋转的矩形（约 15.6×9.9）
        path.moveTo(13.42, 5.64);    // 右上角
        path.lineTo(18.36, 10.58);   // 右下角
        path.lineTo(10.58, 18.36);   // 左下角
        path.lineTo(5.64, 13.42);    // 左上角
        path.closeSubpath();
        // 套箍：与短边平行的分割线（靠笔尾一侧）
        path.moveTo(15.32, 13.62);
        path.lineTo(10.38, 8.68);
        // 底面：擦除接触面
        path.moveTo(3.0, 20.0);
        path.lineTo(21.0, 20.0);
    });
}

// —— 退出：log-out（门框 + 右向箭头），语义=结束放映 ——
void drawExit(QPainter& p, const QRectF& r)
{
    drawGridPath(p, r, [](QPainterPath& path) {
        // 门框（右侧开口）
        path.moveTo(9.8, 3.5);
        path.lineTo(4.3, 3.5);
        path.lineTo(4.3, 20.5);
        path.lineTo(9.8, 20.5);
        // 箭头：穿出门框向右
        path.moveTo(10.5, 12.0);
        path.lineTo(19.7, 12.0);
        path.moveTo(16.2, 8.5);
        path.lineTo(19.7, 12.0);
        path.lineTo(16.2, 15.5);
    });
}

// —— 收起/展开：双 chevron（保留语义，重排到 24 网格并光学居中） ——
void drawChevronsLeft(QPainter& p, const QRectF& r)
{
    drawGridPath(p, r, [](QPainterPath& path) {
        path.moveTo(17.0, 5.5);
        path.lineTo(11.0, 12.0);
        path.lineTo(17.0, 18.5);
        path.moveTo(13.0, 5.5);
        path.lineTo(7.0, 12.0);
        path.lineTo(13.0, 18.5);
    });
}

void drawChevronsRight(QPainter& p, const QRectF& r)
{
    drawGridPath(p, r, [](QPainterPath& path) {
        path.moveTo(7.0, 5.5);
        path.lineTo(13.0, 12.0);
        path.lineTo(7.0, 18.5);
        path.moveTo(11.0, 5.5);
        path.lineTo(17.0, 12.0);
        path.lineTo(11.0, 18.5);
    });
}

// —— 凸出贴片内的展开 chevron（ArrowBubble 使用） ——
// 复用「上一页/下一页」同一几何：24 网格内 8×15，描边 1.8 随尺寸等比。
void drawExpandChevron(QPainter& p, const QRectF& r, bool pointRight)
{
    drawGridPath(p, r, [pointRight](QPainterPath& path) {
        if (pointRight) {
            path.moveTo(8.0, 4.5);
            path.lineTo(16.0, 12.0);
            path.lineTo(8.0, 19.5);
        } else {
            path.moveTo(16.0, 4.5);
            path.lineTo(8.0, 12.0);
            path.lineTo(16.0, 19.5);
        }
    });
}

// —— 面板提示：同一笔形 + 一段笔迹弧线（全部落在给定矩形内） ——
void drawPenTip(QPainter& p, const QRectF& r)
{
    const QRectF penRect(r.left() + r.width() * 0.02,
                         r.top() + r.height() * 0.06,
                         r.width() * 0.62, r.height() * 0.72);
    drawPen(p, penRect);

    setupPen(p);
    QPainterPath trace;
    trace.moveTo(r.left() + r.width() * 0.42, r.bottom() - r.height() * 0.30);
    trace.quadTo(r.left() + r.width() * 0.66, r.bottom() - r.height() * 0.12,
                 r.right() - r.width() * 0.10, r.bottom() - r.height() * 0.34);
    p.drawPath(trace);
}

// —— 笔型按钮：硬笔 = 恒宽胶囊；软笔 = 起笔粗、后端收尖的笔触 ——
// 两个样本都画在 24 网格内，左端贴近内边距、右端收细，左右留白对称，
// 保证 40×40 按钮里两者视觉重量接近，切换时不会"一跳一跳"。
void drawHardPenSample(QPainter& p, const QRectF& r)
{
    drawGridFill(p, r, [](QPainterPath& path) {
        path.addRoundedRect(QRectF(2.5, 9.2, 19.0, 5.6), 2.8, 2.8);
    });
}

void drawSoftPenSample(QPainter& p, const QRectF& r)
{
    drawGridFill(p, r, [](QPainterPath& path) {
        // 左端饱满（起笔），向右逐渐收细成尖（收锋）
        path.moveTo(2.4, 8.8);
        path.quadTo(9.6, 8.2, 21.6, 11.35);
        path.lineTo(21.6, 12.65);
        path.quadTo(9.6, 15.8, 2.4, 15.2);
        path.quadTo(0.9, 15.0, 0.9, 12.0);
        path.quadTo(0.9, 9.0, 2.4, 8.8);
        path.closeSubpath();
    });
}

// —— QIcon 生成：同一个图标生成多档 DPR 位图 ——
// 旧实现只按"主屏 DPR"生成一张，投到副屏/不同缩放的屏幕上会发虚；
// 这里为常见的整数/分数缩放各生成一张（1x/1.25x/1.5x/1.75x/2x/2.5x/3x），
// 由 QIcon 按目标设备自动挑选。DPI 取整策略为 PassThrough，麒麟 125%/175%
// 缩放下 devicePixelRatio 就是 1.25/1.75，漏掉这些档位会让 24px 图标被重采样发虚。
static QIcon makeIcon(int px, void (*draw)(QPainter&, const QRectF&))
{
    QIcon icon;
    for (qreal dpr : { 1.0, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0 }) {
        const int size = qMax(1, qRound(px * dpr));
        QPixmap pm(size, size);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter pt(&pm);
        draw(pt, QRectF(0, 0, px, px));
        pt.end();
        icon.addPixmap(pm);
    }
    return icon;
}

QIcon prevPageIcon(int px)  { return makeIcon(px, drawPrevPage); }
QIcon nextPageIcon(int px)  { return makeIcon(px, drawNextPage); }
QIcon penIcon(int px)       { return makeIcon(px, drawPen); }
QIcon eraserIcon(int px)    { return makeIcon(px, drawEraser); }
QIcon exitIcon(int px)      { return makeIcon(px, drawExit); }
QIcon penTipIcon(int px)    { return makeIcon(px, drawPenTip); }
QIcon hardPenSampleIcon(int px) { return makeIcon(px, drawHardPenSample); }
QIcon softPenSampleIcon(int px) { return makeIcon(px, drawSoftPenSample); }
// 收起：朝屏幕外侧收拢；展开：朝屏幕内侧推开（与收起方向相反）
QIcon collapseIcon(int px, bool outwardLeft)
{
    return makeIcon(px, outwardLeft ? drawChevronsLeft : drawChevronsRight);
}
QIcon expandIcon(int px, bool outwardLeft)
{
    return makeIcon(px, outwardLeft ? drawChevronsRight : drawChevronsLeft);
}

} // namespace icons
} // namespace lp
