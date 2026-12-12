# loongpen 自动更新审查修复报告

- 日期：2026-12-06
- 方案：`.trae/review/auto-update-review-plan.md`
- 清单：`.trae/review/auto-update-issues.md`
- 结论：P0 0 项；P1 5 项、P2 8 项已全部处理（其中 2 项为明确接受风险）；P3 5 项已记录，2 项顺带修复。

## 1. 修复内容

| ID | 修复文件 | 行为变化 |
| --- | --- | --- |
| AU-01 | `src/update/UpdateController.cpp` | `checkNow()` 在忙碌/待安装/环境变量禁用分支都会重新 `scheduleAutoCheck()`；配置在入口刷新，避免 24h 定时器被消费后自动检查永久停摆 |
| AU-02 | `src/update/UpdateChecker.{h,cpp}` | 单源重试改为成员 `QTimer* m_retry`，`abort()/check()` 会停止；回调要求 `m_running && !m_reply`，消除叠加请求 |
| AU-03 | `src/update/UpdateChecker.cpp` | 清单响应改为 `readyRead` 增量累积，超 256KB 立即 abort；`metaDataChanged` 预检 `Content-Length`；`finished` 优先识别“体积异常” |
| AU-04 | `src/update/UpdateDownloader.{h,cpp}` | 新增 60s 停滞超时，收到数据即重置；超时断开连接、保留 `.part`、`failed("下载超时，请检查网络")` |
| AU-05 | `UpdateChecker.cpp` / `UpdateDownloader.cpp` | `redactUrlQueries()` 不再因第一个无查询串 URL 提前退出，后续 URL 的 query token 也会被裁掉 |
| AU-06 | `src/update/UpdateManifest.cpp` | `size` 必须为有限正整数且 ≤ 4GiB；拒绝小数、0、超大值，消除后续运算溢出 |
| AU-07 | `src/update/UpdateChecker.{h,cpp}` | 失败计数增加 6 小时冷却，冷却结束自动清零重试；成功后清零并清除时间戳 |
| AU-08 | `src/update/UpdateController.cpp` | `beginInstall()` 入口重新加载配置，自动安装也能用最新 `install_password/install_mode` |
| AU-09 | `packaging/build-deb.sh`、`packaging/selfcontained-deb.sh` | 配置随包时写入 `DEBIAN/conffiles`，升级保留管理员修改 |
| AU-12 | `docs/auto-update.md` §10 | 删除“5s 探活”的不实描述，明确不做探活/自动回滚 |
| AU-14 | `src/update/UpdateConfig.cpp` | `save()` 在密码为空时 `remove("install_password")` |
| 文档 | `docs/auto-update.md` §6/§8 | 同步源冷却 6h、size ≤ 4GiB、下载停滞 60s 的行为 |

未改代码、明确记录的风险：明文密码（用户要求）、清单无签名、`min_supported` 无手动下载、206 不校验 `Content-Range`、CI 构建不含本地配置。

## 2. 回归验证

### 2.1 更新模块单元测试

命令：`wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-update-unit.sh`

```text
[OK] negative size rejected
[OK] fractional size rejected
[OK] zero size rejected
[OK] oversized size rejected
...
[OK] 非白名单路径 → 退出码 3
[OK] 哈希不匹配 → 退出码 2
[OK] 无效 deb → dpkg 失败退出码 1
============================================================
PASS=5 FAIL=0
============================================================
```

### 2.2 设置页冒烟（构建 + UI + QSS）

命令：`wsl -d Ubuntu -u root -- bash /mnt/d/.wuzhou_app/AI/PPT/.trae/test/lp-settings-smoke.sh`

```text
[OK] Release 构建
[OK] 离屏 UI 断言
[OK] 后台启动不弹设置
[OK] 菜单启动唤起设置
[OK] Esc 关闭设置窗且后台进程存活
[OK] 首次菜单启动弹设置
[OK] QSS 无解析错误
============================================================
PASS=10 FAIL=0
============================================================
```

### 2.3 全量编译

命令：`cmake --build /root/lp-render/b -j4`

```text
[100%] Linking CXX executable loongpen
[100%] Built target loongpen
BUILD_RC=True
```

### 2.4 产物

| 产物 | 大小 | 时间 | 架构 | conffiles |
| --- | --- | --- | --- | --- |
| `packaging/loongpen-selfcontained.deb` | 13,430,612 | 15:28 | amd64 | `/etc/loongpen/update.ini` |
| `packaging/loongpen_0.0.1_amd64.deb` | 372K | 15:26 | amd64 | `/etc/loongpen/update.ini` |

自包含 deb SHA-256：`f7c069235f2418d8b75fa143c0963f09985cbd880e92e61f72dc59cddc6538db`

> GitHub Release `v0.0.1` 当前附件仍是修复前的构建（SHA-256 `343f…`）。本次未重新上传；如需让自动更新拿到本次修复，需要再次覆盖上传该 Release 附件。

真实校验输出：

```text
--- selfcontained control ---
/etc/loongpen/update.ini
Package: loongpen
Version: 0.0.1
Architecture: amd64
--- normal control ---
/etc/loongpen/update.ini
Package: loongpen
Version: 0.0.1
Architecture: amd64
```

## 3. 未覆盖/建议

1. **网络分支缺少自动化测试**：Checker/Downloader 的超时、体积上限、Range、停滞超时本次通过代码审查 + 纯函数单测 + 构建回归覆盖；建议后续补本地 HTTPS 桩（或可注入的传输层）做确定性网络测试。
2. **明文管理员密码**：仍是最主要的现场风险（`/etc/loongpen/update.ini` 0644）。建议后续改为“受限 sudoers NOPASSWD / polkit 规则 + 不存密码”。
3. **清单签名**：首版仅 SHA-256；如需防源站被完全控制，应引入内置公钥签名。
4. **CI 发布**：`config/update.ini` 被 `.gitignore`，Actions 构建的包不含密码配置；如走 CI 发布，需要在目标机单独部署该文件或改用免密授权规则。
5. **文档包内版本**：修复报告与文档在打包后仍有少量文字更新；按仓库规则纯文档变更不重打包，二进制与脚本修复均已包含在 15:26/15:28 的产物中。
