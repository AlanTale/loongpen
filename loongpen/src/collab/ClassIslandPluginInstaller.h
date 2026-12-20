#pragma once
// ============================================================================
// ClassIslandPluginInstaller.h —— ClassIsland 课程批注协作插件安装器
//
// 类比 WpsAddonInstaller：loongpen 以当前桌面用户身份把随包携带的 ClassIsland
// 插件发布目录复制到 ClassIsland 的 <数据目录>/Plugins/loongpen.coursecollab/。
// 启动时只做只读探测（inspectClassIslandPluginStatus），不自动安装；安装/更新由
// 用户在设置页手动触发。
//
// 关键约定：
//   - 源目录优先级：LOONGPEN_CLASSISLAND_PLUGIN_SOURCE（非空）
//     > 可执行文件相邻 ../classisland-plugin
//     > /usr/lib/loongpen/classisland-plugin
//     > 可执行文件同目录 classisland-plugin。
//     源目录必须包含 manifest.yml（id 为 loongpen.coursecollab）与入口 DLL。
//   - ClassIsland 数据目录优先级：环境变量 CLASSISLAND_DATA_DIR
//     > 手选配置 ~/.config/loongpen/classisland.ini 的 install/dataDir
//     > 运行中 ClassIsland 进程推算的文件夹版 <包根>/data
//       （优先取进程环境变量 ClassIsland_PackageRoot，其次 exe 所在目录及其上级）
//     > $XDG_CONFIG_HOME/ClassIsland/Data（默认 ~/.config/ClassIsland/Data，对应 deb/AppImage 版）。
//     都未检测到时不创建任何目录，返回 NoClassIsland。
//   - root（geteuid()==0）运行的生产入口返回 SkippedRoot，不写 /root。
//   - 安装指纹写入 $XDG_DATA_HOME/loongpen/classisland-plugin-install.state
//     （默认 ~/.local/share/loongpen/...），记录源文件内容摘要、版本、目标目录。
//     指纹与目标文件均完整且一致时零写入（AlreadyInstalled）；
//     目标缺失/损坏时自修复；内容变化时原子替换变更文件并清理旧文件；
//     保留目标目录中的 .disabled（尊重用户禁用插件）；目标 manifest.yml id
//     不符时拒绝覆盖。
//   - 卸载仅删除插件目录与安装指纹，保留 ClassIsland 插件配置
//     （<数据目录>/Config/Plugins/<插件 id>/course-profiles.json）及其它插件目录。
// ============================================================================

#include <QString>

namespace lp {

struct CollabPluginInstallResult {
    enum class State {
        NoSource,          // 未找到插件发布目录 / manifest / 入口 DLL
        AlreadyInstalled,  // 指纹与目标文件均完整且最新（零写入）
        Installed,         // 首次安装
        Updated,           // 内容变化，已更新/原子替换
        Repaired,          // 目标缺失/损坏，自修复完成
        SkippedRoot,       // 以 root 运行，跳过
        NoClassIsland,     // 未检测到 ClassIsland 数据目录且未手选
        Failed,            // 失败（原因见 message；permissionIssue 区分权限）
        Reinstalled,       // 忽略指纹强制重装完成
        Uninstalled,       // 已卸载插件目录与指纹
        NotInstalled,      // 卸载时未发现已安装插件 / 只读检测未安装
        Outdated,          // 只读检测：已安装但文件与当前插件源不一致（旧版/不完整）
    };

    State state = State::NoSource;
    QString message;
    QString version;                  // manifest.yml 的 version
    QString targetPath;               // <dataRoot>/Plugins/loongpen.coursecollab
    bool classIslandRunning = false;  // 检测到 ClassIsland 进程正在运行
    bool permissionIssue = false;
};

// 生产入口：以当前桌面用户上下文解析源目录与 ClassIsland 数据目录并安装（含 root 跳过）
CollabPluginInstallResult ensureClassIslandPluginInstalled();

// 只读探测：检测 ClassIsland 插件安装状态（AlreadyInstalled / NotInstalled / Outdated 等），
// 不创建目录、不写文件、不修改指纹；用于启动时展示状态，不自动安装。
CollabPluginInstallResult inspectClassIslandPluginStatus();
// 可测试入口：显式指定源目录与数据目录（不做 root 跳过）
CollabPluginInstallResult inspectClassIslandPluginStatus(const QString& sourceDir,
                                                         const QString& dataRoot);

// 可测试入口：显式指定源目录与数据目录（不做 root 跳过；dataRoot 为空则走自动探测）
CollabPluginInstallResult ensureClassIslandPluginInstalled(const QString& sourceDir,
                                                           const QString& dataRoot);

// 强制重新安装（忽略指纹，清理旧文件后按源重建，保留 .disabled）
CollabPluginInstallResult reinstallClassIslandPlugin();
CollabPluginInstallResult reinstallClassIslandPlugin(const QString& sourceDir,
                                                     const QString& dataRoot);

// 卸载：仅删插件目录与安装指纹，保留 ClassIsland 插件配置（<数据目录>/Config/Plugins/<id>/course-profiles.json）
CollabPluginInstallResult uninstallClassIslandPlugin();
CollabPluginInstallResult uninstallClassIslandPlugin(const QString& dataRoot);

// 手动数据目录持久化与探测（供设置页“选择目录…/自动检测”使用）
void setManualClassIslandDataDir(const QString& dataDir);   // 写入 ~/.config/loongpen/classisland.ini
QString manualClassIslandDataDir();                          // 读取，未设置为空
void clearManualClassIslandDataDir();
QString detectClassIslandDataDir();                          // 按优先级解析，未检测到返回空

} // namespace lp
