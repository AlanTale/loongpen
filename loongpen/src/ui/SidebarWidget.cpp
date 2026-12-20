// ============================================================================
// SidebarWidget.cpp —— 双侧镜像侧边栏实现
// ============================================================================

#include "ui/SidebarWidget.h"
#include "ui/SidebarState.h"
#include "ui/ArrowBubble.h"
#include "ui/PenPanel.h"
#include "ui/EraserPanel.h"
#include "ui/Icons.h"
#include "ink/DefaultPreset.h"
#include "ink/PenSettingsImpl.h"
#include "common/DebugLog.h"

#include <QAbstractButton>
#include <QPushButton>
#include <QSignalBlocker>
#include <QToolButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QVBoxLayout>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QTimer>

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
// 收起/展开过渡：总行程约 0.2s，先快后慢（缓出），约 60 帧/秒。
// 折返（动画中途反向点击）按剩余行程缩短时长，最短保留一小段避免瞬跳。
static constexpr int kCollapseAnimMs = 200;
static constexpr int kAnimFrameMs = 16;
static constexpr int kAnimMinMs = 80;

// 批注快捷选色区：位于批注按钮下方，3 个 40×40 色块纵向排列（与画笔面板同规格）。
// 展开时栏高增加「快捷区高度 + 一个按钮间距」，批注/快捷配置变化时平滑展开/收起。
static constexpr int kQuickSwatchSize = 40;
static constexpr int kQuickSwatchSpacing = 4;
static constexpr int kQuickColorHeight =
    3 * kQuickSwatchSize + 2 * kQuickSwatchSpacing;   // 128px
static constexpr int kQuickAnimMs = 180;

QString quickColorLabel(const QString& name)
{
    if (name == QLatin1String("black")) return QStringLiteral("黑色");
    if (name == QLatin1String("white")) return QStringLiteral("白色");
    if (name == QLatin1String("red")) return QStringLiteral("红色");
    if (name == QLatin1String("yellow")) return QStringLiteral("黄色");
    if (name == QLatin1String("green")) return QStringLiteral("绿色");
    if (name == QLatin1String("blue")) return QStringLiteral("蓝色");
    return QStringLiteral("红色");
}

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

    // —— 批注快捷选色区：插在「批注」(2) 与「橡皮」(3) 之间，默认隐藏 ——
    m_quickColorBox = new QWidget(content);
    m_quickColorBox->setObjectName(QStringLiteral("sidebarQuickColorBox"));
    m_quickColorBox->setAutoFillBackground(false);
    auto* quickLayout = new QVBoxLayout(m_quickColorBox);
    quickLayout->setContentsMargins(0, 0, 0, 0);
    quickLayout->setSpacing(kQuickSwatchSpacing);
    for (int i = 0; i < 3; ++i) {
        auto* swatch = new QPushButton(m_quickColorBox);
        swatch->setObjectName(QStringLiteral("sidebarQuickColor%1").arg(i));
        swatch->setProperty("quickSlot", i);
        swatch->setCheckable(true);
        swatch->setFixedSize(kQuickSwatchSize, kQuickSwatchSize);
        swatch->setCursor(Qt::PointingHandCursor);
        connect(swatch, &QPushButton::clicked, this, [this, i]() {
            onQuickColorClicked(i);
        });
        quickLayout->addWidget(swatch, 0, Qt::AlignHCenter);
        m_quickColorBtns.append(swatch);
    }
    m_quickColorBox->setVisible(false);
    layout->insertWidget(3, m_quickColorBox);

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
    m_quickColorBox->installEventFilter(this);
    for (QPushButton* swatch : m_quickColorBtns)
        swatch->installEventFilter(this);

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
    // 笔色变化（快捷色块/画笔面板/其它入口）→ 快捷色块选中态实时同步
    connect(PenSettingsImpl::instance(), &PenSettingsImpl::penColorChanged,
            this, [this]() { syncQuickColorButtons(); });

    // 收起/展开过渡节拍：逐帧改栏高并重绘，避免一步切换的跳变
    m_animTimer = new QTimer(this);
    m_animTimer->setInterval(kAnimFrameMs);
    m_animTimer->setTimerType(Qt::PreciseTimer);
    connect(m_animTimer, &QTimer::timeout, this, &SidebarWidget::onAnimTick);

    // 初始收起态：直接按共享状态渲染按钮显隐（栏高等 layoutUi 下发客户区后再定）
    m_renderedCollapsed = m_state->collapsed();
    syncQuickColorButtons();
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
            // 过渡中途按下：先停在当前高度让出手势（松手后按状态续播）
            pauseHeightAnimation();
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
            if (auto* btn = qobject_cast<QAbstractButton*>(watched))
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
            if (auto* btn = qobject_cast<QAbstractButton*>(watched))
                btn->setDown(false);
            // 拖动结束：按当前状态把过渡续播完（延后一拍，让本次手势彻底收尾）
            QTimer::singleShot(0, this, [this]() { resumeHeightAnimation(); });
            return true;   // 吞掉 release：拖动结束不得触发按钮 clicked
        }
        // 轻点未拖动：若本次点击改了收起态，applyState 会另起新过渡；
        // 延后一拍再续播，不会覆盖点击触发的新状态
        if (m_animPaused)
            QTimer::singleShot(0, this, [this]() { resumeHeightAnimation(); });
        break;
    }
    case QEvent::UngrabMouse:
    case QEvent::TouchCancel:
        // 抓取被系统收回（弹窗/切换焦点/触摸取消）：复位手势状态，防止卡在拖动中
        m_dragPressed = false;
        m_dragActive = false;
        if (m_animPaused)
            QTimer::singleShot(0, this, [this]() { resumeHeightAnimation(); });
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

bool SidebarWidget::quickAreaShouldShow() const
{
    // 快捷选色仅服务于「批注」工具：功能开启且当前激活批注时才有这块区域
    return m_state && m_state->quickColorEnabled()
           && m_state->activeTool() == SidebarState::Pen;
}

int SidebarWidget::expandedBarHeight() const
{
    // 展开态完整内容高度：6 按钮基础列 +（可选）快捷选色区及其间距
    return kBarContentHeight
           + (quickAreaShouldShow() ? kBtnSpacing + kQuickColorHeight : 0);
}

int SidebarWidget::targetBarHeight() const
{
    // 栏高按"内容所需高度"取值：展开=完整内容（含快捷选区）；收起=单个「展开」按钮。
    // 两种状态都必须再按可用客户区高度钳制（分屏/小窗口放映时收缩，
    // 由 QScrollArea 内部滚动保证按钮仍可触达），否则收起态写死 60 会在
    // 客户区矮于 60 时溢出客户区（与展开态行为不一致）。
    const int contentH = m_state->collapsed() ? kCollapsedHeight : expandedBarHeight();
    return qMin(contentH, qMax(m_availableHeight, 0));
}

void SidebarWidget::setAvailableHeight(int clientHeight)
{
    m_availableHeight = clientHeight;
    const int target = targetBarHeight();
    if (m_transitioning) {
        if (m_quickTransition) {
            // 快捷选区过渡：每帧按最新可用高度钳制，无需重算止点
            return;
        }
        // 收起/展开过渡期间客户区变化：不打断当前方向，只把落点更新为新目标
        if (m_animTimer && m_animTimer->isActive()) {
            if (target != m_animTo)
                startHeightAnimation(target);
        } else if (!m_animPaused && target != height()) {
            startHeightAnimation(target);
        }
        return;
    }
    if (height() != target)
        setFixedHeight(target);
}

void SidebarWidget::applyToggleAppearance(bool collapsed)
{
    const bool outwardLeft = (m_side == Side::Left);
    m_btns[kToggleIndex]->setVisible(true);
    m_btns[kToggleIndex]->setText(collapsed ? QString::fromUtf8("展开")
                                            : QString::fromUtf8("收起"));
    m_btns[kToggleIndex]->setIcon(collapsed ? icons::expandIcon(24, outwardLeft)
                                            : icons::collapseIcon(24, outwardLeft));
}

void SidebarWidget::applyCollapseVisual()
{
    // 收起：隐藏原功能按钮与快捷选区，只留末位「展开」；展开：恢复功能按钮，
    // 快捷选区仅在「功能开启 + 批注激活」时显示
    const bool collapsed = m_state->collapsed();
    for (int i = 0; i < kToolButtonCount; ++i)
        m_btns[i]->setVisible(!collapsed);
    applyToggleAppearance(collapsed);
    setQuickAreaHeight((!collapsed && quickAreaShouldShow()) ? kQuickColorHeight : 0);
}

void SidebarWidget::beginCollapseTransition(bool collapsed)
{
    const int target = targetBarHeight();
    const bool animate = isVisible() && m_availableHeight > 0 && height() != target;
    if (!animate) {
        // 初始装配/侧栏不可见/两态被客户区钳到同一高度：无位移，直接落终态
        if (m_animTimer)
            m_animTimer->stop();
        m_transitioning = false;
        m_quickTransition = false;
        m_animPaused = false;
        applyCollapseVisual();
        if (height() != target)
            setFixedHeight(target);
        settleContentLayout();
        return;
    }

    // 过渡中：功能按钮保持可见（随栏体一起卷出/卷入），末位按钮立即切到新状态；
    // 快捷选区若属于当前完整内容也一并卷入/露出；
    // 按钮列底边始终贴住栏底，让「收起/展开」按钮在收合全过程中不跳动。
    applyToggleAppearance(collapsed);
    for (int i = 0; i < kToolButtonCount; ++i)
        m_btns[i]->setVisible(true);
    setQuickAreaHeight(quickAreaShouldShow() ? kQuickColorHeight : 0);
    m_quickTransition = false;
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    if (QWidget* content = m_scroll->widget()) {
        content->layout()->activate();
        content->resize(width(), expandedBarHeight());
    }
    m_transitioning = true;
    m_animPaused = false;
    pinActiveContentToBottom();
    startHeightAnimation(target);
}

void SidebarWidget::startHeightAnimation(int targetHeight)
{
    const int from = height();
    if (from == targetHeight) {
        finishHeightTransition();
        return;
    }
    m_animFrom = from;
    m_animTo = targetHeight;
    const int fullRange = qMax(1, expandedBarHeight() - kCollapsedHeight);
    const int dist = qAbs(targetHeight - from);
    m_animDuration = qBound(kAnimMinMs,
                            qRound(qreal(kCollapseAnimMs) * dist / fullRange),
                            kCollapseAnimMs);
    m_animPaused = false;
    m_animClock.restart();
    if (m_animTimer && !m_animTimer->isActive())
        m_animTimer->start(kAnimFrameMs);
}

void SidebarWidget::onAnimTick()
{
    if (!m_transitioning || m_animPaused || m_animDuration <= 0) {
        if (m_animTimer)
            m_animTimer->stop();
        return;
    }
    const qreal t = qBound(qreal(0.0),
                           qreal(m_animClock.elapsed()) / qreal(m_animDuration),
                           qreal(1.0));
    // 先快后慢（缓出）：起步利落、末段缓停
    const qreal eased = 1.0 - (1.0 - t) * (1.0 - t) * (1.0 - t);
    if (m_quickTransition) {
        const int qh = qRound(m_animQuickFrom
                              + (m_animQuickTo - m_animQuickFrom) * eased);
        applyQuickTransitionHeight(qh);
    } else {
        const int h = qRound(m_animFrom + (m_animTo - m_animFrom) * eased);
        applyTransitionHeight(h);
    }
    if (t >= 1.0)
        finishHeightTransition();
}

void SidebarWidget::applyTransitionHeight(int h)
{
    h = qMax(0, h);
    if (height() != h)
        setFixedHeight(h);
    pinActiveContentToBottom();
    positionSelfInClient();
    update();
    emit interactiveGeometryChanged();
}

void SidebarWidget::pauseHeightAnimation()
{
    if (!m_transitioning)
        return;
    if (m_animTimer && m_animTimer->isActive())
        m_animTimer->stop();
    m_animPaused = true;
}

void SidebarWidget::resumeHeightAnimation()
{
    if (!m_transitioning || !m_animPaused)
        return;
    m_animPaused = false;
    if (m_quickTransition) {
        startQuickAreaAnimation(!m_state->collapsed() && quickAreaShouldShow());
        return;
    }
    const int target = targetBarHeight();
    if (height() == target) {
        finishHeightTransition();
        return;
    }
    startHeightAnimation(target);
}

void SidebarWidget::finishHeightTransition()
{
    if (m_animTimer)
        m_animTimer->stop();
    const bool wasTransitioning = m_transitioning;
    const bool wasQuickTransition = m_quickTransition;
    m_transitioning = false;
    m_quickTransition = false;
    m_animPaused = false;
    const int target = targetBarHeight();
    if (height() != target)
        setFixedHeight(target);
    applyCollapseVisual();
    // 小窗口展开时高度不足以容纳整列按钮：保持过渡中的贴底位置不变，
    // 避免收尾瞬间内容从贴底跳回顶部；快捷选区过渡为顶对齐，不受此规则影响。
    settleContentLayout(wasTransitioning && !wasQuickTransition && !m_state->collapsed()
                        && height() < expandedBarHeight());
    positionSelfInClient();
    update();
    // 过渡结束后再同步外侧箭头/面板：展开时避免箭头悬在尚未露出的按钮上方
    if (wasTransitioning)
        syncFloatingElements();
}

void SidebarWidget::pinActiveContentToBottom()
{
    // 过渡期间视口高度 = 栏高（滚动条已隐藏、无边框）；把完整内容底边
    // 对齐栏底：上方的功能按钮/快捷选区随栏体收缩/展开被自然裁掉或露出，
    // 末位按钮「收起/展开」始终贴在栏底不跳动。
    QWidget* content = m_scroll ? m_scroll->widget() : nullptr;
    if (!content)
        return;
    const int fullH = expandedBarHeight();
    const int viewH = qMax(1, height());
    if (content->height() != fullH)
        content->resize(content->width(), fullH);
    const int maxOffset = qMax(0, fullH - viewH);
    if (QScrollBar* vbar = m_scroll->verticalScrollBar()) {
        vbar->setRange(0, maxOffset);
        vbar->setValue(maxOffset);
    }
    const int offset = -maxOffset;
    if (content->y() != offset)
        content->move(content->x(), offset);
}

void SidebarWidget::settleContentLayout(bool keepBottom)
{
    // 过渡收尾：恢复常态滚动区（客户区过矮时仍可内部滚动）。
    // 默认回到顶端；keepBottom 用于小窗口展开收尾，保持贴底不跳位。
    QWidget* content = m_scroll ? m_scroll->widget() : nullptr;
    if (!content)
        return;
    if (m_scroll->verticalScrollBarPolicy() != Qt::ScrollBarAsNeeded)
        m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    content->layout()->activate();
    const int viewW = qMax(0, m_scroll->viewport()->width());
    const int viewH = qMax(0, m_scroll->viewport()->height());
    const int contentH = content->sizeHint().height();
    content->resize(viewW, contentH);
    const int maxScroll = qMax(0, contentH - viewH);
    const int scroll = (keepBottom && !m_state->collapsed()) ? maxScroll : 0;
    if (QScrollBar* vbar = m_scroll->verticalScrollBar()) {
        vbar->setRange(0, maxScroll);
        vbar->setValue(scroll);
    }
    content->move(0, -scroll);
}

void SidebarWidget::syncQuickColorButtons()
{
    if (!m_state || m_quickColorBtns.isEmpty())
        return;
    const QStringList colors = m_state->quickColors();
    const QString currentName = DefaultPreset::colorName(PenSettingsImpl::instance()->penColor());
    for (int i = 0; i < m_quickColorBtns.size(); ++i) {
        QPushButton* swatch = m_quickColorBtns.at(i);
        const QString name = i < colors.size() ? colors.at(i) : QStringLiteral("red");
        const QColor color = DefaultPreset::colorFromName(name);
        const bool selected = (name == currentName);
        const QSignalBlocker blocker(swatch);
        swatch->setChecked(selected);
        swatch->setProperty("quickColorName", name);
        swatch->setToolTip(QStringLiteral("快捷颜色：%1").arg(quickColorLabel(name)));
        // 与画笔面板色块同规格：方形 40×40、圆角 6、选中深蓝描边；
        // 白色块需浅灰默认描边才看得见边界
        swatch->setStyleSheet(
            QStringLiteral("QPushButton{background:%1; border-radius:6px; "
                           "border:3px solid %2; padding:0;}"
                           "QPushButton:checked{border:3px solid #1A4B8C;}")
                .arg(color.name(),
                     name == QLatin1String("white") ? QStringLiteral("#BBBBBB")
                                                    : QStringLiteral("transparent")));
    }
}

void SidebarWidget::onQuickColorClicked(int index)
{
    if (!m_state)
        return;
    const QStringList colors = m_state->quickColors();
    if (index < 0 || index >= colors.size())
        return;
    PenSettingsImpl::instance()->setPenColor(
        DefaultPreset::colorFromName(colors.at(index)));
    // 再点一次已选颜色时 setPenColor 不发信号，这里统一刷新选中态兜底
    syncQuickColorButtons();
}

void SidebarWidget::setQuickAreaHeight(int qh)
{
    qh = qBound(0, qh, kQuickColorHeight);
    m_quickHeight = qh;
    if (!m_quickColorBox)
        return;
    if (qh <= 0) {
        if (m_quickColorBox->isVisible())
            m_quickColorBox->setVisible(false);
        return;
    }
    if (!m_quickColorBox->isVisible())
        m_quickColorBox->setVisible(true);
    if (m_quickColorBox->minimumHeight() != qh || m_quickColorBox->maximumHeight() != qh)
        m_quickColorBox->setFixedHeight(qh);
}

void SidebarWidget::maybeAnimateQuickArea()
{
    if (!m_state || !m_quickColorBox)
        return;
    const bool desired = !m_state->collapsed() && quickAreaShouldShow();
    if (m_transitioning) {
        if (m_quickTransition) {
            // 快捷选区过渡中再次点批注/改配置：以最新目标为准从当前高度折返
            const int targetQ = desired ? kQuickColorHeight : 0;
            if (targetQ != m_animQuickTo)
                startQuickAreaAnimation(desired);
        } else if (!m_state->collapsed()) {
            // 侧栏展开过渡中工具/快捷配置变化：完整内容高度随之改变，
            // 同步快捷区显隐并按新目标继续过渡，避免收尾瞬间跳高
            const bool shownFull = m_quickColorBox->isVisible() && m_quickHeight > 0;
            if (shownFull != desired) {
                setQuickAreaHeight(desired ? kQuickColorHeight : 0);
                if (QWidget* content = m_scroll ? m_scroll->widget() : nullptr) {
                    content->layout()->activate();
                    content->resize(width(), expandedBarHeight());
                }
                pinActiveContentToBottom();
                startHeightAnimation(targetBarHeight());
            }
        }
        return;
    }
    const bool shown = m_quickColorBox->isVisible() && m_quickHeight > 0;
    if (desired == shown)
        return;
    if (!isVisible() || m_availableHeight <= 0) {
        // 初始装配/侧栏不可见：直接落终态（不播过渡）
        applyCollapseVisual();
        const int target = targetBarHeight();
        if (height() != target)
            setFixedHeight(target);
        if (QWidget* content = m_scroll ? m_scroll->widget() : nullptr)
            content->layout()->activate();
        return;
    }
    startQuickAreaAnimation(desired);
}

void SidebarWidget::startQuickAreaAnimation(bool show)
{
    const int fromQ = (m_quickColorBox && m_quickColorBox->isVisible()) ? m_quickHeight : 0;
    const int toQ = show ? kQuickColorHeight : 0;
    m_quickTransition = true;
    m_transitioning = true;
    m_animPaused = false;
    m_animQuickFrom = fromQ;
    m_animQuickTo = toQ;
    if (fromQ == toQ) {
        finishHeightTransition();
        return;
    }
    const int dist = qAbs(toQ - fromQ);
    m_animDuration = qBound(kAnimMinMs,
                            qRound(qreal(kQuickAnimMs) * dist / kQuickColorHeight),
                            kQuickAnimMs);
    m_animClock.restart();
    if (m_scroll)
        m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    if (QWidget* content = m_scroll ? m_scroll->widget() : nullptr)
        content->layout()->activate();
    if (m_animTimer && !m_animTimer->isActive())
        m_animTimer->start(kAnimFrameMs);
}

void SidebarWidget::applyQuickTransitionHeight(int qh)
{
    setQuickAreaHeight(qh);
    if (QWidget* content = m_scroll ? m_scroll->widget() : nullptr) {
        content->layout()->activate();
        // 快捷选区动画采用顶对齐：完整内容高度随选区高度同步增长/缩短，
        // 视觉上像选区把下方按钮平稳推开（不裁剪、不跳位）。
        const int contentH = kBarContentHeight
                             + (qh > 0 ? kBtnSpacing + qh : 0);
        const int target = qMin(contentH, qMax(m_availableHeight, 0));
        if (height() != target)
            setFixedHeight(target);
        if (content->height() != contentH || content->width() != width())
            content->resize(width(), contentH);
        if (content->y() != 0)
            content->move(0, 0);
    }
    positionSelfInClient();
    update();
    emit interactiveGeometryChanged();
}

void SidebarWidget::positionSelfInClient()
{
    // 过渡帧内同步按"栏中心比例 + 当前栏高"摆位（与 AppController::placeSidebars
    // 同一公式）：上下对称收拢/撑开，视觉中心不动，不依赖下一轮事件循环。
    if (!m_clientRectGlobal.isValid() || !m_state)
        return;
    const int h = height();
    const int minTop = m_clientRectGlobal.top();
    const int maxTop = qMax(minTop, m_clientRectGlobal.bottom() - h + 1);
    const int center = m_clientRectGlobal.top()
                       + qRound(m_clientRectGlobal.height() * m_state->barCenterRatio());
    const int y = qBound(minTop, center - h / 2, maxTop);
    const int x = (m_side == Side::Left)
                      ? m_clientRectGlobal.left()
                      : m_clientRectGlobal.right() - width() + 1;
    if (x != this->x() || y != this->y())
        move(x, y);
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
    syncQuickColorButtons();
    if (collapsed != m_renderedCollapsed) {
        // 收起/展开切换：平滑过渡到新栏高（按钮随栏体卷出/卷入，末位按钮贴底不跳位）
        m_renderedCollapsed = collapsed;
        beginCollapseTransition(collapsed);
    } else {
        // 批注激活/取消或快捷配置变化：快捷选区平滑展开/收起
        maybeAnimateQuickArea();
    }
    syncFloatingElements();
}

void SidebarWidget::syncFloatingElements()
{
    const bool collapsed = m_state->collapsed();
    const int tool = static_cast<int>(m_state->activeTool());
    m_btns[2]->setChecked(tool == 2);
    m_btns[3]->setChecked(tool == 3);

    m_arrow->setPointRight(m_side == Side::Left);

    // 收起态 / 过渡进行中 / 无激活工具 / 侧栏尚未显示（mapToGlobal 会得到无效坐标）：
    // 一律隐藏浮出元素。正常显示路径**不再**先无条件 hide()：双侧边栏共享状态，
    // 一次变化会让另一侧先被 AppController::positionPanels() 展开，随后它自己的
    // applyState 又 hide→show 同一面板，在无合成器环境下产生可见 unmap→map 闪烁。
    // 展开过渡中先隐藏，待栏体撑开后再出现：避免箭头悬在尚未露出的按钮上方。
    // 快捷选区过渡不隐藏浮出元素：箭头/面板随批注按钮逐帧跟位即可
    if (collapsed || (m_transitioning && !m_quickTransition) || tool < 0 || !isVisible()
        || m_clientRectGlobal.isNull()) {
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
