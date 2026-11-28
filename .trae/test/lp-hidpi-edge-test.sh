#!/usr/bin/env bash
# lp-hidpi-edge-test.sh —— HiDPI 笔迹边缘质量回归
#
# 背景：页缓存是物理像素，叠加窗口按逻辑坐标绘制。DPR≠1 时若直接按逻辑矩形
# drawImage，Qt 会重采样，而 SmoothPixmapTransform 默认关闭 → 最近邻整点取样
# 把抗锯齿边缘的半透明像素整粒丢弃，笔迹外缘退化为硬阶梯（"像素方块"）。
#
# R1 叠加窗口的实际绘制路径必须保留边缘覆盖率像素（alpha ∈ (0,255)）
# R2 同一页缓存经"修复前的绘制逻辑"（最近邻重采样）后覆盖率显著劣化
#    —— 证明该回归确实能捕捉到问题，而不是空断言
# R3 抓图尺寸为逻辑尺寸 × DPR（物理像素 1:1 搬运，不放大不缩小）
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
OUT="$S/logs"
D=/root/hidpi-edge
rm -rf "$D"; mkdir -p "$D" "$OUT"

echo "=== 编译工程（取静态库）==="
cp -r "$SRC/src" "$D/src"; cp "$SRC/CMakeLists.txt" "$D/"
cmake -S "$D" -B "$D/b" -DCMAKE_BUILD_TYPE=Release >/dev/null 2>&1 \
  && cmake --build "$D/b" -j"$(nproc)" >/dev/null 2>&1 \
  && echo "编译 OK" || { echo "编译失败"; exit 1; }
[ -f "$D/b/src/x11/liblpx11.a" ] || { echo "缺少 liblpx11.a（x11 模块未编译）"; exit 1; }

cat > "$D/test_hidpi_edge.cpp" <<'EOF'
#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QImage>
#include <QPainter>
#include <QPaintEvent>
#include <QPixmap>
#include <QRegion>
#include <QScreen>
#include <QThread>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "common/Contracts.h"
#include "ink/InkStoreImpl.h"
#include "ink/PenSettingsImpl.h"
#include "ink/RenderWorkerImpl.h"
#include "x11/OverlayWindow.h"

using namespace lp;

static int g_fail = 0;
static void check(bool cond, const char* what)
{
    std::printf("%s %s\n", cond ? "[OK]" : "[NG]", what);
    if (!cond) ++g_fail;
}

// 边缘覆盖率像素：alpha 处于 (0,255) —— 抗锯齿的直接证据
static int partialAlpha(const QImage& img)
{
    int n = 0;
    for (int y = 0; y < img.height(); ++y)
        for (int x = 0; x < img.width(); ++x) {
            const int a = qAlpha(img.pixel(x, y));
            if (a > 0 && a < 255)
                ++n;
        }
    return n;
}

// 对照：复刻修复前的绘制逻辑（按逻辑矩形 drawImage → 最近邻重采样）
class LegacyOverlay : public QWidget
{
public:
    QImage m_img;
protected:
    void paintEvent(QPaintEvent* ev) override
    {
        QPainter p(this);
        if (m_img.isNull())
            return;
        const QRectF target(ev->rect());
        const qreal sx = m_img.width() / qreal(qMax(1, width()));
        const qreal sy = m_img.height() / qreal(qMax(1, height()));
        QRectF source(target.x() * sx, target.y() * sy,
                      target.width() * sx, target.height() * sy);
        source = source.adjusted(-1.0, -1.0, 1.0, 1.0).intersected(QRectF(m_img.rect()));
        if (source.isEmpty())
            return;
        p.drawImage(target, m_img, source);
    }
};

// 以"逻辑尺寸 × DPR"的物理像素目标渲染控件，等价于 HiDPI 屏幕上的真实出场
static QImage renderWidget(QWidget* w, int logicalW, int logicalH, qreal dpr)
{
    QImage out(int(std::round(logicalW * dpr)), int(std::round(logicalH * dpr)),
               QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    out.setDevicePixelRatio(dpr);
    QPainter p(&out);
    w->render(&p);
    p.end();
    return out;
}

// 只渲染 widget 的指定逻辑区域：模拟 regionDamaged → update(region) 局部重绘
static QImage renderWidgetRegion(QWidget* w, int logicalW, int logicalH, qreal dpr,
                                 const QRect& region)
{
    QImage out(int(std::round(logicalW * dpr)), int(std::round(logicalH * dpr)),
               QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    out.setDevicePixelRatio(dpr);
    QPainter p(&out);
    w->render(&p, QPoint(0, 0), QRegion(region));
    p.end();
    return out;
}

int main(int argc, char** argv)
{
    // 必须在 QApplication 之前：模拟 HiDPI 屏（缩放比例由命令行指定）
    const double scale = (argc > 1) ? std::atof(argv[1]) : 2.0;
    qputenv("QT_SCALE_FACTOR", QByteArray::number(scale));
    QApplication app(argc, argv);

    const qreal expectDpr = QGuiApplication::primaryScreen()->devicePixelRatio();

    InkStoreImpl store;
    auto* settings = PenSettingsImpl::instance();
    settings->setPenWidth(6.0);
    RenderWorkerImpl worker(&store, settings);
    QThread th;
    worker.moveToThread(&th);
    th.start();

    const QRect client(0, 0, 240, 160);
    worker.setDevicePixelRatio(expectDpr);
    worker.setGeometry(client);
    QThread::msleep(300);

    // 一条 45° 斜线：斜边是最近邻重采样最容易暴露"像素方块"的位置
    RenderTask seg{};
    seg.type = RenderTaskType::AddSegment;
    seg.pageIndex = 0;
    seg.color = QColor(0xE6, 0x00, 0x00);
    seg.baseWidth = 6.0;
    for (int i = 0; i <= 40; ++i) {
        const qreal t = i / 40.0;
        seg.points.append(InkPoint{QPointF(0.10 + 0.48 * t, 0.18 + 0.55 * t), 1.0});
    }
    worker.submit(seg);
    QThread::msleep(400);

    QImage composed;
    worker.withComposedImage([&composed](const QImage& im) {
        if (!im.isNull())
            composed = im.copy();
    });
    check(!composed.isNull() && !composed.size().isEmpty(), "页缓存非空");

    OverlayWindow ov;
    ov.setComposePainter([&worker](const std::function<void(const QImage&)>& cb) {
        worker.withComposedImage(cb);
    });
    ov.followGeometry(client);
    QCoreApplication::processEvents();

    const qreal dpr = ov.devicePixelRatioF();
    std::printf("    QT_SCALE_FACTOR=%.2f 屏幕 DPR=%.2f 窗口 DPR=%.2f 页缓存=%dx%d\n",
                scale, expectDpr, dpr, composed.width(), composed.height());
    if (std::fabs(dpr - scale) > 0.05 || std::fabs(expectDpr - dpr) > 0.01) {
        std::printf("SKIP: 当前平台未按 QT_SCALE_FACTOR=%.2f 应用缩放（窗口 DPR=%.2f）\n",
                    scale, dpr);
        th.quit(); th.wait();
        return 0;
    }

    const QImage shot = renderWidget(&ov, client.width(), client.height(), dpr);

    LegacyOverlay legacy;
    legacy.m_img = composed;
    legacy.resize(client.size());
    const QImage legacyShot = renderWidget(&legacy, client.width(), client.height(), dpr);

    const int fixedPartial = partialAlpha(shot);
    const int legacyPartial = partialAlpha(legacyShot);
    std::printf("    边缘覆盖率像素：修复后=%d 旧逻辑(最近邻)=%d\n",
                fixedPartial, legacyPartial);

    // 局部脏区路径：实时书写/擦除走 update(region)，源区域换算若漏列或错位，
    // 笔迹会碎块/偏移，必须与整窗重绘逐像素一致
    const QRect dirtyLogical(70, 40, 90, 60);
    const QImage partial = renderWidgetRegion(&ov, client.width(), client.height(),
                                              dpr, dirtyLogical);
    const int rx = int(std::round(dirtyLogical.x() * dpr));
    const int ry = int(std::round(dirtyLogical.y() * dpr));
    const int rw = int(std::round(dirtyLogical.width() * dpr));
    const int rh = int(std::round(dirtyLogical.height() * dpr));
    int diff = 0, outside = 0;
    for (int y = 0; y < partial.height(); ++y) {
        for (int x = 0; x < partial.width(); ++x) {
            if (x < rw && y < rh) {
                if (shot.pixel(rx + x, ry + y) != partial.pixel(x, y))
                    ++diff;
            } else if (qAlpha(partial.pixel(x, y)) != 0) {
                ++outside;
            }
        }
    }
    std::printf("    局部脏区重绘：与整窗差异像素=%d 区域外越界像素=%d\n", diff, outside);

    check(shot.width() == int(std::round(client.width() * dpr)),
          "R3 抓图为逻辑尺寸 × DPR（物理像素 1:1 搬运）");
    check(fixedPartial > 150, "R1 叠加窗口保留笔迹边缘抗锯齿覆盖率");
    // 旧逻辑把源区外扩 1px 后仍缩回脏区：即使 DPR=1 也是一次非 1:1 重采样，
    // 最近邻取样把覆盖率像素丢光（实测各档 DPR 均为 0）
    check(legacyPartial < fixedPartial / 4,
          "R2 旧逻辑（源区外扩后被缩回脏区，最近邻采样）丢掉了覆盖率，回归可捕捉");
    check(diff == 0, "R4 局部脏区重绘与整窗重绘逐像素一致（无错位/漏列）");
    check(outside == 0, "R5 局部脏区重绘不越界（clip 正确）");

    shot.save("/root/hidpi-edge/fixed.png");
    legacyShot.save("/root/hidpi-edge/legacy.png");
    partial.save("/root/hidpi-edge/partial.png");

    th.quit();
    th.wait();
    std::printf("RESULT: %s\n", g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
EOF

echo ""
echo "=== 编译并运行 HiDPI 边缘回归 ==="
QTINC=/usr/include/x86_64-linux-gnu/qt6
MOCBIN=$(ls /usr/lib/qt6/libexec/moc /usr/lib/x86_64-linux-gnu/qt6/libexec/moc 2>/dev/null | head -1)
[ -n "$MOCBIN" ] || { echo "找不到 moc"; exit 1; }
"$MOCBIN" "$SRC/src/common/Contracts.h" -o "$D/moc_Contracts.cpp" \
  || { echo "moc 生成失败"; exit 1; }

g++ -std=c++17 -fPIC -O1 "$D/test_hidpi_edge.cpp" "$D/moc_Contracts.cpp" \
    -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" -I"$QTINC/QtGui" -I"$QTINC/QtWidgets" \
    "$D/b/src/x11/liblpx11.a" "$D/b/src/ink/liblpink.a" \
    -lQt6Widgets -lQt6Gui -lQt6Core -lX11 -lxcb -lXext -lpthread \
    -o "$D/test_hidpi_edge" 2>&1 | head -20
[ -x "$D/test_hidpi_edge" ] || { echo "回归测试编译失败"; exit 1; }

RC=0
# 覆盖 100% / 150% / 200% 三档：非整数缩放是脏区取整与尺寸换算最易出错的情形
for s in 1 1.5 2; do
    echo ""
    echo "--- QT_SCALE_FACTOR=${s} ---"
    QT_QPA_PLATFORM=offscreen "$D/test_hidpi_edge" "$s" || RC=1
done
cp "$D/fixed.png" "$OUT/hidpi-edge-fixed.png" 2>/dev/null || true
cp "$D/legacy.png" "$OUT/hidpi-edge-legacy.png" 2>/dev/null || true
echo ""
echo "样张: $OUT/hidpi-edge-fixed.png（修复后） / $OUT/hidpi-edge-legacy.png（旧逻辑）"
exit $RC
