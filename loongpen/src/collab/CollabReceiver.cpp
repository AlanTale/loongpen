// ============================================================================
// CollabReceiver.cpp —— ClassIsland 课程批注协作：本机 Unix 域套接字接收器实现
// ============================================================================

#include "collab/CollabReceiver.h"
#include "common/DebugLog.h"

#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>

#include <cerrno>
#include <cstring>
#include <sys/stat.h>

namespace lp {

namespace {
constexpr int kProbeConnectMs = 500;   // 启动时探测已有 socket 是否存活

// 在 base 下拼接相对套接字路径：统一消除双斜杠/尾斜杠，确保与插件侧
// Path.Combine 解析结果逐字符一致（如 XDG_RUNTIME_DIR 带尾斜杠时）。
QString socketPathUnder(const QString& base)
{
    return QDir(base).filePath(QStringLiteral("loongpen/classisland.sock"));
}
} // namespace

CollabReceiver::CollabReceiver(QObject* parent)
    : QObject(parent)
{
}

CollabReceiver::~CollabReceiver()
{
    stop();
}

QString CollabReceiver::resolveSocketPath()
{
    // 1) 环境变量覆盖（测试/现场）：原样使用
    const QByteArray env = qgetenv("LOONGPEN_CLASSISLAND_SOCKET");
    if (!env.isEmpty())
        return QString::fromLocal8Bit(env);

    // 2) $XDG_RUNTIME_DIR/loongpen/classisland.sock
    const QByteArray runtime = qgetenv("XDG_RUNTIME_DIR");
    if (!runtime.isEmpty())
        return socketPathUnder(QString::fromLocal8Bit(runtime));

    // 3) ($XDG_CACHE_HOME ?: ($HOME ?: $USERPROFILE ?: 家目录)/.cache, 无家目录时回退临时目录)
    //    /loongpen/classisland.sock —— 与插件侧 CollabSocketPath 规则保持逐项一致
    QByteArray base = qgetenv("XDG_CACHE_HOME");
    if (base.isEmpty()) {
        QByteArray home = qgetenv("HOME");
        if (home.isEmpty())
            home = qgetenv("USERPROFILE");
        const QString homeStr =
            home.isEmpty() ? QDir::homePath() : QString::fromLocal8Bit(home);
        if (homeStr.isEmpty()) {
            base = QDir::tempPath().toLocal8Bit();
        } else {
            base = (homeStr + QStringLiteral("/.cache")).toLocal8Bit();
        }
    }
    return socketPathUnder(QString::fromLocal8Bit(base));
}

bool CollabReceiver::start()
{
    if (m_listening && m_server)
        return true;

    const QString path = resolveSocketPath();
    if (path.isEmpty()) {
        LP_DEBUG("COLLAB", "接收器启动失败：套接字路径为空");
        return false;
    }

    // 创建父目录（Qt 默认权限；失败只记录并继续尝试 listen）
    const QString parentDir = QFileInfo(path).absolutePath();
    if (!parentDir.isEmpty() && !QDir().mkpath(parentDir)) {
        LP_DEBUG("COLLAB", "接收器启动失败：无法创建目录 %s",
                 parentDir.toUtf8().constData());
        return false;
    }

    // 清理同用户失效 socket：仅允许清理“确实为 Unix 套接字”的陈旧路径，
    // 若路径是普通文件/目录/符号链接则拒绝删除，避免误删用户数据。
    struct stat st {};
    const QByteArray nativePath = QFile::encodeName(path);
    if (::lstat(nativePath.constData(), &st) == 0) {
        if (!S_ISSOCK(st.st_mode)) {
            LP_DEBUG("COLLAB", "接收器启动失败：路径已存在且不是 Unix 套接字，拒绝删除：%s",
                     path.toUtf8().constData());
            return false;
        }
        // 若已有存活实例在监听，则不抢占、不删除
        QLocalSocket probe;
        probe.connectToServer(path);
        if (probe.waitForConnected(kProbeConnectMs)) {
            probe.disconnectFromServer();
            LP_DEBUG("COLLAB", "接收器未启动：socket %s 已有存活实例监听（不抢占）",
                     path.toUtf8().constData());
            return false;
        }
        if (!QFile::remove(path)) {
            LP_DEBUG("COLLAB", "接收器启动失败：无法清理失效 socket %s",
                     path.toUtf8().constData());
            return false;
        }
        LP_DEBUG("COLLAB", "已清理失效 socket：%s", path.toUtf8().constData());
    } else if (errno != ENOENT) {
        LP_DEBUG("COLLAB", "接收器启动失败：无法检查套接字路径 %s（%s）",
                 path.toUtf8().constData(),
                 QString::fromLocal8Bit(::strerror(errno)).toUtf8().constData());
        return false;
    }

    m_server = new QLocalServer(this);
    // 仅当前用户可访问（Unix 下由 Qt 对套接字设 UserAccessOption）
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    connect(m_server, &QLocalServer::newConnection,
            this, &CollabReceiver::onNewConnection);

    if (!m_server->listen(path)) {
        LP_DEBUG("COLLAB", "接收器监听失败：%s（%s）",
                 path.toUtf8().constData(),
                 m_server->errorString().toUtf8().constData());
        m_server->deleteLater();
        m_server = nullptr;
        return false;
    }

    // socket 权限收紧为 0600（仅属主可读写）
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);

    m_socketPath = path;
    m_listening = true;
    LP_DEBUG("COLLAB", "课程预设接收器已监听：%s", path.toUtf8().constData());
    return true;
}

void CollabReceiver::stop()
{
    const QList<QLocalSocket*> clients = m_buffers.keys();
    for (QLocalSocket* s : clients) {
        if (!s)
            continue;
        s->disconnect(this);
        s->abort();
        s->deleteLater();
    }
    m_buffers.clear();

    if (m_server) {
        m_server->disconnect(this);
        m_server->close();
        m_server->deleteLater();
        m_server = nullptr;
    }

    // 只在仍属本实例监听时删除 socket 文件，避免误删其他实例的套接字
    if (m_listening && !m_socketPath.isEmpty())
        QFile::remove(m_socketPath);
    m_listening = false;
}

bool CollabReceiver::isListening() const
{
    return m_listening && m_server != nullptr;
}

QString CollabReceiver::socketPath() const
{
    return m_socketPath.isEmpty() ? resolveSocketPath() : m_socketPath;
}

bool CollabReceiver::hasPendingPreset() const
{
    return m_pendingPreset.has_value();
}

CollabPreset CollabReceiver::pendingPreset() const
{
    return m_pendingPreset.value_or(CollabPreset{});
}

CollabSnapshot CollabReceiver::lastSnapshot() const
{
    return m_lastSnapshot;
}

// ---------------------------------------------------------------------------
// 连接与行缓冲
// ---------------------------------------------------------------------------

void CollabReceiver::onNewConnection()
{
    if (!m_server)
        return;
    while (m_server->hasPendingConnections()) {
        QLocalSocket* s = m_server->nextPendingConnection();
        if (!s)
            break;
        m_buffers.insert(s, QByteArray());
        connect(s, &QLocalSocket::readyRead,
                this, &CollabReceiver::onClientReadyRead);
        connect(s, &QLocalSocket::disconnected,
                this, &CollabReceiver::onClientDisconnected);
    }
}

void CollabReceiver::onClientReadyRead()
{
    auto* s = qobject_cast<QLocalSocket*>(sender());
    if (!s || !m_buffers.contains(s))
        return;

    m_buffers[s].append(s->readAll());

    for (;;) {
        if (!m_buffers.contains(s))
            return;
        QByteArray& buf = m_buffers[s];
        const int nl = buf.indexOf('\n');
        if (nl < 0)
            break;
        QByteArray line = buf.left(nl);
        buf.remove(0, nl + 1);
        if (line.endsWith('\r'))
            line.chop(1);                    // 兼容 CRLF
        if (line.isEmpty())
            continue;                        // 空行忽略
        if (line.size() > kMaxCollabLineBytes) {
            dropClient(s, QStringLiteral("单条消息超过 %1 字节上限，断开连接")
                              .arg(kMaxCollabLineBytes));
            return;
        }
        handleLine(line);
    }

    // 无换行的残留缓冲超限：该连接后续必然超长，直接丢弃并断开
    if (m_buffers.contains(s) && m_buffers[s].size() > kMaxCollabLineBytes) {
        dropClient(s, QStringLiteral("行缓冲超过 %1 字节上限（缺少换行），断开连接")
                          .arg(kMaxCollabLineBytes));
    }
}

void CollabReceiver::onClientDisconnected()
{
    auto* s = qobject_cast<QLocalSocket*>(sender());
    if (!s)
        return;
    m_buffers.remove(s);
    s->deleteLater();
}

void CollabReceiver::dropClient(QLocalSocket* sock, const QString& why)
{
    if (!sock)
        return;
    // LP_DEBUG 在剥离调试日志的构建中为空语句，显式引用避免“未使用参数”告警
    (void)why;
    LP_DEBUG("COLLAB", "%s", why.toUtf8().constData());
    m_buffers.remove(sock);
    sock->disconnect(this);
    sock->abort();
    sock->deleteLater();
}

void CollabReceiver::handleLine(const QByteArray& line)
{
    CollabSnapshot snapshot;
    QString reason;
    if (!parseCollabLine(line, snapshot, &reason)) {
        // 非法消息：整条丢弃，不改动缓存与当前放映
        LP_DEBUG("COLLAB", "丢弃非法消息：%s", reason.toUtf8().constData());
        return;
    }

    m_lastSnapshot = snapshot;
    if (snapshot.hasNextProfile)
        m_pendingPreset = snapshot.nextProfile;
    else
        m_pendingPreset.reset();     // nextProfile: null → 清空待用预设

    const QString nextSummary =
        snapshot.hasNextProfile ? collabPresetSummary(snapshot.nextProfile)
                                : QStringLiteral("无（null）");
    LP_DEBUG("COLLAB", "收到快照 rev=%lld state=%s course=%s key=%s next=%s",
             static_cast<long long>(snapshot.revision),
             snapshot.state.toUtf8().constData(),
             snapshot.courseName.toUtf8().constData(),
             snapshot.courseKey.toUtf8().constData(),
             nextSummary.toUtf8().constData());

    emit snapshotReceived(snapshot);
}

} // namespace lp
