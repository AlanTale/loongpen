// ============================================================================
// UpdateDownloader.cpp —— 下载、续传与哈希校验
// ============================================================================

#include "update/UpdateDownloader.h"

#include "common/DebugLog.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace lp {

namespace {
constexpr qint64 kMiB = 1024 * 1024;
constexpr qint64 kDefaultLimit = 200 * kMiB;   // 清单未给 size 时的固定上限

// Qt 错误文本可能内嵌完整 URL：去掉查询串，避免令牌出现在界面/日志。
// 一个错误串里可能有多个 URL，遇到不带查询串的 URL 不能直接退出循环。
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

UpdateDownloader::UpdateDownloader(QObject* parent)
    : QObject(parent)
{
    m_nam = new QNetworkAccessManager(this);

    // 停滞超时：60s 内没有任何新数据就中止本次传输（保留 .part 供下次续传），
    // 避免弱网/黑洞连接让状态机永远停在 Downloading。
    m_stall = new QTimer(this);
    m_stall->setSingleShot(true);
    m_stall->setInterval(60 * 1000);
    connect(m_stall, &QTimer::timeout, this, [this]() {
        if (!m_reply)
            return;
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
        if (m_file) {
            m_file->close();
            delete m_file;
            m_file = nullptr;
        }
        emit failed(QStringLiteral("下载超时，请检查网络"));
    });
}

bool UpdateDownloader::start(const UpdateAsset& asset, const QString& destDir)
{
    abort();
    m_aborted = false;
    m_rangeRetried = false;
    m_asset = asset;
    m_received = 0;
    m_total = -1;
    m_hash.reset();

    const QUrl url(asset.url);
    if (!url.isValid()
        || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0) {
        emit failed(QStringLiteral("下载地址必须是 HTTPS"));
        return false;
    }

    const QString name = QFileInfo(asset.file).fileName();
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral("..")) {
        emit failed(QStringLiteral("安装包文件名非法"));
        return false;
    }
    if (!QDir().mkpath(destDir)) {
        emit failed(QStringLiteral("无法创建更新缓存目录"));
        return false;
    }

    m_target = destDir + QLatin1Char('/') + name;
    m_part = m_target + QStringLiteral(".part");
    m_limit = asset.size > 0 ? asset.size + kMiB : kDefaultLimit;
    m_total = asset.size > 0 ? asset.size : -1;

    // 已有成品且哈希一致：直接复用，避免每次检查都重下 11MB
    if (QFile::exists(m_target)) {
        QString sha;
        if (hashFile(m_target, &sha) && sha.compare(asset.sha256, Qt::CaseInsensitive) == 0) {
            LP_DEBUG("UPDATE", "event=download result=reuse file=%s",
                     name.toUtf8().constData());
            emit progress(asset.size > 0 ? asset.size : 0,
                          asset.size > 0 ? asset.size : 0);
            const QString path = m_target;
            QTimer::singleShot(0, this, [this, path]() { emit finished(path); });
            return true;
        }
        QFile::remove(m_target);   // 旧成品不可信，重新下载
    }

    bool resuming = false;
    if (QFile::exists(m_part)) {
        const qint64 existing = QFileInfo(m_part).size();
        if (existing > 0 && existing <= m_limit) {
            // 续传：先把已有分片喂进哈希，最终哈希必须覆盖"旧分片 + 新数据"
            QFile probe(m_part);
            if (probe.open(QIODevice::ReadOnly)) {
                bool ok = true;
                while (!probe.atEnd()) {
                    const QByteArray chunk = probe.read(1024 * 1024);
                    if (chunk.isEmpty())
                        break;
                    m_hash.addData(chunk);
                }
                probe.close();
                if (ok) {
                    m_received = existing;
                    resuming = true;
                }
            }
            if (!resuming)
                QFile::remove(m_part);
        } else {
            QFile::remove(m_part);
        }
    }

    m_file = new QFile(m_part, this);
    const QIODevice::OpenMode mode = resuming ? (QIODevice::WriteOnly | QIODevice::Append)
                                              : (QIODevice::WriteOnly | QIODevice::Truncate);
    if (!m_file->open(mode)) {
        delete m_file;
        m_file = nullptr;
        emit failed(QStringLiteral("无法写入更新缓存目录"));
        return false;
    }
    if (!resuming) {
        m_received = 0;
        m_hash.reset();
    }

    LP_DEBUG("UPDATE", "event=download start file=%s resume=%d offset=%lld",
             name.toUtf8().constData(), resuming ? 1 : 0,
             static_cast<long long>(m_received));
    startRequest(resuming);
    return true;
}

void UpdateDownloader::startRequest(bool withRange)
{
    QNetworkRequest request(QUrl(m_asset.url));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("loongpen-updater/1.0"));
    m_requestedRange = withRange && m_received > 0;
    if (m_requestedRange)
        request.setRawHeader("Range",
                             QStringLiteral("bytes=%1-").arg(m_received).toUtf8());

    m_reply = m_nam->get(request);
    connect(m_reply, &QNetworkReply::readyRead, this,
            &UpdateDownloader::handleReadyRead);
    connect(m_reply, &QNetworkReply::finished, this,
            &UpdateDownloader::handleFinished);
    if (m_stall)
        m_stall->start();
    emit progress(m_received, m_total);
}

void UpdateDownloader::handleReadyRead()
{
    if (!m_reply || !m_file)
        return;
    if (m_stall)
        m_stall->start();   // 有数据就重置停滞计时

    // 服务器忽略 Range：返回 200 的整包。已写入的旧分片必须丢弃重来，
    // 否则会得到"旧内容 + 整包"的损坏文件。
    const int status =
        m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (m_requestedRange && status == 200 && !m_rangeRetried) {
        m_rangeRetried = true;
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
        m_file->close();
        delete m_file;
        m_file = nullptr;
        QFile::remove(m_part);
        m_received = 0;
        m_hash.reset();
        m_file = new QFile(m_part, this);
        if (!m_file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            delete m_file;
            m_file = nullptr;
            emit failed(QStringLiteral("无法写入更新缓存目录"));
            return;
        }
        startRequest(false);
        return;
    }

    const QByteArray chunk = m_reply->readAll();
    if (chunk.isEmpty())
        return;

    if (m_received + chunk.size() > m_limit) {
        // 超过大小上限：立即中止，删除分片（防磁盘占满）
        m_aborted = true;
        m_reply->abort();
        failAndCleanup(QStringLiteral("安装包超过大小上限"));
        return;
    }
    if (m_file->write(chunk) != chunk.size()) {
        m_aborted = true;
        m_reply->abort();
        failAndCleanup(QStringLiteral("写入更新缓存失败"));
        return;
    }
    m_hash.addData(chunk);
    m_received += chunk.size();
    emit progress(m_received, m_total);
}

void UpdateDownloader::handleFinished()
{
    if (m_stall)
        m_stall->stop();
    if (!m_reply)
        return;
    QNetworkReply* reply = m_reply;
    m_reply = nullptr;

    const QNetworkReply::NetworkError error = reply->error();
    const QString errorText = reply->errorString();
    const int status =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QUrl finalUrl = reply->url();
    // finished 时缓冲区可能仍有未触发的尾部数据：必须在此排空，
    // 否则文件末尾会丢失（readyRead 不保证覆盖全部字节）
    const QByteArray tail = (error == QNetworkReply::NoError) ? reply->readAll()
                                                              : QByteArray();
    reply->deleteLater();

    if (m_aborted) {
        // 主动中止（超限/外部取消）：清理已在调用方完成
        if (m_file) {
            m_file->close();
            delete m_file;
            m_file = nullptr;
        }
        return;
    }
    // 断点续传的 Range 与源站不一致（416）：丢弃分片，从头重下一次
    if (status == 416 && m_requestedRange && !m_rangeRetried) {
        m_rangeRetried = true;
        if (m_file) {
            m_file->close();
            delete m_file;
            m_file = nullptr;
        }
        QFile::remove(m_part);
        m_received = 0;
        m_hash.reset();
        m_file = new QFile(m_part, this);
        if (!m_file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            delete m_file;
            m_file = nullptr;
            emit failed(QStringLiteral("无法写入更新缓存目录"));
            return;
        }
        startRequest(false);
        return;
    }
    if (error != QNetworkReply::NoError) {
        if (m_file) {
            m_file->close();
            delete m_file;
            m_file = nullptr;
        }
        // 保留 .part 供下次续传
        emit failed(QStringLiteral("下载失败：%1").arg(redactUrlQueries(errorText)));
        return;
    }
    if (finalUrl.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0) {
        failAndCleanup(QStringLiteral("下载被重定向到非 HTTPS"));
        return;
    }
    if (status != 200 && status != 206) {
        if (m_file) {
            m_file->close();
            delete m_file;
            m_file = nullptr;
        }
        emit failed(QStringLiteral("下载失败：HTTP %1").arg(status));
        return;
    }

    // 写入 finished 时残留的尾部字节（readyRead 未覆盖的部分）
    if (!tail.isEmpty()) {
        if (m_received + tail.size() > m_limit) {
            failAndCleanup(QStringLiteral("安装包超过大小上限"));
            return;
        }
        if (!m_file || m_file->write(tail) != tail.size()) {
            failAndCleanup(QStringLiteral("写入更新缓存失败"));
            return;
        }
        m_hash.addData(tail);
        m_received += tail.size();
    }

    if (m_file) {
        m_file->close();
        delete m_file;
        m_file = nullptr;
    }

    if (m_total > 0 && m_received != m_total) {
        // 大小不符：分片可能被截断，删除后由下次检查重下
        cleanupFiles();
        emit failed(QStringLiteral("安装包大小不符（期望 %1，实际 %2）")
                        .arg(m_total).arg(m_received));
        return;
    }

    const QString actual = QString::fromLatin1(m_hash.result().toHex());
    if (actual.compare(m_asset.sha256, Qt::CaseInsensitive) != 0) {
        cleanupFiles();
        LP_DEBUG("UPDATE", "event=verify result=mismatch expect=%s actual=%s",
                 m_asset.sha256.left(8).toUtf8().constData(),
                 actual.left(8).toUtf8().constData());
        emit failed(QStringLiteral("安装包校验失败（期望 %1…，实际 %2…）")
                        .arg(m_asset.sha256.left(8), actual.left(8)));
        return;
    }

    QFile::remove(m_target);
    if (!QFile::rename(m_part, m_target)) {
        cleanupFiles();
        emit failed(QStringLiteral("保存安装包失败"));
        return;
    }
    LP_DEBUG("UPDATE", "event=verify result=ok file=%s size=%lld",
             QFileInfo(m_target).fileName().toUtf8().constData(),
             static_cast<long long>(m_received));
    emit finished(m_target);
}

void UpdateDownloader::abort()
{
    if (m_stall)
        m_stall->stop();
    m_aborted = true;
    if (m_reply) {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (m_file) {
        m_file->close();
        delete m_file;
        m_file = nullptr;
    }
}

void UpdateDownloader::cleanupFiles()
{
    if (m_stall)
        m_stall->stop();
    if (m_file) {
        m_file->close();
        delete m_file;
        m_file = nullptr;
    }
    QFile::remove(m_part);
    QFile::remove(m_target);
}

void UpdateDownloader::failAndCleanup(const QString& reason)
{
    cleanupFiles();
    emit failed(reason);
}

bool UpdateDownloader::hashFile(const QString& path, QString* sha256Out)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file))
        return false;
    if (sha256Out)
        *sha256Out = QString::fromLatin1(hash.result().toHex());
    return true;
}

} // namespace lp
