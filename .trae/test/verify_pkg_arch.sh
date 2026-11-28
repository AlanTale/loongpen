#!/bin/bash
# ============================================================================
# verify_pkg_arch.sh —— 验证 deb control 的 Architecture 取自 chroot 实际架构，
# 且与 LOONGPEN_EXPECTED_ARCH（本项目固定 amd64）不一致时必须中止。
#
# 运行：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/verify_pkg_arch.sh
# ============================================================================
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen/packaging/selfcontained-deb.sh"
PKG=/tmp/ctl-proof
export PKG
export LOONGPEN_EXPECTED_ARCH=amd64
step() { :; }
export -f step

# 定位 control 段起止
L0=$(grep -n 'step "生成 control"' "$SRC" | cut -d: -f1)
L1=$(grep -n '^EOF$' "$SRC" | awk -F: -v s="$L0" '$1>s{print $1; exit}')
echo "抽取行范围: $L0 .. $L1"

verify() {  # verify 架构值
    rm -rf "$PKG"; mkdir -p "$PKG/DEBIAN"
    DEB_ARCH="$1" bash -c "export PKG=$PKG; step(){ :; }; $(sed -n "${L0},${L1}p" "$SRC")"
    local got
    got=$(grep '^Architecture:' "$PKG/DEBIAN/control")
    if [ "$got" = "Architecture: $1" ]; then
        echo "  PASS: DEB_ARCH=$1 → $got"
    else
        echo "  FAIL: DEB_ARCH=$1 → $got"
        return 1
    fi
}
FAIL=0
verify amd64 || FAIL=$((FAIL+1))

# ---- 架构校验段：chroot 架构必须等于预期 amd64，否则中止（exit 2）----
C0=$(grep -n 'step "架构校验"' "$SRC" | cut -d: -f1)
C1=$(grep -n 'echo "chroot 架构 = ' "$SRC" | cut -d: -f1)
echo "抽取行范围: $C0 .. $C1"
check_arch() {  # check_arch 伪造架构  期望退出码
    local fake="$1" want="$2" got
    FAKE_ARCH="$fake" bash -c "
        FOCAL=$PKG; mkdir -p \$FOCAL
        chroot() { echo \"\$FAKE_ARCH\"; }
        step() { :; }
        $(sed -n "${C0},${C1}p" "$SRC")
    " >/dev/null 2>&1
    got=$?
    if [ "$got" -eq "$want" ]; then
        echo "  PASS: chroot 架构=$fake → exit=$got（期望 $want）"
    else
        echo "  FAIL: chroot 架构=$fake → exit=$got（期望 $want）"
        return 1
    fi
}
check_arch amd64   0 || FAIL=$((FAIL+1))
check_arch arm64   2 || FAIL=$((FAIL+1))
check_arch loong64 2 || FAIL=$((FAIL+1))

echo "=== 结果：FAIL=$FAIL ==="
rm -rf "$PKG"
exit $FAIL
