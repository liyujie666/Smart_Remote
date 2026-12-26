# 跨平台重构前的 Windows 基线

2026-12-26 · [架构方案](cross-platform-refactor.md) · [Android 交互原型](android/README.md) · [正式发布流程](../release/README.md)

已固定两个 Windows 正式版本的源码与 SR/2 样例，完成本机双进程互通测试。**v0.10.1 升至已发布的 v0.11.0 可能恢复已撤销的控制权限。本分支已增加[迁移保护](#开发版授权迁移回归)。** 见下方 [M0 实测](#m0-报文与跨版本实测)和[复现说明](../tests/interop/README.md)。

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

## M0 报文与跨版本实测

2026-12-26，使用上述 Windows 工具链复测。[测试入口和复现命令](../tests/interop/README.md) · [固定报文](../tests/interop/sr2.txt) · [双进程测试](../tests/interop/interop_tests.cpp)

**双向通信已复现。旧资料升级后存在免确认控制风险。** 以下结果固定了已发布版本的现有行为，授权迁移仍有两项差异需要处理。M0 只增加测试、文档和 `BUILD_TESTING` 下的构建入口。

### 样例与兼容性

- 通过两个完整提交号导出源码，与本机对应正式发布的源码 ZIP 逐字节一致。每次独立编译各版客户端库、Hub 和测试。当前 `refactor/core` 也加入矩阵，仍沿用 v0.11.0 生产代码。
- 三份 SR/2 导出按 LF 规范化后完全一致，覆盖 20 种消息、97 条样例。其中 56 条可以完成分帧，4 条需要更多字节，37 条应在解析报头时拒绝。部分可分帧样例含非法字段或需要授权，单独检验会话层结果。
- 每个构建通过 118 个报文与状态用例，以及 6 个旧协议协商与权限用例。计数均不含 Qt Test 初始化与清理。无 ALPN、`smartremote-display/1`、`smartremote-display/2` 由已有的模拟对端覆盖。两版正式源码之间使用真实的 TLS 协商。
- 反向检查只把样例副本中 `grant.control` 的末字节从 `01` 改为 `00`。测试在初始化时准确报告了期望与实际字节差异。原文件未变，LF 版本的 SHA-256 为 `f0311190a76fd888e56ef2c02eae7ba02ba694aaa8cc2baf659ab45a943535c2`。

### 连接与断开

| 主控 | 被控与临时 Hub | 同账号首次连接，普通模式默认设置 | 观察结果 |
| --- | --- | --- | --- |
| v0.11.0 | v0.10.1 | 先确认，再由被控端允许控制 | 直连、打洞、中继均按预期协商 |
| v0.10.1 | v0.11.0 | 自动允许控制，未授权声音 | 直连、打洞、中继均按预期协商 |

每个方向执行 15 个场景，包括 5 个手动授权组合、6 个同账号或异账号协助线路组合、信任与协助、显式信任资料迁移、撤销资料迁移、撤销后重建会话。另测当前分支分别与两版互换角色，共 6 组有序组合。迁移观察项会在已知差异处输出警告。

成功观看时传输合成 JPEG 和 H.264 画面，主控解码并逐帧确认。仅查看时尝试发送按键、鼠标和释放消息，被控端没有收到输入。获准控制时检查显式释放后的鼠标抬起，以及未主动释放按键就断开后的键盘抬起。用 `NativeInput` 的内存发送回调记录结果。关闭同账号免确认、普通信任切换至管理员模式、已信任设备改走验证码协助时均会重新请求确认。

### 资料迁移的两项已知差异

在新的临时目录里，由写入版本登录测试 Hub，使用该版 `Profiles` 写入显式授权或写入后撤销。读取版本使用同一资料自动登录，验证票据更新，再由同一设备身份发起同账号呼叫。两版均能恢复有效显式信任。撤销观察只检查被控端是否直接授予控制，随即结束连接，不发送画面或输入。

| 资料写入 → 读取 | 撤销后的实测结果 | 解释与处置 |
| --- | --- | --- |
| v0.10.1 → v0.11.0 | **未弹确认，授予控制，声音关闭** | 旧版删除信任项，未留下撤销标记。新版无法据此区分此前已撤销与从未授权的设备，普通模式默认策略生效。需要保持逐台确认时，应在新版被控端接收连接前关闭同账号免确认，并检查保留的显式信任。开发版的处理见下文 |
| v0.11.0 → v0.10.1 | 授权列表接口返回一条记录，实际呼叫仍需确认 | 旧版列出了 `requireConfirmation` 占位记录，但未把它识别为匹配的信任公钥。回退时应分别核实授权列表与实际连接行为 |

依据见两版的 `Profiles::revoke`、`Profiles::grants` 和新版 [Account::canAutoGrant](../src/account.cpp)。相同版本撤销后重建被控会话再连接，两版均要求确认。升级风险与普通混合版本联网是两个独立场景。测试对这两个已知版本组合保留观察记录，不把它们视为迁移安全验收通过。

### 回归与边界

当前分支通过 16/16 个 Windows CTest 套件，其中新增 `sr2_wire_tests` 和 `sr2_interop_tests`。用本地 v0.11.0 签名包复测的 3 个套件也通过。默认和补测分别有 25、6 条 Qt Test 跳过项，范围与前述基线一致。新增测试均无跳过。关闭 `BUILD_TESTING` 后不生成两个新目标。

实测范围限于 Windows 本机回环和发布源码编译的测试进程。未运行两个正式安装版 GUI，未操作真实键鼠、执行 UAC 提权或连接线上 Hub。本节记录 M0 当时的验证范围。Linux Hub 迁移和独立构建的后续结果见 [M1 验收](m1-core.md)。公网 NAT、Android 真机仍待单独验收。

## 开发版授权迁移回归

修复提交 `9766b7a`。在生产代码改动前，先让开发版严格检查旧资料。v0.10.1 写入再撤销时，`profileMigration(revoked)` 实际进入 `Sharing`，期望 `Authorizing`。相同的保留信任样例通过。

旧版撤销后会保留顶层 `grants`，其中可能为空，也可能仍有其他授权。设备身份已经删除，无法重建逐台撤销名单。在没有保存开关的情况下，只要有这个字段，就在本机所有账号默认使用逐台确认。下次正常写入时持久化选择。新安装和从未写过授权记录的资料保留免确认默认值。显式开关和已有的设备公钥、管理员授权、撤销例外保持有效。重新打开全局开关有可能允许旧版已删除记录的设备直接控制。

- 本机账户测试覆盖新建、首次授权与撤销、空授权表、剩余管理员信任、已有开关、异常开关值、换账号、保留凭据和设备身份。
- 两版源码缓存逐文件与固定提交导出包比对。修复后，开发版通过 v0.10.1 和 v0.11.0 两种写入端的资料迁移测试。撤销最后一条记录、保留另一条管理员授权两种情形，在首次读取和重启后都停在确认状态。保留的有效授权和票据续期均正常。
- Windows CTest 16/16，签名包补测 3/3。6 组双进程回环均通过，开发版被控每组 16 个场景，冻结版被控每组 15 个场景。三份 SR/2 样例逐字节相同。原始 v0.11.0 读取 v0.10.1 撤销资料的风险及 v0.10.1 列出占位项的回退行为仍单独警告。
- 本地日志见 `build/migration-before.log`、`build/migration-after.log`、`build/migration-ctest.log`、`build/migration-signed.log` 和 `build/migration-matrix/`。本次未更改正式发布标签、安装版或线上服务。
