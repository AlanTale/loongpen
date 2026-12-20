#!/usr/bin/env bash
# ============================================================================
# build-deb.sh —— loongpen 普通 deb 打包脚本（架构按本机自动检测，当前目标为 amd64）
#
# 用法（在目标机或配置好交叉工具链的环境执行）：
#   ./packaging/build-deb.sh              # 构建并打包
#   ./packaging/build-deb.sh --no-build   # 跳过 cmake 构建，仅打包已 install 到
#                                         # build/stage 的产物
#
# 产物：packaging/loongpen_<版本>_<架构>.deb
# 注：普通 deb 依赖系统 Qt6；WPS 加载项同样随包提供（/usr/lib/loongpen/wps-addon），
#     否则登录自启时 WpsAddonInstaller 会因无源文件而跳过，页码桥不可用。
# ============================================================================
set -euo pipefail

# 项目根：默认按脚本自身位置推导；脚本被复制到别处执行时用环境变量覆盖：
#   LOONGPEN_ROOT=/path/to/loongpen bash build-deb.sh
PROJ_ROOT="${LOONGPEN_ROOT:-$(cd "$(dirname "$0")/.." && pwd)}"
# 防御校验：LOONGPEN_ROOT 可被环境注入，误设为 "/" 会使后续 rm -rf 拼出危险路径
if [[ -z "${PROJ_ROOT}" || ! -d "${PROJ_ROOT}" || "${PROJ_ROOT}" == "/" ]]; then
    echo "错误：LOONGPEN_ROOT 无效（须为非空的已存在目录，且不能是 /）: '${PROJ_ROOT}'" >&2
    exit 1
fi
BUILD_DIR="${PROJ_ROOT}/build"
STAGE_DIR="${BUILD_DIR}/stage"
PKG_ROOT="${PROJ_ROOT}/packaging"
# tr -d '\r'：Windows 侧编辑过的 control 可能带 CRLF，未剔除会污染版本号
VERSION="$(sed -n 's/^Version: //p' "${PKG_ROOT}/debian/control" | tr -d '\r')"
if [[ -z "${VERSION}" ]]; then
    echo "错误：无法从 debian/control 解析 Version 字段" >&2
    exit 1
fi

# ---------------------------------------------------------------------------
# 1. 构建（可跳过）
# ---------------------------------------------------------------------------
if [[ "${1:-}" != "--no-build" ]]; then
    cmake -S "${PROJ_ROOT}" -B "${BUILD_DIR}" \
          -DCMAKE_BUILD_TYPE=Release \
          -DCMAKE_INSTALL_PREFIX=/usr
    cmake --build "${BUILD_DIR}" -j"$(nproc)"
    rm -rf "${STAGE_DIR}"
    DESTDIR="${STAGE_DIR}" cmake --install "${BUILD_DIR}"
fi

# ---------------------------------------------------------------------------
# 2. 组装 deb 目录结构
# ---------------------------------------------------------------------------
# 架构映射：dpkg 名 vs uname 名（dpkg 不可用时 uname -m 返回 x86_64/aarch64 等）
ARCH="$(dpkg --print-architecture 2>/dev/null || uname -m)"
case "${ARCH}" in
    x86_64)          ARCH=amd64 ;;
    aarch64|arm64)   ARCH=arm64 ;;
    loongarch64)     ARCH=loongarch64 ;;
esac
# 组装树必须落在带权限元数据的文件系统上：dpkg 1.21+ 校验控制目录权限区间
# （0755~0775），而 Windows 挂载的 /mnt/d 是 9p/drvfs，chmod 无效、权限恒为 777，
# 在此路径组装 DEBIAN 必定报 "control directory has bad permissions 777"。
# 故默认放到 Linux 原生路径（可用 LOONGPEN_DEB_DIR 覆盖），只把最终 .deb 拷回。
# 默认路径用 mktemp -d 生成私有目录：/tmp 下固定名目录存在符号链接竞争风险
# （攻击者预建同名目录/符号链接可使 root 打包向任意路径写入内容并改权限）
if [[ -n "${LOONGPEN_DEB_DIR:-}" ]]; then
    DEB_DIR="${LOONGPEN_DEB_DIR}"
else
    DEB_DIR="$(mktemp -d /tmp/loongpen-debpkg.XXXXXX)"
    trap 'rm -rf "${DEB_DIR}"' EXIT   # 临时组装树用完即清
fi
if [[ -z "${DEB_DIR}" || "${DEB_DIR}" == "/" ]]; then
    echo "错误：LOONGPEN_DEB_DIR 无效（非空且不能是 /）: '${DEB_DIR}'" >&2
    exit 1
fi
# 拒绝清空"已存在且非空"的目录：DEB_DIR 可被环境变量注入，误指向已有目录时
# 下面的 rm -rf 会整目录删除。默认 mktemp 路径刚建为空，不受此限制。
if [[ -e "${DEB_DIR}" && -n "$(ls -A "${DEB_DIR}" 2>/dev/null || true)" ]]; then
    echo "错误：LOONGPEN_DEB_DIR 已存在且非空，拒绝清空: '${DEB_DIR}'" >&2
    exit 1
fi
rm -rf "${DEB_DIR}"
mkdir -p "${DEB_DIR}/DEBIAN" "${STAGE_DIR}/usr/share/applications" \
         "${STAGE_DIR}/usr/share/doc/loongpen"

# control 中的 Architecture 占位替换为实际架构
# 注：debian/control 里的值只是占位（当前写 amd64，与交付目标一致）；二进制包
# control 不支持注释行，故不在该文件内加说明。
sed "s/^Architecture: .*/Architecture: ${ARCH}/" \
    "${PKG_ROOT}/debian/control" > "${DEB_DIR}/DEBIAN/control"
cp "${PKG_ROOT}/debian/postinst"  "${DEB_DIR}/DEBIAN/postinst"
cp "${PKG_ROOT}/debian/prerm"     "${DEB_DIR}/DEBIAN/prerm"
chmod 755 "${DEB_DIR}/DEBIAN/postinst" "${DEB_DIR}/DEBIAN/prerm"

# 桌面入口（手动启动用；自启样例见 config/）
cp "${PKG_ROOT}/loongpen.desktop" "${STAGE_DIR}/usr/share/applications/"

# 菜单图标：多尺寸 PNG 是图标主题规范的主路径，hicolor 的 scalable SVG 需要
# Qt SVG 图像插件才能被麒麟 UKUI 菜单加载（缺插件时菜单显示空白图标），故两者
# 都安装；/usr/share/pixmaps 作为主题索引缺失时的兜底查找路径。
for size in 16 22 24 32 48 64 128 256; do
    png="${PKG_ROOT}/icons/hicolor/${size}x${size}/apps/loongpen.png"
    if [[ ! -f "${png}" ]]; then
        echo "错误：缺少图标 ${png}" >&2
        exit 1
    fi
    mkdir -p "${STAGE_DIR}/usr/share/icons/hicolor/${size}x${size}/apps"
    cp "${png}" "${STAGE_DIR}/usr/share/icons/hicolor/${size}x${size}/apps/loongpen.png"
done
mkdir -p "${STAGE_DIR}/usr/share/icons/hicolor/scalable/apps" \
         "${STAGE_DIR}/usr/share/pixmaps"
cp "${PKG_ROOT}/loongpen-icon.svg" \
   "${STAGE_DIR}/usr/share/icons/hicolor/scalable/apps/loongpen.svg"
cp "${PKG_ROOT}/icons/pixmaps/loongpen.png" "${STAGE_DIR}/usr/share/pixmaps/loongpen.png"

# WPS 加载项（布局与自包含 deb 一致）：WpsAddonInstaller 按
# /usr/lib/loongpen/wps-addon 查找源文件，普通 deb 缺它时页码桥会静默失效。
# 四个文件缺一不可（与官方 wpsjs 离线包文件集一致），打包侧先做完整性断言。
ADDON_SRC="${PKG_ROOT}/wps-addon"
for addon_file in index.html main.js ribbon.xml manifest.xml install-wps-addon.sh; do
    if [[ ! -f "${ADDON_SRC}/${addon_file}" ]]; then
        echo "错误：缺少 WPS 加载项文件 ${ADDON_SRC}/${addon_file}" >&2
        exit 1
    fi
done
mkdir -p "${STAGE_DIR}/usr/lib/loongpen/wps-addon"
cp "${ADDON_SRC}/index.html" "${ADDON_SRC}/main.js" \
   "${ADDON_SRC}/ribbon.xml" "${ADDON_SRC}/manifest.xml" \
   "${ADDON_SRC}/install-wps-addon.sh" \
   "${STAGE_DIR}/usr/lib/loongpen/wps-addon/"

# ClassIsland 课程批注协作插件（布局与自包含 deb 一致）：ClassIslandPluginInstaller
# 会从 /usr/lib/loongpen/classisland-plugin 查找源目录。打包输入为插件发布目录
# classisland-plugin/dist；关键文件缺失时先尝试调用插件构建脚本，仍缺失直接报错，
# 不得静默打出不含插件的包。
PLUGIN_DIR="${PROJ_ROOT}/classisland-plugin"
PLUGIN_DIST="${PLUGIN_DIR}/dist"
PLUGIN_DLL="Loongpen.ClassIsland.CourseCollab.dll"
plugin_dist_ready() {
    [[ -f "${PLUGIN_DIST}/manifest.yml" ]] &&
        [[ -f "${PLUGIN_DIST}/${PLUGIN_DLL}" ]] &&
        [[ -f "${PLUGIN_DIST}/icon.png" ]] &&
        grep -q '^id:[[:space:]]*loongpen\.coursecollab' "${PLUGIN_DIST}/manifest.yml"
}
if ! plugin_dist_ready; then
    echo "==> 插件发布产物缺失或不完整，尝试运行 ${PLUGIN_DIR}/build.sh 构建"
    if ! command -v dotnet >/dev/null 2>&1; then
        echo "错误：缺少 ClassIsland 插件产物 ${PLUGIN_DIST}（需 manifest.yml、${PLUGIN_DLL}、icon.png），且未找到 dotnet 无法自动构建" >&2
        exit 1
    fi
    if [[ ! -f "${PLUGIN_DIR}/build.sh" ]]; then
        echo "错误：缺少插件构建脚本 ${PLUGIN_DIR}/build.sh" >&2
        exit 1
    fi
    if ! bash "${PLUGIN_DIR}/build.sh"; then
        echo "错误：ClassIsland 插件构建失败（${PLUGIN_DIR}/build.sh）" >&2
        exit 1
    fi
    if ! plugin_dist_ready; then
        echo "错误：插件构建后仍缺少关键文件：${PLUGIN_DIST} 需包含 manifest.yml（id: loongpen.coursecollab）、${PLUGIN_DLL}、icon.png" >&2
        exit 1
    fi
fi
mkdir -p "${STAGE_DIR}/usr/lib/loongpen/classisland-plugin"
cp -a "${PLUGIN_DIST}/." "${STAGE_DIR}/usr/lib/loongpen/classisland-plugin/"
# .cipx 是分发格式、.pdb 是调试符号，均不是运行文件，不进入安装目录
rm -f "${STAGE_DIR}/usr/lib/loongpen/classisland-plugin/"*.cipx \
      "${STAGE_DIR}/usr/lib/loongpen/classisland-plugin/"*.pdb
for pf in manifest.yml "${PLUGIN_DLL}" icon.png; do
    if [[ ! -f "${STAGE_DIR}/usr/lib/loongpen/classisland-plugin/${pf}" ]]; then
        echo "错误：安装目录缺少插件关键文件 /usr/lib/loongpen/classisland-plugin/${pf}" >&2
        exit 1
    fi
done
grep -q '^id:[[:space:]]*loongpen\.coursecollab' \
    "${STAGE_DIR}/usr/lib/loongpen/classisland-plugin/manifest.yml" || {
    echo "错误：插件 manifest.yml 的 id 不是 loongpen.coursecollab" >&2
    exit 1
}

# 自动更新：root 助手 + polkit 授权策略。
# 主程序下载并校验后复制到 /var/tmp/loongpen-update/<uid>/，再经 pkexec 调用；
# 助手只接受白名单目录 + SHA-256 匹配的本地 deb（docs/auto-update.md 第 9 节）。
mkdir -p "${STAGE_DIR}/usr/lib/loongpen" "${STAGE_DIR}/usr/share/polkit-1/actions"
cp "${PKG_ROOT}/debian/loongpen-updater" \
   "${STAGE_DIR}/usr/lib/loongpen/loongpen-updater"
cp "${PKG_ROOT}/debian/local.loongpen.updater.policy" \
   "${STAGE_DIR}/usr/share/polkit-1/actions/local.loongpen.updater.policy"

# 可选：系统级更新配置（含无人值守安装密码）。本地部署文件不入库，存在时才随包分发。
if [ -f "${PROJ_ROOT}/config/update.ini" ]; then
    mkdir -p "${STAGE_DIR}/etc/loongpen"
    cp "${PROJ_ROOT}/config/update.ini" "${STAGE_DIR}/etc/loongpen/update.ini"
    # 登记为 conffile：升级时保留管理员改过的密码/源配置，不静默覆盖
    printf '%s\n' "/etc/loongpen/update.ini" >> "${DEB_DIR}/DEBIAN/conffiles"
fi

# systemd user 服务随文档附带一份，供无 root 用户/用户目录安装时自行复制
# （步骤见 BUILD.md 第 4.4 节；deb 安装场景用 /usr/lib/systemd/user/ 下的副本）
cp "${PROJ_ROOT}/config/loongpen.service" \
   "${STAGE_DIR}/usr/share/doc/loongpen/"

# 登录自启：/etc/xdg/autostart 是纯数据文件，dpkg 落盘即生效、不依赖维护脚本，
# 因此它是自启的唯一落点——不再额外做 systemd 全局启用，避免登录时双路启动
# 互抢单实例锁（后到者现在静默退出，不再弹"已在后台运行"提示卡）。
# 需要崩溃自愈时可手动启用 systemd 单元，见下方注释与 docs/BUILD.md 第 5 节。
mkdir -p "${STAGE_DIR}/etc/xdg/autostart"
cp "${PROJ_ROOT}/config/loongpen-autostart.desktop" \
   "${STAGE_DIR}/etc/xdg/autostart/loongpen.desktop"

# systemd 用户单元：随包安装但不自动启用，由管理员按需
#   systemctl --global enable loongpen.service
# 启用后获得 Restart=on-failure 崩溃自愈；不要与 autostart 同时启用（原因见上）。
mkdir -p "${STAGE_DIR}/usr/lib/systemd/user"
cp "${PROJ_ROOT}/config/loongpen.service" \
   "${STAGE_DIR}/usr/lib/systemd/user/loongpen.service"

# 文档
# 与自包含链保持一致：缺文档直接失败，不能静默产出一个没有 FAQ/BUILD 的包
#（现场排错手册就在这些文档里，缺失时构建日志也不会有任何线索）。
mkdir -p "${STAGE_DIR}/usr/share/doc/loongpen"
compgen -G "${PROJ_ROOT}/docs/*.md" >/dev/null || {
    echo "错误：${PROJ_ROOT}/docs 下未找到 *.md 文档" >&2
    exit 1
}
cp "${PROJ_ROOT}/docs/"*.md "${STAGE_DIR}/usr/share/doc/loongpen/"

# 合并安装产物（cmake --install 的 stage 树）进 deb 根目录
cp -a "${STAGE_DIR}/." "${DEB_DIR}/"

# 权限归一化：/mnt/d 是 9p/drvfs，没有 POSIX 权限元数据（chmod 无效，文件恒为
# 777），cp -a 会把 777 原样带进包，装完 /usr/bin/loongpen 变成 world-writable。
# 这里在原生文件系统上显式归一化，再重新放开可执行位（find -type f 会覆盖掉
# 维护脚本与二进制的 755）。
find "${DEB_DIR}" -type d -exec chmod 755 {} +
find "${DEB_DIR}" -type f -exec chmod 644 {} +
chmod 755 "${DEB_DIR}/usr/bin/loongpen" \
          "${DEB_DIR}/usr/lib/loongpen/wps-addon/install-wps-addon.sh" \
          "${DEB_DIR}/usr/lib/loongpen/loongpen-updater" \
          "${DEB_DIR}/DEBIAN/postinst" "${DEB_DIR}/DEBIAN/prerm"

# ---------------------------------------------------------------------------
# 3. 生成 deb（架构自动检测）
# ---------------------------------------------------------------------------
OUT="${PKG_ROOT}/loongpen_${VERSION}_${ARCH}.deb"
dpkg-deb --root-owner-group \
         -Zxz \
         --build "${DEB_DIR}" "${OUT}"
echo "打包完成: ${OUT} (${ARCH})"
