// ============================================================================
// UpdateManifest.cpp —— 清单解析、版本比较、资产选择
// ============================================================================

#include "update/UpdateManifest.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QStringList>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace lp {

namespace {

constexpr int kMaxNotesLength = 4096;   // 超长说明直接拒绝（防恶意清单撑爆 UI/内存）

// 版本串：数字点分，可带 -预发布（允许字母/数字/点/连字符）
const QRegularExpression& versionPattern()
{
    static const QRegularExpression re(
        QStringLiteral("^[0-9]+(\\.[0-9]+)*(-[0-9A-Za-z.-]+)?$"));
    return re;
}

QString stripLeadingV(QString v)
{
    if (v.startsWith(QLatin1Char('v')) || v.startsWith(QLatin1Char('V')))
        v.remove(0, 1);
    return v;
}

struct VersionParts {
    QVector<qint64> core;
    QStringList pre;      // 预发布标识；空 = 正式版
    bool valid = false;
};

VersionParts parseVersion(const QString& raw)
{
    VersionParts out;
    const QString text = stripLeadingV(raw.trimmed());
    if (!versionPattern().match(text).hasMatch())
        return out;

    QString core = text;
    const int dash = text.indexOf(QLatin1Char('-'));
    if (dash >= 0) {
        core = text.left(dash);
        out.pre = text.mid(dash + 1).split(QLatin1Char('.'), Qt::SkipEmptyParts);
    }
    const QStringList nums = core.split(QLatin1Char('.'));
    for (const QString& n : nums) {
        bool ok = false;
        const qint64 value = n.toLongLong(&ok);
        if (!ok || value < 0)
            return out;
        out.core.append(value);
    }
    out.valid = !out.core.isEmpty();
    return out;
}

int comparePreIdentifier(const QString& a, const QString& b)
{
    const bool aNum = !a.isEmpty()
                      && std::all_of(a.cbegin(), a.cend(),
                                     [](QChar c) { return c.isDigit(); });
    const bool bNum = !b.isEmpty()
                      && std::all_of(b.cbegin(), b.cend(),
                                     [](QChar c) { return c.isDigit(); });
    if (aNum && bNum) {
        const qint64 av = a.toLongLong();
        const qint64 bv = b.toLongLong();
        if (av == bv)
            return 0;
        return av > bv ? 1 : -1;
    }
    if (aNum != bNum)
        return aNum ? -1 : 1;   // 数字标识低于字母标识（语义化版本规则）
    const int lexical = QString::compare(a, b, Qt::CaseSensitive);
    return lexical < 0 ? -1 : (lexical > 0 ? 1 : 0);
}

bool isHex64(const QString& s)
{
    if (s.size() != 64)
        return false;
    for (const QChar c : s) {
        if (!((c >= QLatin1Char('0') && c <= QLatin1Char('9'))
              || (c >= QLatin1Char('a') && c <= QLatin1Char('f'))
              || (c >= QLatin1Char('A') && c <= QLatin1Char('F'))))
            return false;
    }
    return true;
}

bool parseAsset(const QJsonObject& obj, const QString& file, UpdateAsset* out,
                QString* error)
{
    const QString kind = obj.value(QStringLiteral("kind")).toString();
    if (kind != QStringLiteral("selfcontained")
        && kind != QStringLiteral("system-qt")) {
        *error = QStringLiteral("%1: kind 非法").arg(file);
        return false;
    }
    const QString arch = obj.value(QStringLiteral("arch")).toString();
    if (arch.isEmpty()) {
        *error = QStringLiteral("%1: arch 缺失").arg(file);
        return false;
    }
    const QString name = obj.value(QStringLiteral("file")).toString();
    if (name.isEmpty() || name.contains(QLatin1Char('/'))
        || name.contains(QLatin1Char('\\')) || name == QStringLiteral(".")
        || name == QStringLiteral("..")) {
        *error = QStringLiteral("%1: file 非法").arg(file);
        return false;
    }
    const QString url = obj.value(QStringLiteral("url")).toString();
    const QUrl parsed(url);
    if (!parsed.isValid() || parsed.scheme().compare(QStringLiteral("https"),
                                                    Qt::CaseInsensitive) != 0) {
        *error = QStringLiteral("%1: url 必须是 https").arg(name);
        return false;
    }
    const QString sha = obj.value(QStringLiteral("sha256")).toString();
    if (!isHex64(sha)) {
        *error = QStringLiteral("%1: sha256 非法").arg(name);
        return false;
    }

    UpdateAsset asset;
    asset.kind = kind;
    asset.arch = arch;
    asset.file = name;
    asset.url = url;
    asset.sha256 = sha.toLower();
    if (obj.contains(QStringLiteral("size"))) {
        const QJsonValue sizeValue = obj.value(QStringLiteral("size"));
        if (!sizeValue.isDouble()) {
            *error = QStringLiteral("%1: size 类型非法").arg(name);
            return false;
        }
        const double raw = sizeValue.toDouble();
        // 必须是正整数且不超过 4GiB：拒绝小数/NaN/Inf，避免后续
        // size+1MB、size*3 之类的运算溢出或得到荒谬上限。
        constexpr double kMaxAssetSize = 4.0 * 1024 * 1024 * 1024;
        if (!std::isfinite(raw) || raw <= 0 || raw > kMaxAssetSize
            || raw != std::floor(raw)) {
            *error = QStringLiteral("%1: size 非法").arg(name);
            return false;
        }
        asset.size = static_cast<qint64>(raw);
    }
    *out = asset;
    return true;
}

} // namespace

bool isValidVersion(const QString& version)
{
    return parseVersion(version).valid;
}

int compareVersions(const QString& a, const QString& b)
{
    const VersionParts av = parseVersion(a);
    const VersionParts bv = parseVersion(b);
    if (!av.valid || !bv.valid) {
        // 非法版本不应进入自动更新；给出确定性顺序，避免调用方拿到随机结果
        const int lexical = QString::compare(stripLeadingV(a), stripLeadingV(b));
        return lexical < 0 ? -1 : (lexical > 0 ? 1 : 0);
    }

    const int coreLen = qMax(av.core.size(), bv.core.size());
    for (int i = 0; i < coreLen; ++i) {
        const qint64 x = i < av.core.size() ? av.core.at(i) : 0;
        const qint64 y = i < bv.core.size() ? bv.core.at(i) : 0;
        if (x != y)
            return x > y ? 1 : -1;
    }

    // 正式版高于预发布版
    if (av.pre.isEmpty() && bv.pre.isEmpty())
        return 0;
    if (av.pre.isEmpty())
        return 1;
    if (bv.pre.isEmpty())
        return -1;

    const int preLen = qMin(av.pre.size(), bv.pre.size());
    for (int i = 0; i < preLen; ++i) {
        const int c = comparePreIdentifier(av.pre.at(i), bv.pre.at(i));
        if (c != 0)
            return c;
    }
    if (av.pre.size() == bv.pre.size())
        return 0;
    return av.pre.size() > bv.pre.size() ? 1 : -1;
}

bool parseUpdateManifest(const QByteArray& json, UpdateManifest* out, QString* error)
{
    if (!out)
        return false;
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };

    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
        return fail(QStringLiteral("清单不是合法 JSON 对象"));
    const QJsonObject root = doc.object();

    if (root.value(QStringLiteral("schema")).toInt(-1) != 1)
        return fail(QStringLiteral("schema 必须为 1"));

    const QString version = root.value(QStringLiteral("version")).toString();
    if (!isValidVersion(version))
        return fail(QStringLiteral("version 缺失或非法"));

    const QString channel = root.value(QStringLiteral("channel")).toString();
    if (channel != QStringLiteral("stable") && channel != QStringLiteral("beta"))
        return fail(QStringLiteral("channel 必须为 stable/beta"));

    const QString notes = root.value(QStringLiteral("notes")).toString();
    if (notes.size() > kMaxNotesLength)
        return fail(QStringLiteral("notes 超长"));

    const QJsonValue assetsValue = root.value(QStringLiteral("assets"));
    if (!assetsValue.isArray() || assetsValue.toArray().isEmpty())
        return fail(QStringLiteral("assets 不能为空"));

    UpdateManifest manifest;
    manifest.schema = 1;
    manifest.version = version;
    manifest.tag = root.value(QStringLiteral("tag")).toString();
    manifest.channel = channel;
    manifest.publishedAt = root.value(QStringLiteral("published_at")).toString();
    manifest.minSupported = root.value(QStringLiteral("min_supported")).toString();
    manifest.notes = notes;

    const QJsonArray assets = assetsValue.toArray();
    for (const QJsonValue& value : assets) {
        if (!value.isObject())
            return fail(QStringLiteral("assets 元素必须是对象"));
        UpdateAsset asset;
        QString assetError;
        if (!parseAsset(value.toObject(), version, &asset, &assetError))
            return fail(assetError);
        manifest.assets.append(asset);
    }

    *out = manifest;
    if (error)
        error->clear();
    return true;
}

bool selectUpdateAsset(const UpdateManifest& manifest, const QString& kind,
                       const QString& arch, UpdateAsset* out)
{
    for (const UpdateAsset& asset : manifest.assets) {
        if (asset.kind == kind && asset.arch == arch) {
            if (out)
                *out = asset;
            return true;
        }
    }
    return false;
}

QString mirrorAssetUrl(const QString& sourceUrl, const QString& assetUrl)
{
    const QUrl source(sourceUrl);
    const QUrl asset(assetUrl);
    if (!source.isValid() || !asset.isValid())
        return assetUrl;
    if (source.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0
        || asset.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0)
        return assetUrl;
    if (asset.host().compare(QStringLiteral("github.com"), Qt::CaseInsensitive) != 0)
        return assetUrl;

    // 形如 https://gh-proxy.com/https://github.com/...：第二个 https:// 之后
    // 即被代理的原始 GitHub 地址，其前面的部分就是镜像前缀。
    const int firstScheme = sourceUrl.indexOf(QStringLiteral("://"));
    if (firstScheme < 0)
        return assetUrl;
    const int embedded = sourceUrl.indexOf(QStringLiteral("https://"), firstScheme + 3);
    // ghproxy 形态固定为 "<镜像>/<原始 https 地址>"：要求前一个字符是 '/'
    if (embedded <= 0 || sourceUrl.at(embedded - 1) != QLatin1Char('/'))
        return assetUrl;

    const QString prefix = sourceUrl.left(embedded);
    const QUrl prefixUrl(prefix);
    if (!prefixUrl.isValid()
        || prefixUrl.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0
        || prefixUrl.host().isEmpty())
        return assetUrl;
    return prefix + assetUrl;
}

QString shortenUpdateNotes(const QString& notes, int maxLines, int maxChars)
{
    if (notes.isEmpty())
        return QString();
    QString text = notes;
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    const QStringList lines = text.split(QLatin1Char('\n'));
    QStringList kept;
    const int count = qMin(maxLines, lines.size());
    for (int i = 0; i < count; ++i) {
        QString line = lines.at(i);
        if (line.size() > maxChars)
            line = line.left(maxChars) + QStringLiteral("…");
        kept.append(line);
    }
    if (lines.size() > count)
        kept.append(QStringLiteral("…"));
    return kept.join(QLatin1Char('\n'));
}

} // namespace lp
