#pragma once
// ============================================================================
// UpdateManifest.h —— 自动更新发布清单（version.json）解析与版本比较
//
// 全部为纯函数，不依赖网络/文件系统，便于单元测试（.trae/test/lp-update-unit.sh）。
// 协议见 loongpen/docs/auto-update.md 第 5 节。
// ============================================================================

#include <QByteArray>
#include <QString>
#include <QVector>

namespace lp {

struct UpdateAsset {
    QString kind;      // selfcontained（内置 Qt） / system-qt（依赖系统 Qt6）
    QString arch;      // amd64 等
    QString file;      // 仅文件名，不允许含路径
    QString url;       // 只允许 https
    QString sha256;    // 64 位十六进制（统一转小写）
    qint64 size = -1;  // 字节；<0 表示清单未提供
};

struct UpdateManifest {
    int schema = 0;
    QString version;
    QString tag;
    QString channel;      // stable / beta
    QString publishedAt;
    QString minSupported;
    QString notes;
    QVector<UpdateAsset> assets;
};

// 严格解析：schema 必须为 1；缺字段、类型不符、URL 非 https、sha256 非 64 位
// 十六进制、负 size、file 含路径分隔符、notes 超长 —— 一律失败。
bool parseUpdateManifest(const QByteArray& json, UpdateManifest* out, QString* error);

// 语义化版本比较：返回 1（a>b）/ 0（相等）/ -1（a<b）。
// 支持 "1.2.3" 与 "1.2.3-beta.2"；预发布版本低于同号正式版。
int compareVersions(const QString& a, const QString& b);

// 是否是可用于比较的版本串（数字点分，可带 -预发布）
bool isValidVersion(const QString& version);

// 按安装形态精确选择资产；不跨 kind 回退。未命中返回 false。
bool selectUpdateAsset(const UpdateManifest& manifest, const QString& kind,
                       const QString& arch, UpdateAsset* out);

// 镜像源（如 https://gh-proxy.com/https://github.com/...）拉到的清单里，
// assets[].url 仍指向 github.com，直连会失败。若 source 形如
// "<https 前缀>/https://github.com/..." 且资产也在 github.com，
// 则把同一前缀施加到资产 URL；否则原样返回。
QString mirrorAssetUrl(const QString& sourceUrl, const QString& assetUrl);

// UI 展示用：最多 maxLines 行、每行最多 maxChars 字符
QString shortenUpdateNotes(const QString& notes, int maxLines = 8,
                           int maxChars = 200);

} // namespace lp
