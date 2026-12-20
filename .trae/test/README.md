# 测试脚本（.trae/test）

loongpen 的测试与回归脚本统一放在本目录。运行环境：WSL（Ubuntu）+ root；
图形相关用例自起 Xvfb，不依赖真实桌面。

- 脚本通过自身位置推导仓库根（`.trae/test/../..`），不写死 `/mnt/d` 路径，可整目录搬迁。
- 需要归档的日志、截图与 CSV 写入 `logs/`（可 `ls logs/` 查看）；其余临时构建/运行日志在 `/root`、`/tmp`。
- 所有等待均以日志事件或窗口状态为准，不使用长的固定 `sleep` 作为判据。

## 统一入口

```bash
# 核心套件（默认）：功能 / 页码 / 放映判定 / 输入 / 渲染
wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-final.sh

# 扩展套件：核心 + 审查单元 / 构建变体 / HiDPI / 延迟 / 端到端 / 性能
wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-final.sh --full

# 核心 + 重打普通 deb 与自包含 deb，并做产物架构/启动冒烟
wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-final.sh --packaging

# 全量：--full + --packaging
wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-final.sh --all
```

入口逐个脚本汇总退出码，末尾输出「执行脚本数 / 失败数」，任一失败则整体退出码非 0。

## 核心套件（默认 17 个）

| 脚本 | 覆盖 |
| --- | --- |
| `lp-functest.sh` | 加载项驱动的放映生命周期；openbox EWMH 与无 WM 几何回退两种窗口几何来源 |
| `lp-regress3.sh` | 批注实时显示（DPR 1/2）、翻页往返保留、擦除实时、默认模式点击穿透 |
| `lp-dbus-page-test.sh` | 页码取物理页语义（SlideIndex=3），拒绝动画步进语义（PageIndex=99） |
| `lp-pagetrack-test.sh` | 页内动画不切批注页；外部真实翻页必须跟随；退出清空/重入无残留 |
| `lp-fullscreen-gate-test.sh` | 放映判定只认加载项；begin/end/show、心跳 10s 超时、show=0 退场确认窗口、判定抖动不得建/拆 UI（侧边栏闪烁） |
| `lp-addon-perm-test.sh` | 加载项安装权限判定（root 拒绝、只读目录/文件权限） |
| `lp-addon-merge-test.sh` | 手工安装脚本合并 `publish.xml`，保留其它加载项、自闭合根节点 |
| `lp-input-focus-test.sh` | XTEST 兜底翻页不得在半途去激活 WPS；翻页后 WPS 按钮仍可点 |
| `lp-cmd-channel-test.sh` | 命令走加载项官方 JSAPI；通道建立后超时/离线只丢弃，不回退 XTEST |
| `lp-ink-unit.sh` | 渲染层单元：DPR=2 脏区逻辑坐标、非当前页擦除回写矢量 |
| `lp-ribbon-check.sh` | 变宽笔迹无镂空、边缘抗锯齿、恒压线宽一致、公切线轮廓无折角、低分屏 2x 超采样边缘平滑、抑抖有效 |
| `lp-softpen-profile.sh` | 软笔剖面：行笔恒宽（与速度无关）、末尾 100ms 时间窗回锋（快写尾长/慢写尾短）、末点权重 0.5、起笔圆 0.2W、末尾停留不收锋（钝圆头）、实时与重建一致 |
| `lp-update-unit.sh` | 自动更新：版本比较、清单严格校验、资产选择、12:00-14:00/18:00-19:00 时间窗、root 助手白名单与哈希边界、关于页「重置」清配置与缓存 |
| `lp-settings-smoke.sh` | 设置界面：四页导航（主页/全局默认/教程/关于）、全局默认预设编辑与持久化（无启用开关、含恢复出厂设置与单科协作引导语）/主页状态/更新卡片/重新检测/安装状态映射/教程与关于内容/重置按钮对齐与取消、确认分支；Xvfb 后台启动不弹设置、`--show-settings` 唤起/首次打开、Esc 关闭 |
| `lp-classisland-unit.sh` | ClassIsland 插件 .NET 单元测试（临时目录 `dotnet test -c Release`，缺 dotnet 即失败）；只读校验工作区 `dist/` 关键产物（manifest.yml、入口 DLL、图标、.cipx） |
| `lp-classisland-install-test.sh` | ClassIsland 插件安装器：自动探测/幂等零写入/自修复/保留 `.disabled` 与更新重装/拒绝 id 不符/手选目录与优先级/卸载保留 `course-profiles.json`/root 跳过/未检测到跳过/运行中进程推算 data 目录/只读探测（NotInstalled/AlreadyInstalled/Outdated，不写盘、不自动安装） |
| `lp-classisland-protocol-test.sh` | Xvfb + 模拟 WPS 放映事件 + Unix Socket 注入：放映前只缓存、进入应用预设、放映中切课（含 eraser 预设）不立即生效且笔迹保留、退出重进应用新预设、`pen.ini` 不改写、非法消息丢弃、`nextProfile=null` 保持默认、课间全局预设延迟生效 |

## 扩展套件（`--full` 追加）

| 脚本 | 覆盖 |
| --- | --- |
| `lp-audit-unit.sh` | 代码审查专项单元：并发分页版本号、极值/NaN 钳制、工具切换收笔等 |
| `lp-hidpi-edge-test.sh` | HiDPI 叠加层绘制保留边缘覆盖率像素（DPR≠1 不丢抗锯齿） |
| `lp-latency-audit.sh` | 真实输入层+渲染线程的延迟量化，绘制中/松手后/整笔重建像素差 |
| `e2e_test.sh` | Xvfb + xdotool 端到端：模拟 WPS 放映、点击侧边栏、书写与擦除 |
| `perf_test.sh` | 空载 CPU/RSS、书写/擦除吞吐、进程稳定性采样 |
| `verify_pkg_arch.sh` | control 架构取自 chroot；非 amd64 时打包脚本必须中止 |
| `lp-softpen-render.sh` | 生成软笔样张（`logs/softpen-render*.png`，人工目检，非断言） |
| `build_variants.sh` | 多配置构建回归（默认/RUNTIME 日志、降级无 XTEST/XSHAPE） |
| `smoke_nolog.sh` | 无日志构建的运行时冒烟（需先跑 `build_variants.sh`） |

## 打包套件（`--packaging`）

| 步骤/脚本 | 覆盖 |
| --- | --- |
| `packaging/build-deb.sh` + `rebuild-deb-wsl.sh` | 重建普通 deb（依赖目标机 Qt6） |
| `packaging/selfcontained-deb.sh` | 重建自包含 deb（内置 Qt6 运行时，`LOONGPEN_EXPECTED_ARCH=amd64`） |
| 构建日志断言 | `/root/sc-build.log` 必须非空且含构建输出（chroot 视角与宿主路径一致） |
| `packaging/verify-selfcontained.sh` | 终验断言：GLIBC ≤ 2.31、deb/chroot/期望架构一致、关键路径存在；失败不覆盖交付产物 |
| `inspect_deb.sh` | 断言 control 与 ELF 均为 amd64 / x86-64 |
| `lp-debcheck.sh` | 解包两种 deb，在 Xvfb 下运行解包二进制做启动冒烟 |

## 离线单测（不在 WSL 入口内）

```bash
node .trae/test/lp-wps-addon-sim.js    # Node ≥ 18，Windows 侧即可运行
```

用 Node `vm` 构造 WPS JSAPI 桩，原样加载 `packaging/wps-addon/main.js`，
校验事件协议、命令通道、离线包结构等 70+ 条断言。

## 约定

- 新增测试脚本放本目录，并在 `lp-final.sh` 的 `core` / `full` / `packaging` 中注册。
- 脚本使用 `S="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"` 定位自身目录，
  `SRC="$(cd "$S/../.." && pwd)/loongpen"` 定位源码；禁止再写死绝对路径。
- 测试产物只写 `logs/` 或 `/root/`、`/tmp/` 下的临时目录，不污染仓库。
- 需要 root 的用例（dpkg、chroot、Xvfb、权限测试）统一由 `lp-final.sh` 以 root 调用。
