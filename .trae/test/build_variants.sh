#!/bin/bash
# ============================================================================
# build_variants.sh —— 多配置构建回归
#   变体 1：Release，默认关闭调试日志（LP_DEBUG 编译为空，探针不应存在于二进制）
#   变体 2：降级路径（无 XTEST / 无 XSHAPE）—— 验证条件编译自洽
# 判据：cfg/build 退出码为 0，且编译日志中 error/warning 计数为 0。
# 运行：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/build_variants.sh
# ============================================================================
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$S/../.." && pwd)/loongpen"
LOGD="$S/logs"
mkdir -p "$LOGD"

FAIL=0

run_variant() {  # run_variant 名称 构建目录 cfg附加参数...
    local name="$1" dir="$2"; shift 2
    local cfg="$LOGD/variant-$name-cfg.log"
    local bld="$LOGD/variant-$name-build.log"
    echo ""
    echo "=== 变体：$name（$dir） ==="
    rm -rf "$dir"
    cmake -S "$SRC" -B "$dir" -DCMAKE_BUILD_TYPE=Release "$@" > "$cfg" 2>&1
    local ec=$?
    if [ $ec -ne 0 ]; then
        echo "  FAIL: cmake 配置失败 exit=$ec"; tail -10 "$cfg"; FAIL=$((FAIL+1)); return
    fi
    cmake --build "$dir" -j"$(nproc)" > "$bld" 2>&1
    ec=$?
    local nerr nwarn
    nerr=$(grep -aci 'error:'  "$bld" || true)
    nwarn=$(grep -aci 'warning:' "$bld" || true)
    if [ $ec -ne 0 ]; then
        echo "  FAIL: 编译失败 exit=$ec"; grep -aE 'error:' "$bld" | head -20; FAIL=$((FAIL+1)); return
    fi
    echo "  编译 exit=0  error=$nerr  warning=$nwarn"
    [ "$nerr" -eq 0 ] || { grep -aE 'error:' "$bld" | head -10; FAIL=$((FAIL+1)); }
    [ "$nwarn" -eq 0 ] || { grep -aE 'warning:' "$bld" | head -10; FAIL=$((FAIL+1)); }
    ls -l "$dir/src/loongpen" 2>/dev/null | sed 's/^/  /' || { echo "  FAIL: 未产出二进制"; FAIL=$((FAIL+1)); }
}

# 变体 1：Release，显式关闭调试日志（探针须被编译为空）
run_variant nolog "$HOME/lp-build-nolog" -DLOONGPEN_ENABLE_DEBUG_LOG=OFF

# 变体 2：降级路径，模拟目标机缺 xtst / xshape 头
run_variant degrade "$HOME/lp-build-deg" \
    -DCMAKE_CXX_FLAGS="-DLOONGPEN_NO_XTEST=1 -DLOONGPEN_NO_XSHAPE=1"

# 变体 1 的二进制品附加校验：探针字符串不得残留
echo ""
echo "=== 变体 nolog 二进制探针残留检查 ==="
if grep -aq "AddSegment 页=" "$HOME/lp-build-nolog/src/loongpen"; then
    echo "  FAIL: 关闭调试日志后仍残留 RENDER 探针字符串"; FAIL=$((FAIL+1))
else
    echo "  PASS: 无调试日志探针字符串残留"
fi

echo ""
echo "=== 结果：FAIL=$FAIL ==="
exit $FAIL