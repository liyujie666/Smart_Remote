# Smart Remote Console（可选）

此组件只为本机桌面客户端提供 Windows 物理控制台的锁屏和连接状态。它不提供远程解锁、密码输入、画面采集或网络服务。未安装时，客户端继续使用应用内锁屏检测。安装后若服务停止、数据过期或会话无法核实，客户端会暂停共享。

## 构建

在 Core 根目录使用已生成的 Windows x64 服务文件运行以下命令。

```powershell
powershell.exe -NoProfile -File .\release\console\Package.ps1 -ServiceExe .\build\SmartRemoteConsole.exe -OutputDir .\dist\m5-console
```

脚本使用系统自带的 Windows Installer、makecab 和 expand。只构建 `SmartRemoteConsole-<版本>-x64.msi`，回读安装表和摘要，并校验内嵌 EXE 的 SHA-256。构建过程不会启动安装器。脚本不执行 Authenticode 签名。

## 安装与卸载

1. 在 Windows 10/11 x64 电脑上，先核实安装包来源和校验值。双击 MSI，阅读提示后选择“安装”，由本机管理员批准。如果已装旧版本，请先卸载旧版本。
2. 安装程序将唯一的服务文件放在 `%ProgramFiles%\SmartRemoteConsole\`。系统以 `NT AUTHORITY\LocalService` 身份独立运行 `SmartRemoteConsole`，安装时启动，随后开机自动启动。无需更改防火墙或提供 Windows 密码给客户端。
3. 需要移除时，在 Windows 设置的“应用”中找到 **Smart Remote Console**，选择“卸载”。该操作会停止并移除状态服务和服务程序，不会卸载 Smart Remote 客户端。

`Tables.txt` 用 `~` 分隔列，空行分隔表。服务的创建和移除由 Windows Installer 的 [ServiceInstall](https://learn.microsoft.com/en-us/windows/win32/msi/serviceinstall-table) 和 [ServiceControl](https://learn.microsoft.com/en-us/windows/win32/msi/servicecontrol-table) 标准表声明。ServiceControl 的事件值 161 包含安装时启动、卸载时停止和删除。包中没有自定义执行动作。
