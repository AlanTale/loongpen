#pragma once
// ============================================================================
// WpsBridge.h —— WPS 演示加载项桥（本机回环事件接收）
//
// 背景：WPS Linux 版**没有官方 D-Bus 接口**，此前 src/dbus/WpsDBusClient 的
// "候选服务名/路径/接口/属性名"逐个试探纯属碰运气，实测常探测失败并降级。
// WPS 真正的官方集成通道是「WPS 加载项」（jsaddons，官方文档明确已适配
// Windows/Linux）：加载项是运行在 WPS 内置 Chromium 里的网页，可订阅演示
// 事件、读取当前页码，并可发起 HTTP 请求。
//
// 本模块即该通道的 loongpen 侧端点：在 127.0.0.1:<kDefaultPort> 上开一个
// 极简 HTTP 服务端，接收加载项推送的放映事件。
//
// 协议（加载项 → 本模块；加载项源码见 packaging/wps-addon/main.js）：
//   POST /event   body 为单行 JSON：
//     {"ev":"heartbeat","playing":true,"page":3,"total":20,"show":1}   周期心跳（桥在线凭据）
//     {"ev":"begin","playing":true,"page":1,"total":20,"show":1}       进入放映（SlideShowBegin）
//     {"ev":"end","playing":false,"show":0}                            退出放映（SlideShowEnd）
//     {"ev":"slideNext","page":4,"total":20,"show":1}                  真实翻页（SlideShowNextSlide）
//     {"ev":"buildNext","page":4,"click":2,"total":20,"show":1}        页内单击动画（SlideShowNextClick）
//     {"ev":"page","page":4,"total":20,"show":1}                       页码直报（定时器读 SlideIndex）
//
//   total 字段是 WPS 官方 `ActivePresentation.Slides.Count`，即**总页数**；
//   缺失或不可读时为 -1（上层沿用既有值，不改变）。
//   GET  /ping    健康检查（返回 ok）
//
//   —— 命令通道（本模块 → 加载项；用于上一页/下一页/退出）——
//   GET  /cmd     长轮询：有命令立即返回 {"cmd":"next","seq":N}；无命令则挂起，
//                 直到有命令或超时（超时回空对象 {} 并关闭，加载项立即重连）。加载项收到
//                 后用官方 JSAPI 执行 SlideShowView.Next / Previous / Exit，再
//                 POST {"ev":"ack","seq":N,"ok":1} 回执。
//
//   为什么翻页/退出必须走加载项而不是 XTEST 注入键盘：
//     现场缺陷——外部注入的翻页键会让 WPS 放映状态机停在"换页动画进行中"，
//     此后侧边栏的上一页/下一页/退出与 WPS 自带放映命令一起被忽略，只有用
//     WPS 自己的方式再走一次动画才恢复一次；退出放映/重进都不清除该状态，
//     必须强杀全部 WPS 进程。让 WPS **在自己的进程内**用官方 API 执行命令，
//     与用户点 WPS 自身按钮是同一入口，不会再破坏放映状态机。
//
//   【兜底策略（现场缺陷二次修复）】
//     只要本进程**见过** GET /cmd（commandChannelSeen()），命令通道就算"存在
//     过"：此后排队超时、回执超时、加载项短暂离线，一律**只留痕、不补发**
//     D-Bus/XTEST。原因：加载项通常已经执行了命令（回执丢失/延迟），再注入
//     一次恰好落在换页动画中途，就会把 WPS 永久卡死（不可恢复）；而一次没
//     反应的点击远好于整场放映失控。
//     旧通道只保留给"从未建立过命令通道"的现场（旧版加载项 / 未安装），
//     那里没有别的翻页手段，属已知取舍。
//
//   Host 头必须是回环字面量（127.0.0.1 / localhost / ::1）；其它取值一律 403 ——
//   端点虽只绑回环，但任意网页都能用简单请求（text/plain 不触发 CORS 预检）打到
//   它，DNS rebinding 会让 Host 变成攻击者域名，据此可拦下页面伪造事件。
//   浏览器必带 Host；不带 Host 的本机工具（curl 诊断等）照常放行。
//
//   page  字段是 WPS 官方 `SlideShowWindow.View.Slide.SlideIndex`，即**物理页
//   页码**；页内动画步进不会改变它。这正是"页"与"动画"的官方语义区分。
//   show  字段是加载项对放映态的三态判定（1/0/-1，见 BridgeEvent::showVerdict）：
//   loongpen 侧**放映状态唯一依据**就是它（及 begin/end 事件）—— 窗口特征
//   无法区分"编辑窗口铺满整屏"与"真放映"（几何完全相同），唯有 WPS 自己的
//   判定能区分；本版已彻底移除窗口特征/D-Bus 状态判据（见 WpsMonitorImpl.h）。
//
// 端口号必须与 packaging/wps-addon/main.js 中的 BRIDGE_PORT 保持一致。
//
// 降级姿势：桥只是"页码来源之一"。桥不可用时由 PageTracker 判断是否还有其它
// 权威来源（D-Bus 真页码）；两者皆无时保持页码不变（宁可停住，不乱切页）。
// ============================================================================

#include <QObject>
#include <QByteArray>
#include <QHash>
#include <QQueue>
#include <QString>

class QSocketNotifier;
class QTimer;

namespace lp {

// 加载项推送的事件类型
enum class BridgeEventType {
    Unknown = 0,
    Heartbeat,       // 周期状态上报
    SlideshowBegin,  // 进入放映
    SlideshowEnd,    // 退出放映
    SlideNext,       // 真实翻页（WPS SlideShowNextSlide）
    BuildNext,       // 页内单击动画（WPS SlideShowNextClick）：不改页码
    CommandAck,      // 命令回执（加载项已用官方 JSAPI 执行 next/prev/exit）
};

struct BridgeEvent {
    BridgeEventType type = BridgeEventType::Unknown;
    int page = -1;         // WPS 真实页码（SlideIndex，1 起）；-1 = 本次未提供
    int totalPages = -1;   // WPS 总页数（Slides.Count）；-1 = 本次未提供
    bool playing = false;  // 放映中
    int clickIndex = -1;   // 页内动画步索引（GetClickIndex）；-1 = 未提供
    // 加载项对"是否正在放映"的三态判定（WPS 官方 JSAPI 探针结论）：
    //   1 = 确认在放映（SlideShowWindow/View/Slide 可读或 IsFullScreen 为真）
    //   0 = 确认不在放映（探针执行成功但拿不到放映证据）
    //  -1 = 本条上报未携带结论（探针全失败/字段缺失/垃圾值）→ 上层沿用最近
    //       一次明确判定；若本次会话从未有过明确判定，则闸门不启用（退回窗口
    //       特征判定）。这样既不因单条异常上报而闸门抖动，也不会永久丢掉闸门。
    // 这是"页 / 动画 / 放映态"三者中唯一由 WPS 自己给出的语义信号：窗口特征
    // 无法区分"编辑窗口铺满整屏"与"真放映"（两者几何完全相同）。
    int showVerdict = -1;
};

class WpsBridgeImpl : public QObject {
    Q_OBJECT
public:
    // 固定回环端口：加载项是浏览器环境，无法读本地文件得知端口，故写死同值。
    static constexpr quint16 kDefaultPort = 39674;

    explicit WpsBridgeImpl(QObject* parent = nullptr);
    ~WpsBridgeImpl() override;

    bool start(quint16 port = kDefaultPort);
    void stop();
    bool online() const { return m_online; }   // 最近 kOnlineMs 内收到过消息
    quint16 port() const { return m_port; }
    // 本进程是否见过命令通道（GET /cmd）。true 表示加载项具备官方 JSAPI
    // 执行能力 —— 此后上层禁止回退 D-Bus/XTEST（外部注入会让 WPS 卡死）。
    bool commandChannelSeen() const { return m_cmdEverSeen; }

    // —— 命令下发（翻页/退出；见文件头"命令通道"）——
    // 返回 false 只有两种含义：
    //   1) 加载项当前不在线（最近 3s 无任何消息）；
    //   2) 本进程从未见过 GET /cmd（旧版加载项：没有命令通道）。
    // 两种情况调用方才可回退旧通道；而"见过命令通道后的超时"不属于 false，
    // 超时只发 commandTimedOut 留痕，禁止补发（见文件头兜底策略）。
    bool queueCommand(const QString& cmd);
    // 丢弃全部待发/在途命令（退出放映时调用）：避免放映结束后恢复的加载项
    // 补发上一条命令，把下一次放映（或编辑器窗口）误翻一页。
    void clearCommands();

signals:
    void eventReceived(const lp::BridgeEvent& ev);
    void onlineChanged(bool online);
    // 命令未被加载项确认（排队超时 / 回执超时 / 加载项明确报 ok=0）。
    // **仅供留痕与在线状态告警**：加载项通常已经执行了命令（只是回执丢失或
    // 延迟），调用方不得据此回退旧通道 —— 那会把 WPS 卡在换页动画中。
    void commandTimedOut(const QString& cmd);

private:
    struct Client {
        int fd = -1;
        QByteArray buf;             // 累积未解析完的请求字节
        qint64 bornMs = 0;          // 建立时刻（僵死连接回收用）
        QSocketNotifier* notifier = nullptr;
        // GET /cmd 长轮询挂起状态：等待期间不回包、不回收（见 kCmdWaitMs）
        bool waitingCmd = false;
        qint64 waitSinceMs = 0;
    };

    struct Command {
        QString name;       // next / prev / exit
        quint64 seq = 0;    // 下发序号（加载项回执时原样带回）
        qint64 queuedMs = 0;
    };

    void onListenReadable();
    void onClientReadable(int fd);
    void handleRequest(int fd, const QByteArray& req);
    void handlePayload(const QByteArray& body);
    void closeClient(int fd);
    void closeAllClients();
    void sweep();                   // 周期：在线判定 + 僵死连接回收 + 命令超时
    void setOnline(bool on);
    void flushCommands();           // 把待发命令交给挂起中的长轮询连接
    void onCommandAck(quint64 seq); // 加载项回执：确认命令已执行

    int m_fd = -1;                  // 监听 socket（-1 = 未启动）
    quint16 m_port = 0;
    QSocketNotifier* m_notifier = nullptr;
    QHash<int, Client*> m_clients;  // fd → 连接状态
    qint64 m_lastMsgMs = 0;         // 最近一次收到请求的时刻
    bool m_online = false;
    QTimer* m_sweepTimer = nullptr;

    QQueue<Command> m_cmds;         // 待下发命令（上限 kMaxPendingCmds）
    Command m_inflight;             // 已下发、等待 ack 的命令（seq=0 表示无）
    quint64 m_nextSeq = 1;
    // 本进程生命周期内是否见过 GET /cmd。旧版加载项从不请求该端点 ——
    // 没见过就说明命令通道根本不存在，queueCommand 直接返回 false（立即走
    // 旧通道），也让"未升级加载项"的现场与旧行为完全一致。
    // **一旦置 true 就不再回退清零**：命令通道存在过即视为"本环境有官方
    // 执行能力"，后续任何超时都不得补发键盘注入（见文件头兜底策略）。
    bool m_cmdEverSeen = false;
};

} // namespace lp
