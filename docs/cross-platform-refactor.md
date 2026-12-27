# Smart Remote 跨平台架构重构方案

评审稿 v1.0 · 2026-12-26 · 适用范围为 Windows、Android、macOS、iOS 和原生鸿蒙

**首个里程碑是 Android 真机控制现有 Windows 电脑。** 两端在同一局域网，手机输入地址和连接码，电脑分别验证拒绝、仅查看和允许控制。手机能连续显示桌面、点击四角、拖动、滚动并安全断开。这个里程碑不依赖账号服务器升级。

**实现进度**　[M0 兼容基线](refactor-baseline.md)与 [M1 独立内核](m1-core.md)已完成。[M2 局域网](m2-android-lan.md)、[M3 账号与中继](m3-android-account.md)、[M4 完整选路与声音](m4-android-p2p.md)已接入。详见 [M4 模拟器复验](m4-recheck.md)。真机、真实公网与实体输入仍待验收。[M5 Windows 切换](m5-windows.md)已将两个角色接入共享 SDK，保留 Qt 网络及 Windows 系统适配。M6 尚未开展。第 2 节记录拆分前的状态。

## 合并后的代码边界

Windows v0.12.5 已包含共享角色和锁屏恢复。此次合并补齐 Android 0.3.5-m5、原生主控传输、Hub 反馈和跨版本测试。[根构建入口](../CMakeLists.txt)用 `SR_PRODUCT` 选择目标，各目标使用独立构建目录。

| 目标 | 当前实现 | 验证入口 |
| --- | --- | --- |
| `core` | `sr_wire`、`sr_session`、`sr_viewer_role` 和 `sr_host` 只依赖 C++20 | [独立内核回归](../tests/core) |
| `desktop`（默认） | [Windows Session](../src/session.cpp) 接入主控与被控角色，保留 Qt 网络、QML、系统输入和媒体线程 | [桌面构建](../build.ps1)、[双向互通与回退](m5-rollback.md) |
| `viewer` | [原生主控](../sdk/viewer/lan_viewer.cpp) 复用主控角色，链接 [sr_lan](../transport/lan) 和 OpenSSL。Android 经 [JNI](../bindings/android) 调用，无被控目标 | [直连](../tests/viewer/README.md)、[账号回环](../tests/m3/README.md)、[Android 单测](../apps/android/app/src/test) |
| `hub` | 兼容 `RELAY_ONLY=ON`，独立构建账号服务和中继。SQLite 反馈功能通过登录响应声明 | [迁移测试](../tests/hub_migration.py)、[反馈说明](cloud.md#查看-android-意见反馈) |

**目前仍由两端分别处理账号和选路。** Windows 使用 [CallRoute](../src/callroute.cpp)，Android 使用 [HubRoute](../apps/android/app/src/main/java/com/smartremote/lan/HubRoute.kt)。修改直连、打洞或中继回退规则时，需同时核对两端。第 3 节的 `sdk/account/`、`sdk/route/` 和后续平台目录属于规划。

## 01 架构决策与产品边界

保留一个仓库。用 C++20 共享协议、会话和选路，按主控与被控分别编译。Windows 和 macOS 共用桌面交互，移动端各自实现原生界面及媒体输出。Hub 继续独立构建和发布。

| 产品 | 计划角色 | 界面与接入方式 | 最先验证的能力 |
| --- | --- | --- | --- |
| Windows | 主控、被控 | Qt Quick / QML，保留原有 QObject 接口 | 本机鼠标优先、授权与更新 |
| Android | 主控 | Kotlin + Compose、JNI | H.264 首帧、旋转与按键释放 |
| macOS | 主控优先 | 复用桌面 QML，Objective-C++ 适配系统 | 先解码，再做被控采集与输入 |
| iOS | 主控 | SwiftUI、原生视频视图与 C 接口 | 复用苹果媒体适配，验证生命周期 |
| 原生鸿蒙 | 主控 | ArkTS / ArkUI、Node-API | 原生库加载、解码送显与窗口重建 |

### 为什么选择这个边界

- **共享协议和授权规则。** 新增能力时，五端使用相同的报文校验、状态迁移和权限测试。各端只负责把交互翻译成命令，并显示返回的状态。
- **保留桌面投入。** Qt 6.9 的官方支持清单涵盖 Windows、macOS、Android 和 iOS，未列出原生鸿蒙。让 SDK 能脱离 Qt 构建，避免鸿蒙接入依赖整套 Qt 运行时。移动端需维护三套页面，坐标转换和交互验收用例可以共享。[Qt 支持平台](https://doc.qt.io/archives/qt-6.9/supported-platforms.html) · [鸿蒙 NDK](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/ndk-development-overview/)
- **限制首版工作量。** 先验证一个主控、一台被控、一条连接。手机被控、远程安装、修改电脑系统分辨率、新传输协议和服务端拆分都留在首版范围外。

**阅读路径**　[重构前的 Windows 基线](refactor-baseline.md) ·　[源码边界](#02-现有源码从哪里拆) · [目标依赖](#03-目标模块与依赖方向) · [SDK](#04-sdk-接口与会话生命周期) · [协议](#05-桌面协议与兼容策略) · [安卓](#06-android-真机链路) · [账号](#07-账号选路与被控授权) · [构建](#08-构建与发布隔离) · [迁移](#09-分阶段迁移计划) · [验收](#10-验证标准与回退)

## 02 现有源码从哪里拆

**重构基线为 Windows v0.11.0（`e7aba34`），旧版互通对照为 v0.10.1（`deeeb2e`）。** 两者在同账号首次授权和撤销后的行为上有差异。分别保留两版程序、配置样例与预期结果。

### v0.11.0 的依赖和拆分位置

| 源码入口 | 基线版本耦合的职责 | 第一次改动与保护条件 |
| --- | --- | --- |
| [CMakeLists.txt](../CMakeLists.txt) | 全局查找 Qt Sql、创建 Hub，并限制客户端平台 | 先分离构建目标。只编协议和会话时不查找 Qt、FFmpeg 或 Windows 库 |
| [protocol](../src/protocol.cpp) 与 [流控](../sdk/session/include/sr/stream_control.h) | 报文校验引用音频设备头，流控经视频设置引入 QImage | 独立定义线上的长度常量、尺寸与视频设置。以旧实现产出的报文和时钟轨迹验证 |
| [Session](../src/session.h) 与 [Bridge](../src/bridge.cpp) | 会话、UI、更新、媒体线程与 Win32 事件相互引用 | 保留 QML 属性和枚举。先抽主控收包与权限判断，Windows 被控端继续走旧链路 |
| [Account](../src/account.cpp) 与 [Profiles](../src/profiles.cpp) | 登录、呼叫、授权、DPAPI 存取和壁纸管理混在一起 | 分离账号状态、被控授权和凭据存储。保持设备身份、票据、信任与撤销记录 |
| [CallRoute](../src/callroute.cpp) 与 [Punch](../src/punch.cpp) | 选路流程依赖 QSslSocket，可靠 UDP 经本机 TCP 回环交给 Qt TLS | 分离路由决策与网络执行。旧 Qt 路径先保留，按序重组、超时和重传行为受测试保护 |
| [video](../src/video.cpp) 与 [audio](../src/audio.cpp) | H.264、JPEG、音频包逻辑与 FFmpeg、Windows 媒体接口交织 | 共享压缩包约定与 IMA ADPCM 算法。平台负责采集、编解码器实例和播放 |
| [DesktopView](../src/desktopview.cpp) 与 [NativeInput](../src/nativeinput.cpp) | 坐标换算、Qt 事件和 Windows 虚拟键绑定 | 共用坐标转换。系统按键翻译和输入执行留在适配层，保留本机操作优先 |
| [FileTransfer](../src/filetransfer.cpp) 与 [PeerUpdate](../src/peerupdate.cpp) | 文件检查假定盘符，更新依赖 Windows 安装与重连 | 分离事务和文件访问。Android 通过[文件选择器 URI](https://developer.android.com/training/data-storage/shared/documents-files)读写。更新仅在支持的桌面端启用 |

### 迁移期间的约束

同一条规则在每端仅由一个模块负责。迁移前用旧实现生成固定样例，迁移后让旧接口转调新实现。若需要对比两版，只在测试中回放数据，禁止两套逻辑同时向真实连接发送确认、写凭据或执行输入。

**本地复核。** 本地 `account_tests` 的 6 个用例通过，覆盖同账号三条线路、偏好与撤销、管理员授权和离线撤销。该结果来自 Windows 本机回环，尚未验证移动设备或真实公网。

## 03 目标模块与依赖方向

应用入口选择角色、创建适配器并注入 SDK。下图箭头表示编译依赖。平台代码实现内核定义的接口，内核无需包含任何平台头文件。Hub 独立运行，只通过网络与客户端交互。

```mermaid
flowchart TB
    A["桌面 Qt / QML"] --> C["客户端装配层"]
    B["Android / iOS / 鸿蒙"] --> F["JNI / C API / Node-API"]
    F --> C
    C --> V["主控 sr_viewer_role，移动端经 sr_viewer 接入"]
    C --> H["可选被控 sr_host"]
    C --> R["可选账号与选路"]
    C --> D["系统与网络适配器"]
    V --> S["会话 sr_session"]
    H --> S
    R --> P["接口与公共类型"]
    D --> P
    S --> P
    S --> W["报文 sr_wire"]
```

### 建议目录和模块职责

| 目标位置 | 负责的工作 | 边界约束 |
| --- | --- | --- |
| `apps/` 与 `bindings/` | 桌面和三个移动应用。绑定层做类型转换、线程切换和资源解绑 | 不重复实现协议和授权策略 |
| `sdk/wire/` | SR/2 帧、输入编解码、长度与字段检查 | 不含计时器、套接字或设备依赖 |
| `sdk/session/` 与 `sdk/ports/` | 状态、权限、心跳、流控、公共值类型和平台接口 | 不读取系统设置，不依赖 Qt 或媒体库 |
| `sdk/viewer/` 与 `sdk/host/` | 前者接收画面、发送操作，后者批准请求、发送画面并执行已授权操作 | 独立链接，互不引用实现 |
| `sdk/account/` 与 `sdk/route/` | 设备目录、呼叫、协助、选路及信令状态。通过事件向会话交付连接 | 不依赖 QML、具体 TLS 套接字或数据库 |
| `platform/` 与 `transport/` | 各端解码、输出、凭据、输入与网络实现。苹果共用能力放在 `platform/apple/` | 不自行决定会话权限或重试业务 |
| `services/hub/` 与 `tests/` | Hub 保留 Qt、SQLite 和中继。测试共享协议样例、模拟时钟和跨版本互通 | Hub 不依赖客户端媒体模块 |

**首批平台接口。** `IByteStream` 提供有序读写、积压字节数和取消。`IVideoSink` 接收持有所有权的压缩帧并异步报告完成或失败。`ICredentialStore` 原子读写本机资料。仅被控端装配 `ICaptureSource` 和 `IInputInjector`。现有 `src/`、`qml/` 随模块逐步迁移。

## 04 SDK 接口与会话生命周期

**一个会话只有一个状态写入点。** 每个客户端实例串行处理命令、网络事件、计时器和媒体完成通知。解码与音频播放在各自的工作线程执行，队列有界。Android 的页面、视频 Surface 和连接各有独立生命周期，旋转屏幕不重新申请控制权限。

### 公共接口草案

内部采用 C++ 值类型和接口。跨语言边界使用不透明句柄、固定宽度整数、UTF-8 字节串及明确的长度。结构体携带大小和接口版本，异常不跨越 C 边界。以下是接口设计。M2 已实现局域网主控子集，具体签名与回调约定见 [lan_viewer.h](../sdk/viewer/include/sr/lan_viewer.h)。

| 调用或事件 | 约定 |
| --- | --- |
| `sr_create`、`sr_destroy` | 创建时传入角色和事件回调。销毁在回调之外执行，停止任务、排空回调并释放资源，返回后不得再回调 |
| `sr_connect_lan`、`sr_disconnect` | 发起连接时复制参数并返回本地会话编号。连接结果异步通知。断开可重复调用，只产生一次结束事件 |
| `sr_send_pointer`、`sr_send_key` | 调用携带会话编号。实际写入网络前再检查权限和暂停状态，拒绝来自旧页面的过期指令 |
| `sr_pause_input`、`sr_release_input` | 先关闭新输入入口并丢弃旧队列中的待发操作，再对仍有控制权的连接发送释放消息。暂停不撤销远端授权 |
| `StateChanged`、`Stats`、`Ended` | 回调提供会话编号、状态快照或稳定错误码。绑定层复制必要字段后切回 UI 线程，平台映射本地化文案 |

### 主控状态和失败出口

| 状态 | 允许的输入 | 退出条件 |
| --- | --- | --- |
| 空闲 Idle | 发起局域网连接或账号呼叫 | 创建新会话编号，进入连接中 |
| 连接中 Connecting | 握手、选路、取消 | 手动模式通过 TLS 即可进入等待。账号模式还要等 Hub 提交线路 |
| 等待 Waiting | 接收 Grant 或 Deny，允许本地取消 | 拒绝、超时或异常消息均结束。授权后按控制和声音两位分别建状态 |
| 观看 Viewing | 接收媒体、确认、心跳。经授权后发送输入 | 本地暂停仍保留画面。断开、解码失败或超时触发清理 |
| 结束清理 | 拒绝新操作，尽力释放输入 | 停止发送、撤销任务、清空授权，发出一次 Ended 后回到空闲 |

**异步隔离。** 用会话编号区分连接，用窗口代次区分显示目标。旧窗口不能再触控和绘制。媒体回调按会话和帧序列结算，前次连接的回调不得释放当前按键或确认当前帧。

## 05 桌面协议与兼容策略

首版以兼容两版 Windows 的桌面协议为目标。应用版本、SDK 接口版本、SR/2 报文版本及双方实际协商的能力分别记录。功能开关以协商结果和当前授权为准。

### 保留已有握手和消息边界

- **桌面通道。** 按 [lan.cpp](../src/lan.cpp) 保留 TLS 1.2 PSK、`SmartRemote/2` 身份校验和 `ECDHE-PSK-CHACHA20-POLY1305` 套件。手动局域网使用现有 24 位连接码，账号模式使用现有会话派生结果。握手条件不满足就结束连接。
- **基础报文。** 按 [protocol.h](../src/protocol.h) 和 [protocol.cpp](../src/protocol.cpp) 保留 8 字节头，依次为 SR、版本 2、类型和 4 字节大端长度。单帧上限 4 MiB。先校验类型和长度，再等待完整消息。未知类型、非法尺寸或错误状态下的消息走原有拒绝路径。
- **超时。** [Session](../src/session.cpp) 的手动握手约 8 秒，被控端确认窗口 30 秒，主控等待另留约 5 秒。观看时约每 2 秒发送 Ping，活性或最早未确认帧停滞约 10 秒时结束。计时使用单调时钟，测试允许轮询周期造成的边界偏差。

### Android 按最小能力接入

| ALPN 协商结果 | 允许的行为 |
| --- | --- |
| 未协商扩展 | 仅收发基础消息。隐藏视频尺寸协商、系统分辨率切换和远程更新 |
| `smartremote-display/1` | Android 首版只声明这一项。可用 DisplayLimit 限制视频尺寸，保持电脑系统分辨率 |
| `smartremote-display/2` | 获控制授权后可切换系统显示模式，手机首版不声明 |
| `smartremote-update/1` | 现有桌面更新扩展。依赖配套安装、授权和重连能力，手机首版不声明 |

### 扩展协议的顺序

接收端先支持新 ALPN 标识并保留旧路径，再让发送端声明该标识。只有双方选中后才允许约定的能力交换。先定义消息顺序、长度、超时和权限，再增加 Unicode 文本提交、物理键、目标帧率或关键帧请求。旧解析器会拒绝陌生类型，不能向旧连接试发探测包。

**兼容用例。** 用 [remote_tests](../tests/remote_tests.cpp) 的 `legacyHost`、`legacyViewer`、`version061OnlyNegotiatesVideo` 和 `version073KeepsDesktopWithoutUpdatePackets` 保留已有组合，再增加仅声明 display/1 的真实 Android 客户端与原版 Windows 的双机测试。

## 06 Android 真机链路

先做一个连接页和一个远控页。竖屏提供触控板，横屏支持直接触控和独立按键。按 `docs/android/README.md` 的交互设计逐项接入，原型中的授权按钮只用于演示。真实授权由 Windows 端作出。

```mermaid
sequenceDiagram
    participant A as Android 主控
    participant W as Windows 被控
    A->>W: 地址与连接码建立桌面 TLS
    W-->>A: Grant 授权或 Deny 拒绝
    W->>A: Frame 压缩画面
    A->>A: 解码完成并提交显示
    A-->>W: FrameAck 按序确认
    A->>W: Input 仅在允许控制时发送
    A->>W: Release 释放已按下的键鼠
```

以上展示授权成功后的主路径。收到 Deny 立即结束。手机仅查看时保留画面与帧确认，禁止发送 Input 和 Release。

### 真机必须验证的故障点

| 场景 | 设计要求 |
| --- | --- |
| 首帧和静态桌面 | 先用 Windows JPEG 模式验证网络，再用默认 H.264 Annex B。读取参数集，验证仅收到一个访问单元时也能及时出图。JPEG 单独解码 |
| 在途帧与降档 | FrameAck 无序号，按接收顺序每帧确认一次。以解码成功且输出已处理为准，入队不确认。禁止随意丢 H.264 参考帧，保留现有12 帧的在途上限 |
| 旋转或切后台 | 先暂停输入、释放按键，再解绑旧 Surface。重绑后保留只看和本地暂停状态。旧窗口不可绘制，已解码的同会话帧仍按序结算。若解码链断裂则明确断开重连 |
| 触控与输入法 | 对显示变换求逆，排除黑边后映射到 0 至 65535。触控板累积相对位移。连接旧 Windows 时仅发送可映射的虚拟键和组合键，隐藏尚无协议支持的中文整段提交 |
| 暂未开放的功能 | 已授权音频仍按规则校验并消费，处理 AudioStopped。合法文件邀请按事务号回复 Cancel。收到 InputBlocked 提示用户，禁止自动重放旧点击 |

H.264 优先通过 [MediaCodec](https://developer.android.com/reference/android/media/MediaCodec) 输出到 Surface，UI 层不搬运逐帧 RGB。由 [NDK](https://developer.android.com/ndk/guides) 绑定传入显示目标。对照 [VideoDecoder](../src/video.cpp) 和 [帧确认](../sdk/session/stream_control.cpp) 逐帧验证。

## 07 账号选路与被控授权

**能被呼叫、获准控制和本地暂停是三种不同状态。** Hub 判断设备是否可以接听，被控端决定本次授权，主控端只能收紧本地操作。切屏、切线路和换 UI 均不能提高权限。

### 账号和线路的迁移

1. **认证。** 账号通道沿用 TLS 1.3、证书有效期和指纹校验。校验通过前不发送凭据。保留安装身份按服务器区分、设备身份按服务器和账号区分的规则。Windows 沿用 DPAPI 保护的资料。新设备独立建立身份，Android 用 Keystore 中的密钥保护本机资料，苹果端用 Keychain。登录票据与远程更新票据分开处理。[Profiles](../src/profiles.cpp) · [Keystore](https://developer.android.com/privacy-and-security/keystore) · [Keychain](https://developer.apple.com/documentation/security/keychain-services)
2. **呼叫。** 新 Hub 在登录和恢复登录中接受可选的 `platform` 和 `canHost`，按在线连接保存并在设备列表返回。仅主控端报告 `canHost=false`，Hub 拒绝安排其被控或开启接收协助。旧 Windows 缺少字段时保留原行为。旧 Hub 仍可能下发 `host=true`，手机核对会话后发 `end`，不创建监听和共享链路。[Directory](../src/directory.cpp) · [Account](../src/account.cpp)
3. **选路。** 保持局域网、P2P、中继的顺序。若移动端暂未提供 UDP 实现，收到 `punch` 后用当前 sid 和 p2p 阶段发送 `next`，等 Hub 下发中继参数。两端必须验证同一条线路并等到 `commit`。提前到达的 Grant 暂存，提交后才处理。失败线路的迟到事件按 sid 和阶段丢弃。[CallRoute](../src/callroute.cpp) · [Punch](../src/punch.cpp)

### 被控端的授权回归矩阵

| 场景 | 被控端处理与必须保持的结果 |
| --- | --- |
| 手动连接或验证码协助 | 新建手动邀请逐次确认。验证码协助始终逐次确认，不继承同账号信任或免确认设置 |
| v0.10.1 同账号呼叫 | 验证本机已保存的设备身份和授权等级。未受信任时等待确认。已有信任的公钥不匹配则终止 |
| v0.11.0 同账号自动授权 | 普通模式本机开关默认开启，在线且符合条件的首次连接可直接控制，不含声音。关闭开关保留显式信任。撤销例外优先 |
| 开发版读取旧授权资料 | 已保存的开关继续生效。存在 `grants` 但未保存开关时恢复逐台确认，即使表为空或仍有其他有效授权。见[迁移回归](refactor-baseline.md#开发版授权迁移回归) |
| 已撤销或管理员模式 | `requireConfirmation` 例外阻止默认免确认。v0.11.0 管理员模式仅使用匹配的显式管理员信任。M5 后的[开发版](m5-online.md)额外允许开关开启时同账号 Android 首次控制。普通权限不得自动升级 |
| 仅查看、失焦与失联 | 仅查看不发控制消息。原本有控制权时，失焦先释放。断线由被控端独立清理按键，不能依赖最后一包送达 |

保留[现有授权测试](../tests/account_tests.cpp)，增加反向呼叫、混合版本、撤销后重启与迟到回调。诊断日志仅记录错误码、线路与必要时序，排除凭据、验证码、输入和画面。

## 08 构建与发布隔离

### 保留既有入口，增加可独立验证的目标

根目录 CMake 已实现互斥的 `SR_PRODUCT` 配置。默认值 `desktop` 保持当前 Windows 构建。兼容参数 `RELAY_ONLY=ON` 选择 `hub`。如调用方传入矛盾的产品选项，配置阶段给出错误。`viewer` 使用 OpenSSL 3，Android 工具链下另构建 JNI 和解码后备。

| 产品 | 构建内容 | 依赖限制与验收 |
| --- | --- | --- |
| `core` | sr_wire、sr_session、sr_viewer_role、sr_host 和无界面测试 | 仅 C++20 标准库。无 Qt、无 Windows SDK 的 Linux 环境可编译测试 |
| `viewer` | 主控、C 接口、所选网络和平台适配 | 由目标工具链构建。手动局域网配置关闭账号和被控模块。产物不含 Qt、Win32 和 Windows FFmpeg 依赖 |
| `desktop` | 桌面角色、Qt UI 和对应平台实现 | 保留 Windows 客户端、原有 Hub 和测试入口。macOS 按功能逐项装配，不链接 Windows 系统库 |
| `hub` | 当前账号、信令、打洞和中继服务 | 保持 Qt Core、Network、Sql、OpenSSL 依赖。独立安装，Linux 迁移用例继续执行 |

```sh
cmake -S . -B build-core -DSR_PRODUCT=core -DBUILD_TESTING=ON
cmake --build build-core
ctest --test-dir build-core --output-on-failure
```

### 依赖引入顺序

先解析产品选择，再进入子目录查找依赖。Qt 自动生成、Win32 宏和 FFmpeg 搜索路径按目标设置。核心目标禁止经 PUBLIC 传播平台库。独立编译公共头文件，并检查 Android 最终动态库依赖，防止通过头文件间接引入桌面代码。

网络层候选为 standalone Asio 与 OpenSSL 3。先在 Android arm64 安装包中验证 TLS 套件、身份提示、ALPN、超时和取消。失败时 Windows 继续使用 Qt 网络，Android 只替换网络适配器并复测，保留原认证条件。[Asio](https://think-async.com/Asio/asio-1.36.0/doc/asio/using.html) · [OpenSSL PSK](https://docs.openssl.org/3.5/man3/SSL_CTX_set_psk_client_callback/) · [ALPN](https://docs.openssl.org/3.5/man3/SSL_CTX_set_alpn_select_cb/)

### 发布检查

- [Windows 构建脚本](../build.ps1) 手工列出源码打包目录。引入 SDK 时同步补齐源码清单，排除构建缓存、凭据、密钥和本机配置。用解压出的源码重建验证。[正式发布脚本](../release/Publish.ps1) 还会从 Git 导出已提交文件，两个入口都要检查。
- [Linux 构建](../deploy/linux/build.sh) 保留原参数、服务名称和数据目录。首轮目录能力只驻留内存，不引入数据库迁移。新增平台各自管理版本、签名、依赖许可与发布产物，沿用 [第三方组件清单](../THIRD_PARTY.md) 的记录方式。

## 09 分阶段迁移计划

阶段以可独立验收的产物划分。每个阶段保留上一阶段可运行的客户端，切换实现只发生在建立新连接之前。先做小范围互通验证，再接入完整界面。

| 阶段 | 交付与改动范围 | 进入下一阶段的条件 |
| --- | --- | --- |
| M0 行为基线 | 固定 v0.10.1 和 v0.11.0 两个版本，记录工具链、测试结果和合成报文样例 | 旧版互通可复现。当前版本的授权差异和已有失败有独立记录 |
| M1 独立内核 | 先拆构建，再提取 sr_wire、流控和主控状态。Windows 通过包装层调用已迁移规则 | core 独立构建，逐字节对照、假时钟和 Windows 回归通过 |
| M2 安卓直连 | 先在无界面主控中验证 TLS 和授权，再接 JNI、视频输出和触摸 | 真机连接未修改的两版 Windows，达到第 10 节直连验收条件。至此可交付内部体验版 |
| M3 账号与中继 | 登录、设备列表、同账号呼叫、验证码协助、局域网和中继。Hub 增量支持角色字段 | 新旧 Hub 均能正确结束反向呼叫。拒绝、仅查看、撤销和重新登录全部通过 |
| M4 完整选路 | 迁移可靠 UDP 数据流，补齐系统声音播放。文件传输独立验收 | 真机跨网、UDP 受限、音频授权与中途断开均有结果，失败后能回落到中继 |
| M5 Windows 切换 | 先切主控，再切被控。保留 QML、平台输入、显示恢复、更新与原有安装流程 | 新旧两端双向互通，回退演练通过，再删除重复实现 |
| M6 后续平台 | macOS 主控和被控分开交付，随后接 iOS、原生鸿蒙 | 每个平台都复用同一套 SDK 回归用例，并通过各自的权限与生命周期实测 |

### 第一批改动按三次提交拆开

1. **固定样例。** 新增 `tests/interop/`，从旧代码导出有效和无效报文。覆盖分段到达、连续多包、未知类型、超限和授权前输入。只增测试，保留原运行路径。
2. **解除构建依赖。** 修改根 CMake 入口，增加 `sdk/wire/` 独立目标和测试。将音频报文长度与音频设备头拆开，保持现有二进制报文不变。同步检查源码打包。
3. **让 Windows 复用。** `src/protocol.cpp` 仅做 Qt 值转换和结果映射。对照旧样例后，再分开迁移视频设置、流控与会话。首批不同时替换网络库、解码器和 UI。

### 提前验证后续平台的风险

M1 完成后，有相应工具链即可尝试构建最小样例。macOS 验证 [ScreenCaptureKit](https://developer.apple.com/documentation/screencapturekit) 和输入授权，苹果两端共用 [VideoToolbox](https://developer.apple.com/documentation/videotoolbox) 解码。鸿蒙验证 [NativeWindow 与 XComponent](https://developer.huawei.com/consumer/cn/doc/harmonyos-guides/video-decoding-play-remote/) 送显。手机被控单独立项，先验证系统允许的共享与操作范围。

## 10 验证标准与回退

以下是拟定的验收条件。执行时记录提交号、两端版本、设备、网络条件、实际路径和原始结果。现有 Windows 回环测试不能替代 Android 真机、跨网 NAT 或 Apple、鸿蒙工具链验证。

### 首批协议样例

| 测试输入，十六进制 | 期望结果 |
| --- | --- |
| `53 52 02 01 00 00 00 01 01` | 等待中收到 Grant，允许控制，声音关闭 |
| `53 52 02 04 00 00 00 00` | FrameAck，报文无负载。仅当被控端有在途帧时可结算 |
| `53 52 02 0D 00 00 00 04 05 00 02 D0` | DisplayLimit 为 1280 × 720。只有协商后可用 |
| `53 52 02 FF 00 00 00 00` | 类型非法。解析失败，不能继续解释后续负载 |

### 合并与发布验收

| 验证范围 | 通过标准 |
| --- | --- |
| 内核与桌面回归 | 全部有效样例往返逐字节一致，无效样例被拒绝。保留 [流控](../tests/stream_tests.cpp)、[打洞](../tests/punch_tests.cpp)、[输入](../tests/nativeinput_tests.cpp)、[更新](../tests/peerupdate_tests.cpp) 和 [UI](../tests/ui_tests.cpp) 回归。Linux 通过 [Hub 迁移](../tests/hub_migration.py) |
| Android 直连 | v0.10.1 和 v0.11.0 分别拒绝、仅查看、允许控制。四角定位、滚轮、拖动、组合键、静态首帧、JPEG 与 H.264 均通过。拒绝[本地网络权限](https://developer.android.com/privacy-and-security/local-network-permission)时给出明确提示 |
| 生命周期 | 建议连续连接并断开 20 次、旋转 10 次，覆盖按住鼠标切后台和突然断网。无崩溃、卡键、越权、重复确认或跨会话回调，资源无持续增长 |
| 账号与三条路径 | 同账号和验证码协助分别覆盖局域网、可打洞跨网、禁止 UDP 且直连不可用三种环境。记录两端实际路径，另测仅主控设备、旧 Hub 与撤销后重连 |
| 媒体性能 | 同机同网同画质对比 Windows 迁移前后首帧、解码与确认耗时的中位数和 P95，记录峰值内存、队列和掉帧。Android 单独建基线。触控到显示的延迟另测 |

### 停止条件和回退动作

**一旦出现越权、身份变化、旧版无法连接、按键未释放或无界排队，停止扩大切换。** 结束异常会话并释放输入。Windows 下次启动选回已验证的旧适配器。Android 关闭失败功能或回退内部包。Hub 回退后，手机仍须拒绝被控请求。

回退须保留最新撤销记录。旧版本无法保持权限限制时暂停接收，修复后重测原失败场景、仅查看和断线释放，全部通过后才恢复发布。
