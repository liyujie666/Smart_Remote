# M2 局域网互通测试

在 Windows 仓库根目录，用 [build.ps1](../../build.ps1) 对应的 MinGW、Qt、FFmpeg 和 OpenSSL 3 环境执行以下命令。测试脚本默认目录可通过参数覆盖。

```powershell
.\tests\viewer\run-windows.ps1
```

脚本从本地 Git 历史导出 v0.10.1（`deeeb2e`）及 v0.11.0（`e7aba34`）。[frozen.cmake](frozen.cmake) 给每个原版项目加一个独立测试目标，使用各自的 Session、编解码器和 NativeInput。默认在 `build-m2-viewer` 构建当前分支的无界面 C API 主控，另可用 `-ViewerBuild` 指定启用了测试的 viewer 构建目录。只构建两版测试被控程序可加 `-BuildOnly`。

## 自动检查

[测试被控端](host.cpp) 只监听回环。每次通过子进程标准输入传递临时连接码和端口。正式 TLS 通道承担协议交互。画面由程序绘制，键鼠输出写入内存，无需捕获桌面或执行系统输入。结果位于 `build-m2-host/probe-0.10.1.log` 和 `build-m2-host/probe-0.11.0.log`。

- 拒绝和等待时取消均回到空闲。仅查看、允许控制各测试声音开启及关闭，检查无权限操作、音频停止、文件邀请取消、视频尺寸上限、拖动、滚动、组合键、暂停释放及 InputBlocked。
- [无界面主控](viewer_probe.cpp) 在单次连接用例中注册 HEVC 接收回调，向历史版本同时声明 `smartremote-text/3` 和旧协议。历史被控端应选中原来的显示协议。主控检查 JPEG 和 H.264 Annex B 的起始字节，若收到 HEVC 则测试失败。通过管道同步后手动报告完成，被控端在此之前应没有对应的帧确认。模拟 H.264 解码失败时应结束会话且该帧没有确认。
- 同一对进程连续进行 20 次连接和断开。主控每轮新建句柄，检查上轮会话编号失效和单次结束回调。在按住键盘及鼠标时断开，检查收到 Release 后记录器无残留按下状态。

## HEVC 协商与回退

在有 OpenSSL 3 和 Qt 6 的开发环境中，用以下命令构建移动端共用的 C++ 传输层及 Windows 互通测试。

```powershell
cmake -S . -B build-hevc-sdk-viewer -G Ninja -DSR_PRODUCT=viewer -DBUILD_TESTING=ON -DSR_PUNCH_INTEROP_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-hevc-sdk-viewer --parallel 4
ctest --test-dir build-hevc-sdk-viewer --output-on-failure
```

- [LAN 测试](../../transport/lan/lan_stream_tests.cpp) 检查主控是否按硬解能力声明新协议，以及历史协议是否仍可选中。在仅查看的 TLS 会话中，模拟第 2 帧 HEVC 解码失败、第 3 帧仍在途。主控应只发送一次 `VideoFallback`，按顺序确认每一帧，继续接收第 4 帧 AVC。
- [打洞互通测试](../../transport/lan/punch_interop_tests.cpp) 在回环网络上连接实际 Qt 被控端 TLS 和移动端 SDK。支持光标形状时协商 `smartremote-text/4`，双方同时支持 HEVC 时协商 `smartremote-text/5`。旧版移动端保留 `/2` 和 `/3`。上述版本均保留文字输入和锁屏通知，移动端不会因此获得切换桌面分辨率或 Windows 专用控制通道的能力。

## 移动端光标形状

Android 在连接前调用 `sr_enable_cursor_shape`。Windows 仅向已协商此功能且获准控制的连接发送 `CursorShape`（SR/2 类型 32，载荷 1 字节）。会话开始或解锁后发送当前形状，随后仅在形状改变时发送。光标位置仍由手机手势决定，形状消息不驱动鼠标移动，也不占用视频帧确认窗口。

- [Windows 回环测试](../lockscreen_tests.cpp) 的 `mobileCursor` 用注入的标准系统光标句柄模拟工形、手形和箭头，检查静态画面的形状切换、重复采样、仅查看、旧协议和锁屏边界。
- [SDK 测试](../core/viewer_role_tests.cpp) 检查未授权、未协商、锁屏和非法载荷。[Android 测试](../../apps/android/app/src/test/java/com/smartremote/lan/RemoteCursorTest.kt) 检查形状切换保留输入代次，锁屏后重置为箭头。
- 双机验收时，在记事本文字、浏览器链接和窗口边框之间移动指针，检查工形、手形和缩放方向。按住左键跨过文字边界，确认选区连续。旧 Windows 或应用自绘的未知光标使用默认箭头。

测试仅覆盖握手、消息分发与回退时序。Android 的 MediaCodec、真实画面输出及设备延迟需在手机上另行验证。

## 横屏鼠标指针回归

使用下方模拟器的 control 会话，切换到横屏「鼠标指针」并打开鼠标按键。对照测试主机的 `INPUT` 记录检查事件序列。拖选应在当前指针位置按下左键，发出移动，最后松开一次。模拟桌面仅记录输入，不会真正选择文件。

| 操作 | 预期 |
| --- | --- |
| 按住左键 700 毫秒，直接拖动或用另一指滑动画面 | 两种操作都能拖选，左键位置保持不变 |
| 在画面上快速滑动，然后按住约 200 毫秒再滑动 | 第一次只移动，第二次拖选 |
| 轻点画面，抬起约 80 毫秒后原处再滑动 | 一次拖选。第二次触摸若也是轻点，应收到两次点击 |
| 把滚轮拉到任一端持续一秒，再松开 | 先发一格，再以每秒约五格持续滚动。回中、松开后无追加事件 |
| 在「设置 → 调整按键位置」拖动左键，点完成 | 保留新位置，调整期间不产生远程输入 |
| 连接静止桌面，在没有新视频帧时反复切换横竖屏 | 画面四角始终完整，光标指向和可见坐标一致 |

## Android 模拟器

```powershell
.\tests\viewer\run-windows.ps1 -Android control -Version 0.11.0
```

可将 `control` 改为 `view` 或 `deny`，版本可改为 `0.10.1`。每次启动只供一次尝试。程序绑定 `127.0.0.1:45873`，控制台会显示一次性测试连接码，勿发布含码的日志。标准 Android 模拟器中填写地址 `10.0.2.2` 和本次连接码。由测试被控程序按启动参数作出授权决定。

授权后依次发送 JPEG 和一个单独的 H.264 关键帧。每帧必须等到 ACK 后才会发送下一帧。两次确认完成后持续更新测试卡，输出 ACK、输入、释放和视频尺寸上限。两份桌面版本应分别测试。物理手机须连接实际 Windows 局域网共享地址，单独核验静态首帧可见、旋转、切后台、真实点击位置和断线释放。
