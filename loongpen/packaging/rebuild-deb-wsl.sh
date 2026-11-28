#!/usr/bin/env bash
# ============================================================================
# rebuild-deb-wsl.sh —— WSL 辅助：在原生文件系统内完成**普通 deb** 的构建与打包
#
# 背景：/mnt/d 是 drvfs/9p 挂载，无 POSIX 权限元数据（chmod 无效、权限恒 777），
# dpkg 1.21+ 会以 "control directory has bad permissions 777" 拒绝在该挂载点
# 组装控制目录。packaging/build-deb.sh 已默认用 mktemp -d 在原生 /tmp 组装，
# 因此本脚本只是它的 WSL 入口 —— 不再自行复制 build/debpkg，避免两套打包逻辑漂移。
#
# 修订说明：旧实现断言 build/debpkg 存在（那是更早的组装目录），而 build-deb.sh
# 已改用 mktemp 私有目录，该断言恒失败、脚本必然 exit 2（lp-final.sh 会静默跳过
# 普通 deb 重打包）。现直接调用 build-deb.sh，参数原样透传。
#
# 用法：wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/loongpen/packaging/rebuild-deb-wsl.sh
#   （可加 --no-build：跳过 cmake 构建，仅按 build/stage 现有产物重打包）
# ============================================================================
set -euo pipefail

SRC=/mnt/d/.wuzhou_app/AI/PPT/loongpen

[ -x "$SRC/packaging/build-deb.sh" ] || [ -f "$SRC/packaging/build-deb.sh" ] \
    || { echo "缺少 build-deb.sh: $SRC/packaging/build-deb.sh"; exit 2; }

exec bash "$SRC/packaging/build-deb.sh" "$@"
