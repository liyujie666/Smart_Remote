# 阿里云更新服务

Windows 和 Android 使用同一个独立的 HTTPS 静态站点。发布机经 SSH 上传，客户端只读下载。账号服务、数据库、账号证书和中继端口均保持独立。日常发版只运行[发布脚本](../../release/README.md)，无需重启任何服务。

## 首次部署或重建

官方云机为 Linux x86-64，具备 systemd、Python 3.6 及以上版本、tar、sha256sum 和普通 SSH 发布账号。首次安装需要 sudo。保留公网 TCP 443 和 80，前者供客户端下载，后者用于验证 IP。Caddy 使用 [Let's Encrypt 短期 IP 证书](https://letsencrypt.org/2026/01/15/6day-and-ip-general-availability)，自动申请并续期。请保持这两个端口可用并监控续期结果。站点没有绑定域名，迁移 IP 时需同步更新 Caddyfile、客户端、发布脚本和下载链接。

1. 从 [Caddy 2.11.9 官方发布页](https://github.com/caddyserver/caddy/releases/tag/v2.11.9) 取得 `caddy_2.11.9_linux_amd64.tar.gz`。安装脚本固定校验该文件的 SHA-256。升级 Caddy 时需重新核对并更新校验值。
2. 将包及本目录下的 `Caddyfile`、`smartremote-updates.service`、`store.py`、`install.sh` 上传到同一个私有临时目录，保持 LF 换行。以以后运行发布脚本所用的 SSH 用户登录，在该目录执行 `bash install.sh`。脚本首次执行时检查端口并创建专用用户，重复执行只重启更新服务。发布脚本会拒绝使用与仓库散列不同的服务器端 `store.py`。
3. 在发布电脑核对证书和响应。首次同步前两个清单返回 404。已有数据时应返回 200。重建时优先恢复 `/srv/smartremote-updates` 的可信备份，包括文件所有权和目录权限。

```powershell
curl.exe -fsSI https://47.93.200.196/smartremote/releases/latest/download/SmartRemote-Windows-x64.json
curl.exe -fsSI https://47.93.200.196/smartremote/releases/latest/download/SmartRemote-Android.json
```

## 文件与权限

| 位置 | 作用 |
| --- | --- |
| `/opt/smartremote-updates` | 由 root 管理的服务程序、配置和校验脚本。日常上传以普通发布用户执行 |
| `/var/lib/smartremote-updates` | 仅服务用户 `sr-updates` 使用的证书和自动续期数据，不进入发布包 |
| `/srv/smartremote-updates/incoming/<摘要>` | 私有上传目录。暂存完成后仅保留库存清单 `inventory.json`，失败时保留待重试文件 |
| `/srv/smartremote-updates/public/smartremote/releases/download/<标签>/` | 不可覆盖的版本目录。Windows 保存两个 EXE 和清单，Android 保存 APK 和清单 |
| `/srv/smartremote-updates/public/smartremote/releases/latest/download/` | Windows 和 Android 独立签名清单，响应为 `Cache-Control: no-store` |

发布机查验清单签名，将文件摘要列表的 SHA-256 经受信 SSH 连接传入。云端只核验清单结构、版本、大小和内容摘要。客户端独立验签。服务器不需要更新签名私钥或 APK 签名密钥。服务以只读权限提供固定格式的 GET 和 HEAD 路径，其他路径返回 404。

同一标签不能用不同二进制重发。恢复旧功能时发一个版本号更高的修复版。不要清除仍可能由主控端请求的 Windows 历史版本。更新服务与中继共享公网出口，当前限制了服务的内存和 CPU，未设置独立带宽上限。需关注大批量更新时的出口流量和中继延迟。

## 检查与停用

```sh
systemctl is-active smartremote-updates smartremote-hub
sudo journalctl -u smartremote-updates -n 30 --no-pager
python3 -B deploy/updates/test_store.py
```

最后一条在 Linux 仓库根目录以普通用户执行，只操作临时目录。需要临时停用时执行 `sudo systemctl stop smartremote-updates`。客户端遇到网络错误会尝试 GitHub。恢复时执行 `sudo systemctl start smartremote-updates` 并复查两个清单及证书。停用更新服务不影响 Hub 进程。
