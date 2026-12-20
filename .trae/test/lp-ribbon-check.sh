#!/usr/bin/env bash
# lp-ribbon-check.sh —— 笔迹渲染质量回归
#   R1 变宽笔迹（ribbon 路径）内部不得出现镂空（WindingFill 绕向一致性）
#   R2 笔画边缘必须有抗锯齿过渡像素（0<alpha<255）
#   R3 直线段在恒定压感下各处线宽一致（不再逐段圆帽串珠）
#   R4 原始点抑抖滤波 + 贝塞尔拟合后，笔迹径向抖动显著小于输入抖动
# 同时输出渲染样张 .trae/test/logs/ribbon-check.png 供人工目检（左：未滤波输入，右：整条管线）
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
OUT="$S/logs"
D=/root/ribbon-check
rm -rf "$D"; mkdir -p "$D" "$OUT"

echo "=== 编译工程（取静态库）==="
cp -r "$SRC/src" "$D/src"; cp "$SRC/CMakeLists.txt" "$D/"
cmake -S "$D" -B "$D/b" -DCMAKE_BUILD_TYPE=Release >/dev/null 2>&1 \
  && cmake --build "$D/b" -j"$(nproc)" >/dev/null 2>&1 \
  && echo "编译 OK" || { echo "编译失败"; exit 1; }

cat > "$D/test_render.cpp" <<'EOF'
#include <QColor>
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QMouseEvent>
#include <QPointF>
#include <QRect>
#include <QThread>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "common/Contracts.h"
#include "ink/InkInputHandler.h"
#include "ink/InkStoreImpl.h"
#include "ink/PenSettingsImpl.h"
#include "ink/RenderWorkerImpl.h"

using namespace lp;

static int g_fail = 0;
static void check(bool cond, const char* what)
{
    std::printf("%s %s\n", cond ? "[OK]" : "[NG]", what);
    if (!cond) ++g_fail;
}

static QPointF circlePoint(const QPointF& c, qreal r, qreal t, qreal jitterAmp)
{
    const qreal j = jitterAmp * std::sin(t * 37.0);
    return QPointF(c.x() + (r + j) * std::cos(t), c.y() + (r + j) * std::sin(t));
}

// 笔迹点列相对理想圆的径向偏差 RMS（物理px）：越小越平滑
static qreal radialRms(const QVector<InkPoint>& pts, const QPointF& c, qreal r,
                       const QSizeF& phys)
{
    if (pts.isEmpty())
        return -1.0;
    qreal acc = 0.0;
    for (const InkPoint& ip : pts) {
        const QPointF p(ip.pos.x() * phys.width(), ip.pos.y() * phys.height());
        const qreal d = std::hypot(p.x() - c.x(), p.y() - c.y()) - r;
        acc += d * d;
    }
    return std::sqrt(acc / pts.size());
}

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    InkStoreImpl store;
    auto* settings = PenSettingsImpl::instance();
    settings->setPenWidth(8.0);
    RenderWorkerImpl worker(&store, settings);
    QThread th;
    worker.moveToThread(&th);
    th.start();

    const QSizeF phys(400, 300);
    worker.setGeometry(QRect(0, 0, 400, 300));
    QThread::msleep(250);

    // ---- 左：未滤波的抖动输入（同一渲染器，用于对比抑抖效果）----
    // 必须放在 PageSwitch 之后提交：PageSwitch 从矢量重建当前页，
    // 未入库的临时笔迹会被清掉
    QVector<InkPoint> rawPts;
    const QPointF rawC(100, 120);
    const qreal R = 50.0, AMP = 1.2;
    for (int i = 0; i <= 100; ++i) {
        const qreal t = 2.0 * M_PI * i / 100.0;
        const QPointF p = circlePoint(rawC, R, t, AMP);
        rawPts.append(InkPoint{QPointF(p.x() / 400.0, p.y() / 300.0), 1.0});
    }

    // ---- 右：同样的抖动经 InkInputHandler（低通滤波 + 贝塞尔）整条管线 ----
    InkInputHandlerImpl handler(&store, &worker, settings);
    handler.setMode(InkMode::Pen);
    handler.setClientRect(QRect(0, 0, 400, 300));
    handler.setDevicePixelRatio(1.0);
    handler.setPage(0);

    const QPointF c(290, 120);
    QPointF press = circlePoint(c, R, 0.0, AMP);
    QMouseEvent pressEv(QEvent::MouseButtonPress, QPointF(press.x(), press.y()),
                        QPointF(press.x(), press.y()), Qt::LeftButton, Qt::LeftButton,
                        Qt::NoModifier);
    handler.onMouseEvent(&pressEv);
    for (int i = 1; i <= 100; ++i) {
        const qreal t = 2.0 * M_PI * i / 100.0;
        const QPointF p = circlePoint(c, R, t, AMP);
        QMouseEvent mv(QEvent::MouseMove, QPointF(p.x(), p.y()), QPointF(p.x(), p.y()),
                       Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        handler.onMouseEvent(&mv);
    }
    QPointF rel = circlePoint(c, R, 2.0 * M_PI, AMP);
    QMouseEvent relEv(QEvent::MouseButtonRelease, QPointF(rel.x(), rel.y()),
                      QPointF(rel.x(), rel.y()), Qt::LeftButton, Qt::NoButton,
                      Qt::NoModifier);
    handler.onMouseEvent(&relEv);

    // 同一支笔再画一条水平直线（事件按 3px 步进 → 多个 chunk）：
    // 用于对比"实时逐段合成"与"翻页后整笔一次重绘"的边缘覆盖率。
    // 刻意放在半像素高度（200.5）：边缘出现真实抗锯齿覆盖率，
    // 若 chunk 交叠处重复叠加覆盖，差异会在此暴露
    QMouseEvent lp(QEvent::MouseButtonPress, QPointF(60, 200.5), QPointF(60, 200.5),
                   Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    handler.onMouseEvent(&lp);
    for (int x = 63; x <= 340; x += 3) {
        QMouseEvent mv(QEvent::MouseMove, QPointF(x, 200.5), QPointF(x, 200.5),
                       Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        handler.onMouseEvent(&mv);
    }
    QMouseEvent lr(QEvent::MouseButtonRelease, QPointF(340, 200.5), QPointF(340, 200.5),
                   Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    handler.onMouseEvent(&lr);
    QThread::msleep(400);

    QImage live;
    worker.withComposedImage([&live](const QImage& img) {
        if (!img.isNull())
            live = img.copy();
    });

    // 翻页重建：确认入库矢量与实时像素同源（重建后形状一致）
    RenderTask ps{};
    ps.type = RenderTaskType::PageSwitch;
    ps.pageIndex = 0;
    worker.submit(ps);
    QThread::msleep(500);

    QImage rebuilt;
    worker.withComposedImage([&rebuilt](const QImage& img) {
        if (!img.isNull())
            rebuilt = img.copy();
    });

    // ---- R5：实时逐 chunk 合成 vs 整笔一次重绘，边缘覆盖率应基本一致 ----
    // 若每个 chunk 交叠处的抗锯齿边缘重复叠加，实时图会在关节处出现周期性深点
    int maxDelta = 0, sumDelta = 0, cols = 0;
    if (!live.isNull() && !rebuilt.isNull()) {
        for (int x = 70; x <= 330; ++x) {
            int a = 0, b = 0;
            for (int y = 186; y <= 214; ++y) {
                a += qAlpha(live.pixel(x, y));
                b += qAlpha(rebuilt.pixel(x, y));
            }
            const int d = a > b ? a - b : b - a;
            if (d > maxDelta) maxDelta = d;
            sumDelta += d;
            ++cols;
        }
    }
    std::printf("    实时/重绘 边缘覆盖率差异：max=%d 平均=%.1f\n",
                maxDelta, cols ? double(sumDelta) / cols : 0.0);
    if (!live.isNull() && !rebuilt.isNull()) {
        live.copy(QRect(100, 192, 60, 20))
                .scaled(60 * 8, 20 * 8, Qt::IgnoreAspectRatio, Qt::FastTransformation)
                .save("/root/ribbon-check/live.png");
        rebuilt.copy(QRect(100, 192, 60, 20))
                .scaled(60 * 8, 20 * 8, Qt::IgnoreAspectRatio, Qt::FastTransformation)
                .save("/root/ribbon-check/rebuilt.png");
    }
    check(maxDelta <= 64, "R5 实时合成与整笔重绘边缘一致（无周期性叠加）");

    // ---- R6：变宽（压感）笔迹的梯形并集不得镂空，且宽度随压感变化 ----
    RenderTask var{};
    var.type = RenderTaskType::AddSegment;
    var.pageIndex = 0;
    var.color = QColor(0xE6, 0x00, 0x00);
    var.baseWidth = 8.0;
    for (int i = 0; i <= 60; ++i) {
        // 权重 0.5 → 1.0 递增：这是产品实际会出现的范围（软笔回锋末点 0.5，
        // 行笔/硬笔 1.0）。0.5 以下是渲染层画质下限，产品不会产生。
        const qreal p = 0.5 + 0.5 * i / 60.0;
        var.points.append(InkPoint{QPointF((60.0 + i * 2.3) / 400.0, 230.0 / 300.0), p});
    }
    worker.submit(var);
    QThread::msleep(300);

    QImage varImg;
    worker.withComposedImage([&varImg](const QImage& img) {
        if (!img.isNull())
            varImg = img.copy();
    });
    int holesVar = 0;
    for (int x = 64; x <= 196; ++x) {
        if (qAlpha(varImg.pixel(x, 230)) < 250)
            ++holesVar;
    }
    auto columnHeight = [&varImg](int x) {
        int h = 0;
        for (int y = 215; y <= 245; ++y)
            if (qAlpha(varImg.pixel(x, y)) > 128)
                ++h;
        return h;
    };
    const int hThin = columnHeight(70), hThick = columnHeight(190);
    std::printf("    变宽笔迹：中心轴镂空=%d 细端高=%d 粗端高=%d\n", holesVar, hThin, hThick);
    check(holesVar == 0 && hThick > hThin + 2, "R6 变宽笔迹无镂空且宽度随压感增大");

    // 补画：左侧未滤波抖动圆圈（对比用） + 水平直线（线宽/镂空断言用）
    RenderTask raw{};
    raw.type = RenderTaskType::AddSegment;
    raw.pageIndex = 0;
    raw.points = rawPts;
    raw.color = QColor(0xE6, 0x00, 0x00);
    raw.baseWidth = 8.0;
    worker.submit(raw);

    RenderTask line{};
    line.type = RenderTaskType::AddSegment;
    line.pageIndex = 0;
    line.points.append(InkPoint{QPointF(40.0 / 400.0, 260.0 / 300.0), 1.0});
    line.points.append(InkPoint{QPointF(360.0 / 400.0, 260.0 / 300.0), 1.0});
    line.color = QColor(0xE6, 0x00, 0x00);
    line.baseWidth = 8.0;
    worker.submit(line);
    QThread::msleep(400);

    QImage snapshot;
    worker.withComposedImage([&snapshot](const QImage& img) {
        if (!img.isNull())
            snapshot = img.copy();
    });
    check(!snapshot.isNull(), "合成图非空");
    if (snapshot.isNull()) {
        th.quit(); th.wait();
        return 1;
    }
    snapshot.save("/root/ribbon-check/out.png");
    // 4 倍放大样张：看边缘抗锯齿与串珠
    snapshot.copy(QRect(30, 60, 340, 230))
            .scaled(340 * 4, 230 * 4, Qt::IgnoreAspectRatio, Qt::FastTransformation)
            .save("/root/ribbon-check/zoom.png");

    // ---- R1：直线段中心轴不得镂空（WindingFill 绕向一致）----
    int holes = 0;
    for (int x = 42; x <= 358; ++x) {
        if (qAlpha(snapshot.pixel(x, 260)) < 250)
            ++holes;
    }
    std::printf("    直线段中心轴镂空像素=%d\n", holes);
    check(holes == 0, "R1 直线段内部无镂空");

    // ---- R2：边缘存在部分覆盖率像素（抗锯齿）----
    int partial = 0;
    for (int y = 0; y < snapshot.height(); ++y) {
        for (int x = 0; x < snapshot.width(); ++x) {
            const int a = qAlpha(snapshot.pixel(x, y));
            if (a > 0 && a < 250)
                ++partial;
        }
    }
    std::printf("    半透明过渡像素=%d\n", partial);
    check(partial > 200, "R2 边缘已抗锯齿（存在过渡像素）");

    // ---- R3：恒定压感下直线各列覆盖高度一致（无线宽串珠）----
    int minH = 1 << 30, maxH = 0;
    for (int x = 60; x <= 340; x += 7) {
        int h = 0;
        for (int y = 240; y <= 280; ++y) {
            if (qAlpha(snapshot.pixel(x, y)) > 128)
                ++h;
        }
        if (h < minH) minH = h;
        if (h > maxH) maxH = h;
    }
    std::printf("    直线列覆盖高度 min=%d max=%d\n", minH, maxH);
    check(minH == maxH && minH >= 7, "R3 恒定压感下线宽一致");

    // ---- R4：整条管线的径向抖动显著小于输入抖动 ----
    const QVector<Stroke> strokes = store.pageStrokes(0);
    check(strokes.size() == 2, "R4 整条管线入库 2 条笔迹（圆 + 直线）");
    const bool hasCircle = !strokes.isEmpty() && strokes.front().points.size() > 10;
    const qreal rms = hasCircle ? radialRms(strokes.front().points, c, R, phys) : -1.0;
    const qreal rawRms = radialRms(rawPts, rawC, R, phys);
    std::printf("    径向偏差RMS：原始输入=%.2fpx 整条管线=%.2fpx\n", rawRms, rms);
    check(rms > 0.0 && rms < rawRms * 0.7, "R4 抑抖滤波显著降低了笔迹抖动");

    // ---- R7（信息项）：渲染线程书写吞吐 ----
    // 每段 4 个点（贴近真实事件块），统计从投递到全部脏区返回的耗时
    int damages = 0;
    QObject::connect(&worker, &RenderWorker::regionDamaged,
                     [&damages](const QRegion&) { ++damages; });
    constexpr int kN = 1000;
    QElapsedTimer timer;
    timer.start();
    for (int i = 0; i < kN; ++i) {
        RenderTask seg{};
        seg.type = RenderTaskType::AddSegment;
        seg.pageIndex = 0;
        const qreal x = 40.0 + (i % 300);
        const qreal y = 230.0 + 20.0 * std::sin(i * 0.2);
        for (int k = 0; k < 4; ++k)
            seg.points.append(InkPoint{QPointF((x + k * 1.5) / 400.0, (y + k * 0.5) / 300.0), 1.0});
        seg.color = QColor(0xE6, 0x00, 0x00);
        seg.baseWidth = 4.0;
        worker.submit(seg);
    }
    while (damages < kN && timer.elapsed() < 10000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    const double secs = std::max(0.001, timer.elapsed() / 1000.0);
    std::printf("    渲染吞吐：%d 段耗时 %.0fms → %.0f 段/秒\n",
                kN, secs * 1000.0, kN / secs);

    // ---- R8（信息项）：整页重建耗时（翻页/擦除局部重绘都依赖这条路径）----
    QVector<Stroke> heavy;
    for (int s = 0; s < 30; ++s) {
        Stroke st;
        st.baseWidth = 4.0;
        st.color = QColor(0xE6, 0x00, 0x00);
        for (int i = 0; i < 200; ++i) {
            const qreal t = 0.03 * i + s;
            st.points.append(InkPoint{QPointF(0.5 + 0.35 * std::cos(t) / 3.0,
                                              0.5 + 0.35 * std::sin(t) / 3.0), 1.0});
        }
        heavy.append(st);
    }
    store.replacePage(1, heavy);
    damages = 0;
    RenderTask toHeavy{};
    toHeavy.type = RenderTaskType::PageSwitch;
    toHeavy.pageIndex = 1;
    timer.restart();
    worker.submit(toHeavy);
    while (damages < 1 && timer.elapsed() < 10000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    std::printf("    整页重建：30 笔 × 200 点 耗时 %.0fms\n", double(timer.elapsed()));

    // ---- R9：变宽段用【外公切线】轮廓（共享切点，不出现垂直法线梯形的外凸折角）----
    // 两端点半线宽 4px / 2px、圆心距 4px → 公切线倾角 30°：垂直法线梯形的
    // 侧边中点比公切线外凸约 0.9px，在像素 (102,97) 产生明显覆盖率；公切线为 0。
    damages = 0;
    RenderTask toClean{};
    toClean.type = RenderTaskType::PageSwitch;
    toClean.pageIndex = 2;
    timer.restart();
    worker.submit(toClean);
    while (damages < 1 && timer.elapsed() < 3000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    RenderTask taper{};
    taper.type = RenderTaskType::AddSegment;
    taper.pageIndex = 2;
    taper.points.append(InkPoint{QPointF(100.0 / 400.0, 100.5 / 300.0), 1.0});
    taper.points.append(InkPoint{QPointF(104.0 / 400.0, 100.5 / 300.0), 0.5});
    taper.color = QColor(0xE6, 0x00, 0x00);
    taper.baseWidth = 8.0;

    // ---- R10：低分屏（DPR=1）斜边覆盖率平滑（2x 超采样离屏绘制 + 盒式下采样）----
    RenderTask diag{};
    diag.type = RenderTaskType::AddSegment;
    diag.pageIndex = 2;
    diag.points.append(InkPoint{QPointF(20.0 / 400.0, 170.3 / 300.0), 1.0});
    diag.points.append(InkPoint{QPointF(380.0 / 400.0, 210.7 / 300.0), 1.0});
    diag.color = QColor(0xE6, 0x00, 0x00);
    diag.baseWidth = 8.0;

    damages = 0;
    worker.submit(taper);
    worker.submit(diag);
    timer.restart();
    while (damages < 2 && timer.elapsed() < 3000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }

    QImage edgeImg;
    worker.withComposedImage([&edgeImg](const QImage& img) {
        if (!img.isNull())
            edgeImg = img.copy();
    });
    const int bulge = qAlpha(edgeImg.pixel(102, 97));
    const int core = qAlpha(edgeImg.pixel(102, 100));
    std::printf("    公切线变宽段：外缘鼓包像素(102,97)=%d 中心实心(102,100)=%d\n",
                bulge, core);
    check(bulge <= 8 && core >= 250, "R9 变宽段公切线轮廓无外凸折角");

    QVector<double> colSum;
    int partialDiag = 0;
    for (int x = 60; x <= 340; ++x) {
        int s = 0;
        for (int y = 160; y <= 240; ++y) {
            const int a = qAlpha(edgeImg.pixel(x, y));
            s += a;
            if (a > 0 && a < 250)
                ++partialDiag;
        }
        colSum.append(s / 255.0);
    }
    double rough = 0.0;
    for (int i = 1; i + 1 < colSum.size(); ++i)
        rough += qAbs(colSum[i + 1] - 2.0 * colSum[i] + colSum[i - 1]);
    std::printf("    低分屏斜边：过渡像素=%d 列覆盖二阶差分能量=%.2f\n", partialDiag, rough);
    check(rough < 6.0 && partialDiag > 420, "R10 低分屏（DPR=1）2x 超采样边缘平滑");

    th.quit();
    th.wait();
    std::printf("RESULT: %s\n", g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
EOF

echo ""
echo "=== 编译并运行渲染质量测试 ==="
QTINC=/usr/include/x86_64-linux-gnu/qt6
MOCBIN=$(ls /usr/lib/qt6/libexec/moc /usr/lib/x86_64-linux-gnu/qt6/libexec/moc 2>/dev/null | head -1)
[ -n "$MOCBIN" ] || { echo "找不到 moc"; exit 1; }
"$MOCBIN" "$SRC/src/common/Contracts.h" -o "$D/moc_Contracts.cpp" || { echo "moc 生成失败"; exit 1; }

g++ -std=c++17 -fPIC -O1 "$D/test_render.cpp" "$D/moc_Contracts.cpp" \
    -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" -I"$QTINC/QtGui" \
    "$D/b/src/ink/liblpink.a" \
    -lQt6Core -lQt6Gui -lpthread \
    -o "$D/test_render" 2>&1 | head -20
[ -x "$D/test_render" ] || { echo "渲染质量测试编译失败"; exit 1; }

QT_QPA_PLATFORM=offscreen "$D/test_render" || true
cp "$D/out.png" "$OUT/ribbon-check.png" 2>/dev/null || true
cp "$D/zoom.png" "$OUT/ribbon-check-zoom.png" 2>/dev/null || true
cp "$D/live.png" "$OUT/ribbon-live-edge.png" 2>/dev/null || true
cp "$D/rebuilt.png" "$OUT/ribbon-rebuilt-edge.png" 2>/dev/null || true
echo ""
echo "样张: $OUT/ribbon-check.png  （4倍放大：$OUT/ribbon-check-zoom.png）"
