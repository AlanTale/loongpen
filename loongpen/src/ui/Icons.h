#pragma once
// ============================================================================
// Icons.h —— QPainter 矢量线条图标（无图片 / 字体 / QtSvg 依赖）
// 规格：24×24 逻辑网格、内容区 18×18、描边 1.8px（随尺寸等比）、
//       圆头笔帽 + 圆角连接、45° 斜线；所有图标按同一网格做光学居中。
// 风格参照 Lucide 线性图标（ISC），路径数据内联在本文件，不引入外部资源。
// ============================================================================

#include <QColor>
#include <QIcon>

class QPainter;
class QRectF;

namespace lp {
namespace icons {

// 统一图标线条色（深蓝）
QColor inkColor();

// 线条粗细（随图标尺寸微调的基准值）
qreal inkStrokeWidth();

// —— 基础绘制函数（在给定矩形内居中绘制，矩形为正方形）——
void drawPrevPage(QPainter& p, const QRectF& r);   // 上一页：左箭头
void drawNextPage(QPainter& p, const QRectF& r);   // 下一页：右箭头
void drawPen(QPainter& p, const QRectF& r);        // 批注：斜置软笔
void drawEraser(QPainter& p, const QRectF& r);     // 橡皮：斜置橡皮块+擦痕线
void drawExit(QPainter& p, const QRectF& r);       // 退出：电源符号
// 凸出贴片的展开 chevron（与上一页/下一页同笔触；pointRight=左侧栏朝右）
void drawExpandChevron(QPainter& p, const QRectF& r, bool pointRight);
void drawPenTip(QPainter& p, const QRectF& r);     // 面板内软笔提示（笔+笔迹弧线）
void drawHardPenSample(QPainter& p, const QRectF& r);  // 笔型按钮：恒宽短横（硬笔）
void drawSoftPenSample(QPainter& p, const QRectF& r);  // 笔型按钮：起粗收尖笔触（软笔）
void drawChevronsLeft(QPainter& p, const QRectF& r);   // 双箭头指向左（「收起/展开」用）
void drawChevronsRight(QPainter& p, const QRectF& r);  // 双箭头指向右

// —— QIcon 生成（px 为图标边长，逻辑像素）——
QIcon prevPageIcon(int px);
QIcon nextPageIcon(int px);
QIcon penIcon(int px);
QIcon eraserIcon(int px);
QIcon exitIcon(int px);
QIcon penTipIcon(int px);
QIcon hardPenSampleIcon(int px);   // 笔型按钮：硬笔
QIcon softPenSampleIcon(int px);   // 笔型按钮：软笔
// 收起/展开：outwardLeft=true 表示"收起"朝屏幕左外侧（左侧栏用）；
// 右侧栏传 false，图标自动镜像（收起朝右外、展开朝左内）
QIcon collapseIcon(int px, bool outwardLeft);
QIcon expandIcon(int px, bool outwardLeft);

} // namespace icons
} // namespace lp
