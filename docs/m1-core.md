# M1 独立内核验收

2026-12-26 · `refactor/core` · [架构方案](cross-platform-refactor.md) · [M0 兼容基线](refactor-baseline.md)

**先完成授权修复，再切换 Windows 实现。** `9766b7a` 修复旧资料升级后的授权策略，`0a075f7` 将跨版本撤销检查改为严格断言。两者构成 M1 之前的回退点。旧版删除了撤销设备的身份，升级后采用逐台确认的条件和限制见[迁移回归](refactor-baseline.md#开发版授权迁移回归)。

## 已接入的模块

| 提交 | 核心职责 | Windows 调用位置 |
| --- | --- | --- |
| `a96575d`、`dd2e0b7` | [sr_wire](../sdk/wire/include/sr/wire.h) 解析 SR/2 报头和负载边界，编解码输入、尺寸和授权位，校验音频结构 | [protocol.cpp](../src/protocol.cpp) 处理 Qt 值转换及缓冲区所有权，[audio.cpp](../src/audio.cpp) 复用音频检查 |
| `6ae9d90` | [StreamControl](../sdk/session/stream_control.cpp) 管理码率档位、在途帧、按序确认、发送节奏和积压限制 | M1 由 `src/streamcontrol.cpp` 转换 Qt 尺寸，后续在 [M5](m5-windows.md) 移除该适配器 |
| `23b2118` | [Viewer](../sdk/session/viewer.cpp) 处理连接、等待、观看、断开、控制与声音权限、心跳和解码完成 | [Session](../src/session.cpp) 对接 Qt 连接、信号和扩展事务，[Bridge](../src/bridge.cpp) 将帧编号随异步解码结果带回 |

报文解析返回对接收缓冲区的只读视图。调用方必须在移动或扩容该缓冲区前消费或复制负载。只有完整报文才会推进读取位置。每条连接按顺序处理输入，时间使用外部传入的单调毫秒数。解码编号在本地跨连接递增，过期、重复和乱序完成都不能结算其他画面。报头、帧确认和 ALPN 协商内容未变。

网络、被控端本机授权、文件和更新事务、Qt 界面、设备输入及媒体编解码仍由现有模块承担。`SR_PRODUCT=viewer`、跨语言接口和 Android 应用留待后续阶段。

## 构建与复测

独立核心仅依赖 C++20 标准库，使用 CMake 3.22 或更高版本。每个产品和工具链使用独立构建目录。

```sh
cmake -S . -B build-core -DSR_PRODUCT=core -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-core --parallel
ctest --test-dir build-core --output-on-failure
```

省略产品参数时构建 Windows 桌面版。运行 [build.ps1](../build.ps1) 后可按[互通说明](../tests/interop/README.md)执行 `.\tests\interop\Run-Matrix.ps1 -CandidateBuild .\build`。服务端使用 `-DSR_PRODUCT=hub` 或原参数 `-DRELAY_ONLY=ON`，后者与显式 `desktop`、`core` 冲突时配置失败。签名补测沿用[基线步骤](refactor-baseline.md#测试记录)。

## 本机结果

以 `23b2118` 的程序代码为准。Windows 使用 Qt 6.9.1 与 MinGW 13.1，WSL Ubuntu 22.04 使用 GCC 11.4。Linux 核心用系统 CMake 3.22.1，Hub 使用缓存的 CMake 3.31.6 与 Qt 6.9.3。

| 检查 | 实测结果 |
| --- | --- |
| 独立核心 | Windows 和 Linux 各 3/3。Linux 三个公共头分别通过独立编译，ASan 与 UBSan 联合检查 3/3。关闭测试后只构建两个静态库 |
| 冻结报文 | [97 条](../tests/interop/sr2.txt)分为 56 条完整、4 条待补齐、37 条拒绝。两份发布版与开发版导出内容规范化换行后逐字节相同，每版另通过 118 个报文和状态用例及 6 个旧协议用例 |
| 可控时钟 | [流控测试](../tests/core/stream_tests.cpp)覆盖帧数上限、超时、拥塞恢复及 JPEG 调度。[主控测试](../tests/core/viewer_tests.cpp)覆盖四种授权组合、拒绝、越权、更新重连、心跳、队列上限及过期解码回调 |
| Windows 桌面 | 19/19 套件通过。使用 v0.11.0 本地签名包补测 3/3，覆盖更新和重连 |
| 跨版本 | 逐文件核对两版 Git 导出缓存，复用已编译的发布源码并重建测试。六组有序组合通过。开发版被控时，两个写入版本各验证两种撤销资料，首次和重启后共 8 次呼叫都要求确认 |
| Linux Hub | 两个构建入口各 3/3，含目录、打洞和数据库迁移。冲突与尚未支持的产品选项按预期拒绝 |
| 源码包 | 从干净的 Git 导出按 `build.ps1` 的源码清单压缩。两套归档 188 个文件内容相同，包含 8 个 SDK 文件。解压 Git 归档后独立核心 3/3，解压清单归档后关闭测试重新编译客户端及 Hub 成功 |

默认 Windows 测试和签名补测分别有 25、6 条条件跳过。合并后仍有 8 项未在顶层直接运行，包括在线版本查询、壁纸、显示驱动、四项原生窗口和托盘检查，以及由父进程启动的 `resumeChild`。新核心与双进程互通测试没有跳过。结果限于本机回环和临时资料，未验收真实双机、公网 NAT、UAC 或移动设备。

本地记录位于 `build/m1-entry.log`、`build/m1-windows-qt.log`、`build/m1-signed-qt.log`、`build/m1-matrix/` 和 `build-src-23b2118/`。构建目录和测试二进制不纳入 Git。若需要撤回核心切换，回到 `0a075f7` 并保留现有本机资料，重新运行授权和互通检查。
