#!/usr/bin/env bash
# lp-ink-unit.sh —— 渲染层单元回归（直接对 RenderWorkerImpl/InkStore 断言）
#   U1  DPR=2 时脏区必须按 Qt 逻辑坐标发出（问题1 根因的回归护栏）
#   U2  非当前页的橡皮擦除必须回写矢量（擦除不得因翻页被丢弃）
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
D=/root/ink-unit
rm -rf "$D"; mkdir -p "$D"

echo "=== 编译工程（取静态库）==="
cp -r "$SRC/src" "$D/src"; cp "$SRC/CMakeLists.txt" "$D/"
cmake -S "$D" -B "$D/b" -DCMAKE_BUILD_TYPE=Release >/dev/null 2>&1 \
  && cmake --build "$D/b" -j"$(nproc)" >/dev/null 2>&1 \
  && echo "编译 OK" || { echo "编译失败"; exit 1; }

cat > "$D/test_ink.cpp" <<'EOF'
#include <QCoreApplication>
#include <QColor>
#include <QDebug>
#include <QImage>
#include <QPointF>
#include <QRegion>
#include <QRect>
#include <QThread>
#include <QVector>

#include <cstdio>

#include "common/Contracts.h"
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

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    InkStoreImpl store;
    RenderWorkerImpl worker(&store, PenSettingsImpl::instance());
    QThread th;
    worker.moveToThread(&th);
    th.start();

    QVector<QRegion> damages;
    QObject::connect(&worker, &RenderWorker::regionDamaged,
                     [&damages](const QRegion& r) { damages.append(r); });

    // 客户区 100x100 逻辑；DPR=2 → 页缓存 200x200 物理
    worker.setGeometry(QRect(0, 0, 100, 100));
    worker.setDevicePixelRatio(2.0);
    QThread::msleep(250);

    // ---- U1：脏区必须是逻辑坐标 ----
    // 归一化 (0.5,0.5) → 物理 (100,100)，对应逻辑 (50,50)
    damages.clear();
    RenderTask t{};
    t.type = RenderTaskType::AddSegment;
    t.pageIndex = 0;
    t.points.append(InkPoint{QPointF(0.5, 0.5), 1.0});
    t.color = QColor(255, 0, 0);
    t.baseWidth = 4.0;
    worker.submit(t);
    QThread::msleep(350);

    bool logicalOk = false;
    for (const QRegion& r : damages) {
        const QRect b = r.boundingRect();
        std::printf("    脏区=%d,%d %dx%d\n", b.x(), b.y(), b.width(), b.height());
        if (b.contains(QPoint(50, 50)))
            logicalOk = true;
    }
    check(logicalOk, "U1 DPR=2 脏区按逻辑坐标发出（含 50,50）");

    // ---- U2：非当前页擦除必须回写矢量 ----
    Stroke s;
    s.points = { InkPoint{QPointF(0.1, 0.5), 1.0},
                 InkPoint{QPointF(0.9, 0.5), 1.0} };
    s.baseWidth = 4.0;
    s.color = QColor(255, 0, 0);
    s.erased = false;
    store.replacePage(1, QVector<Stroke>{s});

    RenderTask ps{};
    ps.type = RenderTaskType::PageSwitch;
    ps.pageIndex = 0;              // 当前页切到 0，页 1 成为非当前页
    worker.submit(ps);
    QThread::msleep(250);

    RenderTask er{};
    er.type = RenderTaskType::ErasePath;
    er.pageIndex = 1;              // 对非当前页发起擦除
    er.points = { InkPoint{QPointF(0.15, 0.5), 1.0},
                  InkPoint{QPointF(0.85, 0.5), 1.0} };
    er.diameter = 16.0;
    worker.submit(er);
    QThread::msleep(500);

    const QVector<Stroke> after = store.pageStrokes(1);
    const bool intact = (after.size() == 1 && !after[0].erased
                         && after[0].points.size() == 2);
    std::printf("    页1 擦除后笔迹数=%d（擦除前 1 条完整笔迹）\n", int(after.size()));
    check(!intact, "U2 非当前页擦除已回写矢量（未被翻页丢弃）");

    // ---- U3：局部重绘不得漏掉"单点笔迹"（轻点圆点） ----
    // 脏区外扩量取【整页最粗笔迹】的半宽（这里 width=20），细笔迹（width=1）
    // 落在这个外扩带内但自身未被擦除 —— 重绘时必须把它补画回来，
    // 否则局部重绘只画"落在脏区内的子段"会把单点笔迹整个漏掉。
    Stroke dot;          // 细圆点：在脏区内、但不在橡皮阈值内（应保留）
    dot.points = { InkPoint{QPointF(0.15, 0.30), 1.0} };   // 物理 (30,60)
    dot.baseWidth = 1.0;
    dot.color = QColor(255, 0, 0);
    Stroke target;       // 被擦掉的细圆点，用来触发本次 erase 的重绘
    target.points = { InkPoint{QPointF(0.20, 0.30), 1.0} };  // 物理 (40,60)
    target.baseWidth = 1.0;
    target.color = QColor(255, 0, 0);
    Stroke thick;        // 粗笔迹：决定脏区外扩量
    thick.points = { InkPoint{QPointF(0.05, 0.75), 1.0},
                     InkPoint{QPointF(0.95, 0.75), 1.0} };
    thick.baseWidth = 20.0;
    thick.color = QColor(255, 0, 0);
    store.replacePage(2, QVector<Stroke>{dot, target, thick});

    RenderTask ps2{};
    ps2.type = RenderTaskType::PageSwitch;
    ps2.pageIndex = 2;
    worker.submit(ps2);
    QThread::msleep(300);

    RenderTask er2{};   // 单点擦除：只擦 target，脏区（按粗笔外扩）盖住 dot
    er2.type = RenderTaskType::ErasePath;
    er2.pageIndex = 2;
    er2.points = { InkPoint{QPointF(0.20, 0.30), 1.0} };
    er2.diameter = 4.0;
    worker.submit(er2);
    QThread::msleep(500);

    QImage pageCache;
    worker.withComposedImage([&pageCache](const QImage& img) {
        if (!img.isNull())
            pageCache = img.copy();
    });
    const int dotAlpha = pageCache.isNull() ? 0 : qAlpha(pageCache.pixel(30, 60));
    const int targetAlpha = pageCache.isNull() ? 255 : qAlpha(pageCache.pixel(40, 60));
    std::printf("    保留圆点 alpha=%d，被擦圆点 alpha=%d（页缓存 %dx%d）\n",
                dotAlpha, targetAlpha, pageCache.width(), pageCache.height());
    check(!pageCache.isNull() && dotAlpha > 128 && targetAlpha < 128,
          "U3 局部重绘保留单点笔迹（轻点圆点）");

    th.quit();
    th.wait();
    std::printf("RESULT: %s\n", g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
EOF

echo ""
echo "=== 编译并运行单元测试 ==="
QTINC=/usr/include/x86_64-linux-gnu/qt6
# 抽象接口（InkStore/PenSettings/RenderWorker）的 Q_OBJECT 在 Contracts.h 中，
# 单独链接静态库时需要它的 moc 目标文件
MOCBIN=$(ls /usr/lib/qt6/libexec/moc /usr/lib/x86_64-linux-gnu/qt6/libexec/moc 2>/dev/null | head -1)
[ -n "$MOCBIN" ] || { echo "找不到 moc"; exit 1; }
"$MOCBIN" "$SRC/src/common/Contracts.h" -o "$D/moc_Contracts.cpp" || { echo "moc 生成失败"; exit 1; }

g++ -std=c++17 -fPIC -O1 "$D/test_ink.cpp" "$D/moc_Contracts.cpp" \
    -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" -I"$QTINC/QtGui" \
    "$D/b/src/ink/liblpink.a" \
    -lQt6Core -lQt6Gui -lpthread \
    -o "$D/test_ink" 2>&1 | head -20
[ -x "$D/test_ink" ] || { echo "单元测试编译失败"; exit 1; }

"$D/test_ink"
echo ""
echo "（RESULT 行见上）"