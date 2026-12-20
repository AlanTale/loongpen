#!/usr/bin/env bash
# lp-audit-unit.sh —— 代码审查专项单元测试（缺陷复现 + 边界防护）
#
# 覆盖审查中确认/怀疑的缺陷，全部为可断言性质（不依赖 UI）：
#   A1  跨页并发写不得使本页 mutatePage 快照失效（分页版本号）
#   A2  mutatePage 必须向调用方报告"是否已回写"（冲突耗尽时不得静默放弃）
#   A3  同页真实并发写仍必须被检测（不得为了 A1 而误放行丢更新）
#   A4  eraserSize 极值输入不得溢出（输入域钳制）
#   A5  EraserEngine 退化输入（空 path/空 strokes/零直径/零尺寸/NaN 坐标）不得崩溃
#   A6  PenSettings 非法输入（NaN/Inf/越界/无效色）不得写入
#   A6b PenSettings::reset() 恢复出厂默认（重入放映不沿用上次参数）
#   A16 工具切换（批注↔橡皮）必须结束进行中笔迹：Pen 入库、Eraser 隐藏预览圆
#       （否则切换后同一手势按旧角色继续，且未入库笔迹的缓存像素被擦除后
#        翻页重建会整笔"复活"——缓存与矢量分裂）
#   A17 只有 D-Bus 页码的环境进入放映不得先回落页 0（任一权威来源的新鲜页码可沿用）
#   A18 参数面板"再点当前颜色/档位"必须保留选中态（旧实现会取消勾选且不刷新）
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
D=/root/audit-unit
rm -rf "$D"; mkdir -p "$D"

echo "=== 编译工程（取静态库）==="
cp -r "$SRC/src" "$D/src"; cp "$SRC/CMakeLists.txt" "$D/"
cmake -S "$D" -B "$D/b" -DCMAKE_BUILD_TYPE=Release >/dev/null 2>&1 \
  && cmake --build "$D/b" -j"$(nproc)" >/dev/null 2>&1 \
  && echo "编译 OK" || { echo "编译失败"; exit 1; }

cat > "$D/test_audit.cpp" <<'EOF'
#include <QCoreApplication>
#include <QColor>
#include <QSizeF>
#include <QThread>
#include <QVector>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <limits>
#include <thread>

#include "common/Contracts.h"
#include "ink/EraserEngine.h"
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

static Stroke mkStroke(qreal y)
{
    Stroke s;
    s.points = { InkPoint{QPointF(0.1, y), 1.0}, InkPoint{QPointF(0.9, y), 1.0} };
    s.baseWidth = 4.0;
    s.color = QColor(255, 0, 0);
    s.erased = false;
    return s;
}
static void msleep(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    InkStoreImpl store;

    // =====================================================================
    // A1：跨页并发写不得使本页 mutatePage 快照失效
    // 场景：mutatePage(页0) 的锁外计算期间，另一线程持续向【页9】写入。
    // 期望：页9 的写入与页0 无关，fn 只应被调用 1 次。
    // 缺陷（修复前）：全局 revision 被页9 的写操作推进 → 页0 误判冲突，
    //                反复重算（fn 调用 3 次），既浪费又抬高耗尽概率。
    // =====================================================================
    {
        store.replacePage(0, QVector<Stroke>{ mkStroke(0.5) });
        std::atomic<int> fnCalls{ 0 };
        std::atomic<bool> entered{ false };
        std::thread writer([&] {
            while (!entered.load()) std::this_thread::yield();
            for (int i = 0; i < 3; ++i) { store.appendStroke(9, mkStroke(0.1 * (i + 1))); msleep(15); }
        });
        store.mutatePage(0, [&](const QVector<Stroke>&) -> QVector<Stroke> {
            ++fnCalls;
            entered = true;
            msleep(150);                 // 确保 writer 完成 3 次跨页写
            return QVector<Stroke>{};
        });
        writer.join();
        std::printf("    页0 mutatePage 重算次数=%d（期望 1）\n", fnCalls.load());
        check(fnCalls.load() == 1, "A1 跨页并发写不触发本页 mutatePage 重算");
    }

    // =====================================================================
    // A2：同页持续并发写 → 重试耗尽 → mutatePage 必须如实返回 false
    // 缺陷（修复前）：mutatePage 返回 void，放弃写回时调用方无从知晓，
    //                仍按 fn 结果重绘页缓存 → 页缓存与矢量分裂（擦除复活）。
    // =====================================================================
    {
        InkStoreImpl s3;
        s3.replacePage(0, QVector<Stroke>{ mkStroke(0.5) });
        std::atomic<bool> stop{ false };
        std::thread hammer([&] {
            while (!stop.load()) { s3.appendStroke(0, mkStroke(0.9)); msleep(2); }
        });
        const bool ok = s3.mutatePage(0, [&](const QVector<Stroke>&) -> QVector<Stroke> {
            msleep(60);                        // 每次尝试都跨越多次同页写 → 必冲突
            return QVector<Stroke>{};
        });
        stop = true;
        hammer.join();
        std::printf("    同页持续冲突：mutatePage 返回 committed=%d（期望 0）\n", ok ? 1 : 0);
        check(!ok, "A2 同页持续冲突时 mutatePage 如实返回 false（未静默放弃）");
    }

    // =====================================================================
    // A3：同页真实并发写仍必须被检测（防止 A1 修复误放行丢更新）
    // 场景：mutatePage(页0) 计算期间向【页0】写 1 次，且第 2 次尝试时不再写。
    // 期望：至少发生 1 次重算，且最终数据包含那次并发写入（未丢更新）。
    // =====================================================================
    {
        InkStoreImpl s2;
        s2.replacePage(0, QVector<Stroke>{ mkStroke(0.5) });
        std::atomic<int> fnCalls{ 0 };
        std::atomic<bool> entered{ false };
        std::thread writer([&] {
            while (!entered.load()) std::this_thread::yield();
            s2.appendStroke(0, mkStroke(0.7));   // 同页并发写，只写 1 次
        });
        s2.mutatePage(0, [&](const QVector<Stroke>& snap) -> QVector<Stroke> {
            ++fnCalls;
            entered = true;
            msleep(80);
            QVector<Stroke> out = snap;           // 纯函数：不改内容，仅原样返回
            return out;
        });
        writer.join();
        const QVector<Stroke> after = s2.pageStrokes(0);
        std::printf("    页0 重算次数=%d 笔迹数=%d（期望 >=2 次重算 且 2 条）\n",
                    fnCalls.load(), int(after.size()));
        check(fnCalls.load() >= 2, "A3 同页并发写被检测到（触发重算，未静默丢更新）");
        check(after.size() == 2, "A3 同页并发写入未丢失（重算后基于新快照）");
    }

    // =====================================================================
    // A4：eraserSize 极值输入不得溢出（输入域钳制）
    // =====================================================================
    {
        auto* ps = PenSettingsImpl::instance();
        ps->setEraserSize(32);
        ps->setEraserSize(std::numeric_limits<int>::min());
        const int a = ps->eraserSize();
        ps->setEraserSize(std::numeric_limits<int>::max());
        const int b = ps->eraserSize();
        std::printf("    INT_MIN → %d, INT_MAX → %d（合法档位集合 {32,64,128}）\n", a, b);
        check(a == 32 || a == 64 || a == 128, "A4 INT_MIN 钳制到合法档位（无整数溢出）");
        check(b == 32 || b == 64 || b == 128, "A4 INT_MAX 钳制到合法档位（无整数溢出）");
    }

    // =====================================================================
    // A5：EraserEngine 退化输入不得崩溃
    // =====================================================================
    {
        const QVector<Stroke> strokes{ mkStroke(0.5) };
        const QSizeF size(1280, 800);
        const QVector<InkPoint> path{ InkPoint{QPointF(0.5, 0.5), 1.0} };

        const auto r1 = EraserEngine::erase(strokes, {}, size, 32.0, 1.0);        // 空路径
        check(r1.strokes.size() == 1, "A5 空橡皮路径：笔迹原样保留、不崩溃");

        const auto r2 = EraserEngine::erase({}, path, size, 32.0, 1.0);           // 空笔迹集
        check(r2.strokes.isEmpty(), "A5 空笔迹集：安全返回空、不崩溃");

        const auto r3 = EraserEngine::erase(strokes, path, size, 0.0, 1.0);       // 零直径
        check(r3.strokes.size() == 1, "A5 零橡皮直径：原样保留、不崩溃");

        const auto r4 = EraserEngine::erase(strokes, path, QSizeF(), 32.0, 1.0);  // 零尺寸
        check(r4.strokes.size() == 1, "A5 零客户区尺寸：原样保留、不崩溃");

        const qreal nan = std::numeric_limits<qreal>::quiet_NaN();
        const QVector<InkPoint> nanPath{ InkPoint{QPointF(nan, nan), 1.0} };
        const auto r5 = EraserEngine::erase(strokes, nanPath, size, 32.0, 1.0);   // NaN 坐标
        check(r5.strokes.size() == 1, "A5 NaN 橡皮坐标：不崩溃、笔迹保留");

        const auto r6 = EraserEngine::erase(strokes, path, size, 32.0, 0.0);      // dpr=0
        // dpr=0 → lineWidth=0，threshold 退化为橡皮半径 16，路径命中笔迹中点 → 应被擦除
        check(r6.strokes.isEmpty() && r6.changed, "A5 dpr=0：阈值退化为橡皮半径、正确擦除且不崩溃");
    }

    // =====================================================================
    // A6：PenSettings 非法输入不得写入
    // =====================================================================
    {
        auto* ps = PenSettingsImpl::instance();
        ps->setPenWidth(4.0);
        ps->setPenWidth(std::numeric_limits<qreal>::quiet_NaN());
        check(qFuzzyCompare(ps->penWidth(), 4.0), "A6 NaN 线宽被拒绝（保持原值 4）");
        ps->setPenWidth(std::numeric_limits<qreal>::infinity());
        check(qFuzzyCompare(ps->penWidth(), 4.0), "A6 Inf 线宽被拒绝（保持原值 4）");
        ps->setPenWidth(1e9);
        check(ps->penWidth() <= 20.0, "A6 越界线宽被钳制到上限 20");

        ps->setPenColor(QColor(0xE6, 0x00, 0x00));
        ps->setPenColor(QColor());                       // 无效色
        check(ps->penColor() == QColor(0xE6, 0x00, 0x00), "A6 无效颜色被拒绝（保持原值）");
    }

    // =====================================================================
    // A6b：reset() 恢复出厂默认（重入放映不得沿用上次的笔参数）
    // =====================================================================
    {
        auto* ps = PenSettingsImpl::instance();
        ps->setPenColor(QColor(0x00, 0x00, 0x00));
        ps->setPenWidth(13.0);
        ps->setEraserSize(64);
        ps->reset();
        check(ps->penColor() == QColor(0xE6, 0x00, 0x00),
              "A6b reset() 恢复默认笔色（红 #E60000）");
        check(qFuzzyCompare(ps->penWidth(), 5.0), "A6b reset() 恢复默认粗细 5");
        check(ps->eraserSize() == 64, "A6b reset() 恢复默认橡皮档位 64");
    }

    // =====================================================================
    // A7：ClearPage 任务不得在渲染线程清除矢量数据
    // 缺陷（修复前）：AppController 已在 GUI 线程 replacePage(page,{}) 后才投递
    //                ClearPage；渲染线程再清一次，会抹掉"清页返回后用户立即书写
    //                并 release"（appendStroke 已入库、其 AddSegment 尚排在
    //                ClearPage 之后）的笔迹，造成页缓存有像素而矢量无数据。
    // =====================================================================
    {
        InkStoreImpl s5;
        RenderWorkerImpl w5(&s5, PenSettingsImpl::instance());
        QThread th5;
        w5.moveToThread(&th5);
        th5.start();

        w5.setGeometry(QRect(0, 0, 100, 100));
        QThread::msleep(120);
        s5.replacePage(0, QVector<Stroke>{ mkStroke(0.5) });

        RenderTask ct{};
        ct.type = RenderTaskType::ClearPage;
        ct.pageIndex = 0;
        w5.submit(ct);
        QThread::msleep(300);

        const int n = s5.pageStrokes(0).size();
        std::printf("    ClearPage 后页0 矢量笔迹数=%d（期望 1）\n", n);
        check(n == 1, "A7 ClearPage 任务不清除矢量数据（避免抹掉清页后立即入库的笔迹）");

        th5.quit();
        th5.wait();
    }

    // =====================================================================
    // A8：清页端到端（GUI 侧清矢量 + 渲染侧清缓存）必须使矢量与页缓存都清空
    // 修复 A7 后渲染侧不再清矢量，须确认清页功能本身未被削弱。
    // =====================================================================
    {
        InkStoreImpl s6;
        RenderWorkerImpl w6(&s6, PenSettingsImpl::instance());
        QThread th6;
        w6.moveToThread(&th6);
        th6.start();
        w6.setGeometry(QRect(0, 0, 100, 100));
        QThread::msleep(120);

        auto countInkPixels = [&]() {
            int n = 0;
            w6.withComposedImage([&](const QImage& img) {
                if (img.isNull()) return;
                for (int y = 0; y < img.height(); ++y)
                    for (int x = 0; x < img.width(); ++x)
                        if (qAlpha(img.pixel(x, y)) > 0) ++n;
            });
            return n;
        };

        s6.replacePage(0, QVector<Stroke>{ mkStroke(0.5) });
        RenderTask ps{};
        ps.type = RenderTaskType::PageSwitch;
        ps.pageIndex = 0;
        w6.submit(ps);
        QThread::msleep(250);
        const int before = countInkPixels();
        std::printf("    清页前页缓存笔迹像素数=%d\n", before);
        check(before > 0, "A8 清页前页缓存含笔迹像素");

        // 模拟 AppController::clearCurrentPage 的调用顺序
        s6.replacePage(0, {});
        RenderTask ct{};
        ct.type = RenderTaskType::ClearPage;
        ct.pageIndex = 0;
        w6.submit(ct);
        QThread::msleep(300);
        const int after = countInkPixels();
        std::printf("    清页后页缓存笔迹像素数=%d 矢量笔迹数=%d\n",
                    after, int(s6.pageStrokes(0).size()));
        check(s6.pageStrokes(0).isEmpty(), "A8 清页后矢量数据为空");
        check(after == 0, "A8 清页后页缓存已清空（清页功能正常）");

        th6.quit();
        th6.wait();
    }

    std::printf("RESULT: %s\n", g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
EOF

echo ""
echo "=== 编译并运行审查专项测试 ==="
QTINC=/usr/include/x86_64-linux-gnu/qt6
MOCBIN=$(ls /usr/lib/qt6/libexec/moc /usr/lib/x86_64-linux-gnu/qt6/libexec/moc 2>/dev/null | head -1)
[ -n "$MOCBIN" ] || { echo "找不到 moc"; exit 1; }
"$MOCBIN" "$SRC/src/common/Contracts.h" -o "$D/moc_Contracts.cpp" || { echo "moc 生成失败"; exit 1; }

g++ -std=c++17 -fPIC -O1 "$D/test_audit.cpp" "$D/moc_Contracts.cpp" \
    -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" -I"$QTINC/QtGui" \
    "$D/b/src/ink/liblpink.a" \
    -lQt6Core -lQt6Gui -lpthread \
    -o "$D/test_audit" 2>&1 | head -30
[ -x "$D/test_audit" ] || { echo "专项测试编译失败"; exit 1; }

"$D/test_audit"

# ===========================================================================
# WPS 页面链路专项（A11 页码越界校验 / A12 加载项离线登记格式）
#
#   A11 缺陷：PageTracker 只校验 0~1e6，未与已确认总页数（Slides.Count）
#       交叉校验。加载项读到半切换态或被伪造的回环事件上报 page=99/total=20
#       时会被采纳，批注切到不存在的页（当前页笔迹瞬间消失）。
#   A12 缺陷：WpsAddonInstaller 把加载项装到 jsaddons/loongpen 并把
#       publish.xml 的 url 写成 file:// 绝对路径。WPS 官方文档的条目结构是
#       相对 url；wpsjs build --exe 产出的离线包布局为 <名称>_<版本> 目录 +
#       同名相对 url。绝对路径会让 WPS 找不到加载项（页码桥整体失效）。
# ===========================================================================
echo ""
echo "=== 编译并运行 WPS 页面链路专项测试（A11 页码越界 / A12 加载项登记）==="
"$MOCBIN" "$SRC/src/wps/PageTracker.h" -o "$D/moc_PageTracker.cpp" \
    || { echo "moc PageTracker 生成失败"; exit 1; }

cat > "$D/test_wps.cpp" <<'WPSEOF'
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>

#include <cstdio>

#include "wps/PageTracker.h"
#include "wps/WpsAddonInstaller.h"

using namespace lp;

static int g_fail = 0;
static void check(bool cond, const char* what)
{
    std::printf("%s %s\n", cond ? "[OK]" : "[NG]", what);
    if (!cond) ++g_fail;
}

static BridgeEvent ev(BridgeEventType t, int page, int total)
{
    BridgeEvent e;
    e.type = t;
    e.page = page;
    e.totalPages = total;
    return e;
}

static bool writeFile(const QString& path, const QByteArray& data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    return f.write(data) == data.size();
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // =====================================================================
    // A11：页码与总页数交叉校验 + 同页去重
    // =====================================================================
    {
        PageTracker pt;
        int count = 0;
        int last = -1;
        QObject::connect(&pt, &PageTracker::pageConfirmed,
                         [&](int p) { ++count; last = p; });

        pt.onBridgeEvent(ev(BridgeEventType::Heartbeat, 1, 20));   // 总页数=20，页=1
        std::printf("    心跳 page=1 total=20 → 发布次数=%d 当前页=%d\n", count, last);
        check(count == 1 && last == 1, "A11 合法页码被采纳");
        check(pt.totalPages() == 20, "A11 总页数（Slides.Count）被同步");

        const int before = count;
        pt.submitAuthoritativePage(21, QStringLiteral("wps-addon"));   // 超出 20
        std::printf("    page=21 / total=20 → 发布次数=%d（期望仍为 %d）\n", count, before);
        check(count == before, "A11 超出总页数的页码被丢弃");

        pt.submitAuthoritativePage(0, QStringLiteral("wps-addon"));
        check(count == before, "A11 页码 0 被丢弃（WPS SlideIndex 从 1 起）");

        pt.submitAuthoritativePage(20, QStringLiteral("wps-addon"));
        check(last == 20, "A11 合法末页（page==total）可采纳");

        const int c2 = count;
        pt.submitAuthoritativePage(20, QStringLiteral("wps-addon"));
        check(count == c2, "A11 同页重复上报不重复发布（去抖）");

        // 应急推算来源不受交叉校验限制（现场开关语义保持不变）
        pt.submitAuthoritativePage(0, QStringLiteral("legacy-infer"));
        check(last == 0, "A11 legacy-infer 不受总页数校验限制");
    }

    // =====================================================================
    // A17：只有 D-Bus 页码的环境，进入放映不得先回落页 0
    //   缺陷（修复前）：beginSession 只认"加载项桥刚确认过页码"，D-Bus 来源
    //   即使刚确认过当前页也会被复位为页 0 —— 教师从第 N>1 页进入放映后立刻
    //   书写的笔迹落到不存在的页 0（WPS SlideIndex 从 1 起），翻回第 N 页后
    //   也看不见。期望：任一权威来源的新鲜页码都可沿用到新会话。
    // =====================================================================
    {
        PageTracker pt;
        int count = 0;
        int last = -1;
        QObject::connect(&pt, &PageTracker::pageConfirmed,
                         [&](int p) { ++count; last = p; });
        pt.submitAuthoritativePage(3, QStringLiteral("dbus"));   // 放映前 D-Bus 已确认当前页
        pt.beginSession();                                       // 进入放映
        std::printf("    A17 进入放映后 当前页=%d 发布次数=%d\n",
                    pt.currentPage(), count);
        check(pt.currentPage() == 3,
              "A17 D-Bus 新鲜页码在进入放映时被保留（不回落页 0）");
        check(count == 1 && last == 3, "A17 进入放映未额外发布页 0");

        pt.resetSession();          // 退出放映：权威页码新鲜度作废
        check(pt.currentPage() == 0, "A17 退出放映复位为页 0");
        pt.beginSession();          // 无新上报直接重入
        check(pt.currentPage() == 0,
              "A17 退出后新鲜度作废：无新上报时重入仍从页 0 起（不沿用旧页码）");
    }

    // =====================================================================
    // A12：加载项离线登记格式（目录名 = 相对 url；保留其它加载项）
    // =====================================================================
    {
        QTemporaryDir tmp;
        check(tmp.isValid(), "A12 临时目录可用");
        const QString srcDir = tmp.path() + "/addon-src";
        const QString userData = tmp.path() + "/user-data";
        QDir().mkpath(srcDir);
        check(writeFile(srcDir + "/index.html",
                        "<!DOCTYPE html><script src=\"main.js\"></script>\n"),
              "A12 准备 index.html（WPS 入口网页，缺它 main.js 不会执行）");
        check(writeFile(srcDir + "/main.js", "// main\n"), "A12 准备 main.js");
        check(writeFile(srcDir + "/ribbon.xml", "<customUI/>\n"), "A12 准备 ribbon.xml");
        check(writeFile(srcDir + "/manifest.xml",
                        "<JsPlugin><ApiVersion>1.0.0</ApiVersion>"
                        "<Name>loongpen</Name></JsPlugin>\n"),
              "A12 准备 manifest.xml（官方加载项清单）");

        const QString jsaddons = userData + "/Kingsoft/wps/jsaddons";
        QDir().mkpath(jsaddons);
        // 模拟现场：已登记别家加载项，且本软件是旧格式（绝对 file:// url）
        check(writeFile(jsaddons + "/publish.xml",
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                        "<jsplugins>\n"
                        "  <jsplugin name=\"other\" version=\"2.0\" type=\"et\" url=\"other_2.0\"/>\n"
                        "  <jsplugin name=\"loongpen\" version=\"0.9\" type=\"wpp\""
                        " url=\"file:///old/loongpen\"/>\n"
                        "</jsplugins>\n"),
              "A12 准备既有 publish.xml");

        const AddonInstallResult r = ensureWpsAddonInstalled(srcDir, userData);
        std::printf("    安装结果 state=%d message=%s\n", int(r.state),
                    r.message.toUtf8().constData());
        check(r.state == AddonInstallResult::State::Installed
                  || r.state == AddonInstallResult::State::Updated,
              "A12 安装成功");

        check(QFile::exists(jsaddons + "/loongpen_1.0.0/main.js"),
              "A12 加载项装入 <名称>_<版本> 目录");
        check(QFile::exists(jsaddons + "/loongpen_1.0.0/ribbon.xml"),
              "A12 ribbon.xml 一并装入");
        check(QFile::exists(jsaddons + "/loongpen_1.0.0/index.html"),
              "A12 index.html 一并装入（WPS 入口网页）");
        check(QFile::exists(jsaddons + "/loongpen_1.0.0/manifest.xml"),
              "A12 manifest.xml 一并装入（官方加载项清单）");

        QFile pf(jsaddons + "/publish.xml");
        check(pf.open(QIODevice::ReadOnly), "A12 publish.xml 可读");
        const QString xml = QString::fromUtf8(pf.readAll());
        pf.close();
        std::printf("    publish.xml=%s\n", xml.toUtf8().constData());
        check(xml.contains("url=\"loongpen_1.0.0\""),
              "A12 url 为相对目录名（不是 file:// 绝对路径）");
        check(!xml.contains("file://"),
              "A12 旧的 file:// url 已被替换");
        check(xml.contains("name=\"loongpen\"") && xml.contains("type=\"wpp\""),
              "A12 条目含 name/type=wpp");
        check(xml.contains("enable=\"enable_dev\""),
              "A12 条目含 enable=enable_dev（官方离线安装格式）");
        check(xml.contains("name=\"other\""),
              "A12 其它加载项条目被保留（未整文件覆盖）");
        check(xml.count("name=\"loongpen\"") == 1,
              "A12 只保留一个 loongpen 条目");

        const AddonInstallResult r2 = ensureWpsAddonInstalled(srcDir, userData);
        check(r2.state == AddonInstallResult::State::AlreadyInstalled,
              "A12 二次执行幂等（已是最新）");

        // =================================================================
        // A13：WPS 改写加载项目录后，再次登录不得覆盖
        //   现象：WPS 启动时会在加载项目录里自动生成/校验 index.html，
        //   若本软件每次登录都覆盖回打包版本，WPS 每次启动都会提示
        //   "加载项已被修改 / Main resource content verification failed"。
        //   修复后：指纹命中即零写入，WPS 改写的文件保持原样。
        // =================================================================
        const QString idxPath = jsaddons + "/loongpen_1.0.0/index.html";
        const QString wpsHtml =
            "<!-- auto-generated by WPS -->\n<script src=\"main.js\"></script>\n";
        check(writeFile(idxPath, wpsHtml.toUtf8()), "A13 模拟 WPS 改写 index.html");
        const QString pubPath = jsaddons + "/publish.xml";
        QFile pubR(pubPath);
        check(pubR.open(QIODevice::ReadOnly), "A13 读取 publish.xml");
        QString pubBefore = QString::fromUtf8(pubR.readAll());
        pubR.close();
        // 模拟 WPS 把 enable 规范化成别的取值（不是 enable_dev）
        pubBefore.replace("enable=\"enable_dev\"", "enable=\"enable\"");
        check(writeFile(pubPath, pubBefore.toUtf8()), "A13 模拟 WPS 改写 enable 字段");

        const AddonInstallResult r3 = ensureWpsAddonInstalled(srcDir, userData);
        std::printf("    A13 再次执行 state=%d message=%s\n", int(r3.state),
                    r3.message.toUtf8().constData());
        check(r3.state == AddonInstallResult::State::AlreadyInstalled,
              "A13 WPS 改写后再次登录判定已是最新（不重装）");
        QFile idxR(idxPath);
        check(idxR.open(QIODevice::ReadOnly), "A13 index.html 可读");
        const QString idxAfter = QString::fromUtf8(idxR.readAll());
        idxR.close();
        check(idxAfter == wpsHtml,
              "A13 WPS 生成的 index.html 未被覆盖（消除“已被修改”提示的往复）");
        QFile pubR2(pubPath);
        check(pubR2.open(QIODevice::ReadOnly), "A13 publish.xml 可读");
        const QString pubAfter = QString::fromUtf8(pubR2.readAll());
        pubR2.close();
        check(pubAfter == pubBefore,
              "A13 WPS 改写过的 publish.xml 未被重写（不因 enable 取值拉锯）");

        // =================================================================
        // A14：源内容真的变化时必须重装（不能把升级路径堵死）
        // =================================================================
        check(writeFile(srcDir + "/main.js", "// main v2\n"), "A14 更新源 main.js");
        const AddonInstallResult r4 = ensureWpsAddonInstalled(srcDir, userData);
        std::printf("    A14 源内容变更后 state=%d\n", int(r4.state));
        check(r4.state == AddonInstallResult::State::Updated
                  || r4.state == AddonInstallResult::State::Installed,
              "A14 源内容变化触发重新安装（升级不被指纹拦截）");
        QFile mainR(jsaddons + "/loongpen_1.0.0/main.js");
        check(mainR.open(QIODevice::ReadOnly), "A14 目标 main.js 可读");
        const QString mainAfter = QString::fromUtf8(mainR.readAll());
        mainR.close();
        check(mainAfter == "// main v2\n", "A14 新内容已写入目标目录");

        // =================================================================
        // A15：enable 缺失时必须补写
        //   指纹命中路径若把 enable 也视为"无需处理"，旧格式条目（缺 enable）
        //   就永远补不上——WPS 会把该条目视作未启用，加载项装了也不加载。
        // =================================================================
        QFile pubR3(pubPath);
        check(pubR3.open(QIODevice::ReadOnly), "A15 读取 publish.xml");
        QString pubNoEnable = QString::fromUtf8(pubR3.readAll());
        pubR3.close();
        pubNoEnable.replace(" enable=\"enable\"", "");
        check(writeFile(pubPath, pubNoEnable.toUtf8()), "A15 模拟条目缺 enable");
        const AddonInstallResult r5 = ensureWpsAddonInstalled(srcDir, userData);
        std::printf("    A15 缺 enable 时 state=%d\n", int(r5.state));
        check(r5.state == AddonInstallResult::State::Updated
                  || r5.state == AddonInstallResult::State::Installed,
              "A15 enable 缺失触发补写登记");
        QFile pubR4(pubPath);
        check(pubR4.open(QIODevice::ReadOnly), "A15 publish.xml 可读");
        const QString pubFinal = QString::fromUtf8(pubR4.readAll());
        pubR4.close();
        check(pubFinal.contains("enable=\"enable_dev\""),
              "A15 条目已被补回 enable=enable_dev");
    }

    std::printf("RESULT: %s\n", g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
WPSEOF

g++ -std=c++17 -fPIC -O1 "$D/test_wps.cpp" "$D/moc_PageTracker.cpp" \
    "$SRC/src/wps/PageTracker.cpp" "$SRC/src/wps/WpsAddonInstaller.cpp" \
    -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" \
    -lQt6Core -lpthread \
    -o "$D/test_wps" 2>&1 | head -30
[ -x "$D/test_wps" ] || { echo "WPS 页面链路测试编译失败"; exit 1; }
"$D/test_wps" || exit 1

# ===========================================================================
# 第二部分：UI 侧缺陷复现（需 Qt Widgets；用 offscreen 平台，无需 X 服务）
#   A9  双侧边栏状态一致性：左右复用同一份 SidebarState（单一数据源），
#       任一侧点批注/橡皮/箭头，两侧的激活态与面板显隐必须完全同步；
#       全局批注模式由该共享状态唯一推导，两侧不得出现"一侧已切换、另一侧
#       仍留在旧态"或"模式与两侧状态不符"的错位。
#       缺陷（修复前）：两侧各自维护 m_activeTool/m_panelVisible，
#       AppController::recomputeInkMode 依赖 activeMode() 做多端重算 →
#       一侧点击不会传播到另一侧（右侧面板/高亮不渲染），且取消瞬间读到
#       过期状态导致全局模式残留或与另一侧冲突。
#   A10 Icons 绘制不得越出图标矩形（越界即被 QPainter 裁剪）
#       缺陷：drawPen 写死像素偏移（+6/-6、+16/+4、+14/+8），图形外接盒
#       约 34×29 本就大于 30px 参考画布 → 30px/24px 图标下笔杆末端与右侧线
#       被裁掉（实测 83/89 个墨迹像素落在矩形之外）。
# ===========================================================================
echo ""
echo "=== 编译并运行 UI 专项测试（A9 双侧状态同步 / A10 图标越界）==="

cat > "$D/test_audit_ui.cpp" <<'UIEOF'
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QRectF>
#include <QSettings>
#include <QThread>
#include <QToolButton>
#include <QVariant>

#include <cstdio>

#include "common/Contracts.h"
#include "ink/DefaultPreset.h"
#include "ink/InkInputHandler.h"
#include "ink/InkStoreImpl.h"
#include "ink/PenSettingsImpl.h"
#include "ui/EraserPanel.h"
#include "ui/Icons.h"
#include "ui/PenPanel.h"
#include "ui/SidebarState.h"
#include "ui/SidebarWidget.h"

using namespace lp;

static int g_fail = 0;
static void check(bool cond, const char* what)
{
    std::printf("%s %s\n", cond ? "[OK]" : "[NG]", what);
    if (!cond) ++g_fail;
}

// ---------------------------------------------------------------------------
// A9：复刻 AppController 的单源装配（两侧共用 SidebarState + 由其推导模式）
// ---------------------------------------------------------------------------
static InkMode g_mode = InkMode::None;

static InkMode modeOf(const SidebarState& s)   // 等价 AppController::onSidebarStateChanged
{
    switch (s.activeTool()) {
    case SidebarState::Pen:    return InkMode::Pen;
    case SidebarState::Eraser: return InkMode::Eraser;
    default:                   return InkMode::None;
    }
}
// 按钮序号：0 上一页 1 下一页 2 批注 3 橡皮 4 退出
static void click(SidebarWidget* bar, int btnId)
{
    QMetaObject::invokeMethod(bar, "onButtonClicked", Qt::DirectConnection,
                              Q_ARG(int, btnId));
}
// 等价"点箭头/收起面板"（SidebarWidget 私有槽）
static void arrow(SidebarWidget* bar)
{
    QMetaObject::invokeMethod(bar, "onArrowClicked", Qt::DirectConnection);
}
static void closePanel(SidebarWidget* bar)
{
    QMetaObject::invokeMethod(bar, "onPanelClosed", Qt::DirectConnection);
}

// 驱动事件循环一段时间（收起/展开为逐帧过渡，须让节拍跑完再断言终态）
static void waitTransition(int ms = 340)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
}

// 驱动事件循环直到两侧栏高都落在展开(326)/收起(56)之间（过渡中途）
static bool waitMidTransition(SidebarWidget* a, SidebarWidget* b, int timeoutMs = 180)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        if (a->height() < 326 && a->height() > 56
            && b->height() < 326 && b->height() > 56)
            return true;
        QThread::msleep(2);
    }
    return false;
}

static void testSidebarSync()
{
    SidebarState state;
    QObject::connect(&state, &SidebarState::changed,
                     [&state]() { g_mode = modeOf(state); });
    SidebarWidget left(SidebarWidget::Side::Left, &state);
    SidebarWidget right(SidebarWidget::Side::Right, &state);
    left.setAvailableHeight(800);
    right.setAvailableHeight(800);
    left.show();
    right.show();

    // —— 单侧点击 → 两侧同时激活 ——
    click(&left, 2);
    check(g_mode == InkMode::Pen, "A9 左侧点【批注】→ 全局模式 Pen");
    check(left.activeMode() == InkMode::Pen && right.activeMode() == InkMode::Pen,
          "A9 左侧激活批注 → 两侧模式均为 Pen（状态一致）");
    click(&left, 2);
    check(g_mode == InkMode::None
              && left.activeMode() == InkMode::None && right.activeMode() == InkMode::None,
          "A9 再点【批注】取消 → 两侧同时回 None（不得残留）");

    click(&left, 3);
    check(left.activeMode() == InkMode::Eraser && right.activeMode() == InkMode::Eraser,
          "A9 左侧点【橡皮】→ 两侧模式均为 Eraser");

    // —— 自右侧触发，两侧同样同步（覆盖"从右侧栏触发切换"场景）——
    click(&right, 2);
    check(g_mode == InkMode::Pen
              && left.activeMode() == InkMode::Pen && right.activeMode() == InkMode::Pen,
          "A9 右侧点【批注】覆盖左侧【橡皮】→ 两侧同步为 Pen");

    // —— 交叉切换不得留错位 ——
    click(&left, 3);
    check(g_mode == InkMode::Eraser
              && left.activeMode() == InkMode::Eraser && right.activeMode() == InkMode::Eraser,
          "A9 左侧切【橡皮】→ 两侧同步为 Eraser（无单向切换残留）");
    click(&right, 3);
    check(g_mode == InkMode::None
              && left.activeMode() == InkMode::None && right.activeMode() == InkMode::None,
          "A9 右侧再点【橡皮】→ 两侧同时取消");

    // —— 面板显隐同步：任一侧箭头/收起都写入共享状态 ——
    click(&left, 2);
    check(!state.panelVisible(),
          "A9 点按钮只弹箭头 → 共享面板状态为隐藏（两侧一致）");
    arrow(&left);
    check(state.panelVisible() && state.activeTool() == SidebarState::Pen,
          "A9 左侧点箭头 → 共享面板状态=显示（两侧同步展开）");
    arrow(&right);
    check(!state.panelVisible(),
          "A9 右侧再点箭头 → 共享面板状态=隐藏（两侧同步收起）");
    arrow(&left);
    closePanel(&right);
    check(!state.panelVisible(),
          "A9 右侧面板收起 → 共享状态同步收起（左侧同步）");

    // —— 开始批注/擦除仅收起二级菜单：主侧边栏必须保持展开 ——
    check(!state.collapsed() && state.activeTool() == SidebarState::Pen,
          "A9b 前置：批注已激活、面板已收起、侧栏展开");
    state.closePanelForAnnotating();
    check(!state.collapsed() && !state.panelVisible(),
          "A9b 面板未展开时开始批注：无面板可收，主侧边栏保持展开");
    state.togglePanel();                       // 打开软笔参数面板
    state.closePanelForAnnotating();           // 教师落笔（笔迹建立）
    check(!state.panelVisible(),
          "A9b 软笔参数面板展开时开始绘画 → 仅收起二级参数面板");
    check(!state.collapsed() && left.height() == 326 && right.height() == 326,
          "A9b 开始绘画后主侧边栏保持展开（两侧栏高仍为 326）");
    check(state.activeTool() == SidebarState::Pen,
          "A9b 自动收面板不影响激活工具（仍为 Pen，箭头保留）");
    state.togglePanel();
    check(state.panelVisible(), "A9b 再点箭头可重新弹出参数面板（无需重新选工具）");

    // —— 橡皮：开始擦除同样只收二级面板 ——
    state.toggleTool(SidebarState::Eraser);    // 切橡皮（同时关闭面板）
    state.togglePanel();                       // 打开橡皮参数面板
    state.closePanelForAnnotating();           // 教师开始擦除
    check(!state.panelVisible() && !state.collapsed(),
          "A9b 橡皮面板展开时开始擦除 → 仅收起二级面板，主侧边栏保持展开");
    check(state.activeTool() == SidebarState::Eraser,
          "A9b 擦除自动收面板不影响激活工具（仍为 Eraser）");
    check(left.height() == 326 && right.height() == 326,
          "A9b 擦除后两侧栏高仍为 326（主侧边栏未被收起）");

    // —— 橡皮【清页】：收起二级菜单并自动切回「批注」选中态 ——
    check(state.activeTool() == SidebarState::Eraser && !state.panelVisible(),
          "A9c 前置：橡皮已激活、面板已收起");
    state.togglePanel();                       // 打开橡皮参数面板（真实可达路径）
    state.switchToPenAfterClear();             // 点【清页】
    check(!state.panelVisible() && state.activeTool() == SidebarState::Pen,
          "A9c 橡皮面板点【清页】→ 收起二级菜单并切回批注选中态");
    check(!state.collapsed() && left.height() == 326 && right.height() == 326,
          "A9c 清页后主侧边栏保持展开（两侧栏高仍为 326）");
    state.switchToPenAfterClear();
    check(state.activeTool() == SidebarState::Pen && !state.panelVisible(),
          "A9c 已在批注态时重复清页不取消选中（幂等，非 toggle 语义）");
}

// ---------------------------------------------------------------------------
// A11：收起/展开（双侧联动 + 栏高收缩 + 不跨放映保存）
//   点「收起」→ 共享状态收起、两侧栏高同步收缩为单按钮高；点「展开」→ 复原；
//   收起态只在本场放映有效：退出放映的 reset() 必须把它复位为展开，
//   新建实例也不得从任何本地存储读回旧状态。
// ---------------------------------------------------------------------------
static void testSidebarCollapse()
{
    QSettings().clear();   // 清掉历史版本可能残留的持久化记录
    {
        SidebarState state;
        check(!state.collapsed(), "A11 无持久化记录时默认展开");
        SidebarWidget left(SidebarWidget::Side::Left, &state);
        SidebarWidget right(SidebarWidget::Side::Right, &state);
        left.setAvailableHeight(800);
        right.setAvailableHeight(800);
        left.show();
        right.show();
        check(left.height() == 326 && right.height() == 326,
              "A11 展开态栏高 326（6 按钮：5 功能 + 收起/展开）");

        click(&left, 5);                                   // 左栏【收起】
        check(state.collapsed(), "A11 左侧点【收起】→ 共享状态=收起");
        check(left.height() == 326 && right.height() == 326,
              "A11 收起过渡非瞬跳：点击瞬间两侧仍为展开栏高");
        check(waitMidTransition(&left, &right),
              "A11 收起过渡中途：两侧栏高同步落在展开/收起之间");
        waitTransition();
        check(left.height() == 56 && right.height() == 56,
              "A11 收起后两侧栏高同步收缩为 56（单按钮高）");

        // 边界：可用客户区高度小于收起态所需高度时，栏高须按客户区钳制（不溢出）
        left.setAvailableHeight(40);
        right.setAvailableHeight(40);
        check(left.height() == 40 && right.height() == 40,
              "A11 收起态栏高按可用客户区高度钳制（40<56 → 40，不溢出客户区）");
        left.setAvailableHeight(800);
        right.setAvailableHeight(800);
        check(left.height() == 56 && right.height() == 56,
              "A11 客户区恢复后收起态栏高回到 56");

        click(&right, 5);                                  // 右栏【展开】
        check(!state.collapsed(), "A11 右侧点【展开】→ 共享状态=展开（双侧联动）");
        check(left.height() == 56 && right.height() == 56,
              "A11 展开过渡非瞬跳：点击瞬间两侧仍为收起栏高");
        check(waitMidTransition(&left, &right),
              "A11 展开过渡中途：两侧栏高同步落在收起/展开之间");
        waitTransition();
        check(left.height() == 326 && right.height() == 326,
              "A11 展开后两侧栏高同步复原为 326");

        click(&left, 5);                                   // 再次收起
        state.reset();                                     // 模拟退出/重入放映
        check(!state.collapsed(),
              "A11 退出放映 reset() 后收起态复位为展开（不跨会话保存）");
    }
    {
        SidebarState again;                                // 新实例：不得读回任何旧状态
        check(!again.collapsed(),
              "A11 状态不落盘：新实例默认展开（无本地持久化）");
    }
    QSettings().clear();   // 清理，避免影响其它用例与正式应用
}

// ---------------------------------------------------------------------------
// A20：批注快捷选色区（点击批注在侧栏批注按钮下方展开 3 个色块）
//   默认关闭；开启后激活批注 → 栏高平滑增加（326 → 460），三色块从上至下
//   按配置（默认红/蓝/绿）排列并可点选换色，双侧选中态同步；切走/关闭/收起
//   均平滑收回，栏高复原；客户区过矮仍按可用高度钳制。
// ---------------------------------------------------------------------------
static QVector<QPushButton*> quickButtons(SidebarWidget* bar)
{
    QVector<QPushButton*> result;
    for (QPushButton* b : bar->findChildren<QPushButton*>()) {
        if (b->objectName().startsWith(QStringLiteral("sidebarQuickColor")))
            result.append(b);
    }
    std::sort(result.begin(), result.end(), [](QPushButton* a, QPushButton* b) {
        return a->property("quickSlot").toInt() < b->property("quickSlot").toInt();
    });
    return result;
}

static void testQuickColors()
{
    PenSettingsImpl::instance()->setPenColor(DefaultPreset::colorFromName(QStringLiteral("red")));
    SidebarState state;
    SidebarWidget left(SidebarWidget::Side::Left, &state);
    SidebarWidget right(SidebarWidget::Side::Right, &state);
    left.setAvailableHeight(800);
    right.setAvailableHeight(800);
    left.show();
    right.show();

    QWidget* leftBox = left.findChild<QWidget*>(QStringLiteral("sidebarQuickColorBox"));
    QWidget* rightBox = right.findChild<QWidget*>(QStringLiteral("sidebarQuickColorBox"));
    check(leftBox != nullptr && rightBox != nullptr, "A20 两侧均创建快捷选色容器");
    check(!state.quickColorEnabled() && state.quickColors() == QStringList({ "red", "blue", "green" }),
          "A20 快捷选色默认关闭且默认顺序为红/蓝/绿");

    // 默认关闭：点击批注不展开快捷区
    click(&left, 2);
    check(state.activeTool() == SidebarState::Pen, "A20 前置：已激活批注");
    check(left.height() == 326 && right.height() == 326 && !leftBox->isVisible(),
          "A20 功能关闭时点击批注不展开快捷区（栏高仍 326）");

    // 开启功能（批注已激活）：两侧平滑展开快捷区，栏高 326 → 460
    state.applyQuickColors(true, { "red", "blue", "green" });
    check(left.height() == 326 && right.height() == 326,
          "A20 开启快捷颜色非瞬跳：点击瞬间栏高仍为 326");
    waitTransition();
    check(left.height() == 460 && right.height() == 460,
          "A20 激活批注且开启功能：两侧栏高平滑增至 460（326+间距6+选区128）");
    check(leftBox->isVisible() && rightBox->isVisible(), "A20 两侧快捷选色区均已展开");

    auto lb = quickButtons(&left);
    auto rb = quickButtons(&right);
    check(lb.size() == 3 && rb.size() == 3, "A20 两侧各有 3 个快捷色块");
    if (lb.size() == 3) {
        check(lb[0]->property("quickColorName").toString() == QLatin1String("red")
                  && lb[1]->property("quickColorName").toString() == QLatin1String("blue")
                  && lb[2]->property("quickColorName").toString() == QLatin1String("green"),
              "A20 默认从上至下对应红/蓝/绿");
        check(lb[0]->y() < lb[1]->y() && lb[1]->y() < lb[2]->y(),
              "A20 三个色块从上至下纵向排列");
        check(lb[0]->isChecked() && !lb[1]->isChecked() && !lb[2]->isChecked(),
              "A20 当前笔色（红）对应色块处于选中态");
    }

    // 点选第二个色块（蓝）→ 笔色切换，两侧选中态同步
    if (lb.size() == 3 && rb.size() == 3) {
        lb[1]->click();
        check(DefaultPreset::colorName(PenSettingsImpl::instance()->penColor()) == QLatin1String("blue"),
              "A20 点选蓝色快捷块 → 当前笔色切换为蓝色");
        check(!lb[0]->isChecked() && lb[1]->isChecked() && !lb[2]->isChecked()
                  && !rb[0]->isChecked() && rb[1]->isChecked() && !rb[2]->isChecked(),
              "A20 换色后两侧快捷块选中态同步更新");
    }

    // 自定义三色（绿/黄/黑）
    state.applyQuickColors(true, { "green", "yellow", "black" });
    waitTransition(60);
    lb = quickButtons(&left);
    check(lb.size() == 3
              && lb[0]->property("quickColorName").toString() == QLatin1String("green")
              && lb[1]->property("quickColorName").toString() == QLatin1String("yellow")
              && lb[2]->property("quickColorName").toString() == QLatin1String("black"),
          "A20 配置调整后快捷三色按新顺序重排（绿/黄/黑）");
    if (lb.size() == 3 && lb[0]->isChecked()) {
        lb[0]->click();
        check(DefaultPreset::colorName(PenSettingsImpl::instance()->penColor()) == QLatin1String("green"),
              "A20 新配色点选绿色快捷块 → 笔色切换为绿色");
    }

    // 客户区过矮：快速选区展开状态仍按可用高度钳制
    left.setAvailableHeight(400);
    right.setAvailableHeight(400);
    check(left.height() == 400 && right.height() == 400,
          "A20 展开态栏高按客户区钳制（400<460 → 400）");
    left.setAvailableHeight(800);
    right.setAvailableHeight(800);
    check(left.height() == 460 && right.height() == 460,
          "A20 客户区恢复后栏高回到 460");

    // 取消批注（再点一次）：快捷区平滑收起，栏高回 326
    click(&right, 2);
    check(left.height() == 460 && right.height() == 460,
          "A20 取消批注非瞬跳：点击瞬间栏高仍为 460");
    waitTransition();
    check(left.height() == 326 && right.height() == 326 && !leftBox->isVisible(),
          "A20 取消批注后快捷区收起、栏高回 326");

    // 收起/展开与快捷区叠加：栏高分别 56 / 460
    click(&left, 2);   // 重新激活批注
    waitTransition();
    check(left.height() == 460 && right.height() == 460, "A20 重新激活批注后快捷区再次展开");
    click(&left, 5);   // 收起侧栏
    waitTransition();
    check(left.height() == 56 && right.height() == 56 && !leftBox->isVisible(),
          "A20 快捷区展开时收起侧栏 → 收拢为 56 且快捷区隐藏");
    click(&right, 5);  // 展开侧栏
    waitTransition();
    check(left.height() == 460 && right.height() == 460 && leftBox->isVisible(),
          "A20 展开侧栏且批注仍激活 → 完整展开到 460（含快捷区）");

    // 关闭功能（批注仍激活）：快捷区平滑收起
    state.applyQuickColors(false, { "red", "blue", "green" });
    waitTransition();
    check(left.height() == 326 && right.height() == 326 && !leftBox->isVisible(),
          "A20 关闭快捷颜色功能后选区收起、栏高回 326");

    // reset 复位为默认：关闭 + 红/蓝/绿
    state.applyQuickColors(true, { "black", "yellow", "white" });
    waitTransition();
    state.reset();
    check(!state.quickColorEnabled()
              && state.quickColors() == QStringList({ "red", "blue", "green" }),
          "A20 退出放映 reset() 后快捷颜色复位为关闭 + 红/蓝/绿");
    PenSettingsImpl::instance()->setPenColor(DefaultPreset::colorFromName(QStringLiteral("red")));
}

// ---------------------------------------------------------------------------
// A13：整栏上下拖动（含收起态「展开」按钮）
//   修复前：侧边栏固定在客户区居中，无法上下移动；收起后的小「展开」按钮
//   同样固定，遮挡内容时只能收起/展开，不能挪开。
//   期望：按住任意位置移动超过 6px → 整栏移动；未超阈值仍是点击；
//   拖动不得误触发按钮 clicked；越界钳制在客户区内；退出放映回居中。
// ---------------------------------------------------------------------------
static QToolButton* toggleButton(SidebarWidget* bar)
{
    for (QToolButton* b : bar->findChildren<QToolButton*>()) {
        const QString t = b->text();
        if (t == QString::fromUtf8("收起") || t == QString::fromUtf8("展开"))
            return b;
    }
    return nullptr;
}

static QToolButton* buttonByText(SidebarWidget* bar, const char* text)
{
    for (QToolButton* b : bar->findChildren<QToolButton*>()) {
        if (b->text() == QString::fromUtf8(text))
            return b;
    }
    return nullptr;
}

static void sendMouse(QWidget* w, QEvent::Type type, const QPoint& local,
                      const QPoint& global, Qt::MouseButton button,
                      Qt::MouseButtons buttons)
{
    QMouseEvent e(type, QPointF(local), QPointF(global), button, buttons,
                  Qt::NoModifier);
    QApplication::sendEvent(w, &e);
}

// 在按钮上完成一次"按住 → 纵向移动 dy → 抬起"的手势
static void dragBy(QWidget* btn, int dy)
{
    const QPoint local(24, 24);
    const QPoint g0 = btn->mapToGlobal(local);
    const QPoint g1 = g0 + QPoint(0, dy);
    sendMouse(btn, QEvent::MouseButtonPress, local, g0,
              Qt::LeftButton, Qt::LeftButton);
    sendMouse(btn, QEvent::MouseMove, local + QPoint(0, dy), g1,
              Qt::NoButton, Qt::LeftButton);
    sendMouse(btn, QEvent::MouseButtonRelease, local + QPoint(0, dy), g1,
              Qt::LeftButton, Qt::NoButton);
}

static void testSidebarDrag()
{
    QSettings().clear();
    SidebarState state;
    SidebarWidget left(SidebarWidget::Side::Left, &state);
    left.setAvailableHeight(800);
    const QRect client(0, 0, 1280, 800);
    left.move(client.left(), (client.height() - left.height()) / 2);  // 等价 layoutUi
    left.positionPanels(client);   // 注入客户区（拖动钳制基准）
    left.show();

    click(&left, 5);   // 收起：只剩「展开」按钮
    waitTransition();  // 等收拢过渡播完再测拖动
    check(state.collapsed(), "A13 已进入收起态");
    QToolButton* toggle = toggleButton(&left);
    check(toggle != nullptr, "A13 收起态存在「展开」按钮（可作拖动把手）");
    if (!toggle)
        return;

    // —— 拖动「展开」按钮：整栏跟随下移，且不得触发 clicked ——
    const int y0 = left.y();
    dragBy(toggle, 40);
    std::printf("    拖动「展开」按钮 +40：栏顶 y %d → %d\n", y0, left.y());
    check(left.y() == y0 + 40, "A13 拖动「展开」按钮使整栏下移 40px");
    check(state.collapsed(), "A13 拖动不会误触发展开/收起 click");
    // 共享的是"栏中心占客户区高度"的比例（非顶边比例）：收起/展开换栏高时不跳位
    const qreal expectRatio = qreal(y0 + 40 + left.height() / 2)
                              / qreal(client.height());
    check(qAbs(state.barCenterRatio() - expectRatio) < 0.02,
          "A13 拖动写入栏中心比例（供另一侧同步）");

    // —— 越界钳制：向下超拖必须停在客户区底端 ——
    dragBy(toggle, 1000);
    check(left.y() == client.height() - left.height(),
          "A13 向下超拖被钳制在客户区底端");
    const qreal bottomRatio = (client.height() - left.height() / 2.0)
                              / client.height();
    check(qAbs(state.barCenterRatio() - bottomRatio) < 0.01,
          "A13 到底时中心比例与钳制后的实际位置一致");

    // —— 拖动后轻点：仍是普通点击（展开）——
    {
        const QPoint local(24, 24);
        const QPoint g = toggle->mapToGlobal(local);
        sendMouse(toggle, QEvent::MouseButtonPress, local, g,
                  Qt::LeftButton, Qt::LeftButton);
        sendMouse(toggle, QEvent::MouseButtonRelease, local, g,
                  Qt::LeftButton, Qt::NoButton);
    }
    check(!state.collapsed(), "A13 拖动后轻点「展开」仍正常触发（未被拖动逻辑吞掉）");
    waitTransition();  // 等展开过渡播完

    // —— 展开态普通按钮同样可拖，且不得误激活工具 ——
    // 展开后栏高由 56 变 326：先摆回合法位置（真实应用由
    // AppController::placeSidebars 按比例摆放；本用例无装配层，手动归位）
    left.move(client.left(), 300);
    QToolButton* pen = buttonByText(&left, "批注");
    check(pen != nullptr, "A13 展开态存在【批注】按钮");
    if (pen) {
        const int y1 = left.y();
        dragBy(pen, -60);
        std::printf("    拖动【批注】按钮 -60：栏顶 y %d → %d\n", y1, left.y());
        check(left.y() == y1 - 60, "A13 展开态拖动普通按钮同样移动整栏");
        check(state.activeTool() == SidebarState::NoTool,
              "A13 拖动【批注】不会误激活批注模式");
    }

    // —— 位置只在本次放映有效：reset 后回居中（不持久化）——
    state.reset();
    check(qAbs(state.barCenterRatio() - 0.5) < 1e-6,
          "A13 退出放映 reset() 后位置回居中（不写 QSettings）");
    QSettings().clear();
}

// ---------------------------------------------------------------------------
// A10：图标绘制不得越出 r（以较大画布承托，统计落在 r 之外的墨迹像素）
// ---------------------------------------------------------------------------
static int inkOutside(const QRectF& r, void (*draw)(QPainter&, const QRectF&))
{
    const int pad = int(r.width()) + 2;
    QImage img(int(r.width()) + 2 * pad, int(r.height()) + 2 * pad,
               QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    {
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.translate(pad, pad);
        draw(p, r);
        p.end();
    }
    int outside = 0;
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            if (qAlpha(img.pixel(x, y)) == 0)
                continue;
            const bool in = (x >= pad && x < pad + int(r.width())
                             && y >= pad && y < pad + int(r.height()));
            if (!in)
                ++outside;
        }
    }
    return outside;
}

// 图标墨迹外接盒（用于断言"视觉重心在画布中心"，防某个图标偏到一角）
static QRect inkBBox(int px, void (*draw)(QPainter&, const QRectF&))
{
    QImage img(px, px, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    {
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing, true);
        draw(p, QRectF(0, 0, px, px));
        p.end();
    }
    int minX = px, minY = px, maxX = -1, maxY = -1;
    for (int y = 0; y < px; ++y) {
        for (int x = 0; x < px; ++x) {
            if (qAlpha(img.pixel(x, y)) <= 8)
                continue;
            minX = qMin(minX, x); minY = qMin(minY, y);
            maxX = qMax(maxX, x); maxY = qMax(maxY, y);
        }
    }
    if (maxX < minX)
        return QRect();
    return QRect(QPoint(minX, minY), QPoint(maxX, maxY));
}

static void testIconBounds()
{
    struct Case { const char* name; void (*fn)(QPainter&, const QRectF&); };
    const Case cases[] = {
        { "上一页", icons::drawPrevPage }, { "下一页", icons::drawNextPage },
        { "批注笔", icons::drawPen },      { "橡皮",   icons::drawEraser },
        { "退出",   icons::drawExit },
        { "收起(双箭头左)", icons::drawChevronsLeft },
        { "展开(双箭头右)", icons::drawChevronsRight },
        { "面板笔尖", icons::drawPenTip },
    };
    const int sizes[] = { 30, 24 };   // 侧边栏按钮图标 / 托盘图标
    for (const Case& c : cases) {
        for (int px : sizes) {
            const int outside = inkOutside(QRectF(0, 0, px, px), c.fn);
            char what[128];
            std::snprintf(what, sizeof(what),
                          "A10 %s 图标 %dpx 无越界绘制（越界=%d）",
                          c.name, px, outside);
            check(outside == 0, what);
        }
    }

    // A10b：24px 下每个图标的墨迹外接盒必须"有内容"且中心落在画布中心 ±1.5px。
    // 旧图标的问题之一就是外接盒不统一（笔的图形 34×29 再缩放，其它按 24 网格），
    // 导致同一排按钮里图标大小与重心都不齐。
    for (const Case& c : cases) {
        const QRect bb = inkBBox(24, c.fn);
        const qreal cx = bb.isNull() ? -99 : bb.center().x() + 0.5;
        const qreal cy = bb.isNull() ? -99 : bb.center().y() + 0.5;
        char what[160];
        std::snprintf(what, sizeof(what),
                      "A10b %s 视觉重心居中（bbox %d,%d %dx%d 中心 %.1f,%.1f）",
                      c.name, bb.x(), bb.y(), bb.width(), bb.height(), cx, cy);
        check(!bb.isNull() && qAbs(cx - 12.0) <= 1.5 && qAbs(cy - 12.0) <= 1.5,
              what);
    }
}

// ---------------------------------------------------------------------------
// A16：工具切换必须结束进行中的笔迹（输入层一致性）
//   缺陷（修复前）：setMode 只在切到 None 时收尾，Pen→Eraser 时进行中笔迹仍按
//   落笔角色继续绘制 —— 教师点【橡皮】后手指移动仍在"书写"；且该笔迹的像素
//   只在页缓存里（矢量未入库），橡皮擦除清掉脏区像素后按矢量重绘 → 矢量没有
//   这条笔迹 → 翻页重建后整笔"复活"（缓存与矢量分裂）。
//   期望：任何真实模式变化都先收尾全部活动笔迹（Pen 入库、Eraser 隐藏预览）。
// ---------------------------------------------------------------------------
namespace {

class NullRenderWorker : public RenderWorker {
public:
    void submit(const RenderTask&) override {}
    void setGeometry(const QRect&) override {}
};

// 直接构造鼠标事件并投递给输入处理器（不经过 QWidget 事件分发）
void feedMouse(InkInputHandlerImpl& h, QEvent::Type t, const QPointF& pos,
               Qt::MouseButton b, Qt::MouseButtons bs)
{
    QMouseEvent e(t, pos, pos, b, bs, Qt::NoModifier);
    h.onMouseEvent(&e);
}

} // namespace

static void testToolSwitchEndsStroke()
{
    InkStoreImpl store;
    NullRenderWorker worker;
    InkInputHandlerImpl handler(&store, &worker, PenSettingsImpl::instance());
    handler.setClientRect(QRect(0, 0, 800, 600));
    handler.setDevicePixelRatio(1.0);
    handler.setPage(2);

    // —— 书写中切到橡皮：笔迹必须结束并入库到其起始页 ——
    handler.setMode(InkMode::Pen);
    feedMouse(handler, QEvent::MouseButtonPress, QPointF(100, 100),
              Qt::LeftButton, Qt::LeftButton);
    feedMouse(handler, QEvent::MouseMove, QPointF(240, 200),
              Qt::NoButton, Qt::LeftButton);
    check(store.pageStrokes(2).isEmpty(),
          "A16 前置：进行中笔迹尚未入库（只在页缓存）");
    handler.setMode(InkMode::Eraser);      // 教师点【橡皮】
    const int n = store.pageStrokes(2).size();
    std::printf("    切换工具后页2 矢量笔迹数=%d（期望 1）\n", n);
    check(n == 1, "A16 切换工具时进行中笔迹已结束并入库（不再按旧角色继续）");

    // 切换前已按下的鼠标，其 release 不得再产生一次入库
    feedMouse(handler, QEvent::MouseButtonRelease, QPointF(300, 240),
              Qt::LeftButton, Qt::NoButton);
    check(store.pageStrokes(2).size() == 1,
          "A16 切换后残留的 release 不会重复入库");

    // —— 擦除中切走工具：橡皮预览圆必须同步隐藏 ——
    bool cursorVisible = true;   // 初始置 true，便于断言"被隐藏"
    int cursorShown = 0;
    handler.setEraserCursorHandler(
        [&](const QPointF&, qreal, bool visible) {
            cursorVisible = visible;
            if (visible) ++cursorShown;
        });
    handler.setMode(InkMode::Eraser);
    feedMouse(handler, QEvent::MouseButtonPress, QPointF(400, 300),
              Qt::LeftButton, Qt::LeftButton);
    check(cursorShown >= 1 && cursorVisible, "A16 前置：擦除中预览圆可见");
    handler.setMode(InkMode::Pen);
    check(!cursorVisible, "A16 切走橡皮后预览圆已隐藏（不残留位置提示）");

    handler.setMode(InkMode::None);
}

// ---------------------------------------------------------------------------
// A19：几何 / DPR 变化必须收尾进行中笔迹
//   缺陷（修复前）：setClientRect/setDevicePixelRatio 只改换算基准，进行中的
//   笔迹继续按新旧两套基准混算 → 画面断笔或整体错位。
// ---------------------------------------------------------------------------
static void testGeometryChangeEndsStroke()
{
    InkStoreImpl store;
    NullRenderWorker worker;
    InkInputHandlerImpl handler(&store, &worker, PenSettingsImpl::instance());
    handler.setClientRect(QRect(0, 0, 800, 600));
    handler.setDevicePixelRatio(1.0);
    handler.setPage(3);

    handler.setMode(InkMode::Pen);
    feedMouse(handler, QEvent::MouseButtonPress, QPointF(100, 100),
              Qt::LeftButton, Qt::LeftButton);
    feedMouse(handler, QEvent::MouseMove, QPointF(240, 200),
              Qt::NoButton, Qt::LeftButton);
    check(store.pageStrokes(3).isEmpty(), "A19 前置：进行中笔迹尚未入库");

    handler.setClientRect(QRect(0, 0, 1024, 768));   // 放映窗口几何变化
    const int n = store.pageStrokes(3).size();
    std::printf("    几何变化后页3 矢量笔迹数=%d（期望 1）\n", n);
    check(n == 1, "A19 几何变化时进行中笔迹已收尾入库");

    // 变化后残留的 release 不得再入库一次
    feedMouse(handler, QEvent::MouseButtonRelease, QPointF(300, 240),
              Qt::LeftButton, Qt::NoButton);
    check(store.pageStrokes(3).size() == 1, "A19 几何变化后残留 release 不重复入库");

    // DPR 变化同样收尾
    handler.setMode(InkMode::Pen);
    feedMouse(handler, QEvent::MouseButtonPress, QPointF(120, 120),
              Qt::LeftButton, Qt::LeftButton);
    feedMouse(handler, QEvent::MouseMove, QPointF(260, 220),
              Qt::NoButton, Qt::LeftButton);
    handler.setDevicePixelRatio(2.0);
    const int n2 = store.pageStrokes(3).size();
    std::printf("    DPR 变化后页3 矢量笔迹数=%d（期望 2）\n", n2);
    check(n2 == 2, "A19 DPR 变化时进行中笔迹已收尾入库");
    feedMouse(handler, QEvent::MouseButtonRelease, QPointF(300, 260),
              Qt::LeftButton, Qt::NoButton);
    handler.setMode(InkMode::None);
}

// 注：触控笔真实压感（P2-1）无法在此单测——Qt 6.2 的 QEventPoint 只前向声明
// QMutableEventPoint，没有公开的 setPressure 途径，构造不出带压力的触摸事件。
// 该通道需在目标机用电磁笔现场验证。

// ---------------------------------------------------------------------------
// A18：参数面板"再点当前项"必须保留选中态
//   缺陷（修复前）：颜色/橡皮档位按钮是 checkable 但不在互斥组，再点当前项会
//   先把按钮取消勾选；而 setPenColor/setEraserSize 判定"值未变"不发信号 →
//   面板不再刷新 → 显示"没有任何颜色/档位被选中"。
// ---------------------------------------------------------------------------
static void testPanelSelection()
{
    auto* ps = PenSettingsImpl::instance();
    ps->reset();   // 红 #E60000 / 粗细 4 / 橡皮 64

    {
        PenPanel panel;
        QVector<QPushButton*> colorBtns;
        for (QPushButton* b : panel.findChildren<QPushButton*>()) {
            if (b->property("inkColor").isValid())
                colorBtns.append(b);
        }
        check(colorBtns.size() == 6, "A18 画笔面板含六色方块");
        QPushButton* cur = nullptr;
        for (QPushButton* b : colorBtns) {
            if (qvariant_cast<QColor>(b->property("inkColor")) == ps->penColor())
                cur = b;
        }
        check(cur != nullptr && cur->isChecked(), "A18 默认笔色方块处于选中态");
        if (cur) {
            cur->click();   // 再点当前颜色
            check(ps->penColor() == QColor(0xE6, 0x00, 0x00),
                  "A18 再点当前颜色不改变参数");
            check(cur->isChecked(),
                  "A18 再点当前颜色仍保持选中边框（旧实现会取消勾选）");
            QPushButton* black = nullptr;
            for (QPushButton* b : colorBtns) {
                if (qvariant_cast<QColor>(b->property("inkColor")) == QColor(0, 0, 0))
                    black = b;
            }
            if (black) {
                black->click();
                check(ps->penColor() == QColor(0, 0, 0) && !cur->isChecked()
                          && black->isChecked(),
                      "A18 切换颜色后仅新颜色保持选中");
            }
        }
    }

    {
        EraserPanel panel;
        QVector<QPushButton*> sizeBtns;
        for (QPushButton* b : panel.findChildren<QPushButton*>()) {
            if (b->isCheckable())
                sizeBtns.append(b);
        }
        check(sizeBtns.size() == 3, "A18 橡皮面板含三档尺寸按钮");
        QPushButton* cur = nullptr;
        const QVector<int>& sizes = PenSettingsImpl::eraserSizes();
        for (int i = 0; i < sizeBtns.size() && i < sizes.size(); ++i) {
            if (sizes[i] == ps->eraserSize())
                cur = sizeBtns[i];
        }
        check(cur != nullptr && cur->isChecked(), "A18 默认橡皮档位处于选中态");
        if (cur) {
            cur->click();   // 再点当前档位
            check(ps->eraserSize() == 64,
                  "A18 再点当前档位不改变参数");
            check(cur->isChecked(),
                  "A18 再点当前档位仍保持选中圆圈（旧实现会取消勾选）");
        }
    }
    ps->reset();
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    // 持久化作用域隔离：避免与正式应用（org/app = loongpen）互相污染
    QCoreApplication::setOrganizationName("loongpen-audit");
    QCoreApplication::setApplicationName("loongpen-audit");
    QSettings().clear();
    testSidebarSync();
    testSidebarCollapse();
    testQuickColors();
    testSidebarDrag();
    testIconBounds();
    testToolSwitchEndsStroke();
    testGeometryChangeEndsStroke();
    testPanelSelection();
    std::printf("RESULT: %s\n", g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
UIEOF

g++ -std=c++17 -fPIC -O1 "$D/test_audit_ui.cpp" "$D/moc_Contracts.cpp" \
    -I"$SRC/src" -I"$QTINC" -I"$QTINC/QtCore" -I"$QTINC/QtGui" -I"$QTINC/QtWidgets" \
    "$D/b/src/ui/liblpui.a" "$D/b/src/ink/liblpink.a" "$D/b/src/collab/liblpcollab.a" \
    -lQt6Widgets -lQt6Gui -lQt6Network -lQt6Core -lpthread \
    -o "$D/test_audit_ui" 2>&1 | head -20
[ -x "$D/test_audit_ui" ] || { echo "UI 专项测试编译失败"; exit 1; }

QT_QPA_PLATFORM=offscreen "$D/test_audit_ui" 2>/dev/null