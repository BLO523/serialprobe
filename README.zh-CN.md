# SerialProbe 2.1.0

轻量级 Windows 串口探测 / 串口监视工具：**单个 exe**（147,968 字节，约 145 KB），免安装、零运行库依赖。
双击即打开图形界面 **Serial Monitor**（全英文界面），带启动 Splash、应用图标、实时接收与 **Text / HEX 发送**；带参数运行则是命令行工具。

> 1.0 版是控制台子系统程序，双击只会弹出黑框。2.0 改为 GUI 子系统（`/SUBSYSTEM:WINDOWS`），入口处分派：
> 无参数 → 图形界面；带参数 → 命令行模式（自动接上父控制台或复用重定向句柄）。
> 2.1 增加发送栏（Text / HEX、CRLF、TX 回显与计数），并把 exe 从 234 KB 压缩到 148 KB（详见"体积压缩实测对比"）。

## 文件说明

| 文件 | 说明 |
| --- | --- |
| `serialprobe.exe` | 成品：单文件可执行程序（x86，147,968 字节），GUI + CLI 二合一，可在 32/64 位 Windows 上运行 |
| `gui.c` | 图形界面：Win32/GDI 自绘主题、Splash、RichEdit 日志视图、接收线程、发送栏 |
| `serialprobe.c` | 串口枚举核心（SetupAPI + 注册表兜底）+ 命令行模式 |
| `serialprobe.h` | 共享数据结构与函数声明 |
| `serialprobe.rc` | 资源脚本：应用图标（ID 1）+ 版本信息（2.1.0.0） |
| `serialprobe.ico` | 图标（16/32/48/256 四个尺寸，PNG 压缩条目，共 10,242 字节） |
| `serialprobe.manifest` | 清单：Common Controls v6、DPI 感知、Win10/11 兼容、`processorArchitecture="*"` |
| `build.bat` | 一键构建（MSVC Build Tools，静态 CRT；默认 x86，`build.bat x64` 可出 x64 版） |
| `README.zh-CN.md` | 本中文说明（详细）；英文简介见 `README.md` |

## 一行安装（Windows 10/11）

不想手动下载的话，直接一行命令装到 `%LOCALAPPDATA%\Microsoft\WindowsApps`（该目录默认已在用户 PATH 中，无管理员权限）：

PowerShell：

```powershell
irm https://github.com/BLO523/serialprobe/releases/latest/download/serialprobe.exe -OutFile "$env:LOCALAPPDATA\Microsoft\WindowsApps\serialprobe.exe"; Unblock-File "$env:LOCALAPPDATA\Microsoft\WindowsApps\serialprobe.exe"
```

cmd（Win10 1803+ / Win11 自带 `curl.exe`）：

```bat
curl -L -o "%LOCALAPPDATA%\Microsoft\WindowsApps\serialprobe.exe" https://github.com/BLO523/serialprobe/releases/latest/download/serialprobe.exe
```

之后新开终端即可 `serialprobe -l` / `serialprobe -j`；重跑同一行即升级，删掉该 exe 即卸载。PowerShell 版已顺带 `Unblock-File` 清除"来自 Internet"标记；cmd 版若首次运行弹 SmartScreen，可在 PowerShell 里执行一次 `Unblock-File "$env:LOCALAPPDATA\Microsoft\WindowsApps\serialprobe.exe"`（或右键 exe → 属性 → 解除锁定）。很老的 PowerShell 上 `irm` 若报 SSL/TLS 错误，改用 cmd 那一行即可。


## 图形界面（全英文）

双击 `serialprobe.exe`（或运行 `serialprobe.exe -g`）即可打开 **SerialProbe — Serial Monitor**，默认窗口 1220×800，可自由缩放（最小 900×560）。

功能一览：

- **启动 Splash**：居中无边框卡片，Logo + 标题 + 进度条，淡入 → 停留 → 淡出（约 1.3 秒）；点击或按键可立即跳过进入主窗口。
- **Port 下拉框**：列出当前在位串口（`COM10 · USB Serial Device (COM10) · 2E8A:0009`，含 VID:PID）；展开下拉框、点击 Refresh 或按 F5 都会自动重新扫描。
- **Baud 下拉/输入框**：预置 300 ~ 2000000 共 17 档常用波特率，也可手动输入 50–12000000 之间任意整数。
- **Open Port / Close Port**：主按钮（青色 / 红色）。打开后以 8N1、DTR+RTS 使能配置端口，后台线程每 100ms 超时轮询 `ReadFile` 实时读取；连接期间 Port/Baud/Refresh 自动禁用。
- **实时日志区**（RichEdit，Consolas 等宽字体，自动换行、自动滚动）：
  - `Timestamps`：每行行首插入灰色 `[HH:MM:SS.mmm]` 时间戳；
  - `HEX`：按 16 字节/行显示十六进制（青色），可叠加时间戳；
  - 文本模式优先按 UTF-8 解码（跨包多字节字符自动拼接），非法序列自动回退系统 ANSI 代码页（如 GBK 中文）；
  - `Clear` 清空日志与 RX 计数；`Save Log` 弹保存对话框导出 UTF-8(BOM) 文本（含 TX 回显行）；
  - 日志超过约 100 万字符时自动裁掉最早部分，长时间运行内存不无限增长；
  - 右键菜单：Copy（Ctrl+C）/ Select All（Ctrl+A）/ Clear。
- **发送栏**（日志区下方、状态栏上方）：
  - 输入框（占位提示 `Type a message and press Enter to send`，聚焦时青色描边；最多 1024 字符）；
  - **格式下拉框 `Text` / `HEX`**：Text 按 UTF-8 编码发送；HEX 解析十六进制字节（支持 `AA 01 FF`、`AABB`、`AA,01`、`0xAA 0x01` 等写法，非法字符、奇数个十六进制位会以红色状态提示并拒绝发送）；
  - `CRLF` 复选框（默认勾选）：Text 模式发送时自动追加 `\r\n`；切到 HEX 时自动禁用；
  - `Send` 主按钮（青色）或直接在输入框按 **Enter** 发送；发送后输入框文本保持全选，可直接重新输入或再次 Enter 重发；
  - 发送成功后在日志中追加蓝色 `[TX] ...` 回显行（插入前会自动结束接收流当前未完成的行，HEX 显示模式下 TX 行按字节以空格分隔）；同时底部 `TX: N bytes` 计数累加，失败时红色状态提示；
  - 未连接时 `Send` 按钮禁用（灰色），断开自动恢复禁用；输入框与格式选择在未连接时仍可预先填写。
- **状态显示**：右上角状态胶囊（Disconnected / Connected · COM10 · 115200）；底部状态栏显示就绪/连接/错误信息与 `RX: N bytes · TX: M bytes` 实时计数；设备拔出时检测到读取错误，自动关闭并提示 `Device disconnected: ...`。
- **外观细节**：浅色卡片布局 + 青色强调色（teal），Win11 下标题栏配色与窗口圆角自动与内容协调，系统 DPI 感知（`SetProcessDPIAware` + 清单 `dpiAware`），控件随缩放自适应；exe 内嵌 16/32/48/256 四尺寸图标（任务栏/标题栏/资源管理器均清晰）。

### 界面文字示例

初始状态（Disconnected）：标题 `SerialProbe Serial Monitor`，工具栏 `Port [COM1 · Communications Port (COM1)] Baud [115200] [Open Port] [Refresh]`，第二行 `[x] Auto-scroll  [ ] Timestamps  [ ] HEX` 与右侧 `[Clear] [Save Log]`，下方空白日志区显示占位提示：

```
  No port open

  Select a port and baud rate, then click "Open Port" to see live data here.
  Enable Timestamps or HEX display, and clear or save the log at any time.
  Type in the send box below and press Enter to send data (Text or HEX).
```

连接后：胶囊变为绿色 `Connected · COM1 · 115200`，按钮变为红色 `Close Port`，日志实时滚动。发送示例（蓝色 `[TX]` 行与 RX 数据交错，底部计数）：

```
[0002] UART RX OK  baud=115200  payload=14 bytes
[TX] hello test
[0003] UART RX OK  baud=115200  payload=21 bytes
[TX] AA 01 FF 0D 0A
[00:14:24.468] [TX] AT+GMR
```

HEX 接收模式示例（16 字节/行，行首灰色时间戳）：

```
[22:07:08.229] 5B 30 30 38 5D 20 55 41 52 54 20 52 58 20 4F
[22:07:08.231] 4B 20 20 62 61 75 64 3D 31 31 35 32 30 30 20 20
```

## 命令行模式

带任意选项即进入 CLI（适合脚本 / 自动化）。在 cmd 或 PowerShell 中建议配合管道或重定向（例如 `serialprobe.exe -j > ports.json`），因为本程序是 GUI 子系统，直接调用时 shell 不会等待它结束。

| 选项 | 说明 |
| --- | --- |
| `-g, --gui` | 打开图形界面（Serial Monitor） |
| `-l, --list` | 以表格列出串口设备（英文表头） |
| `-j, --json` | JSON 输出（字段：`port`、`description`、`device_description`、`manufacturer`、`vid`、`pid`、`serial`、`instance_id`、`service`、`location`、`source`、`state`） |
| `-t, --test` | 尝试独占打开端口，检测 `free` / `in_use` / `error`（注意：可能复位部分 Arduino 等设备） |
| `-w, --watch` | 持续监视插拔，每 500ms 刷新，输出 `+ added` / `- removed` / `~ changed`（Ctrl+C 退出） |
| `-h, --help` | 帮助 |
| `-V, --version` | 版本号 |

退出码：`0` 发现串口，`1` 未发现串口，`2` 参数错误。

示例输出（`serialprobe.exe -t`）：

```
Port  VID:PID  Manufacturer           Description                 Driver  Serial  State
----  -------  ---------------------  --------------------------  ------  ------  -----
COM1  -        (Standard port types)  Communications Port (COM1)  Serial  -       Free

1 serial port(s) found (free 1, in use 0, error 0).
```

## 语言选型：为什么是 C

需求是"最轻量 + 单 exe"。本机实测（同一 MSVC 2022 环境）：

| 方案 | Hello-world exe | 本工具完整 exe | 运行时依赖 | 结论 |
| --- | --- | --- | --- | --- |
| **C（MSVC `/MT /O1 /Os /GL /LTCG`）** | 108,032 B | **147,968 B**（含 GUI、Splash、发送栏、图标、版本信息） | 仅 Windows 系统 DLL：`SETUPAPI`/`ADVAPI32`/`COMCTL32`/`COMDLG32`/`dwmapi`/`GDI32`/`USER32`/`KERNEL32`（`Msftedit.dll` 按需动态加载） | ✅ 选用：零运行库、体积极小、启动快、无框架 |
| Rust（`rustc -O -C strip=symbols`） | 115,200 B | — | 额外依赖 `VCRUNTIME140.dll` + UCRT 系列 DLL | 体积接近，但依赖更多 |
| C#（.NET Framework `csc.exe`） | 3,584 B | — | 依赖系统 .NET Framework 4.x 运行时；自绘界面需 WinForms/WPF | 文件最小但不是原生零依赖 |
| Go | 未安装 | — | 静态链接，典型 1.5–2 MB | 体积明显更大 |
| Python + PyInstaller | 未安装 | — | 典型 8–12 MB | 体积和启动时间都最差 |

GUI 用纯 Win32/GDI 实现（自绘按钮类 `ProbeButton`、双缓冲卡片绘制、RichEdit 日志视图），没有引入任何 UI 框架或第三方库。

## 体积压缩实测对比（前提：单个 exe、零外部依赖）

2.0 版为 234,496 字节（x64）。2.1 在加入发送功能（约 +6 KB）后，通过下列手段把最终单文件压到 **147,968 字节（−38.4%）**。全部为本机实测（MSVC 2022 14.44，Windows SDK 10.0.26100）：

| 手段 | 单 exe 体积 | 增减 | 是否采用 |
| --- | ---: | ---: | --- |
| 2.1.0 初始（x64，9 尺寸图标，含 stdio 格式化） | 240,128 B | — | 基线 |
| 编译器/链接器再收紧：`/Gy /Gw` | 240,128 B | 0 | 否（`/GL /LTCG /OPT:REF /OPT:ICF` 已含等价优化） |
| 合并段 `/MERGE:.rdata=.text /.pdata=.text` | 239,616 B | −512 B | 否（x86 下为 0，收益可忽略） |
| **去掉 CRT stdio 格式化依赖**：`printf`/`snprintf`/`swprintf` 等全部替换为 user32 的 `wvsprintfA` / `wsprintfW`（零代码体积），CLI 输出改为直接 `WriteFile`，删除 `freopen_s` | **183,296 B**（x64） | **−56,832 B** | ✅ 是 |
| **x86（32 位）目标**（同一源码，`vcvars32` 构建） | **155,648 B**（含 9 图标） | **−27,648 B** | ✅ 是（`build.bat x64` 可切回 64 位） |
| **图标 9 尺寸 → 4 尺寸**（保留 16/32/48/256，去掉 20/24/40/64/128） | **147,968 B** | **−7,680 B** | ✅ 是 |
| 删除全部资源（`.res`，即去图标与版本信息） | 219,648 B（当时的 x64 基线） | −20,480 B | 否（不接受失去图标/版本） |
| 参考：无 CRT 的最小 Win32 exe（自己写入口、`/NODEFAULTLIB`，仅 MessageBox） | 2,560 B | — | 未采用 |
| 参考：`/MT` 静态 CRT 的最小 GUI exe（仅 MessageBox） | 99,840 B | — | — |
| 参考：`/MT` + 仅一个 `swprintf` + 一个 `snprintf` | 140,800 B | +40,960 B | 说明 CRT 格式化代码本身的体积 |
| 参考：完全自写入口 + 自己实现字符串/内存/格式化（无 CRT） | 估计约 80–100 KB | — | 未采用：需重写大量 CRT 函数、失去 `/GS` 与 ASan 保护，维护风险高 |
| 参考：UPX（`--lzma --best` 等压缩壳） | 未能实测（本机无 UPX 且无外网下载）；按 UPX 典型 35%–55% 压缩率估计约 80–110 KB | — | 未采用/待定：仍是单 exe，但压缩壳易触发杀毒误报、启动需内存解压，且需要额外安装 UPX |

结论（在"单 exe、零依赖、可离线构建"前提下实测最优）：**x86 + 去 stdio 格式化 + 4 尺寸图标 = 147,968 字节**。
注：`/GS-`、`/NODEFAULTLIB` 自写入口等更激进的手段未使用——前者削弱栈保护（本次重构中 `/GS` 就真实拦住了一次 `wvsprintfA` 帮助文本超 1024 字符的溢出），后者维护成本与风险不划算。若日后安装 UPX，可在 `serialprobe.exe` 上再叠一层 `upx --best --lzma` 试试压缩率，但建议保留未压缩版作为发布主文件。

## 实现要点

- **枚举**：`SetupDiGetClassDevs(GUID_DEVCLASS_PORTS, DIGCF_PRESENT)` 读取友好名、描述、厂商、驱动服务、硬件 ID、实例 ID、位置；`HKLM\HARDWARE\DEVICEMAP\SERIALCOMM` 兜底补全；按 COM 号排序。VID/PID 从实例 ID / 硬件 ID 提取（兼容 `VID_1A86&PID_7523` 与 `VID_0403+PID_6001`）。
- **读取线程**：`COMMTIMEOUTS` 设 `ReadIntervalTimeout = MAXDWORD`、`ReadTotalTimeoutConstant = 100`：有数据立即返回、无数据最多等 100ms；读到数据追加到临界区保护缓冲区并 `PostMessage(WM_APP_RX)` 通知 UI 线程合并渲染；连续 5 次读取失败判定设备断开并 `PostMessage(WM_APP_LOST)`。写超时 `WriteTotalTimeoutConstant = 1000`。
- **发送**：UI 线程同步 `WriteFile`（≤4096 字节，串口写超时 1 秒）；HEX 解析器允许空格/逗号/分号分隔与 `0x` 前缀；Text 模式用 `WideCharToMultiByte(CP_UTF8)` 编码后可选追加 CRLF；TX 回显先行结束未完成的 RX 行并重置 HEX 列计数。
- **无 stdio**：GUI 与 CLI 的所有格式化都走 `wsprintfW/A`、`wvsprintfA`（user32，已在依赖中）；64 位计数（RX/TX bytes）自己转十进制（`wsprintf` 不支持 `%lld`）；CLI 输出 `WriteFile` 到标准句柄并把 `\n` 展开为 `\r\n`；`wvsprintfA` 输出上限 1024 字符，帮助文本分三段输出。
- **界面线程**：消息循环里 `IsDialogMessage` 支持 Tab 导航；F5 刷新、日志区 Ctrl+A 全选、发送框 Enter 发送；自绘按钮支持鼠标、键盘（Space/Enter）与 `BM_CLICK`。
- **高 DPI**：`sc()` 统一按系统 DPI 缩放像素坐标；RichEdit 字号用 twips（10.5pt）分辨率无关。
- **自测开关**：编译时定义 `/DPROBE_DEMO` 会生成演示版（不打开真实串口，模拟持续输出 ASCII / UTF-8 中文 / GBK 中文数据；发送只回显计数、不写端口），用于界面自动化与数据渲染验证；正式构建不包含该分支。

## 重新构建

需要 Visual Studio Build Tools（含 MSVC x86/x64 工具链与 Windows SDK 的 `rc.exe`）。在项目目录执行：

```powershell
.\build.bat        # 默认 x86（体积最小）
.\build.bat x64    # 可选：原生 64 位构建（加 4 尺寸图标约 175 KB）
```

等价命令（x86；x64 只需换成 `vcvars64.bat`）：

```
call "%VSROOT%\VC\Auxiliary\Build\vcvars32.bat"
rc /nologo /fo serialprobe.res serialprobe.rc
cl /nologo /utf-8 /O1 /Os /MT /GL /W4 /DUNICODE /D_UNICODE serialprobe.c gui.c serialprobe.res /Fe:serialprobe.exe ^
  /link /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /LTCG /OPT:REF /OPT:ICF ^
  /MANIFEST:EMBED /MANIFESTINPUT:serialprobe.manifest /MANIFESTUAC:"level='asInvoker' uiAccess='false'" ^
  setupapi.lib advapi32.lib comctl32.lib comdlg32.lib dwmapi.lib gdi32.lib user32.lib
```

## 验证记录

- CLI（最终 32 位成品）：`-l` / `-j` / `-jt` / `-t` / `-h` / `-V` 全部通过；`-j`/`-jt` 经 Python `json.load` 校验；`-z` / `--bogus` / `-lz` 退出码为 2 且错误与帮助输出完整（`cmd` 与子进程两种方式都验证）。
- GUI 发送功能（`/DPROBE_DEMO` 演示构建 + 自动化脚本）：Text 发送（含 CRLF）、HEX 发送（`AA 01 ff 0D 0A` → 规范化为大写显示）、非法 HEX（`ZZ 01`）与奇数位（`ABC`）被拒绝且不产生 TX 行、Enter 发送、UTF-8 中文发送、切到 HEX 时 CRLF 禁用、切回 Text 恢复、未连接时 Send 禁用且点击无效、连接后启用、断开后禁用；`PrintWindow` 截图核对布局、蓝色 `[TX]` 行与 `RX/TX` 计数。
- GUI（真实串口 COM1）：自动化脚本按控件 ID 触发 `Open Port` → `Close Port`、控件启用/禁用；发送按钮状态：初始禁用 → 连接后启用 → 断开后禁用。
- 重构回归：替换 stdio 后重新跑通全部 CLI 用例与两套 GUI 测试；期间 `/GS` 捕获到 `wvsprintfA` 帮助文本超过 1024 字符导致的栈溢出（0xC0000409），把帮助改为三段输出后消失。
- 内存安全：MSVC AddressSanitizer（`/fsanitize=address`）跑完整发送/接收交互流程（去 stdio 重构前后各一次：重构前 x64、重构后 x86），均零报告。
- 资源：`mt.exe` 提取清单确认 Common Controls v6 / `dpiAware` / `asInvoker` / `processorArchitecture="*"` / 版本 `2.1.0.0`；`ExtractAssociatedIcon` 确认 exe 内嵌图标可读；版本信息 `2.1.0.0`。
- 体积与依赖：147,968 字节（x86 PE，`14C`）；`dumpbin /dependents` 仅 8 个系统 DLL。

## 已知限制

- 成品为 32 位（x86）程序：可在 32 位与 64 位 Windows 10/11 上运行（64 位系统通过 WOW64）；如需要原生 64 位版本，运行 `build.bat x64`。
- 串口参数固定 8N1、DTR/RTS 使能、无流控；发送为同步 `WriteFile`（写超时 1 秒），单次最多 1024 字符 / 4096 字节。
- 发送功能在演示构建上完成了完整 UI 自动化验证（Text/HEX/CRLF/错误输入/Enter/计数/回显）；真实 COM1 上验证了端口打开与按钮状态，但本机没有回环设备，真实设备上的收发字节未做硬件回环核对。
- `-t` 会真实打开端口，可能触发依赖 DTR 的板卡复位（如 Arduino）；只想查看设备时不要加 `-t`。
- 文本模式按 UTF-8 优先、失败回退系统 ANSI（中文系统即 GBK）解码与发送（发送固定 UTF-8），不提供手动切换编码。
- 极少数既不在"端口"设备类、也不在 `SERIALCOMM` 注册表项中的自定义驱动端口无法枚举。
