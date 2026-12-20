# loongpen 自动更新技术实现文档

- 状态：一期 + 二期已实现（清单协议、多源检查、下载校验、设置页展示、
  pkexec 授权安装、安装窗口与放映延后、安装后自动重启）
- 适用版本：0.0.1 起（当前版本 0.0.2）
- 目标平台：麒麟 V10 / x64（X11）
- 关联文档：[BUILD.md](BUILD.md)、[FAQ.md](FAQ.md)、仓库根目录 `.github/workflows/release.yml`

---

## 1. 目标与非目标

### 1.1 目标

1. 程序能发现新版本、下载安装包、校验完整性，并以**一次系统管理员授权**完成安装；
2. 更新过程不打断正在进行的 WPS 放映与批注；
3. 适配学校网络：支持多个更新源（内网优先、国内平台、GitHub）与失败回退；
4. 更新失败可诊断、可回退，不因网络问题弹错误打扰上课；
5. 源码保持私有/单仓库公开的现状，更新只依赖发布产物，不依赖仓库源码路径。

### 1.2 非目标

- 不做静默提权，不绕过系统密码；
- 不做增量差分更新（安装包约 11MB，收益低于复杂度）；
- 首版不做强制更新/集中管控（后续可由内网源下发策略）。

---

## 2. 现状与约束

| 约束 | 影响 | 设计应对 |
| --- | --- | --- |
| 程序安装在系统区（`/usr/bin`、`/usr/lib/loongpen`、`/etc/xdg/autostart`） | 安装必须管理员授权 | 下载/校验在用户态完成，只有安装步骤请求一次密码 |
| 交付形态有“普通 deb（依赖系统 Qt6）”和“自包含 deb（内置 Qt6）” | 不同机器的可用资产不同 | 清单支持多资产，客户端按“是否内置 Qt”选择 |
| 目标机可能无外网或无法访问 GitHub | 单源不可靠 | 多源按优先级回退，全部失败静默 |
| 应用是常驻单实例，放映中不能重启 | 安装时机受限 | 放映中只下载不安装；默认下次启动生效 |
| 项目刻意只依赖 Qt Core/Gui/Widgets/DBus | 直接实现 HTTPS 成本高 | 新增 Qt6 Network（需同步调整打包） |
| 版本号当前写在 `CMakeLists.txt` 与 `packaging/debian/control` | 容易漂移 | 发版流程强制校验标签与包版本一致 |

---

## 3. 总体流程

```
启动（延迟 + 抖动）
   │
   ├─ 读配置（是否启用、更新源列表、通道）
   │
   ├─ 依次请求 version.json（内网 → 国内平台 → GitHub）
   │        └─ 全部失败：静默结束，记录日志，24h 后再试
   │
   ├─ 比较版本（语义化数字比较；拒绝降级）
   │        └─ 不比当前新：结束
   │
   ├─ 选择资产（selfcontained / system-qt）
   │
   ├─ 下载到用户临时目录（断点重试 + 大小上限）
   │
   ├─ 校验 SHA-256（不符：删除并记录）
   │
   ├─ 通知 UI：“发现新版本”（不弹模态框）
   │
   ├─ 用户点“立即更新” ── 放映中？ ── 是 → 仅提示“退出放映后可安装”
   │                                  └ 否
   ├─ 系统授权（图形密码框）
   │
   ├─ 安装（dpkg，校验退出码）
   │
   ├─ 成功：提示“已更新，重启后生效”；默认下次登录生效
   └─ 失败：保留旧版本，展示原因（设置页可见）
```

---

## 4. 组件划分

| 组件 | 职责 | 线程/进程 |
| --- | --- | --- |
| `UpdateConfig` | 读取/保存更新配置（是否启用、源列表、通道、安装模式） | GUI 线程 |
| `UpdateChecker` | 拉取清单、解析、版本比较、选择资产 | GUI 线程 + 异步网络 |
| `UpdateDownloader` | 下载安装包到用户缓存目录、进度、重试、校验 | GUI 线程 + 异步网络 |
| `UpdateInstaller` | 组织授权安装、解析退出码、记录结果 | GUI 线程 + 子进程 |
| `UpdateState`（UI 侧） | 状态机与文案，供设置页/提示卡渲染 | GUI 线程 |
| `loongpen-updater`（新增系统助手） | 以管理员身份校验并安装指定 deb | 由授权服务拉起的一次性进程 |
| GitHub Actions | 构建普通 deb、生成清单与校验值、发布 Release | CI |

更新逻辑放在独立 `src/update/` 模块，通过信号驱动 UI，不侵入现有 WPS/笔迹/渲染链路。

---

## 5. 发布清单协议（version.json）

### 5.1 文件位置

作为 Release 附件上传，文件名固定为 `version.json`；同时提供 `SHA256SUMS`。
建议 URL（GitHub）：

```
https://github.com/<owner>/<repo>/releases/latest/download/version.json
```

### 5.2 结构

```json
{
  "schema": 1,
  "version": "1.1.0",
  "tag": "v1.1.0",
  "channel": "stable",
  "published_at": "2026-12-01T08:00:00Z",
  "min_supported": "1.0.0",
  "notes": "修复……",
  "assets": [
    {
      "kind": "selfcontained",
      "arch": "amd64",
      "file": "loongpen_1.1.0_amd64.deb",
      "url": "https://github.com/<owner>/<repo>/releases/download/v1.1.0/loongpen_1.1.0_amd64.deb",
      "sha256": "…64位十六进制…",
      "size": 11460000
    },
    {
      "kind": "system-qt",
      "arch": "amd64",
      "file": "loongpen_1.1.0_amd64.deb",
      "url": "https://…/loongpen_1.1.0_amd64.deb",
      "sha256": "…",
      "size": 304000
    }
  ]
}
```

### 5.3 字段规则

| 字段 | 规则 |
| --- | --- |
| `schema` | 必须为 1；未知值直接忽略该清单 |
| `version` | 纯数字点分（可带 `-beta.N`），用于比较 |
| `channel` | `stable` / `beta`；与本地配置不匹配则跳过 |
| `min_supported` | 低于此版本的客户端只提示、不自动安装（可选） |
| `assets[].kind` | `selfcontained`（内置 Qt）或 `system-qt`（依赖系统 Qt6） |
| `assets[].sha256` | 必填；与下载文件不一致一律丢弃 |
| `assets[].size` | 可选；用于下载前限制与进度 |
| `notes` | 纯文本，UI 只展示前 N 行 |

### 5.4 资产选择

1. 探测本机安装形态：存在 `/usr/lib/loongpen/lib/libQt6Core.so.6` → 优先 `selfcontained`；
2. 否则选 `system-qt`；
3. 目标资产缺失时不回退到另一种形态（避免装出无法运行的组合），只提示“该版本暂不支持当前安装形态”。

---

## 6. 更新源与回退

### 6.1 源列表（按顺序尝试）

| 优先级 | 源 | 说明 |
| --- | --- | --- |
| 1 | 学校内网（可配置） | 断网/限网环境唯一可靠来源 |
| 2 | 国内代码托管/对象存储 | 直连稳定，费用低 |
| 3 | GitHub `releases/latest/download/version.json` | 官方源 |
| 4 | ghproxy 镜像（内置：gh-proxy.com、ghfast.top） | 无法直连 GitHub 时兜底 |

内置默认顺序为：GitHub 官方 → gh-proxy.com → ghfast.top。通过 ghproxy 拉到的清单里
`assets[].url` 仍指向 `github.com`，客户端会按来源自动加上同一镜像前缀
（`https://gh-proxy.com/https://github.com/...`），避免下载阶段再次被墙；已校验
两个镜像都能直接返回安装包字节（非 302 跳回 GitHub）。

> 安全提示：ghproxy 属于第三方代理，清单本身未签名（二期拟加 Ed25519），
> 仅 SHA-256 保护安装包、不保护清单内容。条件允许时应优先使用自控的校内源。

### 6.2 规则

- 每个源超时 5s，最多重试 1 次；任一源返回合法清单即停止；
- 清单里 `url` 指向的安装包可与清单不同源（镜像分离）；
- 所有源失败：**不提示**，只写日志（分类 `UPDATE`），下次按检查周期重试；
- 记录每个源最近失败次数，连续失败 3 次后进入 6 小时冷却，冷却结束自动恢复尝试；避免每次先等内网超时，也避免一次抖动永久禁用源；
- 支持 `LOONGPEN_UPDATE_SOURCE` 环境变量覆盖（现场排障/内网联调）。

---

## 7. 检查策略

| 项 | 取值 | 理由 |
| --- | --- | --- |
| 启动后首次检查延迟 | 120s + 0~10min 随机抖动 | 避开登录高峰，避免整间教室同时打源站 |
| 检查周期 | 24h（可配 1~168h） | 课堂场景无需更频繁 |
| 手动检查 | 设置页按钮，随时 | 现场需要 |
| 失败退避 | 1h → 4h → 12h 封顶 | 断网环境不反复超时 |
| 放映中 | 允许检查与下载，不安装 | 不打断课堂 |
| 日志 | 成功/失败都记录版本、源、耗时、错误码 | 便于现场取证 |

---

## 8. 下载与校验

### 8.1 路径

```
$XDG_CACHE_HOME/loongpen/update/          # 默认 ~/.cache/loongpen/update
  ├─ loongpen_1.1.0_amd64.deb             # 下载中的临时文件（.part）
  ├─ loongpen_1.1.0_amd64.deb.part
  └─ state.json                           # 最近检查/下载结果（可选）
```

### 8.2 规则

1. 先写 `.part`，校验通过后原子改名；
2. 断点续传：支持 `Range`，服务器不支持则整包重下；
3. 大小上限：清单 `size` 必须为正整数且 ≤ 4GiB，存在时以 `size + 1MB` 为上限；缺失时固定 200MB 上限；
4. 校验：`QCryptographicHash::Sha256` 流式计算，避免整包读入内存；
5. 校验失败：删除 `.part` 与成品，记录“哈希不匹配（期望/实际前 8 位）”；
6. 重定向：只允许同协议（HTTPS→HTTPS）；出现 HTTPS→HTTP 直接中止；
7. 并发：同一时刻只允许一个下载任务；
8. 停滞超时：60s 内没有新数据则中止本次传输并保留 `.part` 供下次续传，避免连接挂死永久停在“下载中”。

---

## 9. 授权与安装

### 9.1 两种安装模式（配置项，默认 A）

**模式 A：系统授权框直接安装（默认）**

- 新增 root 助手 `/usr/lib/loongpen/loongpen-updater`；
- 调用方式：`pkexec /usr/lib/loongpen/loongpen-updater <deb 路径> <sha256>`；
- 助手的职责（只做这几件事）：
  1. 校验参数：路径必须位于 `/var/tmp/loongpen-update/` 或调用者缓存目录的白名单前缀；
  2. 重新计算 sha256，与参数不一致直接拒绝；
  3. `dpkg -i` 安装，返回其退出码；
  4. 输出固定格式结果行，便于主程序解析；
- 主程序只读取退出码，不解析 root 助手的任意输出执行动作；
- 授权失败（用户取消/无 polkit 代理）：按“取消”处理，不重试、不落错误弹窗。
- 若配置了 `install_password`：改用 `sudo -S` 自动授权（密码只经 stdin 传入），
  成功后同样执行 root 助手；密码错误或无 sudo 权限按“取消授权”处理，不重启。

**模式 B：交给系统安装器（备选）**

- `xdg-open <deb>` 打开麒麟/深度软件中心，由用户确认；
- 主程序只能记录“已移交安装器”，无法得知安装结果；
- 适合 polkit 不可用或系统策略要求走软件中心的机器。

### 9.2 退出码约定

| 退出码 | 含义 | 主程序行为 |
| --- | --- | --- |
| 0 | 安装成功 | 标记“已更新，重启后生效” |
| 1 | dpkg 失败 | 保留旧版本，展示“安装失败”，日志附 dpkg 输出摘要 |
| 2 | 校验不匹配 | 删除安装包，提示“安装包校验失败” |
| 3 | 参数/路径非法 | 记录安全日志，提示“更新包异常” |
| 126/127 | 授权被拒/找不到助手 | 提示“已取消授权”或“更新组件缺失” |

### 9.3 安装前置检查

- 当前不在放映（`WpsMonitor::state() != FullscreenPlaying`）；
- 没有正在进行的批注笔迹（可等待 1s 后复查）；
- 磁盘剩余空间 ≥ 安装包体积 × 3；
- 同一版本不重复安装（记录已安装版本与哈希）。

---

## 10. 生效与重启

| 策略 | 行为 | 默认 |
| --- | --- | --- |
| 自动重启 | 安装成功后延迟 2s 拉起新进程并退出，落实更新 | ✅ |
| 允许时段 | 自动安装与自动重启只在 `install_windows`（12:00-14:00、18:00-19:00）内执行；用户点「立即重启」可跳过时段 | 自动强制 / 手动按需 |
| 放映/批注中 | 禁止安装/重启，退出放映且笔迹结束后自动继续 | 强制 |

立即重启的实现要点：

1. 先写入“待重启”标记，再 `QCoreApplication::quit()`；
2. 通过 `QProcess::startDetached` 启动 `sh -c "sleep 2; exec /usr/bin/loongpen"`；
3. 新进程拿到单实例锁后正常驻留；旧进程已退出，不会互相阻塞；
4. 不做启动探活与自动回滚：若新进程因环境问题未能启动，现场按普通启动失败排查
   （避免探活脚本与常驻单实例互相触发循环重启）。

---

## 11. 回退

1. 安装前把**当前已安装包**（若本地缓存存在）复制到 `~/.cache/loongpen/update/rollback/`；
2. 安装成功后保留上一版本 deb，标注“可回退”；
3. 设置页提供“回退到上一版本”（同样需要一次授权安装）；
4. 版本记录增加 `pending_verify` 标记：
   - 新版本首次启动成功后清除；
   - 若连续两次启动都停留在 `pending_verify`，设置页高亮“建议回退”；
5. 不做自动回退：更新后无法启动时程序本身无法执行回滚，需人工/内网工具处理；文档中明确该边界。

---

## 12. 安全设计

| 风险 | 措施 |
| --- | --- |
| 传输被篡改 | 全链路 HTTPS；拒绝降级到 HTTP |
| 安装包被替换 | 强制 SHA-256 校验；清单与包可来自不同源 |
| 版本降级攻击 | 只接受比当前新的版本；`min_supported` 之外只提示 |
| 恶意清单注入 | 严格字段校验；限制 `notes` 长度；URL 仅允许 https |
| 提权面扩大 | root 助手只接受“白名单目录 + 哈希匹配”的本地 deb；不执行任意命令 |
| 路径穿越 | 文件名只取 basename；下载目录固定；助手再次校验前缀 |
| 信息泄露 | 日志不打印完整 URL 查询串与令牌 |
| 伪造源 | 清单与包分源校验；后续可加 Ed25519 签名（内置公钥，作为二期增强） |

> 说明：当前方案不依赖 GitHub 账号令牌，终端只做匿名 HTTPS 读取；私有仓库的发布附件不适合本方案。

---

## 13. 配置项

文件：`~/.config/loongpen/update.ini`（QSettings INI）

```ini
[update]
enabled=true
channel=stable
check_interval_hours=24
sources=https://intranet.example.edu/loongpen/version.json,https://gitee.com/<owner>/<repo>/raw/master/version.json,https://github.com/<owner>/<repo>/releases/latest/download/version.json
install_mode=system_dialog
auto_download=true
auto_install=true
install_windows=12:00-14:00,18:00-19:00
; 可选：受控目标机无人值守安装用。留空则走 pkexec 弹授权框
install_password=
```

> `/etc/loongpen/update.ini` 可作为系统级默认配置，用户配置中的同名键优先。
> 构建时若存在 `loongpen/config/update.ini`，会随包安装为 `/etc/loongpen/update.ini`
>（该文件含明文凭据，已加入 `.gitignore`，不进入版本库）。
> `install_password` 为明文管理员密码：配置文件权限会被收紧到 0600（用户级），
> 系统级文件随 deb 分发时可被本机所有用户读取，请仅在单用户/受控目标机使用。

| 键 | 默认 | 说明 |
| --- | --- | --- |
| `enabled` | `true` | 关闭后不检查、不提示；关于页提供同名开关 |
| `channel` | `stable` | `stable` / `beta` |
| `check_interval_hours` | `24` | 1~168 |
| `sources` | GitHub 官方 + gh-proxy.com + ghfast.top | 逗号分隔，按顺序尝试 |
| `install_mode` | `system_dialog` | `system_dialog` / `software_center` |
| `auto_download` | `true` | 关闭后只在用户点击时下载 |
| `auto_install` | `true` | 下载校验完成后，在允许时段自动安装并重启 |
| `install_windows` | `12:00-14:00,18:00-19:00` | 只允许在这些时段安装与重启（半开区间；跨零点也支持） |
| `install_password` | 空 | 管理员密码；非空时安装改用 `sudo -S` 自动授权（密码只经 stdin，不出现在命令行与日志） |

安装前置条件（缺一即延后，每 30s 复查一次）：当前不在全屏放映、
没有进行中的批注笔迹、当前时间落在 `install_windows` 内、磁盘可用空间充足。
安装成功后自动重启以落实更新（先延迟 2s 再拉起新进程，避免单实例锁竞争）。

环境变量（排障覆盖，优先级高于配置）：`LOONGPEN_UPDATE_SOURCE`、`LOONGPEN_UPDATE_DISABLE=1`、
`LOONGPEN_UPDATE_CHECK_DELAY=<秒>`（启动后首次检查延迟）。

---

## 14. UI 与文案

设置页“关于/服务”区域新增：

| 元素 | 内容 |
| --- | --- |
| 当前版本 | `0.0.2` |
| 最近检查 | 时间 + 结果（已是最新 / 发现 1.1.0 / 检查失败） |
| 按钮 | “检查更新”（手动） |
| 自动更新开关 | “关闭自动更新 / 开启自动更新”，写入 `update.ini` 的 `enabled`；关闭后停止检查、下载与待安装 |
| 默认笔型 | 版本信息卡片右侧的「硬笔 / 软笔」切换（位于「重置」左侧）：按钮显示“点击后将切换到的笔型”（当前软笔显示“硬笔”）；点击立即切换后续批注的笔型，并写入 `~/.config/loongpen/pen.ini`，下次放映沿用 |
| 重置 | 版本信息卡片右侧的“重置”（与自动更新开关右对齐）：模态二次确认（破坏性操作，默认按钮为“取消”）后删除 `update.ini` 与 `pen.ini`、清空已下载更新包、重装 WPS 加载项、服务开关恢复开启，回到首次运行状态；授权/安装进行中禁用 |
| 发现新版本 | 版本号 + 更新说明摘要 + “下载”（自动下载开启时为“立即重启”） |
| 下载中 | 仅显示进度条与百分比（不阻塞界面，不额外显示状态文案） |
| 已下载 / 待安装 | “立即重启”：立即授权安装并在成功后重启；放映/批注中拒绝 |
| 失败 | 一行原因 + “查看日志” |

原则：更新相关提示**不用模态对话框**，走现有底部提示卡；放映中只显示“已下载，退出放映后可安装”，不弹密码框。

---

## 15. 代码落点（后续实现）

### 15.1 新增模块

```
src/update/
  UpdateConfig.h/.cpp        # 配置读写
  UpdateManifest.h/.cpp      # 清单解析与版本比较（纯函数，易单测）
  UpdateChecker.h/.cpp       # 多源请求、选择资产
  UpdateDownloader.h/.cpp    # 下载、续传、哈希校验
  UpdateInstaller.h/.cpp     # pkexec 调用、退出码映射、结果记录
  UpdateController.h/.cpp    # 状态机，对外信号
```

### 15.2 既有文件改动（仅接口级）

| 文件 | 改动 |
| --- | --- |
| `src/CMakeLists.txt` | 增加 `update` 库；`find_package(Qt6 ... Network)` |
| `src/core/AppController.*` | 暴露“是否放映中/是否有活动笔迹”查询；退出前刷新待重启标记 |
| `src/ui/SettingsStatus.h` | 增加 `currentVersion / updateAvailable / updateState` 等展示字段 |
| `src/ui/SettingsDialog.*` | 增加更新区域与按钮 |
| `src/main.cpp` | 启动后延迟调度首次检查；`--check-update` 调试入口 |
| `packaging/selfcontained-deb.sh` | 收集 `libQt6Network.so.6`、TLS 插件与 OpenSSL 依赖 |
| `packaging/debian/control` | 普通 deb 增加 `libqt6network6` 依赖 |
| `packaging/debian/` | 新增 `loongpen-updater` 助手与 polkit 策略文件、安装路径 |

### 15.3 网络层注意

Qt 6.2 的 HTTPS 依赖 TLS 后端插件（OpenSSL）。自包含包必须同时打包：

- `libQt6Network.so.6*`
- `plugins/tls/libqopensslbackend.so`（路径以 chroot 内 `/opt/qt6/plugins/tls/` 为准）
- `libssl.so.1.1`、`libcrypto.so.1.1`（由依赖收集自动带入，需确认）

否则目标机 `https` 请求会报 “TLS initialization failed”。

---

## 16. 状态机

```
Idle ──检查──> Checking ──无更新──> Idle
                  │
                  ├─有更新─> Available ──下载──> Downloading ──校验─> Ready
                  │                                      └─失败─> Failed
                  └─失败─> Failed（静默，退避重试）

Ready ──用户确认且非放映──> Authorizing ──取消──> Ready
                                   └─授权──> Installing ──成功──> Installed
                                                        └─失败──> Failed（保留旧版）
```

状态变化只通过信号通知 UI，不阻塞主线程；所有网络/子进程均异步。

---

## 17. 发版流程

1. 同步版本号：`packaging/debian/control`、`CMakeLists.txt`（后续建议抽成单一 `VERSION` 文件）；
2. 提交并打标签 `vX.Y.Z`；
3. GitHub Actions：
   - `ubuntu-22.04` 构建普通 deb；
   - 生成 `version.json`（含 `assets`）与 `SHA256SUMS`；
   - 发布 Release 并上传附件；
4. 维护者本地构建自包含 deb，手工上传到同一 Release，并把它的 `sha256/size` 补进 `version.json`（或由发版脚本生成完整清单后一次性上传）；
5. 可选：把同一份产物同步到内网/对象存储，并更新对应 `version.json`。

> 注意：CI 与标签版本不一致时必须失败（现有 workflow 已校验），避免发布错版本。

---

## 18. 测试计划

| 用例 | 方法 | 断言 |
| --- | --- | --- |
| 版本比较 | 单元测试 | `1.0.0 < 1.0.1 < 1.10.0`；预发布低于正式版 |
| 清单解析 | 单元测试 | 缺字段/错 schema/负 size/超长 notes 一律拒绝 |
| 多源回退 | 本地 HTTP 桩 | 第一源 404/超时 → 使用第二源 |
| 哈希不符 | 篡改本地包 | 拒绝安装、删除文件、状态 Failed |
| 降级 | 清单版本低于当前 | 不提示安装 |
| 断网 | 关闭桩服务 | 静默，按退避重试，无弹窗 |
| 放映中点击更新 | 模拟放映状态 | 不授权、不安装，仅提示 |
| 授权取消 | 助手桩返回 126 | 状态回 Ready，可重试，无错误弹窗 |
| 安装失败 | 助手桩返回 1 | 保留旧版，展示原因 |
| 立即重启 | 实际进程 | 旧进程退出，2s 后新进程驻留 |
| 自包含包安装 | Kylin 真机/VM | 更新后新版本启动，Qt/TLS 正常 |
| 回归 | 现有 `.trae/test` | 更新模块不改变现有行为 |

---

## 19. 分期实施

| 阶段 | 范围 | 验收 |
| --- | --- | --- |
| 一期 | 清单协议 + 多源检查 + 设置页展示 + 手动下载 | 能看到新版本、下载并校验；**不安装、不涉及权限** |
| 二期 | 自动下载 + root 助手 + polkit 授权安装 | 一次密码完成安装；取消授权可恢复 |
| 三期 | 回退、立即重启、内网源联动、日志与 FAQ | 弱网/断网/安装失败均可解释与恢复 |

建议一期先落地，既不改现有安装方式，也不触碰提权面。

---

## 20. 风险与待定项

1. **polkit 可用性**：部分麒麟/UOS 精简会话没有授权代理，`pkexec` 无法弹框；需要保留“软件中心”模式；
2. **自包含包的 CI 构建**：托管 runner 无法复现 focal + 预编译 Qt6，当前只能本地构建后手工上传；
3. **签名机制**：首版只有 SHA-256；若后续需要防“源站被完全控制”，应引入内置公钥的 Ed25519 签名；
4. **证书根**：自包含包不携带 CA 证书，依赖系统证书库；精简系统需确认 `ca-certificates` 存在；
5. **Qt Network 依赖**：会改变依赖闭合清单，需同步更新自包含打包与冒烟测试；
6. **多用户机器**：更新是系统级的，任意用户安装后所有用户生效；是否允许非管理员用户触发需产品确认。

---

## 附录 A：调试命令（实现后可用）

```bash
# 关掉自动检查，只手动触发
LOONGPEN_UPDATE_DISABLE=1 loongpen --check-update

# 指定内网源
LOONGPEN_UPDATE_SOURCE=https://intranet.example.edu/loongpen/version.json loongpen --check-update

# 校验本地包
sha256sum loongpen_1.1.0_amd64.deb
dpkg-deb -f loongpen_1.1.0_amd64.deb Package Version Architecture
```

## 附录 B：退出码与日志分类

- 日志分类统一使用 `UPDATE`（沿用 `LP_DEBUG("UPDATE", ...)`）；
- 关键字段：`event=check|download|verify|install|restart`、`version`、`source`、`ms`、`result`；
- 不记录完整下载 URL 的查询串，不记录用户主目录绝对路径以外的敏感信息。
