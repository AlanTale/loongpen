# loongpen 全项目专项审查方案

- 审查对象：`d:\.wuzhou_app\AI\PPT\loongpen`（不含逆向资料目录 `pen/`）
- 审查日期：2026-12-06
- 目标平台：麒麟 V10 / x64（AMD64），X11，Qt 6.2，C++17，非 root 常驻后台
- 关联既有审查：自动更新专项（`auto-update-review-plan.md` / `auto-update-issues.md` /
  `auto-update-fix-report.md`）已完成并回归，本次不重复其结论，仅做交叉确认。

## 1. 项目特点与风险画像

loongpen 是 WPS 全屏放映时的低延迟批注工具，具有以下对审查策略有决定性影响的特征：

1. **长驻 + 多线程**：主进程常驻后台，GUI 线程承担输入/UI/X11，独立渲染线程承担页缓存与
   矢量重绘；任何 GUI 线程阻塞都会直接放大为"书写卡顿"。
2. **跨进程协议**：WPS 加载项（内置 Chromium）通过本机回环 HTTP 与本进程通信；WPS 侧
   行为不可控，且本机任意网页也能访问该回环端口。
3. **外部环境不可控**：X11 窗口树、WM 行为、DPI、WPS 版本、D-Bus 属性名、XShape/XTEST
   扩展可用性均存在版本差异，必须"失败可降级、不崩溃、不挂死"。
4. **笔迹一致性要求高**：实时增量绘制必须与翻页重建、橡皮分割、几何/DPR 变化后的重建
   像素一致；缓存与矢量数据一旦分裂，会出现"擦除后复活 / 翻页后消失"。
5. **打包链路双轨**：普通 deb（依赖系统 Qt6）与自包含 deb（内置 Qt6、glibc 2.31）。
   打包脚本以 root 运行，路径与权限处理错误会放大为供应链风险。

## 2. 审查范围

| 分层 | 目录/文件 | 规模（约） | 审查重点 |
| --- | --- | --- | --- |
| 装配与生命周期 | `src/main.cpp`、`src/core/AppController.{h,cpp}` | 1.5k 行 | 单实例、UI 生命周期、页面/模式联动、析构顺序 |
| 笔迹输入 | `src/ink/InkInputHandler.{h,cpp}` | 1.4k 行 | 多指路由、掌压过滤、软笔速度模型、收尾/入库时序 |
| 笔迹渲染 | `src/ink/RenderWorkerImpl.{h,cpp}`、`EraserEngine`、`InkStoreImpl`、`BezierSmoother`、`PenSettingsImpl` | 2.0k 行 | 线程安全、页缓存、脏区/DPR、擦除回写、数值边界 |
| WPS 状态与页码 | `src/wps/{WpsBridge,WpsMonitorImpl,PageTracker,WpsAddonInstaller,XcbPoller,XtestKeys}.*` | 3.5k 行 | 回环 HTTP 安全、状态机、页码权威性、加载项安装、X11/XTEST |
| WPS D-Bus 兜底 | `src/dbus/WpsDBusClient.*` | 0.9k 行 | 异步查询、候选属性/信号、陈旧回包、资源释放 |
| X11 叠加层 | `src/x11/{OverlayWindow,XcbTrackerImpl,InputRegionController}.*` | 1.5k 行 | 透明置顶、几何换算、XShape 穿透、XCB 事件与重连 |
| 侧边栏/设置 UI | `src/ui/**` | 3.0k 行 | 左右镜像状态、拖动/点击区分、面板几何、设置页同步 |
| 打包与加载项 | `packaging/**`、`config/**` | shell ~2k 行 + JS 1k 行 | shell 注入、路径/权限、publish.xml 合并、加载项协议 |
| 构建配置 | `CMakeLists.txt`、各模块 `CMakeLists.txt` | — | 编译加固、依赖闭合、条件编译降级 |

不在范围内：`pen/`（逆向分析资料，非产品代码）、`loongpen/build/**`（构建产物）、
第三方 Qt/系统库源码。

## 3. 审查维度与校验标准

| 维度 | 校验标准 |
| --- | --- |
| 功能正确性 | 状态迁移幂等且可回退；页码只由权威来源确认；实时笔迹与重建一致；左右侧栏单一数据源 |
| 并发与生命周期 | 跨线程只经队列投递；锁内不做长耗时/不重入；对象销毁后无回调；定时器/连接/窗口无泄漏 |
| 内存与资源 | 页缓存有界（至多 1 页）；X11 连接/Region/窗口释放完整；文件与 socket 有上限和回收 |
| 安全 | 回环端点不信任外部输入；路径不穿越；以 root 运行的脚本不写用户可控路径；日志不泄漏凭据 |
| 健壮性 | 外部输入（HTTP/DBus/文件/环境变量）校验齐全；错误分支确定；异常不崩溃、不挂死、不忙循环 |
| 性能 | GUI 线程无同步长阻塞；书写热路径不随页内笔数/点数爆炸；不重复全量重绘 |
| 兼容性 | Qt 6.2 API；X11/无 WM/XShape 缺失可降级；HiDPI 坐标一致；glibc 2.31 |
| 可维护性 | 模块边界清晰；关键取舍有注释；实现与文档/测试一致 |

## 4. 优先级规则

| 等级 | 定义 | 处理要求 |
| --- | --- | --- |
| P0 | 可导致 root 提权、远程代码执行、任意文件写入、进程必然崩溃 | 立即修复，必须回归 |
| P1 | 可导致 GUI 线程忙循环/挂死、整场批注丢失、安装包不可用 | 本次修复 |
| P2 | 特定条件下功能错误、页码/笔迹错位、安全面扩大但无代码执行 | 本次修复，或明确记录为接受风险 |
| P3 | 体验、可维护性、文档/脚本一致性问题，潜在 UB | 记录并视成本顺手修复 |

## 5. 验收指标

1. 所有 P1/P2 修复项有可定位的代码证据与复现路径；无法修复的必须写明接受理由。
2. 单元/审查测试通过：`lp-audit-unit.sh`、`lp-update-unit.sh`、`lp-wps-addon-sim.js`。
3. 核心回归通过：`lp-final.sh --packaging`（功能/页码/放映判定/输入/渲染 + 两种 deb 构建 + 产物架构/启动冒烟）。
4. 自包含 deb 重新构建成功，`dpkg-deb -f` 输出 `Package: loongpen / Architecture: amd64`，
   且修改时间晚于本次代码改动。
5. 修复不引入新的编译告警（`-Wall -Wextra`）或测试失败。

## 6. 方法与执行顺序

1. 逐文件精读（不以搜索替代阅读），按"数据流"而非"文件"组织：输入 → 存储 → 渲染 → UI，
   WPS 事件 → 页码 → 翻页动作。
2. 对每个疑点写出触发条件与影响，能构造复现的列入清单；不能证实的标为"疑点/记录"。
3. 修复遵循最小改动：只改必要分支，补边界防护与注释；不重构、不改协议、不扩大依赖。
4. 修复后先跑针对性单测，再跑全量回归，最后重建两种安装包并核对产物。

## 7. 交付物

1. 本方案：`.trae/review/better-review-plan.md`
2. 问题清单：`.trae/review/better-issues.md`
3. 修复与验证报告：`.trae/review/better-fix-report.md`
