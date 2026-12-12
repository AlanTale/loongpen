# loongpen 自动更新专项审查方案

- 审查对象：自动更新子系统（检查 / 下载 / 校验 / 安装 / 重启 / UI / 打包）
- 审查日期：2026-12-06
- 目标平台：麒麟 V10 / x64（X11），Qt 6.2，常驻后台单实例

## 1. 审查范围

| 层级 | 文件 |
| --- | --- |
| 状态机 | `src/update/UpdateController.{h,cpp}` |
| 网络检查 | `src/update/UpdateChecker.{h,cpp}` |
| 下载与校验 | `src/update/UpdateDownloader.{h,cpp}` |
| 清单与版本 | `src/update/UpdateManifest.{h,cpp}` |
| 配置与时间窗 | `src/update/UpdateConfig.{h,cpp}` |
| 授权安装 | `src/update/UpdateInstaller.{h,cpp}` |
| 安装助手 | `packaging/debian/loongpen-updater`、`local.loongpen.updater.policy` |
| UI 展示 | `src/ui/AboutPage.*`、`src/ui/SettingsStatus.h`、`src/ui/Theme.cpp`、`main.cpp` 更新装配 |
| 打包输入 | `packaging/build-deb.sh`、`packaging/selfcontained-deb.sh`、`config/update.ini` |
| 文档与测试 | `docs/auto-update.md`、`.trae/test/lp-update-unit.sh`、`lp-settings-smoke.sh` |

不包含：WPS 加载项、笔迹渲染、窗口跟踪、DPI（仅在重启/放映判定上与更新有交集）。

## 2. 审查维度与校验标准

| 维度 | 校验标准 |
| --- | --- |
| 功能正确性 | 状态迁移互斥且不回退；手动/自动路径语义一致；按钮文案与可执行动作一致；时间窗、放映/批注延后生效 |
| 安全性 | 只允许 HTTPS；SHA-256 全覆盖校验；路径/文件名不可穿越；凭据不进日志/命令行；root 助手最小权限；重定向不可降级 |
| 健壮性 | 网络超时、断点续传、Range 不一致、磁盘不足、清单异常、进程并发、配置损坏均有确定行为，不挂死、不泄漏、不永久卡死 |
| 性能 | 清单体积与下载体积有上限；UI 不阻塞；单实例网络请求不叠加 |
| 兼容性 | Qt 6.2 API；glibc 2.31 自包含包；X11；`sudo` 与 `pkexec` 双路径 |
| 可维护性 | 错误码/文案集中；重复逻辑可接受但需可读；配置项有默认值与边界 |
| 测试覆盖 | 纯函数单测 + 设置页冒烟 + 构建 + 产物架构校验；关键网络分支可离线模拟 |

## 3. 优先级规则

| 等级 | 定义 | 处理要求 |
| --- | --- | --- |
| P0 | 可导致 root 提权、远程代码执行、更新包完整性失效 | 立即修复，必须回归 |
| P1 | 可导致更新功能永久失效、进程挂死、无限内存增长、授权失败不可恢复 | 本次修复 |
| P2 | 特定条件下功能异常、日志泄漏、错误文案误导、可维护性问题 | 本次修复或明确记录 |
| P3 | 文档不一致、测试覆盖不足、体验问题 | 记录并评估 |

## 4. 验收指标

1. `lp-update-unit.sh` 全部通过，并补充 size/redaction 边界用例。
2. `lp-settings-smoke.sh` 全部通过（UI 与 QSS 无回归）。
3. 自包含 deb 与普通 deb 均可重建，架构 `amd64`，包内含更新助手与策略。
4. 关键场景手测/桩测：
   - 正确密码自动安装、错误密码可重试且不重启；
   - 手动「立即重启」跳过时间窗，但放映/批注中拒绝；
   - 下载中断可续传，哈希不符拒绝；
   - 清单超大/非法字段被拒绝；
   - 定时检查在下载/待安装期间触发后仍能继续排下一次。
5. 文档与实现一致（重启策略、配置项、手动/自动时间窗语义）。

## 5. 交付物

1. 本审查方案；
2. `auto-update-issues.md`：逐条问题清单（位置/等级/影响/复现/修复状态）；
3. `auto-update-fix-report.md`：修复说明、验证命令与真实输出、遗留风险。
