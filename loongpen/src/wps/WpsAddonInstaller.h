#pragma once
// ============================================================================
// WpsAddonInstaller.h —— WPS 演示加载项的用户级自动安装
//
// 背景：WPS 只读取当前用户的 ~/.local/share/Kingsoft/wps/jsaddons/publish.xml
// 决定加载哪些加载项。deb 的 postinst 以 root 运行（HOME=/root），无法把加载项
// 装到桌面用户；麒麟安装器也不支持安装 deb 之外的脚本。因此把这一步放到
// loongpen 的登录自启里：进程此时以桌面用户身份运行，HOME 正确，无需 root。
//
// 行为：
//   1) 从可执行文件旁边的 ../wps-addon（自包含 deb 为 /usr/lib/loongpen/wps-addon）
//      复制 index.html / main.js / ribbon.xml / manifest.xml 到
//      ~/.local/share/Kingsoft/wps/jsaddons/loongpen_1.0.0/
//      （目录名必须与 publish.xml 的 url 一致，且 url 为相对目录名，见 .cpp）；
//   2) 对 publish.xml 做“保留其它加载项”的合并：只新增/替换 loongpen 条目，
//      绝不把其它 jsplugin 条目整文件覆盖掉；
//   3) 文件或登记有变化时提示“重启 WPS 生效”。
//
// 幂等与“零写入”：成功安装后会在 ~/.local/share/loongpen/addon-install.state
// 记下源文件内容摘要 + 版本 + 目录名。下次登录若摘要、版本、登记指向都没变，
// 直接返回 AlreadyInstalled，**不读写加载项目录里的任何文件**。
// 这条是必需的：WPS 启动时会在加载项目录里自动生成/校验 index.html（社区反馈
// 的 “Main resource content verification failed / 加载项已被修改”），每次登录
// 都把打包版本覆盖回去会与 WPS 形成拉锯，导致每次启动都提示加载项被修改。
//
// 失败（源文件缺失、publish.xml 不是 <jsplugins> 根、权限不足或写入失败）
// 只记录日志并在应用提示卡给出可见提示，不影响批注主功能；下次登录会重试。
// 加载项装错位置（root 运行）同样不会重试成功，故 SkippedRoot 也在提示卡提示。
//
// 设置页还提供两个用户动作：
//   - reinstallWpsAddon：忽略指纹，删除已装目录后按源文件重建（修复被 WPS
//     改写/损坏的加载项）；
//   - uninstallWpsAddon：删除加载项目录与指纹，并只从 publish.xml 中移除
//     loongpen 条目，其它加载项登记原样保留。
// ============================================================================

#include <QString>

namespace lp {

struct AddonInstallResult {
    enum class State {
        NoSource,          // 未找到加载项源文件（普通 deb / 源码构建可能没有）
        AlreadyInstalled,  // 文件与 publish.xml 登记均为最新
        Installed,         // 首次安装
        Updated,           // 刷新了文件或登记信息
        SkippedRoot,       // 以 root 运行，拒绝写入 /root
        Failed,            // 复制或合并失败（原因见 message）
        Reinstalled,       // 强制重新安装完成（旧目录已清理，文件按源重建）
        Uninstalled,       // 已卸载（目录、指纹与 publish.xml 登记均已移除）
        NotInstalled,      // 卸载时未发现已安装的加载项
    };

    State state = State::NoSource;
    QString message;
    bool wpsRestartNeeded = false;
    // 失败是否由**权限不足**引起（加载项目录不可写、publish.xml 属于他人/只读、
    // 家目录只读等）。main.cpp 据此给出可直接执行的修复命令（chown），
    // 而不是泛泛的“详见日志”——现场最常见的成因是历史 sudo 遗留的 root 属主。
    bool permissionIssue = false;
};

// 生产入口：以当前桌面用户上下文安装/更新加载项，并安全合并 publish.xml。
AddonInstallResult ensureWpsAddonInstalled();

// 可测试入口：显式指定源目录与用户数据根（通常为 ~/.local/share）。
AddonInstallResult ensureWpsAddonInstalled(const QString& sourceDir,
                                           const QString& userDataRoot);

// 强制重新安装（设置页「重新安装 WPS 加载项」）：忽略安装指纹，清理已装目录后
// 按源文件重建；以 root 运行时仍返回 SkippedRoot。
AddonInstallResult reinstallWpsAddon();
AddonInstallResult reinstallWpsAddon(const QString& sourceDir,
                                     const QString& userDataRoot);

// 卸载（设置页「卸载 WPS 加载项」）：移除加载项目录与安装指纹，并只删除
// publish.xml 中的 loongpen 条目（其它加载项条目保留）。
AddonInstallResult uninstallWpsAddon();
AddonInstallResult uninstallWpsAddon(const QString& userDataRoot);

} // namespace lp
