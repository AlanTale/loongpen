// ============================================================================
// UpdateChecker.cpp —— 多源清单拉取与回退
// ============================================================================

#include "update/UpdateChecker.h"

#include "common/DebugLog.h"

#include <QDateTime>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace lp {

namespace {
constexpr int kTimeoutMs = 5000;          // 单次请求超时
constexpr int kMaxAttempts = 2;           // 每个源最多 1 次重试
constexpr int kSkipAfterFailures = 3;     // 连续失败 3 次后进入冷却
constexpr qint64 kFailureCooldownMs = 6LL * 60 * 60 * 1000;   // 冷却 6 小时后再试
constexpr qint64 kMaxManifestBytes = 256 * 1024;

// 日志只记录 scheme://host/path，去掉查询串与令牌（docs 第 12 节）
QString safeSourceForLog(const QString& source)
{
    const QUrl url(source);
    if (!url.isValid())
        return QStringLiteral("<invalid>");
    return url.scheme() + QStringLiteral("://") + url.host() + url.path();
}

// Qt 的网络错误文本会内嵌完整 URL；把查询串裁掉，避免令牌进日志/UI。
// 注意：一个错误串里可能有多个 URL，遇到不带查询串的 URL 不能直接退出循环。
QString redactUrlQueries(QString text)
{
    int searchFrom = 0;
    while (searchFrom < text.size()) {
        const int scheme = text.indexOf(QStringLiteral("://"), searchFrom);
        if (scheme < 0)
            break;
        int tokenEnd = scheme + 3;
        while (tokenEnd < text.size() && !text.at(tokenEnd).isSpace())
            ++tokenEnd;
        const int query = text.indexOf(QLatin1Char('?'), scheme);
        if (query >= 0 && query < tokenEnd) {
            text.remove(query, tokenEnd - query);
            searchFrom = query;   // 继续处理后续 URL
        } else {
            searchFrom = scheme + 3;
        }
    }
    return text;
}
} // namespace

UpdateChecker::UpdateChecker(QObject* parent)
    : QObject(parent)
{
    m_nam = new QNetworkAccessManager(this);
    m_timeout = new QTimer(this);
    m_timeout->setSingleShot(true);
    m_timeout->setInterval(kTimeoutMs);
    connect(m_timeout, &QTimer::timeout, this, [this]() {
        if (m_reply) {
            m_reply->abort();   // finished 会带 OperationCanceledError 回来
        }
    });

    // 单源重试必须用成员定时器：abort()/新检查会 stop()，避免旧定时器
    // 在新一轮检查中额外发一次请求、覆盖 m_reply。
    m_retry = new QTimer(this);
    m_retry->setSingleShot(true);
    connect(m_retry, &QTimer::timeout, this, [this]() {
        if (m_running && !m_reply)
            attemptSource();
    });
}

void UpdateChecker::check(const QStringList& sources, const QString& channel,
                          const QString& currentVersion)
{
    abort();
    m_queue = sources;
    m_channel = channel;
    m_currentVersion = currentVersion;
    m_running = true;
    m_attempts = 0;
    m_currentSource.clear();
    startNextSource();
}

void UpdateChecker::abort()
{
    if (m_timeout)
        m_timeout->stop();
    if (m_retry)
        m_retry->stop();
    if (m_reply) {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        reply->abort();
        reply->deleteLater();
    }
    m_running = false;
    m_queue.clear();
    m_body.clear();
    m_bodyTooLarge = false;
}

void UpdateChecker::resetFailureHistory()
{
    m_consecutiveFailures.clear();
    m_lastFailureMs.clear();
}

void UpdateChecker::startNextSource()
{
    while (!m_queue.isEmpty()) {
        const QString source = m_queue.takeFirst();
        const int failures = m_consecutiveFailures.value(source);
        const qint64 lastFailure = m_lastFailureMs.value(source, 0);
        const bool coolingDown =
            failures >= kSkipAfterFailures && lastFailure > 0
            && QDateTime::currentMSecsSinceEpoch() - lastFailure < kFailureCooldownMs;
        if (coolingDown) {
            LP_DEBUG("UPDATE", "event=check source=%s result=skipped(冷却中)",
                     safeSourceForLog(source).toUtf8().constData());
            continue;
        }
        if (failures >= kSkipAfterFailures) {
            // 冷却结束：清空计数，重新给该源一次机会（不能永久禁用）
            m_consecutiveFailures[source] = 0;
            m_lastFailureMs.remove(source);
        }
        m_currentSource = source;
        m_attempts = 0;
        attemptSource();
        return;
    }
    finishWithFailure(QStringLiteral("所有更新源均不可用"));
}

void UpdateChecker::attemptSource()
{
    if (m_currentSource.isEmpty()) {
        finishWithFailure(QStringLiteral("更新源为空"));
        return;
    }
    const QUrl url(m_currentSource);
    if (!url.isValid()
        || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0) {
        // 清单地址只允许 https；配置错误按失败处理并换下一个源
        m_consecutiveFailures[m_currentSource] += 1;
        LP_DEBUG("UPDATE", "event=check source=%s result=invalid-scheme",
                 safeSourceForLog(m_currentSource).toUtf8().constData());
        startNextSource();
        return;
    }

    ++m_attempts;
    m_body.clear();
    m_bodyTooLarge = false;
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("loongpen-updater/1.0"));
    request.setRawHeader("Accept", "application/json");

    m_reply = m_nam->get(request);
    QNetworkReply* reply = m_reply;
    // 增量读取并在超限时立即 abort：不能先 readAll 再检查大小，
    // 否则恶意/异常源返回超大响应会直接把常驻进程内存撑爆。
    connect(reply, &QNetworkReply::readyRead, this, [this, reply]() {
        if (reply != m_reply)
            return;
        m_body.append(reply->readAll());
        if (m_body.size() > kMaxManifestBytes) {
            m_bodyTooLarge = true;
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::metaDataChanged, this, [this, reply]() {
        if (reply != m_reply)
            return;
        const qint64 length =
            reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
        if (length > kMaxManifestBytes) {
            m_bodyTooLarge = true;
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this,
            [this, reply]() { handleFinished(reply); });
    m_timeout->start();
}

void UpdateChecker::handleFinished(QNetworkReply* reply)
{
    if (!reply)
        return;
    if (reply != m_reply) {
        // 已被 abort/新请求替换
        reply->deleteLater();
        return;
    }
    m_timeout->stop();
    m_reply = nullptr;

    const QNetworkReply::NetworkError error = reply->error();
    const QString errorText = reply->errorString();
    const int status =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QUrl finalUrl = reply->url();
    if (error == QNetworkReply::NoError) {
        m_body.append(reply->readAll());
        if (m_body.size() > kMaxManifestBytes)
            m_bodyTooLarge = true;
    }
    reply->deleteLater();

    // 体积超限时可能在 readyRead/metaDataChanged 主动 abort；先于网络错误判断，
    // 否则会被误报成 OperationCanceled。
    if (m_bodyTooLarge) {
        m_bodyTooLarge = false;
        m_body.clear();
        failAttempt(QStringLiteral("清单体积异常"));
        return;
    }
    if (error != QNetworkReply::NoError) {
        failAttempt(QStringLiteral("网络错误：%1").arg(redactUrlQueries(errorText)));
        return;
    }
    if (finalUrl.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0) {
        failAttempt(QStringLiteral("更新源被降级到非 HTTPS"));
        return;
    }
    if (status != 200) {
        failAttempt(QStringLiteral("HTTP %1").arg(status));
        return;
    }

    UpdateManifest manifest;
    QString parseError;
    if (!parseUpdateManifest(m_body, &manifest, &parseError)) {
        failAttempt(QStringLiteral("清单非法：%1").arg(parseError));
        return;
    }
    if (manifest.channel != m_channel) {
        // 通道不匹配：跳过该清单，继续下一个源
        LP_DEBUG("UPDATE", "event=check source=%s result=channel-mismatch(%s)",
                 safeSourceForLog(m_currentSource).toUtf8().constData(),
                 manifest.channel.toUtf8().constData());
        startNextSource();
        return;
    }

    m_consecutiveFailures[m_currentSource] = 0;
    m_lastFailureMs.remove(m_currentSource);
    m_running = false;
    m_queue.clear();
    m_body.clear();
    LP_DEBUG("UPDATE", "event=check source=%s result=ok version=%s",
             safeSourceForLog(m_currentSource).toUtf8().constData(),
             manifest.version.toUtf8().constData());

    if (compareVersions(manifest.version, m_currentVersion) <= 0) {
        emit upToDate(m_currentSource, manifest.version);
        return;
    }
    emit updateFound(manifest, m_currentSource);
}

void UpdateChecker::failAttempt(const QString& reason)
{
    ++m_consecutiveFailures[m_currentSource];
    m_lastFailureMs[m_currentSource] = QDateTime::currentMSecsSinceEpoch();
    LP_DEBUG("UPDATE", "event=check source=%s attempt=%d result=fail(%s)",
             safeSourceForLog(m_currentSource).toUtf8().constData(), m_attempts,
             reason.toUtf8().constData());

    if (m_attempts < kMaxAttempts) {
        // 同一源再试一次（短暂延迟，避免源站瞬时抖动）。
        // 使用成员定时器，abort()/新检查会停止它，避免旧任务叠加。
        m_retry->start(300);
        return;
    }
    startNextSource();
}

void UpdateChecker::finishWithFailure(const QString& reason)
{
    m_running = false;
    LP_DEBUG("UPDATE", "event=check result=all-failed(%s)", reason.toUtf8().constData());
    emit failed(reason);
}

} // namespace lp
