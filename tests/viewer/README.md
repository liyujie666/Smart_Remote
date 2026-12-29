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
- [打洞互通测试](../../transport/lan/punch_interop_tests.cpp) 在回环网络上连接实际 Qt 被控端 TLS 和移动端 SDK。双方均支持 HEVC 时选中 `smartremote-text/3`，任一方关闭 HEVC 时保留文字输入和锁屏通知。移动端不会因此获得切换桌面分辨率或 Windows 专用控制通道的能力。

测试仅覆盖握手、消息分发与回退时序。Android 的 MediaCodec、真实画面输出及设备延迟需在手机上另行验证。

## Android 模拟器

```powershell
.\tests\viewer\run-windows.ps1 -Android control -Version 0.11.0
```

可将 `control` 改为 `view` 或 `deny`，版本可改为 `0.10.1`。每次启动只供一次尝试。程序绑定 `127.0.0.1:45873`，控制台会显示一次性测试连接码，勿发布含码的日志。标准 Android 模拟器中填写地址 `10.0.2.2` 和本次连接码。由测试被控程序按启动参数作出授权决定。

授权后依次发送 JPEG 和一个单独的 H.264 关键帧。每帧必须等到 ACK 后才会发送下一帧。两次确认完成后持续更新测试卡，输出 ACK、输入、释放和视频尺寸上限。两份桌面版本应分别测试。物理手机须连接实际 Windows 局域网共享地址，单独核验静态首帧可见、旋转、切后台、真实点击位置和断线释放。
