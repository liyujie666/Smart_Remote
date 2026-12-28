# Smart Remote Console（可选）

此服务只为本机桌面客户端提供 Windows 物理控制台的锁屏、连接和会话连续性状态。服务不处理密码、画面或网络请求。未安装时，客户端继续使用应用内锁屏检测。新版服务停止、重启或者会话变更会结束已经绑定它的连接。

**当前需要在被控电脑完成 Windows 解锁。** 手机和 Windows 主控会显示暂停提示。普通模式的被控端同时具备新版服务和配套客户端时，由客户端在共享期间启动同目录的 `SmartRemoteDesktopAgent.exe`，只采集当前用户的普通桌面。服务不会启动代理。使用旧服务、未安装服务或处于管理员模式时，继续由客户端采集普通桌面。详见[实现和验证边界](../../docs/windows-console-unlock.md)。

## 构建

在项目根目录使用已生成的 Windows x64 服务文件运行以下命令。

```powershell
powershell.exe -NoProfile -File .\release\console\Package.ps1 -ServiceExe .\build\SmartRemoteConsole.exe -OutputDir .\dist\m5-console
```

脚本使用系统自带的 Windows Installer、makecab 和 expand。只构建 `SmartRemoteConsole-<版本>-x64.msi`，回读安装表和摘要，并校验内嵌 EXE 的 SHA-256。构建过程不会启动安装器。脚本不执行 Authenticode 签名。

## 安装与卸载

1. 在 Windows 10/11 x64 电脑上，先核实安装包来源和校验值。双击 MSI，阅读提示后选择“安装”，由本机管理员批准。如果已装旧版本，请先卸载旧版本。
2. 安装程序将唯一的服务文件放在 `%ProgramFiles%\SmartRemoteConsole\`。系统以 `NT AUTHORITY\LocalService` 身份独立运行 `SmartRemoteConsole`，安装时启动，随后开机自动启动。保留客户端中的独立代理文件。启动普通模式客户端后在“关于 Smart Remote”中查看服务状态，在会话信息中检查采集方式。无需更改防火墙或提供 Windows 密码给客户端。
3. 需要移除时，在 Windows 设置的“应用”中找到 **Smart Remote Console**，选择“卸载”。该操作会停止并移除状态服务和服务程序，不会卸载 Smart Remote 客户端。

`Tables.txt` 用 `~` 分隔列，空行分隔表。服务的创建和移除由 Windows Installer 的 [ServiceInstall](https://learn.microsoft.com/en-us/windows/win32/msi/serviceinstall-table) 和 [ServiceControl](https://learn.microsoft.com/en-us/windows/win32/msi/servicecontrol-table) 标准表声明。ServiceControl 的事件值 161 包含安装时启动、卸载时停止和删除。包中没有自定义执行动作。
