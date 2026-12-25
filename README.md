<h1 align="center">Smart Remote</h1>

<p align="center">Windows 10 / 11 x64 远程协助工具 · C++20 · Qt 6 / QML · FFmpeg</p>

<p align="center">
  <a href="https://github.com/liyujie666/Smart_Remote/releases/download/v0.4.1/SmartRemote-Windows-x64.zip"><strong>下载 v0.4.1 Windows x64 便携版</strong></a> ·
  <a href="https://github.com/liyujie666/Smart_Remote/releases/latest">最新 Release</a> ·
  <a href="#快速开始">快速开始</a> ·
  <a href="#功能展示">功能展示</a> ·
  <a href="#技术架构">技术架构</a> ·
  <a href="#公网中继">自建中继</a>
</p>

Smart Remote 是一款用于远程排障和操作演示的 Windows 桌面应用，支持屏幕共享、键鼠控制、系统声音和双向文件传输。**两端使用同一个 `SmartRemote.exe`**。在首页左侧可以共享本机桌面，在右侧可以连接对方的电脑。

同一局域网内可以直连，跨网络时可通过[自建中继](#公网中继)连接。被控端逐次确认访问请求，可以只分享画面，也可以进一步授权键鼠操作和系统声音。

![Smart Remote 首页，左侧选择本机网卡并开启共享，右侧填写对方的地址和一次性连接码](docs/screenshots/home.png)

## Release 下载

首次使用只需下载**客户端便携包**。在两台电脑上分别完整解压 ZIP，保留 DLL 和子目录，以普通用户身份运行 `SmartRemote.exe`。程序不安装后台服务，也不设置开机自启。

| [v0.4.1 发布文件](https://github.com/liyujie666/Smart_Remote/releases/tag/v0.4.1) | 适用场景 |
| --- | --- |
| [SmartRemote-Windows-x64.zip](https://github.com/liyujie666/Smart_Remote/releases/download/v0.4.1/SmartRemote-Windows-x64.zip) | 两端通用的桌面客户端，同时包含 `SmartRemoteRelay.exe`。 |
| [SmartRemoteRelay-Windows-x64.zip](https://github.com/liyujie666/Smart_Remote/releases/download/v0.4.1/SmartRemoteRelay-Windows-x64.zip) | 供 Windows 服务器单独部署命令行中继。 |
| [SmartRemote-Source.zip](https://github.com/liyujie666/Smart_Remote/releases/download/v0.4.1/SmartRemote-Source.zip) | v0.4.1 发布时的源码快照，编译步骤见[构建与验证](#构建与验证)。 |

v0.4.1 沿用 v0.4.0 的 v2 协议。建议两端同时更新，以使用新版全屏菜单和被控端窗口改进。最新图文说明见[仓库首页](https://github.com/liyujie666/Smart_Remote#readme)。

## 快速开始

以下步骤适用于同一 IPv4 子网内的两台电脑。双方在首页选择「局域网」。跨网络连接时先完成[公网中继配置](#公网中继)，再按相同流程授权。

1. **被控端开启共享。** 在左侧选中当前使用的网卡地址，点击「开启共享」。将本机 IPv4 地址和一次性连接码通过可信渠道发给对方。
2. **控制端发起连接。** 在右侧填入地址和 24 位连接码，点击「发起连接」。连接码忽略空格、连字符和英文字母大小写，5 分钟内有效，验证成功后失效。
3. **被控端核对身份。** 选择「仅允许查看」「允许查看和控制」或「拒绝连接」。如需让对方听到本机声音，先勾选「同时共享系统声音」。30 秒未确认会自动拒绝，授权前不会发送画面和声音。
4. **控制端操作桌面。** 点击远程画面取得键盘焦点。获准控制后，可点击、拖动、双击、滚动和输入常用按键，也可以操作被控端的 Smart Remote 主窗口。
5. **任意一方结束会话。** 控制端点「断开」，被控端点「结束共享」。被控端也可以在快捷键注册成功后按 **Ctrl + Alt + F8** 立即断开。

> [!IMPORTANT]
> 授予控制权限后，对方可以用当前桌面用户的权限操作程序和文件。请先关闭敏感窗口，核实对方身份，避免公开包含连接码的截图或剪贴板内容。只需演示时，选择「仅允许查看」即可。

## 功能展示

### 连接、授权与传输

| 公网中继 | 连接授权 |
| :---: | :---: |
| [![中继模式，只有共享方需要填写接入密钥](docs/screenshots/relay.png)](docs/screenshots/relay.png) | [![被控端核对请求方地址，选择查看或控制权限，并单独授权声音](docs/screenshots/permission.png)](docs/screenshots/permission.png) |
| 双方填写同一中继地址，只有共享方需要接入密钥。 | 可单独授权系统声音，也可以只让对方看屏幕。 |

| 画面设置 | 双向文件传输 |
| :---: | :---: |
| [![画面设置中选择 2560 × 1440、144 fps、优先硬件编码和弱网自适应](docs/screenshots/settings.png)](docs/screenshots/settings.png) | [![文件传输窗口显示文件名、已发送大小、进度条和取消按钮](docs/screenshots/file-transfer.png)](docs/screenshots/file-transfer.png) |
| 连接前设置分辨率上限、目标帧率、码率和编解码方式。 | 接收方确认并选择目录后开始传输，双方都可以取消。 |

### 全屏控制

窗口模式保持桌面原比例。点击顶部工具栏的全屏按钮后，远程桌面铺满屏幕。两端屏幕比例不同时画面会拉伸，鼠标坐标也随画面映射。

![控制端全屏显示远端演示页，顶部悬浮菜单已展开，右下角显示分辨率、帧率、往返时间和码率](docs/screenshots/fullscreen.png)

- **顶部悬浮按钮**可以拖动。点击后可传输文件、静音已授权的声音、暂停或恢复控制、退出全屏、断开连接。点击菜单外或按 **Esc** 收起。
- **右下角状态框**显示分辨率、解码帧率、心跳往返时间（RTT）和视频码率。鼠标点击可穿透状态框。RTT 只反映消息往返耗时，操作到画面更新的总延迟还包含采集、编解码和显示时间。
- **被控端**在主窗口标题中显示共享状态，桌面上没有额外的悬浮栏。收到锁屏、挂起或 Windows 会话断开通知时，程序会结束共享。

*截图来自离屏运行的 v0.4.1 客户端，使用示例地址和本机回环会话。全屏画面是用项目内置插画制作的演示页，图中读数仅用于说明界面。*

### 画面、声音、设备与文件

| 功能 | 使用说明 |
| --- | --- |
| 画质与高刷新率 | 默认 1080p、60 fps、12 Mbps，优先硬件编解码并开启弱网自适应。只采集主屏，可设 720p、1080p、1440p（2560 × 1440）上限。按比例缩小，竖屏交换长短边，小屏不放大。 |
| 帧率与码率 | 目标帧率可选 15、30、60、90、120、144、165、180、240 fps，目标码率为 1–100 Mbps。共享方设定发送目标，双方各自选择本机编解码方式，设置在本次运行期间有效。实际帧率取决于硬件、画面变化和网络状况。 |
| 系统声音 | 每次授权默认关闭。共享默认播放设备的系统混音，包含其他应用提示音，不采集麦克风。控制端可静音，被控端可停止声音共享。重新开启需建立新会话。 |
| 我的设备 | 在首页添加、编辑、删除或选用常用设备。本机应用数据目录的 `devices.json` 最多保存 64 条别名、地址和连接方式。不会保存连接码或接入密钥，每次连接仍需重新授权。 |
| 文件传输 | 双方都能通过「文件」或「文件传输」发送普通文件，仅查看会话也支持。每次一个，单文件最大 2 GiB。接收方逐次确认文件名、大小和保存目录。文件面板打开期间暂停远程键鼠操作。 |
| 文件保存 | 数据按 16 KiB 分块，先写入目标目录的临时文件，SHA-256 校验通过后再改名。拒绝不安全的文件名和路径，不覆盖同名文件，不自动打开。60 秒未确认或 30 秒无进展会取消，正常取消与断线会清理临时文件。 |

## 技术架构

`SmartRemote.exe` 同时实现共享和控制两种角色。`Session` 管理连接状态与权限，`Bridge` 连接 Qt Quick 界面、媒体线程和 Windows 输入接口。双方共用一条 TLS/TCP 连接传输视频、音频、输入、帧确认和文件消息。跨网时，独立进程 `SmartRemoteRelay` 负责配对和转发。

```mermaid
sequenceDiagram
    participant H as 被控端
    participant R as 自建中继
    participant V as 控制端
    alt 局域网直连
        V->>H: 连接选定的 IPv4 地址和 TCP 45873
    else 公网中继
        H->>R: 注册房间（TCP 45874）
        V->>R: 加入同一房间
        Note over H,V: 配对成功后，中继双向转发字节流
    end
    Note over H,V: 两个客户端使用一次性连接码完成 TLS 1.2 PSK 握手
    H->>H: 本机用户确认权限
    H-->>V: 返回授权结果
    opt 会话获准
        H->>V: 主屏视频和已授权的系统声音
        V-->>H: 视频解码完成后按序确认
        V->>H: 键鼠事件（仅限允许控制时）
        Note over H,V: 任一方可发送文件，接收方逐次确认
    end
```

图中握手之后的箭头表示客户端之间的逻辑消息。选择中继时，流量仍经过中继服务器，TLS 在两个客户端之间建立。

| 模块与源码 | 实现方式 |
| --- | --- |
| [界面](qml/Main.qml) · [会话](src/session.cpp) · [协议](src/protocol.cpp) | QML 展示共享、等待授权和远程桌面等状态。`Session` 按角色、状态和授权范围校验消息，`Bridge` 将编解码工作交给媒体线程。 |
| [直连](src/lan.cpp) · [中继协议](src/relayprotocol.cpp) · [中继服务](src/relayserver.cpp) | 局域网检查所选网卡与对端子网。公网模式下两端分别向服务器建立出站连接，配对后沿用相同的 TLS 会话协议。 |
| [采集](src/capture.cpp) · [视频](src/video.cpp) · [显示](src/desktopview.cpp) | 优先使用 DXGI 采集，必要时回退到 GDI。FFmpeg 经 Media Foundation 尝试 H.264 硬件编码，无法及时输出时尝试软件编码，最后回退 JPEG。控制端优先用 D3D11VA 解码，Qt Quick 场景图显示最新画面。 |
| [系统声音](src/audio.cpp) | 音频线程通过 WASAPI 回环采集，以 48 kHz 双声道、每包 10 ms 的独立 IMA ADPCM 数据传输。连续非静音时有效负载约 388 kbps。 |
| [桌面交互](src/bridge.cpp) · [键鼠输入](src/nativeinput.cpp) | 控制端按画面区域归一化鼠标坐标，被控端检查控制权限后通过 Windows `SendInput` 执行输入。断开时释放仍处于按下状态的按键和鼠标按钮。 |
| [传输调度](src/streamcontrol.cpp) · [文件](src/filetransfer.cpp) · [设备](src/devices.cpp) | 调度器根据帧确认和排队量限制新采集。文件传输单独跟踪分块与校验进度，设备地址簿只保存在本机。 |

### 延迟与弱网策略

- **采集前检查队列。** 高精度定时器按绝对时间调度，不支持时使用 Qt 精确定时器。一次只安排一个抓屏任务。达到队列上限就暂停新采集，避免丢弃已经编码的 H.264 参考帧。
- **解码后确认。** 根据基础确认时间把在途窗口限制在 2–12 帧，同时限制未确认字节和套接字排队量。单帧上限为 4 MiB。心跳或在途画面确认停滞约 10 秒后结束连接。
- **拥堵时降档。** 默认每秒检查慢确认比例、最早未确认帧的等待时间和写队列，逐档降低码率、帧率与分辨率。连续 5 个有确认且畅通的采样周期后恢复一档。JPEG 根据实际帧大小调节发送间隔，音频积压时淘汰旧包，文件传输在拥堵时降速。
- **区分目标与实测。** 控制端的 fps 统计已解码帧，被控端的 fps 统计已收到确认的帧。Mbps 只统计视频负载，不含文件、控制消息和协议开销。DXGI 在桌面静止时可能显示 0 fps。TCP 丢包重传仍会带来等待。

## 公网中继

项目未提供公共中继。请准备一台双方可访问的服务器，允许中继端口入站（默认 TCP 45874），并提前确认带宽与流量费用。两台桌面电脑仅需向中继发起出站连接。

### 在 Windows 服务器上启动

解压[独立中继包](https://github.com/liyujie666/Smart_Remote/releases/download/v0.4.1/SmartRemoteRelay-Windows-x64.zip)，进入 `SmartRemoteRelay` 目录，或直接进入完整客户端目录。在可信的 PowerShell 终端中运行以下命令。第二行会显示本次启动用的接入密钥，请仅通过可信渠道交给共享方。

```powershell
$env:SMART_REMOTE_RELAY_KEY = .\SmartRemoteRelay.exe --generate-key
Write-Output $env:SMART_REMOTE_RELAY_KEY
.\SmartRemoteRelay.exe --bind 0.0.0.0 --port 45874
```

默认只监听 `127.0.0.1`。`--bind 0.0.0.0` 会监听所有 IPv4 网卡，可按实际部署改为指定网卡。需要固定密钥时，由服务管理器提供 `SMART_REMOTE_RELAY_KEY` 环境变量，值为随机的 64 位十六进制字符串。切勿把接入密钥写进公开脚本。停止中继会断开通过此进程的所有会话。

### 使用中继连接

- **被控端**选「公网中继」，在左侧输入服务器的 IPv4 或域名和端口，例如 `relay.example.com:45874`，粘贴管理员提供的接入密钥，点「开启共享」。注册成功后把**中继地址和一次性连接码**发给对方。
- **控制端**选「公网中继」，在右侧填写中继地址和一次性连接码。控制端不需要接入密钥。中继地址可省略默认端口。
- 授权页显示中继服务器地址，无法据此判断请求人身份。请用双方已知的其他渠道确认。验证失败、过期、拒绝或断开后可重新开启共享。

### 中继能看到哪些信息

中继使用随机挑战和 HMAC-SHA256 验证共享方的接入密钥，通过一次性连接码派生的房间标识配对。路由握手在 TLS 之前进行，中继可见端点 IP、房间标识、流量和时序。配对后由两个客户端直接进行 TLS 1.2 PSK 握手，沿用 `ECDHE-PSK-CHACHA20-POLY1305`。中继不持有连接码，也不解密桌面、声音、键鼠或文件消息。

中继设置 128 个连接的总上限、同一地址 8 个待注册连接的上限、超时和双向缓冲区上限。生产部署仍需自行管理服务器的访问控制、流量限制和可用性。

### 单独编译中继

中继代码仅依赖 Qt Core 和 Network。可以在安装 Qt 6.6+、CMake 3.24+ 及 C++20 工具链的主机上单独构建，Windows 已验证，其他操作系统未实测。

```sh
cmake -S . -B build-relay -DRELAY_ONLY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-relay --parallel
```

## 排查问题

| 现象 | 建议 |
| --- | --- |
| 找不到本机地址 | 局域网支持同一私有 IPv4 子网或链路本地地址。检查网卡、Wi-Fi 及虚拟网卡并刷新。跨网段使用中继。 |
| 局域网连接失败 | 检查无线客户端隔离和专用网络防火墙。程序仅在所选地址监听 TCP 45873，一次接受一个连接，不会修改防火墙或自动重连。握手超时约 8 秒。累计 5 次验证失败后需重新邀请。 |
| 中继注册或加入失败 | 核对端口、服务器进程、DNS 的 IPv4 记录、接入密钥与本次连接码。两端使用相同版本。 |
| 画面卡顿 | 查看实际后端、码率和帧率。建议先验证 1080p60，再尝试 1440p60 或更高帧率。JPEG 回退通常更耗带宽。弱网上先试 720p30，暂停文件传输。 |
| 没有声音 | 检查授权勾选、控制端静音和系统默认播放设备。更换播放设备后重建会话。音频初始化失败时画面仍可用。 |
| 无法控制 | 检查仅查看、暂停、全屏菜单、文件对话框、键盘焦点及目标程序权限。关闭本地文件面板后可以恢复控制。UAC 安全桌面、登录界面及系统保留快捷键不支持。 |
| 程序打不开 | 完整解压，检查 Qt、OpenSSL 3 x64、FFmpeg DLL、`tls/qopensslbackend.dll` 和 `platforms/qwindows.dll`。 |

## 构建与验证

客户端使用 Qt 6.9.1 MinGW x64、Qt Quick Controls Basic、Qt Quick Dialogs、Network、Test、MinGW 13.1、CMake 3.24+、Ninja、FFmpeg 7.1 的开发文件及 OpenSSL 3 x64。默认路径见 [`build.ps1`](build.ps1)，可传入 `-QtRoot`、`-Tools`、`-FfmpegRoot`、`-OpenSslBin`、`-VcRuntimeBin`。`FfmpegRoot` 下需要 `include` 和 `lib`。便携包使用 Qt 套件 `bin` 目录内的 FFmpeg 运行库。

在项目根目录打开 PowerShell，根据需要选择一条命令。

```powershell
# 构建并运行测试
.\build.ps1

# 构建、测试并生成发布包
.\build.ps1 -Package
```

两种方式均构建 Release 并通过 CTest 运行 [6 组自动化测试](tests/)。加 `-Package` 后，脚本会在精简的 PATH 下自检，并在 `dist` 生成客户端、中继和源码三个 ZIP。

### 客户端自检

完整解压客户端后，在 `SmartRemote.exe` 所在目录运行以下命令。自检涵盖 QML、TLS、JPEG、SVG、H.264 软件解码和音频包，不会监听端口或采集真实媒体。

```powershell
.\SmartRemote.exe --self-test | Out-Null
$LASTEXITCODE
```

返回 0 表示通过。1 或 2 为 QML 加载或显示控件异常，3 为 TLS，4 为 JPEG，5 为 SVG，6 为 H.264，7 为音频包。

### 可选的合成负载测试

```powershell
$env:SR_STREAM_BENCHMARK = '1'
$env:SR_VIDEO_BENCHMARK = '1'
.\build.ps1
Select-String -Path .\build\Testing\Temporary\LastTest.log -Pattern 'received fps|mean/p95'
Remove-Item Env:SR_STREAM_BENCHMARK, Env:SR_VIDEO_BENCHMARK
```

`ui_tests::syntheticThroughput` 用合成运动色块、两个媒体线程、真实编解码和本机 TLS 回环。每档预热 1 秒，随后统计 10 秒的收帧率及帧间隔。`video_tests::motionAndTiming` 单独统计编解码调用耗时。二者都不读取真实桌面，不评价真实公网或显示器端到端延迟。

### 双机验收清单

1. 分别用局域网和两个不同网络下的自建中继测试。验证错误连接码、过期码、拒绝、仅查看、允许控制、紧急断开、断线后的按键释放。
2. 在持续变化的桌面上各运行 1080p60、1440p60 和高刷档，观察至少一分钟的后端、帧率、码率与 RTT。检查画面四角、黑边和焦点。真实操作延迟需单独计时。
3. 播放已知测试音，确认默认关闭、授权后双声道、静音恢复和共享方停止。双向传输普通文件，测试拒绝、重名、中途取消、断线和内容一致。
4. 在受控弱网下逐步降低带宽、增加时延和丢包，观察降档及恢复，检查文件并发和声音连续性。

第三方依赖与分发说明见 [THIRD_PARTY.md](THIRD_PARTY.md)。相关接口见 [Qt TLS 套接字](https://doc.qt.io/qt-6/qsslsocket.html)、[Qt PSK](https://doc.qt.io/qt-6/qsslpresharedkeyauthenticator.html)、[Qt HMAC](https://doc.qt.io/qt-6/qmessageauthenticationcode.html)、[WASAPI 回环采集](https://learn.microsoft.com/en-us/windows/win32/coreaudio/loopback-recording) 和 [WASAPI 初始化](https://learn.microsoft.com/en-us/windows/win32/api/audioclient/nf-audioclient-iaudioclient-initialize)。
