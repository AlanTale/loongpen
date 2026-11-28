#pragma once
// ============================================================================
// InkStoreImpl.h —— lp::InkStore 契约实现（Task4）
//
// 仅内存、按页（pageIndex）隔离的矢量笔迹库；笔迹点为归一化坐标
//（0~1 相对 WPS 放映客户区）。QMutex 全程保护，可跨线程调用
//（渲染线程在重建页缓存/擦除回写时会访问）。
//
// 扩展（契约外）：信号 allCleared() —— clearAll() 后广播，
// 供 RenderWorkerImpl 同步清空离屏页缓存，避免重入放映后残留旧笔迹。
// ============================================================================

#include "common/Contracts.h"
#include <QHash>
#include <QMutex>
#include <functional>

namespace lp {

class InkStoreImpl : public InkStore {
    Q_OBJECT
public:
    explicit InkStoreImpl(QObject* parent = nullptr);
    ~InkStoreImpl() override;

    // 退出全屏调用：清空全部页数据并释放内存
    void clearAll() override;

    // 取某页笔迹（返回副本，锁内拷贝）
    QVector<Stroke> pageStrokes(int page) const override;

    // 整页替换（橡皮分割后回写）；erased=true 的废弃子段与空笔迹删除回收
    void replacePage(int page, const QVector<Stroke>& strokes) override;

    // 扩展（契约外）：原子追加一条笔迹。
    // 避免"读整页-修改-回写"与渲染线程 ErasePath 回写并发时的丢更新窗口
    //（触摸擦除中另一指笔迹 release 的瞬时交叠）。
    void appendStroke(int page, const Stroke& stroke);

    // 扩展（契约外）：快照→锁外计算→版本校验回写。
    // 使用要点：fn 在【锁外】收到当前页快照副本（须为纯函数，不得再调本对象
    // 任何方法），返回回写结果（erased=true 废弃段与空笔迹自动剔除）。
    // 供渲染线程橡皮擦除使用：耗时求交计算在锁外进行，避免阻塞 GUI 线程的
    // appendStroke（书写起笔）；提交前校验版本号，并发写冲突时自动重取快照重试，
    // 消除与 GUI 线程 appendStroke 并发时的丢更新窗口。
    //
    // 返回值：true = 已成功回写；false = 连续重试仍冲突而放弃（数据保持原样）。
    // 【调用方必须检查返回值】：放弃意味着本页矢量未变更，若仍按 fn 计算结果
    // 重绘页缓存，会造成"页缓存已擦除、矢量数据仍在"的分裂（翻回该页擦除复活）。
    bool mutatePage(int page,
                    const std::function<QVector<Stroke>(const QVector<Stroke>&)>& fn);

signals:
    void allCleared();   // 扩展信号：clearAll 后通知渲染线程清空页缓存

private:
    mutable QMutex m_mutex;
    QHash<int, QVector<Stroke>> m_pages;   // 页号 → 该页笔迹
    // 版本号分两级，避免"跨页写"误伤"本页快照"：
    //   - m_pageRevision：每页独立写计数，mutatePage 只比较【本页】是否被并发改；
    //     旧实现用单一全局计数，任何一页的写入都会让在途 mutatePage 判定冲突重算
    //     （多指书写时跨页写频繁 → 无谓重算，甚至连续冲突耗尽重试而放弃擦除）；
    //   - m_epoch：clearAll 递增，使所有在途 mutatePage 快照作废
    //     （单靠 per-page 计数无法表达"整库清空"，清空后旧快照仍会被误判为新鲜）。
    QHash<int, quint64> m_pageRevision;    // 页号 → 该页写计数
    quint64 m_epoch = 0;                   // 清空纪元（clearAll 递增）

    // 须持有 m_mutex：过滤废弃段后回写（replacePage/mutatePage 共用）
    void writeFiltered_locked(int page, const QVector<Stroke>& strokes);
};

} // namespace lp
