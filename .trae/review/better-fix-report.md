# loongpen 全项目审查修复报告

- 日期：2026-12-06
- 方案：`.trae/review/better-review-plan.md`
- 清单：`.trae/review/better-issues.md`
- 结论：未发现 P0；P1 1 项、P2 5 项（3 修复 / 2 接受风险）、P3 14 项（4 修复 / 10 记录），
  全部回归通过。

## 1. 修复内容

| ID | 修复文件 | 行为变化 |
| --- | --- | --- |
| BR-01 | `src/wps/WpsBridge.cpp` | accept 区分错误类型：`EINTR/ECONNABORTED/EPROTO` 继续、`EAGAIN` 正常结束、资源耗尽暂停监听通知并由 `sweep()` 每秒恢复，消除 GUI 线程忙循环 |
| PT-01 | `src/wps/PageTracker.cpp` | D-Bus 来源的页码 0（编辑态占位值）不再被采纳；加载项来源的 0 保留会话起点语义，总页数已知时仍按 `1~total` 交叉校验 |
| ER-01 | `src/ink/EraserEngine.cpp` | 橡皮分割子段继承原笔迹 `strokeId`，消除抬笔窗口内的双重绘制/局部变粗 |
| XT-01 | `src/wps/XtestKeys.cpp` | `XGetInputFocus` 返回根窗口时视为"无可用焦点"，走正常 WM/XSetInputFocus 转移路径 |
| BR-03 | `src/wps/WpsBridge.cpp` | `stop()` 先禁用 QSocketNotifier 再关闭监听 fd |
| BR-04 | `src/wps/WpsBridge.cpp` | `show` 字段必须精确等于 1/0，拒绝 `1.5` 之类被 `toInt` 截断的伪值 |
| DB-01 | `src/wps/WpsMonitorImpl.cpp` | 陈旧回包时间戳仅在通过"物理页语义"闸门后更新，避免合法回包被误丢 |
| XCB-01 | `src/x11/XcbTrackerImpl.cpp` | 重建 XCB 连接前先禁用旧 notifier |

所有修复均为最小改动：不调整协议、不扩大依赖、不改动既有测试语义；新增判断处均附
原因注释与边界说明。

## 2. 回归验证

### 2.1 代码审查专项单元（`lp-audit-unit.sh`）

```text
[OK] A11 页码 0 被丢弃（WPS SlideIndex 从 1 起）
[OK] A17 D-Bus 新鲜页码在进入放映时被保留（不回落页 0）
[OK] A5 dpr=0：阈值退化为橡皮半径、正确擦除且不崩溃
[OK] A16 切换工具时进行中笔迹已结束并入库
[OK] A19 几何变化/DPR 变化时进行中笔迹已收尾入库
RESULT: PASS（三组专项全部 PASS）
```

### 2.2 自动更新单元（`lp-update-unit.sh`）

```text
PASS=5 FAIL=0
```

### 2.3 WPS 加载项离线模拟（`node .trae/test/lp-wps-addon-sim.js`）

```text
RESULT: PASS=71 FAIL=0
```

### 2.4 翻页往返 / 橡皮实时（`lp-regress3.sh`）

首轮全量回归曾暴露 PT-01 修复过宽：测试协议以 `page=0` 表示"翻回会话起始页"，
而最初的实现拒绝了所有权威来源的 0，导致 R2/R3 失败。已收窄为"仅拒绝 D-Bus 的 0"，
复跑通过：

```text
[OK] R1 DPR=1 批注画完立刻可见（红像素均值 6.38497）
[OK] R2 DPR=1 翻页往返后笔迹保留（红像素均值 6.38497）
[OK] R3 DPR=1 橡皮擦除实时生效（擦后红像素均值 0）
[OK] R1 DPR=2 批注画完立刻可见（红像素均值 15.7898）
[OK] R2 DPR=2 翻页往返后笔迹保留（红像素均值 15.7898）
[OK] R3 DPR=2 橡皮擦除实时生效（擦后红像素均值 0）
[OK] R5 穿透失效时点击画面仍可翻页（兜底生效）
[OK] R6 未设开关时不输出日志（保持静默）
RESULT: PASS=15 FAIL=0
```

### 2.5 全量回归与打包（`lp-final.sh --packaging`）

命令：`wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-final.sh --packaging`

```text
核心套件（14 个脚本）全部 PASS，关键结果：
  lp-functest           RESULT: PASS=28 FAIL=0
  lp-regress3           RESULT: PASS=15 FAIL=0
  lp-cmd-channel-test   RESULT: PASS=20 FAIL=0
  lp-ink-unit           RESULT: PASS
  lp-ribbon-check       RESULT: PASS
  lp-softpen-profile / lp-update-unit / lp-settings-smoke 均 PASS
打包套件：
  [OK] /root/sc-build.log 非空（规则指定的排错日志路径可用）
  [OK] 自包含 deb 终验通过（GLIBC ≤ 2.31 / 架构 / 关键路径）
  inspect_deb.sh        === 结果：PASS=5 FAIL=0 ===
  lp-debcheck.sh        [OK] 普通deb 二进制可运行（4s 存活）
                        [OK] 自包含deb 二进制可运行（4s 存活）

============================================================
执行脚本：18 个，失败：0 个
============================================================
```

产物与真实校验输出：

```text
--- selfcontained control ---
Package: loongpen
Version: 0.0.1
Architecture: amd64
--- normal control ---
Package: loongpen
Version: 0.0.1
Architecture: amd64
--- files ---
13M  Dec  6 16:51  loongpen-selfcontained.deb
371K Dec  6 16:49  loongpen_0.0.1_amd64.deb
--- sha256 ---
0fe99ddd1f92d34bd364ec430ae27141d17f3923c350d8eb18455ef12c93a88a  loongpen-selfcontained.deb
```

两个产物的修改时间均晚于本次代码改动，自包含 deb 由 focal chroot（glibc 2.31）重新编译，
依赖闭合校验与终验断言均通过。

## 3. 未修复项与理由

| ID | 结论 |
| --- | --- |
| BR-02 | 回环端点无认证。彻底修复需要加载项/主程序共享 token（协议级变更），当前仅影响本机可用性，无代码执行；记录，建议后续版本引入 per-install token |
| UP-01 | 明文安装凭据为既有部署取舍，本次不改变；建议改用受限 sudoers/polkit |
| SEC-01 | `LOONGPEN_ADDON_SOURCE` 属同用户可控输入，威胁等价于用户自行替换加载项 |
| INS-01 | 手工安装脚本保持"不改写他人条目"的保守策略；登录自启主路径由 C++ 安装器负责 |
| XCB-02 | 属性数据对齐为理论 UB，XCB/QByteArray 实际满足对齐，无现实触发路径 |
| INK-01/INK-02/UI-01 | 实时一致性优先的设计取舍，改动会破坏像素一致性或引入撕裂 |
| XT-02/PKG-01/PKG-02/DB-02 | 仅影响旧环境兜底体验或极端本地场景，记录不修 |

## 4. 交付物

- 审查方案：`.trae/review/better-review-plan.md`
- 问题清单：`.trae/review/better-issues.md`
- 修复报告：本文件
- 安装包：`loongpen/packaging/loongpen-selfcontained.deb`（重建并验证，见 §2.5）
