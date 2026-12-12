# loongpen 全项目问题审查清单

- 审查依据：`.trae/review/better-review-plan.md`
- 审查日期：2026-12-06
- 代码基线：`loongpen/src`、`loongpen/packaging`、`loongpen/config`（不含 `build/`、`pen/`）
- 结论：未发现 P0；确认 P1 1 项、P2 5 项、P3 14 项。P1/P2 已全部修复或明确记录为接受风险。

## 汇总

| ID | 等级 | 类型 | 位置 | 一句话问题 | 状态 |
| --- | --- | --- | --- | --- | --- |
| BR-01 | P1 | 健壮性/卡死 | `src/wps/WpsBridge.cpp` `onListenReadable` | accept 遇 fd 资源耗尽直接 break，监听 socket 仍可读，GUI 线程进入忙循环 | 已修复 |
| PT-01 | P2 | 逻辑缺陷 | `src/wps/PageTracker.cpp` `submitAuthoritativePage` | D-Bus 编辑态上报的页码 0 被当作权威页码，污染进入放映时的起始页 | 已修复 |
| ER-01 | P2 | 逻辑缺陷 | `src/ink/EraserEngine.cpp` `erase` | 橡皮分割出的子段未继承 `strokeId`，抬笔入库与 EndStroke 之间可能双重绘制 | 已修复 |
| XT-01 | P2 | 逻辑缺陷 | `src/wps/XtestKeys.cpp` `fakeKey` | 焦点落在根窗口时误判"焦点可用"，兜底翻页键被投给根窗口后丢失 | 已修复 |
| BR-02 | P2 | 安全（接受） | `src/wps/WpsBridge.cpp` | 回环 HTTP 端点无认证：本机任意网页可伪造事件或 `GET /cmd` 永久禁用旧通道兜底 | 记录（接受） |
| BR-03 | P3 | 生命周期 | `src/wps/WpsBridge.cpp` `stop` | 先关闭监听 fd、后禁用 QSocketNotifier，关闭后的 fd 仍可能被事件循环报告 | 已修复 |
| BR-04 | P3 | 输入校验 | `src/wps/WpsBridge.cpp` `handlePayload` | `show` 字段用 `toInt` 截断小数（1.5 → 1），非法值可能被当成确认放映 | 已修复 |
| DB-01 | P3 | 逻辑缺陷 | `src/wps/WpsMonitorImpl.cpp` `onDBusQueryFinished` | 陈旧回包时间戳在语义闸门之前更新，被拒绝的回包会让下一次合法回包被误丢弃 | 已修复 |
| XCB-01 | P3 | 生命周期 | `src/x11/XcbTrackerImpl.cpp` `ensureConnection` | 重建连接时旧 notifier 未先禁用 | 已修复 |
| UP-01 | P2 | 安全（接受） | `config/update.ini` | 明文管理员凭据落盘，文件权限 0644；既有设计取舍（内容不再复述） | 记录（接受） |
| SEC-01 | P3 | 安全 | `src/wps/WpsAddonInstaller.cpp` `resolveAddonSource` | `LOONGPEN_ADDON_SOURCE` 可指向任意目录并安装其中的 JS 到 WPS | 记录 |
| INS-01 | P3 | 一致性 | `packaging/wps-addon/install-wps-addon.sh` | 旧 `url/enable` 条目只警告不修正，与 C++ 安装器自动重写行为不一致 | 记录 |
| XCB-02 | P3 | 未定义行为（实际安全） | `src/wps/XcbPoller.cpp`、`src/x11/XcbTrackerImpl.cpp` | 属性字节流 `reinterpret_cast` 为 `quint32*` 未显式对齐 | 记录 |
| INK-01 | P3 | 性能取舍 | `src/ink/RenderWorkerImpl.cpp` `processAddSegment` | 书写热路径每次移动重绘活动笔迹整笔，成本随笔画点数 O(n) 增长 | 记录（设计取舍） |
| INK-02 | P3 | 设计限制 | `src/ink/InkInputHandler.cpp` `setClientRect` | 几何/DPR 变化时进行中笔迹已画部分按旧基准归一化，重建后可能轻微错位 | 记录 |
| UI-01 | P3 | 性能取舍 | `src/x11/OverlayWindow.cpp` `paintEvent` | 页缓存锁内直接 blit 到窗口，4K 全页重绘会短暂阻塞渲染线程 | 记录（换取无撕裂） |
| XT-02 | P3 | 体验 | `src/wps/XtestKeys.cpp` `activateViaWm` | 旧通道转移焦点最多同步等待 60ms（仅旧环境兜底路径） | 记录 |
| PKG-01 | P3 | 打包 | `packaging/build-deb.sh` | 指定 `LOONGPEN_DEB_DIR` 时 EXIT trap 仍会删除该目录 | 记录（仅删空目录） |
| PKG-02 | P3 | 打包 | `packaging/wps-addon/install-wps-addon.sh` | 临时文件用 `$$` 命名，理论上可被同用户预占（非 root、无提权） | 记录 |
| DB-02 | P3 | 健壮性 | `src/dbus/WpsDBusClient.cpp` `asyncQueryProperty` | 若 D-Bus 在途调用永不回调，该 tag 会一直 busy；Qt 超时兜底后概率极低 | 记录 |

## 重点问题详情

### BR-01 accept 资源耗尽导致 GUI 忙循环（P1，已修复）

- 位置：`loongpen/src/wps/WpsBridge.cpp` `onListenReadable()`
- 证据：原实现 `if (cfd < 0) break;`，不区分 `EAGAIN` 与 `EMFILE/ENFILE`。
- 影响：监听 socket 为 level-triggered 可读。fd 耗尽时 accept 立即失败，`QSocketNotifier`
  在本轮返回后立刻再次报告可读，GUI 线程陷入 `accept → 失败 → 再触发` 的忙循环，
  笔迹输入、渲染 damage 重绘与 UI 全部卡死。
- 复现：用 `ulimit -n` 把进程 fd 上限压到极小，再让加载项持续发起短连接；或注入其它
  fd 泄漏使进程达到上限。
- 修复：`EINTR/ECONNABORTED/EPROTO` 继续接纳；`EAGAIN/EWOULDBLOCK` 正常结束；
  其它错误（资源耗尽）暂停监听通知，由每秒一次的 `sweep()` 恢复重试，腾出 fd 后自愈。

### PT-01 D-Bus 占位页码 0 污染会话起始页（P2，已修复）

- 位置：`loongpen/src/wps/PageTracker.cpp` `submitAuthoritativePage()`
- 证据：原实现仅校验 `page >= 0 && page <= kMaxPageNo`，且总页数未知时不再校验下界。
- 影响：D-Bus 模式在编辑态同样每 300ms 查询页码属性，未放映时常见读数为 0。0 被采信后
  会刷新 `m_lastAuthoritativeMs`，进入放映时 `beginSession()` 判定"已有新鲜权威页码"并
  保留 0；教师立即书写的笔迹落到不存在的页 0，翻回真实页后不可见。
- 复现：WPS 编辑态（D-Bus 页码属性可读且为 0）→ 3 秒内进入放映 → 立刻书写 → 翻页往返。
- 修复：仅对 `dbus` 来源拒绝 `page < 1`；加载项来源的 0 保留为"会话起点"语义（测试与
  无页码 begin 的既有约定），且总页数已知时仍按 `1~total` 交叉校验。

### ER-01 橡皮分割子段丢失 strokeId（P2，已修复）

- 位置：`loongpen/src/ink/EraserEngine.cpp` `erase()`
- 影响：抬笔时笔迹先写入 InkStore，EndStroke 任务随后才被渲染线程处理；这段窗口内
  `renderStrokes` 依靠"入库副本 strokeId 命中活动表则跳过"避免同一笔画两次。分割子段
  丢失 id 后，收锋/擦除重绘会同时画活动副本与入库子段，表现为局部变粗或重影。
- 复现：多指场景下 A 指刚抬笔，B 指立即擦过该笔。
- 修复：子段继承 `s.strokeId`。

### XT-01 焦点为根窗口时兜底翻页丢失（P2，已修复）

- 位置：`loongpen/src/wps/XtestKeys.cpp` `fakeKey()`
- 影响：`XGetInputFocus` 可能返回根窗口（点击桌面/无活动窗口）。`focusWithinTarget`
  的"target 是 focus 的后代"分支会误判为焦点可用，跳过转移；XTEST 按键被投给根窗口后
  丢弃，侧边栏翻页在旧环境（未建立命令通道）表现为"点了没反应"。
- 复现：X11 下点击桌面使焦点落到 root，再从侧边栏点翻页（无加载项命令通道）。
- 修复：根窗口焦点归零，走正常"WM 激活 → XSetInputFocus"转移路径。

### BR-02 回环端点无认证（P2，接受风险）

- 位置：`src/wps/WpsBridge.cpp` 全部 HTTP 入口
- 风险：端点仅绑定 `127.0.0.1` 并校验 Host 为回环字面量，可防 DNS rebinding；但本机
  任意网页仍可直接请求 `http://127.0.0.1:39674/...`。除伪造页码/放映态外，恶意页面
  `GET /cmd` 会让 `m_cmdEverSeen` 永久置位，此后真实加载项超时也不再回退旧通道。
- 不修理由：彻底修复需在加载项与本进程之间引入共享密钥（协议变更 + 加载项/安装器/测试
  同步改造），属版本级改动；当前影响限于本机同用户/同会话的可用性干扰，无代码执行与
  数据外泄。已记录，建议后续版本引入 per-install token。

## 已接受/记录项说明

- UP-01：明文安装凭据是既有部署方式（用户明确要求），本次不改变；建议改用受限
  sudoers/polkit 规则，不落盘密码。
- SEC-01：环境变量属于同用户可控输入，影响范围与用户本人手动替换加载项一致；不额外收紧。
- INS-01：手工脚本定位为"兜底安装"，C++ 安装器才是登录自启主路径；两者差异已在脚本
  注释中说明，保留"不擅自改写他人条目"的保守策略。
- XCB-02：XCB reply 缓冲区按 4 字节对齐，`QByteArray` 实际由 malloc 分配同样满足对齐；
  属理论 UB，无现实触发路径，暂不引入 memcpy 拷贝开销。
- INK-01/INK-02/UI-01：均为"实时一致性优先"的明确设计取舍，已有注释与回归测试覆盖，
  修改会破坏像素一致性或引入撕裂，不在本次范围内调整。
