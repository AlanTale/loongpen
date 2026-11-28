#!/usr/bin/env bash
# ============================================================================
# lp-addon-merge-test.sh —— 手工安装脚本 install-wps-addon.sh 的 publish.xml 行为
#
# 背景：publish.xml 是 WPS 的加载项列表，用户机器上可能已登记其它加载项。
# 手工兜底脚本必须能在不破坏其它条目的前提下追加 loongpen，否则「装了别的
# 加载项」的机器上脚本静默失效、页码桥缺失。
#
# 用例（以 nobody 用户执行，避免 root 保护分支）：
#   M1 已有其它加载项 → 追加 loongpen，其它条目保留，生成 .bak
#   M2 自闭合 <jsplugins/> → 展开并追加
#   M3 已登记正确的 loongpen → 不重复追加
#   M4 其它加载项写了 enable、而 loongpen 条目缺 enable → 必须判为"需修正"，
#      不得因整份文件里存在 enable="enable_dev" 就误判"已登记并跳过"
#      （缺陷复现：旧实现用整文件 grep enable，WPS 会视该条目未启用而不加载）
#
# 用法：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-addon-merge-test.sh
# ============================================================================
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen/packaging/wps-addon/install-wps-addon.sh"
D=/tmp/lp-addon-merge
PASS=0; FAIL=0
ok(){ echo "[OK] $1"; PASS=$((PASS+1)); }
bad(){ echo "[NG] $1"; FAIL=$((FAIL+1)); }

command -v runuser >/dev/null 2>&1 || { echo "缺少 runuser"; exit 1; }
id nobody >/dev/null 2>&1 || { echo "缺少 nobody 用户"; exit 1; }
rm -rf "$D"; mkdir -p "$D"

install_as_nobody() { # $1 = HOME
    runuser -u nobody -- env HOME="$1" bash "$SRC" >"$1/install.log" 2>&1
}

echo "=== M1 已有其它加载项 ==="
U1="$D/A/.local/share/Kingsoft/wps/jsaddons"
mkdir -p "$U1"
printf '%s\n' '<jsplugins>' '  <jsplugin name="other" version="1.0" type="wpp" url="other_1.0"/>' '</jsplugins>' > "$U1/publish.xml"
chown -R nobody:nogroup "$D/A" 2>/dev/null || chown -R nobody:nobody "$D/A"
install_as_nobody "$D/A" || true
if grep -q 'name="loongpen"' "$U1/publish.xml"; then ok "M1 已追加 loongpen"; else bad "M1 未追加 loongpen"; fi
if grep -q 'name="other"' "$U1/publish.xml"; then ok "M1 其它加载项条目保留"; else bad "M1 其它加载项条目丢失"; fi
if [ -f "$U1/publish.xml.bak" ]; then ok "M1 已生成 .bak 备份"; else bad "M1 缺少 .bak 备份"; fi

echo ""
echo "=== M2 自闭合 <jsplugins/> ==="
U2="$D/B/.local/share/Kingsoft/wps/jsaddons"
mkdir -p "$U2"
printf '%s\n' '<jsplugins/>' > "$U2/publish.xml"
chown -R nobody:nogroup "$D/B" 2>/dev/null || chown -R nobody:nobody "$D/B"
install_as_nobody "$D/B" || true
if grep -q 'name="loongpen"' "$U2/publish.xml"; then ok "M2 自闭合根节点被展开并追加"; else bad "M2 未追加"; fi
if grep -q '</jsplugins>' "$U2/publish.xml"; then ok "M2 根节点闭合正确"; else bad "M2 根节点未闭合"; fi

echo ""
echo "=== M3 已登记正确的 loongpen（幂等） ==="
U3="$D/C/.local/share/Kingsoft/wps/jsaddons"
mkdir -p "$U3"
printf '%s\n' '<jsplugins>' \
  '  <jsplugin name="loongpen" version="1.0.0" type="wpp" url="loongpen_1.0.0" enable="enable_dev" install="null" customDomain=""/>' \
  '</jsplugins>' > "$U3/publish.xml"
chown -R nobody:nogroup "$D/C" 2>/dev/null || chown -R nobody:nobody "$D/C"
BEFORE=$(grep -c 'name="loongpen"' "$U3/publish.xml")
install_as_nobody "$D/C" || true
AFTER=$(grep -c 'name="loongpen"' "$U3/publish.xml")
[ "$BEFORE" -eq 1 ] && [ "$AFTER" -eq 1 ] && ok "M3 条目数量保持 1（未重复追加）" \
    || bad "M3 条目数量变化：$BEFORE → $AFTER"
if grep -q '已登记 loongpen' "$D/C/install.log"; then ok "M3 输出提示已登记"; else bad "M3 未提示已登记"; fi

echo ""
echo "=== M4 其它条目有 enable / loongpen 条目缺 enable ==="
U4="$D/D/.local/share/Kingsoft/wps/jsaddons"
mkdir -p "$U4"
printf '%s\n' '<jsplugins>' \
  '  <jsplugin name="other" version="1.0" type="wpp" url="other_1.0" enable="enable_dev"/>' \
  '  <jsplugin name="loongpen" version="1.0.0" type="wpp" url="loongpen_1.0.0"/>' \
  '</jsplugins>' > "$U4/publish.xml"
chown -R nobody:nogroup "$D/D" 2>/dev/null || chown -R nobody:nobody "$D/D"
install_as_nobody "$D/D" || true
if grep -q '已登记 loongpen（含 enable），跳过注册' "$D/D/install.log"; then
    bad "M4 把别家条目的 enable 误当作 loongpen 已启用（跳过了登记）"
else
    ok "M4 未把整文件 enable 误判为 loongpen 已启用"
fi
if grep -q '已登记 loongpen，但 url 或 enable' "$D/D/install.log"; then
    ok "M4 正确提示 loongpen 条目需修正"
else
    bad "M4 未提示 loongpen 条目需修正"
fi

echo ""
echo "RESULT: PASS=$PASS FAIL=$FAIL"
[ $FAIL -eq 0 ]
