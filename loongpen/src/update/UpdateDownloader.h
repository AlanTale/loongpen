#pragma once
// ============================================================================
// UpdateDownloader.h —— 安装包下载、断点续传、SHA-256 流式校验
//
// 规则（docs/auto-update.md 第 8 节）：
//   先写 .part，校验通过后原子改名；支持 Range 续传；未知大小固定 200MB
//   上限（清单给了 size 则 size+1MB）；只允许 https；同一时刻只有一个任务。
// ============================================================================

#include <QCryptographicHash>
#include <QObject>

#include "update/UpdateManifest.h"

class QFile;
class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

namespace lp {

class UpdateDownloader : public QObject {
    Q_OBJECT
public:
    explicit UpdateDownloader(QObject* parent = nullptr);

    // destDir 不存在会被创建；成功路径 = destDir/<asset.file>
    bool start(const UpdateAsset& asset, const QString& destDir);
    void abort();
    bool running() const { return m_reply != nullptr; }

signals:
    void progress(qint64 received, qint64 total);
    void finished(const QString& path);
    void failed(const QString& reason);

private:
    void handleReadyRead();
    void handleFinished();
    void cleanupFiles();
    void failAndCleanup(const QString& reason);
    void startRequest(bool withRange);
    bool hashFile(const QString& path, QString* sha256Out);

    QNetworkAccessManager* m_nam = nullptr;
    QNetworkReply* m_reply = nullptr;
    QFile* m_file = nullptr;
    QTimer* m_stall = nullptr;   // 数据停滞超时：防止连接挂死永久停在 Downloading
    QCryptographicHash m_hash{ QCryptographicHash::Sha256 };

    UpdateAsset m_asset;
    QString m_target;
    QString m_part;
    qint64 m_received = 0;
    qint64 m_total = -1;
    qint64 m_limit = 0;
    bool m_aborted = false;
    bool m_requestedRange = false;
    bool m_rangeRetried = false;
};

} // namespace lp
