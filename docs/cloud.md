# Smart Remote 从 Windows 迁到 Linux

面向已有账号库的迁移。服务端包支持 Linux x86-64，客户端仍在两台 Windows 电脑运行。程序包不含私钥或账号。部署由管理员执行，以下命令不会在构建时运行。

| 位置 | 用途 |
| --- | --- |
| 服务器 TCP 45875 | TLS 1.3 登录、设备列表、协助验证码和会话信令 |
| 服务器 UDP 45875 | 协调两端 UDP 打洞 |
| 服务器 TCP 45876 | 直连未成功时转发两端的加密数据 |

客户端先尝试局域网，其次 P2P，最后中继。服务端监听 `0.0.0.0`，客户端填公网地址。仅部署账号与中继服务时，为上表三项配置入站规则，按两端实际来源限制范围。Windows 直连用的 45873 和独立手动中继的 45874 不需要在云端开放。参阅[阿里云轻量应用服务器防火墙](https://help.aliyun.com/zh/simple-application-server/user-guide/manage-the-firewall-of-a-server)，同时检查系统和宝塔的防火墙。

官方云机还单独运行 [HTTPS 更新服务](../deploy/updates/README.md)，使用 TCP 443 分发安装包并保留 TCP 80 供证书验证。常规客户端发布使用 [Publish.ps1](../release/README.md)，不会触发 Hub 停服或升级。自建账号服务器无需安装更新服务。

## 1. 准备运行包

先在服务器用 `uname -m` 核对结果为 `x86_64`。如需自行打包，见[从源码构建](#从源码构建)。登录前通过云控制台核对 SSH 主机指纹。先在云机执行以下命令，若目录已存在，请另选空目录。

```sh
umask 077
mkdir -m 700 ~/smartremote-import
```

从项目根目录的 PowerShell 上传运行包及校验文件。输入你自己的服务器登录地址，格式为 `用户名@主机`，后续步骤沿用同一窗口。也可以通过已验证的 SFTP 会话传到同一目录。

```powershell
$pkg = ".\dist\cloud\SmartRemoteRelay-Linux-x86_64.tar.gz"
$target = Read-Host 'SSH destination (user@host)'
scp $pkg "$pkg.sha256" "${target}:smartremote-import/"
```

在云机核对 SHA-256 与本机 `Get-FileHash $pkg` 的输出相同，然后解压、自检。自检只监听回环，使用临时数据并自行退出。若平台或运行库不兼容，在此处停止，旧服务仍可用。

```sh
cd ~/smartremote-import
sha256sum -c SmartRemoteRelay-Linux-x86_64.tar.gz.sha256 &&
tar -xzf SmartRemoteRelay-Linux-x86_64.tar.gz &&
(cd SmartRemoteRelay && sha256sum -c SHA256SUMS) &&
./SmartRemoteRelay/run --check --signal-port 45875 --port 45876
```

## 2. 迁移现有账号

确认无会话后停止原 Windows 的 SmartRemoteRelay，保留整个旧目录备份。**只向自己的服务器传输下列两个文件**。请勿发送到聊天、代码仓库、工单或网站目录。不要上传旧 JSON、锁文件、客户端的 account.dat 或任何更新签名密钥。

在 Windows 项目根目录中执行以下检查。若使用自定义 `--data`，改成实际目录。进程仍在运行或存在 SQLite 事务文件时先确认停服和数据库恢复状态，不要手工删除事务文件。

```powershell
& {
    $ErrorActionPreference = 'Stop'
    $data = Join-Path $env:LOCALAPPDATA 'SmartRemoteRelay\hub'
    if ($target -notmatch '^[a-zA-Z0-9_][a-zA-Z0-9_.-]*@[a-zA-Z0-9.-]+$') { throw 'Check SSH destination' }
    if (Get-Process SmartRemoteRelay -ErrorAction SilentlyContinue) { throw 'Stop SmartRemoteRelay first' }
    if (Get-ChildItem -LiteralPath $data -Filter 'accounts.sqlite3-*') { throw 'Check SQLite journal/WAL first' }
    scp "$data\identity.pem" "$data\accounts.sqlite3" "${target}:smartremote-import/"
    if ($LASTEXITCODE) { throw 'Transfer failed' }
}
```

在云机执行。只在显示的账号数、设备绑定数及证书指纹与原服务一致时继续。`--verify-data` 不监听端口，检查时在数据目录临时加锁，数据库只读。配置的指纹来自本项目旧校园网证书。

```sh
cd ~/smartremote-import
chmod 600 identity.pem accounts.sqlite3
pin=$(cut -d= -f2 SmartRemoteRelay/hub.env)
./SmartRemoteRelay/run --verify-data --data "$PWD" --require-pin "$pin"
```

## 3. 首次安装为 systemd 服务

仅在全新安装时执行。以下操作创建一个无登录权限的专用系统用户，程序归 root，服务仅对数据目录有写入权限。已有部署请先停服并备份，保留数据目录，单独更换程序目录。不要用原始导入文件覆盖使用中的库。

```sh
cd ~/smartremote-import
(
  set -eu
  test ! -e /opt/smartremote
  sudo test ! -e /var/lib/smartremote
  sudo test ! -e /etc/systemd/system/smartremote-hub.service
  sudo useradd --system --user-group --no-create-home --shell /sbin/nologin smartremote
  sudo install -d -m 0755 /opt/smartremote
  sudo cp -R SmartRemoteRelay/. /opt/smartremote/
  sudo chown -R root:root /opt/smartremote
  sudo chmod -R u=rwX,go=rX /opt/smartremote
  sudo install -d -o smartremote -g smartremote -m 0700 /var/lib/smartremote
  sudo install -o smartremote -g smartremote -m 0600 identity.pem accounts.sqlite3 /var/lib/smartremote/
  sudo -u smartremote /opt/smartremote/run --verify-data --data /var/lib/smartremote --require-pin "$(cut -d= -f2 /opt/smartremote/hub.env)"
  sudo install -m 0644 /opt/smartremote/smartremote-hub.service /etc/systemd/system/
  sudo systemctl daemon-reload
  sudo systemctl enable --now smartremote-hub
)
sudo systemctl status smartremote-hub --no-pager
sudo journalctl -u smartremote-hub -n 30 --no-pager
sudo ss -lntu | grep -E ':(45875|45876)\b'
```

核对服务持续运行，日志指纹正确，出现两条 TCP 和一条 UDP 监听。确认迁移和备份完成后，妥善清理上传目录中的私钥和数据库副本。服务使用 256 MiB 内存上限，适配小规格实例的初始配置，未做容量压测。服务配置采用 [systemd 文件系统隔离](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html) 和专用账号。服务日志、数据库和密钥应限制管理员访问。

`--register-local` 仅允许服务器本机来源注册，公网可登录已有账号。需要新账号时，可通过受信任的 SSH 本地转发 `ssh -N -L 127.0.0.1:49575:127.0.0.1:45875 $target` 临时连到 `127.0.0.1:49575`，使用相同证书指纹注册。完成后退出登录、关闭转发并恢复公网配置。不要在公网打开 `--allow-register`。手动邀请密钥默认未启用。

## 查看 Android 意见反馈

Android 0.3.2-m4 及以上版本可通过已登录的账号连接提交反馈。请使用包含反馈功能的 Hub 构建。登录响应 `welcome` 中的 `feedback: true` 表示支持该功能。原 v0.12.5 标签的源码没有这项功能，单看版本号无法判断。

服务端在原账号库新增 `feedback` 表，不需要新端口。接收方是当前账号服务器的管理员。服务不会转发邮件，也不会在普通设备列表或运行日志中显示正文。

Linux 默认安装目录下，用服务账号只读查看最近 20 条，或按编号查看后续反馈。需要 Python 3.8 以上和标准库 sqlite3。

```sh
sudo -u smartremote python3 /opt/smartremote/feedback.py
sudo -u smartremote python3 /opt/smartremote/feedback.py --after 15 --limit 50
```

Windows 或自定义数据目录请用 `python feedback.py --db "实际数据目录/accounts.sqlite3"`。加 `--json` 逐行输出 JSON。工具显示记录编号、账号、设备身份末 8 位、类别、正文和查询机器本地时间。限制账号库和导出文件的访问，按需备份和管理保留期限。每个账号每分钟最多尝试 12 次，每 24 小时最多新增 10 条，累计 500 条后拒绝新提交，已收内容不会随设备移除自动删除。

## 4. 两端验收与回退

- **先升级账号服务，再升级两端客户端。** 等会话结束，停服并备份程序及数据目录。校验新包后只替换程序目录，保留原有 `/var/lib/smartremote`、证书、账号库、启动参数及防火墙设置。用新包的 `run --version` 核对版本，按第 3 节的 `--verify-data` 命令核对原库和证书指纹再启动服务。无需重新导入旧数据。
- v0.12.0 正常启动会添加 `device_details` 表，保存设备资料和用于同账号重装识别的标识摘要。用兼容客户端登录后，检查设备类型、品牌、型号和系统，以及仅能发起远控的设备没有连接入口。重装应用后，原设备已离线、标识匹配且密码验证通过时可替换旧记录。专属设备号可沿用，旧登录票据失效，单独授权不会转移。未上报标识的历史记录需手动核对。升级 Windows 客户端不会自动升级账号服务。
- v0.10.0 启动时自动添加 `saved_logins` 表。默认从密码登录起 7 天内允许自动登录，可用 `--login-days` 调整为 0–365 天。设为 0 会关闭自动登录并清除已保存的登录记录。升级后先用密码登录，保留默认勾选，从托盘退出程序再启动，核对账号和设备 ID。再选择「退出登录」，重新启动应要求输入密码。
- 服务首次正常启动时自动添加 `device_covers` 表，按账号和设备身份各保存一张最新的 JPEG 壁纸缩略图，单张最多 40 KiB。数据库和备份可能包含个人壁纸，请限制读取权限。只读核验不会修改旧库。已有设备 ID 和授权保持不变。
- 两端使用新版安装包。保留原 Windows 用户和客户端数据。旧配置同时匹配 `10.85.251.230:45875` 与原指纹时，新版首次读取会改用云地址，登录成功或手动保存后才写回。其他自定义地址保留。手动保存回原地址后不会再次自动切换。
- 同账号登录后，核对设备封面。改名后在另一端验证名称和原 ID，退出后再登录验证保留。关闭「设置 → 向同账号设备显示本机壁纸」后，核对另一端切换为默认封面。旧服务器可继续连接，但不能同步封面和改名。旧客户端不会上传壁纸，重新登录时可能用原本机名覆盖新名称。
- 核对更新后的版本、远控画面和设备 ID。断开后再从设备列表呼叫一次。v0.8.0 / v0.8.1 首次通过账号局域网直连升级时需手动重新登录一次。通过账号 P2P 或中继升级时，新版服务器可为已预留的更新房间恢复登录，要求账号服务器配置使用相同 IP。
- 旧 v0.8.0 也可在「设置 → 高级连接 → 自定义服务器」手填 `47.93.200.196:45875`，指纹为 `1dee7d9580829e39dc9f1c0cf0aabe00010493105f673e2b07bdcc5489fc4c82`。核对云机输出后再登录。指纹不符请核查迁入的证书，不要跳过验证。
- 校园网和家庭宽带分别登录并核对原有设备、9 位 ID、控制授权。测试同账号呼叫、协助验证码、拒绝和断开。确认两端会话路径一致。在允许 UDP 的网络观察打洞结果，另在 UDP 受限环境验证自动中继及画面、键鼠。跨网 P2P 取决于两端 NAT 和防火墙，单测或 TCP 测通都不能保证。
- 若需回退，先停止云端服务并禁用自动启动，备份云端数据。已有云端写入时先按停服流程迁回最新一致数据。恢复旧 Windows 服务后，两端手动保存原地址及原指纹。两端服务不要并行写入各自的库。

## 从源码构建

本地构建使用 Ubuntu 22.04 x86-64、Qt 6.9.3 官方 gcc_64 套件（含 ICU）、CMake 3.24+、Ninja、G++、OpenSSL 3 开发包和 Python 3.8+。在 Linux 源码根目录执行，路径按本机调整。构建目录使用 Linux 文件系统。无需在轻量服务器编译。

```sh
bash deploy/linux/build.sh "$HOME/Qt/6.9.3/gcc_64" "$HOME/build-smartremote" "$PWD/dist/cloud"
```

打包脚本运行测试并在干净环境复测启动器，只收集运行程序、依赖、许可和配置。双击或直接执行 bin 内文件可能加载主机运行库，请始终使用包内的 `run`。随附的 OpenSSL、Qt 和系统库需要在后续安全更新时重新构建替换。
