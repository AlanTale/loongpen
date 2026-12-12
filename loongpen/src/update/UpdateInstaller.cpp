// ============================================================================
// UpdateInstaller.cpp —— 授权安装
// ============================================================================

#include "update/UpdateInstaller.h"

#include "common/DebugLog.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>

#include <unistd.h>

namespace lp {

namespace {

const char* kHelperPath = "/usr/lib/loongpen/loongpen-updater";
constexpr int kHandedOffToSoftwareCenter = 4;

QString stagingDir()
{
    return QStringLiteral("/var/tmp/loongpen-update/%1").arg(::getuid());
}

QString exitCodeMessage(int code)
{
    switch (code) {
    case 0:   return QStringLiteral("更新已安装");
    case 1:   return QStringLiteral("安装失败（dpkg 返回错误）");
    case 2:   return QStringLiteral("安装包校验失败");
    case 3:   return QStringLiteral("更新包异常");
    case 126: return QStringLiteral("已取消授权");
    case 127: return QStringLiteral("更新组件缺失");
    default:  return QStringLiteral("安装失败（退出码 %1）").arg(code);
    }
}

} // namespace

UpdateInstaller::UpdateInstaller(QObject* parent)
    : QObject(parent)
{
}

void UpdateInstaller::install(const QString& debPath, const QString& sha256,
                              const QString& sudoPassword)
{
    if (m_proc) {
        emit finished(3, QStringLiteral("已有安装任务在进行"));
        return;
    }
    if (!QFile::exists(kHelperPath)) {
        emit finished(127, exitCodeMessage(127));
        return;
    }

    // 有配置密码时用 sudo -S 自动授权；否则走 pkexec 弹系统授权框
    const bool useSudo = !sudoPassword.isEmpty();
    QString program;
    if (useSudo) {
        program = QStandardPaths::findExecutable(QStringLiteral("sudo"));
        if (program.isEmpty()) {
            emit finished(127, QStringLiteral("未找到 sudo（无法使用配置密码安装）"));
            return;
        }
    } else {
        program = QStandardPaths::findExecutable(QStringLiteral("pkexec"));
        if (program.isEmpty()) {
            emit finished(127, QStringLiteral("未找到 pkexec（polkit 未安装）"));
            return;
        }
    }

    const QString dir = stagingDir();
    if (!QDir().mkpath(dir)) {
        emit finished(3, QStringLiteral("无法创建安装暂存目录"));
        return;
    }
    QFile::setPermissions(dir, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                  | QFileDevice::ExeOwner);

    const QString staged = dir + QLatin1Char('/') + QFileInfo(debPath).fileName();
    QFile::remove(staged);
    if (!QFile::copy(debPath, staged)) {
        emit finished(3, QStringLiteral("无法复制安装包到暂存目录"));
        return;
    }
    QFile::setPermissions(staged, QFileDevice::ReadOwner | QFileDevice::WriteOwner);

    LP_DEBUG("UPDATE", "event=install start file=%s auth=%s",
             staged.toUtf8().constData(), useSudo ? "sudo" : "pkexec");

    m_proc = new QProcess(this);
    m_proc->setProcessChannelMode(QProcess::MergedChannels);
    if (useSudo) {
        // 固定英文输出，便于区分密码错误 / 无 sudo 权限 / 无终端
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
        m_proc->setProcessEnvironment(env);
    }
    connect(m_proc, &QProcess::started, this, [this, useSudo, sudoPassword]() {
        if (!useSudo || !m_proc)
            return;
        QByteArray pw = sudoPassword.toUtf8();
        m_proc->write(pw);
        m_proc->write("\n");
        pw.fill('\0');
        m_proc->closeWriteChannel();
    });
    connect(m_proc, &QProcess::errorOccurred, this, [this, staged](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            QProcess* proc = m_proc;
            m_proc = nullptr;
            proc->deleteLater();
            QFile::remove(staged);
            report(127, exitCodeMessage(127));
        }
    });
    connect(m_proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, staged, useSudo](int code, QProcess::ExitStatus status) {
                if (!m_proc)
                    return;   // FailedToStart 已处理并回报
                QProcess* proc = m_proc;
                m_proc = nullptr;
                QString detail;
                if (proc) {
                    detail = QString::fromLocal8Bit(proc->readAll()).trimmed();
                    if (detail.size() > 600)
                        detail = detail.right(600);
                    proc->deleteLater();
                }
                QFile::remove(staged);   // 暂存副本只在本次安装期间需要
                if (status == QProcess::CrashExit) {
                    report(1, QStringLiteral("安装进程异常退出"));
                } else if (useSudo && code == 1) {
                    const QString lower = detail.toLower();
                    if (lower.contains(QStringLiteral("incorrect password"))
                        || lower.contains(QStringLiteral("sorry, try again"))
                        || lower.contains(QStringLiteral("no password was provided"))) {
                        report(126, QStringLiteral("管理员密码错误（请检查 update.ini）"));
                    } else if (lower.contains(QStringLiteral("not in the sudoers"))
                               || lower.contains(QStringLiteral("not allowed to execute"))) {
                        report(126, QStringLiteral("当前用户无 sudo 权限"));
                    } else if (lower.contains(QStringLiteral("no tty present"))
                               || lower.contains(QStringLiteral("askpass"))) {
                        report(126, QStringLiteral("sudo 需要终端或 askpass 程序"));
                    } else {
                        report(code, exitCodeMessage(code));
                    }
                } else {
                    report(code, exitCodeMessage(code));
                }
                if (!detail.isEmpty())
                    LP_DEBUG("UPDATE", "event=install detail=%s",
                             detail.toUtf8().constData());
            });

    QStringList args;
    if (useSudo)
        args << QStringLiteral("-S") << QStringLiteral("-p") << QString()
             << QString::fromLatin1(kHelperPath) << staged << sha256;
    else
        args << QString::fromLatin1(kHelperPath) << staged << sha256;
    m_proc->start(program, args);
}

void UpdateInstaller::installViaSoftwareCenter(const QString& debPath)
{
    if (!QFile::exists(debPath)) {
        emit finished(3, QStringLiteral("安装包不存在"));
        return;
    }
    LP_DEBUG("UPDATE", "event=install mode=software-center");
    // 不走 QDesktopServices（QtGui 依赖）：直接拉起 xdg-open，结果不可知
    const bool launched = QProcess::startDetached(QStringLiteral("xdg-open"),
                                                  { debPath });
    if (!launched) {
        emit finished(3, QStringLiteral("无法打开系统安装器"));
        return;
    }
    report(kHandedOffToSoftwareCenter, QStringLiteral("已移交系统安装器"));
}

void UpdateInstaller::report(int code, const QString& message)
{
    LP_DEBUG("UPDATE", "event=install result=%d(%s)", code,
             message.toUtf8().constData());
    emit finished(code, message);
}

} // namespace lp
