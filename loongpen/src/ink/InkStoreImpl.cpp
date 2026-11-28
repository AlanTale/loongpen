// ============================================================================
// InkStoreImpl.cpp —— 按页隔离的内存笔迹库实现
// ============================================================================

#include "ink/InkStoreImpl.h"

namespace lp {

InkStoreImpl::InkStoreImpl(QObject* parent)
    : InkStore(parent)
{
}

InkStoreImpl::~InkStoreImpl() = default;

void InkStoreImpl::clearAll()
{
    {
        QMutexLocker locker(&m_mutex);
        m_pages.clear();          // 退出全屏：清空并释放全部页数据
        m_pageRevision.clear();   // 页版本一并作废
        ++m_epoch;                // 递增纪元：使全部在途 mutatePage 快照失效
    }
    emit allCleared();     // 扩展信号：渲染线程收到后同步清空离屏页缓存
}

QVector<Stroke> InkStoreImpl::pageStrokes(int page) const
{
    QMutexLocker locker(&m_mutex);
    return m_pages.value(page);
}

void InkStoreImpl::replacePage(int page, const QVector<Stroke>& strokes)
{
    QMutexLocker locker(&m_mutex);
    writeFiltered_locked(page, strokes);
    ++m_pageRevision[page];
}

void InkStoreImpl::appendStroke(int page, const Stroke& stroke)
{
    QMutexLocker locker(&m_mutex);
    m_pages[page].append(stroke);   // 锁内原子追加，避免与渲染线程回写并发丢更新
    ++m_pageRevision[page];         // 递增本页版本号，通知在途锁外计算作废
}

bool InkStoreImpl::mutatePage(
    int page, const std::function<QVector<Stroke>(const QVector<Stroke>&)>& fn)
{
    // 把"快照 → 变换（如橡皮分割计算）→ 回写"拆为：锁内取快照 → 锁外计算 →
    // 锁内校验版本号回写。约束：fn 必须为【纯函数】（不得触碰本对象任何方法），
    // 这样 fn 可在释放锁后执行——耗时求交不再阻塞 GUI 线程的 appendStroke（书写起笔）。
    // 校验只针对【本页】版本 + 全局纪元：跨页写入不影响本页快照的新鲜度。
    constexpr int kMaxAttempts = 3;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        QVector<Stroke> snapshot;
        quint64 epoch = 0;
        quint64 revision = 0;
        {
            QMutexLocker locker(&m_mutex);
            snapshot = m_pages.value(page);
            epoch = m_epoch;
            revision = m_pageRevision.value(page, 0);
        }
        const QVector<Stroke> result = fn(snapshot);   // 锁外计算
        {
            QMutexLocker locker(&m_mutex);
            if (m_epoch == epoch && m_pageRevision.value(page, 0) == revision) {
                // 快照期间本页无并发写、且期间未发生清空：安全回写
                writeFiltered_locked(page, result);
                ++m_pageRevision[page];
                return true;
            }
            // 版本冲突：快照基于旧数据，回写会丢并发更新 —— 重试（下轮取最新快照）
        }
    }
    // 重试耗尽（并发写密集到连续 3 次冲突，极罕见）：放弃本次写并如实返回 false，
    // 由调用方决定是否跳过页缓存重绘（保持页缓存与矢量一致，最多丢一段擦除）。
    qWarning("InkStoreImpl::mutatePage 连续 %d 次版本冲突，放弃本次写", kMaxAttempts);
    return false;
}

void InkStoreImpl::writeFiltered_locked(int page, const QVector<Stroke>& strokes)
{
    // 回写前过滤：erased=true 的废弃子段删除回收；空笔迹一并剔除
    QVector<Stroke> kept;
    kept.reserve(strokes.size());
    for (const Stroke& s : strokes) {
        if (s.erased || s.points.isEmpty())
            continue;
        kept.append(s);
    }

    if (kept.isEmpty())
        m_pages.remove(page);   // 空页直接移除，释放内存
    else
        m_pages.insert(page, kept);
}

} // namespace lp
