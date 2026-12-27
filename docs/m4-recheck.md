# M4 复验与 Android 对 M5 Windows 的互通记录

2026-12-27，在 Windows 上使用 Android 17 API 37 x86_64 只读模拟器、独立临时账号和 [Windows 合成桌面](../tests/m3/account_host.cpp) 复验。测试主机仅监听回环地址，手机通过模拟器地址 `10.0.2.2` 连接。测试使用真实信令、TLS、JPEG 首帧、H.264 后续帧和帧确认。鼠标事件记入内存，声音来自合成信号。测试未连接正式账号服务，未采集或操作真实桌面。

**结论**　M4 的局域网、P2P、UDP 受限回落、中途断流重拨和声音授权在本机测试范围内通过。真机跨网仍待验证。需用实体手机和异地 Windows 电脑分别测试蜂窝网络、真实 NAT、硬件解码、扬声器、长时间后台与锁屏、真实输入和断线释放。移动端文件传输单独验收。

## 样本与构建

两个 Android 包都显示 `0.3.3-m4`，版本号 6。为避免版本号相同造成误判，使用 SHA-256 区分新旧包。以下哈希分别与模拟器中安装的 `base.apk` 一致。两个包均通过 APK v2 签名验证和 16 KiB 对齐检查。

| 标记 | 本地样本 | SHA-256 |
| --- | --- | --- |
| M4 | `dist/android-m4-fix3/SmartRemote-0.3.3-m4-debug.apk` | `c4f3fab27488c5d0ef412f468f94e9c43dbddfb5fc37b3ac4b692793c823659a` |
| M5 | 迁移共享主控后重新构建的调试包，测试副本 `build-m4-recheck/M5-app-debug.apk` | `e2c055bd7544a9e5c75abbbf1d9795ad6a30372f587d48f4ecb29aa4cfd75469` |

M4 交付目录内的源码包和 APK 均与 `SHA256.txt` 一致。迁移后安装包仅为本地测试产物。Windows 旧版使用此前按 v0.11.0 源码生成的回环测试主机，M5 使用本次重编的 0.12.1 测试主机，编译记录包含 `sr_viewer_role`、`sr_host` 和 `remote_core`。

- Android 强制重跑全部 33 个 Gradle 任务，11 个测试类共 56 项通过，0 跳过。Lint 0 错误、12 条警告，涉及工具和依赖版本、Compose 参数顺序及 KTX 用法建议。
- 迁移前 Windows 原生主控 CTest 6/6，迁移后 7/7。两次都启用 [打洞互通测试](../transport/lan/punch_interop_tests.cpp)，覆盖模拟丢包、重复、乱序、无效认证、授权拒绝、未授权音频、断流、取消和超时。

## 端到端实测

表中帧数按「已确认 / 已发送」记录。断流注入停止测试主机的 UDP 发送并保留 TCP 信令。第 5 帧确认后，旧会话的第 6 帧无法送达，手机重新呼叫并取得新的授权。主动断开时测试主机允许至多 1 帧尚在传输中。各组均需日志末尾出现 `PASS`，内存中无未释放的按键。

| Android → Windows | 场景 | 帧确认 | 输入事件 | 主动释放 |
| --- | --- | --- | --- | --- |
| M4 → v0.11.0 | P2P 断流后重拨中继 | 5 / 6 → 411 / 411 | 0 → 6 | 0 → 3 |
| M4 → v0.11.0 | UDP 不通，仅查看和声音 | 175 / 176 | 0 | 0 |
| M4 → M5 | 局域网直连 | 41 / 41 | 6 | 3 |
| M4 → M5 | P2P 断流后重拨中继 | 5 / 6 → 41 / 42 | 0 → 6 | 0 → 3 |
| M4 → M5 | UDP 不通，仅查看和声音 | 97 / 97 | 0 | 0 |
| M5 → v0.11.0 | P2P 断流后重拨中继 | 5 / 6 → 41 / 42 | 0 → 6 | 0 → 3 |
| M5 → M5 | 局域网直连 | 43 / 44 | 6 | 3 |
| M5 → M5 | P2P 断流后重拨中继 | 5 / 6 → 41 / 41 | 0 → 6 | 0 → 3 |
| M5 → M5 | UDP 不通，仅查看和声音 | 96 / 97 | 0 | 0 |
| M5 → M5 | P2P 验证码协助，允许控制和声音 | 98 / 99 | 6 | 3 |

自动授权的同账号会话未收到音频。M5 验证码协助测试中，双方使用同一测试账号，主机仍进入确认状态（`assist=1 auto=0`），确认后才允许控制和共享声音。未启动 UDP 打洞服务的用例中，电脑经过确认后仅共享画面和声音。模拟器的 `dumpsys media.audio_flinger` 记录 Smart Remote 的 48 kHz 双声道活动音轨，主机在第 600 个音频包后停止共享，音轨被移除，视频帧仍继续得到确认。模拟器禁用了宿主机音频输出，仅验证了音轨行为。只读时进行了点击、滑动和滚轮操作，Windows 未收到控制或主动释放消息。允许控制时，主机收到了左右键的按下和松开以及滚轮事件。

## 复测方法

使用 [Android 构建环境](m2-android-lan.md) 和 [Windows 回环工具](../tests/m3/README.md)。以下命令从仓库根目录运行，按本次机器路径举例。Windows 需要将 Qt、MinGW、Ninja 和 OpenSSL 的运行库放入当前终端 `PATH`，配置 `QT_PLUGIN_PATH`。复验迁移前的主控时用 M4 源码快照和独立输出目录。

```powershell
$ndk = (Resolve-Path 'build-m2/android-ndk-r30').Path
Push-Location apps/android
.\gradlew.bat --offline --max-workers 3 '-PsrCmakeVersion=3.31.11' "-PsrNdkPath=$ndk" :app:testDebugUnitTest :app:lintDebug --rerun-tasks
Pop-Location

$ssl = 'D:/MiniConda/pkgs/openssl-3.5.10-hbb43b14_0/Library'
$dir = 'build-m4-recheck/m5-viewer'
cmake -S . -B $dir -G Ninja -DCMAKE_BUILD_TYPE=Release -DSR_PRODUCT=viewer -DBUILD_TESTING=ON -DSR_PUNCH_INTEROP_TESTS=ON "-DOPENSSL_ROOT_DIR=$ssl" "-DOPENSSL_SSL_LIBRARY=$ssl/lib/libssl.lib" "-DOPENSSL_CRYPTO_LIBRARY=$ssl/lib/libcrypto.lib" '-DCMAKE_PREFIX_PATH=D:/Qt/6.9.1/mingw_64' '-DCMAKE_CXX_COMPILER=D:/Qt/Tools/mingw1310_64/bin/g++.exe'
cmake --build $dir --parallel 2
ctest --test-dir $dir --output-on-failure
```

本次 Windows M5 测试主机单独编译至 `build-m4-recheck/m5-fixture`，通过 [fixture.cmake](../tests/m3/fixture.cmake) 注入回环网关映射与断流条件。也可用下列现有脚本复测相同场景。各行启动一次独立测试，需要用当次输出的临时服务器、指纹和账号登录模拟器，然后连接 Win-M3，测试结束后在手机上点「断开远控」。最后一行使用「远程协助」页输入本轮临时设备号和验证码。复测旧版时将 `current` 换为 `0.11.0`，单独构建对应测试主机。

```powershell
.\tests\m3\windows.ps1 -Version current -BuildOnly
.\tests\m3\windows.ps1 -Version current -NoBuild -Lan -Decision auto
.\tests\m3\windows.ps1 -Version current -NoBuild -Recovery -Decision auto
.\tests\m3\windows.ps1 -Version current -NoBuild -Decision view -Sound -StopAudioAfterPackets 600
.\tests\m3\windows.ps1 -Version current -NoBuild -Punch -Decision auto -Sound -StopAudioAfterPackets 600
```
