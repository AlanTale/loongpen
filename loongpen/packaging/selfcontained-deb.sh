#!/usr/bin/env bash
# ============================================================================
# selfcontained-deb.sh —— 低 glibc 自包含 deb 打包（类 ClassIsland"含运行时"）
#
# 前提：
#   1. /root/focal                 focal chroot（glibc 2.31）
#   2. /root/focal/opt/qt6         chroot 内编译好的 Qt 6.2 qtbase
#   3. /mnt/d/.../loongpen         Windows 侧源码（本脚本自动同步）
#
# 产物布局：
#   /usr/bin/loongpen                    wrapper（设 QT_PLUGIN_PATH / LD_LIBRARY_PATH）
#   /usr/lib/loongpen/bin/loongpen       真实二进制（glibc 2.31 兼容）
#   /usr/lib/loongpen/lib/               Qt6 运行库（Core/Gui/Widgets/DBus/Network/XcbQpa）
#                                        + 全部非 glibc 依赖 + libssl/libcrypto
#   /usr/lib/loongpen/plugins/platforms/libqxcb.so
#   /usr/lib/loongpen/plugins/tls/libqopensslbackend.so   HTTPS（自动更新）
#   /usr/lib/loongpen/loongpen-updater   root 安装助手（pkexec 调用）
#   /usr/lib/loongpen/wps-addon/         WPS 演示加载项（真实页码来源，见 -h 说明）
# ============================================================================
set -euo pipefail

FOCAL=/root/focal
SRC=/mnt/d/.wuzhou_app/AI/PPT/loongpen
CH_SRC=/root/loongpen-src
CH_BUILD=/root/loongpen-build
OUT_DEB=/root/loongpen-selfcontained.deb
PKG=/root/loongpen-pkg
LIBDIR=/usr/lib/loongpen
LOG=/root/sc-build.log
QTLIB=/opt/qt6/lib
QTPLUGINS=/opt/qt6/plugins

step() { echo ""; echo "=== $1 ==="; }

# ---------------------------------------------------------------------------
# 1. 同步源码进 chroot 并增量编译
# ---------------------------------------------------------------------------
# 日志每次构建重写：编译命令以 >> 追加，若沿用上一轮日志，失败时的
# "grep error:" 会把历史错误当成本次错误输出，误导排错。
# 注意：$LOG 是 **chroot 内视角** 的路径（chroot 的 /root = 宿主的 $FOCAL/root），
# 因此截断必须落在 $FOCAL$LOG；否则宿主上的 /root/sc-build.log 恒为 0 字节，
# 而真正的日志文件只增不减。
: > "$FOCAL$LOG"
: > "$LOG"   # 宿主同名路径先清空，构建结束后回填一份便于直接查看

step "同步源码"
rm -rf "$FOCAL$CH_SRC"
mkdir -p "$FOCAL$CH_SRC" "$FOCAL$CH_BUILD"
cp -r "$SRC/src" "$SRC/CMakeLists.txt" "$FOCAL$CH_SRC/"

step "chroot 内编译（glibc 2.31 + /opt/qt6）"
chroot "$FOCAL" bash -c "
cd $CH_BUILD
# 显式指定 RUNTIME：CH_BUILD 跨次复用，CMakeCache 里若残留过 OFF（构建精简
# 变体时写入），LP_DEBUG 会被彻底剥离 —— 交付包现场就再也无法用
# LOONGPEN_DEBUG=1 取证（FAQ 的排查命令失效）。显式传值覆盖缓存。
cmake -S $CH_SRC -B . -DCMAKE_BUILD_TYPE=Release \
      -DLOONGPEN_ENABLE_DEBUG_LOG=RUNTIME \
      -DCMAKE_PREFIX_PATH=/opt/qt6 >> $LOG 2>&1 \
  || { tail -20 $LOG; exit 2; }
cmake --build . -j4 >> $LOG 2>&1 || { grep -aE 'error:' $LOG | head -20; exit 2; }
BIN=\$(find . -name loongpen -type f | head -1)
[ -n \"\$BIN\" ] && cp \"\$BIN\" /root/loongpen-bin && echo BINARY_OK
" || { echo "COMPILE FAILED"; cp "$FOCAL$LOG" "$LOG" 2>/dev/null || true; exit 2; }
# 成功路径也回填一份宿主日志：规则/FAQ 指定的排错路径 /root/sc-build.log 必须真实可读
cp "$FOCAL$LOG" "$LOG" 2>/dev/null || true
[ -f "$FOCAL/root/loongpen-bin" ] || { echo "binary missing"; exit 2; }

# ---------------------------------------------------------------------------
# 1b. 架构校验（必须在打包前拦截）
#
# 目标机是 loongarch64 + 麒麟 V10。此前 control 里写死 Architecture: amd64，
# 若在 x86 chroot 里编译，产出的 deb 与 ELF 都是 x86-64：目标机 dpkg 会以
# "package architecture (amd64) does not match system (loongarch64)" 直接拒装，
# 强制安装也无法执行。这里以 chroot 实际架构为准，不匹配即中止，避免错误交付物出厂。
# 例外：x86_64 目标（UOS/麒麟 amd64 教学机）可用环境变量显式声明预期架构：
#   LOONGPEN_EXPECTED_ARCH=amd64 ./selfcontained-deb.sh
# ---------------------------------------------------------------------------
step "架构校验"
if [ ! -d "$FOCAL" ]; then
    echo "FATAL: chroot 不存在: $FOCAL" >&2
    exit 2
fi
DEB_ARCH="$(chroot "$FOCAL" dpkg --print-architecture 2>/dev/null || true)"
EXPECTED_ARCH="${LOONGPEN_EXPECTED_ARCH:-loongarch64}"
if [ -z "$DEB_ARCH" ]; then
    echo "FATAL: 无法在 chroot 内确定架构（dpkg --print-architecture 无输出）" >&2
    exit 2
fi
if [ "$DEB_ARCH" != "$EXPECTED_ARCH" ]; then
    cat >&2 <<MSG
FATAL: chroot 架构为 $DEB_ARCH，但预期目标架构是 $EXPECTED_ARCH（默认 loongarch64）。
       若交付目标确为 $DEB_ARCH 机器，请显式声明后重试：
         LOONGPEN_EXPECTED_ARCH=$DEB_ARCH $0
       否则在 $EXPECTED_ARCH chroot（或 qemu-user-static 模拟的 chroot）中重新构建。
MSG
    exit 2
fi
echo "chroot 架构 = $DEB_ARCH（匹配目标平台）"

# ---------------------------------------------------------------------------
# 2. 组装 deb 目录
# ---------------------------------------------------------------------------
step "组装目录"
rm -rf "$PKG"
mkdir -p "$PKG$LIBDIR/bin" "$PKG$LIBDIR/lib" "$PKG$LIBDIR/plugins/platforms" \
         "$PKG/usr/bin" "$PKG/DEBIAN"
cp "$FOCAL/root/loongpen-bin" "$PKG$LIBDIR/bin/loongpen"

cat > "$PKG/usr/bin/loongpen" <<'EOF'
#!/bin/sh
# loongpen 自包含启动器：使用随包 Qt，不依赖系统 Qt6
SELF_DIR=$(dirname "$(readlink -f "$0")")
export QT_PLUGIN_PATH="$SELF_DIR/../lib/loongpen/plugins"
export LD_LIBRARY_PATH="$SELF_DIR/../lib/loongpen/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
# 本项目只支持 X11（窗口跟踪 / XShape / XTEST）；Wayland 会话下 Qt 会自动选
# wayland 插件，导致放映检测整体失效。这里默认锁定 xcb，用户显式设置时不覆盖
#（与 /usr/lib/systemd/user/loongpen.service 的 Environment 保持一致）。
export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-xcb}"
exec "$SELF_DIR/../lib/loongpen/bin/loongpen" "$@"
EOF
chmod 755 "$PKG/usr/bin/loongpen"

# Qt 库（明确列举所需库 + xcb 平台后端库；关键件缺失即中止，防不完整 deb 出厂）
for l in Core Gui Widgets DBus Network XcbQpa; do
    cp -a "$FOCAL$QTLIB"/libQt6"$l".so.6* "$PKG$LIBDIR/lib/" \
        || { echo "FATAL: libQt6$l 缺失"; exit 2; }
done
# 平台插件
cp -a "$FOCAL$QTPLUGINS/platforms"/libqxcb.so* "$PKG$LIBDIR/plugins/platforms/" \
    || { echo "FATAL: xcb 平台插件缺失"; exit 2; }

# ---------------------------------------------------------------------------
# 2a1. HTTPS 支持：OpenSSL TLS 后端插件 + libssl/libcrypto
#
# /opt/qt6 必须以 -openssl-runtime 重新配置编译（见 packaging/qt-focal-build.sh），
# 否则 QtNetwork 里 QT_NO_SSL 生效，插件也不存在，自动更新访问 HTTPS 会失败。
# 插件通过 QLibrary 在运行时加载 libssl/libcrypto，ldd 看不到这层依赖，
# 必须显式打进包内（wrapper 的 LD_LIBRARY_PATH 会让插件优先加载随包副本）。
# ---------------------------------------------------------------------------
step "HTTPS（OpenSSL TLS 后端）"
mkdir -p "$PKG$LIBDIR/plugins/tls"
[ -f "$FOCAL$QTPLUGINS/tls/libqopensslbackend.so" ] || {
    cat >&2 <<MSG
FATAL: 缺少 OpenSSL TLS 后端插件 $FOCAL$QTPLUGINS/tls/libqopensslbackend.so
       /opt/qt6 需以 -openssl-runtime 配置重新编译（并安装 libssl-dev）：
         packaging/qt-focal-build.sh
       否则自包含包的自动更新无法访问 HTTPS 更新源。
MSG
    exit 2
}
cp -a "$FOCAL$QTPLUGINS/tls/libqopensslbackend.so" "$PKG$LIBDIR/plugins/tls/"
for ssl_lib in libssl.so.1.1 libcrypto.so.1.1; do
    cp -L "$FOCAL/usr/lib/x86_64-linux-gnu/$ssl_lib" "$PKG$LIBDIR/lib/" \
        || { echo "FATAL: $ssl_lib 缺失（chroot 需安装 libssl1.1/libcrypto1.1）"; exit 2; }
done

# ---------------------------------------------------------------------------
# 2b. 菜单入口与图标（开始菜单可见性修复）
# ---------------------------------------------------------------------------
step "菜单入口与图标"
mkdir -p "$PKG/usr/share/applications" "$PKG$LIBDIR/share"
# 图标必须多尺寸 PNG + scalable SVG 同时提供：麒麟 UKUI 菜单基于 Qt 加载图标，
# scalable 目录下的 SVG 依赖 Qt SVG 图像格式插件，缺插件时解析失败、菜单只能
# 显示空白通用图标；图标主题规范的主路径本就是 {size}x{size}/apps/*.png。
# 再放一份到 /usr/share/pixmaps，作为主题索引（hicolor-icon-theme）缺失时的
# 兜底查找路径。缺任一尺寸直接中止，避免出厂无图标的包。
ICON_SRC="$SRC/packaging/icons"
for size in 16 22 24 32 48 64 128 256; do
    png="$ICON_SRC/hicolor/${size}x${size}/apps/loongpen.png"
    [ -f "$png" ] || {
        echo "FATAL: 缺少图标 packaging/icons/hicolor/${size}x${size}/apps/loongpen.png"; exit 2
    }
    mkdir -p "$PKG/usr/share/icons/hicolor/${size}x${size}/apps"
    cp "$png" "$PKG/usr/share/icons/hicolor/${size}x${size}/apps/loongpen.png"
done
mkdir -p "$PKG/usr/share/icons/hicolor/scalable/apps" "$PKG/usr/share/pixmaps"
cp "$SRC/packaging/loongpen-icon.svg" \
   "$PKG/usr/share/icons/hicolor/scalable/apps/loongpen.svg"
cp "$ICON_SRC/pixmaps/loongpen.png" "$PKG/usr/share/pixmaps/loongpen.png"
# 随包副本供 install-user-menu.sh 使用（用户级安装用 PNG 绝对路径，避开 SVG 插件依赖）
cp "$ICON_SRC/pixmaps/loongpen.png" "$PKG$LIBDIR/share/loongpen.png"
# 菜单入口（root 安装场景；dpkg 会放到 /usr/share/applications）
cp "$SRC/packaging/loongpen.desktop" "$PKG/usr/share/applications/loongpen.desktop"

# 无 root 用户级菜单安装脚本（dpkg -x 解包后运行一次即可在开始菜单出现）
cat > "$PKG$LIBDIR/install-user-menu.sh" <<'EOF'
#!/bin/sh
# 把 loongpen 菜单入口安装到当前用户（无需 root）
SELF=$(dirname "$(readlink -f "$0")")            # .../usr/lib/loongpen
APP_ROOT=$(dirname "$(dirname "$SELF")")         # .../usr
# 用户级安装用 256x256 PNG 并写绝对路径：麒麟 UKUI 菜单按 Qt 加载图标，
# scalable SVG 依赖 Qt SVG 插件，PNG 不依赖任何插件，最稳妥。
ICON_FILE="$HOME/.local/share/icons/hicolor/256x256/apps/loongpen.png"
APP_DIR="$HOME/.local/share/applications"
mkdir -p "$(dirname "$ICON_FILE")" "$APP_DIR"
cp "$SELF/share/loongpen.png" "$ICON_FILE"
sed -e "s|^Exec=/usr/bin/loongpen|Exec=$APP_ROOT/bin/loongpen --show-settings|" \
    -e "s|^Icon=.*|Icon=$ICON_FILE|" \
    "$SELF/share/loongpen.desktop.in" > "$APP_DIR/loongpen.desktop"
chmod +x "$APP_ROOT/bin/loongpen"
command -v gtk-update-icon-cache >/dev/null 2>&1 && \
    gtk-update-icon-cache -f -t "$HOME/.local/share/icons/hicolor" 2>/dev/null
command -v update-desktop-database >/dev/null 2>&1 && \
    update-desktop-database "$APP_DIR" 2>/dev/null
echo "菜单入口已安装到 $APP_DIR/loongpen.desktop（可能需注销重登或等待刷新）"
EOF
chmod 755 "$PKG$LIBDIR/install-user-menu.sh"
# 菜单安装脚本用的 desktop 模板（Exec/Icon 占位，由脚本 sed 替换）
sed -e 's|^Icon=.*|Icon=__ICON__|' "$SRC/packaging/loongpen.desktop" \
    > "$PKG$LIBDIR/share/loongpen.desktop.in"

# ---------------------------------------------------------------------------
# 2b1. WPS 演示加载项（真实页码来源）
#
# 背景：WPS Linux 版无官方 D-Bus 放映接口，外部进程只能靠"猜"（旧实现），
# 无法区分"真实翻页"与"页内动画"。官方通道是 WPS 加载项：加载项内可订阅
# SlideShowNextSlide / SlideShowNextClick 并读 SlideIndex，再把结果 POST 到
# 127.0.0.1:39674（loongpen 的 WpsBridge）。本包随附加载项源码与安装脚本，
# 由 loongpen 登录自启时按当前桌面用户自动安装并合并 publish.xml；
# install-wps-addon.sh 保留为手工兜底（未登录用户/自动安装失败时）。
# 注意：无法在开发机验证（开发机没有 WPS），安装脚本内附现场验证清单。
# ---------------------------------------------------------------------------
step "WPS 加载项"
mkdir -p "$PKG$LIBDIR/wps-addon"
# 官方 wpsjs 离线包的文件集：index.html（入口网页，同步引入 main.js）+
# main.js + ribbon.xml + manifest.xml（加载项清单）。打包侧做完整性断言，
# 缺任一文件直接中止，避免出厂一个必然失效的加载项。
for addon_file in index.html main.js ribbon.xml manifest.xml; do
    [ -f "$SRC/packaging/wps-addon/$addon_file" ] || {
        echo "FATAL: 缺少加载项文件 packaging/wps-addon/$addon_file"; exit 2
    }
done
cp "$SRC/packaging/wps-addon/index.html" \
   "$SRC/packaging/wps-addon/manifest.xml" \
   "$SRC/packaging/wps-addon/ribbon.xml" \
   "$SRC/packaging/wps-addon/main.js" \
   "$SRC/packaging/wps-addon/install-wps-addon.sh" \
   "$PKG$LIBDIR/wps-addon/"

# ---------------------------------------------------------------------------
# 2b1b. 自动更新 root 助手与 polkit 策略
#
# 与普通 deb 链使用同一批打包输入；主程序下载并校验后复制到
# /var/tmp/loongpen-update/<uid>/，再经 pkexec 调用助手安装。
# ---------------------------------------------------------------------------
step "自动更新组件"
mkdir -p "$PKG/usr/share/polkit-1/actions"
cp "$SRC/packaging/debian/loongpen-updater" "$PKG$LIBDIR/loongpen-updater"
cp "$SRC/packaging/debian/local.loongpen.updater.policy" \
   "$PKG/usr/share/polkit-1/actions/"

# 可选：系统级更新配置（含无人值守安装密码）。本地部署文件不入库，存在时才随包分发。
if [ -f "$SRC/config/update.ini" ]; then
    mkdir -p "$PKG/etc/loongpen"
    cp "$SRC/config/update.ini" "$PKG/etc/loongpen/update.ini"
    # 登记为 conffile：升级时保留管理员改过的密码/源配置，不静默覆盖
    printf '%s\n' "/etc/loongpen/update.ini" >> "$PKG/DEBIAN/conffiles"
fi

# ---------------------------------------------------------------------------
# 2b1c. ClassIsland 课程批注协作插件（内嵌发布目录）
#
# 打包输入为 $SRC/classisland-plugin/dist（由 classisland-plugin/build.sh 生成）。
# loongpen 侧 ClassIslandPluginInstaller 的源目录解析优先级之一即
# /usr/lib/loongpen/classisland-plugin，因此把发布目录安装到同一路径。
# 关键文件缺失时先尝试调用插件构建脚本；构建后仍缺失直接中止，
# 不得静默产出一个不含插件的安装包。
# ---------------------------------------------------------------------------
step "ClassIsland 课程批注协作插件"
PLUGIN_DIR="$SRC/classisland-plugin"
PLUGIN_DIST="$PLUGIN_DIR/dist"
PLUGIN_DLL="Loongpen.ClassIsland.CourseCollab.dll"
# 校验发布目录是否可直接用于打包：关键文件齐全且清单 id 正确
plugin_dist_ready() {
    [ -f "$PLUGIN_DIST/manifest.yml" ] \
        && [ -f "$PLUGIN_DIST/$PLUGIN_DLL" ] \
        && [ -f "$PLUGIN_DIST/icon.png" ] \
        && grep -q '^id:[[:space:]]*loongpen\.coursecollab' "$PLUGIN_DIST/manifest.yml"
}
if ! plugin_dist_ready; then
    echo "==> 插件发布产物缺失或不完整，尝试运行 $PLUGIN_DIR/build.sh 构建"
    if ! command -v dotnet >/dev/null 2>&1; then
        echo "FATAL: 缺少 ClassIsland 插件产物 $PLUGIN_DIST（需 manifest.yml、$PLUGIN_DLL、icon.png），且未找到 dotnet 无法自动构建" >&2
        exit 2
    fi
    if [ ! -f "$PLUGIN_DIR/build.sh" ]; then
        echo "FATAL: 缺少插件构建脚本 $PLUGIN_DIR/build.sh" >&2
        exit 2
    fi
    if ! bash "$PLUGIN_DIR/build.sh"; then
        echo "FATAL: ClassIsland 插件构建失败（$PLUGIN_DIR/build.sh）" >&2
        exit 2
    fi
    if ! plugin_dist_ready; then
        echo "FATAL: 插件构建后仍缺少关键文件：$PLUGIN_DIST 需包含 manifest.yml（id: loongpen.coursecollab）、$PLUGIN_DLL、icon.png" >&2
        exit 2
    fi
fi
mkdir -p "$PKG$LIBDIR/classisland-plugin"
cp -a "$PLUGIN_DIST/." "$PKG$LIBDIR/classisland-plugin/"
# .cipx 是分发格式、.pdb 是调试符号，均不是运行文件，不进入安装目录
rm -f "$PKG$LIBDIR/classisland-plugin"/*.cipx "$PKG$LIBDIR/classisland-plugin"/*.pdb
# 组装后再次断言关键文件存在，防止复制环节静默丢文件
for pf in manifest.yml "$PLUGIN_DLL" icon.png; do
    [ -f "$PKG$LIBDIR/classisland-plugin/$pf" ] || {
        echo "FATAL: 安装目录缺少插件关键文件 $LIBDIR/classisland-plugin/$pf" >&2
        exit 2
    }
done
grep -q '^id:[[:space:]]*loongpen\.coursecollab' \
    "$PKG$LIBDIR/classisland-plugin/manifest.yml" || {
    echo "FATAL: 插件 manifest.yml 的 id 不是 loongpen.coursecollab" >&2
    exit 2
}

# ---------------------------------------------------------------------------
# 2b2. 文档
#
# 自包含 deb 是实际交付物，而 FAQ 内多处引用 BUILD.md/FAQ.md 等相对路径文档
# （第 10 条"详细步骤见 BUILD.md 第 4 节"、第 14 条现场抓日志手册）。缺文档会
# 让现场只能凭记忆排错，故与普通 deb 链（build-deb.sh）对齐，安装同一目录。
# ---------------------------------------------------------------------------
step "文档"
mkdir -p "$PKG/usr/share/doc/loongpen"
for m in "$SRC/docs/"*.md; do
    [ -f "$m" ] || { echo "FATAL: $SRC/docs 下未找到 *.md 文档"; exit 2; }
    cp "$m" "$PKG/usr/share/doc/loongpen/"
done
cp "$SRC/config/loongpen.service" "$PKG/usr/share/doc/loongpen/"

# ---------------------------------------------------------------------------
# 2c. 登录自启与维护脚本
#
# 用户需求：WPS 未启动时无需手动拉起，登录后自动驻留，且 WPS 关闭后继续后台。
# 落地方式与普通 deb 链一致（复用同一批打包输入，避免两套自启配置漂移）：
#   - /etc/xdg/autostart/loongpen.desktop 纯数据文件，dpkg 落盘即生效，
#     是自启的唯一落点；
#   - /usr/lib/systemd/user/loongpen.service 随包安装但不默认启用，管理员可按需
#     用 systemctl --global enable 换取 Restart=on-failure 崩溃自愈，二者只用其一。
# ---------------------------------------------------------------------------
step "登录自启"
mkdir -p "$PKG/etc/xdg/autostart" "$PKG/usr/lib/systemd/user"
cp "$SRC/config/loongpen-autostart.desktop" "$PKG/etc/xdg/autostart/loongpen.desktop"
cp "$SRC/config/loongpen.service" "$PKG/usr/lib/systemd/user/loongpen.service"
cp "$SRC/packaging/debian/postinst" "$PKG/DEBIAN/postinst"
cp "$SRC/packaging/debian/prerm" "$PKG/DEBIAN/prerm"
chmod 755 "$PKG/DEBIAN/postinst" "$PKG/DEBIAN/prerm"

# ---------------------------------------------------------------------------
# 3. 收集全部非 glibc 动态依赖（chroot 内 ldd；迭代至无新增）
# ---------------------------------------------------------------------------
# glibc 家族留给系统；ld-linux 不可替换
collect_deps() {  # 参数：chroot 视角 ELF 路径
    chroot "$FOCAL" ldd "$1" 2>/dev/null | awk '$2=="=>"{print $3}'
}

is_system_lib() {  # glibc 家族不打包
    case "$(basename "$1")" in
        libc.so*|libm.so*|libdl.so*|libpthread*|librt.so*|ld-linux*|libresolv*) return 0 ;;
        *) return 1 ;;
    esac
}

step "收集依赖（迭代至闭合）"
# 待处理队列：二进制 + xcb 插件 + 已拷入的 Qt 库。
# 关键：队列必须是 chroot 内可见的路径。此前用 $PKG 组装树路径
#（/root/loongpen-pkg/...），chroot 内不存在，chroot ldd 静默返回空，
# 导致 xcb 插件与 Qt 库的传递依赖（libxkbcommon-x11/libXcursor 等）
# 全部漏收；目标机运行时混用宿主同名库 ABI 不匹配直接段错误。
# 注意：插件在 /opt/qt6/plugins 下（不在 $QTLIB/libs 下）。此前误写
# $QTLIB/plugins/... ，该路径在 chroot 内不存在 → 插件自身依赖不进入本次
# 迭代收集；依赖闭合校验只在 chroot 内查 "not found"，宿主已存在的同名库
# 查不出来，属静默漏库风险。这里改为与拷贝来源一致的 $QTPLUGINS。
QUEUE="/root/loongpen-bin $QTPLUGINS/platforms/libqxcb.so $QTPLUGINS/tls/libqopensslbackend.so"
# nullglob：Qt 库 glob 无匹配时不把字面量混进扫描队列；空则包不完整，直接中止
shopt -s nullglob
QT6_LIBS=("$FOCAL$QTLIB"/libQt6*.so.6)
shopt -u nullglob
if [[ ${#QT6_LIBS[@]} -eq 0 ]]; then
    echo "FATAL: $FOCAL$QTLIB 下未找到 libQt6*.so.6（Qt 库拷贝失败）" >&2
    exit 2
fi
for f in "${QT6_LIBS[@]}"; do QUEUE="$QUEUE ${f#"$FOCAL"}"; done

COPIED=0
while true; do
    NEW=""
    for elf in $QUEUE; do
        for so in $(collect_deps "$elf"); do
            is_system_lib "$so" && continue
            base="$(basename "$so")"
            [ -e "$PKG$LIBDIR/lib/$base" ] && continue
            cp -L "$FOCAL$so" "$PKG$LIBDIR/lib/"
            NEW="$NEW ${so%/*}/$base"
            COPIED=$((COPIED+1))
        done
    done
    [ -z "$(echo $NEW)" ] && break
    # 新拷入的库也纳入扫描（它们的依赖可能在系统别处）
    QUEUE="$NEW"
done
echo "共收集 $COPIED 个依赖库"

# ---------------------------------------------------------------------------
# 3b. 依赖闭合校验：把组装树放回 chroot 内的标准安装路径，按运行时布局
#     （LD_LIBRARY_PATH 同 wrapper）全量 ldd，任何 "not found" 即中止。
#     防止收集链路静默漏库导致不完整 deb 出厂（此前已有该类缺陷）。
# ---------------------------------------------------------------------------
step "依赖闭合校验"
rm -rf "$FOCAL$LIBDIR"
cp -a "$PKG$LIBDIR" "$FOCAL$LIBDIR"
MISSING=0
while IFS= read -r elf; do
    while IFS= read -r miss; do
        [ -n "$miss" ] || continue
        echo "FATAL: ${elf#$FOCAL} 缺少依赖 $miss" >&2
        MISSING=$((MISSING+1))
    done < <(chroot "$FOCAL" env LD_LIBRARY_PATH="$LIBDIR/lib" \
                 ldd "${elf#$FOCAL}" 2>/dev/null | awk '/not found/{print $1}')
done < <(find "$FOCAL$LIBDIR" -type f ! -name '*.svg' ! -name '*.png')
rm -rf "$FOCAL$LIBDIR"
if [ "$MISSING" -ne 0 ]; then
    echo "FATAL: 共 $MISSING 个依赖缺失，deb 不完整（见上方清单）" >&2
    exit 2
fi
echo "依赖闭合校验通过（无非系统缺失依赖）"

# ---------------------------------------------------------------------------
# 4. control
# ---------------------------------------------------------------------------
step "生成 control"
# 注意：此处 heredoc 必须不加引号，以便 $DEB_ARCH 展开为 chroot 的真实架构。
# 内容中不含其他 $ / 反引号，无意外展开风险。
cat > "$PKG/DEBIAN/control" <<EOF
Package: loongpen
Version: 0.0.2
Section: utils
Priority: optional
Architecture: $DEB_ARCH
Maintainer: loongpen <dev@loongpen.local>
Depends: libc6 (>= 2.31), libx11-6, libxcb1, libxext6, libxtst6,
 libfontconfig1, libfreetype6, xkb-data, ca-certificates, hicolor-icon-theme
Recommends: policykit-1
Description: 教学一体机低延迟 PPT 批注工具（自包含 Qt 运行时）
 独立进程透明叠加于 WPS 全屏放映之上，脏矩形局部刷新实现低延迟
 多点触控软笔批注。内含 Qt 6.2 运行库，无需系统安装 Qt6。
EOF

echo "=== lib/ 清单 ==="
ls "$PKG$LIBDIR/lib/"
echo "=== 插件 ==="
find "$PKG$LIBDIR/plugins" -type f

# ---------------------------------------------------------------------------
# 5. 打包
# ---------------------------------------------------------------------------
# 权限归一化：Windows 侧（9p/drvfs）没有 POSIX 权限元数据，普通 cp 会按
# "源权限 777 & ~umask" 在包内留下 755 的 .desktop/.service/.svg 等纯数据文件。
# 无功能影响，但这属于错误的权限语义，统一归一化后再放开真正的可执行文件。
step "权限归一化"
find "$PKG" -type d -exec chmod 755 {} +
find "$PKG" -type f -exec chmod 644 {} +
chmod 755 "$PKG/usr/bin/loongpen" "$PKG$LIBDIR/bin/loongpen" \
          "$PKG$LIBDIR/install-user-menu.sh" \
          "$PKG$LIBDIR/loongpen-updater" \
          "$PKG$LIBDIR/wps-addon/install-wps-addon.sh" \
          "$PKG/DEBIAN/postinst" "$PKG/DEBIAN/prerm"

step "dpkg-deb 打包"
dpkg-deb --root-owner-group -Zxz --build "$PKG" "$OUT_DEB"
ls -lh "$OUT_DEB"
echo "ALL_DONE"
