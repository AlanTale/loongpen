#pragma once
// ============================================================================
// CollabReceiver.h —— ClassIsland 课程批注协作：本机 Unix 域套接字接收器
//
// 职责：
//   - 监听本机 Unix 域套接字（路径解析与 ClassIsland 插件端一致）；
//   - 按行分隔读取 UTF-8 JSON，校验消息（见 CollabProtocol.h）；
//   - 缓存最近一次有效快照与待用预设（nextProfile: null → 清空预设）；
//   - 非法消息丢弃并记调试日志，绝不影响当前放映、UI 与已有缓存；
//   - 只负责"收与缓存"，不触碰任何 UI / 侧边栏 / 笔参数 / 笔迹
//     （应用时机由 AppController 在进入放映时统一决定）。
//
// 路径解析顺序（与插件端一致）：
//   1. 环境变量 LOONGPEN_CLASSISLAND_SOCKET 非空 → 原样；
//   2. $XDG_RUNTIME_DIR 非空 → <XDG_RUNTIME_DIR>/loongpen/classisland.sock；
//   3. 否则 ($XDG_CACHE_HOME 非空 ? $XDG_CACHE_HOME : $HOME/.cache)
//      + /loongpen/classisland.sock。
// ============================================================================

#include "collab/CollabProtocol.h"

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QString>

#include <optional>

class QLocalServer;
class QLocalSocket;

namespace lp {

class CollabReceiver : public QObject {
    Q_OBJECT
public:
    explicit CollabReceiver(QObject* parent = nullptr);
    ~CollabReceiver() override;

    // 启动监听；失败（路径不可写/已有存活实例/监听失败）返回 false 并记日志，
    // 不影响主功能。重复调用幂等。
    bool start();
    void stop();
    bool isListening() const;
    QString socketPath() const;

    // 缓存中是否有非空 nextProfile（null / 未收到 → false）
    bool hasPendingPreset() const;
    CollabPreset pendingPreset() const;      // 仅 hasPendingPreset()==true 时有意义
    CollabSnapshot lastSnapshot() const;     // 最近一次有效快照（诊断/测试）

    // 解析监听路径（与 ClassIsland 插件端同一规则）
    static QString resolveSocketPath();

signals:
    void snapshotReceived(const lp::CollabSnapshot& snapshot);

private slots:
    void onNewConnection();
    void onClientReadyRead();
    void onClientDisconnected();

private:
    void handleLine(const QByteArray& line);
    void dropClient(QLocalSocket* sock, const QString& why);

    QLocalServer* m_server = nullptr;
    QString m_socketPath;
    QHash<QLocalSocket*, QByteArray> m_buffers;   // 每连接的行缓冲
    CollabSnapshot m_lastSnapshot;
    std::optional<CollabPreset> m_pendingPreset;
    bool m_listening = false;
};

} // namespace lp
