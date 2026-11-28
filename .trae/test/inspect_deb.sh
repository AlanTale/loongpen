#!/bin/bash
# ============================================================================
# inspect_deb.sh —— deb 交付物架构回归断言（目标平台：AMD64 / x86_64）
#
# 目标机为 x64（AMD64）+ 麒麟 V10，包内 control 架构与 ELF 架构必须一致为
# amd64 / x86-64。历史上 control 写死过其它架构，目标机 dpkg 会直接拒装：
#   "package architecture (...) does not match system (amd64)"
# 本脚本对 packaging/ 下每个 deb 做架构断言，不匹配即 FAIL，用于出厂前拦截。
#
# 运行：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/inspect_deb.sh
# ============================================================================
set -u
S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DIR="$(cd "$S/../.." && pwd)/loongpen/packaging"
PASS=0; FAIL=0
ok()  { echo "    PASS: $1"; PASS=$((PASS+1)); }
bad() { echo "    FAIL: $1"; FAIL=$((FAIL+1)); }

shopt -s nullglob
DEBS=("$DIR"/*.deb)
shopt -u nullglob
if [ ${#DEBS[@]} -eq 0 ]; then
    echo "packaging/ 下无 deb 产物（尚未打包）。"
    echo "提示：打包后重跑本脚本可对架构做出厂前断言。"
    echo "=== 结果：PASS=$PASS FAIL=$FAIL（跳过）==="
    exit 0
fi

for f in "${DEBS[@]}"; do
    echo "===== $(basename "$f") ====="
    arch=$(dpkg-deb -f "$f" Architecture 2>/dev/null)
    echo "  control Architecture: $arch"
    dpkg-deb -f "$f" Package Version Depends | sed 's/^/  /'
    case "$arch" in
        amd64|x86_64) ok "control 架构为 AMD64" ;;
        *) bad "control 架构=$arch，目标机 amd64 将拒装" ;;
    esac

    X=$(mktemp -d)
    dpkg-deb -x "$f" "$X" 2>/dev/null
    for b in "$X/usr/lib/loongpen/bin/loongpen" "$X/usr/bin/loongpen"; do
        # -L 跟随符号链接；只有真正的 ELF 才做架构断言
        #（/usr/bin/loongpen 是启动用 shell 脚本，不做架构断言）
        [ -f "$b" ] || continue
        desc=$(file -bL "$b")
        echo "  $(basename "$b"): $desc"
        case "$desc" in
            *ELF*x86-64*) ok "$(basename "$b") 为 x86-64 ELF" ;;
            *ELF*) bad "$(basename "$b") 为 ELF 但非 x86-64：$desc" ;;
            *) echo "    （非 ELF，跳过架构断言）" ;;
        esac
    done
    qt=$(ls "$X/usr/lib/loongpen/lib/"libQt6Core.so.6* 2>/dev/null | head -1)
    if [ -n "$qt" ]; then
        qdesc=$(file -bL "$qt")
        echo "  libQt6Core: $qdesc"
        case "$qdesc" in
            *ELF*x86-64*) ok "随包 Qt 为 x86-64" ;;
            *ELF*) bad "随包 Qt 为 ELF 但非 x86-64：$qdesc" ;;
            *) bad "随包 Qt 不是 ELF：$qdesc" ;;
        esac
    elif [ -d "$X/usr/lib/loongpen/lib" ]; then
        bad "包内存在 lib 目录但缺少 libQt6Core.so.6（不完整产物）"
    else
        echo "  （普通 deb 未内置 Qt，走系统依赖，跳过随包 Qt 断言）"
    fi
    rm -rf "$X"
    echo
done

echo "=== 结果：PASS=$PASS FAIL=$FAIL ==="
[ "$FAIL" -eq 0 ]
