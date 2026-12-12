#!/usr/bin/env bash
# lp-softpen-profile.sh —— 软笔剖面回归（恒宽行笔 + 末尾时间窗回锋）
#   鸿合 HHStrokesVaryWidthBackwardTime（笔型 2）：
#   S1  行笔宽度恒为满宽（与速度无关）
#   S2  末尾收锋：快写尾长（100ms 行程长）、慢写尾短
#   S1b 起笔圆直径 0.2W（startCreate 半径 W/10）
#   S4  末点权重 0.5（半宽圆头）、行笔权重 1.0
#   S4b 收窄段长度随末尾速度增大
#   S5  实时合成与翻页重建的列 alpha 一致（实时像素 = 入库矢量）
#   S10 末尾停留不收锋（钝圆头，对应实物图三）
# 同时输出样张 .trae/test/logs/softpen-profile.png 供人工目检
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
OUT="$S/logs"
D=/root/softpen-profile
rm -rf "$D"; mkdir -p "$D" "$OUT"

echo "=== 编译工程（取静态库）==="
cp -r "$SRC/src" "$D/src"; cp "$SRC/CMakeLists.txt" "$D/"
cmake -S "$D" -B "$D/b" -DCMAKE_BUILD_TYPE=Release >/dev/null 2>&1 \
  && cmake --build "$D/b" -j4 >/dev/null 2>&1 \
  && echo "编译 OK" || { echo "编译失败"; exit 1; }

cat > "$D/test_softpen.cpp" <<'EOF'
#include <QColor>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QImage>
#include <QMouseEvent>
#include <QPointF>
#include <QRect>
#include <QThread>
#include <QVector>

#include <cmath>
#include <cstdio>

#include "common/Contracts.h"
#include "ink/InkInputHandler.h"
#include "ink/InkStoreImpl.h"
#include "ink/PenSettingsImpl.h"
#include "ink/RenderWorkerImpl.h"

using namespace lp;

static int g_fail = 0;
static void check(bool cond, const char* what, const char* detail = "")
{
    std::printf("%s %s %s\n", cond ? "[OK]" : "[NG]", what, detail);
    if (!cond) ++g_fail;
}

// 某列在中心线 ±20px 内的不透明覆盖高度（>50% 覆盖视为墨迹）
static int colHeight(const QImage& img, int x, int yc)
{
    int h = 0;
    for (int y = yc - 20; y <= yc + 20; ++y) {
        if (y >= 0 && y < img.height() && qAlpha(img.pixel(x, y)) > 128)
            ++h;
    }
    return h;
}

static double meanHeight(const QImage& img, int x0, int x1, int yc)
{
    if (x1 < x0)
        return 0.0;
    int sum = 0;
    for (int x = x0; x <= x1; ++x)
        sum += colHeight(img, x, yc);
    return double(sum) / double(x1 - x0 + 1);
}

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    InkStoreImpl store;
    auto* settings = PenSettingsImpl::instance();
    settings->setPenKind(PenKind::Soft);   // 本回归只测软笔
    settings->setPenWidth(8.0);
    RenderWorkerImpl worker(&store, settings);
    QThread th;
    worker.moveToThread(&th);
    th.start();

    // 客户区按真实放映分辨率（1920x1080）：速度阈值按对角线归一化，
    // 小画布会把任何鼠标步长都判成"快写"，测不出速度差异。
    worker.setGeometry(QRect(0, 0, 1920, 1080));
    QThread::msleep(200);

    InkInputHandlerImpl handler(&store, &worker, settings);
    handler.setMode(InkMode::Pen);
    handler.setClientRect(QRect(0, 0, 1920, 1080));
    handler.setDevicePixelRatio(1.0);
    handler.setPage(0);

    // 每条笔迹显式给 8ms 事件间隔：速度 = 步长 / 8ms，与真实触摸事件率一致。
    // （不设时间戳时输入层走名义 8ms 兜底，但手工构造的事件对象本身可能带
    //   平台时间戳，同步循环会让 dt 退化成 1ms，速度被算成"极快"。）
    quint64 t = 1000;
    auto drawLine = [&](int y, int step) {
        QPointF p0(100, y + 0.5);
        QMouseEvent press(QEvent::MouseButtonPress, p0, p0, p0, Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        press.setTimestamp(++t);
        handler.onMouseEvent(&press);
        for (int x = 100 + step; x <= 1800; x += step) {
            QPointF p(x, y + 0.5);
            QMouseEvent mv(QEvent::MouseMove, p, p, p, Qt::NoButton,
                           Qt::LeftButton, Qt::NoModifier);
            mv.setTimestamp(t += 8);
            handler.onMouseEvent(&mv);
        }
        QPointF p1(1800, y + 0.5);
        QMouseEvent rel(QEvent::MouseButtonRelease, p1, p1, p1, Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
        rel.setTimestamp(t += 8);
        handler.onMouseEvent(&rel);
    };

    // 速度对应关系：步长 1px → 0.250px/ms（慢）、3px → 0.375px/ms（中）、
    //               8px → 1.000px/ms（快，超过快写阈值 0.55）
    const int kSlowY = 200, kMidY = 500, kFastY = 800;

    drawLine(kSlowY, 1);
    drawLine(kMidY, 3);
    drawLine(kFastY, 8);
    QThread::msleep(3000);

    QImage live;
    worker.withComposedImage([&live](const QImage& img) {
        if (!img.isNull())
            live = img.copy();
    });
    check(!live.isNull(), "S0 合成图非空");
    if (live.isNull()) {
        th.quit(); th.wait();
        return 1;
    }
    live.save("/root/softpen-profile/live.png");

    // 中段（避开起笔段与末端）与末端最后 2px；W=8
    const double slowMid = meanHeight(live, 600, 1200, kSlowY);
    const double midMid  = meanHeight(live, 600, 1200, kMidY);
    const double fastMid = meanHeight(live, 600, 1200, kFastY);
    const double fastTail = meanHeight(live, 1797, 1799, kFastY);
    const double slowTail = meanHeight(live, 1797, 1799, kSlowY);
    const double slowNear = meanHeight(live, 1745, 1755, kSlowY);
    const double fastNear = meanHeight(live, 1745, 1755, kFastY);
    std::printf("    中段列高：慢=%.1f 中=%.1f 快=%.1f；末端：快=%.1f 慢=%.1f；"
                "x=1750：快=%.1f 慢=%.1f\n",
                slowMid, midMid, fastMid, fastTail, slowTail, fastNear, slowNear);

    char buf[160];
    // 鸿合 BackwardTime：行笔恒为满宽 1.0，中段宽度与书写速度无关。
    std::snprintf(buf, sizeof(buf), "(慢=%.1f 中=%.1f 快=%.1f 笔宽=8)", slowMid, midMid, fastMid);
    check(qAbs(slowMid - midMid) < 1.5 && qAbs(midMid - fastMid) < 1.5
              && qAbs(fastMid - 8.0) < 1.6,
          "S1 行笔宽度恒为满宽（与速度无关）", buf);

    // 收锋窗口 = 末点向前 100ms：快写 100ms 走 100px（收窄段长），
    // 慢写 100ms 只走 12.5px（收窄段短），两端都收到末点的半宽。
    std::snprintf(buf, sizeof(buf), "(末端：快=%.1f 慢=%.1f；x=1750：快=%.1f 慢=%.1f)",
                  fastTail, slowTail, fastNear, slowNear);
    check(fastTail < fastMid - 1.5 && slowTail < slowMid - 1.0 && fastNear < slowNear - 1.0,
          "S2 末尾收锋：快写尾长、慢写尾短", buf);

    const QVector<Stroke> strokes = store.pageStrokes(0);
    check(strokes.size() == 3, "S4a 三条笔迹均已入库");
    qreal fastLastP = 1.0, slowLastP = 1.0, fastBodyP = 1.0, slowBodyP = 1.0;
    if (strokes.size() == 3 && !strokes[2].points.isEmpty() && !strokes[0].points.isEmpty()) {
        // 入库顺序与绘制顺序一致：慢 / 中 / 快
        slowLastP = strokes[0].points.last().pressure;
        fastLastP = strokes[2].points.last().pressure;
        slowBodyP = strokes[0].points[strokes[0].points.size() / 2].pressure;
        fastBodyP = strokes[2].points[strokes[2].points.size() / 2].pressure;
    }
    std::snprintf(buf, sizeof(buf), "(快末=%.3f 快行笔=%.3f 慢末=%.3f 慢行笔=%.3f)",
                  fastLastP, fastBodyP, slowLastP, slowBodyP);
    // 行笔满宽 1.0；末点收窄到 0.5（半宽圆头），与速度无关。
    check(qAbs(fastLastP - 0.5) < 0.10 && qAbs(slowLastP - 0.5) < 0.10
              && qAbs(fastBodyP - 1.0) < 0.05 && qAbs(slowBodyP - 1.0) < 0.05,
          "S4 末点收窄到 0.5、行笔满宽 1.0", buf);

    // 收窄段长度：权重 <0.98 的尾部连续点数。快写 100ms 走 100px，慢写 12.5px。
    auto taperPts = [](const QVector<InkPoint>& pts) {
        int c = 0;
        for (int i = pts.size() - 1; i >= 0 && pts[i].pressure < 0.98; --i)
            ++c;
        return c;
    };
    const int slowTaper = strokes.isEmpty() ? 0 : taperPts(strokes[0].points);
    const int fastTaper = strokes.size() > 2 ? taperPts(strokes[2].points) : 0;
    std::snprintf(buf, sizeof(buf), "(快收窄点数=%d 慢收窄点数=%d)", fastTaper, slowTaper);
    check(fastTaper > slowTaper * 2 && slowTaper >= 2,
          "S4b 收窄段长度随末尾速度增大", buf);

    // 起笔圆：鸿合 startCreate 半径 W/10（直径 0.2W）。轻点（未移动）保留小圆；
    // 一旦移动，起笔点变成回锋窗口起点 → 满宽。
    {
        const int kTapY = 960;
        QPointF p(400, kTapY + 0.5);
        QMouseEvent press(QEvent::MouseButtonPress, p, p, p, Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        press.setTimestamp(++t);
        handler.onMouseEvent(&press);
        QMouseEvent rel(QEvent::MouseButtonRelease, p, p, p, Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
        rel.setTimestamp(t += 8);
        handler.onMouseEvent(&rel);
        QThread::msleep(200);
        const QVector<Stroke> all = store.pageStrokes(0);
        const QVector<InkPoint> tp = all.isEmpty() ? QVector<InkPoint>() : all.last().points;
        const qreal tapW = tp.isEmpty() ? 0.0 : tp.first().pressure;
        std::snprintf(buf, sizeof(buf), "(轻点权重=%.2f 期望=0.20)", tapW);
        check(qAbs(tapW - 0.20) < 0.03, "S1b 起笔圆直径 0.2W（半径 W/10）", buf);
    }

    // —— S6 书写中连续性（用户实测 bug 的回归）——
    // 曾用"清窗口 + 窗口重绘"消除接缝抗锯齿叠加，但清区会把窗口起点前几个点的
    // 圆帽一起擦掉且不重绘 → 长笔画在书写中呈等间距虚线，抬笔后才恢复。
    // 这里在【未抬笔】状态下沿笔画中心行统计最长连续空列。
    {
        const int kGapY = 1000;
        QPointF p0(100, kGapY + 0.5);
        QMouseEvent press(QEvent::MouseButtonPress, p0, p0, p0, Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        press.setTimestamp(++t);
        handler.onMouseEvent(&press);
        for (int x = 108; x <= 1800; x += 8) {
            QPointF pm(x, kGapY + 0.5);
            QMouseEvent mv(QEvent::MouseMove, pm, pm, pm, Qt::NoButton,
                           Qt::LeftButton, Qt::NoModifier);
            mv.setTimestamp(t += 8);
            handler.onMouseEvent(&mv);
        }
        QThread::msleep(700);

        QImage inprog;
        worker.withComposedImage([&inprog](const QImage& img) {
            if (!img.isNull())
                inprog = img.copy();
        });
        int gap = 0;
        int maxGap = 0;
        int gapStart = 0;
        int maxGapStart = 0;
        // 只扫描笔迹主体：尾部 8~16px 属软笔收锋预留的实时延迟（P0-1，
        // 与本 bug 无关），不纳入"断点"判定。
        for (int x = 130; x <= 1750; ++x) {
            int a = 0;
            for (int y = kGapY - 12; y <= kGapY + 12; ++y) {
                if (y >= 0 && y < inprog.height())
                    a = qMax(a, qAlpha(inprog.pixel(x, y)));
            }
            if (a > 96) {
                gap = 0;
            } else {
                if (gap == 0)
                    gapStart = x;
                ++gap;
                if (gap > maxGap) {
                    maxGap = gap;
                    maxGapStart = gapStart;
                }
            }
        }
        std::snprintf(buf, sizeof(buf), "(最大连续空列=%d 起点x=%d)", maxGap, maxGapStart);
        check(!inprog.isNull() && maxGap <= 3, "S6 书写中长笔画连续无断点", buf);

        // 收尾，避免影响后续 PageSwitch 比对
        QPointF p1(1800, kGapY + 0.5);
        QMouseEvent rel(QEvent::MouseButtonRelease, p1, p1, p1, Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
        rel.setTimestamp(t += 8);
        handler.onMouseEvent(&rel);
        QThread::msleep(400);
    }

    // —— S7 硬笔书写中连续性（用户反馈两种笔型都出现虚线）——
    // 硬笔与软笔共用同一增量绘制路径，单独验证一次，防止只修好软笔。
    {
        settings->setPenKind(PenKind::Hard);
        const int kGapY = 1040;
        QPointF p0(100, kGapY + 0.5);
        QMouseEvent press(QEvent::MouseButtonPress, p0, p0, p0, Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        press.setTimestamp(++t);
        handler.onMouseEvent(&press);
        for (int x = 108; x <= 1800; x += 8) {
            QPointF pm(x, kGapY + 0.5);
            QMouseEvent mv(QEvent::MouseMove, pm, pm, pm, Qt::NoButton,
                           Qt::LeftButton, Qt::NoModifier);
            mv.setTimestamp(t += 8);
            handler.onMouseEvent(&mv);
        }
        QThread::msleep(700);
        QImage inprog;
        worker.withComposedImage([&inprog](const QImage& img) {
            if (!img.isNull())
                inprog = img.copy();
        });
        int gap = 0;
        int maxGap = 0;
        for (int x = 130; x <= 1750; ++x) {
            int a = 0;
            for (int y = kGapY - 12; y <= kGapY + 12; ++y) {
                if (y >= 0 && y < inprog.height())
                    a = qMax(a, qAlpha(inprog.pixel(x, y)));
            }
            if (a > 96) {
                gap = 0;
            } else {
                ++gap;
                maxGap = qMax(maxGap, gap);
            }
        }
        std::snprintf(buf, sizeof(buf), "(最大连续空列=%d)", maxGap);
        check(!inprog.isNull() && maxGap <= 3, "S7 硬笔书写中连续无断点", buf);

        QPointF p1(1800, kGapY + 0.5);
        QMouseEvent rel(QEvent::MouseButtonRelease, p1, p1, p1, Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
        rel.setTimestamp(t += 8);
        handler.onMouseEvent(&rel);
        QThread::msleep(300);
        settings->setPenKind(PenKind::Soft);   // 恢复默认笔型
    }

    // —— S8 短笔画书写中即时可见（P0-1 回归）——
    // 旧实现为收锋扣留末尾 8~16px，短笔画在抬笔前几乎看不到笔迹。
    // 现在一律即时提交：未抬笔时笔迹末端应几乎贴住手指（仅中点贝塞尔的半段滞后）。
    {
        const int kShortY = 1060;
        QPointF p0(600, kShortY + 0.5);
        QMouseEvent press(QEvent::MouseButtonPress, p0, p0, p0, Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        press.setTimestamp(++t);
        handler.onMouseEvent(&press);
        for (int x = 604; x <= 620; x += 4) {
            QPointF pm(x, kShortY + 0.5);
            QMouseEvent mv(QEvent::MouseMove, pm, pm, pm, Qt::NoButton,
                           Qt::LeftButton, Qt::NoModifier);
            mv.setTimestamp(t += 8);
            handler.onMouseEvent(&mv);
        }
        QThread::msleep(500);
        QImage inprog;
        worker.withComposedImage([&inprog](const QImage& img) {
            if (!img.isNull())
                inprog = img.copy();
        });
        int lastInk = 0;
        for (int x = 596; x <= 630; ++x) {
            for (int y = kShortY - 10; y <= kShortY + 10; ++y) {
                if (y >= 0 && y < inprog.height() && qAlpha(inprog.pixel(x, y)) > 96) {
                    lastInk = x;
                    break;
                }
            }
        }
        std::snprintf(buf, sizeof(buf), "(已画到 x=%d，手指在 x=620)", lastInk);
        check(!inprog.isNull() && lastInk >= 616, "S8 短笔画抬笔前即时可见", buf);

        QPointF p1(620, kShortY + 0.5);
        QMouseEvent rel(QEvent::MouseButtonRelease, p1, p1, p1, Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
        rel.setTimestamp(t += 8);
        handler.onMouseEvent(&rel);
        QThread::msleep(300);
    }

    // —— S10 末尾停留：鸿合"画完在结尾停留一会"→ 收锋窗口内没有位移 →
    // 不生成回锋，末点保持满宽（钝圆头，对应实物图三）——
    // 机制：抬手事件距最后一帧很远，release 点把 100ms 窗口整体推到其后，
    // 窗口内弧长≈0 → applyBackwardTaper 整段恢复满宽。
    {
        const int kPauseY = 1020;
        QPointF p0(100, kPauseY + 0.5);
        QMouseEvent press(QEvent::MouseButtonPress, p0, p0, p0, Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        press.setTimestamp(++t);
        handler.onMouseEvent(&press);
        for (int x = 108; x <= 1800; x += 8) {
            QPointF pm(x, kPauseY + 0.5);
            QMouseEvent mv(QEvent::MouseMove, pm, pm, pm, Qt::NoButton,
                           Qt::LeftButton, Qt::NoModifier);
            mv.setTimestamp(t += 8);
            handler.onMouseEvent(&mv);
        }
        // 停留 200ms 后在原地抬手（release 与末点相距几像素，时间差 >100ms）。
        QPointF p1(1803, kPauseY + 0.5);
        QMouseEvent rel(QEvent::MouseButtonRelease, p1, p1, p1, Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
        rel.setTimestamp(t += 200);
        handler.onMouseEvent(&rel);
        QThread::msleep(300);

        const QVector<Stroke> all = store.pageStrokes(0);
        const QVector<InkPoint> pts = all.isEmpty() ? QVector<InkPoint>() : all.last().points;
        const qreal lastW = pts.isEmpty() ? 0.0 : pts.last().pressure;
        const qreal bodyW = pts.isEmpty() ? 0.0 : pts[pts.size() / 2].pressure;
        std::snprintf(buf, sizeof(buf), "(末点=%.3f 行笔=%.3f)", lastW, bodyW);
        check(bodyW > 0.0 && lastW > 0.95 && qAbs(lastW - bodyW) < 0.05,
              "S10 末尾停留不收锋（钝圆头，图三）", buf);
    }

    // 翻页重建后对比每列 alpha 总和：实时像素必须与入库矢量同源。
    // 用 alpha 总和而非"列高阈值计数"：后者对 AA 边界极敏感，块边界处
    // 覆盖率差几个百分点就会让 128 阈值跨线，产生 1~2px 的假差异。
    // 容差 64/255：实时绘制按"段"逐次叠加（段间接缝的抗锯齿边缘会二次覆盖），
    // 重建按整笔单路径一次填充，接缝列存在几级灰度差异；这是既有约定，
    // 若收紧到 ≤8 就必须在抬笔时整笔清区重绘，实测密集页面耗时 175ms（卡顿）。
    auto colAlpha = [](const QImage& img, int x, int yc) {
        int a = 0;
        for (int y = yc - 20; y <= yc + 20; ++y) {
            if (y >= 0 && y < img.height())
                a += qAlpha(img.pixel(x, y));
        }
        return a;
    };
    RenderTask ps{};
    ps.type = RenderTaskType::PageSwitch;
    ps.pageIndex = 0;
    worker.submit(ps);
    QThread::msleep(600);

    QImage rebuilt;
    worker.withComposedImage([&rebuilt](const QImage& img) {
        if (!img.isNull())
            rebuilt = img.copy();
    });
    check(!rebuilt.isNull(), "S5a 重建图非空");
    int maxDelta = 0;
    int maxX = 0;
    int maxY = 0;
    int maxLive = 0;
    int maxRebuilt = 0;
    if (!rebuilt.isNull()) {
        for (int x = 200; x <= 1700; ++x) {
            for (int yc : {kSlowY, kMidY, kFastY}) {
                const int a1 = colAlpha(live, x, yc);
                const int a2 = colAlpha(rebuilt, x, yc);
                const int d = qAbs(a1 - a2);
                if (d > maxDelta) {
                    maxDelta = d;
                    maxX = x;
                    maxY = yc;
                    maxLive = a1;
                    maxRebuilt = a2;
                }
            }
        }
        rebuilt.save("/root/softpen-profile/rebuilt.png");
        live.copy(QRect(90, 160, 1720, 680))
             .scaled(860, 340, Qt::IgnoreAspectRatio, Qt::FastTransformation)
             .save("/root/softpen-profile/zoom.png");
    }
    std::snprintf(buf, sizeof(buf), "(最大列 alpha 差=%d x=%d y=%d live=%d rebuilt=%d)",
                  maxDelta, maxX, maxY, maxLive, maxRebuilt);
    check(maxDelta <= 64, "S5 实时合成与翻页重建一致", buf);

    // —— S9 抬笔收锋窗口重绘（P0-1/P0-2 的像素一致性）——
    // 收锋只回改末尾 8~16px 的权重，其像素由 EndStroke 的小窗口重绘覆盖。
    // 逐列比对快写笔迹的**尾段**（S5 只比到 x=1700），确认重绘确实生效。
    int tailDelta = 0;
    int tailX = 0;
    if (!rebuilt.isNull()) {
        for (int x = 1690; x <= 1799; ++x) {
            const int d = qAbs(colAlpha(live, x, kFastY) - colAlpha(rebuilt, x, kFastY));
            if (d > tailDelta) {
                tailDelta = d;
                tailX = x;
            }
        }
    }
    std::snprintf(buf, sizeof(buf), "(尾段最大列 alpha 差=%d x=%d)", tailDelta, tailX);
    check(tailDelta <= 64, "S9 抬笔收锋尾段像素与矢量一致", buf);

    th.quit();
    th.wait();
    std::printf("RESULT: %s\n", g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
EOF

echo ""
echo "=== 编译并运行软笔宽度剖面测试 ==="
QTINC=/usr/include/x86_64-linux-gnu/qt6
MOCBIN=$(ls /usr/lib/qt6/libexec/moc /usr/lib/x86_64-linux-gnu/qt6/libexec/moc 2>/dev/null | head -1)
[ -n "$MOCBIN" ] || { echo "找不到 moc"; exit 1; }
"$MOCBIN" "$SRC/src/common/Contracts.h" -o "$D/moc_Contracts.cpp" || { echo "moc 生成失败"; exit 1; }

g++ -std=c++17 -fPIC -O1 "$D/test_softpen.cpp" "$D/moc_Contracts.cpp" \
    -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" -I"$QTINC/QtGui" \
    "$D/b/src/ink/liblpink.a" \
    -lQt6Core -lQt6Gui -lpthread \
    -o "$D/test_softpen" 2>&1 | head -20
[ -x "$D/test_softpen" ] || { echo "软笔测试编译失败"; exit 1; }

QT_QPA_PLATFORM=offscreen "$D/test_softpen" || true
cp "$D/live.png" "$OUT/softpen-profile.png" 2>/dev/null || true
cp "$D/zoom.png" "$OUT/softpen-profile-zoom.png" 2>/dev/null || true
echo ""
echo "样张: $OUT/softpen-profile.png（3倍放大：$OUT/softpen-profile-zoom.png）"
