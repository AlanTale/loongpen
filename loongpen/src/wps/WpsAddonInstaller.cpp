// ============================================================================
// WpsAddonInstaller.cpp —— WPS 加载项用户级安装与 publish.xml 安全合并
// ============================================================================

#include "wps/WpsAddonInstaller.h"

#include "common/DebugLog.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <unistd.h>

namespace lp {

namespace {

constexpr const char* kAddonName = "loongpen";
constexpr const char* kAddonVersion = "1.0.0";
// index.html 是 WPS 打开的**入口网页**（由它同步引入 main.js）。官方 wpsjs 的
// 离线包（wpp 无框架模板）始终包含该文件，并注明"wps 在启动时加载这个文件"；
// 官方文档所述"运行时自动创建"不可依赖——缺此文件时网页打不开、main.js 不执行，
// 功能区回调会报 "OnAddinLoad is not defined"，桥永不连通。
// 因此它是必需文件，与 main.js / ribbon.xml / manifest.xml 一同部署并校验。
constexpr const char* kAddonFiles[] = { "index.html", "main.js", "ribbon.xml",
                                         "manifest.xml" };
// 本地 publish.xml 条目的 enable 取值。依据官方 wpsjs 的离线安装器
// （src/lib/build.js::CreatePublishXml），离线安装条目写的就是 enable_dev：
//   <jsplugin name version type url enable="enable_dev" install="null" customDomain=""/>
// 缺 enable 的旧条目会被 WPS 视作"未启用"，故只在 enable **缺失**时补写；
// 该字段的其它取值由 WPS 自行维护，本安装器不因此重写（见 ensurePublishEntry）。
constexpr const char* kPublishEnable = "enable_dev";
constexpr const char* kPublishRoot = "jsplugins";

// 安装指纹文件：记录"最后一次成功安装的源内容摘要"。
// 为什么需要它：WPS 启动时会校验加载项目录里的主资源内容（社区反馈的
// "Main resource content verification failed / 加载项已被修改"），同时 WPS 自己
// 也会往该目录写东西（官方文档：加载项启动时在目录中自动创建 index.html）。
// 若本进程每次登录都把打包时的 index.html 覆盖回去，就形成"WPS 写 → 我们覆盖"
// 的往复，WPS 下次启动必然判定加载项被外部修改。指纹命中时直接返回、一个
// 字节都不写，让加载项目录在首次安装后保持稳定。
constexpr const char* kStateFileName = "addon-install.state";
constexpr const char* kStateRootDir = "loongpen";

// 离线（本地目录）加载项的目录名，同时也是 publish.xml 里 url 的取值：
//   <jsaddons>/loongpen_1.0.0/  ←→  <jsplugin ... url="loongpen_1.0.0"/>
// 依据：WPS 官方文档给出的 publish.xml 条目结构（name/version/type/url），
// 以及 wpsjs build --exe 产出的离线包布局——目录名与 url 同为「名称_版本」，
// url 相对 jsaddons 目录解析。写成 file:// 绝对路径或任意目录名，WPS 都可能
// 找不到加载项（后果是页码桥整体失效，批注页不再跟随翻页）。
QString addonDirName()
{
    return QStringLiteral("%1_%2").arg(QLatin1String(kAddonName),
                                       QLatin1String(kAddonVersion));
}

bool hasAddonFiles(const QString& dir);

// 源加载项内容摘要：四个文件逐个 SHA-256，再拼接求一次哈希。
// 用"源文件"的摘要而不是目标文件，是为了区分"我们装的这份内容"与"WPS 后来
// 改写过的目标文件"：目标被 WPS 改动不代表需要重装。
QString addonContentHash(const QString& dir)
{
    if (!hasAddonFiles(dir))
        return QString();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for (const char* name : kAddonFiles) {
        QFile f(dir + QLatin1Char('/') + QLatin1String(name));
        if (!f.open(QIODevice::ReadOnly))
            return QString();
        hash.addData(f.readAll());
        hash.addData("\n");
    }
    return QString::fromLatin1(hash.result().toHex());
}

// 指纹文件放在 loongpen 自己的数据目录（~/.local/share/loongpen/），
// 绝不放进 WPS 的 jsaddons：该目录会被 WPS 扫描，多一个文件就可能被当成
// 异常加载项或被内容校验波及。
QString statePath(const QString& userDataRoot)
{
    return QDir(userDataRoot)
        .filePath(QLatin1String(kStateRootDir) + QLatin1Char('/')
                  + QLatin1String(kStateFileName));
}

struct InstallState {
    QString version;
    QString contentHash;
    QString dirName;
};

InstallState readInstallState(const QString& path)
{
    InstallState state;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return state;
    const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
    for (const QString& line : lines) {
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        const QString key = line.left(eq).trimmed();
        const QString value = line.mid(eq + 1).trimmed();
        if (key == QLatin1String("version"))
            state.version = value;
        else if (key == QLatin1String("content"))
            state.contentHash = value;
        else if (key == QLatin1String("dir"))
            state.dirName = value;
    }
    return state;
}

// 写指纹失败不算安装失败：最坏影响是下次登录多做一次比对。
// 但必须留日志：若现场"每次启动仍提示加载项已被修改"，第一条排查线索就是
// 指纹是否写成功（家目录只读 / 上级目录属于 root 时会静默失败）。
void writeInstallState(const QString& path, const InstallState& state)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        LP_DEBUG("WPS", "安装指纹写入失败（忽略）：%s：%s", qPrintable(path),
                 qPrintable(out.errorString()));
        return;
    }
    const QString text = QStringLiteral("version=%1\ncontent=%2\ndir=%3\n")
                             .arg(state.version, state.contentHash, state.dirName);
    out.write(text.toUtf8());
    if (!out.commit()) {
        LP_DEBUG("WPS", "安装指纹提交失败（忽略）：%s：%s", qPrintable(path),
                 qPrintable(out.errorString()));
    }
}

bool hasAddonFiles(const QString& dir)
{
    // 四个文件缺一不可（与官方 wpsjs 离线包的文件集一致）：index.html 是 WPS
    // 打开的入口网页，缺它时 main.js 不会被执行（见 kAddonFiles 注释）。此时宁可
    // 判为"无源文件"并跳过安装，也比装出一个必然失效的加载项要好（后者还会在
    // WPS 侧弹错误框）。
    return !dir.isEmpty()
        && QFileInfo::exists(dir + QStringLiteral("/index.html"))
        && QFileInfo::exists(dir + QStringLiteral("/main.js"))
        && QFileInfo::exists(dir + QStringLiteral("/ribbon.xml"))
        && QFileInfo::exists(dir + QStringLiteral("/manifest.xml"));
}

// 失败是否由权限不足引起：直接探测目标路径的权限位，而不是依赖
// QFileDevice::error() 的错误码 —— Qt 对 EACCES 常归类为 OpenError/WriteError，
// 并不返回 PermissionsError（实测会漏判）。
// 写入分两层：QSaveFile 先在目标同目录建临时文件再 rename，因此**父目录不可写**
// 时即使目标文件本身是 0666 也会失败（root 属主遗留的常见组合，只看文件位会漏判）；
// 父目录可写时再看目标文件是否可写。
bool writeDenied(const QString& path)
{
    const QFileInfo fi(path);
    const QFileInfo parent(fi.absolutePath());
    if (!parent.exists())
        return false;
    if (!parent.isWritable())
        return true;
    return fi.exists() && !fi.isWritable();
}

// 读取：目标存在但当前用户不可读。
bool readDenied(const QString& path)
{
    const QFileInfo fi(path);
    return fi.exists() && !fi.isReadable();
}

// mkpath 失败时拿不到 errno：改为判定“最近的已存在祖先目录是否不可写”。
// 用于把“目录无法创建”细分为权限问题（家目录只读 / 上级目录属于 root），
// 供上层给出可直接执行的 chown 修复命令。
// 注意不能用 QDir::cdUp()：起始路径本身不存在时 cdUp() 会直接失败，无法上溯。
bool blockedByReadOnlyAncestor(const QString& path)
{
    QString p = QFileInfo(path).absolutePath();
    while (!p.isEmpty() && p != QLatin1String("/")) {
        if (QFileInfo::exists(p))
            return !QFileInfo(p).isWritable();
        p = QFileInfo(p).absolutePath();
    }
    return !QFileInfo(QStringLiteral("/")).isWritable();
}

// 源目录优先级：环境变量（现场/测试覆盖）> 可执行文件同级 ../wps-addon
// （自包含 deb 的真实二进制位于 /usr/lib/loongpen/bin）> 标准安装路径。
QString resolveAddonSource()
{
    const QString fromEnv = qEnvironmentVariable("LOONGPEN_ADDON_SOURCE");
    if (!fromEnv.isEmpty())
        return fromEnv;

    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        QDir::cleanPath(appDir + QStringLiteral("/../wps-addon")),
        QStringLiteral("/usr/lib/loongpen/wps-addon"),
        QDir::cleanPath(appDir + QStringLiteral("/wps-addon")),
    };
    for (const QString& dir : candidates) {
        if (hasAddonFiles(dir))
            return dir;
    }
    return QString();
}

bool writeFileAtomically(const QString& path, const QByteArray& data, QString* error,
                         bool* permissionIssue)
{
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        *error = QStringLiteral("无法写入 %1：%2").arg(path, out.errorString());
        if (permissionIssue && writeDenied(path))
            *permissionIssue = true;
        return false;
    }
    if (out.write(data) != data.size() || !out.commit()) {
        *error = QStringLiteral("写入 %1 失败：%2").arg(path, out.errorString());
        if (permissionIssue && writeDenied(path))
            *permissionIssue = true;
        return false;
    }
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                               | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    return true;
}

// 内容一致则不动；不同则原子替换（避免复制过程中留下半截文件）。
bool installFileIfChanged(const QString& srcPath, const QString& dstPath,
                          bool* changed, QString* error, bool* permissionIssue)
{
    *changed = false;
    QFile src(srcPath);
    if (!src.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("无法读取 %1：%2").arg(srcPath, src.errorString());
        return false;
    }
    const QByteArray data = src.readAll();

    QFile dst(dstPath);
    if (dst.open(QIODevice::ReadOnly)) {
        const QByteArray old = dst.readAll();
        dst.close();
        if (old == data)
            return true;
    }

    if (!writeFileAtomically(dstPath, data, error, permissionIssue))
        return false;
    *changed = true;
    return true;
}

struct PublishInfo {
    bool valid = false;       // 根节点为 <jsplugins> 且解析无错
    bool hasEntry = false;    // 已存在 name="loongpen"
    QString url;
    QString version;
    QString enable;           // 缺省为空：旧版条目没写该字段
};

PublishInfo scanPublish(const QByteArray& xml)
{
    PublishInfo info;
    QXmlStreamReader reader(xml);
    int depth = 0;
    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType token = reader.readNext();
        if (token == QXmlStreamReader::StartElement) {
            if (depth == 0) {
                if (reader.name() != QLatin1String(kPublishRoot))
                    return info;   // 根节点不符：不碰原文件
            } else if (depth == 1 && reader.name() == QLatin1String("jsplugin")
                       && reader.attributes().value(QStringLiteral("name")).toString()
                              == QLatin1String(kAddonName)) {
                info.hasEntry = true;
                info.url = reader.attributes().value(QStringLiteral("url")).toString();
                info.version = reader.attributes().value(QStringLiteral("version")).toString();
                info.enable = reader.attributes().value(QStringLiteral("enable")).toString();
            }
            ++depth;
        } else if (token == QXmlStreamReader::EndElement) {
            --depth;
        }
    }
    info.valid = !reader.hasError() && depth == 0;
    return info;
}

// 登记是否已指向当前加载项目录。刻意**不**校验 enable 取值，也不校验
// install / customDomain：这些字段 WPS 可能自行规范化（社区反馈的"加载项已被
// 修改"正是外部改写 publish.xml 后再次启动时出现的），把它们纳入判定会让本
// 进程每次登录都重写一次 publish.xml，从而与 WPS 形成拉锯。只有 url 或 version
// 不符（真正影响 WPS 找哪个目录加载）才需要改写。
// 但 enable **必须存在**：缺该字段的条目会被 WPS 视作"未启用"（旧版条目即
// 如此），此时应放行到 ensurePublishEntry 去补写，否则加载项装了也不生效。
bool publishEntryMatches(const QString& addonRoot, const QString& url)
{
    QFile f(QDir(addonRoot).filePath(QStringLiteral("publish.xml")));
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const PublishInfo info = scanPublish(f.readAll());
    return info.valid && info.hasEntry && info.url == url
        && info.version == QLatin1String(kAddonVersion)
        && !info.enable.isEmpty();
}

void writeAddonEntry(QXmlStreamWriter& writer, const QString& url)
{
    writer.writeEmptyElement(QStringLiteral("jsplugin"));
    writer.writeAttribute(QStringLiteral("name"), QLatin1String(kAddonName));
    writer.writeAttribute(QStringLiteral("version"), QLatin1String(kAddonVersion));
    writer.writeAttribute(QStringLiteral("type"), QStringLiteral("wpp"));
    writer.writeAttribute(QStringLiteral("url"), url);
    // 以下三个字段与官方离线安装器 CreatePublishXml 一致（见 kPublishEnable 注释）
    writer.writeAttribute(QStringLiteral("enable"), QLatin1String(kPublishEnable));
    writer.writeAttribute(QStringLiteral("install"), QStringLiteral("null"));
    writer.writeAttribute(QStringLiteral("customDomain"), QString());
}

bool createPublishFile(const QString& path, const QString& url, QString* error,
                       bool* permissionIssue)
{
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        *error = QStringLiteral("无法创建 %1：%2").arg(path, out.errorString());
        if (permissionIssue && writeDenied(path))
            *permissionIssue = true;
        return false;
    }
    QXmlStreamWriter writer(&out);
    writer.writeStartDocument();
    writer.writeStartElement(QLatin1String(kPublishRoot));
    writer.writeCharacters(QStringLiteral("\n  "));
    writeAddonEntry(writer, url);
    writer.writeCharacters(QStringLiteral("\n"));
    writer.writeEndElement();
    writer.writeEndDocument();
    if (!out.commit()) {
        *error = QStringLiteral("写入 %1 失败：%2").arg(path, out.errorString());
        if (permissionIssue && writeDenied(path))
            *permissionIssue = true;
        return false;
    }
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                               | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    return true;
}

// 保留其它 jsplugin 条目，只替换/追加 loongpen 条目。
bool rewritePublishFile(const QString& path, const QString& url, QString* error,
                        bool* permissionIssue)
{
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("无法读取 %1：%2").arg(path, in.errorString());
        if (permissionIssue && readDenied(path))
            *permissionIssue = true;
        return false;
    }
    const QByteArray old = in.readAll();
    in.close();

    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        *error = QStringLiteral("无法写入 %1：%2").arg(path, out.errorString());
        if (permissionIssue && writeDenied(path))
            *permissionIssue = true;
        return false;
    }

    QXmlStreamReader reader(old);
    QXmlStreamWriter writer(&out);
    int depth = 0;
    bool inserted = false;

    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType token = reader.readNext();
        if (token == QXmlStreamReader::StartDocument) {
            writer.writeStartDocument();
            continue;
        }
        if (token == QXmlStreamReader::EndDocument) {
            writer.writeEndDocument();
            continue;
        }
        if (token == QXmlStreamReader::StartElement) {
            if (depth == 1 && reader.name() == QLatin1String("jsplugin")
                && reader.attributes().value(QStringLiteral("name")).toString()
                       == QLatin1String(kAddonName)) {
                // 丢掉旧的 loongpen 条目（含其子节点），末尾统一追加新条目
                reader.skipCurrentElement();
                continue;
            }
            writer.writeCurrentToken(reader);
            ++depth;
            continue;
        }
        if (token == QXmlStreamReader::EndElement) {
            --depth;
            if (depth == 0) {
                writer.writeCharacters(QStringLiteral("\n  "));
                writeAddonEntry(writer, url);
                writer.writeCharacters(QStringLiteral("\n"));
                inserted = true;
            }
            writer.writeCurrentToken(reader);
            continue;
        }
        writer.writeCurrentToken(reader);
    }

    if (reader.hasError() || !inserted) {
        out.cancelWriting();
        *error = QStringLiteral("publish.xml 解析失败，未修改原文件");
        return false;
    }
    if (!out.commit()) {
        *error = QStringLiteral("写入 %1 失败：%2").arg(path, out.errorString());
        if (permissionIssue && writeDenied(path))
            *permissionIssue = true;
        return false;
    }
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                               | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    return true;
}

bool ensurePublishEntry(const QString& path, const QString& url,
                        bool* changed, QString* error, bool* permissionIssue)
{
    *changed = false;
    QFile file(path);
    const bool exists = file.exists();

    QByteArray old;
    if (exists) {
        if (!file.open(QIODevice::ReadOnly)) {
            *error = QStringLiteral("无法读取 %1：%2").arg(path, file.errorString());
            if (permissionIssue && readDenied(path))
                *permissionIssue = true;
            return false;
        }
        old = file.readAll();
        file.close();
    }

    // 不存在或空文件：直接生成最小合法文档
    if (!exists || old.trimmed().isEmpty()) {
        if (!createPublishFile(path, url, error, permissionIssue))
            return false;
        *changed = true;
        return true;
    }

    const PublishInfo info = scanPublish(old);
    if (!info.valid) {
        // 原文件可能是别家格式：先备份再放弃修改，避免破坏对方登记
        const QString backup = path + QStringLiteral(".bak");
        QFile::remove(backup);
        QFile::copy(path, backup);
        *error = QStringLiteral("publish.xml 根节点不是 <%1> 或解析失败，"
                                "已备份为 %2 且未修改")
                     .arg(QLatin1String(kPublishRoot), backup);
        return false;
    }

    // 判定不要求 enable 取值等于 enable_dev：WPS 可能自行改写该字段，强制
    // 覆盖会形成"WPS 写 → 本进程重写"的往复（表现为每次启动都提示加载项被
    // 修改）。只在 enable **完全缺失**（旧版条目，WPS 视作未启用）时才补写。
    if (info.hasEntry && info.url == url
        && info.version == QLatin1String(kAddonVersion)
        && !info.enable.isEmpty())
        return true;

    const QString backup = path + QStringLiteral(".bak");
    QFile::remove(backup);
    QFile::copy(path, backup);

    if (!rewritePublishFile(path, url, error, permissionIssue))
        return false;
    *changed = true;
    return true;
}

// 仅删除 name="loongpen" 的条目，其它加载项登记原样保留（与写入侧对称）。
bool removePublishEntry(const QString& path, bool* changed, QString* error,
                        bool* permissionIssue)
{
    *changed = false;
    QFile in(path);
    if (!in.exists())
        return true;
    if (!in.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("无法读取 %1：%2").arg(path, in.errorString());
        if (permissionIssue && readDenied(path))
            *permissionIssue = true;
        return false;
    }
    const QByteArray old = in.readAll();
    in.close();

    const PublishInfo info = scanPublish(old);
    if (!info.valid) {
        *error = QStringLiteral("publish.xml 解析失败，未修改原文件");
        return false;
    }
    if (!info.hasEntry)
        return true;

    // 与写入侧一致：修改前留一份 .bak，便于用户/现场恢复
    const QString backup = path + QStringLiteral(".bak");
    QFile::remove(backup);
    QFile::copy(path, backup);

    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        *error = QStringLiteral("无法写入 %1：%2").arg(path, out.errorString());
        if (permissionIssue && writeDenied(path))
            *permissionIssue = true;
        return false;
    }

    QXmlStreamReader reader(old);
    QXmlStreamWriter writer(&out);
    int depth = 0;
    bool removed = false;

    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType token = reader.readNext();
        if (token == QXmlStreamReader::StartDocument) {
            writer.writeStartDocument();
            continue;
        }
        if (token == QXmlStreamReader::EndDocument) {
            writer.writeEndDocument();
            continue;
        }
        if (token == QXmlStreamReader::StartElement) {
            if (depth == 1 && reader.name() == QLatin1String("jsplugin")
                && reader.attributes().value(QStringLiteral("name")).toString()
                       == QLatin1String(kAddonName)) {
                // 连同子节点整体跳过（skipCurrentElement 会消费到 EndElement）
                reader.skipCurrentElement();
                removed = true;
                continue;
            }
            writer.writeCurrentToken(reader);
            ++depth;
            continue;
        }
        if (token == QXmlStreamReader::EndElement) {
            --depth;
            writer.writeCurrentToken(reader);
            continue;
        }
        writer.writeCurrentToken(reader);
    }

    if (reader.hasError() || !removed) {
        out.cancelWriting();
        *error = QStringLiteral("publish.xml 解析失败，未修改原文件");
        return false;
    }
    if (!out.commit()) {
        *error = QStringLiteral("写入 %1 失败：%2").arg(path, out.errorString());
        if (permissionIssue && writeDenied(path))
            *permissionIssue = true;
        return false;
    }
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                               | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    *changed = true;
    return true;
}

} // namespace

AddonInstallResult ensureWpsAddonInstalled()
{
    AddonInstallResult result;

    // 图形安装器 / sudo 场景下 HOME=/root，装到 /root 对桌面用户无效。
    if (::geteuid() == 0) {
        result.state = AddonInstallResult::State::SkippedRoot;
        result.message = QStringLiteral("以 root 运行，跳过 WPS 加载项安装"
                                        "（加载项必须装入桌面用户目录）");
        LP_DEBUG("WPS", "WPS 加载项自检：%s", qPrintable(result.message));
        return result;
    }

    const QString source = resolveAddonSource();
    if (!hasAddonFiles(source)) {
        result.state = AddonInstallResult::State::NoSource;
        result.message = QStringLiteral("未找到 WPS 加载项源文件，跳过自动安装");
        LP_DEBUG("WPS", "WPS 加载项自检：%s", qPrintable(result.message));
        return result;
    }

    // WPS 官方文档中的 Linux 加载项目录是字面量 ~/.local/share/Kingsoft/wps/jsaddons，
    // 这里不用 XDG_DATA_HOME（自定义该变量时 WPS 仍读 ~/.local/share，会装错位置）。
    const QString home = QDir::homePath();
    if (home.isEmpty()) {
        result.state = AddonInstallResult::State::Failed;
        result.message = QStringLiteral("无法确定当前用户主目录，加载项未安装");
        LP_DEBUG("WPS", "WPS 加载项自检：%s", qPrintable(result.message));
        return result;
    }
    const QString userData = home + QStringLiteral("/.local/share");

    result = ensureWpsAddonInstalled(source, userData);
    LP_DEBUG("WPS", "WPS 加载项自检：%s", qPrintable(result.message));
    return result;
}

namespace {

// 安装实现。force=true 用于设置页「重新安装」：跳过安装指纹，先清理已装目录
// （连同 WPS 可能改写过的文件），再按源文件完整重建。
AddonInstallResult installAddonImpl(const QString& sourceDir,
                                    const QString& userDataRoot, bool force)
{
    AddonInstallResult result;
    if (!hasAddonFiles(sourceDir)) {
        result.state = AddonInstallResult::State::NoSource;
        result.message = QStringLiteral("未找到加载项源文件"
                                        "（index.html / main.js / ribbon.xml / manifest.xml）：%1")
                             .arg(sourceDir);
        return result;
    }

    const QString addonRoot = QDir(userDataRoot)
                                  .filePath(QStringLiteral("Kingsoft/wps/jsaddons"));
    // 目录名即 url：固定「名称_版本」，见 addonDirName() 注释
    const QString destDirName = addonDirName();
    const QString destDir = QDir(addonRoot).filePath(destDirName);
    // 旧版布局（jsaddons/loongpen）只为提示文案服务：让升级场景报告"已更新"
    // 而不是"已安装"。旧目录不删除（不动用户数据），仅不再登记。
    const bool hadAddon =
        QFileInfo::exists(destDir + QStringLiteral("/main.js"))
        || QFileInfo::exists(QDir(addonRoot).filePath(QLatin1String(kAddonName))
                             + QStringLiteral("/main.js"));

    const QString contentHash = addonContentHash(sourceDir);

    if (force && QFileInfo::exists(destDir)) {
        // 重新安装的语义是"按源重建"：先清掉旧目录（含 WPS 改写的文件），
        // 否则 installFileIfChanged 遇到同内容文件会跳过，无法修复损坏安装。
        if (!QDir(destDir).removeRecursively()) {
            result.state = AddonInstallResult::State::Failed;
            result.message = QStringLiteral("无法清理旧加载项目录：%1").arg(destDir);
            result.permissionIssue = blockedByReadOnlyAncestor(destDir);
            return result;
        }
        QFile::remove(statePath(userDataRoot));
    }

    // 指纹命中：源内容摘要、版本、目录名、登记指向全都没变 → **一个字节都不写**。
    // 见 kStateFileName 的注释：WPS 会往加载项目录写自己的内容并做校验，本进程
    // 每次登录把打包时的 index.html 覆盖回去，会让 WPS 每次启动都判定
    // "加载项已被修改"。这里用源文件摘要而非目标文件内容做判据，所以 WPS 改写
    // 目标文件不会触发重装，只在我们真正换了内容（新 deb）时才写一次。
    // 重新安装（force）刻意跳过该分支，保证用户动作一定真正重建一次。
    if (!force && hasAddonFiles(destDir) && !contentHash.isEmpty()) {
        const InstallState state = readInstallState(statePath(userDataRoot));
        if (state.version == QLatin1String(kAddonVersion)
            && state.contentHash == contentHash
            && state.dirName == destDirName
            && publishEntryMatches(addonRoot, destDirName)) {
            result.state = AddonInstallResult::State::AlreadyInstalled;
            result.message = QStringLiteral("WPS 加载项已是最新：%1").arg(destDir);
            return result;
        }
    }

    if (!QDir().mkpath(destDir)) {
        result.state = AddonInstallResult::State::Failed;
        result.message = QStringLiteral("无法创建加载项目录：%1").arg(destDir);
        // mkpath 不暴露 errno：用“最近已存在祖先目录是否可写”区分权限问题
        result.permissionIssue = blockedByReadOnlyAncestor(destDir);
        return result;
    }

    bool anyFileChanged = false;
    for (const char* name : kAddonFiles) {
        bool changed = false;
        QString error;
        if (!installFileIfChanged(sourceDir + QLatin1Char('/') + QLatin1String(name),
                                  destDir + QLatin1Char('/') + QLatin1String(name),
                                  &changed, &error, &result.permissionIssue)) {
            result.state = AddonInstallResult::State::Failed;
            result.message = error;
            return result;
        }
        anyFileChanged = anyFileChanged || changed;
    }

    // 与 packaging/wps-addon/install-wps-addon.sh 的写法保持一致：
    // 离线加载项的 url 是**相对 jsaddons 目录的子目录名**（不是 file:// URL）。
    // WPS 读取 publish.xml 后按该相对路径打开 <jsaddons>/<url>/index.html
    //（入口网页），由它同步引入 main.js，随后解析 ribbon.xml。
    const QString url = destDirName;

    bool registryChanged = false;
    QString error;
    if (!ensurePublishEntry(QDir(addonRoot).filePath(QStringLiteral("publish.xml")),
                            url, &registryChanged, &error, &result.permissionIssue)) {
        result.state = AddonInstallResult::State::Failed;
        result.message = error;
        return result;
    }

    if (!anyFileChanged && !registryChanged) {
        result.state = AddonInstallResult::State::AlreadyInstalled;
        result.message = QStringLiteral("WPS 加载项已是最新：%1").arg(destDir);
        // 内容已一致但没有指纹（首次运行本版本 / 老安装遗留）：补写指纹，
        // 让下一次登录走"零写入"路径。
        writeInstallState(statePath(userDataRoot),
                          InstallState{kAddonVersion, contentHash, destDirName});
        return result;
    }

    if (force) {
        result.state = AddonInstallResult::State::Reinstalled;
        result.message = QStringLiteral("已重新安装 WPS 加载项：%1（重启 WPS 后生效）")
                             .arg(destDir);
    } else {
        result.state = hadAddon ? AddonInstallResult::State::Updated
                                : AddonInstallResult::State::Installed;
        result.message = QStringLiteral("%1 WPS 加载项：%2（重启 WPS 后生效）")
                             .arg(hadAddon ? QStringLiteral("已更新")
                                           : QStringLiteral("已安装"),
                                  destDir);
    }
    result.wpsRestartNeeded = true;
    writeInstallState(statePath(userDataRoot),
                      InstallState{kAddonVersion, contentHash, destDirName});
    return result;
}

// 卸载实现：删除加载项目录（新布局 + 旧布局）与安装指纹，并只移除 publish.xml
// 中的 loongpen 条目，其它加载项登记保持不变。
AddonInstallResult uninstallAddonImpl(const QString& userDataRoot)
{
    AddonInstallResult result;
    const QString addonRoot = QDir(userDataRoot)
                                  .filePath(QStringLiteral("Kingsoft/wps/jsaddons"));
    const QString destDir = QDir(addonRoot).filePath(addonDirName());
    const QString legacyDir = QDir(addonRoot).filePath(QLatin1String(kAddonName));

    bool registered = false;
    {
        QFile publish(QDir(addonRoot).filePath(QStringLiteral("publish.xml")));
        if (publish.open(QIODevice::ReadOnly)) {
            const PublishInfo info = scanPublish(publish.readAll());
            registered = info.valid && info.hasEntry;
        }
    }

    const bool existed = QFileInfo::exists(destDir) || QFileInfo::exists(legacyDir);
    if (!existed && !registered) {
        result.state = AddonInstallResult::State::NotInstalled;
        result.message = QStringLiteral("未检测到已安装的 WPS 加载项");
        return result;
    }

    const QString dirs[] = { destDir, legacyDir };
    for (const QString& dir : dirs) {
        if (!QFileInfo::exists(dir))
            continue;
        if (!QDir(dir).removeRecursively()) {
            result.state = AddonInstallResult::State::Failed;
            result.permissionIssue = blockedByReadOnlyAncestor(dir);
            result.message = QStringLiteral("无法删除加载项目录：%1").arg(dir);
            return result;
        }
    }

    if (registered) {
        bool changed = false;
        QString error;
        if (!removePublishEntry(QDir(addonRoot).filePath(QStringLiteral("publish.xml")),
                                &changed, &error, &result.permissionIssue)) {
            result.state = AddonInstallResult::State::Failed;
            result.message = error;
            return result;
        }
    }

    QFile::remove(statePath(userDataRoot));
    result.state = AddonInstallResult::State::Uninstalled;
    result.wpsRestartNeeded = true;
    result.message = QStringLiteral("已卸载 WPS 加载项（重启 WPS 后生效）");
    return result;
}

} // namespace

AddonInstallResult ensureWpsAddonInstalled(const QString& sourceDir,
                                           const QString& userDataRoot)
{
    return installAddonImpl(sourceDir, userDataRoot, /*force=*/false);
}

AddonInstallResult reinstallWpsAddon(const QString& sourceDir,
                                     const QString& userDataRoot)
{
    return installAddonImpl(sourceDir, userDataRoot, /*force=*/true);
}

AddonInstallResult reinstallWpsAddon()
{
    AddonInstallResult result;
    if (::geteuid() == 0) {
        result.state = AddonInstallResult::State::SkippedRoot;
        result.message = QStringLiteral("以 root 运行，跳过 WPS 加载项安装"
                                        "（加载项必须装入桌面用户目录）");
        LP_DEBUG("WPS", "WPS 加载项重装：%s", qPrintable(result.message));
        return result;
    }

    const QString source = resolveAddonSource();
    if (!hasAddonFiles(source)) {
        result.state = AddonInstallResult::State::NoSource;
        result.message = QStringLiteral("未找到 WPS 加载项源文件，无法重新安装");
        LP_DEBUG("WPS", "WPS 加载项重装：%s", qPrintable(result.message));
        return result;
    }

    const QString home = QDir::homePath();
    if (home.isEmpty()) {
        result.state = AddonInstallResult::State::Failed;
        result.message = QStringLiteral("无法确定当前用户主目录，加载项未重装");
        LP_DEBUG("WPS", "WPS 加载项重装：%s", qPrintable(result.message));
        return result;
    }

    result = reinstallWpsAddon(source, home + QStringLiteral("/.local/share"));
    LP_DEBUG("WPS", "WPS 加载项重装：%s", qPrintable(result.message));
    return result;
}

AddonInstallResult uninstallWpsAddon(const QString& userDataRoot)
{
    return uninstallAddonImpl(userDataRoot);
}

AddonInstallResult uninstallWpsAddon()
{
    AddonInstallResult result;
    if (::geteuid() == 0) {
        result.state = AddonInstallResult::State::SkippedRoot;
        result.message = QStringLiteral("以 root 运行，跳过 WPS 加载项卸载"
                                        "（加载项位于桌面用户目录）");
        LP_DEBUG("WPS", "WPS 加载项卸载：%s", qPrintable(result.message));
        return result;
    }

    const QString home = QDir::homePath();
    if (home.isEmpty()) {
        result.state = AddonInstallResult::State::Failed;
        result.message = QStringLiteral("无法确定当前用户主目录，加载项未卸载");
        LP_DEBUG("WPS", "WPS 加载项卸载：%s", qPrintable(result.message));
        return result;
    }

    result = uninstallWpsAddon(home + QStringLiteral("/.local/share"));
    LP_DEBUG("WPS", "WPS 加载项卸载：%s", qPrintable(result.message));
    return result;
}

} // namespace lp
