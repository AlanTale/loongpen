# loongpen

麒麟 V10（x64 / AMD64）上 WPS 全屏放映的低延迟批注工具：Qt6 / C++17 / X11，
WPS 全屏放映时自动浮现双侧镜像侧边栏，支持软笔批注、橡皮擦除、输入穿透与真实页码跟随。

> 当前状态：功能开发中。本仓库用于源码管理与安装包发布；正式开源（含许可证）将在
> 功能完善后进行。在此之前，未附许可证即表示保留所有权利。

## 目录

| 路径 | 说明 |
| --- | --- |
| `loongpen/` | 程序源码、打包脚本、文档与回归测试入口 |
| `loongpen/src/` | C++ 源码（WPS 状态链路 / 笔迹输入与渲染 / X11 叠加层 / UI） |
| `loongpen/packaging/` | deb 打包、WPS 加载项、自包含运行时 |
| `loongpen/docs/` | 构建、FAQ 与延迟审计文档 |
| `.trae/test/` | 回归与验证脚本（WSL + Xvfb 运行） |

## 构建

依赖：Qt ≥ 6.2（Widgets / DBus / Gui）、libx11 / libxcb（xext、xtst 可选）。

```bash
cmake -S loongpen -B loongpen/build -DCMAKE_BUILD_TYPE=Release
cmake --build loongpen/build -j"$(nproc)"
```

详细说明见 [loongpen/docs/BUILD.md](loongpen/docs/BUILD.md)，常见问题见
[loongpen/docs/FAQ.md](loongpen/docs/FAQ.md)。

## 发布与自动更新

- 推送 `v*` 标签会触发 `.github/workflows/release.yml`：构建普通 deb（依赖系统 Qt6），
  生成 `version.json` 与 `SHA256SUMS`，作为 Release 附件发布；
- 自包含 deb（内置 Qt6 运行时）需在带 focal chroot 的本地环境构建，暂由维护者手工
  上传到同一 Release；
- 发布前必须同步修改 `loongpen/packaging/debian/control` 与 `loongpen/CMakeLists.txt`
  的版本号，CI 会校验标签与包版本一致。
