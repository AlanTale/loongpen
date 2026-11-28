#!/usr/bin/env bash
# lp-softpen-render.sh —— 生成当前软笔笔迹样张（真实输入层 + 渲染线程）
# 输出：.trae/test/logs/softpen-render.png（全图）与 softpen-render-zoom.png（局部 3x）
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
OUT="$S/logs"
D=/root/softpen-render
rm -rf "$D"; mkdir -p "$D" "$OUT"

echo "=== 编译工程（取静态库）==="
cp -r "$SRC/src" "$D/src"; cp "$SRC/CMakeLists.txt" "$D/"
cmake -S "$D" -B "$D/b" -DCMAKE_BUILD_TYPE=Release >/dev/null 2>&1 \
  && cmake --build "$D/b" -j4 >/dev/null 2>&1 \
  && echo "编译 OK" || { echo "编译失败"; exit 1; }

cat > "$D/render_softpen.cpp" <<'EOF'
#include <QColor>
#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QMouseEvent>
#include <QPainter>
#include <QPointF>
#include <QRect>
#include <QThread>
#include <QVector>

#include <cmath>

#include "common/Contracts.h"
#include "ink/InkInputHandler.h"
#include "ink/InkStoreImpl.h"
#include "ink/PenSettingsImpl.h"
#include "ink/RenderWorkerImpl.h"

using namespace lp;

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);

    const QRect canvas(0, 0, 1200, 800);
    InkStoreImpl store;
    auto* settings = PenSettingsImpl::instance();
    settings->setPenKind(PenKind::Soft);
    settings->setPenWidth(8.0);
    RenderWorkerImpl worker(&store, settings);
    QThread th;
    worker.moveToThread(&th);
    th.start();
    worker.setGeometry(canvas);
    QThread::msleep(250);

    InkInputHandlerImpl handler(&store, &worker, settings);
    handler.setMode(InkMode::Pen);
    handler.setClientRect(canvas);
    handler.setDevicePixelRatio(1.0);
    handler.setPage(0);

    quint64 t = 1000;
    const qreal kX0 = 340.0, kX1 = 1060.0;

    auto moveTo = [&](qreal x, qreal y) {
        QPointF p(x, y);
        QMouseEvent mv(QEvent::MouseMove, p, p, p, Qt::NoButton, Qt::LeftButton,
                       Qt::NoModifier);
        mv.setTimestamp(t += 8);
        handler.onMouseEvent(&mv);
    };
    auto pressAt = [&](qreal x, qreal y) {
        QPointF p(x, y);
        QMouseEvent ev(QEvent::MouseButtonPress, p, p, p, Qt::LeftButton,
                       Qt::LeftButton, Qt::NoModifier);
        ev.setTimestamp(t += 8);
        handler.onMouseEvent(&ev);
    };
    auto releaseAt = [&](qreal x, qreal y) {
        QPointF p(x, y);
        QMouseEvent ev(QEvent::MouseButtonRelease, p, p, p, Qt::LeftButton,
                       Qt::NoButton, Qt::NoModifier);
        ev.setTimestamp(t += 8);
        handler.onMouseEvent(&ev);
    };

    // 1~3 恒定速度的横线：步长决定速度（事件间隔 8ms）
    auto constSpeedLine = [&](qreal y, int step) {
        pressAt(kX0, y);
        for (qreal x = kX0 + step; x <= kX1; x += step)
            moveTo(x, y);
        releaseAt(kX1, y);
    };

    // 4 一笔之内快慢交替：慢(1px) → 快(8px) → 慢(1px)
    auto varyingLine = [&](qreal y) {
        pressAt(kX0, y);
        qreal x = kX0;
        while (x < kX1) {
            const qreal u = (x - kX0) / (kX1 - kX0);
            int step = 1;
            if (u >= 0.30 && u < 0.65)
                step = 8;     // 中段快速
            else if (u >= 0.65 && u < 0.75)
                step = 3;     // 减速过渡
            x += step;
            if (x > kX1) x = kX1;
            moveTo(x, y);
        }
        releaseAt(kX1, y);
    };

    // 5 曲线 + 速度渐变：前段慢（粗）→ 中段快（细）→ 后段中速
    auto curveLine = [&](qreal yc) {
        pressAt(kX0, yc);
        qreal u = 0.0;
        while (u < 1.0) {
            qreal du = 0.0015;                 // 慢
            if (u > 0.35 && u <= 0.70)
                du = 0.014;                    // 快
            else if (u > 0.70)
                du = 0.004;                    // 中速
            u += du;
            if (u > 1.0) u = 1.0;
            const qreal x = kX0 + (kX1 - kX0) * u;
            const qreal y = yc + 70.0 * std::sin(u * 4.0 * M_PI);
            moveTo(x, y);
        }
        releaseAt(kX1, yc);
    };

    const qreal ySlow = 140, yMid = 250, yFast = 360, yVary = 500, yCurve = 640;
    constSpeedLine(ySlow, 1);
    constSpeedLine(yMid, 3);
    constSpeedLine(yFast, 8);
    varyingLine(yVary);
    curveLine(yCurve);
    QThread::msleep(1000);

    QImage ink;
    worker.withComposedImage([&ink](const QImage& img) {
        if (!img.isNull())
            ink = img.copy();
    });
    if (ink.isNull()) {
        th.quit(); th.wait();
        return 1;
    }

    // 透明页缓存合成到白底，并标注每种笔迹的书写条件
    QImage out(ink.size(), QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::white);
    {
        QPainter p(&out);
        p.drawImage(0, 0, ink);
        QFont f("DejaVu Sans");
        f.setPixelSize(15);
        p.setFont(f);
        p.setPen(QColor(70, 70, 70));
        p.drawText(20, int(ySlow) + 5, QStringLiteral(
            "SLOW  ~0.125 px/ms  (~100 px/s)"));
        p.drawText(20, int(yMid) + 5, QStringLiteral(
            "MEDIUM  ~0.375 px/ms  (~375 px/s)"));
        p.drawText(20, int(yFast) + 5, QStringLiteral(
            "FAST  ~1.00 px/ms  (~1000 px/s)"));
        p.drawText(20, int(yVary) + 5, QStringLiteral(
            "VARYING  slow -> fast -> slow"));
        p.drawText(20, int(yCurve) + 5, QStringLiteral(
            "CURVE  slow -> fast -> medium"));
        p.setPen(QColor(160, 160, 160));
        p.drawText(20, 40, QStringLiteral(
            "loongpen soft pen - actual input + render pipeline (8px base width, DPR 1)"));
        p.end();
    }
    out.save("/root/softpen-render/render.png");

    // 局部放大：快写线末端收锋（上）与曲线中段速度变化（下）
    QImage zoom(out.size(), QImage::Format_ARGB32_Premultiplied);
    zoom.fill(Qt::white);
    {
        QPainter p(&zoom);
        p.drawImage(QRect(0, 0, 1200, 260), out, QRect(880, 300, 240, 120));   // 3x
        p.drawImage(QRect(0, 270, 1200, 260), out, QRect(560, 570, 240, 120));
        p.setPen(QColor(150, 150, 150));
        QFont f("DejaVu Sans");
        f.setPixelSize(13);
        p.setFont(f);
        p.drawText(10, 24, QStringLiteral("zoom 3x: end of FAST line (taper)"));
        p.drawText(10, 294, QStringLiteral("zoom 3x: CURVE middle (speed change)"));
        p.end();
    }
    zoom.save("/root/softpen-render/zoom.png");

    th.quit();
    th.wait();
    return 0;
}
EOF

echo ""
echo "=== 运行软笔样张渲染 ==="
QTINC=/usr/include/x86_64-linux-gnu/qt6
MOCBIN=$(ls /usr/lib/qt6/libexec/moc /usr/lib/x86_64-linux-gnu/qt6/libexec/moc 2>/dev/null | head -1)
[ -n "$MOCBIN" ] || { echo "找不到 moc"; exit 1; }
"$MOCBIN" "$SRC/src/common/Contracts.h" -o "$D/moc_Contracts.cpp" || { echo "moc 生成失败"; exit 1; }

g++ -std=c++17 -fPIC -O1 "$D/render_softpen.cpp" "$D/moc_Contracts.cpp" \
    -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" -I"$QTINC/QtGui" \
    "$D/b/src/ink/liblpink.a" \
    -lQt6Core -lQt6Gui -lpthread \
    -o "$D/render_softpen" 2>&1 | head -20
[ -x "$D/render_softpen" ] || { echo "样张程序编译失败"; exit 1; }

QT_QPA_PLATFORM=offscreen "$D/render_softpen" || { echo "样张渲染失败"; exit 1; }
cp "$D/render.png" "$OUT/softpen-render.png"
cp "$D/zoom.png" "$OUT/softpen-render-zoom.png"
echo "全图: $OUT/softpen-render.png"
echo "放大: $OUT/softpen-render-zoom.png"
