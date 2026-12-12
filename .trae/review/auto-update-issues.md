# loongpen 自动更新问题审查清单

- 审查依据：`auto-update-review-plan.md`
- 审查日期：2026-12-06
- 结论：无 P0；发现 P1 5 项、P2 8 项、P3 5 项。P1/P2 中可在本次安全修复的已全部修复并回归。

## 汇总

| ID | 等级 | 类型 | 位置 | 一句话问题 | 状态 |
| --- | --- | --- | --- | --- | --- |
| AU-01 | P1 | 逻辑缺陷 | `UpdateController::checkNow` | 定时检查撞上下载/待安装后不再排下一次，自动检查永久停摆 | 已修复 |
| AU-02 | P1 | 并发/资源 | `UpdateChecker::failAttempt` | 重试用的匿名 `singleShot` 在 abort/新检查后仍可能触发，叠加请求并覆盖 `m_reply` | 已修复 |
| AU-03 | P1 | 安全/健壮性 | `UpdateChecker::handleFinished` | 清单先 `readAll` 再查 256KB 上限，异常源可撑爆常驻进程内存 | 已修复 |
| AU-04 | P1 | 健壮性 | `UpdateDownloader` | 下载无停滞超时，连接挂死后永远停在 Downloading | 已修复 |
| AU-05 | P1 | 安全/日志 | `UpdateChecker/Downloader::redactUrlQueries` | 遇到第一个无查询串 URL 直接 break，后续 URL 的令牌可能进日志/UI | 已修复 |
| AU-06 | P2 | 安全/健壮性 | `UpdateManifest::parseAsset` | `size` 接受小数且可接近 qint64 上限，后续 `+1MB`/`*3` 可能溢出 | 已修复 |
| AU-07 | P2 | 可用性 | `UpdateChecker::startNextSource` | 源失败计数无冷却，一次抖动后该源在进程生命周期内被永久跳过 | 已修复 |
| AU-08 | P2 | 配置一致性 | `UpdateController::beginInstall` | 自动安装路径使用上次检查的配置快照，手工改密码后仍用旧值 | 已修复 |
| AU-09 | P2 | 打包 | `build-deb.sh` / `selfcontained-deb.sh` | `/etc/loongpen/update.ini` 未登记 conffile，升级会静默覆盖管理员修改 | 已修复 |
| AU-10 | P2 | 安全（接受） | `config/update.ini` | 明文管理员密码写入 `/etc`，文件 0644，本地任意用户可读取 | 接受风险（用户明确要求） |
| AU-11 | P2 | 供应链（接受） | `UpdateManifest` | 清单无签名，源站被完全控制时可下发任意合法版本 | 接受风险（文档已声明） |
| AU-12 | P2 | 文档一致性 | `docs/auto-update.md` §10 | 文档声称重启后 5s 探活，实际实现没有探活 | 已修正文档 |
| AU-13 | P3 | 产品体验 | `UpdateController::snapshot` | `min_supported` 不满足时按钮完全隐藏，用户没有手动下载入口 | 记录（设计如此） |
| AU-14 | P3 | 可维护性 | `UpdateConfig::save` | 密码清空时不会移除旧键（当前无调用方） | 已修复 |
| AU-15 | P3 | 测试覆盖 | `.trae/test/lp-update-unit.sh` | 仅覆盖纯函数与助手，Checker/Downloader/Controller 无自动化覆盖 | 记录 |
| AU-16 | P3 | 健壮性 | `UpdateDownloader` | 206 响应不校验 `Content-Range` 起点；SHA 校验可兜底，但会浪费流量 | 记录 |
| AU-17 | P3 | 部署 | `.gitignore` / CI | `config/update.ini` 不入库，GitHub Actions 构建的 release 包不含自动安装密码 | 记录 |

## 重点问题详情

### AU-01 定时检查停摆（P1，已修复）

- 位置：`loongpen/src/update/UpdateController.cpp` `checkNow()`
- 影响：自动检查是单次 `QTimer`。若 24h 定时器触发时正处于 Downloading/Authorizing/Installing 或 `m_installArmed`，原实现直接 `return`，不再 `scheduleAutoCheck()`，之后整个进程不会再自动检查。
- 复现：把 `check_interval_hours` 设为 1，触发一次下载并保持下载中；1 小时后定时器触发，再恢复网络，观察日志无新的 `event=check start`。
- 修复：所有提前返回分支（忙碌、待安装、被环境变量禁用）都重新排期；配置在函数入口刷新，保证周期是最新值。

### AU-02 重试定时器竞态（P1，已修复）

- 位置：`loongpen/src/update/UpdateChecker.cpp` `failAttempt()`
- 影响：`QTimer::singleShot(300, this, ...)` 不可取消。若 300ms 内发生 `abort()` + 新 `check()`，旧回调看到 `m_running==true` 会再次 `attemptSource()`，在新请求之上再发一条并覆盖 `m_reply`，造成重复请求与请求计数错乱。
- 复现：在单源失败后 300ms 内切换自动更新开关（内部 abort + 重新 check）。
- 修复：改为成员 `QTimer* m_retry`，`abort()`/`check()` 中 `stop()`；回调额外要求 `m_running && !m_reply`。

### AU-03 清单响应无上限读取（P1，已修复）

- 位置：`loongpen/src/update/UpdateChecker.cpp` `handleFinished()`
- 影响：原实现 `body = reply->readAll()` 后才判断 256KB，恶意/异常源返回超大响应时内存直接被撑爆。
- 复现：本地 HTTPS/代理桩返回 1GB 的 `version.json`。
- 修复：连接 `readyRead` 增量累积，超过 256KB 立即 `abort()`；`metaDataChanged` 中预检 `Content-Length`；`finished` 中优先识别“体积异常”，避免误报为 OperationCanceled。

### AU-04 下载停滞无超时（P1，已修复）

- 位置：`loongpen/src/update/UpdateDownloader.cpp`
- 影响：没有数据超时。服务器接受连接后不发送数据时，状态机永远停在 Downloading，`busy=true`，检查开关被禁用，只能等用户关闭自动更新。
- 复现：用只建立连接不回包的 TCP 服务替换下载地址。
- 修复：新增 60s 停滞定时器，每收到数据重置；超时断开连接、保留 `.part`、发出 `failed("下载超时，请检查网络")`。

### AU-05 URL 查询串脱敏（P1，已修复）

- 位置：`UpdateChecker.cpp` / `UpdateDownloader.cpp` 的同名 `redactUrlQueries()`
- 影响：错误文本中若第一个 URL 无 `?`，函数直接 `break`，其后的带 token URL 不会被裁剪，可能进入日志/界面。
- 复现：构造错误字符串 `https://a/x https://b/y?token=secret`。
- 修复：改为逐 URL 扫描，无查询串时继续向后扫描；两份实现保持一致。

### AU-06 清单 size 边界（P2，已修复）

- 位置：`loongpen/src/update/UpdateManifest.cpp` `parseAsset()`
- 影响：`size` 接受 `304000.5`、`1e19` 等值；`static_cast<qint64>` 与后续 `size + 1MB`、`size * 3` 存在溢出/荒谬上限风险。
- 修复：要求 `size` 为有限、正整数且 ≤ 4GiB；新增单测覆盖小数、0、超大值。

### AU-07 源失败计数冷却（P2，已修复）

- 位置：`loongpen/src/update/UpdateChecker.cpp`
- 影响：失败计数跨检查轮次永久累积；两次失败检查后该源在进程剩余生命周期内一直被跳过，源恢复后也不会再用。
- 修复：记录最近失败时间，连续失败 3 次后仅冷却 6 小时，冷却结束清零并重新尝试；成功时清零。

### AU-08 自动安装配置刷新（P2，已修复）

- 位置：`loongpen/src/update/UpdateController.cpp` `beginInstall()`
- 影响：手动点「立即重启」已在 `installNow()` 刷新配置；自动安装走 `evaluatePendingInstall() -> beginInstall()`，仍使用上次检查时的 `install_password`/`install_mode`。
- 修复：`beginInstall()` 入口重新 `m_config.load()`。

### AU-09 conffile（P2，已修复）

- 位置：`packaging/build-deb.sh`、`packaging/selfcontained-deb.sh`
- 影响：`/etc/loongpen/update.ini` 未列入 `DEBIAN/conffiles`，升级时会静默覆盖管理员修改的密码/源。
- 修复：仅当包内含该文件时写入 conffiles；两个 deb 均已验证。

## 接受/记录项

- AU-10：明文管理员密码是用户明确要求的部署方式；已把用户级配置权限收紧到 0600、系统级配置登记 conffile。仍建议改用受限 sudoers/polkit 规则。
- AU-11：清单无签名是文档已声明的首版限制；如需防“源站被完全控制”需引入内置公钥签名。
- AU-13：`min_supported` 不满足时只提示、不提供下载按钮，符合“只提示不自动安装”的产品定义。
- AU-15：网络/下载/控制器缺少离线自动化测试；本次通过单元、冒烟、构建与桩测补充验证，建议后续加本地 HTTP 桩。
- AU-16：206 不校验 `Content-Range`，但最终 SHA-256 会拒绝错误内容；仅在异常服务器上浪费带宽。
- AU-17：CI 从干净仓库构建时不包含被 `.gitignore` 的 `config/update.ini`，release 包会退回 pkexec 弹窗模式。
