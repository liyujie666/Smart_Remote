# Windows 锁屏远程解锁的需求与验收

**当前还不能从主控端解锁 Windows。** [Windows 0.12.4 与 Android 0.3.5](m5-console.md)已支持锁屏保活和恢复。Windows 1.1.0 源码增加了服务端会话连续性检查、独立普通桌面采集代理和[只读验收工具](#只读验证原控制台会话)。真实登录画面和登录操作仍未接入。现有 Windows 和 Android 主控继续使用 SR/2。

## 最终验收目标

手机和 Windows 主控需要分别在无人值守条件下独立完成手动解锁。预存密码、另找一部手机确认或要求被控电脑现场操作，均不满足目标。

在手机或另一台 Windows 电脑的 Smart Remote 里选择本人的同账号电脑。电脑已用 Win+L 锁定时，手机应看到该电脑当前的真实 Windows 锁屏。点开后应显示 Windows 自己的登录界面。用户手动输入密码，由 Windows 判断是否通过。成功后仍在同一个远控窗口，之前打开的应用和未保存的工作都还在。电脑在远控过程中锁屏也应支持这条路径。

首轮只验证已登录用户锁定后再解锁。重启后首次登录、切换用户、修改系统登录策略、操作 UAC 提权对话框和自动保存或代填密码不在首轮范围内。验收不接受静态图片、模仿系统的密码输入框或改用另一条 RDP 会话。

## 当前实现的边界

- [Windows 媒体适配器](../src/bridge.cpp)的 `pausedFrame` 生成提示图。桌面锁定期间，采集流程发送提示图，`inputReady` 拒绝输入。[会话层](../src/session.cpp)也会暂停键鼠和文本。即使删掉提示图，普通进程也没有因此获得登录界面的访问权。
- [Windows 账号授权](../src/account.cpp)决定谁能连接电脑。这个授权不能代替 Windows 登录。Windows 使用独立的受保护桌面，解锁要求用户登录。[桌面隔离](https://learn.microsoft.com/en-us/windows/win32/winstation/desktops) · [解锁要求](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-lockworkstation)
- [手机键盘](../apps/android/app/src/main/java/com/smartremote/lan/Keyboard.kt)有普通明文编辑栏。不能让用户把 Windows 密码放进该栏，不能让 Android 的待发送草稿在断线或切换界面后被提交。

## 现有状态服务和本轮改动

[状态服务](../src/console/console_service.cpp)以 LocalService 身份发布只读状态。[桌面进程](../src/console/console_status.h)校验服务进程、数据时效、会话和控制台归属。该通道没有任何命令、画面、输入或密码字段。安装状态服务既不授予控制权，也不改变本机的登录设置。

新服务保留旧版共享页的前 32 字节，并在同一写入序列内发布服务实例和会话边界序号。用户注销、控制台重新连接、远程会话切换或电源挂起会改变序号。即使客户端两次采样之间电脑已切走再切回，也可以根据服务记录结束旧连接。仅 Win+L 和原会话解锁不会使序号递增。连接中服务实例或序号变更、已绑定的服务消失时结束共享，重新连接仍需授权。

### 独立代理

- **启用条件**　被控端装有[配套服务](../release/console/README.md)，客户端在普通权限下运行且已获共享授权。服务未安装、旧版本服务、管理员客户端沿用原来的进程内普通桌面采集，均无登录界面权限。配套服务已经生效时，代理缺失或启动失败会报错，禁止静默改用另一种采集路径。
- **画面路径**　[客户端](../src/console/desktop_agent.cpp)只启动同目录的 [SmartRemoteDesktopAgent.exe](../src/console/agent_main.cpp)。两者在同一用户会话中通过未命名的共享内存和事件交换普通桌面帧。代理只读本机状态，检查物理会话、服务实例和边界序号。采集前后均检查输入桌面。视频编码、网络、授权与普通桌面输入保留在客户端，代理不含账号、网络监听、键盘或密码接口。
- **退出与恢复**　客户端在切换桌面、调整分辨率及结束共享时销毁代理。代理监测父进程退出。代理异常退出、超时、返回错误序号或超出内存范围的帧均不会触发重放。恢复时重建采集和编码，主控确认新桌面第一帧后才恢复普通输入。使用配套代理时采集方式显示 `Agent / DXGI` 或 `Agent / GDI`。
- **发送前复核**　编码完成后，已绑定服务的客户端会比较采集时和当前的服务实例、会话边界及 Windows 活动控制台。发现变化后丢弃该帧并结束共享。代理在采集时每隔至少 250 毫秒复查一次服务状态，客户端定时器间隔为 1 秒。服务状态变化和客户端获知变化之间存在延迟。
- **本机验证**　将便携客户端和代理留在同一目录，仅在可还原的 Windows 测试机上单独安装 MSI。先确认共享正常，再执行 Win+L。主控应看到暂停提示，代理退出。在被控端完成正常解锁后应出现新代理进程，原窗口恢复。单独停止服务时原共享应结束。以上涉及真实安装和会话的步骤仍需实测。

本轮在未安装服务时也查询当前进程所属 Windows 会话的锁定状态。只有物理控制台确认锁定、且可选服务缺席或也报告锁定时，才发送明确的锁屏提示图。普通桌面暂不可用、锁屏通知尚待核实或服务失效时显示暂停提示。Android 的遮罩只收到协议中的暂停标志，无法判断具体原因，因而保留统一的暂停提示。

收到控制台断开、远程会话接入、远程会话断开或注销通知时结束原连接。即使漏掉通知，连续两次采样发现会话从本地控制台转到远程桌面或反向切换，也会结束原连接。单独收到解锁通知不会清除已经记录的断开状态。便携版在原本已建立的普通 RDP 桌面中启动，仍可按原流程使用。

## 企业产品如何处理锁屏

| 可核查的事实 | 对 Smart Remote 的意义 |
| --- | --- |
| [RealVNC 的服务模式](https://help.realvnc.com/hc/en-us/articles/360002253238-Understanding-RealVNC-Server-Modes)共享物理控制台，能看到本机显示器上的登录界面或当前桌面。[开发文档](https://www.realvnc.com/en/developer/docs/latest/overview.html)明确说明持续服务模式可远程解锁，也可切换用户。 | 体验与目标接近，但权限范围更大。只借鉴模式，不引入商业 SDK。 |
| [AnyDesk 安装模式](https://support.anydesk.com/docs/portable-vs-installed)通过全局服务保持无人值守访问，提供独立的 [Ctrl+Alt+Del 操作](https://support.anydesk.com/docs/session-settings)。 | 这是厂商公开的功能。仅凭这些说明无法确定其登录输入的底层实现。 |
| [Chrome 远程桌面安全设计](https://chromium.googlesource.com/chromium/src.git/+/refs/heads/main/remoting/SECURITY.md)把 Windows 服务、认证与信令、媒体网络处理、交互会话中的桌面操作分开。[Windows 会话源码](https://chromium.googlesource.com/chromium/src/+/refs/heads/main/remoting/host/desktop_session_win.cc)区分物理控制台与其他会话类型。 | 自研优先借鉴进程隔离。网络数据、编解码和账号 UI 留在低权限侧，系统组件只承担经过授权的本机职责。 |

## 自研方案与尚未验证的条件

先在一台可还原的测试机验证下面三件事，再考虑在客户端提供“进入 Windows 登录”入口。三项必须分别通过。

1. **远控授权。** 被控端所有者在未锁屏时单独启用组件，逐台核对主控设备并许可，默认关闭。已有账号、平台自报、管理员权限、普通免确认和旧信任记录均不授予登录权限。授权绑定服务器、账号、主控设备公钥、Windows 用户、登录会话及当前连接。每次请求重新验证，撤销、后台、超时或断线后清除本次授权和未送达操作。只读、验证码协助和手输直连保持等待。现有[账号逻辑](../src/account.cpp)没有这项独立授权。
2. **真实控制台。** 单独安装且可停用、卸载的系统组件负责核验会话和管理桌面代理。代理应与指定的交互会话绑定，不接受来自网络的任意命令。普通安装包在用户可写目录，系统组件须有独立受保护的安装和更新路径。微软说明[服务位于 Session 0](https://learn.microsoft.com/en-us/windows/win32/services/interactive-services)，[DXGI 访问受保护桌面有额外权限要求](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgioutput1-duplicateoutput)，[桌面切换可令原采集对象失效](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgioutputduplication-acquirenextframe)。验证时要看到随本机变化的真实画面，并确认提权界面和其他用户界面都不会被传出。无法限制到原用户时停止。
3. **Windows 身份验证。** Windows 决定是否接受用户的验证方式。微软 [KB5080542](https://support.microsoft.com/en-us/servicing/os/windows/docs/2026/01/new-behavior-restricting-certain-applications-to-autofill-credentials-introduced-by-the-windows-janu) 指出从 2026 年 1 月 13 日的安全更新起，部分远程键盘输入和自动填充会被拒绝，并建议使用受支持的 Windows 身份验证接口。不能以能看到登录界面推断可以输入密码。要求安全注意序列的机器还受[本机策略](https://learn.microsoft.com/en-us/windows/win32/api/sas/nf-sas-sendsas)约束。遇到限制就保持等待，不放宽策略。企业若另有身份认证系统，可单独评估 [Windows 凭据提供程序](https://learn.microsoft.com/en-us/windows/win32/secauthn/credential-providers-in-windows)。它会引入新的登录方式，仍需 Windows 认可的凭据，且 Windows 10 起[登录与解锁场景可能合并](https://learn.microsoft.com/en-us/windows/win32/api/credentialprovider/ne-credentialprovider-credential_provider_usage_scenario)，不作为本轮原生密码界面的替代。

### 现有协议如何保留

- 继续用 SR/2、已验证的 TLS 连接、直连、打洞和中继。保持现有 [DesktopLock](../sdk/session/viewer.cpp) 消息单字节 0/1，含义是普通桌面恢复或暂停。旧主控会拒绝值 2。切勿用 0 冒充已解锁，否则会提前恢复普通输入、音频和文件等能力。
- 如果双方以后需要区分登录画面与暂停，须经[能力协商](../src/lan.cpp)支持可选扩展。旧客户端保持等待。登录阶段独立于普通输入，禁用普通文本、粘贴、声音、文件、分辨率切换和更新。Android 保持遮罩直到收到已授权的新画面，退出时销毁输入状态。**现有协议完全不变时，Android 遮罩和键鼠禁用规则会一直生效。** 本轮未引入扩展。
- [WTS 解锁通知](https://learn.microsoft.com/en-us/windows/win32/termserv/wm-wtssession-change)只触发复核。原用户、原登录会话、[物理控制台](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-wtsgetactiveconsolesessionid)、[会话状态](https://learn.microsoft.com/en-us/windows/win32/api/wtsapi32/ns-wtsapi32-wtsinfoex_level1_w)和普通桌面都符合才恢复。先停用登录路径，丢弃旧画面和未发操作，重建采集与编码，等主控确认新桌面的第一帧再放行普通输入。主控不能通过帧确认宣布 Windows 已登录。

## 只读验证原控制台会话

[验收工具](../tests/console_cycle_probe.cpp)随 Windows 测试目标编译，不随安装包分发。它和客户端共用 `observeSession`，不发起锁屏、不采集屏幕、不读取密码、不修改服务。默认输出一次当前进程所属物理控制台的 WTS 状态和可选服务状态。下面以独立的 CMake 构建目录为例。

```powershell
.\build-console-access\console_cycle_probe.exe
.\build-console-access\console_cycle_probe.exe --watch
```

仅在具备现场恢复条件的测试机上使用第二条命令。先打开有未保存内容的记事本，启动观察，再手动 Win+L，完成 Windows 正常认证并核对记事本。工具每 250 毫秒采样，最多等待 120 秒。退出码 0 表示单次快照有效或观察到已解锁、锁定、重新解锁，3 表示查询失败，4 表示物理会话丢失，5 表示观察开始时已锁定，6 表示超时。无状态服务时 `monitor=absent` 正常。轮询可能漏掉短暂切换，不能判断谁完成了解锁、证明账号身份或代替下面的双端验收。

## 本轮验证结果

Windows 以 Release 配置编译。25 组 CTest 在沙箱内通过，另 1 组离屏 UI 测试在沙箱外通过。合计 26 组通过，组内有 27 个条件子项跳过。[状态测试](../tests/console_status_tests.cpp)覆盖新旧共享页、会话变化及 576 种组合。[会话测试](../tests/lockscreen_tests.cpp)使用回环连接、合成画面和内存输入记录器，验证断开后迟到的解锁通知、JPEG 和 H.264 恢复、旧帧确认不会提前放行键鼠。另以真实代理子进程交换合成像素，检查无变化帧和销毁重建。上轮 Android 单测 75 项通过、3 项在线更新测试跳过。本次新增组件均在 Windows 被控端。

本地测试版在移除开发环境路径后通过客户端、独立代理及只读工具自检。服务 MSI 已回读安装表并校验内嵌程序。NSIS 使用本地测试运行库标识，在 `/STAGEONLY` 隔离目录验证全量安装、修复、增量替换、代理缺失与运行库不匹配时拒绝更新。没有签名或发布。测试包在 `dist/console-agent-local/SmartRemote-Console-Agent-local-x64.zip`，内含独立的服务 MSI、便携客户端、只读工具、使用说明和校验清单。

本机只读查询结果为 `wts=unlocked monitor=absent continuity=unavailable`。没有安装系统组件、改动登录策略或实际锁屏。以下是目标验收条件，尚未完成真实远程登录验收。

## 验收检查表

| 场景 | 应观察到的结果 |
| --- | --- |
| Android 或 Windows 主控连接前电脑已锁定 | 两端分别验证。显示真实锁屏，点击能进入 Windows 登录界面，电脑端无需有人解锁 |
| 正在远控时电脑按 Win+L | 两端分别验证。主控保留当前连接。解锁后回到原应用，未保存内容仍存在 |
| 密码错误或取消 | 由 Windows 显示结果，仍保持锁定。应用不保存、不重试密码 |
| 输入中途断网、退后台或切换用户 | 清除未送出的输入，不重放。用户变更时停止原会话 |
| 未授予控制、仅查看、撤销或验证码协助 | 不能利用锁屏状态新增控制权限 |
| 系统组件不可用或版本不兼容 | 明确提示只能等待电脑解锁，不显示可用于输入凭据的仿制页面 |
| 登录后检查 | 手机最近任务、日志、反馈、剪贴板、崩溃报告均无密码或含敏感信息的截图 |

测试使用专用 Windows 测试账号和一次性测试数据。密码由测试人员在真实 Windows 登录界面手动输入。真实控制台的解锁、原用户会话和应用连续性必须实测，单纯收到视频帧确认不能证明成功。
