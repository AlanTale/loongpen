# loongpen 编译部署教程（麒麟 V10 / x64）

## 1. 依赖准备（目标机或构建机）

```bash
sudo apt install build-essential cmake pkg-config \
    qt6-base-dev libqt6dbus6 qt6-base-dev-tools \
    libx11-dev libxcb1-dev libxext-dev libxtst-dev
```

- Qt ≥ 6.2（Qt Widgets + DBus；代码未使用 6.2 之后的 API，兼容麒麟源自带 Qt）
- X11 扩展：xcb、xext（XShape 输入穿透）、xtst（XTEST 翻页兜底）

> 可选编译开关：`-DLOONGPEN_ENABLE_DEBUG_LOG=ON`（触控点/WPS 状态/页码/窗口
> 位置调试日志，**恒输出**）、`=OFF`（彻底剥离日志探针，字符串不进二进制）、
> `=RUNTIME`（**默认**：不写死宏，运行期由环境变量 `LOONGPEN_DEBUG` 打开——
> 交付包为 Release，现场取证靠它，见 FAQ 第 14 条）；
> `-DLOONGPEN_NO_XSHAPE=ON`（无 libXext 环境降级）。

## 2. 编译（AMD64 / x86_64 目标机直接编译）

```bash
cd loongpen
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build -j$(nproc)
sudo cmake --install build     # 安装 /usr/bin/loongpen
```

交付目标固定为 x64（AMD64 / x86_64）+ 麒麟 V10，使用系统编译器直接构建即可；
Release 配置由 CMake 默认优化级别编译，无需额外 `-march` 参数。

## 3. 打包 deb

```bash
./packaging/build-deb.sh
# 产物：packaging/loongpen_<版本>_<架构>.deb（架构按当前机器自动检测命名）
sudo dpkg -i packaging/loongpen_*.deb
```

### 3.1 自包含 deb（内置 Qt6 运行时，推荐交付）

普通 deb 依赖目标机自带的 Qt6/X11 运行时；两种 deb 都随包携带 WPS 加载项
（`/usr/lib/loongpen/wps-addon`），因此页码桥在两种安装方式下都可用。
教学一体机上 Qt6 版本不匹配时，用自包含包更稳妥——它随包携带 Qt6 运行库、
xcb 平台插件与全部非 glibc 依赖，并在 glibc 2.31 环境编译，可装到更低版本的系统上：

```bash
# 必须在 WSL 内构建（focal chroot 提供 glibc 2.31 编译环境）
wsl -d Ubuntu -u root -- bash -c "cd /mnt/d/.wuzhou_app/AI/PPT/loongpen; \
  LOONGPEN_EXPECTED_ARCH=amd64 bash packaging/selfcontained-deb.sh; \
  cp /root/loongpen-selfcontained.deb packaging/"
# 脚本先把产物写在 /root/loongpen-selfcontained.deb，上面已拷贝回 packaging/；
# 产物：packaging/loongpen-selfcontained.deb，装法同样是 sudo dpkg -i
```

- 脚本以 chroot 的实际架构为准；与 `LOONGPEN_EXPECTED_ARCH` 不一致时**直接中止**，
  防止错误架构的包出厂。本项目交付目标固定为 x64，打包时传
  `LOONGPEN_EXPECTED_ARCH=amd64`；chroot 不是 amd64 时脚本会拒绝出包。
- 脚本内含**依赖闭合校验**：任何非系统库缺失都会中止，不会产出不完整包。
- 包内另含 WPS 加载项与 `install-wps-addon.sh`。loongpen 登录自启时会以桌面用户
  身份自动安装加载项并安全合并 `publish.xml`（保留其它加载项）；手工兜底见
  [FAQ.md](FAQ.md) 第 16 条。

## 4. 无 root 权限的构建与部署（教学机共用账号场景）

构建与运行全程不需要 root——root 只影响 `dpkg -i`（装到 /usr），而这步可完全绕过：deb 只是分发形式的便利，不是运行的前提。

### 4.1 前置依赖自检（仅查询，无需任何权限）

```bash
# Qt6 开发库是否可用
pkg-config --modversion Qt6Widgets Qt6DBus 2>/dev/null || qmake6 --version

# 编译工具
cmake --version | head -1 ; gcc --version | head -1

# X11 开发头文件（lpx11 模块需要）
pkg-config --modversion x11 xcb xext xtst
```

### 4.2 构建与运行（全部在用户目录内）

```bash
cd ~/loongpen
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
./build/src/loongpen     # 直接即可运行
```

### 4.3 安装到用户目录（替代 dpkg -i）

```bash
cmake --install build --prefix ~/.local
# 二进制落在 ~/.local/bin/loongpen
echo 'export PATH=$HOME/.local/bin:$PATH' >> ~/.bashrc && source ~/.bashrc
```

### 4.4 用户级自启（仅从源码 / 用户目录安装时需要）

> **deb 安装（`dpkg -i`）不需要本节任何操作**：包内已含
> `/etc/xdg/autostart/loongpen.desktop`（纯数据文件，落盘即生效），登录桌面
> 即自动驻留。包内那份 systemd 用户单元**默认不启用**（与 autostart 同时
> 启用会让两条路径互抢单实例锁，后到者静默退出）；需要崩溃自愈时
> 按第 5 节手动启用。本节只适用于 `cmake --install --prefix ~/.local`
> 这类无 root 安装。

- systemd 用户服务：`cp config/loongpen.service ~/.config/systemd/user/`，
  **并把其中 `ExecStart=/usr/bin/loongpen` 改为实际二进制路径**（如
  `/home/<用户>/.local/bin/loongpen`），然后
  `systemctl --user daemon-reload && systemctl --user enable --now loongpen`
- 桌面自启：`cp config/loongpen-autostart.desktop ~/.config/autostart/`（Exec 路径同样需改）

### 4.5 依赖缺失时的兜底

- 首选：请管理员安装 `qt6-base-dev libx11-dev libxcb1-dev libxext-dev libxtst-dev` 等开发包；
- 无开发包但同架构有多台机器：在**有权限的机器上编译**，把 `build/src/loongpen`
  二进制直接拷到目标机运行——目标机只需 Qt6/X11 **运行时**库，无需开发包；
- 注意：deb 的 `dpkg -i` 安装必须 root；无 root 时跳过 deb（见上 4.3 用户目录安装），
  或把 deb 交给管理员安装。

## 5. 自启：登录桌面后自动驻留

**deb 安装即生效，无需任何手工操作**：包内 `/etc/xdg/autostart/loongpen.desktop`
是纯数据文件，桌面在登录时直接读取，不依赖维护脚本。

**注意语义**：这是"用户登录进入桌面后自启"，不是内核级开机自启——本程序需要
X11 会话（系统托盘、透明叠加窗口、XShape 输入穿透），系统启动阶段尚无图形
会话，跑起来也连不上 X。教学一体机通常开启自动登录，体验上等同于开机即驻留。

程序不随 WPS 退出而退出：WPS 关闭后进程继续在托盘后台驻留，等待下一次放映。

### 可选：改用 systemd 服务（换取崩溃自愈）

包内另装有一份 `/usr/lib/systemd/user/loongpen.service`，**默认不启用**。它的
价值是 `Restart=on-failure`：教学机长时间无人值守，进程被外部杀掉后自动拉起。

**两者只启用其一**——同时启用会让登录时两条路径互抢单实例锁，后到者会静默
退出（不再弹旧的"已在后台运行"提示卡）：

```bash
# 改用 systemd 自启：先移除 autostart 条目，避免双路
sudo rm -f /etc/xdg/autostart/loongpen.desktop
sudo systemctl --global enable loongpen.service
```

### 手动配置（无 root / 用户目录安装 / 单独给某个用户配置时）

**方式 A：systemd 用户服务**

```bash
mkdir -p ~/.config/systemd/user
cp config/loongpen.service ~/.config/systemd/user/
systemctl --user daemon-reload
systemctl --user enable --now loongpen
```

**方式 B：桌面 autostart**

```bash
cp config/loongpen-autostart.desktop ~/.config/autostart/
```

**建议只启用一种**：两条路径同时生效时不会多开进程（`QLockFile` 单实例锁会让
后启动的实例静默退出）。
`~/.config/autostart/` 条目需要 `X-GNOME-Autostart-enabled=true`，缺省时部分
桌面会把条目当作已禁用，样例中已显式写入。

### 桌面菜单/快捷方式启动

菜单入口（`packaging/loongpen.desktop`）的 Exec 带 `--show-settings`；登录自启
（`config/loongpen-autostart.desktop`）与 systemd 单元刻意不带该参数。因此：

- 登录自启：静默后台驻留，不创建窗口，也不显示任务栏项；
- 开始菜单/桌面快捷方式：直接打开设置页；
- 后台已在运行时从菜单启动：第二个进程写 `loongpen.show-settings` 请求文件后
  静默退出，已有实例把设置页唤到前台，不再弹旧提示卡。

## 6. 运行验证

1. 安装 deb 后重新登录，托盘应已出现图标（无需手动启动；单实例锁防多开）；
2. WPS 打开 PPT → 全屏放映：屏幕左右自动出现白色侧边栏
   （放映判定只认 WPS 加载项，须先安装/启用加载项，见 3.1 节与 FAQ 第 16 条）；
3. 点【批注】→ 按钮浅灰高亮，并从该按钮向外凸出磁吸贴片（内含 chevron 展开图标）；
   点标签 → 弹出软笔面板；
4. 在画面书写（多指同时书写；批注状态下轻点也画点）；
5. 点【橡皮】→ 面板内三档尺寸/清页；
6. 点【退出】→ 直接结束 WPS 放映并清空全部笔迹（无二次确认）。

## 7. 常见问题

见 [FAQ.md](FAQ.md)。
