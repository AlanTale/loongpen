// ============================================================================
// ClassIslandPluginInstaller.cpp —— ClassIsland 插件安装、自修复与卸载实现
// ============================================================================

#include "collab/ClassIslandPluginInstaller.h"

#include "common/DebugLog.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

#include <cerrno>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

namespace lp {

namespace {

constexpr const char* kPluginId = "loongpen.coursecollab";
constexpr const char* kDefaultEntrance = "Loongpen.ClassIsland.CourseCollab.dll";
constexpr const char* kManifestName = "manifest.yml";
constexpr const char* kStateFileName = "classisland-plugin-install.state";
constexpr const char* kStateDirName = "loongpen";

// manifest.yml 中关心的字段（按行 key: value 简单解析，足够覆盖插件清单）
struct ManifestInfo {
    bool present = false;      // 文件存在且可读
    QString id;
    QString version;
    QString entranceAssembly;
};

ManifestInfo parseManifest(const QString& manifestPath)
{
    ManifestInfo info;
    QFile f(manifestPath);
    if (!f.open(QIODevice::ReadOnly))
        return info;
    info.present = true;
    QByteArray raw = f.readAll();
    if (raw.startsWith("\xEF\xBB\xBF"))
        raw.remove(0, 3);   // 兼容带 UTF-8 BOM 的 manifest.yml
    const QStringList lines = QString::fromUtf8(raw).split(QLatin1Char('\n'));
    for (QString line : lines) {
        line.remove(QLatin1Char('\r'));
        if (line.trimmed().isEmpty())
            continue;
        // 跳过缩进的列表项/子项，只解析顶层 key: value
        if (line.front().isSpace())
            continue;
        const int colon = line.indexOf(QLatin1Char(':'));
        if (colon <= 0)
            continue;
        const QString key = line.left(colon).trimmed();
        QString value = line.mid(colon + 1).trimmed();
        if (value.size() >= 2
            && ((value.startsWith(QLatin1Char('"')) && value.endsWith(QLatin1Char('"')))
                || (value.startsWith(QLatin1Char('\'')) && value.endsWith(QLatin1Char('\''))))) {
            value = value.mid(1, value.size() - 2);
        }
        if (key == QLatin1String("id"))
            info.id = value;
        else if (key == QLatin1String("version"))
            info.version = value;
        else if (key == QLatin1String("entranceAssembly"))
            info.entranceAssembly = value;
    }
    return info;
}

// 计算某个路径下所有待安装源文件的列表（仅顶层普通文件，按名称排序）。
// 排除：*.cipx（官方插件包，不装进插件目录）、*.pdb（调试符号）、
// .disabled（用户禁用标记，绝不能从源覆盖目标）、隐藏文件（Qt 过滤隐藏项）
// 以及临时文件 *.tmp-*。
QStringList listSourceFiles(const QString& sourceDir)
{
    QStringList names;
    if (sourceDir.isEmpty())
        return names;
    const QDir dir(sourceDir);
    const QFileInfoList entries =
        dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo& fi : entries) {
        const QString name = fi.fileName();
        if (name.endsWith(QStringLiteral(".cipx"), Qt::CaseInsensitive)
            || name.endsWith(QStringLiteral(".pdb"), Qt::CaseInsensitive)
            || name.endsWith(QStringLiteral(".disabled"), Qt::CaseInsensitive)
            || name.contains(QStringLiteral(".tmp-"))
            || name.startsWith(QLatin1Char('.'))) {
            continue;
        }
        names.append(name);
    }
    return names;
}

QString sha256File(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&f))
        return QString();
    return QString::fromLatin1(hash.result().toHex());
}

struct PluginSource {
    bool valid = false;
    QString dir;
    QString id;
    QString version;
    QString entranceAssembly;
    QString entrancePath;
    bool hasIcon = false;
};

// 读取 /proc/<pid>/cmdline（NUL 分隔的参数列表）
QStringList processCmdline(const QString& pid)
{
    QFile f(QStringLiteral("/proc/%1/cmdline").arg(pid));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QStringList args;
    const QList<QByteArray> raw = f.readAll().split('\0');
    for (const QByteArray& item : raw) {
        if (!item.isEmpty())
            args.append(QString::fromLocal8Bit(item));
    }
    return args;
}

// 读取 /proc/<pid>/cwd 指向路径
QString processCwdPath(const QString& pid)
{
    const QByteArray link = QFile::encodeName(QStringLiteral("/proc/%1/cwd").arg(pid));
    char buf[4096];
    const ssize_t n = ::readlink(link.constData(), buf, sizeof(buf) - 1);
    if (n <= 0)
        return QString();
    buf[n] = '\0';
    return QString::fromLocal8Bit(buf);
}

// 从进程命令行参数中提取 ClassIsland 启动器路径（支持 dotnet /path/ClassIsland.dll 方式），
// 无匹配参数时返回空。相对路径按进程 cwd 解析。
QString processClassIslandLauncherFromCmdline(const QString& pid)
{
    const QStringList args = processCmdline(pid);
    for (const QString& arg : args) {
        QString path = arg;
        if (path.isEmpty())
            continue;
        // 只认 basename 为 ClassIsland 或 ClassIsland.dll 的参数（兼容 dotnet 启动方式）
        const QString base = QFileInfo(path).fileName();
        const bool match =
            base.compare(QStringLiteral("ClassIsland"), Qt::CaseInsensitive) == 0
            || base.compare(QStringLiteral("ClassIsland.dll"), Qt::CaseInsensitive) == 0;
        if (!match)
            continue;
        if (!path.startsWith(QLatin1Char('/'))) {
            const QString cwd = processCwdPath(pid);
            if (!cwd.isEmpty())
                path = QDir(cwd).filePath(path);
        }
        return QDir::cleanPath(path);
    }
    return QString();
}

// 校验源目录：manifest.yml 存在且可读、id 匹配、入口 DLL 存在。
// icon.png 缺失仅警告（不阻断安装）。
PluginSource inspectSource(const QString& sourceDir)
{
    PluginSource src;
    if (sourceDir.isEmpty())
        return src;
    const QFileInfo dirInfo(sourceDir);
    if (!dirInfo.exists() || !dirInfo.isDir())
        return src;
    const QString manifestPath = QDir(sourceDir).filePath(QLatin1String(kManifestName));
    const ManifestInfo manifest = parseManifest(manifestPath);
    if (!manifest.present) {
        LP_DEBUG("COLLAB", "安装器：源目录缺少 manifest.yml：%s",
                 sourceDir.toUtf8().constData());
        return src;
    }
    if (manifest.id != QLatin1String(kPluginId)) {
        LP_DEBUG("COLLAB", "安装器：manifest.yml 的 id=%s 不符合预期 %s",
                 manifest.id.toUtf8().constData(), kPluginId);
        return src;
    }
    const QString assembly = manifest.entranceAssembly.isEmpty()
                                 ? QString::fromLatin1(kDefaultEntrance)
                                 : manifest.entranceAssembly;
    const QString entrancePath = QDir(sourceDir).filePath(assembly);
    if (!QFileInfo::exists(entrancePath)) {
        LP_DEBUG("COLLAB", "安装器：源目录缺少入口 DLL：%s",
                 entrancePath.toUtf8().constData());
        return src;
    }
    src.valid = true;
    src.dir = sourceDir;
    src.id = manifest.id;
    src.version = manifest.version;
    src.entranceAssembly = assembly;
    src.entrancePath = entrancePath;
    src.hasIcon = QFileInfo::exists(QDir(sourceDir).filePath(QStringLiteral("icon.png")));
    if (!src.hasIcon) {
        LP_DEBUG("COLLAB", "安装器：源目录缺少 icon.png（不阻断安装）：%s",
                 sourceDir.toUtf8().constData());
    }
    return src;
}

// 源目录优先级：环境变量（非空且有效）> ../classisland-plugin
// > /usr/lib/loongpen/classisland-plugin > 可执行文件同目录 classisland-plugin。
// 取第一个包含有效插件清单与入口 DLL 的目录。
QString resolvePluginSource()
{
    const QString fromEnv = qEnvironmentVariable("LOONGPEN_CLASSISLAND_PLUGIN_SOURCE");
    if (!fromEnv.isEmpty()) {
        if (inspectSource(fromEnv).valid)
            return fromEnv;
        LP_DEBUG("COLLAB", "安装器：环境变量指定的插件源无效：%s",
                 fromEnv.toUtf8().constData());
    }

    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        QDir::cleanPath(appDir + QStringLiteral("/../classisland-plugin")),
        QStringLiteral("/usr/lib/loongpen/classisland-plugin"),
        QDir::cleanPath(appDir + QStringLiteral("/classisland-plugin")),
    };
    for (const QString& dir : candidates) {
        if (inspectSource(dir).valid)
            return dir;
    }
    return QString();
}

// 源文件内容摘要：所有源文件按相对路径排序，对“相对路径 + 文件 SHA-256”再取 SHA-256。
QString sourceDigest(const QString& sourceDir)
{
    const QStringList names = listSourceFiles(sourceDir);
    if (names.isEmpty())
        return QString();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for (const QString& name : names) {
        const QString fileHash = sha256File(QDir(sourceDir).filePath(name));
        if (fileHash.isEmpty())
            return QString();
        hash.addData(name.toUtf8());
        hash.addData("\n");
        hash.addData(fileHash.toUtf8());
        hash.addData("\n");
    }
    return QString::fromLatin1(hash.result().toHex());
}

// 指纹文件路径：$XDG_DATA_HOME/loongpen/...，未设时 ~/.local/share/loongpen/...
QString statePath()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (base.isEmpty()) {
        const QString home = QDir::homePath();
        if (home.isEmpty())
            return QString();
        base = home + QStringLiteral("/.local/share");
    }
    return QDir(base).filePath(QLatin1String(kStateDirName) + QLatin1Char('/')
                               + QLatin1String(kStateFileName));
}

struct InstallState {
    QString sourceDigest;
    QString version;
    QString targetDir;
    QString installedAt;
};

InstallState readInstallState(const QString& path)
{
    InstallState state;
    if (path.isEmpty())
        return state;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return state;
    const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
    for (QString line : lines) {
        line.remove(QLatin1Char('\r'));
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        const QString key = line.left(eq).trimmed();
        const QString value = line.mid(eq + 1).trimmed();
        if (key == QLatin1String("sourceDigest"))
            state.sourceDigest = value;
        else if (key == QLatin1String("version"))
            state.version = value;
        else if (key == QLatin1String("targetDir"))
            state.targetDir = value;
        else if (key == QLatin1String("installedAt"))
            state.installedAt = value;
    }
    return state;
}

void writeInstallState(const QString& path, const InstallState& state)
{
    if (path.isEmpty())
        return;
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        LP_DEBUG("COLLAB", "安装器：安装指纹写入失败（忽略）：%s：%s",
                 path.toUtf8().constData(), out.errorString().toUtf8().constData());
        return;
    }
    const QString text =
        QStringLiteral("sourceDigest=%1\nversion=%2\ntargetDir=%3\ninstalledAt=%4\n")
            .arg(state.sourceDigest, state.version, state.targetDir, state.installedAt);
    out.write(text.toUtf8());
    if (!out.commit()) {
        LP_DEBUG("COLLAB", "安装器：安装指纹提交失败（忽略）：%s：%s",
                 path.toUtf8().constData(), out.errorString().toUtf8().constData());
    }
}

// —— /proc 探测辅助（不创建任何目录）——

// /proc/<pid>/comm 或 exe basename 是否为 ClassIsland（忽略大小写）；排除自身。
bool isClassIslandProcessName(const QString& name)
{
    return name.compare(QStringLiteral("ClassIsland"), Qt::CaseInsensitive) == 0;
}

// 读取 /proc/<pid>/exe 指向的可执行文件路径
QString processExePath(const QString& pid)
{
    const QByteArray link = QFile::encodeName(QStringLiteral("/proc/%1/exe").arg(pid));
    char buf[4096];
    const ssize_t n = ::readlink(link.constData(), buf, sizeof(buf) - 1);
    if (n <= 0)
        return QString();
    buf[n] = '\0';
    return QString::fromLocal8Bit(buf);
}

// 读取 /proc/<pid>/environ 中的指定环境变量（未设置返回空）
QString processEnvValue(const QString& pid, const char* key)
{
    QFile f(QStringLiteral("/proc/%1/environ").arg(pid));
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    const QList<QByteArray> entries = f.readAll().split('\0');
    const QByteArray prefix = QByteArray(key) + '=';
    for (const QByteArray& entry : entries) {
        if (entry.startsWith(prefix))
            return QString::fromLocal8Bit(entry.mid(prefix.size()));
    }
    return QString();
}

QStringList listProcessIds()
{
    QStringList pids;
    const QDir proc(QStringLiteral("/proc"));
    if (!proc.exists())
        return pids;
    const QFileInfoList entries =
        proc.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo& fi : entries) {
        bool ok = false;
        fi.fileName().toLongLong(&ok);
        if (ok)
            pids.append(fi.fileName());
    }
    return pids;
}

bool isClassIslandRunning()
{
    if (!QDir(QStringLiteral("/proc")).exists())
        return false;
    const qint64 self = static_cast<qint64>(::getpid());
    const QStringList pids = listProcessIds();
    for (const QString& pid : pids) {
        bool ok = false;
        if (pid.toLongLong(&ok) == self)
            continue;
        QFile comm(QStringLiteral("/proc/%1/comm").arg(pid));
        if (comm.open(QIODevice::ReadOnly)) {
            const QString name = QString::fromLocal8Bit(comm.readAll()).trimmed();
            if (isClassIslandProcessName(name))
                return true;
        }
        const QString exe = processExePath(pid);
        if (!exe.isEmpty()) {
            // 文件夹版：<包根>/ClassIsland 或 <包根>/ClassIsland.dll 启动器
            const QString base = QFileInfo(exe).fileName();
            if (isClassIslandProcessName(base))
                return true;
        }
        // 兼容 `dotnet /path/ClassIsland.dll` 等由解释器启动的部署方式
        if (!processClassIslandLauncherFromCmdline(pid).isEmpty())
            return true;
    }
    return false;
}

// 运行中的 ClassIsland 进程（文件夹版）推算 <包根>/data：
//   1) 进程环境变量 ClassIsland_PackageRoot 直接指定 <包根>（与 ClassIsland 本体判定优先级一致）；
//   2) exe 位于 <包根>/bin/... 或 <包根>/app/... 时，本体 packagingRoot = exeDir/..，
//      取 <包根>/data（即 exeDir/../data）；
//   3) exe 直接位于 <包根>/ClassIsland 时兼容取 <包根>/data（exeDir/data）。
// 要求目录实际存在才返回。
QString packageRootDataDir()
{
    if (!QDir(QStringLiteral("/proc")).exists())
        return QString();
    const qint64 self = static_cast<qint64>(::getpid());
    const QStringList pids = listProcessIds();
    for (const QString& pid : pids) {
        bool ok = false;
        if (pid.toLongLong(&ok) == self)
            continue;

        QString exe = processExePath(pid);
        // 去掉 AppArmor/挂载命名空间附加的 " (deleted)" 后缀
        if (exe.endsWith(QStringLiteral(" (deleted)")))
            exe.chop(10);
        const QString exeBase = QFileInfo(exe).fileName();
        bool looksLikeClassIsland =
            !exe.isEmpty()
            && (isClassIslandProcessName(exeBase)
                || exeBase.compare(QStringLiteral("ClassIsland.dll"),
                                   Qt::CaseInsensitive) == 0);
        if (!looksLikeClassIsland) {
            // dotnet /path/ClassIsland.dll：以实际 ClassIsland 程序集路径推算包根
            const QString launcher = processClassIslandLauncherFromCmdline(pid);
            if (!launcher.isEmpty()) {
                exe = launcher;
                looksLikeClassIsland = true;
            }
        }
        const QString envRoot = processEnvValue(pid, "ClassIsland_PackageRoot");
        if (!looksLikeClassIsland && envRoot.isEmpty())
            continue;

        QStringList candidates;
        auto addCandidate = [&candidates](const QString& root) {
            if (root.isEmpty())
                return;
            const QString dataDir =
                QDir::cleanPath(QDir(root).filePath(QStringLiteral("data")));
            if (!candidates.contains(dataDir))
                candidates.append(dataDir);
        };
        if (!envRoot.isEmpty())
            addCandidate(envRoot);
        if (!exe.isEmpty()) {
            const QDir exeDir = QFileInfo(exe).absoluteDir();
            addCandidate(QDir::cleanPath(exeDir.absolutePath() + QStringLiteral("/..")));
            addCandidate(exeDir.absolutePath());
        }
        for (const QString& dataDir : candidates) {
            if (QFileInfo(dataDir).isDir())
                return dataDir;
        }
    }
    return QString();
}

bool isExistingDir(const QString& path)
{
    return !path.isEmpty() && QFileInfo(path).isDir();
}

// 自动探测 ClassIsland 数据目录（优先级见头文件注释），未检测到返回空。
QString detectDataDirImpl()
{
    // 1) 环境变量覆盖（测试/现场）
    const QString fromEnv = qEnvironmentVariable("CLASSISLAND_DATA_DIR");
    if (isExistingDir(fromEnv))
        return fromEnv;

    // 2) 手选配置 ~/.config/loongpen/classisland.ini 的 install/dataDir
    const QString manual = manualClassIslandDataDir();
    if (isExistingDir(manual))
        return manual;

    // 3) + 5) 运行中 ClassIsland 进程推算的文件夹版 <包根>/data
    const QString fromProc = packageRootDataDir();
    if (isExistingDir(fromProc))
        return fromProc;

    // 4) 安装包/AppImage/deb 版常见用户数据目录 $XDG_CONFIG_HOME/ClassIsland/Data
    QString configHome = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (configHome.isEmpty())
        configHome = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    if (configHome.isEmpty()) {
        QString home = QDir::homePath();
        if (home.isEmpty())
            home = qEnvironmentVariable("HOME");
        if (!home.isEmpty())
            configHome = home + QStringLiteral("/.config");
    }
    if (!configHome.isEmpty()) {
        const QString packaged =
            QDir(configHome).filePath(QStringLiteral("ClassIsland/Data"));
        if (isExistingDir(packaged))
            return packaged;
    }
    return QString();
}

// —— 权限与原子写入辅助（参考 WpsAddonInstaller）——

// 失败是否由权限不足引起：直接探测权限位，不依赖 Qt 对 EACCES 的粗糙归类。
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

// 原子写入：先写同目录临时文件 .<name>.tmp-<pid> 再 rename 覆盖目标。
bool writeFileAtomically(const QString& path, const QByteArray& data, QString* error,
                         bool* permissionIssue)
{
    const QFileInfo fi(path);
    const QString tmpPath =
        fi.absolutePath() + QLatin1Char('/') + QLatin1Char('.') + fi.fileName()
        + QStringLiteral(".tmp-%1").arg(static_cast<qint64>(::getpid()));

    QFile out(tmpPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        *error = QStringLiteral("无法写入 %1：%2").arg(path, out.errorString());
        if (permissionIssue && writeDenied(path))
            *permissionIssue = true;
        return false;
    }
    const bool wrote = (out.write(data) == data.size());
    out.flush();
    const bool closedOk = wrote && (out.error() == QFileDevice::NoError);
    out.close();
    if (!closedOk) {
        QFile::remove(tmpPath);
        *error = QStringLiteral("写入 %1 失败").arg(path);
        if (permissionIssue && writeDenied(path))
            *permissionIssue = true;
        return false;
    }
    QFile::setPermissions(tmpPath,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner
                              | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    // rename 覆盖已存在目标（与 QSaveFile 相同的原子替换语义）
    if (::rename(QFile::encodeName(tmpPath).constData(),
                 QFile::encodeName(path).constData()) != 0) {
        const int err = errno;
        QFile::remove(tmpPath);
        *error = QStringLiteral("替换 %1 失败：%2")
                     .arg(path, QString::fromLocal8Bit(::strerror(err)));
        if (permissionIssue
            && (err == EACCES || err == EPERM || err == EROFS || writeDenied(path))) {
            *permissionIssue = true;
        }
        return false;
    }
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

// 清理目标目录中不属于源文件集合的旧文件（保留 .disabled 与临时 .disabled）。
void cleanupExtraneousFiles(const QString& destDir, const QStringList& sourceNames)
{
    const QDir dir(destDir);
    const QFileInfoList entries =
        dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo& fi : entries) {
        const QString name = fi.fileName();
        if (sourceNames.contains(name))
            continue;
        if (name.contains(QStringLiteral(".disabled"), Qt::CaseInsensitive))
            continue;
        QFile::remove(fi.absoluteFilePath());
    }
}

// 路径本身是否为符号链接（含指向不存在目标的悬空链接）
bool isSymlinkPath(const QString& path)
{
    struct stat st {};
    return ::lstat(QFile::encodeName(path).constData(), &st) == 0 && S_ISLNK(st.st_mode);
}

// 目标目录安全校验：
//   - 目标路径是符号链接 → 拒绝（避免穿透链接改写其它目录）；
//   - 已有 manifest.yml 且 id 不是 loongpen.coursecollab → 拒绝覆盖；
//   - 无 manifest.yml 且目录非空（非本插件结构）→ 拒绝覆盖；
//   - 目录不存在 / 空目录 / 本插件目录 → 允许。
bool validateTargetDir(const QString& destDir, QString* error)
{
    const QFileInfo fi(destDir);
    if (isSymlinkPath(destDir)) {
        *error = QStringLiteral("目标路径是符号链接，拒绝覆盖：%1").arg(destDir);
        return false;
    }
    if (!fi.exists())
        return true;
    if (!fi.isDir()) {
        *error = QStringLiteral("目标路径已存在且不是目录：%1").arg(destDir);
        return false;
    }
    const QString manifestPath = QDir(destDir).filePath(QLatin1String(kManifestName));
    if (QFileInfo::exists(manifestPath)) {
        const ManifestInfo manifest = parseManifest(manifestPath);
        if (manifest.id != QLatin1String(kPluginId)) {
            *error = QStringLiteral("目标目录已存在其它插件（manifest.yml id=%1），"
                                    "拒绝覆盖：%2")
                         .arg(manifest.id.isEmpty() ? QStringLiteral("未知") : manifest.id,
                              destDir);
            return false;
        }
        return true;
    }
    // 无 manifest.yml：空目录视为可接管；非空目录视为其它内容，拒绝覆盖
    const QDir dir(destDir);
    const QFileInfoList entries =
        dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name);
    if (!entries.isEmpty()) {
        *error = QStringLiteral("目标目录非空且不是本插件结构（缺少 manifest.yml），"
                                "拒绝覆盖：%1")
                     .arg(destDir);
        return false;
    }
    return true;
}

// 强制重装前的清理：删除目标目录内除 .disabled（含临时 .disabled）外的全部条目。
bool clearPluginDirKeepDisabled(const QString& destDir, QString* error, bool* permissionIssue)
{
    const QDir dir(destDir);
    const QFileInfoList entries =
        dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
                          QDir::Name);
    for (const QFileInfo& fi : entries) {
        const QString name = fi.fileName();
        if (name.contains(QStringLiteral(".disabled"), Qt::CaseInsensitive))
            continue;
        bool removed = false;
        if (fi.isDir() && !fi.isSymLink())
            removed = QDir(fi.absoluteFilePath()).removeRecursively();
        else
            removed = QFile::remove(fi.absoluteFilePath());
        if (!removed) {
            *error = QStringLiteral("无法清理旧插件文件：%1").arg(fi.absoluteFilePath());
            if (permissionIssue)
                *permissionIssue = writeDenied(fi.absoluteFilePath());
            return false;
        }
    }
    return true;
}

// 安装实现。force=true 用于设置页“重新安装”：忽略指纹，清理旧文件后按源重建
// （保留 .disabled）。
CollabPluginInstallResult installImpl(const QString& sourceDir, const QString& dataRoot,
                                      bool force)
{
    CollabPluginInstallResult result;

    const PluginSource src = inspectSource(sourceDir);
    if (!src.valid) {
        result.state = CollabPluginInstallResult::State::NoSource;
        result.message = QStringLiteral("未找到有效的 ClassIsland 插件源"
                                        "（manifest.yml / 入口 DLL）：%1")
                             .arg(sourceDir);
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }
    result.version = src.version;
    result.classIslandRunning = isClassIslandRunning();

    const QString root = dataRoot.isEmpty() ? detectDataDirImpl() : dataRoot;
    if (root.isEmpty()) {
        result.state = CollabPluginInstallResult::State::NoClassIsland;
        result.message = QStringLiteral("未检测到 ClassIsland 数据目录，跳过插件安装");
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }
    if (!QFileInfo(root).isDir()) {
        result.state = CollabPluginInstallResult::State::Failed;
        result.message = QStringLiteral("ClassIsland 数据目录不存在：%1").arg(root);
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }

    const QString pluginsDir = QDir(root).filePath(QStringLiteral("Plugins"));
    const QString destDir = QDir(pluginsDir).filePath(QString::fromLatin1(kPluginId));
    result.targetPath = destDir;

    QString targetError;
    if (!validateTargetDir(destDir, &targetError)) {
        result.state = CollabPluginInstallResult::State::Failed;
        result.message = targetError;
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }

    const QStringList sourceNames = listSourceFiles(src.dir);
    const QString digest = sourceDigest(src.dir);
    if (digest.isEmpty()) {
        result.state = CollabPluginInstallResult::State::Failed;
        result.message = QStringLiteral("无法计算插件源文件摘要：%1").arg(src.dir);
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }

    const QString stateFile = statePath();
    const InstallState oldState = readInstallState(stateFile);

    const bool destExisted = QFileInfo(destDir).isDir()
        && !QDir(destDir)
                .entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden)
                .isEmpty();

    if (!force && destExisted && oldState.sourceDigest == digest
        && oldState.version == src.version && oldState.targetDir == destDir) {
        // 指纹命中：再逐文件校验目标内容与源一致 → 一个字节都不写
        bool allMatch = true;
        for (const QString& name : sourceNames) {
            const QString srcHash = sha256File(QDir(src.dir).filePath(name));
            const QString dstHash = sha256File(QDir(destDir).filePath(name));
            if (srcHash.isEmpty() || dstHash != srcHash) {
                allMatch = false;
                break;
            }
        }
        if (allMatch) {
            result.state = CollabPluginInstallResult::State::AlreadyInstalled;
            result.message =
                QStringLiteral("ClassIsland 插件已是最新：%1").arg(destDir);
            LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
            return result;
        }
    }

    // 内容/版本升级 → Updated；其余目标已存在但需要改写的情况 → Repaired
    const bool upgrade = !oldState.sourceDigest.isEmpty()
        && (oldState.sourceDigest != digest || oldState.version != src.version);

    if (force) {
        if (destExisted) {
            QString error;
            if (!clearPluginDirKeepDisabled(destDir, &error, &result.permissionIssue)) {
                result.state = CollabPluginInstallResult::State::Failed;
                result.message = error;
                LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
                return result;
            }
        }
    }

    if (!QDir().mkpath(destDir)) {
        result.state = CollabPluginInstallResult::State::Failed;
        result.message = QStringLiteral("无法创建插件目录：%1").arg(destDir);
        result.permissionIssue = blockedByReadOnlyAncestor(destDir);
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }

    for (const QString& name : sourceNames) {
        bool changed = false;
        QString error;
        if (!installFileIfChanged(QDir(src.dir).filePath(name),
                                  QDir(destDir).filePath(name), &changed, &error,
                                  &result.permissionIssue)) {
            result.state = CollabPluginInstallResult::State::Failed;
            result.message = error;
            LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
            return result;
        }
    }
    // 清理目标中不属于源文件集合的旧文件（保留 .disabled）
    cleanupExtraneousFiles(destDir, sourceNames);

    const QString now = QDateTime::currentDateTime().toString(Qt::ISODate);
    writeInstallState(stateFile,
                      InstallState{digest, src.version, destDir, now});

    if (force) {
        result.state = CollabPluginInstallResult::State::Reinstalled;
        result.message = QStringLiteral("已重新安装 ClassIsland 插件：%1").arg(destDir);
    } else if (!destExisted) {
        result.state = CollabPluginInstallResult::State::Installed;
        result.message = QStringLiteral("已安装 ClassIsland 插件：%1").arg(destDir);
    } else if (upgrade) {
        result.state = CollabPluginInstallResult::State::Updated;
        result.message = QStringLiteral("已更新 ClassIsland 插件：%1").arg(destDir);
    } else {
        result.state = CollabPluginInstallResult::State::Repaired;
        result.message = QStringLiteral("已修复 ClassIsland 插件：%1").arg(destDir);
    }
    if (result.classIslandRunning) {
        result.message += QStringLiteral("（检测到 ClassIsland 正在运行，重启 ClassIsland 后生效）");
    }
    LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
    return result;
}

// 只读探测实现：绝不创建目录、写文件或改指纹。
CollabPluginInstallResult probeImpl(const QString& sourceDir, const QString& dataRoot)
{
    CollabPluginInstallResult result;

    const PluginSource src = inspectSource(sourceDir);
    if (!src.valid) {
        result.state = CollabPluginInstallResult::State::NoSource;
        result.message = QStringLiteral("未找到有效的 ClassIsland 插件源"
                                        "（manifest.yml / 入口 DLL）：%1")
                             .arg(sourceDir);
        return result;
    }
    result.version = src.version;
    result.classIslandRunning = isClassIslandRunning();

    const QString root = dataRoot.isEmpty() ? detectDataDirImpl() : dataRoot;
    if (root.isEmpty()) {
        result.state = CollabPluginInstallResult::State::NoClassIsland;
        result.message = QStringLiteral("未检测到 ClassIsland 数据目录");
        return result;
    }
    if (!QFileInfo(root).isDir()) {
        result.state = CollabPluginInstallResult::State::Failed;
        result.message = QStringLiteral("ClassIsland 数据目录不存在：%1").arg(root);
        return result;
    }

    const QString destDir = QDir(root).filePath(
        QStringLiteral("Plugins/%1").arg(QLatin1String(kPluginId)));
    result.targetPath = destDir;

    QString targetError;
    if (!validateTargetDir(destDir, &targetError)) {
        result.state = CollabPluginInstallResult::State::Failed;
        result.message = targetError;
        return result;
    }

    const bool destExisted = QFileInfo(destDir).isDir()
        && !QDir(destDir)
                .entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden)
                .isEmpty();
    if (!destExisted) {
        result.state = CollabPluginInstallResult::State::NotInstalled;
        result.message = QStringLiteral(
            "尚未安装 ClassIsland 插件，可点击“重新安装插件”手动安装");
        return result;
    }

    const QStringList sourceNames = listSourceFiles(src.dir);
    for (const QString& name : sourceNames) {
        const QString srcHash = sha256File(QDir(src.dir).filePath(name));
        const QString dstHash = sha256File(QDir(destDir).filePath(name));
        if (srcHash.isEmpty() || dstHash != srcHash) {
            result.state = CollabPluginInstallResult::State::Outdated;
            result.message = QStringLiteral(
                "已检测到 ClassIsland 插件，但文件不是最新版本，可点击“自动检测”或“重新安装插件”更新");
            return result;
        }
    }

    result.state = CollabPluginInstallResult::State::AlreadyInstalled;
    result.message = QStringLiteral("ClassIsland 插件已安装且为最新版本：%1").arg(destDir);
    return result;
}

// 卸载实现：仅删除插件目录与安装指纹；绝不触碰 ClassIsland 插件配置目录
// （如 course-profiles.json）与其它插件目录。
CollabPluginInstallResult uninstallImpl(const QString& dataRoot)
{
    CollabPluginInstallResult result;
    result.classIslandRunning = isClassIslandRunning();

    const QString root = dataRoot.isEmpty() ? detectDataDirImpl() : dataRoot;
    if (root.isEmpty() || !QFileInfo(root).isDir()) {
        result.state = CollabPluginInstallResult::State::NoClassIsland;
        result.message = QStringLiteral("未检测到 ClassIsland 数据目录，无法卸载插件");
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }

    const QString destDir = QDir(root).filePath(
        QStringLiteral("Plugins/%1").arg(QLatin1String(kPluginId)));
    result.targetPath = destDir;
    const QString stateFile = statePath();

    const bool dirExists = QFileInfo::exists(destDir);
    const bool linkPresent = isSymlinkPath(destDir);
    const bool hasState = !stateFile.isEmpty() && QFileInfo::exists(stateFile);
    const InstallState oldState = readInstallState(stateFile);
    const bool stateBelongsHere = hasState
        && (oldState.targetDir.isEmpty()
            || QDir::cleanPath(oldState.targetDir) == QDir::cleanPath(destDir));
    if (!dirExists && !linkPresent && !stateBelongsHere) {
        result.state = CollabPluginInstallResult::State::NotInstalled;
        result.message = QStringLiteral("未检测到已安装的 ClassIsland 插件");
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }
    if (linkPresent) {
        result.state = CollabPluginInstallResult::State::Failed;
        result.message = QStringLiteral("目标路径是符号链接，拒绝卸载：%1").arg(destDir);
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }

    if (dirExists) {
        const QFileInfo destInfo(destDir);
        if (!destInfo.isDir()) {
            result.state = CollabPluginInstallResult::State::Failed;
            result.message = QStringLiteral("目标路径不是目录，无法卸载：%1").arg(destDir);
            LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
            return result;
        }
        // 目标目录落入其它插件目录时拒绝删除（与安装器 validateTargetDir 的安全约定一致）
        const QString manifestPath = QDir(destDir).filePath(QLatin1String(kManifestName));
        if (QFileInfo::exists(manifestPath)) {
            const ManifestInfo manifest = parseManifest(manifestPath);
            if (!manifest.present || manifest.id != QLatin1String(kPluginId)) {
                result.state = CollabPluginInstallResult::State::Failed;
                result.message =
                    QStringLiteral("目标目录属于其它插件（manifest.yml id=%1），拒绝卸载：%2")
                        .arg(manifest.id.isEmpty() ? QStringLiteral("未知") : manifest.id,
                             destDir);
                LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
                return result;
            }
        }
        if (!QDir(destDir).removeRecursively()) {
            result.state = CollabPluginInstallResult::State::Failed;
            result.message = QStringLiteral("无法删除插件目录：%1").arg(destDir);
            result.permissionIssue = blockedByReadOnlyAncestor(destDir);
            LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
            return result;
        }
    }
    if (hasState && (stateBelongsHere || dirExists))
        QFile::remove(stateFile);

    result.state = CollabPluginInstallResult::State::Uninstalled;
    result.message = QStringLiteral("已卸载 ClassIsland 插件（保留插件配置）");
    if (result.classIslandRunning) {
        result.message += QStringLiteral("，重启 ClassIsland 后生效");
    }
    LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
    return result;
}

} // namespace

// ============================================================================
// 公共 API
// ============================================================================

QString manualClassIslandDataDir()
{
    QSettings store(QSettings::IniFormat, QSettings::UserScope,
                    QStringLiteral("loongpen"), QStringLiteral("classisland"));
    return store.value(QStringLiteral("install/dataDir")).toString().trimmed();
}

void setManualClassIslandDataDir(const QString& dataDir)
{
    QSettings store(QSettings::IniFormat, QSettings::UserScope,
                    QStringLiteral("loongpen"), QStringLiteral("classisland"));
    store.setValue(QStringLiteral("install/dataDir"), dataDir);
    store.sync();
}

void clearManualClassIslandDataDir()
{
    QSettings store(QSettings::IniFormat, QSettings::UserScope,
                    QStringLiteral("loongpen"), QStringLiteral("classisland"));
    store.remove(QStringLiteral("install/dataDir"));
    store.sync();
}

QString detectClassIslandDataDir()
{
    return detectDataDirImpl();
}

CollabPluginInstallResult ensureClassIslandPluginInstalled()
{
    CollabPluginInstallResult result;
    // 以 root 运行（sudo/图形安装器）：HOME=/root，装到 /root 对桌面用户无效
    if (::geteuid() == 0) {
        result.state = CollabPluginInstallResult::State::SkippedRoot;
        result.message = QStringLiteral(
            "以 root 运行，跳过 ClassIsland 插件安装（请用桌面用户直接启动 loongpen）");
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }

    const QString source = resolvePluginSource();
    if (source.isEmpty()) {
        result.state = CollabPluginInstallResult::State::NoSource;
        result.message = QStringLiteral("未找到 ClassIsland 插件发布目录");
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }
    return installImpl(source, QString(), /*force=*/false);
}

CollabPluginInstallResult ensureClassIslandPluginInstalled(const QString& sourceDir,
                                                           const QString& dataRoot)
{
    return installImpl(sourceDir, dataRoot, /*force=*/false);
}

CollabPluginInstallResult inspectClassIslandPluginStatus()
{
    CollabPluginInstallResult result;
    if (::geteuid() == 0) {
        result.state = CollabPluginInstallResult::State::SkippedRoot;
        result.message = QStringLiteral(
            "以 root 运行，跳过 ClassIsland 插件检测（请用桌面用户直接启动 loongpen）");
        return result;
    }

    const QString source = resolvePluginSource();
    if (source.isEmpty()) {
        result.state = CollabPluginInstallResult::State::NoSource;
        result.message = QStringLiteral("未找到 ClassIsland 插件发布目录");
        return result;
    }
    return probeImpl(source, QString());
}

CollabPluginInstallResult inspectClassIslandPluginStatus(const QString& sourceDir,
                                                         const QString& dataRoot)
{
    return probeImpl(sourceDir, dataRoot);
}

CollabPluginInstallResult reinstallClassIslandPlugin(const QString& sourceDir,
                                                     const QString& dataRoot)
{
    return installImpl(sourceDir, dataRoot, /*force=*/true);
}

CollabPluginInstallResult reinstallClassIslandPlugin()
{
    CollabPluginInstallResult result;
    if (::geteuid() == 0) {
        result.state = CollabPluginInstallResult::State::SkippedRoot;
        result.message = QStringLiteral(
            "以 root 运行，跳过 ClassIsland 插件安装（请用桌面用户直接启动 loongpen）");
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }

    const QString source = resolvePluginSource();
    if (source.isEmpty()) {
        result.state = CollabPluginInstallResult::State::NoSource;
        result.message = QStringLiteral("未找到 ClassIsland 插件发布目录，无法重新安装");
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }
    return installImpl(source, QString(), /*force=*/true);
}

CollabPluginInstallResult uninstallClassIslandPlugin(const QString& dataRoot)
{
    return uninstallImpl(dataRoot);
}

CollabPluginInstallResult uninstallClassIslandPlugin()
{
    CollabPluginInstallResult result;
    if (::geteuid() == 0) {
        result.state = CollabPluginInstallResult::State::SkippedRoot;
        result.message = QStringLiteral(
            "以 root 运行，跳过 ClassIsland 插件卸载（插件位于桌面用户目录）");
        LP_DEBUG("COLLAB", "安装器：%s", qPrintable(result.message));
        return result;
    }
    return uninstallImpl(QString());
}

} // namespace lp
