# loongpen

麒麟 V10（x64 / AMD64）上 WPS 全屏放映低延迟批注工具（Qt6 / C++17，X11）。

## 功能

- WPS PPT 进入全屏放映时自动浮现左右双侧镜像侧边栏（上一页/下一页/批注/橡皮/退出/收起-展开）；
- 翻页/退出由**WPS 官方加载项在 WPS 进程内用 JSAPI 执行**（`SlideShowView.Next/
  Previous/Exit`，经本机回环长轮询下发命令），与点 WPS 自带放映按钮同入口，
  不注入外部键盘事件（旧实现的外部注入会让 WPS 放映状态机卡在换页动画中，
  导致侧边栏按钮与 WPS 自带命令一起失效）；加载项不可用/回执超时才回退
  D-Bus → XTEST；
- 软笔书写：多指并行、增量贝塞尔平滑、压感支持、掌压误触过滤（接触直径/多指/边缘三规则）；
- 橡皮擦除：三档尺寸（32/64/128 逻辑px），沿路径胶囊体分割笔迹，支持一键清页；
- 输入穿透：XShape ShapeInput 按模式动态切换，未批注时触控穿透 WPS 正常翻页；
- 页身份绑定：以**物理页页码**为唯一权威来源（WPS 官方加载项桥 `packaging/wps-addon`
  优先，D-Bus 物理页语义属性兜底），**页内动画步进不切换批注页**；两者都不可用时
  保持当前页不变（不猜测性推进页码）。配套 WPS 加载项随包提供，登录自启时按当前
  用户自动安装并安全合并 `publish.xml`（手工兜底见 [docs/FAQ.md](docs/FAQ.md) 第 16 条）。
- 放映判定：**唯一来源是 WPS 官方加载项**（`SlideShowBegin/End` 事件与 `show`
  语义判定）：加载项报放映中才浮现 UI，报退场即销毁；放映中加载项心跳中断
  超过 10s 自动判退场（WPS 崩溃兜底）。不再使用 X11 窗口特征或 D-Bus 状态——
  **编辑窗口即使铺满整屏（任务栏隐藏）也不会被误判为放映**；反之加载项未装/
  不可用时不弹 UI。X11 仅用于取放映窗口几何，D-Bus 仅用于页码兜底与翻页指令。
- 退出批注即清空全部笔迹，进程回到低频轮询驻留，等待下一次放映；
- 托盘常驻指示：启动后系统托盘显示图标与状态（待机/放映中），菜单提供
  设置…（主页/教程/关于）与退出；启动静默不弹提示卡（登录自启无打扰），
  异常警告由屏幕底部的自绘提示卡展示，不依赖桌面通知服务（麒麟 UKUI 的
  系统通知不展示中文正文时同样可见）。
- 启动方式：登录自启/后台启动静默运行，不显示窗口与任务栏项；从开始菜单或
  桌面快捷方式启动时打开设置页。后台已运行时，再次从菜单启动会唤起已有实例
  的设置页，不再弹“已在后台运行”提示。

## 架构概览

```
main.cpp ─ AppController（装配与生命周期）
   ├─ wps  : WpsMonitorImpl（放映状态只认加载项桥；D-Bus 仅页码兜底，XCB 仅窗口几何）
   │        ├─ WpsBridge（WPS 加载项桥：本机回环端点，接收真实页码/真实翻页事件，
   │        │              并通过 GET /cmd 长轮询把翻页/退出命令交由加载项执行）
   │        ├─ PageTracker（页身份唯一判定者：只在真实翻页时发布 pageConfirmed）
   │        ├─ dbus : WpsDBusClient（D-Bus 页码属性兜底查询，随 wps 编组）
   │        └─ xcb  : XcbPoller（放映窗口几何跟踪，不参与放映判定）
   ├─ x11  : XcbTrackerImpl（窗口跟踪）/ OverlayWindow（透明叠加层）/ InputRegionController（输入穿透）
   ├─ ink  : InkInputHandlerImpl（触控路由+掌压过滤）/ InkStoreImpl（矢量笔迹存储）
   │        / RenderWorkerImpl+RenderThread（独立渲染线程，页缓存即合成图，脏矩形增量绘制）
   │        / BezierSmoother / EraserEngine
   └─ ui   : SidebarWidget（双侧镜像）/ PenPanel / EraserPanel / ArrowBubble

核心跨模块契约（WPS 状态/笔迹存储/渲染/设置）集中于 src/common/Contracts.h；
InkInputHandler 契约独立定义于 src/ink/InkInputHandler.h（触控路由仅 ink 内部使用）。
```

- 全程 GUI 线程 + 一条渲染线程；任务经 queued connection 排队，信号跨线程自动投递。
- 内存中至多保留 1 页位图缓存；矢量笔迹按页隔离，退出全屏全部清空。

## 快速开始

```bash
# 依赖：Qt ≥ 6.2、libx11/libxcb（xext/xtst 可选，缺失自动降级）
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
./build/src/loongpen    # 后台驻留（无窗口/无任务栏项），WPS 全屏放映时自动激活
./build/src/loongpen --show-settings   # 菜单/快捷方式入口：打开设置页
```

编译、deb 打包、无 root 部署与自启配置见 [docs/BUILD.md](docs/BUILD.md)；
常见问题见 [docs/FAQ.md](docs/FAQ.md)。

## 运行期开关与环境变量

| 变量 | 作用 | 默认 |
| --- | --- | --- |
| `LOONGPEN_DEBUG=1` | 打开运行期调试日志（RUNTIME 构建专有，交付包现场取证用） | 关闭 |
| `LOONGPEN_LEGACY_PAGE_INFER=1` | 无权威页码来源时按翻页意图本地推算（应急，可能把动画当翻页） | 关闭 |
| `LOONGPEN_ADDON_SOURCE=<dir>` | 指定 WPS 加载项源目录（覆盖自动查找） | 自动 |

构建期开关（`cmake -D...`）：`LOONGPEN_ENABLE_DEBUG_LOG=RUNTIME|ON|OFF`（默认
RUNTIME）、`LOONGPEN_NO_XSHAPE=ON`；打包期：`LOONGPEN_EXPECTED_ARCH=amd64`
（chroot 实际架构不一致时打包中止）、`LOONGPEN_DEB_DIR`、`LOONGPEN_ROOT`。

## 验证与回归

测试脚本统一放在 `.trae/test/`（必须在 WSL 内以 root 运行；脚本自动定位仓库根，
不依赖固定路径），日志与样张写入 `.trae/test/logs/`：

```bash
# 核心套件（功能 / 页码 / 放映判定 / 输入 / 渲染）
wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-final.sh
# 扩展套件（审查单元 / 构建变体 / HiDPI / 延迟 / 端到端 / 性能）
wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-final.sh --full
# 核心 + 重打普通 deb 与自包含 deb
wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-final.sh --packaging
```

`lp-final.sh` 逐个脚本汇总退出码并输出失败计数，打包不再混在普通测试中。
脚本分类、单脚本用途与覆盖范围见 [.trae/test/README.md](../.trae/test/README.md)。

## 平台说明

- 交付目标固定为 x64（AMD64 / x86_64）+ 麒麟 V10；仅支持 X11（xcb），Wayland 下
  窗口跟踪/XTEST 受限，启动时会提示改用 `QT_QPA_PLATFORM=xcb`。
- 自包含 deb 在 WSL 的 glibc 2.31 chroot 中编译，随包携带 Qt6 运行时与 xcb 平台插件。
