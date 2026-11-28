// ============================================================================
// SidebarWidget.cpp —— 双侧镜像侧边栏实现
// ============================================================================

#include "ui/SidebarWidget.h"
#include "ui/SidebarState.h"
#include "ui/ArrowBubble.h"
#include "ui/PenPanel.h"
#include "ui/EraserPanel.h"
#include "ui/Icons.h"
#include "common/DebugLog.h"

#include <QToolButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>

namespace lp {

// 紧凑布局：整体尺寸收紧以缩小对 WPS 放映画面的遮挡，同时保持触控可用性。
// 进一步收紧（本轮）：左右内边距 4→2、上下 6→4、按钮间距 8→6，
// 栏宽 56→52、展开高 340→326、收起高 60→56 —— 白底不再多出任何像素。
static constexpr int kSideBarWidth  = 52;   // 栏宽 = 48 按钮 + 左右各 2px
static constexpr int kBtnSize       = 48;   // 按钮尺寸（触控热区 ≥48×48，不再缩小）
static constexpr int kBtnSpacing    = 6;    // 按钮间距（原 8px）
static constexpr int kToolButtonCount = 5;  // 上一页/下一页/批注/橡皮/退出
static constexpr int kToggleIndex   = 5;    // 末位：收起/展开 切换按钮
static constexpr int kBtnCount      = kToolButtonCount + 1;
static constexpr int kContentMarginV = 4;   // 内容上下边距（原 6px）
static constexpr int kContentMarginH = 2;   // 内容左右边距（原 4px）
// 展开态栏高严格贴合按钮内容：6 按钮 + 5 间距 + 上下边距
// （48×6 + 6×5 + 4×2 = 326px，原 340px）。
static constexpr int kBarContentHeight =
    2 * kContentMarginV + kBtnCount * kBtnSize + (kBtnCount - 1) * kBtnSpacing;
// 收起态栏高：仅容纳单个「展开」按钮（48 + 上下边距 8 = 56px，原 60px）
static constexpr int kCollapsedHeight = 2 * kContentMarginV + kBtnSize;
static constexpr int kPanelGap      = 6;    // 面板距标签 6px 间隙（原 8px）
// 拖动阈值（逻辑像素）：手指/鼠标抖动小于该值仍按点击处理，避免误拖。
// 触屏上指腹按压的横向/纵向抖动通常 2~4px，取 6px 可兼顾"跟手"与"可点击"。
static constexpr int kDragThresholdPx = 6;

SidebarWidget::SidebarWidget(Side side, SidebarState* state, QWidget* parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint
                       | Qt::X11BypassWindowManagerHint)
    , m_side(side)
    , m_state(state)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_X11DoNotAcceptFocus);    // 点击不夺 WPS 键盘焦点（保 XTEST 兜底翻页）
    setAttribute(Qt::WA_ShowWithoutActivating);  // 不抢 WPS 键盘焦点
    setFixedWidth(kSideBarWidth);

    // —— 按钮内容（QScrollArea 包裹：高度不足时内部滚动） ——
    auto* content = new QWidget();
    // 白底由本窗口 paintEvent 绘制：内容/视口必须保持透明，否则
    // QScrollArea 视口会按默认调色板再铺一层方角白块，形成收不掉的留白
    content->setAutoFillBackground(false);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(kContentMarginH, kContentMarginV,
                              kContentMarginH, kContentMarginV);
    layout->setSpacing(kBtnSpacing);

    const char* texts[kBtnCount] = {
        "上一页", "下一页", "批注", "橡皮", "退出", "收起"
    };
    QIcon (*iconFns[kToolButtonCount])(int) = {
        &icons::prevPageIcon, &icons::nextPageIcon,
        &icons::penIcon, &icons::eraserIcon, &icons::exitIcon
    };
    const bool outwardLeft = (m_side == Side::Left);
    for (int i = 0; i < kBtnCount; ++i) {
        auto* btn = new QToolButton();
        // 末位为收起/展开：图标随方向镜像（左侧栏收起朝左外、右侧栏朝右外）
        btn->setIcon(i < kToolButtonCount ? (*iconFns[i])(24)
                                         : icons::collapseIcon(24, outwardLeft));
        btn->setIconSize(QSize(24, 24));
        btn->setText(QString::fromUtf8(texts[i]));
        btn->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        btn->setFixedSize(kBtnSize, kBtnSize);
        // 批注/橡皮可选中（高亮样式见下方样式表）；翻页/退出/收起为瞬时动作按钮
        if (i == 2 || i == 3)
            btn->setCheckable(true);
        // 选中态必须与白底拉开足够反差：浅灰 (#EDEDED) 落在 246 透明白底上几乎看不出，
        // 因此改为「浅蓝填充 + 略微加深文字」。选中态不画框线（描边保持同宽透明，
        // 既去掉视觉上突兀的蓝框，也避免描边宽度变化导致图标/文字位移）。
        // 不叠加 font-weight：11px 文字在 48px 按钮内本就紧贴，粗体换字体面会改变行高，
        // 有把文字压到描边上的风险；反差已由填充提供。
        btn->setStyleSheet(QStringLiteral(
            "QToolButton{background:transparent; border:2px solid transparent;"
            " border-radius:8px; color:#1A4B8C; font-size:11px;}"
            "QToolButton:checked{background:#CFE0F5; border:2px solid transparent;"
            " color:#0F3A70;}"
            "QToolButton:checked:pressed{background:#B8D0EE;}"
            "QToolButton:pressed{background:#E9E9E9;}"));
        connect(btn, &QToolButton::clicked, this, [this, i]() { onButtonClicked(i); });
        m_btns[i] = btn;
        layout->addWidget(btn, 0, Qt::AlignHCenter);
    }

    // 收起/展开为即时状态切换（不做渲染层动画）：侧边栏是透明叠层的 bypass 顶层窗口，
    // 对其挂 QGraphicsEffect 会强制走离屏渲染路径，在无合成器的 X11 环境下渲染结果不可控。
    m_scroll = new QScrollArea(this);
    m_scroll->setWidget(content);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->viewport()->setAutoFillBackground(false);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_scroll->setStyleSheet(
        "QScrollArea{background:transparent; border:none;}"
        // 视口与其内容都透明：白底统一由 SidebarWidget::paintEvent 画，
        // 避免默认调色板在 52px 栏内再铺一层方角白
        "QScrollArea > QWidget > QWidget{background:transparent;}"
        // 滚动条只在客户区过矮时出现；改成细窄半透明样式，不占视觉留白
        "QScrollBar:vertical{width:4px; background:transparent; margin:0;}"
        "QScrollBar::handle:vertical{background:#D0D0D0; border-radius:2px;"
        " min-height:20px;}"
        "QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical{height:0;}"
        "QScrollBar::add-page:vertical,QScrollBar::sub-page:vertical"
        "{background:transparent;}");

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->addWidget(m_scroll);

    // 拖动把手 = 整条栏：窗口自身、滚动区/视口/内容、全部按钮都装过滤器。
    // 侧边栏只有一个 48px 按钮列，几乎没有空白背景可抓；因此"按住按钮也能拖"，
    // 由阈值区分点击与拖动（收起态只有「展开」按钮，同样可拖）。
    installEventFilter(this);
    content->installEventFilter(this);
    m_scroll->installEventFilter(this);
    m_scroll->viewport()->installEventFilter(this);
    for (QToolButton* btn : m_btns)
        btn->installEventFilter(this);

    // —— 浮出子组件：凸出圆角标签 + 两个参数面板（独立顶层，初始隐藏） ——
    m_arrow = new ArrowBubble(side == Side::Left);
    m_arrow->hide();
    connect(m_arrow, &ArrowBubble::clicked, this, &SidebarWidget::onArrowClicked);

    m_penPanel = new PenPanel();
    m_penPanel->hide();
    m_eraserPanel = new EraserPanel();
    m_eraserPanel->hide();
    connect(m_eraserPanel, &EraserPanel::panelClosed, this, &SidebarWidget::onPanelClosed);
    connect(m_penPanel, &PenPanel::panelClosed, this, &SidebarWidget::onPanelClosed);
    connect(m_eraserPanel, &EraserPanel::clearPageClicked, this, &SidebarWidget::clearPageClicked);

    // 单一数据源：共享状态变化时，两侧同时刷新（高亮/箭头/面板/收起态同步）
    connect(m_state, &SidebarState::changed, this, &SidebarWidget::applyState);

    // 初始收起态：直接按共享状态渲染按钮显隐（栏高等 layoutUi 下发客户区后再定）
    m_renderedCollapsed = m_state->collapsed();
    applyCollapseVisual();
}

SidebarWidget::~SidebarWidget()
{
    // 箭头与两面板均为无父独立顶层 QWidget，Qt 不会随本对象级联销毁，
    // 须显式释放，否则每次进出放映会泄漏顶层窗口及 X11 资源
    delete m_arrow;
    delete m_penPanel;
    delete m_eraserPanel;
}

void SidebarWidget::paintEvent(QPaintEvent*)
{
    // 紧凑白底：白色只落在栏矩形内缩 1.5px 的圆角范围内，白底边界=栏边界。
    // 旧实现没有自绘背景，白色完全来自 QScrollArea 视口的默认调色板——
    // 那是一个方角白块，既没有可控边框，也会在内容边缘留下无法收紧的白边。
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF body = QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5);
    p.setPen(QPen(QColor(0x1A, 0x4B, 0x8C, 90), 1.5));
    p.setBrush(QColor(255, 255, 255, 246));
    p.drawRoundedRect(body, 10, 10);
}

bool SidebarWidget::eventFilter(QObject* watched, QEvent* event)
{
    switch (event->type()) {
    case QEvent::MouseButtonPress: {
        auto* me = static_cast<QMouseEvent*>(event);
        // 已处于按下态时忽略重复 Pressed（驱动异常/多指合成事件）：
        // 否则起点被重置，下一次移动会让整条栏瞬移。
        if (!m_dragPressed && me->button() == Qt::LeftButton
            && m_clientRectGlobal.isValid()) {
            m_dragPressed = true;
            m_dragActive = false;
            m_pressGlobalY = me->globalPosition().y();
            m_dragStartTop = y();
        }
        break;   // 不消费：按钮保留按下态，轻点的手感不变
    }
    case QEvent::MouseMove: {
        if (!m_dragPressed)
            break;
        auto* me = static_cast<QMouseEvent*>(event);
        if (!(me->buttons() & Qt::LeftButton))
            break;
        const qreal dy = me->globalPosition().y() - m_pressGlobalY;
        if (!m_dragActive && qAbs(dy) < kDragThresholdPx)
            break;
        if (!m_dragActive) {
            m_dragActive = true;
            // 拖动成立：取消按钮按下态，松手时不再触发 clicked
            if (auto* btn = qobject_cast<QToolButton*>(watched))
                btn->setDown(false);
        }
        dragBarTo(m_dragStartTop + qRound(dy));
        return true;   // 吞掉移动：避免按钮把"栏跟着指头走"当成移出/移入
    }
    case QEvent::MouseButtonRelease: {
        if (!m_dragPressed)
            break;
        m_dragPressed = false;
        if (m_dragActive) {
            m_dragActive = false;
            if (auto* btn = qobject_cast<QToolButton*>(watched))
                btn->setDown(false);
            return true;   // 吞掉 release：拖动结束不得触发按钮 clicked
        }
        break;
    }
    case QEvent::UngrabMouse:
    case QEvent::TouchCancel:
        // 抓取被系统收回（弹窗/切换焦点/触摸取消）：复位手势状态，防止卡在拖动中
        m_dragPressed = false;
        m_dragActive = false;
        break;
    default:
        break;
    }
    return QWidget::eventFilter(watched, event);
}

void SidebarWidget::dragBarTo(int top)
{
    if (!m_clientRectGlobal.isValid() || height() <= 0)
        return;
    const QRect& cr = m_clientRectGlobal;
    const int minTop = cr.top();
    const int maxTop = qMax(minTop, cr.bottom() - height() + 1);
    const int newTop = qBound(minTop, top, maxTop);
    if (newTop != y())
        move(x(), newTop);
    // 记录的是**栏中心**占客户区高度的比例（不是顶边比例）：
    // 收起/展开会改变栏高，用顶边比例会让整条栏在切换时明显跳位；
    // 中心比例则保持视觉锚点不动。左右两侧由 AppController 按同一比例摆放。
    const int center = newTop + height() / 2;
    m_state->setBarCenterRatio(qreal(center - minTop) / qMax(1, cr.height()));
    // 通知装配层：重摆箭头/面板、同步另一侧、重算输入穿透区域
    emit interactiveGeometryChanged();
}

void SidebarWidget::setAvailableHeight(int clientHeight)
{
    m_availableHeight = clientHeight;
    applyBarHeight();
}

void SidebarWidget::applyBarHeight()
{
    // 栏高按"内容所需高度"取值：展开=6 按钮内容；收起=单个「展开」按钮。
    // 两种状态都必须再按可用客户区高度钳制（分屏/小窗口放映时收缩，
    // 由 QScrollArea 内部滚动保证按钮仍可触达），否则收起态写死 60 会在
    // 客户区矮于 60 时溢出客户区（与展开态行为不一致）。
    const int contentH = m_state->collapsed() ? kCollapsedHeight : kBarContentHeight;
    setFixedHeight(qMin(contentH, qMax(m_availableHeight, 0)));
}

void SidebarWidget::applyCollapseVisual()
{
    // 收起：隐藏原功能按钮，只留末位「展开」；展开：全部恢复
    const bool collapsed = m_state->collapsed();
    const bool outwardLeft = (m_side == Side::Left);
    for (int i = 0; i < kToolButtonCount; ++i)
        m_btns[i]->setVisible(!collapsed);
    m_btns[kToggleIndex]->setVisible(true);
    m_btns[kToggleIndex]->setText(collapsed ? QString::fromUtf8("展开")
                                            : QString::fromUtf8("收起"));
    m_btns[kToggleIndex]->setIcon(collapsed ? icons::expandIcon(24, outwardLeft)
                                            : icons::collapseIcon(24, outwardLeft));
}

lp::InkMode SidebarWidget::activeMode() const
{
    switch (m_state->activeTool()) {
    case SidebarState::Pen:    return lp::InkMode::Pen;
    case SidebarState::Eraser: return lp::InkMode::Eraser;
    default:                   return lp::InkMode::None;
    }
}

void SidebarWidget::onButtonClicked(int btnId)
{
    switch (btnId) {
    case 0: emit prevPageClicked(); return;   // 瞬时动作：不改选中状态
    case 1: emit nextPageClicked(); return;
    case 4: emit exitClicked();    return;    // 由 AppController 结束 WPS 放映
    case 2: m_state->toggleTool(SidebarState::Pen);    return;
    case 3: m_state->toggleTool(SidebarState::Eraser); return;
    case kToggleIndex: m_state->toggleCollapsed();     return;   // 收起/展开
    default: return;
    }
}

void SidebarWidget::applyState()
{
    // 按共享状态刷新本侧渲染：任一侧的交互都经此把两侧同时带到一致状态
    const bool collapsed = m_state->collapsed();
    if (collapsed != m_renderedCollapsed) {
        // 收起/展开切换：换按钮显隐与图标文案、改栏高
        //（栏高变化由 SidebarState::collapsedChanged 通知 AppController 重排居中）
        m_renderedCollapsed = collapsed;
        applyCollapseVisual();
        applyBarHeight();
    }

    const int tool = static_cast<int>(m_state->activeTool());
    m_btns[2]->setChecked(tool == 2);
    m_btns[3]->setChecked(tool == 3);

    m_arrow->setPointRight(m_side == Side::Left);

    // 收起态 / 无激活工具 / 侧栏尚未显示（mapToGlobal 会得到无效坐标）：
    // 一律隐藏浮出元素。正常显示路径**不再**先无条件 hide()：双侧边栏共享状态，
    // 一次变化会让另一侧先被 AppController::positionPanels() 展开，随后它自己的
    // applyState 又 hide→show 同一面板，在无合成器环境下产生可见 unmap→map 闪烁。
    if (collapsed || tool < 0 || !isVisible() || m_clientRectGlobal.isNull()) {
        m_penPanel->hide();
        m_eraserPanel->hide();
        m_arrow->hide();
        emit interactiveGeometryChanged();
        return;
    }

    // 先摆位再 show：顺序颠倒会导致首帧闪现在默认几何 (0,0) 处
    const int btnCenterY = m_btns[tool]->mapToGlobal(
        m_btns[tool]->rect().center()).y();
    m_arrow->setGeometry(arrowRect(btnCenterY));
    m_arrow->show();
    if (m_state->panelVisible())
        positionPanels(m_clientRectGlobal);   // 重摆箭头并按需展开面板
    else
        updatePanelVisibility();              // 按最终状态显隐（含切工具时隐藏旧面板）
    emit interactiveGeometryChanged();
}

void SidebarWidget::onArrowClicked()
{
    // 箭头仅控制面板显隐，不切换模式；单一数据源 → 两侧面板同步显隐
    m_state->togglePanel();
}

void SidebarWidget::onPanelClosed()
{
    // 面板右上角收起：关面板、保留箭头与选中（两侧同步）
    m_state->closePanel();
}

void SidebarWidget::updatePanelVisibility()
{
    const int tool = static_cast<int>(m_state->activeTool());
    const bool pv = m_state->panelVisible() && !m_state->collapsed();
    m_penPanel->setVisible(pv && tool == 2);
    m_eraserPanel->setVisible(pv && tool == 3);
}

void SidebarWidget::positionPanels(const QRect& clientRectGlobal)
{
    m_clientRectGlobal = clientRectGlobal;
    const int tool = static_cast<int>(m_state->activeTool());
    // isVisible 守卫：侧边栏未显示时 mapToGlobal 得到无效坐标（后续直接返回）；
    // 收起态无浮出元素
    if (m_state->collapsed() || tool < 0 || !m_arrow->isVisible() || !isVisible())
        return;

    // 箭头：垂直方向对齐激活按钮中心，水平方向从侧边栏向外伸出
    const int btnCenterY = m_btns[tool]->mapToGlobal(
        m_btns[tool]->rect().center()).y();
    m_arrow->setGeometry(arrowRect(btnCenterY));

    // 面板：从箭头再向外 8px；弹出方向左右镜像；边界校验以客户区为基准
    if (m_state->panelVisible()) {
        updatePanelVisibility();
        const QSize ps = (tool == 2) ? m_penPanel->panelSize()
                                     : m_eraserPanel->panelSize();
        QRect pr = panelRect(ps, arrowRect(btnCenterY));
        if (tool == 2) m_penPanel->setGeometry(pr);
        else           m_eraserPanel->setGeometry(pr);
    } else {
        updatePanelVisibility();
    }
}

QRect SidebarWidget::arrowRect(int buttonCenterY) const
{
    const QRect barGlobal = QRect(mapToGlobal(QPoint(0, 0)), size());
    int ax;
    if (m_side == Side::Left) {
        // 左侧栏：贴片向右凸出，与栏体之间留 kGap 背景缝隙
        ax = barGlobal.right() + 1 + ArrowBubble::kGap;
    } else {
        // 右侧栏：贴片向左凸出
        ax = barGlobal.left() - ArrowBubble::kWidth - ArrowBubble::kGap;
    }
    // 标签与对应按钮同高，垂直中心对齐按钮中心
    int ay = buttonCenterY - ArrowBubble::kHeight / 2;
    return QRect(ax, ay, ArrowBubble::kWidth, ArrowBubble::kHeight);
}

QRect SidebarWidget::panelRect(const QSize& panelSize, const QRect& arrow) const
{
    // spec：面板整体严格落在 WPS 放映客户区内，超出则向内收缩
    // primaryScreen 在多屏拔出/极简 WM 下可能为空，判空回退默认矩形防崩溃
    QRect client;
    if (!m_clientRectGlobal.isNull()) {
        client = m_clientRectGlobal;
    } else if (const QScreen* ps = QGuiApplication::primaryScreen()) {
        client = ps->availableGeometry();
    } else {
        client = QRect(0, 0, 1920, 1080);
    }

    int px, py;
    if (m_side == Side::Left) {
        px = arrow.right() + 1 + kPanelGap;                 // 向右展开
        if (px + panelSize.width() > client.right())        // 边界校验：向内收缩
            px = client.right() - panelSize.width() + 1;
        // 收窄后再钳左边界：客户区宽度小于面板宽（分屏/小窗口放映）时，
        // 上一行得到的 px 会小于 client.left()，面板会溢出到客户区外甚至屏幕外
        px = qMax(px, client.left());
    } else {
        px = arrow.left() - kPanelGap - panelSize.width();  // 向左展开
        if (px < client.left())
            px = client.left();
        px = qMin(px, client.right() - panelSize.width() + 1);  // 对称钳右边界
        // 收窄后再钳左边界：客户区宽度小于面板宽（分屏/小窗口放映）时，
        // 上一行得到的 px 会小于 client.left()，面板会溢出到客户区外甚至屏幕外
        //（与左侧分支对称）
        px = qMax(px, client.left());
    }
    py = arrow.center().y() - panelSize.height() / 2;
    py = qBound(client.top(), py, qMax(client.top(), client.bottom() - panelSize.height() + 1));
    return QRect(QPoint(px, py), panelSize);
}

QVector<QRect> SidebarWidget::interactiveRects() const
{
    QVector<QRect> rects;
    rects.append(QRect(mapToGlobal(QPoint(0, 0)), size()));  // 主侧边栏
    if (m_arrow->isVisible())
        rects.append(QRect(m_arrow->mapToGlobal(QPoint(0, 0)), m_arrow->size()));
    if (m_penPanel->isVisible())
        rects.append(QRect(m_penPanel->mapToGlobal(QPoint(0, 0)), m_penPanel->size()));
    if (m_eraserPanel->isVisible())
        rects.append(QRect(m_eraserPanel->mapToGlobal(QPoint(0, 0)), m_eraserPanel->size()));
    return rects;
}

void SidebarWidget::raiseToTop()
{
    // 顺序即栈序：面板最高，磁吸贴片次之，侧边栏最底（均高于叠加层与 WPS）。
    // 贴片与栏体之间已有 kGap 缝隙，栈序变化不会再改变接缝外观；
    // 这里保持"贴片在栏体之上"只是避免边缘抗锯齿被栏体覆盖。
    // XRaiseWindow 不夺焦点（窗口均 WA_X11DoNotAcceptFocus），不影响 WPS 快捷键。
    raise();
    if (m_arrow && m_arrow->isVisible())
        m_arrow->raise();
    if (m_penPanel && m_penPanel->isVisible())
        m_penPanel->raise();
    if (m_eraserPanel && m_eraserPanel->isVisible())
        m_eraserPanel->raise();
}

} // namespace lp
