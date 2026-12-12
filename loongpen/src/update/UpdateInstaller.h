#pragma once
// ============================================================================
// UpdateInstaller.h —— 以管理员权限安装已校验的本地 deb
//
// 模式 A（默认）：pkexec /usr/lib/loongpen/loongpen-updater <deb> <sha256>
//   主程序只读取退出码，不执行助手输出中的任何内容。
// 模式 B：xdg-open 打开系统软件中心（结果未知，仅记录已移交）。
// 退出码约定见 docs/auto-update.md 9.2；此外 4 = 已移交系统安装器。
// ============================================================================

#include <QObject>

class QProcess;

namespace lp {

class UpdateInstaller : public QObject {
    Q_OBJECT
public:
    explicit UpdateInstaller(QObject* parent = nullptr);

    // 把 deb 复制到 /var/tmp/loongpen-update/<uid>/ 后调用 root 助手；
    // 复制失败、pkexec/助手缺失都以退出码形式回报。
    // sudoPassword 非空时用 sudo -S 自动授权（密码只经 stdin 传入，不出现在命令行）；
    // 为空时走 pkexec 弹系统授权框。
    void install(const QString& debPath, const QString& sha256,
                 const QString& sudoPassword = QString());
    void installViaSoftwareCenter(const QString& debPath);
    bool busy() const { return m_proc != nullptr; }

signals:
    void finished(int code, const QString& message);

private:
    void report(int code, const QString& message);

    QProcess* m_proc = nullptr;
};

} // namespace lp
