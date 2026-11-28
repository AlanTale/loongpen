#!/usr/bin/env bash
# lp-latency-audit.sh —— 批注延迟与"绘制中虚线/松手后变连续"专项复现
#
# 背景（用户现场，图一）：手指在触摸屏书写长笔画时，绘制过程中笔迹呈等间距
# 断续虚线；松手完成后笔迹又变成连续——即"绘制中（增量路径）"与"松手后
# （矢量重建路径）"像素不一致。
#
# 本脚本用真实输入层（InkInputHandlerImpl）+ 真实渲染线程（RenderWorkerImpl）
# 逐场景复现并量化：
#   L1  绘制中稳定态 A vs 松手后 B —— 松手是否改变画面
#   L2  绘制中稳定态 A vs 整笔矢量重建 C —— 增量路径与重建路径的像素差
#       （C 通过同页 PageSwitch 触发，等价"翻页回来/松手后大范围重绘"）
#   L3  整行连续性扫描：一条竖线覆盖的多行中，空白行 run 数/最长空白
#       （等间距虚线 → blank_runs 多、longest_blank ≥ 一个段长）
#   L4  延迟：输入处理耗时、渲染队列排空耗时、单段渲染耗时
#   L5  X11 真实窗口端到端（叠加层 + 局部 blit）：绘制中/松手后截图对比
#
# 运行：
#   wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-latency-audit.sh
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
OUT="$S/logs/latency-audit"
D=/root/lp-latency-audit
rm -rf "$D"; mkdir -p "$D" "$OUT"

echo "=== 编译工程（取静态库）==="
cp -r "$SRC/src" "$D/src"; cp "$SRC/CMakeLists.txt" "$D/"
cmake -S "$D" -B "$D/b" -DCMAKE_BUILD_TYPE=Release >/dev/null 2>&1 \
  && cmake --build "$D/b" -j"$(nproc)" >/dev/null 2>&1 \
  && echo "编译 OK" || { echo "编译失败"; exit 1; }

cat > "$D/probe.cpp" <<'EOF'
#include <QGuiApplication>
#include <QImage>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointingDevice>
#include <QTouchEvent>
#include <QPointF>
#include <QRect>
#include <QThread>
#include <QElapsedTimer>
#include <QVector>
#include <QMetaObject>

#include <cmath>
#include <cstdio>

#include "common/Contracts.h"
#include "ink/InkInputHandler.h"
#include "ink/InkStoreImpl.h"
#include "ink/PenSettingsImpl.h"
#include "ink/RenderWorkerImpl.h"

using namespace lp;

static QImage snap(RenderWorkerImpl& w)
{
    QImage out;
    w.withComposedImage([&out](const QImage& img) {
        if (!img.isNull())
            out = img.copy();
    });
    return out;
}

static void drain(RenderWorkerImpl& w)
{
    QMetaObject::invokeMethod(&w, [] {}, Qt::BlockingQueuedConnection);
}

static int inkPixels(const QImage& img)
{
    int n = 0;
    for (int y = 0; y < img.height(); ++y) {
        const QRgb* line = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = 0; x < img.width(); ++x)
            if (qAlpha(line[x]) > 16)
                ++n;
    }
    return n;
}

struct Diff {
    int pixels = 0;
    QRect bbox;
};

static Diff diffPixels(const QImage& a, const QImage& b)
{
    Diff d;
    if (a.size() != b.size())
        return d;
    int minX = a.width(), minY = a.height(), maxX = -1, maxY = -1;
    for (int y = 0; y < a.height(); ++y) {
        const QRgb* la = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const QRgb* lb = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        for (int x = 0; x < a.width(); ++x) {
            const int dAlpha = std::abs(qAlpha(la[x]) - qAlpha(lb[x]));
            const int dRed = std::abs(qRed(la[x]) - qRed(lb[x]));
            if (dAlpha > 16 || dRed > 24) {
                ++d.pixels;
                minX = std::min(minX, x); maxX = std::max(maxX, x);
                minY = std::min(minY, y); maxY = std::max(maxY, y);
            }
        }
    }
    if (d.pixels > 0)
        d.bbox = QRect(QPoint(minX, minY), QPoint(maxX, maxY));
    return d;
}

// 整行扫描：一行内任一像素 alpha>16 即视为"有墨迹"。
// 单条竖线独占画面，因此空白行 = 笔画在该高度断裂。
struct RowStat {
    int inkRows = 0;
    int rows = 0;
    int blankRuns = 0;
    int longestBlank = 0;
};
static RowStat rowStat(const QImage& img, int y0, int y1)
{
    RowStat st;
    int run = 0;
    for (int y = y0; y <= y1 && y < img.height(); ++y) {
        bool inked = false;
        const QRgb* line = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            if (qAlpha(line[x]) > 16) { inked = true; break; }
        }
        ++st.rows;
        if (inked) {
            ++st.inkRows;
            if (run > 0) ++st.blankRuns;
            run = 0;
        } else {
            ++run;
            st.longestBlank = std::max(st.longestBlank, run);
        }
    }
    return st;
}

// —— 根因对比：同一整笔矢量，两种渲染策略 ——
// modern：每个事件只把"新增段"叠加上去（当前实现）
// legacy：每个事件先清掉本段包围盒，再只从本段首点重绘（旧实现；
//         清区必然覆盖上一段末点圆帽，而重绘不含它 → 等间距缺口）
static void addDisc(QPainterPath& p, const QPointF& c, qreal r)
{
    p.moveTo(c + QPointF(r, 0));
    p.arcTo(QRectF(c.x() - r, c.y() - r, 2 * r, 2 * r), 0, 360);
    p.closeSubpath();
}

static void drawRibbon(QPainter& p, const QVector<InkPoint>& pts, const QColor& color,
                       qreal basePhys, const QSizeF& phys)
{
    if (pts.isEmpty())
        return;
    constexpr qreal kMinWidthRatio = 0.20;
    auto halfWidthAt = [basePhys](const InkPoint& ip) {
        const qreal ratio = kMinWidthRatio + (1.0 - kMinWidthRatio) * ip.pressure;
        return qMax(basePhys * ratio, 1.0) * 0.5;
    };
    auto toPixel = [&phys](const InkPoint& ip) {
        return QPointF(ip.pos.x() * phys.width(), ip.pos.y() * phys.height());
    };
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    if (pts.size() == 1) {
        p.drawEllipse(toPixel(pts.front()), halfWidthAt(pts.front()),
                      halfWidthAt(pts.front()));
        p.restore();
        return;
    }
    QPainterPath ribbon;
    ribbon.setFillRule(Qt::WindingFill);
    QPointF prev = toPixel(pts.front());
    qreal prevH = halfWidthAt(pts.front());
    addDisc(ribbon, prev, prevH);
    for (int i = 1; i < pts.size(); ++i) {
        const QPointF cur = toPixel(pts[i]);
        const qreal curH = halfWidthAt(pts[i]);
        const QPointF d = cur - prev;
        const qreal len = std::hypot(d.x(), d.y());
        if (len > 1e-9) {
            const QPointF n(-d.y() / len, d.x() / len);
            ribbon.moveTo(prev + n * prevH);
            ribbon.lineTo(cur + n * curH);
            ribbon.lineTo(cur - n * curH);
            ribbon.lineTo(prev - n * prevH);
            ribbon.closeSubpath();
        }
        addDisc(ribbon, cur, curH);
        prev = cur;
        prevH = curH;
    }
    p.fillPath(ribbon, color);
    p.restore();
}

static RowStat renderStrategy(const QString& path, bool legacy)
{
    const int W = 1200, H = 800;
    QImage img(W, H, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    const QSizeF phys(W, H);
    const qreal basePhys = 8.0;

    QVector<QPointF> nodes;   // 归一化坐标（与 InkPoint.pos 同基准）
    for (int i = 0; i <= 60; ++i)
        nodes.append(QPointF(0.5, 0.075 + i * (0.825 / 60.0)));
    auto toPx = [&phys](const QPointF& n) {
        return QPointF(n.x() * phys.width(), n.y() * phys.height());
    };

    QPainter p(&img);
    const qreal pad = basePhys * 0.5 + 2.0;
    for (int i = 0; i < nodes.size(); ++i) {
        const InkPoint cur{nodes[i], 0.55};
        if (!legacy) {
            QVector<InkPoint> seg;
            if (i > 0)
                seg.append(InkPoint{nodes[i - 1], 0.55});
            seg.append(cur);
            drawRibbon(p, seg, QColor(0xE6, 0x00, 0x00), basePhys, phys);
        } else {
            // 旧实现：每个事件"清本段包围盒 → 只画本段新点"。
            // 清区外扩覆盖上一段末点的圆帽，而重绘不含它 → 段与段之间断开，
            // 沿书写方向形成等间距虚线（图一形态）。
            const QPointF c = toPx(nodes[i]);
            const QRectF bb = QRectF(c, c).adjusted(-pad, -pad, pad, pad);
            p.setCompositionMode(QPainter::CompositionMode_Clear);
            p.fillRect(bb, Qt::transparent);
            p.setCompositionMode(QPainter::CompositionMode_SourceOver);
            drawRibbon(p, QVector<InkPoint>{cur}, QColor(0xE6, 0x00, 0x00),
                       basePhys, phys);
        }
    }
    p.end();
    img.save(path);
    return rowStat(img, 50, 760);
}

struct Scenario {
    const char* name;
    qreal dpr;
    int width;
    int height;
    int intervalMs;
    int moveCount;
    int kind;        // 0=竖直直线 1=正弦曲线 2=密集回环
    bool touch;      // true=QTouchEvent 触摸路径（手指书写）
};

static QPointF pathPoint(const Scenario& s, int i, qreal step)
{
    const qreal t = qreal(i) * step;
    switch (s.kind) {
    case 0:
        return QPointF(s.width * 0.5 + 40.0 * std::sin(t * 0.004), 60.0 + t);
    case 1: {
        const qreal u = qreal(i) / qreal(std::max(1, s.moveCount - 1));
        return QPointF(120.0 + (s.width - 240.0) * u,
                       120.0 + s.height * 0.35 + 180.0 * std::sin(u * 8.0));
    }
    default: {
        const qreal u = qreal(i) / qreal(std::max(1, s.moveCount - 1));
        return QPointF(s.width * 0.5 + 150.0 * std::sin(u * 24.0),
                       s.height * 0.5 + 120.0 * std::cos(u * 24.0));
    }
    }
}

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    const char* outDir = argc > 1 ? argv[1] : "/root/lp-latency-audit/out";

    // 手指触摸设备（Position + Area：面积用于掌压过滤，此处不设置直径→放行）
    // 用 new 且不释放：静态 QPointingDevice 的析构晚于 QGuiApplication，会崩溃
    static QPointingDevice* touchDevice = new QPointingDevice(
        QStringLiteral("audit-touch"), 1,
        QInputDevice::DeviceType::TouchScreen,
        QPointingDevice::PointerType::Finger,
        QInputDevice::Capability::Position | QInputDevice::Capability::Area,
        10, 0);

    QVector<Scenario> scenarios = {
        {"touch_vertical_slow_60hz",   1.0, 1200, 800, 16, 240, 0, true},
        {"touch_vertical_fast_60hz",   1.0, 1200, 800, 16,  60, 0, true},
        {"touch_vertical_fast_dpr2",   2.0, 1200, 800, 16,  60, 0, true},
        {"touch_vertical_dpr125",      1.25, 1200, 800, 16, 100, 0, true},
        {"touch_vertical_dpr150",      1.5, 1200, 800, 16, 100, 0, true},
        {"touch_vertical_4k_60hz",     2.0, 1080, 1920, 16, 60, 0, true},
        {"touch_burst_120hz",          1.0, 1200, 800,  0, 240, 0, true},
        {"touch_curve_60hz",           1.0, 1200, 800, 16, 120, 1, true},
        {"mouse_vertical_fast",        1.0, 1200, 800,  8, 180, 0, false},
    };

    std::printf("scenario,kind,dpr,points,interval_ms,ink_draw,ink_release,ink_rebuild,"
                "diff_draw_release,diff_pct_dr,bbox_dr,"
                "diff_draw_rebuild,diff_pct_rebuild,bbox_drb,"
                "blank_runs_draw,longest_blank_draw,"
                "blank_runs_rebuild,longest_blank_rebuild,"
                "input_us_sum,input_us_max,drain_ms,"
                "lat_min_us,lat_p50_us,lat_max_us\n");

    for (const Scenario& sc : scenarios) {
        InkStoreImpl store;
        auto* settings = PenSettingsImpl::instance();
        settings->reset();
        settings->setPenKind(PenKind::Soft);
        settings->setPenWidth(8.0);

        RenderWorkerImpl worker(&store, settings);
        QThread th;
        worker.moveToThread(&th);
        th.start();
        worker.setGeometry(QRect(0, 0, sc.width, sc.height));
        worker.setDevicePixelRatio(sc.dpr);
        drain(worker);

        InkInputHandlerImpl handler(&store, &worker, settings);
        handler.setMode(InkMode::Pen);
        handler.setClientRect(QRect(0, 0, sc.width, sc.height));
        handler.setDevicePixelRatio(sc.dpr);
        handler.setPage(0);

        quint64 ts = 1000;
        qint64 inputSumUs = 0, inputMaxUs = 0;
        auto timed = [&](const std::function<void()>& fn) {
            QElapsedTimer t;
            t.start();
            fn();
            const qint64 us = t.nsecsElapsed() / 1000;
            inputSumUs += us;
            inputMaxUs = std::max(inputMaxUs, us);
        };

        // 端到端渲染延迟：submit 时刻 → regionDamaged 到达 GUI 线程时刻
        QObject ctx;
        QElapsedTimer clock;
        clock.start();
        qint64 lastSubmitNs = 0;
        QVector<qint64> latUs;
        QObject::connect(&worker, &RenderWorker::regionDamaged, &ctx,
                         [&](const QRegion&) {
                             if (lastSubmitNs > 0)
                                 latUs.append((clock.nsecsElapsed() - lastSubmitNs) / 1000);
                         });
        auto waitWithEvents = [&](int ms) {
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < ms) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
                QThread::usleep(200);
            }
        };

        auto sendMouse = [&](QEvent::Type type, const QPointF& p, Qt::MouseButton btn,
                             Qt::MouseButtons btns) {
            QMouseEvent ev(type, p, p, p, btn, btns, Qt::NoModifier);
            ev.setTimestamp(ts += quint64(sc.intervalMs));
            timed([&] { handler.onMouseEvent(&ev); });
        };
        auto sendTouch = [&](QEvent::Type type, QEventPoint::State state,
                             const QPointF& p) {
            QEventPoint pt(0, state, p, p);
            QList<QEventPoint> pts{pt};
            QTouchEvent ev(type, touchDevice, Qt::NoModifier, pts);
            ts += quint64(sc.intervalMs);
            ev.setTimestamp(ts);
            timed([&] { handler.onTouchEvent(&ev); });
        };

        const QPointF p0 = pathPoint(sc, 0, 1.0);
        qreal step = 1.0;
        if (sc.kind == 0)
            step = (sc.height - 120.0) / qreal(sc.moveCount);

        if (sc.touch)
            sendTouch(QEvent::TouchBegin, QEventPoint::State::Pressed, p0);
        else
            sendMouse(QEvent::MouseButtonPress, p0, Qt::LeftButton, Qt::LeftButton);

        for (int i = 1; i < sc.moveCount; ++i) {
            const QPointF p = pathPoint(sc, i, step);
            lastSubmitNs = clock.nsecsElapsed();
            if (sc.touch)
                sendTouch(QEvent::TouchUpdate, QEventPoint::State::Updated, p);
            else
                sendMouse(QEvent::MouseMove, p, Qt::NoButton, Qt::LeftButton);
            if (sc.intervalMs > 0)
                waitWithEvents(sc.intervalMs);
            else
                QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        }

        // 绘制中稳定态 A
        QElapsedTimer dt;
        dt.start();
        drain(worker);
        const qint64 drainMs = dt.elapsed();
        const QImage imgDraw = snap(worker);

        // 松手
        const QPointF pLast = pathPoint(sc, sc.moveCount - 1, step);
        if (sc.touch)
            sendTouch(QEvent::TouchEnd, QEventPoint::State::Released, pLast);
        else
            sendMouse(QEvent::MouseButtonRelease, pLast, Qt::LeftButton, Qt::NoButton);
        drain(worker);
        QThread::msleep(20);
        drain(worker);
        const QImage imgRelease = snap(worker);

        // 整笔矢量重建 C：同页 PageSwitch（等价翻回本页/整页重绘）
        RenderTask ps{};
        ps.type = RenderTaskType::PageSwitch;
        ps.pageIndex = 0;
        worker.submit(ps);
        drain(worker);
        const QImage imgRebuild = snap(worker);

        const int inkDraw = inkPixels(imgDraw);
        const int inkRel = inkPixels(imgRelease);
        const int inkReb = inkPixels(imgRebuild);
        const Diff dDR = diffPixels(imgDraw, imgRelease);
        const Diff dDB = diffPixels(imgDraw, imgRebuild);

        const int y0 = int(50 * sc.dpr);
        const int y1 = int((sc.height - 40) * sc.dpr);
        const RowStat rsDraw = rowStat(imgDraw, y0, y1);
        const RowStat rsReb = rowStat(imgRebuild, y0, y1);

        std::printf("%s,%d,%.1f,%d,%d,%d,%d,%d,"
                    "%d,%.2f,\"%d,%d,%dx%d\","
                    "%d,%.2f,\"%d,%d,%dx%d\","
                    "%d,%d,%d,%d,"
                    "%lld,%lld,%lld,"
                    "%lld,%lld,%lld\n",
                    sc.name, sc.kind, sc.dpr, sc.moveCount, sc.intervalMs,
                    inkDraw, inkRel, inkReb,
                    dDR.pixels, inkDraw ? 100.0 * dDR.pixels / inkDraw : 0.0,
                    dDR.bbox.x(), dDR.bbox.y(), dDR.bbox.width(), dDR.bbox.height(),
                    dDB.pixels, inkDraw ? 100.0 * dDB.pixels / inkDraw : 0.0,
                    dDB.bbox.x(), dDB.bbox.y(), dDB.bbox.width(), dDB.bbox.height(),
                    rsDraw.blankRuns, rsDraw.longestBlank,
                    rsReb.blankRuns, rsReb.longestBlank,
                    static_cast<long long>(inputSumUs),
                    static_cast<long long>(inputMaxUs),
                    static_cast<long long>(drainMs),
                    static_cast<long long>(latUs.isEmpty() ? 0 : *std::min_element(latUs.begin(), latUs.end())),
                    static_cast<long long>(latUs.isEmpty() ? 0 : latUs.at(latUs.size() / 2)),
                    static_cast<long long>(latUs.isEmpty() ? 0 : *std::max_element(latUs.begin(), latUs.end())));

        QString base = QString("%1/%2_dpr%3").arg(outDir).arg(sc.name).arg(sc.dpr, 0, 'f', 1);
        imgDraw.save(base + "_draw.png");
        imgRelease.save(base + "_release.png");
        imgRebuild.save(base + "_rebuild.png");

        QImage diffImg(imgDraw.size(), QImage::Format_ARGB32_Premultiplied);
        diffImg.fill(Qt::white);
        for (int y = 0; y < imgDraw.height(); ++y) {
            for (int x = 0; x < imgDraw.width(); ++x) {
                const QRgb a = imgDraw.pixel(x, y);
                const QRgb b = imgRebuild.pixel(x, y);
                if (qAlpha(a) > 16 || qAlpha(b) > 16) {
                    if (std::abs(qAlpha(a) - qAlpha(b)) > 16
                        || std::abs(qRed(a) - qRed(b)) > 24)
                        diffImg.setPixel(x, y, qRgb(0, 160, 0));
                    else
                        diffImg.setPixel(x, y, qRgb(210, 210, 210));
                }
            }
        }
        diffImg.save(base + "_diff_rebuild.png");

        th.quit();
        th.wait();
    }

    // 根因对比：同一轨迹、同一矢量点列，两种增量策略
    const RowStat leg = renderStrategy(QString("%1/root_cause_legacy.png").arg(outDir), true);
    const RowStat mod = renderStrategy(QString("%1/root_cause_modern.png").arg(outDir), false);
    std::printf("# root_cause legacy(清窗口重绘): blank_runs=%d longest_blank=%d ink_rows=%d/%d\n",
                leg.blankRuns, leg.longestBlank, leg.inkRows, leg.rows);
    std::printf("# root_cause modern(增量叠加):   blank_runs=%d longest_blank=%d ink_rows=%d/%d\n",
                mod.blankRuns, mod.longestBlank, mod.inkRows, mod.rows);
    return 0;
}
EOF

echo ""
echo "=== 编译并运行探针 ==="
QTINC=/usr/include/x86_64-linux-gnu/qt6
MOCBIN=$(ls /usr/lib/qt6/libexec/moc /usr/lib/x86_64-linux-gnu/qt6/libexec/moc 2>/dev/null | head -1)
[ -n "$MOCBIN" ] || { echo "找不到 moc"; exit 1; }
"$MOCBIN" "$SRC/src/common/Contracts.h" -o "$D/moc_Contracts.cpp" || { echo "moc 生成失败"; exit 1; }

g++ -std=c++17 -fPIC -O1 "$D/probe.cpp" "$D/moc_Contracts.cpp" \
    -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" -I"$QTINC/QtGui" \
    "$D/b/src/ink/liblpink.a" \
    -lQt6Core -lQt6Gui -lpthread \
    -o "$D/probe" 2>&1 | head -30
[ -x "$D/probe" ] || { echo "探针编译失败"; exit 1; }

QT_QPA_PLATFORM=offscreen "$D/probe" "$OUT" | tee "$OUT/latency.csv"
echo ""
echo "CSV: $OUT/latency.csv"

# ===========================================================================
# 阶段二：X11 真实窗口端到端（叠加层 + 局部 blit + 事件循环）
# ===========================================================================
echo ""
echo "=== 阶段二：X11 端到端（绘制中 vs 松手后）==="
export DISPLAY=:99
export QT_QPA_PLATFORM=xcb
cleanup_x(){
  [ -n "${HB:-}" ] && kill "$HB" 2>/dev/null; HB=""
  pkill -x loongpen 2>/dev/null; pkill -x wpssim 2>/dev/null
  pkill openbox 2>/dev/null; pkill -f "Xvfb :99" 2>/dev/null
  return 0
}
trap cleanup_x EXIT
cleanup_x; sleep 0.5
which convert >/dev/null 2>&1 || apt-get install -y imagemagick >/dev/null 2>&1
which curl >/dev/null 2>&1 || apt-get install -y curl >/dev/null 2>&1
rm -rf "$HOME/.config/loongpen"

bridge_post(){ curl -s -m 2 -X POST -H 'Content-Type: text/plain' -d "$1" \
               http://127.0.0.1:39674/event >/dev/null 2>&1; }

mkdir -p "$D/wps"; cat > "$D/wps/main.cpp" <<'EOF'
#include <QApplication>
#include <QPainter>
#include <QWidget>
class W : public QWidget {
public:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this); p.fillRect(rect(), QColor(255,255,255));
    }
};
int main(int argc, char** argv){
    QApplication a(argc, argv);
    W w; w.setWindowFlag(Qt::FramelessWindowHint);
    w.showFullScreen(); w.setWindowTitle("wps-office-wr");
    return a.exec();
}
EOF
cat > "$D/wps/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.16)
project(wpssim LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_executable(wpssim main.cpp)
target_link_libraries(wpssim Qt6::Widgets)
EOF
cmake -S "$D/wps" -B "$D/wps-b" >/dev/null 2>&1 && cmake --build "$D/wps-b" >/dev/null 2>&1 \
  || { echo "放映模拟窗口编译失败"; exit 1; }

redness(){ convert "$1" -crop "$2" +repage -format "%[fx:mean.r*255]" info: 2>/dev/null; }

run_e2e(){
  local NAME="$1" STEP="$2" N="$3" DPR="$4"
  cleanup_x; sleep 0.5
  Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 &
  sleep 1.2
  openbox >/dev/null 2>&1 &
  sleep 0.8
  QT_SCALE_FACTOR="$DPR" "$D/b/src/loongpen" >/root/lat-e2e-$NAME.log 2>&1 &
  local LP=$!
  sleep 3
  "$D/wps-b/wpssim" >/dev/null 2>&1 &
  local WP=$!
  bridge_post '{"ev":"begin","show":1}'
  ( while :; do bridge_post '{"ev":"heartbeat","show":1}'; sleep 1; done ) & HB=$!
  sleep 3.5

  local BY BX
  BY=$(awk -v d="$DPR" -v i=2 'BEGIN{h=800/d; top=(h-326)/2; printf "%d", int((top+4+i*54+24)*d)}')
  BX=$(awk -v d="$DPR" 'BEGIN{printf "%d", int(26*d)}')
  xdotool mousemove "$BX" "$BY" click 1 >/dev/null 2>&1
  sleep 1

  local X0=640 Y0=100 i
  # 注入完整笔迹（不松手）→ 截图"绘制中" → 再松手 → 截图"松手后"
  local ARGS=(mousemove "$X0" "$Y0" mousedown 1)
  for i in $(seq 1 "$N"); do
    ARGS+=(mousemove "$X0" $((Y0 + i * STEP)) sleep 0.010)
  done
  xdotool "${ARGS[@]}" >/dev/null 2>&1
  sleep 0.5
  convert x:root "$OUT/e2e_${NAME}_drawing.png" 2>/dev/null
  xdotool mouseup 1 >/dev/null 2>&1
  sleep 0.8
  convert x:root "$OUT/e2e_${NAME}_released.png" 2>/dev/null

  local CROP="260x$((N * STEP + 60))+520+70" RA RB
  RA=$(redness "$OUT/e2e_${NAME}_drawing.png" "$CROP")
  RB=$(redness "$OUT/e2e_${NAME}_released.png" "$CROP")
  echo "  [$NAME] 绘制中红均值=$RA  松手后红均值=$RB"
  awk -v a="$RA" -v b="$RB" -v n="$NAME" 'BEGIN{
      if (a <= 0.0001) { printf "  [NG] %s 绘制中未检测到笔迹\n", n; exit }
      r = (a-b)/a;
      if (r > 0.15) printf "  [NG] %s 松手后笔迹丢失 %.1f%%\n", n, r*100;
      else printf "  [OK] %s 松手前后笔迹一致（变化 %.1f%%）\n", n, r*100 }'
  kill "$WP" 2>/dev/null; kill "$LP" 2>/dev/null
}

run_e2e "vertical_fast" 12 50 1
run_e2e "vertical_slow"  3 200 1

echo ""
echo "=== 产物 ==="
ls -1 "$OUT" | sed 's/^/  /'
echo "CSV: $OUT/latency.csv"
