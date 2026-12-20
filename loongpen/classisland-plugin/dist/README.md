# 课程批注协作（ClassIsland 插件）

本插件是 loongpen 的 ClassIsland 协作插件：感知 ClassIsland 当前授课课程，并把“哪门课用哪套批注预设”单向下发给 loongpen。

## 作用

- 在 ClassIsland 扩展设置中提供“课程批注协作”设置页，可按科目配置独立预设（侧边栏展开/收起、初始批注模式、软/硬笔、1–20 笔迹大小、六色颜色、三档橡皮尺寸、批注快捷选色开关与从上至下三色）；未启用独立配置的课程使用 loongpen 设置页中的“全局默认”预设兜底。
- 批注快捷选色默认关闭；开启后点击侧边栏「批注」，会在批注按钮下方展开 3 个快捷色块（默认从上至下红/蓝/绿），点选即可切换笔色。
- 课程变化时，插件只更新 loongpen 的“待用默认配置”，**不打断当前放映**；新的预设将在 loongpen 下一次退出 PPT 并重新进入全屏放映时生效。
- 插件不等待、不解析 loongpen 的回执，仅记录本地发送结果。

## 配置存储

- 配置文件位于 ClassIsland 插件配置目录下的 `course-profiles.json`（ClassIsland 的插件配置目录为 `<数据根目录>/Config/Plugins/loongpen.coursecollab/`，与插件安装目录分开存放）。
- 结构包含 `schemaVersion`、`enabled`（总开关“启用协作”）与 `courses`（按课程键保存的独立配置）；旧版本遗留的 `global` 字段会被忽略，全局默认预设已移至 loongpen 设置页并保存在 `pen.ini`。
- 修改后约 350ms 自动防抖保存，写入采用临时文件加原子替换；退出插件前强制落盘。
- 若配置文件损坏无法解析，会备份为 `course-profiles.json.corrupt.<yyyyMMddHHmmss>.bak` 并以默认配置继续运行。

## 单向下发

- 下发通道为本机 Unix 域套接字，路径解析优先级：
  1. 环境变量 `LOONGPEN_CLASSISLAND_SOCKET`（测试/现场覆盖）
  2. `$XDG_RUNTIME_DIR/loongpen/classisland.sock`
  3. `$XDG_CACHE_HOME/loongpen/classisland.sock`（未设置时为 `~/.cache/loongpen/classisland.sock`）
- 消息为 UTF-8 编码、按行分隔（每条以 `\n` 结束）、单行紧凑 JSON，协议版本 `v: 1`，字段包括 `v`、`revision`、`state`、`courseKey`、`courseName`、`nextProfile`、`sentAt`，单条消息限制 16384 字节；`courseKey` 上限 256 字符、`courseName` 上限 128 字符（插件在发送前按 UTF-16 安全截断，不拆分代理对），超出会被 loongpen 整条丢弃。`nextProfile` 可选携带 `quickColorEnabled`（布尔）与 `quickColors`（从上至下 3 个颜色名，缺省红/蓝/绿）。
- 连接失败时进入 1s 起、上限 5s 的退避重试；连接恢复后立即补发当前快照；稳定连接期间约每 5s 重发同版本快照，供 loongpen 重启后追平。

## 构建

在 WSL / Linux 下进入本目录执行：

```bash
bash build.sh
```

脚本会执行 `dotnet publish -c Release -f net8.0` 将产物输出到 `dist/`，并生成标准 ZIP 格式的 `dist/Loongpen.ClassIsland.CourseCollab.cipx`。
