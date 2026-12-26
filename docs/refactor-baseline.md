# 跨平台重构前的 Windows 基线

2026-12-26 · [架构方案](cross-platform-refactor.md) · [Android 交互原型](android/README.md) · [正式发布流程](../release/README.md)

两版 Windows 客户端已分别完成本机回归。**M0 仍需固定 SR/2 报文样例，并验证两个正式版本之间的双向互通。** 本次没有改动客户端、Hub、构建或发布脚本。

## 工作目录与分支

| 工作目录 | 分支 | 用途 |
| --- | --- | --- |
| `Smart_Remote/` | `main` | Windows 稳定版维护、正式构建与发布。紧急修复从稳定版按需开 `hotfix/*` |
| `Smart_Remote_Core/` | `refactor/core` | M0 行为基线与 M1 核心库拆分。使用此目录自己的 `build/` |

在任一目录执行 `git worktree list` 查看路径，执行 `git status -sb` 核对当前分支。两边共享 Git 历史与标签，各自保留构建缓存。正式发布前按[发布脚本](../release/Publish.ps1)核对干净工作区、构建记录和 GitHub `main` 的提交。

M0、M1 分阶段验收，保留可独立回退的提交。合并后从更新的 `main` 按需创建后续分支。M2–M4 依次使用 `feature/android`、`feature/android-account`、`feature/android-p2p`，M5 使用 `refactor/windows`，M6 按平台创建分支。

## 固定版本与复现

| 角色 | 标签与提交 | 本次构建输入 |
| --- | --- | --- |
| 稳定基线 | `v0.11.0` · `e7aba343544cd0dd4210719ac38ce973890a9b69` | 重构工作树 `4f69485`，与标签的差异仅在 `docs/` |
| 旧版对照 | `v0.10.1` · `deeeb2eb55bd9dd1fc91a89d77f445e9d063bc05` | 对应发布源码包，解压在重构目录的 `build-baseline/v0.10.1/` |

两个标签均已和 GitHub 核对。原目录 `dist/<标签>/` 中每版 6 个文件的 SHA-256 均匹配本地 `release-build.json`，源码 ZIP 与对应标签的 `git archive --format=zip` 逐字节一致。`main` 对 `dist/v0.11.0` 的本地发布预览通过。

环境为 Windows 11 x64（10.0.26300）、Qt 6.9.1、MinGW GCC 13.1.0、CMake 3.30.5、Ninja 1.12.1、OpenSSL 3.5.10、FFmpeg 7.1 系列。使用 Release 配置，`BUILD_TESTING=ON`、`RELAY_ONLY=OFF`，Qt 界面测试使用离屏软件渲染。

复测时在对应版本的源码根目录打开新的 PowerShell 会话，使用[构建脚本](../build.ps1)的默认工具链路径。以下命令仅清除当前进程的 `SR_TEST_*` 测试覆盖项。

```powershell
Get-ChildItem Env: | Where-Object { $_.Name -like "SR_TEST_*" } | ForEach-Object {
    [Environment]::SetEnvironmentVariable($_.Name, $null, "Process")
}
$env:QT_QPA_PLATFORM = "offscreen"
$env:QT_QUICK_BACKEND = "software"
.\build.ps1 -DefaultServer "" -DefaultPin ""
```

## 测试记录

| 本机回归 | v0.11.0 | v0.10.1 |
| --- | --- | --- |
| 默认 Windows 测试 | 14/14（跳过 25 项），136.47 秒 | 14/14（跳过 25 项），122.94 秒 |
| 使用同版发布包补测 | 3/3（跳过 6 项），55.98 秒 | 3/3（跳过 6 项），55.55 秒 |

表中统计 CTest 套件，括号内为 Qt Test 跳过的条目数。补测复用默认 14 套中的 3 套。按 `build.ps1` 配置 Qt、MinGW 和 OpenSSL 的运行环境后，将 `SR_TEST_RELEASE_DIR` 指向原目录下匹配版本的 `dist/<标签>`，运行 `ctest --test-dir build -R "^(update|peerupdate|ui)_tests$" --output-on-failure`。测试读取本地签名清单和更新包，模拟下载与安装，未实际安装。

两版的 `legacyHost`、`legacyViewer`、`version061OnlyNegotiatesVideo`、`version073KeepsDesktopWithoutUpdatePackets` 和局域网、打洞、中继三条回环线路的 `routes` 均通过。v0.11.0 还通过了 `sameAccountAutoControl` 三条线路及 `sameAccountPreferenceAndRevocation`。

每版补测覆盖了默认跳过的 17 个更新相关条目。两轮合并后仍有 8 项未在顶层直接运行，包括在线版本查询、壁纸、显示驱动、4 个原生窗口或托盘检查，以及仅供重启子进程执行的 `resumeChild`。`restart(process)` 和 `restart(accountProcess)` 均从父进程验证了恢复流程。

本机原始记录位于重构目录的 `build-baseline/`，其中 `windows-<标签>.log` 和 `signed-<标签>.log` 为运行摘要，`ctest-<标签>.log` 和 `ctest-signed-<标签>.log` 为明细。日志、旧版源码副本与二进制仅保留在本地。

## M0 待验收

1. 从冻结版本导出合成报文，放入 `tests/interop/`。用 [remote_tests](../tests/remote_tests.cpp) 的 `framing`、`inputs`、`displayLimits` 和 `rejectEarlyAndReadOnlyInput` 对照分片、连续多包、类型与长度边界、授权前输入和仅查看。分开记录解析结果与会话允许的操作。
2. 两个正式版本轮换主控与被控。手动连接逐项记录拒绝、仅查看、允许控制、断开释放。账号连接以被控端为准，v0.10.1 未信任设备需确认，v0.11.0 普通模式默认允许符合条件的同账号首次控制且关闭声音。再测关闭开关、撤销后重连、管理员与验证码协助。参考[授权测试](../tests/account_tests.cpp)。
3. 记录双方版本、实际线路、授权和失败场景。出现越权、互通中断或输入未释放时先定位原因，再进入 M1。M1 需另验核心库独立构建、报文逐字节对照、流控时钟回放和 Windows 回归。

现有回环结果不覆盖真实跨网 NAT、Linux Hub 迁移、Android 真机或其他平台。
