# M2 Android 局域网直连

2026-12-26 · `refactor/core` · 基于 `01a93e5` · [跨平台方案](cross-platform-refactor.md) · [Android 设计](android/Android-UI-Design.md)

## 安装与连接

本次交付为内部调试包 `dist/android-m2/SmartRemote-M2-debug.apk`。应用 ID 为 `com.smartremote.lan`，版本 `0.1.0-m2`，支持 Android 8.0 及以上的 arm64-v8a 和 x86_64 设备。APK 的 SHA-256 为 `4169d7e3f5f8b716f02e8bb8c59d10b25fcc7ee4bd91fe6601a25d0c5b942e5a`，与模拟器实际安装的 base.apk 相同。

1. 手机与 Windows 电脑接入同一局域网。电脑打开 Smart Remote，进入「局域网直连」，点「开启共享」。选择接入该网络的网卡。
2. 手机输入电脑显示的 IPv4 地址与 24 位连接码，可保留连字符。点「发起连接」。Android 17 首次连接时允许访问局域网。拒绝后可在系统应用权限中恢复。[Android 本地网络权限](https://developer.android.com/privacy-and-security/local-network-permission)
3. 电脑逐次决定拒绝、仅查看或允许控制。授权仅查看时，手机不能自行恢复控制。无法连通时检查同子网条件、无线客户端隔离和 Windows 的 TCP 45873 入站规则。
4. 竖屏用下半屏移动光标，轻点左击，双指轻点右击。左键和右键之间是滚轮。点底栏第一项切到直接触控。横屏默认直接触控，轻点定位，长按右击，滑动拖动。双指缩放。放大后单指平移，长按后拖动目标。横屏右上「设置」可切换鼠标指针和辅助按键。
5. 键盘仅发送可映射的美式英文键位。画质提供 720p、1080p 和 2K 视频上限，实际尺寸还取决于电脑编码设置。点电源或返回键确认断开。

## 组成与范围

- [主控 C 接口](../sdk/viewer/include/sr/lan_viewer.h)每个句柄只连接一次，单一工作线程驱动 [M1 Viewer](../sdk/session/viewer.cpp)。[网络适配](../transport/lan/lan_stream.cpp)使用非阻塞 TCP、OpenSSL 3 TLS 1.2 PSK、`SmartRemote/2` 身份提示与 `ECDHE-PSK-CHACHA20-POLY1305`。只声明 `smartremote-display/1`，未协商时禁发尺寸请求。
- [JNI](../bindings/android/jni.cpp)将压缩帧交给[独立解码线程](../apps/android/app/src/main/java/com/smartremote/lan/VideoOutput.kt)。最多 12 帧，按序解码、处理输出后才确认。JPEG 单独解码。H.264 从 Annex B 提取 SPS、PPS，优先用 MediaCodec 输出到会话持有的 SurfaceTexture，EGL 向当前窗口绘制。无法及时输出独立 IDR 时，用该完整 IDR 初始化 [OpenH264 后备](../bindings/android/software_avc.cpp)，后续预测帧沿用该解码器。解码失败时结束会话。
- [LanModel](../apps/android/app/src/main/java/com/smartremote/lan/LanModel.kt)区分远端授权、本地暂停、窗口焦点和手势代次。切后台停止输入，释放键鼠，保持会话并消费画面，返回时重绘。系统终止应用进程后需重新连接。仅查看不会发 Input 或 Release。InputBlocked 会提示并清除旧操作。旧 Windows 本机鼠标优先可能静默让路，未发通知时手机无法判断。
- M2 仅支持手动直连。声音包按授权校验并消费，处理 AudioStopped，暂不播放。文件邀请按事务号取消。账号、中继、手机被控、系统分辨率变更、远程更新、自定义快捷键编辑、整段中文和目标帧率均未开放。Windows 授权逻辑、Hub 与发布渠道不变。

## 从源码构建

用 Android Studio 打开 `apps/android`。需要 Android SDK 37、NDK r30（30.0.16248370）、CMake 和 Ninja。项目使用 Gradle 9.6.0、Android Gradle Plugin 9.4.1。本次使用 Android Studio JBR 25.0.3 和 Windows CMake 3.31.11。Gradle 默认选择 SDK CMake 3.22.1。

先在 Linux 或 WSL 仓库根目录设置 `ANDROID_NDK_ROOT` 为 Linux 版 NDK 路径。需要 Bash、Perl、make、curl、tar 和 sha256sum。脚本可选第二参数为本地 OpenSSL 3.5.10 源码压缩包。

```sh
bash apps/android/build-openssl.sh build-m2/openssl
```

再在 Gradle 所在系统的仓库根目录准备 [OpenH264 2.7.0](https://github.com/cisco/openh264/releases/tag/v2.7.0) 源码，两个依赖脚本都会校验 SHA-256。Windows 命令如下。

```powershell
cmake -P apps/android/prepare-decoder.cmake
Set-Location apps/android
.\gradlew.bat :app:assembleDebug :app:testDebugUnitTest :app:lintDebug
```

使用独立工具链时，在 `local.properties` 设置 `cmake.dir`。PowerShell 中请给带版本号的参数加引号，避免将版本截断为 `3`。

```powershell
.\gradlew.bat '-PsrCmakeVersion=3.31.11' "-PsrNdkPath=D:/path/to/android-ndk-r30" :app:assembleDebug :app:testDebugUnitTest :app:lintDebug
```

可用 `-PsrOpenSslDir` 指定静态库输出目录。APK 生成在 `apps/android/app/build/outputs/apk/debug/app-debug.apk`。换电脑使用不同调试密钥会导致签名变化。

## 本次验收记录

Android 17 API 37 x86_64 模拟器，900 × 1800，360 dpi，WHPX 和 SwiftShader。手机端填写模拟器网关 `10.0.2.2`。Windows 11 测试程序分别链接从 Git 导出的原版 Session、媒体库与 NativeInput，使用真实 TLS、合成画面和内存输入记录器。电脑端按测试参数给出授权，未捕获用户桌面或向系统注入键鼠。[复测命令](../tests/viewer/README.md)

| Windows | 拒绝 | 仅查看 | 允许控制 |
| --- | --- | --- | --- |
| v0.10.1 · `deeeb2e` | 显示拒绝并返回 | 0 次 Input、0 次主动 Release | 1096 帧发送、1096 次确认，75 条输入，无按住残留 |
| v0.11.0 · `e7aba34` | 显示拒绝并返回 | 0 次 Input、0 次主动 Release | 451 帧发送、450 次确认，断开时最后一帧在途，65 条输入，无按住残留 |

- 两版均先单发 JPEG，收到确认才单发 H.264 IDR，收到第二次确认才继续发预测帧。控制会话的 JPEG、H.264 发送至 ACK 时间分别为 274 / 705 ms 与 131 / 676 ms。模拟器系统 AVC 解码器无法及时输出单帧，记录包含软件后备启动时间，不能外推真机硬解性能。
- 两版均验证 100% 和 125% 下平移到四角并点按、拖动、长按右击、滚轮与 Ctrl+C。距边界一个像素的点击，100% 时 x 为 73 或 65462，y 为 130 或 65405。横屏黑边点击未产生远端操作。竖横屏可唤起系统键盘。快速输入 `m2` 和退格，Windows 收到键码 77、50、8 各一对按下与松开。
- v0.10.1 按住左键切后台时收到 Release，记录器归零，返回仍能观看。主动暂停后连续旋转 10 次，仍为仅观看，可从本地恢复。视频上限从 1920 × 1080 切至 1280 × 720。另测按住左键时终止 v0.11.0 回环测试进程，手机退回连接页显示网络中断。
- 同一 APK 进程交替连接两版各 10 次，每次至少确认 4 帧、点击一次后断开。20 次均通过。每轮断开后用 `dumpsys meminfo` 采样，第一、二、二十轮 PSS 分别为 106345、110164、111036 KiB。短时采样无法排除慢速泄漏。
- Android 单测 11/11，Lint 0 错误、8 条建议，涉及依赖更新、屏幕尺寸 API、备份声明及控件构造等。Windows viewer 5/5，Windows 原桌面 19/19 套件通过，两版无界面互通各 10/10，含各自 20 轮重连。WSL 下 viewer 使用 ASan 和 UBSan 通过 5/5。
- APK v2 签名、16 KiB 对齐和双 ABI 依赖检查通过。主控库只依赖 Android 的 jnigraphics、log、m、dl、c。日志在本机 `build-m2/`，调试包、校验值和截图在 `dist/android-m2/`。不要公开带有临时连接码的测试日志。

**尚未验证**　arm64 真机、真实 Wi-Fi 双机操作、硬件解码直出、真实挖孔与导航、UAC 和实际鼠标释放效果。本次按模拟器范围交付，保留原方案中的真机验收项。
