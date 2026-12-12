// ============================================================================
// WpsBridge.cpp —— WPS 演示加载项桥（本机回环事件接收）实现
//
// 实现要点：
//   1. 纯 POSIX socket + QSocketNotifier，**不引入 Qt Network 模块**
//      （本项目刻意保持 Qt 依赖面最小：QtCore/QtGui/QtWidgets/QtDBus），
//      避免为此改动 deb 的 Qt 库清单与普通 deb 的 Depends。
//   2. 全程主线程、非阻塞：accept/recv 均非阻塞，靠 QSocketNotifier 驱动，
//      绝不阻塞 GUI 线程（本工具对输入延迟敏感）。
//   3. 只监听 127.0.0.1（回环），不对外暴露；请求体上限 8KB 防滥用；
//      僵死连接 2s 回收（对端连上却不发完整请求时不拖住资源）。
//   4. 任何请求都算"桥在线"凭据；响应带 Access-Control-Allow-Origin，
//      便于加载项读取返回（即便 CORS 读取被拦，POST 本身也已送达服务端）。
// ============================================================================

#include "wps/WpsBridge.h"

#include "common/DebugLog.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSocketNotifier>
#include <QTimer>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace lp {
namespace {

constexpr int kOnlineMs      = 3000;   // 最近 3s 内有消息 → 桥在线
constexpr int kSweepMs       = 1000;   // 在线判定 + 僵死连接回收节拍
constexpr int kClientIdleMs  = 2000;   // 连接建立后无完整请求的最长等待
constexpr int kMaxRequestBuf = 8192;   // 单请求缓冲上限
constexpr int kBacklog       = 8;
// 并发连接上限：端点对本机任意用户可达，无上限时本地进程可用大量连接
// 耗尽本进程 fd 并制造周期性 sweep 负担。正常使用（加载项每 300ms 一次
// 请求、一次一连接）远低于该值。
constexpr int kMaxClients    = 16;
// —— 命令通道参数 ——
// 长轮询挂起上限：加载项在 WPS 进程内，正常情况下 1~2ms 内就有命令到达；
// 挂起只是"没有命令时不要空转"。超过该时长的挂起连接由 sweep 关闭（不回包），
// 加载项收到 EOF 后立即重连，形成持续可用的命令通道。
constexpr int kCmdWaitMs        = 15000;
// 命令回执超时：加载项拿到命令后要在该时间内用官方 JSAPI 执行并回 ack。
// 超时即认为通道失效（页面被卸载/JS 卡死），发 commandTimedOut 让上层回退
// 旧通道，避免按钮"点了没反应"。
constexpr qint64 kCmdAckTimeoutMs = 2000;
// 排队超时：命令入队后迟迟没有加载项长轮询来取（页面被卸载/JS 卡死）。
// 健康状态下加载项的长轮询一直挂着，命令是立即被取走的（微秒级）。
constexpr qint64 kCmdQueueTimeoutMs = 800;
// 待发命令上限：连击时只保留最近几条，避免加载项恢复后一次性补发一串翻页。
constexpr int kMaxPendingCmds   = 4;

qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

bool setNonBlocking(int fd)
{
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return false;
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

// 跨域响应头：加载项若用 fetch 读返回需要它；sendBeacon/XHR 发送不需要。
QByteArray corsHeaders()
{
    return QByteArray("Access-Control-Allow-Origin: *\r\n"
                      "Access-Control-Allow-Methods: POST, GET, OPTIONS\r\n"
                      "Access-Control-Allow-Headers: Content-Type\r\n");
}

QByteArray httpReply(const char* status, const QByteArray& body)
{
    QByteArray resp("HTTP/1.1 ");
    resp += status;
    resp += "\r\n";
    resp += corsHeaders();
    resp += "Content-Length: ";
    resp += QByteArray::number(body.size());
    resp += "\r\nConnection: close\r\n\r\n";
    resp += body;
    return resp;
}

// Host 头是否为回环字面量（或缺失）。
// 为什么必须校验：端点虽只绑 127.0.0.1，但**任意网页**都能用 fetch/sendBeacon
// 对它发简单请求（text/plain 不触发 CORS 预检），恶意页面借此可伪造放映事件
//（DNS rebinding 让域名解析到 127.0.0.1 时 Host 会是攻击者域名，据此可拦下）。
// 浏览器一定会带 Host，故"缺失即放行"不会削弱该防护，只避免误伤不带 Host 的
// 极简客户端（本机诊断脚本等）。
// 严格校验是否为 127.0.0.0/8 内的 IPv4 字面量（必须恰好四段十进制，各 0~255）。
// 不得用 startsWith("127.")：像 127.0.0.1.evil.com 这类"域名解析到回环"的攻击者
// Host，其前缀同样是 "127."，会被误判为回环而放行，使 DNS rebinding 防护失效。
bool isLoopbackIpv4(const QByteArray& hostPart)
{
    const QList<QByteArray> octets = hostPart.split('.');
    if (octets.size() != 4)
        return false;
    for (const QByteArray& o : octets) {
        if (o.isEmpty() || o.size() > 3)
            return false;
        for (char c : o) {
            if (c < '0' || c > '9')
                return false;   // 拒绝 "+1"/"-1"/"0x7f"/空白等非十进制写法
        }
        bool ok = false;
        const int v = o.toInt(&ok);
        if (!ok || v > 255)
            return false;
    }
    return octets.first().toInt() == 127;
}

bool hostIsLoopback(const QByteArray& head, QByteArray* hostValue)
{
    static const char kHostHdr[] = "\r\nhost:";
    const QByteArray lower = head.toLower();
    const int hp = lower.indexOf(kHostHdr);
    if (hp < 0) {
        if (hostValue)
            hostValue->clear();
        return true;   // 无 Host 头：非浏览器客户端，放行
    }
    int v0 = hp + static_cast<int>(sizeof(kHostHdr) - 1);
    int v1 = head.indexOf("\r\n", v0);
    if (v1 < 0)
        v1 = head.size();
    const QByteArray host = head.mid(v0, v1 - v0).trimmed().toLower();
    if (hostValue)
        *hostValue = host;
    // 提取主机字面量（去掉端口）。不能一律按"最后一个 ':' 之前"截断：
    //   - 带方括号的 IPv6（"[::1]:39674"）必须取到 ']' 为止；
    //   - 不带方括号的 IPv6（"::1"）本身含多个冒号，末段不是端口。
    // 旧实现把 "[::1]:39674" 截成 "[:"、把 "::1" 截成 ":"，导致合法的
    // IPv6 回环客户端被 403 拒绝（只误伤、不放松防护，但仍是错误判定）。
    QByteArray hostPart = host;
    const int lb = host.indexOf('[');
    const int rb = host.lastIndexOf(']');
    if (lb >= 0 && rb > lb) {
        hostPart = host.left(rb + 1);
    } else {
        // 仅当"恰好一个冒号"且其后全为十进制数字时，才把冒号后当作端口
        const int firstColon = host.indexOf(':');
        const int lastColon = host.lastIndexOf(':');
        if (firstColon >= 0 && firstColon == lastColon) {
            const QByteArray port = host.mid(lastColon + 1);
            bool allDigits = !port.isEmpty();
            for (char c : port) {
                if (c < '0' || c > '9') {
                    allDigits = false;
                    break;
                }
            }
            if (allDigits)
                hostPart = host.left(lastColon);
        }
    }
    return hostPart == "localhost" || hostPart == "::1" || hostPart == "[::1]"
        || isLoopbackIpv4(hostPart);
}

} // namespace

// ---------------------------------------------------------------------------
// 生命周期
// ---------------------------------------------------------------------------

WpsBridgeImpl::WpsBridgeImpl(QObject* parent) : QObject(parent) {}

WpsBridgeImpl::~WpsBridgeImpl()
{
    stop();
}

bool WpsBridgeImpl::start(quint16 port)
{
    if (m_fd >= 0)
        return true;

    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        LP_DEBUG("WPS", "桥启动失败：socket() errno=%d", errno);
        return false;
    }
    int on = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);   // 仅回环，不暴露到局域网
    addr.sin_port = ::htons(port);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        LP_DEBUG("WPS", "桥启动失败：bind(127.0.0.1:%u) errno=%d", port, errno);
        ::close(fd);
        return false;
    }
    if (::listen(fd, kBacklog) < 0 || !setNonBlocking(fd)) {
        LP_DEBUG("WPS", "桥启动失败：listen/非阻塞设置 errno=%d", errno);
        ::close(fd);
        return false;
    }

    m_fd = fd;
    m_port = port;
    m_notifier = new QSocketNotifier(fd, QSocketNotifier::Read, this);
    connect(m_notifier, &QSocketNotifier::activated,
            this, &WpsBridgeImpl::onListenReadable);

    m_sweepTimer = new QTimer(this);
    m_sweepTimer->setInterval(kSweepMs);
    connect(m_sweepTimer, &QTimer::timeout, this, &WpsBridgeImpl::sweep);
    m_sweepTimer->start();

    LP_DEBUG("WPS", "WPS 加载项桥监听 127.0.0.1:%u（需在 WPS 侧加载 packaging/wps-addon）",
             static_cast<unsigned>(port));
    return true;
}

void WpsBridgeImpl::stop()
{
    closeAllClients();
    if (m_sweepTimer) {
        m_sweepTimer->stop();
        m_sweepTimer->deleteLater();
        m_sweepTimer = nullptr;
    }
    if (m_notifier) {
        // 先停止可读通知再关闭 fd：QSocketNotifier 对已关闭的 fd 仍可能被
        // 事件循环报告（fd 号还可能被新 socket 复用），先 disable 才能避免
        // 关闭后仍回调到 onListenReadable。
        m_notifier->setEnabled(false);
        m_notifier->deleteLater();
        m_notifier = nullptr;
    }
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
    // 命令通道随桥一起失效：清空待发/在途命令，避免下次 start() 后补发旧动作
    m_cmds.clear();
    m_inflight = Command();
    setOnline(false);
}

// ---------------------------------------------------------------------------
// 命令通道（翻页/退出）
// ---------------------------------------------------------------------------

bool WpsBridgeImpl::queueCommand(const QString& cmd)
{
    // 加载项不在线 = 没人执行命令。返回 false 让调用方判断能否走旧通道：
    // 见过命令通道的现场，上层会直接放弃（不注入键盘）；只有从未见过
    // 命令通道的旧版加载项现场才会真正走 D-Bus/XTEST。
    if (!m_online || m_fd < 0)
        return false;
    if (cmd.isEmpty())
        return false;
    // 从未收到过 GET /cmd：加载项是旧版（没有命令通道）。直接返回 false，
    // 让调用方**立即**走旧通道 —— 不要入队等 800ms 超时，否则旧版加载项的
    // 现场每次翻页都会先卡一下。
    if (!m_cmdEverSeen)
        return false;
    while (m_cmds.size() >= kMaxPendingCmds)
        m_cmds.dequeue();   // 连击限流：丢最旧的，不让加载项恢复后补发一串
    Command c;
    c.name = cmd;
    c.seq = m_nextSeq++;
    c.queuedMs = nowMs();
    m_cmds.enqueue(c);
    LP_DEBUG("WPS", "命令入队 %s（seq=%llu，等待加载项长轮询取走）",
             cmd.toUtf8().constData(), static_cast<unsigned long long>(c.seq));
    flushCommands();
    return true;
}

void WpsBridgeImpl::clearCommands()
{
    if (!m_cmds.isEmpty() || m_inflight.seq != 0)
        LP_DEBUG("WPS", "清空命令通道（待发 %d 条，在途 seq=%llu）",
                 int(m_cmds.size()),
                 static_cast<unsigned long long>(m_inflight.seq));
    m_cmds.clear();
    m_inflight = Command();
}

void WpsBridgeImpl::flushCommands()
{
    if (m_cmds.isEmpty())
        return;
    // 每次找一个挂起中的长轮询连接，交付一条命令后立即关闭该连接
    //（加载项在 onload 里立刻重连，保持通道常驻）。
    for (;;) {
        int target = -1;
        for (auto it = m_clients.constBegin(); it != m_clients.constEnd(); ++it) {
            if (it.value() && it.value()->waitingCmd) {
                target = it.key();
                break;
            }
        }
        if (target < 0 || m_cmds.isEmpty())
            return;

        Client* c = m_clients.value(target, nullptr);
        if (c)
            c->waitingCmd = false;
        const Command cmd = m_cmds.dequeue();
        // 同一时刻只跟踪一条在途命令：连击时前一条已被新命令覆盖语义，
        // 只按最后一条的回执/超时判定即可（都是对同一放映窗口的动作）。
        m_inflight = cmd;
        m_inflight.queuedMs = nowMs();   // 以"下发时刻"计回执超时（不含排队时间）
        const QByteArray body = QByteArray("{\"cmd\":\"")
                                + cmd.name.toUtf8() + "\",\"seq\":"
                                + QByteArray::number(static_cast<qulonglong>(cmd.seq))
                                + "}";
        const QByteArray resp = httpReply("200 OK", body);
        if (c) {
            // MSG_NOSIGNAL：对端提前关闭时不产生 SIGPIPE（否则会杀掉整个进程）
            ::send(target, resp.constData(), static_cast<size_t>(resp.size()),
                   MSG_NOSIGNAL);
        }
        LP_DEBUG("WPS", "命令已下发 %s（seq=%llu）",
                 cmd.name.toUtf8().constData(),
                 static_cast<unsigned long long>(cmd.seq));
        closeClient(target);
    }
}

void WpsBridgeImpl::onCommandAck(quint64 seq)
{
    if (m_inflight.seq == 0 || seq != m_inflight.seq) {
        // 迟到/重复回执（命令已超时只丢痕、不补发）：仅记录，不再执行动作
        LP_DEBUG("WPS", "忽略迟到命令回执 seq=%llu（在途=%llu）",
                 static_cast<unsigned long long>(seq),
                 static_cast<unsigned long long>(m_inflight.seq));
        return;
    }
    LP_DEBUG("WPS", "命令已由加载项执行 %s（seq=%llu）",
             m_inflight.name.toUtf8().constData(),
             static_cast<unsigned long long>(seq));
    m_inflight = Command();
}

// ---------------------------------------------------------------------------
// 连接处理（全非阻塞）
// ---------------------------------------------------------------------------

void WpsBridgeImpl::onListenReadable()
{
    if (m_fd < 0)
        return;
    for (;;) {
        const int cfd = ::accept(m_fd, nullptr, nullptr);
        if (cfd < 0) {
            if (errno == EINTR || errno == ECONNABORTED || errno == EPROTO)
                continue;   // 单个连接异常：继续接纳后续连接
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;      // 本轮连接已接纳完
            // 资源耗尽（EMFILE/ENFILE/ENOBUFS/ENOMEM 等）：监听 socket 仍处于
            // 可读状态，若继续由 QSocketNotifier 驱动，会形成"accept 失败 →
            // 立即再次可读"的 GUI 线程忙循环，输入与渲染一起卡死。这里暂停
            // 监听可读通知，由 sweep() 每秒恢复一次重试（腾出 fd 后自愈）。
            if (m_notifier)
                m_notifier->setEnabled(false);
            LP_DEBUG("WPS", "桥：accept 失败 errno=%d，暂停接纳（sweep 周期重试）",
                     errno);
            break;
        }
        if (!setNonBlocking(cfd)) {
            ::close(cfd);
            continue;
        }
        if (m_clients.size() >= kMaxClients) {
            LP_DEBUG("WPS", "桥：并发连接已达上限 %d，拒绝新连接", kMaxClients);
            ::close(cfd);
            continue;
        }
        auto* c = new Client;
        c->fd = cfd;
        c->bornMs = nowMs();
        c->notifier = new QSocketNotifier(cfd, QSocketNotifier::Read, this);
        connect(c->notifier, &QSocketNotifier::activated, this,
                [this, cfd]() { onClientReadable(cfd); });
        m_clients.insert(cfd, c);
    }
}

void WpsBridgeImpl::onClientReadable(int fd)
{
    Client* c = m_clients.value(fd, nullptr);
    if (!c)
        return;

    char buf[2048];
    bool peerClosed = false;   // 对端已发 FIN（写端关闭）
    for (;;) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            c->buf.append(buf, static_cast<int>(n));
            if (c->buf.size() > kMaxRequestBuf) {
                LP_DEBUG("WPS", "桥：请求超过 %d 字节上限，断开", kMaxRequestBuf);
                closeClient(fd);
                return;
            }
            continue;   // 尽快排空，一次读满可能仍有残留
        }
        if (n == 0) {
            peerClosed = true;   // 对端已关闭写端：按已收到的内容处理
            break;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            break;
        closeClient(fd);
        return;
    }

    // 请求完整性：头部结束标记 + Content-Length 满足
    const int hdrEnd = c->buf.indexOf("\r\n\r\n");
    if (hdrEnd < 0) {
        // 已 FIN 却没收全请求 → 不会再有数据，必须立即断开。EOF 状态的 fd 对
        // QSocketNotifier 而言永远"可读"，留着会让它在主线程（GUI/输入通路）
        // 上反复触发空转，直到 2s 僵死回收才停 —— 本工具对输入延迟敏感，
        // 这种空转会直接造成卡顿。
        if (peerClosed) {
            LP_DEBUG("WPS", "桥：对端在发完请求前关闭，断开");
            closeClient(fd);
        }
        return;         // 头未收全，等下一轮
    }
    qint64 need = 0;
    const QByteArray head = c->buf.left(hdrEnd).toLower();
    const int clPos = head.indexOf("content-length:");
    if (clPos >= 0) {
        QByteArray line = head.mid(clPos + 15);
        const int eol = line.indexOf("\r\n");
        if (eol >= 0)
            line = line.left(eol);
        bool ok = false;
        need = line.trimmed().toLongLong(&ok);
        if (!ok || need < 0)
            need = 0;
    }
    if (c->buf.size() < hdrEnd + 4 + need) {
        if (peerClosed) {   // 同上：已 FIN 就不会再补齐，立即断开避免空转
            LP_DEBUG("WPS", "桥：对端在发完请求体前关闭，断开");
            closeClient(fd);
        }
        return;         // body 未收全
    }

    // 已完整收下一个请求：把请求字节从缓冲里摘掉再处理。
    // 必须摘除 —— /cmd 长轮询连接在挂起期间仍留在 m_clients 里，若缓冲残留
    // 请求字节，对端关闭（addon 页面卸载/重载）触发 EOF 时会被当成"又一个
    // 完整请求"再解析一遍：已死的连接被重新登记为等待者，命令会"下发"给
    // 一个关闭的 socket（现场表现：命令永远收不到回执，必然超时）。
    const int reqLen = hdrEnd + 4 + static_cast<int>(need);
    const QByteArray req = c->buf.left(reqLen);
    c->buf.remove(0, reqLen);
    handleRequest(fd, req);
}

void WpsBridgeImpl::handleRequest(int fd, const QByteArray& req)
{
    const int hdrEnd = req.indexOf("\r\n\r\n");
    const QByteArray head = req.left(hdrEnd);
    const QByteArray body = req.mid(hdrEnd + 4);

    const int sp1 = head.indexOf(' ');
    const int sp2 = (sp1 >= 0) ? head.indexOf(' ', sp1 + 1) : -1;
    const QByteArray method = (sp1 > 0) ? head.left(sp1) : QByteArray();
    const QByteArray path =
        (sp1 > 0 && sp2 > sp1) ? head.mid(sp1 + 1, sp2 - sp1 - 1) : QByteArray();

    // 来源校验：非回环 Host 一律拒绝（localhost CSRF / DNS rebinding，见
    // hostIsLoopback 注释）。拒绝发生在"计入在线凭据"之前 —— 被拒请求不能
    // 被当作"加载项在线"的证据。
    QByteArray host;
    if (!hostIsLoopback(head, &host)) {
        LP_DEBUG("WPS", "桥：拒绝非回环 Host 的请求（Host=%s，判为页面伪造）",
                 host.constData());
        const QByteArray deny = httpReply("403 Forbidden", QByteArrayLiteral("no"));
        // MSG_NOSIGNAL：对端提前关闭时不产生 SIGPIPE（否则会杀掉整个进程）
        ::send(fd, deny.constData(), static_cast<size_t>(deny.size()), MSG_NOSIGNAL);
        closeClient(fd);
        return;
    }

    // 任何到达本端点的请求都是"加载项在运行"的证据
    m_lastMsgMs = nowMs();
    setOnline(true);

    QByteArray resp;
    if (method == "OPTIONS") {
        resp = httpReply("204 No Content", QByteArray());
    } else if (method == "POST" && path == "/event") {
        handlePayload(body);
        resp = httpReply("200 OK", QByteArrayLiteral("ok"));
    } else if (method == "GET" && path == "/cmd") {
        // 命令长轮询：有命令 → 立刻回包并关闭；没有 → 挂起等待
        //（flushCommands 在有命令时写入并关闭，sweep 负责超时回收）。
        Client* c = m_clients.value(fd, nullptr);
        if (c) {
            // 收到 /cmd 即证明加载项具备命令通道：解除"旧版加载项"的判定，
            // 让升级后重载的加载项无需重启 loongpen 也能启用新通道。
            // 该标志只置不清：通道存在过，就永远不再回退键盘注入。
            m_cmdEverSeen = true;
            c->waitingCmd = true;
            c->waitSinceMs = nowMs();
            flushCommands();
        }
        return;
    } else if (method == "GET" && path == "/ping") {
        resp = httpReply("200 OK", QByteArrayLiteral("ok"));
    } else {
        resp = httpReply("404 Not Found", QByteArrayLiteral("no"));
    }
    // MSG_NOSIGNAL：对端提前关闭时不产生 SIGPIPE（否则会杀掉整个进程）
    ::send(fd, resp.constData(), static_cast<size_t>(resp.size()), MSG_NOSIGNAL);
    closeClient(fd);
}

void WpsBridgeImpl::handlePayload(const QByteArray& body)
{
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isObject()) {
        LP_DEBUG("WPS", "桥：非 JSON 对象负载，忽略");
        return;
    }
    const QJsonObject o = doc.object();
    const QString ev = o.value(QStringLiteral("ev")).toString();

    // 命令回执：加载项已用官方 JSAPI 执行 next/prev/exit。它不携带页码语义，
    // 只用于确认"命令通道真的把动作执行掉了"（超时则上层回退旧通道）。
    if (ev == QLatin1String("ack")) {
        const quint64 seq =
            static_cast<quint64>(o.value(QStringLiteral("seq")).toVariant().toULongLong());
        const int ok = o.value(QStringLiteral("ok")).toInt(1);
        if (ok == 0) {
            // 加载项明确回报执行失败（放映窗口读不到/API 抛异常）：立刻回退，
            // 不要等 2s 超时 —— 现场表现就是按钮"点了没反应"。
            if (m_inflight.seq != 0 && m_inflight.seq == seq) {
                const QString failed = m_inflight.name;
                m_inflight = Command();
                LP_DEBUG("WPS", "加载项执行命令失败 %s（seq=%llu），回退旧通道",
                         failed.toUtf8().constData(),
                         static_cast<unsigned long long>(seq));
                emit commandTimedOut(failed);
            }
            return;
        }
        onCommandAck(seq);
        return;
    }

    BridgeEvent e;
    if (o.contains(QStringLiteral("page")))
        e.page = o.value(QStringLiteral("page")).toInt(-1);
    if (o.contains(QStringLiteral("total")))
        e.totalPages = o.value(QStringLiteral("total")).toInt(-1);
    if (o.contains(QStringLiteral("click")))
        e.clickIndex = o.value(QStringLiteral("click")).toInt(-1);
    if (o.contains(QStringLiteral("playing")))
        e.playing = o.value(QStringLiteral("playing")).toBool();
    // 放映态三态判定：只接受 1/0（数字或布尔）；缺失、越界或垃圾值一律归为 -1
    // "本条未携带结论"，由上层沿用最近一次明确判定 —— 不能被垃圾值当成 1，
    // 否则一条非法上报就能让编辑态误进入放映
    const QJsonValue sv = o.value(QStringLiteral("show"));
    if (sv.isDouble()) {
        // 必须精确等于 1/0：QJsonValue::toInt 会截断小数（1.5 → 1），
        // 非法值不能被当成"确认在放映"。
        const double d = sv.toDouble();
        e.showVerdict = (d == 1.0) ? 1 : ((d == 0.0) ? 0 : -1);
    } else if (sv.isBool()) {
        e.showVerdict = sv.toBool() ? 1 : 0;
    }

    if (ev == QLatin1String("heartbeat") || ev == QLatin1String("page"))
        e.type = BridgeEventType::Heartbeat;
    else if (ev == QLatin1String("begin"))
        e.type = BridgeEventType::SlideshowBegin;
    else if (ev == QLatin1String("end"))
        e.type = BridgeEventType::SlideshowEnd;
    else if (ev == QLatin1String("slideNext"))
        e.type = BridgeEventType::SlideNext;
    else if (ev == QLatin1String("buildNext"))
        e.type = BridgeEventType::BuildNext;
    else
        e.type = BridgeEventType::Unknown;

    LP_DEBUG("PAGE", "桥事件 %s（页码=%d 总页数=%d 放映=%d 步进=%d 放映判定=%d）",
             ev.toUtf8().constData(), e.page, e.totalPages, e.playing ? 1 : 0,
             e.clickIndex, e.showVerdict);
    emit eventReceived(e);
}

void WpsBridgeImpl::closeClient(int fd)
{
    Client* c = m_clients.take(fd);
    if (!c)
        return;
    if (c->notifier) {
        // 先断开并销毁 notifier：否则删除后残留事件会回调到已释放的 fd
        c->notifier->setEnabled(false);
        c->notifier->deleteLater();
    }
    ::close(fd);
    delete c;
}

void WpsBridgeImpl::closeAllClients()
{
    const QList<int> fds = m_clients.keys();
    for (int fd : fds)
        closeClient(fd);
}

// ---------------------------------------------------------------------------
// 周期维护
// ---------------------------------------------------------------------------

void WpsBridgeImpl::sweep()
{
    const qint64 now = nowMs();

    // 僵死连接回收：连上却不发完整请求（浏览器预连接/半开连接）不长期占用。
    // 命令长轮询连接是"故意不回包"的正常连接：挂起超时后回一条空命令再关闭，
    // 让加载项的 onload 立即续接（若静默关闭，onerror 里的重连要走 setTimeout，
    // 而后台页面定时器可能被 Chromium 节流到 1s —— 那一秒内的点击就会误走兜底）。
    const QList<int> fds = m_clients.keys();
    for (int fd : fds) {
        Client* c = m_clients.value(fd, nullptr);
        if (!c)
            continue;
        if (c->waitingCmd) {
            if (now - c->waitSinceMs >= kCmdWaitMs) {
                const QByteArray resp = httpReply("200 OK", QByteArrayLiteral("{}"));
                ::send(fd, resp.constData(), static_cast<size_t>(resp.size()),
                       MSG_NOSIGNAL);
                closeClient(fd);
            }
            continue;
        }
        if (now - c->bornMs >= kClientIdleMs)
            closeClient(fd);
    }

    // 排队超时：没有加载项来取命令（页面被卸载/JS 卡死）→ 只丢弃并留痕。
    // **绝不在此回退旧通道**：命令通道存在过，说明本环境有官方执行能力；
    // 此刻补发 D-Bus/XTEST 若落在换页动画中途，会让 WPS 永久卡死。
    // 清空队列同样重要：恢复后的加载项不得补发这次点击，造成连翻两页。
    while (!m_cmds.isEmpty()
           && now - m_cmds.head().queuedMs >= kCmdQueueTimeoutMs) {
        const QString lost = m_cmds.dequeue().name;
        LP_DEBUG("WPS", "命令排队超时 %s（>%lld ms，无加载项取走）：只丢弃，不补发旧通道",
                 lost.toUtf8().constData(),
                 static_cast<long long>(kCmdQueueTimeoutMs));
        emit commandTimedOut(lost);
    }

    // 命令回执超时：加载项拿到命令却迟迟不 ack（页面卸载/JS 卡死/回执丢失）。
    // 同样**只留痕、不补发**：命令很可能已经执行，补发一次键盘注入会把 WPS
    // 卡在换页动画中且不可恢复。点击没反应可以让用户重试，卡死则整场报废。
    if (m_inflight.seq != 0 && now - m_inflight.queuedMs >= kCmdAckTimeoutMs) {
        const QString lost = m_inflight.name;
        m_inflight = Command();
        // 连带丢弃尚未取走的命令：本次动作已不再补发，恢复后也不得补翻两页
        m_cmds.clear();
        LP_DEBUG("WPS", "命令回执超时 %s（>%lld ms）：只丢弃，不补发旧通道",
                 lost.toUtf8().constData(),
                 static_cast<long long>(kCmdAckTimeoutMs));
        emit commandTimedOut(lost);
    }

    if (m_online && now - m_lastMsgMs >= kOnlineMs)
        setOnline(false);

    // accept 曾因 fd 资源耗尽被暂停：每秒恢复一次监听通知。若资源仍未释放，
    // 下一次可读会再次 accept 失败并重新暂停（每秒一次，不会忙循环）。
    if (m_notifier && m_fd >= 0 && !m_notifier->isEnabled())
        m_notifier->setEnabled(true);
}

void WpsBridgeImpl::setOnline(bool on)
{
    if (m_online == on)
        return;
    m_online = on;
    // 注意：不在这里清 m_cmdEverSeen。命令通道"存在过"是永久事实，
    // 离线再上线也不改变"禁止回退键盘注入"的结论（见文件头兜底策略）。
    LP_DEBUG("WPS", "WPS 加载项桥%s", on ? "已连通（真实页码来源可用）"
                                          : "离线（加载项未加载或已退出放映）");
    emit onlineChanged(on);
}

} // namespace lp
