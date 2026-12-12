#pragma once
// ============================================================================
// UpdateChecker.h —— 多源拉取 version.json（按顺序回退）
//
// 每个源超时 5s、失败重试 1 次；同一源本进程内连续失败 3 次后本轮跳过，
// 避免每次先等内网超时。任一源拿到合法且比当前新的清单即停止。
// 清单 URL 只允许 https；重定向由 Qt 的 NoLessSafeRedirectPolicy 约束
//（拒绝 https → http 降级）。
// ============================================================================

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QStringList>

#include "update/UpdateManifest.h"

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

namespace lp {

class UpdateChecker : public QObject {
    Q_OBJECT
public:
    explicit UpdateChecker(QObject* parent = nullptr);

    void check(const QStringList& sources, const QString& channel,
               const QString& currentVersion);
    void abort();
    // 清空本进程内的源失败冷却记录（关于页「重置」用，回到首次运行的尝试顺序）
    void resetFailureHistory();
    bool running() const { return m_running; }

signals:
    void updateFound(const lp::UpdateManifest& manifest, const QString& source);
    void upToDate(const QString& source, const QString& version);
    void failed(const QString& error);

private:
    void startNextSource();
    void attemptSource();
    void handleFinished(QNetworkReply* reply);
    void failAttempt(const QString& reason);
    void finishWithFailure(const QString& reason);

    QNetworkAccessManager* m_nam = nullptr;
    QTimer* m_timeout = nullptr;
    QTimer* m_retry = nullptr;          // 单源重试定时器：abort/新检查时必须停止
    QNetworkReply* m_reply = nullptr;
    QByteArray m_body;                  // 增量累积，超过体积上限立即中止
    bool m_bodyTooLarge = false;
    QStringList m_queue;
    QString m_channel;
    QString m_currentVersion;
    QString m_currentSource;
    int m_attempts = 0;
    bool m_running = false;
    QHash<QString, int> m_consecutiveFailures;
    QHash<QString, qint64> m_lastFailureMs;   // 连续失败计数需要冷却，不能永久跳过
};

} // namespace lp
