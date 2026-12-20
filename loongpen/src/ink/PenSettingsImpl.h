#pragma once
// ============================================================================
// PenSettingsImpl.h —— lp::PenSettings 契约实现（Task4/6 共用）
//
// 全局软笔/橡皮参数单例：左侧（笔设置）与右侧（橡皮）边栏双向同步，
// 依赖同一单例 + changed 信号。setter 在值变化时发出对应信号。
//
// 线程安全：getter 以 QMutex 保护（RenderWorker 在渲染线程跨线程读取
// 颜色/线宽），setter 同样锁内写值、锁外发信号。
// ============================================================================

#include "common/Contracts.h"
#include <QMutex>

namespace lp {

class PenSettingsImpl : public PenSettings {
    Q_OBJECT
public:
    // 全局单例（左右侧边栏与渲染线程共用同一实例）
    static PenSettingsImpl* instance();

    // —— lp::PenSettings 契约（线程安全）——
    QColor penColor() const override;   // 默认红 #E60000
    qreal penWidth() const override;    // 默认 5（范围 1~20）
    int eraserSize() const override;    // 默认 64（三档 32/64/128）
    PenKind penKind() const override;   // 默认软笔

    // —— 扩展 setter（Task6 边栏调用；值变化即触发对应 changed 信号）——
    void setPenColor(const QColor& color);
    void setPenWidth(qreal width);
    void setEraserSize(int size);       // 自动吸附到最近的 32/64/128
    void setPenKind(PenKind kind);

    // 恢复到出厂默认（红 #E60000 / 粗细 5 / 橡皮 64 / 笔型沿用持久化默认）。
    // AppController 在进入放映（createUi，先于面板构建）与退出放映
    // （destroyUi）时调用：颜色/粗细/橡皮不跨放映保留，与 SidebarState::reset()
    // 一起保证每次放映都从初始状态开始；笔型则取配置文件里的默认值。
    void reset();

    // 会话级应用课程预设：只改本次放映的运行时值（笔型/颜色/粗细/橡皮），
    // 绝不写 pen.ini、不改变 m_defaultKind（持久化默认笔型保持用户原选择）。
    // 与现有 setter 一致：锁内改值、锁外发信号，复用范围钳制与既有同步信号。
    void applySessionPreset(PenKind kind, qreal width, const QColor& color,
                            int eraserSize);

    // 设置页「全局默认」保存后同步内存中的持久化默认笔型（不写文件、不立即改变
    // 当前运行值）；供后续 reset()/下一次放映恢复使用，避免内存默认值与 pen.ini 漂移。
    void syncDefaultPenKind(PenKind kind);

    // 删除默认笔型配置文件并回到出厂软笔（设置页「重置」调用）。
    void resetToFactory();

    // 橡皮档位（逻辑直径 px，三档 32/64/128）。UI（EraserPanel 的圆点按钮）
    // 与 setEraserSize 的吸附计算共用这一份，避免两处常量各自维护而漂移。
    static const QVector<int>& eraserSizes();

private:
    explicit PenSettingsImpl(QObject* parent = nullptr);
    ~PenSettingsImpl() override = default;
    PenSettingsImpl(const PenSettingsImpl&) = delete;
    PenSettingsImpl& operator=(const PenSettingsImpl&) = delete;

    // 默认笔型持久化：~/.config/loongpen/pen.ini 的 pen/kind（hard|soft）
    static PenKind loadKindSetting();
    static void saveKindSetting(PenKind kind);

    mutable QMutex m_mutex;
    QColor m_color;
    qreal m_width;
    int m_eraser;
    PenKind m_kind = PenKind::Soft;         // 当前笔型（下次放映由下方默认值恢复）
    PenKind m_defaultKind = PenKind::Soft;  // 持久化默认笔型（无配置时软笔）
};

} // namespace lp
