#!/bin/sh
# ============================================================================
# install-wps-addon.sh —— 把 loongpen 的 WPS 演示加载项装到当前用户（无需 root）
#
# 【一般不需要手工运行】loongpen 登录自启时会自动完成同样的事：
#   以桌面用户身份复制加载项，并安全合并 publish.xml（保留其它加载项）。
#   本脚本保留为手工兜底：自动安装失败、或需要给某个未登录用户单独安装时使用。
#
# 加载项是 loongpen 获取「WPS 真实页码 / 真实翻页」的官方通道：
#   WPS 内置 Chromium 运行本加载项 → 订阅 WPS 演示事件 → HTTP POST 到
#   127.0.0.1:39674 → loongpen 的 WpsBridge 接收 → PageTracker 判定真实翻页。
#
# 安装位置（WPS 官方文档给出的 Linux 加载项目录）：
#   ~/.local/share/Kingsoft/wps/jsaddons/<加载项名>_<版本>/
#   目录名与 publish.xml 里 url 的取值必须一致，且 url 是**相对 jsaddons 的
#   子目录名**（不是 file:// 绝对路径）——与 wpsjs build --exe 的离线包布局一致。
#
# 【重要】本脚本无法在开发机验证（开发环境没有 WPS）。首次现场部署请按
#         文末的验证步骤逐条确认；若加载项未被 WPS 加载，见「备选部署方式」。
# ============================================================================
set -e

# 必须以桌面登录用户本人执行：以 root 运行时 HOME 指向 /root，加载项会装到
# 对桌面用户无效的位置（WPS 读的是 ~/.local/share/Kingsoft/wps/jsaddons），
# 且 root 属主会让 loongpen 后续的自动安装因 publish.xml 不可写而失败。
# 需要为其他用户安装时用 `sudo -u <用户名>`，不要直接 sudo/su root。
if [ "$(id -u)" -eq 0 ]; then
    echo "错误：请以桌面登录用户本人执行本脚本（不要使用 sudo/root）。" >&2
    echo "      以 root 运行会把加载项装到 /root，对桌面用户无效。" >&2
    echo "      确需为其他用户安装：sudo -u <用户名> \"$0\"" >&2
    exit 2
fi

# HOME 必须存在：安装目标是 $HOME/.local/...，若该变量为空会退化成
# "/.local/share/..."（以 root 或对根目录可写时真的会写进去）。
# loongpen 自身的自动安装（WpsAddonInstaller）对同一情况已有显式拒绝，
# 这里保持一致。
if [ -z "${HOME:-}" ] || [ ! -d "$HOME" ]; then
    echo "错误：HOME 未设置或不存在（'${HOME:-}'），无法确定用户加载项目录" >&2
    exit 2
fi

SELF=$(dirname "$(readlink -f "$0")")
# 本脚本与加载项文件同目录部署（deb 装到 /usr/lib/loongpen/wps-addon/）；
# 若从仓库根目录调用则回退到 ./wps-addon 子目录。刻意用 if 而非 && 短路，
# 以免依赖不同 shell 对 set -e 与"非末位命令失败"的处理差异。
if [ -f "$SELF/ribbon.xml" ] && [ -f "$SELF/main.js" ] && [ -f "$SELF/index.html" ] \
   && [ -f "$SELF/manifest.xml" ]; then
    SRC="$SELF"
elif [ -f "$SELF/wps-addon/ribbon.xml" ] && [ -f "$SELF/wps-addon/index.html" ]; then
    SRC="$SELF/wps-addon"
else
    echo "错误：未找到加载项文件（index.html / main.js / ribbon.xml / manifest.xml），查找目录：$SELF" >&2
    exit 2
fi

ADDON_ROOT="$HOME/.local/share/Kingsoft/wps/jsaddons"
DEST_NAME="loongpen_1.0.0"          # 必须与 src/wps/WpsAddonInstaller.cpp 的 addonDirName() 一致
DEST="$ADDON_ROOT/$DEST_NAME"
mkdir -p "$DEST"

# 内容相同就不覆盖：WPS 会在加载项目录里自行生成/校验 index.html，
# 每次运行都 cp 一遍会让 WPS 判定"加载项已被修改"（社区反馈的
# Main resource content verification failed）。只在内容真的不同时写。
for f in index.html manifest.xml ribbon.xml main.js; do
    if [ -f "$DEST/$f" ] && cmp -s "$SRC/$f" "$DEST/$f"; then
        :
    else
        cp "$SRC/$f" "$DEST/$f"
        echo "已更新：$DEST/$f"
    fi
done
echo "加载项文件已就位：$DEST"

# publish.xml：加载项列表文件（WPS 启动时读取它决定加载哪些加载项）。
# 结构依据官方 wpsjs 离线安装器（src/lib/build.js::CreatePublishXml）：
#   <jsplugin name type url version enable="enable_dev" install="null" customDomain=""/>
# 其中 enable 不可省略：官方 publish.html 按该字段判断加载项是否已启用。
# 【保留其它加载项】文件已存在时绝不整文件重写：
#   - 已登记 loongpen、url 与 enable 均正确 → 跳过；
#   - 已登记但 url/enable 不符（如旧版条目缺少 enable）→ 只提示手工修正；
#   - 未登记 loongpen（可能登记着其它加载项）→ 在 </jsplugins> 前插入本条目，
#     其余内容原样保留（写前备份 .bak）。旧版实现只提示、不改文件，导致装了
#     别的加载项的机器上本脚本实际不生效、页码桥静默缺失。
PUBLISH="$ADDON_ROOT/publish.xml"
ENTRY="<jsplugin name=\"loongpen\" version=\"1.0.0\" type=\"wpp\" url=\"$DEST_NAME\" enable=\"enable_dev\" install=\"null\" customDomain=\"\"/>"
if [ -f "$PUBLISH" ]; then
    # 必须只看 **loongpen 条目本身** 的 url/enable：旧实现用整份文件 grep
    # enable="enable_dev"，而机器上其它加载项通常也写该值，于是"本条目是旧格式
    # （缺 enable）"会被误判成"已就绪"并跳过登记 —— WPS 视其未启用，加载项
    # 装了也不加载，页码桥静默缺失。
    LP_ENTRY="$(awk 'match($0, /<jsplugin[^>]*name="loongpen"[^>]*>/) { print substr($0, RSTART, RLENGTH); exit }' "$PUBLISH" 2>/dev/null)"
    if [ -n "$LP_ENTRY" ]; then
        has_url=0
        has_enable=0
        case "$LP_ENTRY" in
            *"url=\"$DEST_NAME\""*) has_url=1 ;;
        esac
        case "$LP_ENTRY" in
            *'enable="enable_dev"'*) has_enable=1 ;;
        esac
        if [ "$has_url" = 1 ] && [ "$has_enable" = 1 ]; then
            echo "publish.xml 已登记 loongpen（含 enable），跳过注册（加载项文件已刷新）"
        else
            echo "警告：$PUBLISH 已登记 loongpen，但 url 或 enable 与官方离线条目不一致。请手工改为："
            echo "        $ENTRY"
        fi
    else
        # 插入到 </jsplugins> 之前；同时兼容 <jsplugins/> 自闭合写法。
        # 先写临时文件再 mv，避免 sed -i 在各发行版上的权限/链接差异。
        TMP="$PUBLISH.tmp.$$"
        if awk -v entry="  $ENTRY" '
            index($0, "<jsplugins/>") {
                gsub(/<jsplugins\/>/, "<jsplugins>\n" entry "\n</jsplugins>")
                done = 1
                print
                next
            }
            index($0, "</jsplugins>") && !done {
                print entry
                done = 1
            }
            { print }
            END { if (!done) exit 1 }
        ' "$PUBLISH" > "$TMP" 2>/dev/null; then
            cp "$PUBLISH" "$PUBLISH.bak" 2>/dev/null || true
            mv "$TMP" "$PUBLISH"
            chmod 644 "$PUBLISH" 2>/dev/null || true
            echo "publish.xml 已追加 loongpen 条目（保留其它加载项，原文件备份为 $PUBLISH.bak）"
        else
            rm -f "$TMP"
            echo "警告：无法自动向 $PUBLISH 插入 loongpen 条目（根节点不是 <jsplugins>）。"
            echo "      请手工追加下面一行后重启 WPS："
            echo "        $ENTRY"
        fi
    fi
else
    cat > "$PUBLISH" <<EOF
<jsplugins>
  $ENTRY
</jsplugins>
EOF
    echo "加载项列表已写入：$PUBLISH"
fi

cat <<'MSG'

=== 现场验证步骤（首次部署必做）===

0) WPS 若未加载任何加载项（功能区无自定义选项卡、Console 无 [loongpen] 输出）：
   依次打开「工具 → 宏安全性 → 可靠发行商」，
   勾选「信任对于 wpsjs 项目的访问」，完全退出 WPS（含后台进程）后重启再试。

1) 确认加载项已被 WPS 加载
   启动 WPS 演示（wpp）→ 按 Alt+F12 打开加载项调试器 → Console 里应出现：
     [loongpen] 事件订阅成功数 N        （N >= 3 才算事件可用）
   看不到任何 [loongpen] 输出 = 加载项没被加载，见下方「备选部署方式」。

2) 确认 loongpen 侧桥已连通
   LOONGPEN_DEBUG=1 /usr/bin/loongpen 2>/tmp/lp.log
   grep "加载项桥" /tmp/lp.log
   应出现「WPS 加载项桥已连通（真实页码来源可用）」。

3) 放映中翻一页，loongpen 日志应出现：
     [LP PAGE] 确认真实翻页 → N（来源 wps-addon）

4) 在带动画的页上只点击播放动效（不翻页），loongpen 日志应只有：
     [LP PAGE] 页内动画步进（页码保持 N，单击索引=k）
   而**不应**出现「确认真实翻页」—— 这是"动画不切批注页"的关键证据。

=== 备选部署方式（若 publish.xml 不被识别）===
  · 方式一（推荐）：用官方 wpsjs 工具重新发布本加载项
        npm install -g wpsjs
        cd <加载项目录> && wpsjs publish
    再按 wpsjs 输出的 publish.html 页面安装（WPS 会自行写 publish.xml）。
  · 方式二（老版 WPS / 机构版）：改 oem.ini 走 jsplugins.xml
        在 <WPS安装目录>/office6/cfgs/oem.ini 追加：
            [Support]
            JsApiPlugin = true
            JSPluginsServer = <jsplugins.xml 的可访问地址>
        并把 <jsplugins><jsplugin name="loongpen" version="1.0.0"
        type="wpp" url="file://<加载项目录>"/></jsplugins> 部署到该地址。
    注意：WPS 个人版 12.1.0.16910 起限制了 oem.ini 加载方式，仅机构版/专业版可用。

=== 卸载 ===
  本加载项装在当前用户目录（$HOME），不会随 loongpen 卸载（dpkg -r）自动删除。
  不再使用 loongpen 时请手工清理，否则 WPS 每次启动都会尝试加载已删除的加载项：
    rm -rf ~/.local/share/Kingsoft/wps/jsaddons/loongpen_1.0.0
  # 若从旧版本升级而来，旧目录也可一并删除：
  rm -rf ~/.local/share/Kingsoft/wps/jsaddons/loongpen
    再检查 ~/.local/share/Kingsoft/wps/jsaddons/publish.xml：
    只登记了 loongpen 一项就直接删该文件；还登记着其它加载项则只删 loongpen 条目。
MSG
