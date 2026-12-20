#!/usr/bin/env bash
# ============================================================================
# lp-classisland-unit.sh —— ClassIsland 课程批注协作插件 .NET 单元测试
#
# 行为：
#   1) 把 loongpen/classisland-plugin 复制到 WSL 原生临时目录（排除 bin/obj/dist），
#      不写入工作区源码树；
#   2) 执行 dotnet test -c Release，解析通过/失败计数并输出摘要；
#      缺少 dotnet 时明确报错并非零退出（与其它套件一致：缺依赖即失败）；
#   3) 若工作区插件发布目录 dist/ 存在，只读校验 manifest.yml 与入口 DLL。
#
# 日志：/root/lp-classisland-unit.log
# 用法：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-classisland-unit.sh
# ============================================================================
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$S/../.." && pwd)"
PLUGIN="$ROOT/loongpen/classisland-plugin"
TESTS_PROJ="$PLUGIN/tests/Loongpen.ClassIsland.CourseCollab.Tests/Loongpen.ClassIsland.CourseCollab.Tests.csproj"
D=/root/lp-classisland-unit
LOG=/root/lp-classisland-unit.log
PASS=0
FAIL=0
ok()  { echo "[OK] $1"; PASS=$((PASS + 1)); }
bad() { echo "[NG] $1"; FAIL=$((FAIL + 1)); }
cleanup() {
    rm -rf "$D"
    return 0
}
trap cleanup EXIT

if ! command -v dotnet >/dev/null 2>&1; then
    echo "[NG] 缺少 dotnet 命令：请安装 .NET 8 SDK 并加入 PATH（本套件缺依赖即失败）"
    exit 1
fi
if [ ! -d "$PLUGIN" ] || [ ! -f "$TESTS_PROJ" ]; then
    echo "[NG] 未找到插件工程或测试工程：$PLUGIN"
    exit 1
fi
if ! command -v tar >/dev/null 2>&1; then
    echo "[NG] 缺少 tar 命令"
    exit 1
fi

rm -rf "$D"
mkdir -p "$D/plugin"
: >"$LOG"

echo "=== 1. 复制插件工程到临时原生目录（不触碰工作区）==="
tar -C "$PLUGIN" \
    --exclude='./bin' --exclude='./obj' --exclude='./dist' \
    --exclude='bin' --exclude='obj' \
    -cf - . 2>>"$LOG" | tar -C "$D/plugin" -xf - 2>>"$LOG"
if [ -f "$D/plugin/tests/Loongpen.ClassIsland.CourseCollab.Tests/Loongpen.ClassIsland.CourseCollab.Tests.csproj" ]; then
    ok "插件工程已复制到临时目录（排除 bin/obj/dist）"
else
    bad "复制插件工程失败（见 $LOG）"
    tail -30 "$LOG"
    echo ""
    echo "RESULT: PASS=$PASS FAIL=$FAIL"
    exit 1
fi

echo ""
echo "=== 2. 运行 .NET 单元测试（dotnet test -c Release）==="
TEST_PROJ="$D/plugin/tests/Loongpen.ClassIsland.CourseCollab.Tests/Loongpen.ClassIsland.CourseCollab.Tests.csproj"
export DOTNET_CLI_TELEMETRY_OPTOUT=1
export DOTNET_NOLOGO=1
export DOTNET_SKIP_FIRST_TIME_EXPERIENCE=1
dotnet test "$TEST_PROJ" -c Release --nologo >>"$LOG" 2>&1
RC=$?

SUMMARY=$(grep -aE '^(Passed!|Failed!)' "$LOG" | tail -1)
PASSED_CNT=$(printf '%s' "$SUMMARY" | sed -n 's/.*Passed: *\([0-9][0-9]*\).*/\1/p')
FAILED_CNT=$(printf '%s' "$SUMMARY" | sed -n 's/.*Failed: *\([0-9][0-9]*\).*/\1/p')
TOTAL_CNT=$(printf '%s' "$SUMMARY" | sed -n 's/.*Total: *\([0-9][0-9]*\).*/\1/p')
PASSED_CNT=${PASSED_CNT:-0}
FAILED_CNT=${FAILED_CNT:-0}
TOTAL_CNT=${TOTAL_CNT:-0}

echo "    进程退出码=$RC 摘要：${SUMMARY:-<无>}"
if [ "$RC" -eq 0 ] && [ "$FAILED_CNT" -eq 0 ] && [ "$PASSED_CNT" -gt 0 ]; then
    ok ".NET 插件单元测试通过（通过 $PASSED_CNT / 总计 $TOTAL_CNT，失败 $FAILED_CNT）"
else
    bad ".NET 插件单元测试失败（退出码=$RC，通过 $PASSED_CNT，失败 $FAILED_CNT，总计 $TOTAL_CNT）"
    echo "    ---- 日志尾部（$LOG）----"
    tail -60 "$LOG"
fi

echo ""
echo "=== 3. 发布产物读校验（仅读工作区 dist，不修改）==="
WORK_DIST="$PLUGIN/dist"
ENTRY_DLL="Loongpen.ClassIsland.CourseCollab.dll"
if [ -d "$WORK_DIST" ]; then
    if [ -f "$WORK_DIST/manifest.yml" ]; then
        ok "dist/manifest.yml 存在"
        if grep -qE '^id:[[:space:]]*loongpen\.coursecollab[[:space:]]*$' "$WORK_DIST/manifest.yml" \
            && grep -qE "^entranceAssembly:[[:space:]]*$ENTRY_DLL[[:space:]]*$" "$WORK_DIST/manifest.yml"; then
            ok "dist/manifest.yml 的 id 与 entranceAssembly 正确"
        else
            bad "dist/manifest.yml 的 id/entranceAssembly 不符合约定"
        fi
    else
        bad "dist/manifest.yml 缺失"
    fi
    if [ -f "$WORK_DIST/$ENTRY_DLL" ] && [ -s "$WORK_DIST/$ENTRY_DLL" ]; then
        ok "dist/$ENTRY_DLL 存在且非空"
    else
        bad "dist/$ENTRY_DLL 缺失或为空"
    fi
    [ -f "$WORK_DIST/icon.png" ] && ok "dist/icon.png 存在" || bad "dist/icon.png 缺失"
    [ -f "$WORK_DIST/Loongpen.ClassIsland.CourseCollab.cipx" ] \
        && ok "dist/Loongpen.ClassIsland.CourseCollab.cipx 存在" \
        || bad "dist/Loongpen.ClassIsland.CourseCollab.cipx 缺失"
else
    echo "    提示：工作区 dist/ 不存在，跳过发布产物读校验（避免与打包流程冲突）"
fi

echo ""
echo "RESULT: PASS=$PASS FAIL=$FAIL"
[ "$FAIL" -eq 0 ]
