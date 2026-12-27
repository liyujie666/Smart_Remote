# M3 账号与中继回环测试

[windows.ps1](windows.ps1) 在独立的 `build-m3-hub-*` 目录构建测试主机。它复用 Windows 的 Session、Account、编码器和 Hub，桌面图像由 [account_host.cpp](account_host.cpp) 绘制，键鼠事件只更新内存中的状态。进程只监听 IPv4 回环，每次启动新建临时账号、Hub 证书、SQLite 数据库和设备资料。退出后临时目录随对象析构删除，测试日志中的临时口令与验证码不要用于真实服务。

## 从仓库根目录运行

以下命令使用与 [Windows 构建脚本](../../build.ps1) 相同的 Qt、MinGW、FFmpeg 和 OpenSSL 默认路径。可通过参数覆盖路径。旧版从本地 Git 提交 `e7aba343544cd0dd4210719ac38ce973890a9b69` 导出，不切换工作树。代码变更后重新执行 `-BuildOnly`。

```powershell
.\tests\m3\windows.ps1 -Version current -BuildOnly
.\tests\m3\windows.ps1 -Version 0.11.0 -BuildOnly
.\tests\m3\windows.ps1 -Version current -NoBuild -Decision auto
```

看到 `READY` 后，在 Android Emulator 输入 `SERVER`、`PIN`、`USER` 和 `PASSWORD`，选择同账号设备 Win-M3。验证跨账号协助时在该临时 Hub 注册另一账号，使用主机输出的 `NUMBER` 和最新 `CODE`。如需固定信令端口可加 `-Port 45875`。每轮显示 JPEG、H.264 合成画面，主机记录每帧确认、输入和释放，断开时核对剩余按键及帧数。使用 `-Sessions 2` 可在同一 Hub 上测试退出登录和重新登录。

| 参数 | 本轮预期 |
| --- | --- |
| 默认 | 不提供 LAN 候选，不启动 UDP 打洞服务，连接应选择中继 |
| `-Lan` | 使用测试专用 Hub 将已验证的回环地址从 127.0.0.1 转为模拟器宿主别名 10.0.2.2，桌面监听端口为 45873。只对本测试的 LAN 地址通告生效 |
| `-Decision auto` | 普通同账号自动控制，验证码协助仍须进入电脑确认状态 |
| `-Decision control`、`view`、`deny` | 关闭同账号免确认，分别在电脑确认状态批准控制、批准只读、拒绝。只读时不能收到键鼠和 Release |
| `-Decision cancel` | 停在确认状态，手机须在电脑 30 秒确认超时前取消 |
| `-Decision revoke` | 同账号首次自动控制，收到 3 帧确认后电脑撤销授权。手机重新呼叫，主机必须进入确认状态并拒绝 |
| `-Decision reverse` | 等同账号设备上线后从电脑呼叫它。新 Hub 直接拒绝仅主控设备，旧 Hub 下手机应回复 end。电脑回到空闲 |

## 无手机回归

M4 在同一测试主机增加以下参数。省略 `-Punch` 和 `-Lan` 可以验证 UDP 不通时自动回落。默认自动授权保持 Windows 原有策略，始终不包含系统声音。

| 参数 | 预期 |
| --- | --- |
| `-Punch` | 在信令端口同时监听回环 UDP。模拟器版本仅把电脑回环地址映射为 10.0.2.2，桌面自测直接使用回环。要求实际提交 P2P |
| `-Recovery` | 模拟器专用。第 5 帧确认后测试主机停止发出 UDP 包，保留信令 TCP 和中继，等待 Android 新呼叫，第二次必须经中继 |
| `-Sound -Decision control` 或 `-Sound -Decision view` | 分别授权控制或仅查看并发送 48 kHz 双声道 500 Hz 合成信号。可加 `-StopAudioAfterPackets 800`，确认声音停止且视频继续 |

只有独立的测试程序包含地址转译和断流注入。生产代码不读取这些测试参数。

`-SelfTest` 用第二个 Windows 会话做同账号主控。反向呼叫场景改用声明 `platform=android` 和 `canHost=false` 的 TLS 信令客户端，它检查新 Hub 是否阻止反向分配、旧 Hub 是否收到且能结束反向会话。`-AssistTest` 创建第二个临时账号发起验证码协助。自测 LAN 直接使用 127.0.0.1。测试不会连接手机、采集真实桌面或操作系统键鼠。

```powershell
foreach ($version in 'current', '0.11.0') {
    foreach ($case in 'auto', 'view', 'control', 'deny', 'cancel', 'revoke', 'reverse') {
        .\tests\m3\windows.ps1 -NoBuild -Version $version -SelfTest -Decision $case
    }
    .\tests\m3\windows.ps1 -NoBuild -Version $version -AssistTest
    .\tests\m3\windows.ps1 -NoBuild -Version $version -SelfTest -Lan
}
```

两版默认中继均链接各自源码的原始 Hub。[fixture.cmake](fixture.cmake) 仅为模拟器 LAN 测试单独生成带地址翻译的构建副本。Windows 回环与模拟器结果不能覆盖物理手机、真实私网路由、公网 NAT 和真实系统输入。

## 模拟管理员与 Android 后台在线

`-Elevated` 只给合成桌面的 Session 设置管理员状态标记，不会申请 UAC 提权。每条命令启动一个新的回环 Hub，使用单独的测试账号和全新的设备资料。仅使用隔离模拟器，登录时勾选“记住登录”，允许应用通知。看到 `READY` 后按上文登录，电脑端日志的 `AUTHORIZING` 表示需要电脑确认，`SHARING control=1` 表示已获得控制权。

```powershell
# 同账号手机首次连接。直接显示合成桌面后在手机点断开并确认，按 Home。
.\tests\m3\windows.ps1 -NoBuild -Decision auto -Elevated -ObserveAfterMs 8000

# 关闭免确认。手机点连接，在 AUTHORIZING 时按 Home。12 秒后电脑批准，40 秒时再回应用。
.\tests\m3\windows.ps1 -NoBuild -Decision control -Elevated -DecisionDelayMs 12000 -StopAfterAcks 320 -ObserveAfterMs 6500

# 等待时按 Home，电脑拒绝后仍留在后台。断开手机信令，验证自动恢复且不重拨。
.\tests\m3\windows.ps1 -NoBuild -Decision deny -Elevated -DecisionDelayMs 7500 -DropSignalAfterMs 7000 -ObserveAfterMs 28000

# 只登录到设备列表，按 Home 后等到 PASS，不发起控制。
.\tests\m3\windows.ps1 -NoBuild -Decision presence -ObserveAfterMs 47000 -DropSignalAfterMs 11000

# 等待确认时按 Home，主机不批准。断开信令 15 秒后记录在线状态，再切回前台。
.\tests\m3\windows.ps1 -NoBuild -Decision interrupt -DropSignalAfterMs 5000 -ObserveAfterMs 28500

# 旧版 Windows 管理员模式对照。保持免确认开关打开，仍应先看到 AUTHORIZING。
.\tests\m3\windows.ps1 -Version 0.11.0 -NoBuild -Decision auto -Elevated -ExpectAdminPrompt -DecisionDelayMs 12000
```

`-DecisionDelayMs` 必须短于电脑的 30 秒确认期限，延迟期间必须无控制权限、声音、输入、释放或画面。指定 `-StopAfterAcks` 后，主机收到对应数量的帧确认便主动结束远控。观察期通常从当前会话结束后开始。`presence` 从手机上线时开始，`interrupt` 从电脑等待确认时开始，要求在确认超时前断开信令。观察期只用于同账号单手机试验。

`-DropSignalAfterMs` 在观察期中仅关闭临时 Hub 中手机的 TLS 信令连接，保留 Windows 连接。设置时预期出现一次 `peers=0` 后恢复 `peers=1`，省略时应全程 `lost=0`。两者都要求设备 ID 不变、无新呼叫、主机空闲并保持登录。最终以 `OBSERVED` 和 `PASS` 为准。夹具通过后进程退出，临时 Hub 随之关闭。
