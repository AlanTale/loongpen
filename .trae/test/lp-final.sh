#!/usr/bin/env bash
# ============================================================================
# lp-final.sh —— 测试统一入口（所有脚本与本文件同目录，日志写入 ./logs）
#
# 用法（必须在 WSL 内以 root 运行）：
#   bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-final.sh            # 核心套件（默认）
#   bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-final.sh --full     # 核心 + 重负载/辅助
#   bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-final.sh --packaging # 核心 + 重打两种 deb
#   bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-final.sh --all      # 全量（含打包）
# ============================================================================
set -u
D="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$D/../.." && pwd)"
MODE="${1:---core}"
TOTAL=0
FAILED=0

run() {  # run 脚本名
    echo ""
    echo "=== $1 ==="
    TOTAL=$((TOTAL + 1))
    if bash "$D/$1"; then
        :
    else
        local rc=$?
        FAILED=$((FAILED + 1))
        echo "[FAIL] $1 (exit $rc)"
    fi
}

core() {
    echo "########## 核心套件：功能 / 页码 / 放映判定 / 输入 / 渲染 ##########"
    run lp-functest.sh
    run lp-regress3.sh
    run lp-dbus-page-test.sh
    run lp-pagetrack-test.sh
    run lp-fullscreen-gate-test.sh
    run lp-addon-perm-test.sh
    run lp-addon-merge-test.sh
    run lp-input-focus-test.sh
    run lp-cmd-channel-test.sh
    run lp-ink-unit.sh
    run lp-ribbon-check.sh
    run lp-softpen-profile.sh
    run lp-update-unit.sh
    run lp-settings-smoke.sh
    run lp-classisland-unit.sh
    run lp-classisland-install-test.sh
    run lp-classisland-protocol-test.sh
}

full() {
    core
    echo ""
    echo "########## 扩展套件：审查单元 / 构建变体 / HiDPI / 延迟 / 端到端 / 性能 ##########"
    run lp-audit-unit.sh
    run lp-hidpi-edge-test.sh
    run lp-latency-audit.sh
    run e2e_test.sh
    run perf_test.sh
    run verify_pkg_arch.sh
    run lp-softpen-render.sh
    run build_variants.sh
    run smoke_nolog.sh
}

packaging() {
    echo ""
    echo "=== 打包：普通 deb ==="
    ( cd "$ROOT/loongpen" || exit 1
      rm -rf build
      bash packaging/build-deb.sh || true   # drvfs 上 dpkg-deb 权限受限，改由下一步在 WSL 原生盘打包
      bash packaging/rebuild-deb-wsl.sh ) || { FAILED=$((FAILED + 1)); echo "[FAIL] 普通 deb 打包"; }
    echo ""
    echo "=== 打包：自包含 deb ==="
    ( cd "$ROOT/loongpen" || exit 1
      LOONGPEN_EXPECTED_ARCH=amd64 bash packaging/selfcontained-deb.sh \
        && cp /root/loongpen-selfcontained.deb packaging/loongpen-selfcontained.deb ) \
        || { FAILED=$((FAILED + 1)); echo "[FAIL] 自包含 deb 打包"; }
    echo ""
    echo "=== 打包：构建日志路径断言 ==="
    TOTAL=$((TOTAL + 1))
    if [ -s /root/sc-build.log ] && grep -aqE 'cmake|Building CXX' /root/sc-build.log; then
        echo "[OK] /root/sc-build.log 非空（规则指定的排错日志路径可用）"
    else
        FAILED=$((FAILED + 1))
        echo "[FAIL] /root/sc-build.log 为空或缺少构建输出（日志被写到了 chroot 内其他路径）"
    fi
    echo ""
    echo "=== 打包：自包含 deb 终验（GLIBC/架构/结构断言）==="
    TOTAL=$((TOTAL + 1))
    if ( cd "$ROOT/loongpen" && LOONGPEN_EXPECTED_ARCH=amd64 bash packaging/verify-selfcontained.sh ); then
        echo "[OK] 自包含 deb 终验通过"
    else
        FAILED=$((FAILED + 1))
        echo "[FAIL] 自包含 deb 终验未通过（产物未覆盖交付目录）"
    fi
    run inspect_deb.sh
    run lp-debcheck.sh
    echo ""
    echo "=== 产物 ==="
    ls -la "$ROOT/loongpen/packaging/"*.deb 2>/dev/null
}

case "$MODE" in
    --core)      core ;;
    --full)      full ;;
    --packaging) core; packaging ;;
    --all)       full; packaging ;;
    *) echo "未知参数：$MODE（可用 --core / --full / --packaging / --all）"; exit 2 ;;
esac

echo ""
echo "============================================================"
echo "执行脚本：$TOTAL 个，失败：$FAILED 个，日志目录：$D/logs"
echo "============================================================"
[ "$FAILED" -eq 0 ]
