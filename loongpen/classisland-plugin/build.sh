#!/usr/bin/env bash
# 课程批注协作插件构建脚本
# 1) dotnet publish -c Release -f net8.0 输出发布目录到 dist/
# 2) 校验关键文件齐全（入口 DLL、manifest.yml、icon.png、README.md）
# 3) 用标准 ZIP 打包生成 dist/Loongpen.ClassIsland.CourseCollab.cipx
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT="Loongpen.ClassIsland.CourseCollab.csproj"
DLL_NAME="Loongpen.ClassIsland.CourseCollab.dll"
CIPX_NAME="Loongpen.ClassIsland.CourseCollab.cipx"
DIST="$SCRIPT_DIR/dist"

if ! command -v dotnet >/dev/null 2>&1; then
    echo "错误：未找到 dotnet 命令，请先安装 .NET 8 SDK 并将其加入 PATH。" >&2
    exit 1
fi

if [ ! -f "$SCRIPT_DIR/$PROJECT" ]; then
    echo "错误：未找到工程文件 $SCRIPT_DIR/$PROJECT。" >&2
    exit 1
fi

# 在 /mnt/<盘符>（drvfs）上直接编译容易出现文件锁与性能问题，
# 此时改在原生临时目录构建，再把发布结果回填到工作区 dist/。
BUILD_DIR="$SCRIPT_DIR"
NATIVE_TMP=""
cleanup() {
    if [ -n "$NATIVE_TMP" ] && [ -d "$NATIVE_TMP" ]; then
        rm -rf "$NATIVE_TMP"
    fi
}
trap cleanup EXIT

case "$SCRIPT_DIR" in
    /mnt/*)
        NATIVE_TMP="$(mktemp -d "${TMPDIR:-/tmp}/lp-course-collab-build.XXXXXX")"
        echo "==> 检测到 drvfs 路径，改在临时原生目录构建：$NATIVE_TMP"
        # 复制除构建产物、测试与 dist 之外的所有源文件（自动覆盖后续新增的源文件与资源目录）
        tar -C "$SCRIPT_DIR" \
            --exclude='./bin' --exclude='./obj' --exclude='./dist' \
            --exclude='./tests' --exclude='./*.sln' \
            -cf - . | tar -C "$NATIVE_TMP" -xf -
        BUILD_DIR="$NATIVE_TMP"
        ;;
esac

PUBLISH_DIR="$BUILD_DIR/dist_publish"
rm -rf "$PUBLISH_DIR"

echo "==> 发布插件（Release / net8.0）"
if ! dotnet publish "$BUILD_DIR/$PROJECT" -c Release -f net8.0 -o "$PUBLISH_DIR" --nologo; then
    echo "错误：dotnet publish 执行失败，请检查上方编译输出。" >&2
    exit 1
fi

if [ ! -d "$PUBLISH_DIR" ]; then
    echo "错误：未生成发布目录 $PUBLISH_DIR。" >&2
    exit 1
fi

echo "==> 组装 dist 目录"
rm -rf "$DIST"
mkdir -p "$DIST"
cp -a "$PUBLISH_DIR/." "$DIST/"

# 补齐可能未自动复制到发布目录的清单/图标/说明文件
for f in manifest.yml icon.png README.md; do
    if [ ! -f "$DIST/$f" ]; then
        cp "$SCRIPT_DIR/$f" "$DIST/$f"
    fi
done

# 发布目录不需要调试符号
rm -f "$DIST"/*.pdb

# 断言关键文件齐全，缺失时给出明确错误
MISSING=0
for f in "$DLL_NAME" manifest.yml icon.png README.md; do
    if [ ! -f "$DIST/$f" ]; then
        echo "错误：发布目录缺少关键文件 $f（$DIST/$f）。" >&2
        MISSING=1
    fi
done
if [ "$MISSING" -ne 0 ]; then
    exit 2
fi

# 校验工程版本号与 manifest.yml 的 version 一致，避免程序集与清单版本漂移
CSPROJ_VERSION="$(sed -n 's:.*<Version>\(.*\)</Version>.*:\1:p' "$SCRIPT_DIR/$PROJECT" | head -1 | tr -d '\r' | tr -d '[:space:]')"
MANIFEST_VERSION="$(sed -n 's/^version:[[:space:]]*//p' "$DIST/manifest.yml" | head -1 | tr -d '\r' | tr -d '[:space:]')"
if [ -n "$CSPROJ_VERSION" ] && [ "$CSPROJ_VERSION" != "$MANIFEST_VERSION" ]; then
    echo "错误：工程版本号（$CSPROJ_VERSION）与 manifest.yml 的 version（$MANIFEST_VERSION）不一致。" >&2
    exit 6
fi

echo "==> 打包 $CIPX_NAME"
rm -f "$DIST/$CIPX_NAME"
if command -v zip >/dev/null 2>&1; then
    (cd "$DIST" && zip -q -r -X "$CIPX_NAME" . -x "$CIPX_NAME")
elif command -v python3 >/dev/null 2>&1; then
    python3 - "$DIST" "$CIPX_NAME" <<'PY'
import os
import sys
import zipfile

dist_dir, zip_name = sys.argv[1], sys.argv[2]
out_path = os.path.join(dist_dir, zip_name)
with zipfile.ZipFile(out_path, "w", zipfile.ZIP_DEFLATED) as zf:
    for root, dirs, files in os.walk(dist_dir):
        dirs.sort()
        for name in sorted(files):
            full = os.path.join(root, name)
            rel = os.path.relpath(full, dist_dir).replace(os.sep, "/")
            if rel == zip_name:
                continue
            zf.write(full, rel)
PY
else
    echo "错误：未找到 zip 或 python3，无法生成 $CIPX_NAME。" >&2
    exit 3
fi

if [ ! -f "$DIST/$CIPX_NAME" ]; then
    echo "错误：生成 $CIPX_NAME 失败。" >&2
    exit 4
fi

# 校验 .cipx（ZIP 格式）内确实包含关键文件，确保可直接用于 ClassIsland 扩展安装
if command -v unzip >/dev/null 2>&1; then
    CIPX_LIST="$(unzip -Z1 "$DIST/$CIPX_NAME")"
elif command -v python3 >/dev/null 2>&1; then
    CIPX_LIST="$(python3 -c 'import sys, zipfile; print("\n".join(zipfile.ZipFile(sys.argv[1]).namelist()))' "$DIST/$CIPX_NAME")"
else
    echo "错误：未找到 unzip 或 python3，无法校验 $CIPX_NAME。" >&2
    exit 5
fi
for f in "$DLL_NAME" manifest.yml icon.png; do
    if ! grep -qx "$f" <<<"$CIPX_LIST"; then
        echo "错误：$CIPX_NAME 内缺少关键文件 $f。" >&2
        exit 5
    fi
done

echo "==> 构建完成：$DIST"
ls -lh "$DIST"
