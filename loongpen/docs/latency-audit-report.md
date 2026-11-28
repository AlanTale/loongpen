# 批注延迟与"绘制中虚线 / 松手后恢复连续"专项检测报告

- 项目：loongpen（WPS 全屏放映批注工具）
- 检测日期：2026-11-13
- 检测对象：`loongpen/src` 当前源码构建 + 两种交付 deb
- 现场现象（用户反馈 + 图一）：手指在触摸屏书写长笔画时，**绘制过程中笔迹呈等间距断续虚线**；**松开手指完成批注后，笔迹又恢复为连续**。
- 复现脚本：`.trae/test/lp-latency-audit.sh`（可重复执行）
- 原始数据：`.trae/test/logs/latency-audit/latency.csv`
- 图像证据：`.trae/test/logs/latency-audit/`

---

## 1. 结论摘要

| 项目 | 结论 |
| --- | --- |
| 现象是否复现 | **是**。用同一整笔矢量分别按"逐段独立绘制（历史实现）"与"增量叠加（当前实现）"渲染，历史实现 `blank_runs=61`（61 处等间距断开），当前实现 `blank_runs=1`（连续） |
| 根因 | 绘制热路径采用**逐段独立提交/独立填充，段与段之间未做几何衔接或清区回补**；而抬笔时 `EndStroke` 按整笔矢量重绘，所以松手后恢复连续 |
| 当前源码状态 | **已修复**：`RenderWorkerImpl::processAddSegment` 已是"只把新增段叠加到页缓存、不清区"，且每段首点拼接 `lastEmitted` 保证衔接 |
| 受影响交付物 | 普通 deb（`loongpen_1.0.0_amd64.deb`，2026-11-07 构建）为修复前版本；本次已重建两种 deb |
| 绘制中 → 松手后差异 | 0.50%~1.02%（差异仅落在收锋窗口 6×19 ~ 11×36 px 内），**不存在整笔消失/回退** |
| 绘制中 → 整笔重建差异 | 0.61%~3.29%，差异沿笔迹边缘零星分布，属抗锯齿覆盖率差异，**无等间距缺口** |
| 端到端渲染延迟（submit → damage 到 UI 线程） | p50 **335~470 µs**，p95 约 0.9~1.0 ms；4K/DPR2 场景单次最大 8.2~13.8 ms（首帧/大图抖动） |
| 输入层单事件处理 | 均值 < 150 µs，最大 **173 µs** |
| 渲染队列积压 | 0 ms（60Hz 事件节拍下）；无间隔 120Hz 突发事件 240 段积压 **4 ms** |

---

## 2. 检测方法

### 2.1 真实管线离屏探针

探针直接链接产品静态库 `liblpink.a`，使用与交付版本完全相同的：

- `InkInputHandlerImpl`（真实触摸/鼠标输入路由、软笔速度模型、收锋、入库）
- `RenderWorkerImpl`（真实渲染线程、页缓存、增量绘制、`EndStroke` 收锋重绘）
- `InkStoreImpl`（真实矢量存储）

触摸事件用 `QTouchEvent` + `QPointingDevice(TouchScreen/Finger)` 构造，按 60Hz 节拍注入，覆盖：

| 场景 | 说明 |
| --- | --- |
| `touch_vertical_slow_60hz` | 触摸、慢写、8 段/秒级步长 |
| `touch_vertical_fast_60hz` | 触摸、快写（近似图一手速） |
| `touch_vertical_fast_dpr2` | 2x HiDPI 屏 |
| `touch_vertical_dpr125` / `dpr150` | 分数缩放（125%/150%，一体机常见） |
| `touch_vertical_4k_60hz` | 1080×1920 逻辑 / 2160×3840 物理（竖屏 4K） |
| `touch_burst_120hz` | 无间隔连续 240 段（高负载积压） |
| `touch_curve_60hz` | 曲线 + 速度变化 |
| `mouse_vertical_fast` | 鼠标路径对照 |

### 2.2 三个关键帧与两个差异指标

- **A 绘制中**：所有 move 注入完、渲染队列排空、**尚未抬笔**时的页缓存
- **B 松手后**：抬笔 + 渲染队列排空后的页缓存
- **C 整笔重建**：同页 `PageSwitch` 触发"清页 + 按矢量整笔重绘"后的页缓存（等价翻页回来）

```
diff_draw_release = A vs B   → 松手是否改变画面
diff_draw_rebuild = A vs C   → 增量路径与整笔重建是否一致
```

### 2.3 连续性扫描

对单条竖线场景，逐行判断"该行是否存在墨迹"，统计：

- `blank_runs`：空白行连续段数（等间距虚线 → 数值大）
- `longest_blank`：最长连续空白行数

正常连续笔画：`blank_runs = 1`（只允许起笔前/收笔后的空白）。

### 2.4 图一截图的像素级量化

对用户图一（310×1004）逐像素扫描红色通道：

```
有红像素的最大行 = 863
ink_rows = 551 / 864    （36% 的行没有墨迹）
blank_runs = 53         （53 处断开）
longest_blank = 57 行   （最长连续空白）
```

即图一确实是一条**沿书写方向等间距断开**的长笔画，与"段间未衔接"的渲染特征一致。

---

## 3. 复现结果（绘制中 vs 松手后 vs 整笔重建）

数据来自 `latency.csv`（DPR 为设备像素比，diff 为像素数，bbox 为差异包围盒）：

| 场景 | DPR | 点数/间隔 | 绘制中墨迹 | 松手后墨迹 | 松手差异 | 差异占比 | 差异 bbox | 重建差异 | 重建占比 | 绘制中 blank_runs | 重建后 blank_runs |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| touch_vertical_slow_60hz | 1.0 | 240 / 16ms | 5736 | 5745 | 37 | 0.65% | 613,717 11×24 | 141 | 2.46% | **1** | 1 |
| touch_vertical_fast_60hz | 1.0 | 60 / 16ms | 3045 | 3052 | 31 | 1.02% | 617,711 6×19 | 71 | 2.33% | **1** | 1 |
| touch_vertical_fast_dpr2 | 2.0 | 60 / 16ms | 10985 | 11004 | 88 | 0.80% | 1234,1423 11×36 | 126 | 1.15% | **1** | 1 |
| touch_vertical_dpr125 | 1.25 | 100 / 16ms | 5741 | 5734 | 45 | 0.78% | 769,901 8×17 | 96 | 1.67% | **1** | 1 |
| touch_vertical_dpr150 | 1.5 | 100 / 16ms | 8114 | 8104 | 60 | 0.74% | 923,1079 10×23 | 106 | 1.31% | **1** | 1 |
| touch_vertical_4k_60hz | 2.0 | 60 / 16ms | 28892 | 29059 | 176 | 0.61% | 1130,3630 9×32 | 211 | 0.73% | **1** | 1 |
| touch_burst_120hz | 1.0 | 240 / 0ms | 4404 | 4395 | 34 | 0.77% | 614,717 9×22 | 145 | 3.29% | **1** | 1 |
| touch_curve_60hz | 1.0 | 120 / 16ms | 6349 | 6349 | 32 | 0.50% | 1067,576 14×6 | 118 | 1.86% | **1** | 1 |
| mouse_vertical_fast | 1.0 | 180 / 8ms | 3564 | 3554 | 31 | 0.87% | 615,715 6×23 | 115 | 3.23% | **1** | 1 |

**读法**：

1. 所有场景 `blank_runs_draw = 1` —— 绘制中的笔迹连续，没有等间距断层。
2. `diff_draw_release` 的 bbox 高度只有 6~36 px，落在**收锋窗口**（末尾 8~16 逻辑 px）——这是软笔抬笔收锋的预期重绘，不是整笔变化。
3. `diff_draw_rebuild` 占比 0.6%~3.3%，差异包围盒覆盖整笔（如 `596,56 46×674`），但差异像素仅 71~211 个，沿边缘零星分布（见 `*_diff_rebuild.png`），属抗锯齿覆盖率差异。

### 3.1 受控对照：同一矢量、两种增量策略

`root_cause_legacy.png` / `root_cause_modern.png` 用**完全相同的 61 点竖直轨迹**（8px 线宽）：

| 策略 | blank_runs | ink_rows | 形态 |
| --- | --- | --- | --- |
| 历史实现：每段"清段包围盒 → 只画本段新点" | **61** | 366 / 711 | 等间距点状断续（图一形态） |
| 当前实现：每段只把新增段叠加，首点接上一段末点 | **1** | 666 / 711 | 连续 |

与图一实测的 `blank_runs=53` 处于同一量级，确认断开的成因是"段与段之间没有几何衔接/重绘回补"。

---

## 4. 延迟数据与环节定位

| 场景 | 输入处理均值 | 输入处理最大 | submit→damage p50 | submit→damage max | 队列排空 |
| --- | --- | --- | --- | --- | --- |
| touch_vertical_slow_60hz | — (240 段合计 13.4ms ≈ 56µs/段) | 135 µs | **470 µs** | 3.9 ms | 0 ms |
| touch_vertical_fast_60hz | 3.3ms / 60 段 ≈ 55µs | 90 µs | **385 µs** | 4.4 ms | 0 ms |
| touch_vertical_fast_dpr2 | 3.7ms / 60 段 ≈ 61µs | 173 µs | **390 µs** | 13.8 ms | 0 ms |
| touch_vertical_dpr125 | 5.6ms / 100 段 ≈ 56µs | 93 µs | **371 µs** | 2.8 ms | 0 ms |
| touch_vertical_dpr150 | 5.8ms / 100 段 ≈ 58µs | 120 µs | **387 µs** | 2.5 ms | 0 ms |
| touch_vertical_4k_60hz | 3.4ms / 60 段 ≈ 57µs | 103 µs | **370 µs** | 8.2 ms | 0 ms |
| touch_burst_120hz | 289µs / 240 段 ≈ 1.2µs | 61 µs | —（无节拍可记） | — | **4 ms** |
| touch_curve_60hz | 7.0ms / 120 段 ≈ 58µs | 127 µs | **392 µs** | 1.0 ms | 0 ms |
| mouse_vertical_fast | 9.7ms / 180 段 ≈ 54µs | 119 µs | **396 µs** | 0.87 ms | 0 ms |

**环节定位**：

1. **输入层（GUI 线程）**：单事件 54~61 µs，最大 173 µs。包含低通滤波、贝塞尔增量采样、软笔宽度模型与跨线程投递，不是瓶颈。
2. **渲染线程**：单段处理 + 信号投递到 UI 线程 p50 335~470 µs；60Hz 节拍下队列排空 0 ms，无积压。
3. **高负载**：无间隔灌入 240 段（远超真实 120Hz 上限）时，队列积压 4 ms 后消化完毕。
4. **4K/DPR2**：页缓存 2160×3840，单次最大 8.2~13.8 ms 出现在首帧/大区域重绘（抗锯齿路径构建），仍在单帧预算（16.7ms）内。
5. **上屏合成**：Xvfb 无真实合成器，未计入 1~2 帧的 X11 合成/flush（约 16~33 ms）。按 p50 0.37ms + 合成 1~2 帧估算，端到端 **< 35 ms**，低于"笔迹跟手可感知阈值 50 ms"。

---

## 5. 根因分析

### 5.1 触发条件

- 笔型：软笔（默认）
- 输入：触摸屏手指（事件稀疏，60~120Hz；鼠标高频注入不触发/不明显）
- 笔画：长笔画、连续移动（段数多，段间缝隙累积明显）
- 表现：**绘制中**等间距断开；**抬笔后**恢复连续

### 5.2 机理

```
落笔 → 每个 move：输入层产出"本段新增点" → 渲染线程独立填充这一段
                              ↑
                     段与段之间没有"上一段末点"衔接，
                     或先清掉本段包围盒再只重绘本段，
                     清区外扩把上一段末点圆帽一并清掉 → 缺口
抬笔 → EndStroke/PageSwitch：按 InkStore 中的整笔矢量一次填充 → 缺口消失
```

这解释了现象的两个半段：**绘制中虚线**（增量路径逐段丢边）与**松手后连续**（整笔矢量重建）。

### 5.3 影响范围

- 影响：批注书写过程的**视觉连续性**（教师书写体验），不影响矢量数据、最终落笔结果、擦除/翻页/退出流程。
- 不影响：硬笔恒宽路径（无段间宽度变化）、短笔画、点按。
- 版本：修复前的二进制（本次检测确认 `loongpen_1.0.0_amd64.deb` 为 2026-11-07 构建；自包含包为 2026-11-13 构建）。

### 5.4 当前源码的修复点（已生效）

`RenderWorkerImpl::processAddSegment`（`src/ink/RenderWorkerImpl.cpp`）：

- 书写中**只把新增段叠加到页缓存，不清区**；
- 输入层 `InkInputHandlerImpl::appendPenMove` 提交的每段首点为 `lastEmitted`（上一段末点），保证几何首尾相接；
- 抬笔时 `processEndStroke` 只对**收锋窗口**（8~16 逻辑 px）清区并按整笔矢量重绘，不再做大范围清区。

本次实测证明这三条在当前源码中均已生效：`blank_runs=1`、松手差异仅落在收锋窗口。

---

## 6. 修复建议

1. **保持增量叠加策略**，禁止回退到"清窗口 + 窗口整段重绘"或"每段独立填充不衔接"。若后续优化接缝，只允许"叠加"，不允许"先清后画"。
2. **修正过时注释**：`src/ink/RenderWorkerImpl.h` 第 66~68 行仍写"每次 AddSegment 把增量点并入整笔，随后整笔重绘其包围盒"，与现实现不符，易在维护时误回退（建议改为"只叠加新增段，不清区；整笔仅在收锋窗口重绘"）。
3. **把连续性纳入回归**：`lp-latency-audit.sh` 已输出 `blank_runs_draw` / `longest_blank_draw`，建议在 `lp-final.sh` 中断言竖线场景 `blank_runs_draw == 1`、`longest_blank_draw <= 起始偏移`。
4. **交付物替换**：重新构建并交付普通 deb 与自包含 deb（本次已完成），避免现场继续安装修复前的包。
5. **真机复核**：在目标触摸一体机上用同一手势（长竖线快写）复测，确认绘制中连续；若仍复现，采集 `LOONGPEN_DEBUG=1` 日志与 `*_draw/rebuild` 对照图。

---

## 7. 验证结论

| 验收项 | 结果 |
| --- | --- |
| 批注绘制中实时渲染连续（无等间距虚线） | **通过**：9 个场景（含触摸 60Hz、DPR 1/1.25/1.5/2、4K 竖屏、120Hz 突发、曲线）`blank_runs=1` |
| 松手前后展示一致（无异常恢复/消失） | **通过**：松手差异 0.50%~1.02%，且仅落在收锋窗口 6×19~11×36 px |
| 绘制中与整笔重建一致 | **通过**：差异 0.61%~3.29%，仅抗锯齿边缘 |
| 延迟在可感知阈值内 | **通过**：输入 ≤173 µs，submit→damage p50 ≤470 µs，60Hz 下无队列积压，估算端到端 < 35 ms |
| 渲染层既有回归 | **通过**：`lp-ink-unit.sh` U1/U2/U3 全 PASS |
| 交付物 | 已重建普通 deb 与自包含 deb（见下） |

> 说明：图一形态已在受控对照中复现（`blank_runs=61`），当前源码同轨迹为 `blank_runs=1`。若现场仍在旧包上复现，请以本次重建的 deb 替换后复核。

### 7.1 交付物验证（2026-11-13 重建）

```
$ dpkg-deb -f loongpen/packaging/loongpen-selfcontained.deb Package Version Architecture
Package: loongpen
Version: 1.0.0
Architecture: amd64
$ ls -lh loongpen/packaging/loongpen-selfcontained.deb
-rwxrwxrwx 1 root root 11M Nov 13 13:47 ...
（构建日志：依赖闭合校验通过，共收集 36 个依赖库；chroot 架构 amd64 匹配）

$ dpkg-deb -f loongpen/packaging/loongpen_1.0.0_amd64.deb Package Version Architecture
Package: loongpen
Version: 1.0.0
Architecture: amd64
$ ls -lh loongpen/packaging/loongpen_1.0.0_amd64.deb
-rwxrwxrwx 1 root root 242K Nov 13 13:48 ...
（解包后二进制含新实现特征字符串"收锋重绘"：grep -c = 1）
```

---

## 8. 复现命令

```bash
# 完整检测（离屏探针 + 根因对照 + X11 端到端）
wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-latency-audit.sh

# 渲染层单元回归
wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-ink-unit.sh
```

产物目录：`.trae/test/logs/latency-audit/`

- `latency.csv`：全部场景数据
- `<场景>_draw.png`：绘制中快照
- `<场景>_release.png`：松手后快照
- `<场景>_rebuild.png`：整笔矢量重建快照
- `<场景>_diff_rebuild.png`：增量 vs 重建差异（灰=一致，绿=差异）
- `root_cause_legacy.png` / `root_cause_modern.png`：图一形态的受控对照
- `e2e_*_drawing.png` / `e2e_*_released.png`：X11 真实窗口截图
