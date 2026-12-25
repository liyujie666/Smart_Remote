# Smart Remote Linux x86-64 便携服务端的第三方组件

本次使用 [Qt 6.9.3 qtbase](https://download.qt.io/archive/qt/6.9/6.9.3/submodules/) 的 Core、Network、Sql、QSQLITE 和 OpenSSL 后端，以及 Qt 套件的 [ICU 73.2](https://github.com/unicode-org/icu/releases/tag/release-73-2)。Qt 动态库与插件可独立替换。Qt 许可和第三方说明见 [Qt 6.9 模块清单](https://doc.qt.io/qt-6.9/licenses-used-in-qt.html)。系统运行库来自 Ubuntu 22.04，包含 glibc、OpenSSL 3、GCC 运行库、GLib、PCRE、Kerberos、zlib 和 zstd 等。版本与许可文本见包内 `licenses/`，对应 Ubuntu 源码可按包名和版本在 [Ubuntu 源码档案](https://launchpad.net/ubuntu/jammy/+sources) 查询。便携运行库与主机独立，升级需重新打包。
