#pragma once
// ============================================================================
// SidebarWidget.h —— 双侧镜像侧边栏（左右复用同一 UI 类）
// 构造参数 Side 标记左/右模式：自动镜像箭头方向、面板弹出方向、收起/展开图标方向。
// 固定逻辑宽 52px（48 按钮 + 左右各 2px 描边内缩）；按钮：上一页/下一页/
// 批注/橡皮/退出 + 末位「收起/展开」切换。白底自绘为紧凑圆角面板，
// 展开高 326、收起高 56（详见 .cpp 常量）。
//
// 状态同步（单一数据源）：左右两侧共用同一 SidebarState（由 AppController 持有），
// 任一侧的交互都写入该对象，两侧同时据其渲染，激活高亮/箭头/面板/收起态完全同步：
//   点批注/橡皮 → 两侧同时浅灰高亮 + 弹出凸出标签（不弹面板）
//   点箭头      → 两侧同时弹对应参数面板；再点箭头或面板收起 → 两侧同时关面板留箭头
//   再点已选按钮 → 两侧同时取消激活（收箭头收面板）
//   点另一按钮  → 两侧同时关前一个的箭头/面板并切换选中
//   点「收起」  → 两侧同时隐藏原功能按钮与箭头/面板，栏高收缩为单个「展开」按钮
//   点「展开」  → 两侧同时恢复全部按钮与箭头/面板，栏高复原
//   开始批注    → 参数面板展开时落笔（笔迹建立，书写/擦除同一路径）→ 两侧仅自动
//                 收起已展开的二级参数面板，主侧边栏保持展开，激活工具与箭头保留
//   橡皮【清页】→ 收起橡皮二级参数面板，并自动切到「批注」选中态（主栏保持展开）
//   翻页/退出   → 不改变选中与箭头状态（激活状态跨页保持）
// 收起态等全部状态均只在本场放映内有效：不读写本地存储，重入放映回到展开。
// ============================================================================

#include <QWidget>
#include <QElapsedTimer>
#include "common/Contracts.h"

class QAbstractButton;
class QPushButton;
class QToolButton;
class QScrollArea;
class QTimer;

namespace lp {

class ArrowBubble;
class PenPanel;
class EraserPanel;
class SidebarState;

class SidebarWidget : public QWidget {
    Q_OBJECT
public:
    enum class Side { Left, Right };
    // state：左右两侧必须传入同一 SidebarState 实例（由 AppController 持有并负责生命周期）
    SidebarWidget(Side side, SidebarState* state, QWidget* parent = nullptr);
    ~SidebarWidget() override;   // 释放无父顶层窗口（箭头/两面板），防 X11 资源泄漏

    // 客户区高度变化：栏高严格贴合按钮内容（按钮上下不留空白），
    // 客户区过矮时收缩为可用高度，由内部滚动保证按钮可触达；收起态则收缩为单按钮高
    void setAvailableHeight(int clientHeight);

    // 当前激活模式（None/Pen/Eraser）
    lp::InkMode activeMode() const;

    // 按 WPS 放映客户区（全局坐标）摆放箭头/面板，并做边界校验：
    // 面板整体严格落在客户区内，超出则向内收缩
    void positionPanels(const QRect& clientRectGlobal);

    // 当前全部可交互元素的全局矩形（侧边栏+箭头+面板），供 AppController
    // 计算 XShape 输入穿透区域
    QVector<QRect> interactiveRects() const;

    // 保顶：按"面板→箭头→侧边栏"顺序重新抬升本侧全部顶层窗口。
    // 麒麟等 WM 在用户点击放映画面时会重新抬升 WPS 窗口，把 bypass 的
    // 侧边栏/面板压到下面（症状：边框消失）；AppController 低频调用兜底。
    void raiseToTop();

signals:
    void prevPageClicked();
    void nextPageClicked();
    void exitClicked();
    void clearPageClicked();                // 橡皮面板【清页】（转发自 EraserPanel）
    void interactiveGeometryChanged();      // 箭头/面板显隐或几何变化

private slots:
    void onButtonClicked(int btnId);        // 0上一页 1下一页 2批注 3橡皮 4退出 5收起/展开
    void onArrowClicked();
    void onPanelClosed();
    void applyState();                      // 共享状态变化：刷新本侧高亮/箭头/面板/收起态

private:
    // 自绘紧凑白底：白底边界 = 栏边界（内缩 1.5px 画描边），
    // 不再依赖 QScrollArea 视口按默认调色板铺出的方角白块
    void paintEvent(QPaintEvent* event) override;

    // 整栏上下拖动：窗口自身、滚动区/视口/内容、全部按钮都装本过滤器。
    // 按下后移动超过阈值才成立拖动（未超阈值仍是普通点击）；
    // 拖动成立时吞掉 release，按钮不会误触发 clicked。收起态的「展开」
    // 按钮同样走这条路径，因此它既能拖、也能点。
    bool eventFilter(QObject* watched, QEvent* event) override;

    void applyCollapseVisual();             // 终态：按收起态切换按钮显隐、图标与文案
    void applyToggleAppearance(bool collapsed); // 只更新末位「收起/展开」按钮图标与文案
    void beginCollapseTransition(bool collapsed); // 收起/展开：启动平滑过渡或直接落终态
    void startHeightAnimation(int targetHeight);  // 从当前栏高平滑过渡到目标栏高
    void onAnimTick();                      // 过渡帧：按缓动曲线推进栏高
    void pauseHeightAnimation();            // 按住拖动时暂挂过渡（让位给手势）
    void resumeHeightAnimation();           // 松手后从当前栏高续播到目标
    void finishHeightTransition();          // 过渡收尾：落终态并恢复滚动区常态
    void applyTransitionHeight(int h);      // 过渡帧：改栏高、内容贴底、按中心重摆位
    void pinActiveContentToBottom();        // 过渡中按钮列底边贴住栏底（不跳位）
    void settleContentLayout(bool keepBottom = false); // 恢复滚动区常态（滚动条策略/位置）
    void positionSelfInClient();            // 按中心比例与当前栏高自摆位（逐帧居中）
    void syncFloatingElements();            // 刷新按钮选中态/箭头/参数面板显隐与摆位
    int targetBarHeight() const;            // 当前状态/客户区下的目标栏高
    int expandedBarHeight() const;          // 展开态完整内容高度（含快捷选色区）
    bool quickAreaShouldShow() const;       // 是否应展示快捷选色区（配置开 + 批注激活）
    void syncQuickColorButtons();           // 刷新 3 个快捷色块的配色、提示与选中态
    void onQuickColorClicked(int index);    // 点快捷色块：立即切换当前笔色并同步选中态
    void maybeAnimateQuickArea();           // 批注/快捷配置变化：展开或收起快捷选区
    void startQuickAreaAnimation(bool show); // 快捷选区平滑展开/收起（栏高随之变化）
    void applyQuickTransitionHeight(int qh); // 快捷选区过渡帧：改区域高度与栏高并居中
    void setQuickAreaHeight(int qh);        // 设置快捷选区当前渲染高度（0=隐藏）
    void dragBarTo(int top);                // 把栏移到指定顶边（钳制在客户区内）
    void updatePanelVisibility();           // 按共享状态显示/隐藏当前工具面板
    QRect arrowRect(int buttonCenterY) const;
    QRect panelRect(const QSize& panelSize, const QRect& arrow) const;

    Side m_side;
    SidebarState* m_state = nullptr;        // 非本对象所有（AppController 持有）
    QToolButton* m_btns[6] = {};            // 5 功能按钮 + 末位收起/展开
    QWidget* m_quickColorBox = nullptr;     // 批注按钮下方的快捷选色区容器
    QVector<QPushButton*> m_quickColorBtns; // 从上至下 3 个快捷色块
    QScrollArea* m_scroll = nullptr;
    ArrowBubble* m_arrow = nullptr;
    PenPanel* m_penPanel = nullptr;
    EraserPanel* m_eraserPanel = nullptr;

    int m_availableHeight = 0;              // 最近一次 setAvailableHeight 收到的客户区高度
    bool m_renderedCollapsed = false;       // 本侧上次渲染的收起态（用于检测切换）

    // —— 收起/展开平滑过渡 ——
    // 逐帧自己改变栏高与位置（不使用系统窗口特效：无合成器的 X11 环境下
    // 窗口特效不可控），约 0.2s、先快后慢。
    QTimer* m_animTimer = nullptr;          // 过渡节拍（约 60 帧/秒）
    QElapsedTimer m_animClock;              // 本轮过渡已播时长
    int m_animFrom = 0;                     // 本轮过渡起始栏高
    int m_animTo = 0;                       // 本轮过渡目标栏高
    int m_animDuration = 0;                 // 本轮过渡总时长（按行程比例）
    bool m_transitioning = false;           // 高度过渡进行中（收起/展开或快捷选区）
    bool m_animPaused = false;              // 按住期间暂挂，松手后续播
    bool m_quickTransition = false;         // 当前过渡是否为快捷选区的展开/收起
    int m_animQuickFrom = 0;                // 快捷选区过渡起始高度
    int m_animQuickTo = 0;                  // 快捷选区过渡目标高度
    int m_quickHeight = 0;                  // 当前渲染的快捷选区高度（0=隐藏）

    // —— 上下拖动状态 ——
    bool m_dragPressed = false;             // 已按下（尚未判定是拖动还是点击）
    bool m_dragActive = false;              // 已超过阈值，本次手势是拖动
    qreal m_pressGlobalY = 0.0;             // 按下点的全局 y（逻辑像素）
    int m_dragStartTop = 0;                 // 按下时栏体的顶边 y

    QRect m_clientRectGlobal;   // 最近一次 positionPanels 收到的放映客户区
};

} // namespace lp
