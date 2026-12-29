# Windows 和 Android 双源发布

客户端优先使用 [阿里云 Windows 清单](https://47.93.200.196/smartremote/releases/latest/download/SmartRemote-Windows-x64.json)和 [Android 清单](https://47.93.200.196/smartremote/releases/latest/download/SmartRemote-Android.json)，网络或 HTTP 错误时尝试 GitHub。更新器只会安装通过官方签名和文件校验的版本。切源时丢弃未完成的下载，按原版本重新下载。Windows 的「更新被控端」按主控端的版本号请求历史清单，不使用 latest 替代。

两个平台独立发版。每次运行 `Publish.ps1 -Publish` 会把所选平台的更新文件同时分发到两处。默认使用已验证的 SSH 别名 `aliyun`，可通过 `-SshHost` 指定连接同一台云机的其他别名。需要可用的 OpenSSH、curl、Git、已登录且有发布权限的 [GitHub CLI](https://cli.github.com/manual/gh_release_create) 和原发布电脑的更新签名密钥。云机配置见[更新服务部署](../deploy/updates/README.md)。

## Windows 正式版

1. 在根目录的 `CMakeLists.txt` 调高 `project(SmartRemote VERSION ...)` 的三段数字版本，例如从 `0.6.0` 调到 `0.6.1`。客户端、Windows 文件属性和安装包使用同一版本号。更新 [notes.md](notes.md)，使用不超过 2048 个字符的 UTF-8 纯文本，内容会在客户端展示。
2. 审阅改动，提交并推送到 `liyujie666/Smart_Remote` 的 `main` 分支，保持工作区干净。无需自行打标签。
3. 在项目根目录打开 PowerShell，依次执行以下命令。最后一条会公开发布，前两条只处理本地文件。

```powershell
.\build.ps1 -Installer
.\release\Publish.ps1
.\release\Publish.ps1 -Publish
```

构建在 `dist` 写入三个 ZIP、两个 EXE 和签名清单。通过安装测试后，干净的 Git 工作区还会生成本地构建记录 `release-build.json`。预览与发布均核对当前提交和六个文件的 SHA-256。发布脚本另行核对远端 main、最新版本与标签，使用 [GitHub CLI](https://cli.github.com/manual/gh_release_create) 创建最新正式版。GitHub CLI 需要具备该仓库发布权限的登录，可用 `gh auth login` 配置。客户端无需 GitHub 账号或令牌。

阿里云保存清单及两种 EXE。GitHub 保留全部六个文件。发布 Windows 版时，GitHub 最新正式版切换到对应的 `vX.Y.Z` 标签。

直接在 GitHub 网页上传不会触发同步。不要提交或上传构建记录、暂存目录、私钥或任何用户资料。

| 文件 | 用途 |
| --- | --- |
| `SmartRemote-Setup-x64.exe` | 普通用户的[固定下载入口](https://github.com/liyujie666/Smart_Remote/releases/latest/download/SmartRemote-Setup-x64.exe)，含客户端和全部所需运行库。 |
| `SmartRemote-Update-x64.exe` | 运行库一致时替换客户端主程序，含编入主程序的 QML。 |
| `SmartRemote-Windows-x64.json` | 已签名的版本、说明、运行库标识、两个安装文件的大小和 SHA-256。 |
| `SmartRemote-Windows-x64.zip` | 完整便携包。 |
| `SmartRemoteRelay-Windows-x64.zip` | 独立服务端。更新客户端不会更新正在运行的服务端。 |
| `SmartRemote-Source.zip` | 正式发布时从 Git 提交导出的源码。 |

## Android 预发布版

1. 在 [app/build.gradle.kts](../apps/android/app/build.gradle.kts) 里提高 `versionCode` 和 `versionName`，更新 [android-notes.md](android-notes.md)。提交并推送至 main，保持工作区干净。
2. 构建 release APK，使用原 Android 发行密钥签名。将签好的文件放入独立目录，文件名为 `SmartRemote-Android-版本名.apk`。下例使用 `dist\android-v0.3.6-m5\SmartRemote-Android-0.3.6-m5.apk`。配置 JDK 及 Android SDK Build Tools，必要时指定 `-AndroidBuildTools` 目录。
3. 在项目根目录执行以下命令。第一条生成清单和构建记录，第二条只预览，第三条同时发布到阿里云和 GitHub。

```powershell
$pkg = '.\dist\android-v0.3.6-m5'
.\release\Publish.ps1 -Platform Android -PackageDir $pkg -RecordBuild
.\release\Publish.ps1 -Platform Android -PackageDir $pkg
.\release\Publish.ps1 -Platform Android -PackageDir $pkg -Publish
```

脚本用 `aapt` 和 `apksigner` 检查包名、版本号、非调试标记和原发行证书。随后用与 Windows 相同的更新密钥签署 `SmartRemote-Android.json`。APK 和签名清单进入两处，GitHub 另附 `SHA256SUMS.txt`。标签为 `android-v版本名`，保留预发布状态，Windows 最新正式版不变。Android 备用源通过 GitHub 发布列表查找带清单的安卓版本，接口限流时尝试仓库 Atom 订阅。旧的 GitHub 0.3.5-m5 没有签名清单，该版清单仅在阿里云提供。从 0.3.6-m5 开始两个渠道均提供清单。

## 发布顺序和失败重试

1. 本地核对 Git 提交、工作树、构建记录、签名和每个文件的大小与 SHA-256。检查远端 main 及标签，上传或续传 GitHub 草稿并核对 GitHub 返回的文件摘要。
2. 比对阿里云当前版本，使用 SSH/SCP 暂存更新文件。云端校验成功后建立不可覆盖的版本目录。发布机再经公网 HTTPS 下载这些文件并逐个比对。此时已知版本地址可访问，客户端检查更新仍看到旧版。
3. 公开 GitHub 草稿，复核文件、标签提交及 Windows Latest 状态。随后云端在锁内复验并原子替换对应平台清单。发布机再读取公网清单核对 SHA-256。两个服务之间存在短暂时间差。
4. 发生中断时保留原提交、版本说明和全部构建文件，重跑相同的 `-Publish` 命令。若 GitHub 已公开同一版本且内容完全匹配，脚本只补齐主源。出现同名但摘要不同的文件会停止，不会自动覆盖。请在上一次同步完成后再发布下一版。README 中固定到版本的首次安装链接也应随公开版本更新。

## 打包环境与密钥

- 先按[项目构建说明](../README.md#构建与验证)准备 Qt、MinGW、OpenSSL 和 FFmpeg。另将 [NSIS 3.13 官方 ZIP](https://sourceforge.net/projects/nsis/files/NSIS%203/3.13/nsis-3.13.zip/download) 解压到项目的 `build-tools` 下，默认使用 `build-tools\nsis-3.13\Bin\makensis.exe`。该 ZIP 的 SHA-256 为 `ba63dffc4410ee89193e1cb5a41989991bd77c61068da17e3156d136b7b0b3d8`。可传入 `-MakeNsis` 指定编译器路径。运行客户端无需安装 NSIS。
- 本项目已有内置公钥 [updatekey.h](../src/updatekey.h)。发布私钥由 [Windows DPAPI](https://learn.microsoft.com/en-us/dotnet/api/system.security.cryptography.protecteddata) 按当前 Windows 用户保护，保存在 `%USERPROFILE%\.smartremote-release\update.key.dpapi`。请保留原发布电脑和 Windows 用户资料的安全备份。仅复制加密文件到另一台电脑不能保证可恢复。失去原密钥后，已安装的旧客户端无法验证新密钥签出的更新，需要通过可信渠道手动重装。
- 普通贡献者使用 `.\build.ps1` 或 `.\build.ps1 -Package`，不需要发布密钥。只有独立发行的全新项目才需要在首次构建前配置自己的仓库地址与公钥，并用 `Initialize-Key.ps1` 初始化一次。脚本拒绝覆盖已有密钥。
- 签名覆盖清单内部的原始 UTF-8 字节，使用 RSA-3072、PKCS#1 v1.5 和 SHA-256。客户端使用内置公钥，限制 HTTPS 重定向来源，按清单核对文件长度与散列，并在启动安装程序前复核。这个签名用于应用内更新，无法替代 Windows Authenticode 代码签名。

## 验证

`-Installer` 在常规测试后用真实签名清单和两个安装文件模拟网络响应，检测版本、选择包、校验文件、验证取消和拒绝损坏数据。`peerupdate_tests` 覆盖手动直连、手动中继、账号直连、打洞、中继及一次性重连，另启动一个独立测试进程读取重连凭据并传回模拟画面。随后用安装程序的隔离模式在 `build` 内验证全新安装、错误运行库拒绝、客户端替换、覆盖修复与自检。隔离模式跳过写入 Windows 卸载列表和创建快捷方式。

保留安装程序的 `/S /RESUME` 入口。被控端核对签名与更新包后，以普通权限启动安装程序，完成自检和替换后用 `--standard --resume-update` 启动客户端。安装器不接收对方指定的路径、命令或连接凭据。运行库相同的补丁允许另一个托盘实例继续运行，完整安装仍须等待所有实例退出。`/S /STAGEONLY /RESUME` 用独立的实例标记测试该分支，跳过注册表、快捷方式和自动启动。

先升级账号服务器，再发布 v0.8.2 客户端。使用登录恢复时无需更改数据库或证书。发布验收还需在两台测试电脑验证正式安装目录、首次升级、全屏重连和断开后再次呼叫。首次从旧版直连升级的限制见[远程更新被控端](../README.md#远程更新被控端)。

发布后可在已配置 Qt 和编译器运行环境的 PowerShell 中执行以下命令。该测试用模拟的旧版本检查正式渠道，下载并验证小包，再以当前版本确认不重复更新，全程不运行下载的安装程序。

```powershell
$env:SR_TEST_PUBLIC_VERSION = (Get-Content .\build\version.txt -Raw).Trim()
# 可选。使用旧版签名清单触发自动检查，运行库相同时下载补丁，不同时下载完整包。
# $env:SR_TEST_PREVIOUS_MANIFEST = (Resolve-Path .\dist\v1.1.0\SmartRemote-Windows-x64.json).Path
$env:SR_TEST_REQUIRE_PRIMARY = '1'
.\build\update_tests.exe publicRelease
Remove-Item Env:SR_TEST_REQUIRE_PRIMARY
$env:SR_TEST_FORCE_BACKUP = '1'
.\build\update_tests.exe publicRelease
Remove-Item Env:SR_TEST_FORCE_BACKUP
Remove-Item Env:SR_TEST_PUBLIC_VERSION
Remove-Item Env:SR_TEST_PREVIOUS_MANIFEST -ErrorAction SilentlyContinue
```

第二次测试仅在测试进程内模拟主源超时，再从 GitHub 实际下载。发布脚本的离线回归测试为 `.\release\Test-DualPublish.ps1`，Linux 存储测试为 `python3 -B deploy/updates/test_store.py`（普通用户）。

Android 在 `apps/android` 下运行 `.\gradlew.bat :app:testDebugUnitTest --rerun-tasks`。设置 `SR_TEST_ANDROID_MANIFEST` 指向与 APK 同目录的签名清单可验证本地构建。设置 `SR_TEST_ANDROID_LIVE=1` 验证公网主源，设置 `SR_TEST_ANDROID_BACKUP=1` 从主源取得签名清单后模拟 APK 请求中断，验证 GitHub 实际下载。设置 `SR_TEST_ANDROID_GITHUB=1` 则模拟整个主源不可用，直接从 GitHub 发现版本、验签并下载 APK。

首次公开安装前，建议另在干净的 Windows 10 / 11 x64 电脑及 Android 真机上验证覆盖安装、旧设置保留、安装权限、取消操作及受限网络下的行为。没有互联网访问能力的机器可通过 U 盘获取离线安装包。
