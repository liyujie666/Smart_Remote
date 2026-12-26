# M0 互通测试

用同一套测试分别链接两个正式版本的源码。被控端与主控端运行在两个 Windows 进程里，桌面通道使用项目原有的 TLS 和 `Session`。账号用例在被控进程里运行同版本的临时 Hub。正式客户端、线上 Hub、更新密钥和个人账号资料都不参与。

**阅读结果时先看 `profileMigration(revoked)` 的警告。** 两版对撤销的存储方式不同，迁移风险和本次实测见[基线记录](../../docs/refactor-baseline.md)。

## 在 Windows 上复测

在仓库根目录打开 PowerShell，准备[现有构建环境](../../build.ps1)。跨版本脚本需要本地 Git 历史中包含 `deeeb2eb55bd9dd1fc91a89d77f445e9d063bc05` 和 `e7aba343544cd0dd4210719ac38ce973890a9b69`。脚本通过提交号导出源码，在 `build-interop/<运行时间>/` 独立配置和构建，不切换分支。每次运行保留一份新目录。

| 目的 | 从仓库根目录执行 |
| --- | --- |
| 运行现有 Windows 测试和同版回环 | `.\build.ps1` |
| 运行 v0.10.1、v0.11.0 两个方向 | `.\tests\interop\Run-Matrix.ps1` |
| 加入已配置的当前开发版，共六个有序组合 | `.\tests\interop\Run-Matrix.ps1 -CandidateBuild .\build` |
| 只导出两版样例并检查两份输出相同 | `.\tests\interop\Run-Matrix.ps1 -ExportOnly` |

`-CandidateBuild` 使用现有的 Windows Release 构建目录，要求该目录启用了 `BUILD_TESTING`，并使用和冻结版本相同的 Qt 运行环境。它会重建测试目标。可以用 `-QtRoot`、`-Tools`、`-FfmpegRoot`、`-OpenSslBin` 和 `-VcRuntimeBin` 指定本机依赖路径。

普通模式比较每一份导出和仓库中的固定样例，再执行测试。编译失败、版本不符、字节不同、未预期的授权、测试失败、缺少 QtTest 汇总或用例跳过都会使脚本失败。`-ExportOnly` 只比较新导出的文件，不验收当前样例，不会写回仓库。

## 报文文件如何读取

[sr2.txt](sr2.txt) 每行有三个必填字段和一个可选字段，用单个空格分隔。依次为样例名、预期分帧结果、十六进制字节串和十进制补零字节数。`#` 开头的第一行说明格式。先解码十六进制，再追加指定数量的 `00`，由此可以精确重建 4 MiB 帧。只有合成数据，`restart.synthetic` 使用重复的占位字节。

| 样例 | 分帧结果 | 下一层的预期 |
| --- | --- | --- |
| `grant.control` | `Ready` | 处于等待状态时允许控制，声音关闭 |
| `grant.badBits` | `Ready` | 保留位非法，主控拒绝进入观看 |
| `input.down` | `Ready` | 只有获准控制后才能交付输入。授权前和仅查看时应结束异常会话 |
| `short.max` | `NeedMore` | 长度合法但缺少负载，保留缓冲区 |
| `size.frame.high` | `Invalid` | 只收到头部即可拒绝，无需等待超限负载 |

[wire_tests.cpp](wire_tests.cpp) 对有效封包调用发布版 `pack` 和相关字段编码器。错误报头、截断和异常字段由测试构造。每个版本都用自己的 `take` 回放相同文件，校验字段、分片、粘包、缓冲区消费和往返字节。`Ready` 只说明分帧成功。非法输入、显示尺寸、音频索引和未授权消息分别由字段或会话测试判定。

## 互通与日志

- `wire-<版本>.log` 保存报文和会话状态检查，`legacy-<版本>.log` 保存 [remote_tests](../remote_tests.cpp) 中不协商扩展、仅协商视频尺寸、协商桌面但不支持更新等用例。
- `<被控>-host-<主控>-viewer.log` 保存[跨进程测试](interop_tests.cpp)。`manual` 检查拒绝和四种控制、声音组合。`routes` 分别在同账号与异账号协助下验证 LAN、P2P 和中继，检查协商阶段及两端最终线路。`trustAndAssistance` 和 `revokeAndReopen` 检查授权范围和重新打开资料后的行为。
- `profileMigration` 由主控版本的独立进程先写入临时被控资料，随后由被控版本读取。先验证票据续期与显式信任，再用独立资料验证撤销。撤销观察用例一旦确定是否需要确认就停止连接，不发送画面或操作。已知的升级与回退差异以 `QWARN` 标记，应单独评审。
- 进程间通过私有管道传入临时连接参数。图像由测试产生，键鼠事件由 `NativeInput` 转换并写入内存记录器，不调用系统注入。管理员测试只设置会话的权限标志。所有测试端点使用本机回环，无法代替真实双机、物理输入、UAC 或公网 NAT 验收。

后续迁移应先保留这批文件和旧版预期。如果协议有意变更，给新版本增加样例并记录兼容条件，避免通过覆盖旧样例消除回归。
