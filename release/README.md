# Windows 客户端发布

安装、版本检测和更新均可使用 [GitHub Releases](https://docs.github.com/en/repositories/releasing-projects-on-github/linking-to-releases)。每次发布保留相同的文件名，客户端从最新正式版取清单，下载时锁定用户已确认的版本标签。发布电脑不需要一直在线。

## 日常发布

1. 在根目录的 `CMakeLists.txt` 调高 `project(SmartRemote VERSION ...)` 的三段数字版本，例如从 `0.6.0` 调到 `0.6.1`。客户端、Windows 文件属性和安装包使用同一版本号。更新 [notes.md](notes.md)，使用不超过 2048 个字符的 UTF-8 纯文本，内容会在客户端展示。
2. 审阅改动，提交并推送到 `liyujie666/Smart_Remote` 的 `main` 分支，保持工作区干净。无需自行打标签。
3. 在项目根目录打开 PowerShell，依次执行以下命令。最后一条会公开发布，前两条只处理本地文件。

```powershell
.\build.ps1 -Installer
.\release\Publish.ps1
.\release\Publish.ps1 -Publish
```

构建在 `dist` 写入三个 ZIP、两个 EXE 和签名清单。通过安装测试后，干净的 Git 工作区还会生成本地构建记录 `release-build.json`。预览与发布均核对当前提交和六个文件的 SHA-256。发布脚本另行核对远端 main、最新版本与标签，使用 [GitHub CLI](https://cli.github.com/manual/gh_release_create) 创建最新正式版。GitHub CLI 需要具备该仓库发布权限的登录，可用 `gh auth login` 配置。客户端无需 GitHub 账号或令牌。

脚本先创建草稿，逐个上传并核对 GitHub 返回的 SHA-256，六个文件全部通过才公开。网络中断时保留已构建的文件，直接重跑 `.\release\Publish.ps1 -Publish`。脚本只续传同一提交、说明和文件散列均匹配的草稿，不覆盖已有文件。

若选择手工发布，标签用 `v主版本.次版本.修订号`，将这六个文件一次性附在同一个正式版上，设为 Latest。不要提交或上传构建记录、暂存目录、私钥或任何用户资料。

| 文件 | 用途 |
| --- | --- |
| `SmartRemote-Setup-x64.exe` | 普通用户的[固定下载入口](https://github.com/liyujie666/Smart_Remote/releases/latest/download/SmartRemote-Setup-x64.exe)，含客户端和全部所需运行库。 |
| `SmartRemote-Update-x64.exe` | 运行库一致时替换客户端主程序，含编入主程序的 QML。 |
| `SmartRemote-Windows-x64.json` | 已签名的版本、说明、运行库标识、两个安装文件的大小和 SHA-256。 |
| `SmartRemote-Windows-x64.zip` | 完整便携包。 |
| `SmartRemoteRelay-Windows-x64.zip` | 独立服务端。更新客户端不会更新正在运行的服务端。 |
| `SmartRemote-Source.zip` | 正式发布时从 Git 提交导出的源码。 |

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
.\build\update_tests.exe publicRelease
Remove-Item Env:SR_TEST_PUBLIC_VERSION
```

首次公开安装前，建议另在干净的 Windows 10 / 11 x64 电脑上验证桌面与开始菜单快捷方式、升级后本机资料保留、卸载及受限网络下的行为。没有 GitHub 访问能力的机器可通过 U 盘获取离线安装包。
