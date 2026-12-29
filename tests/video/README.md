# Windows 视频编码与弱网对照

Windows 主控和被控在启动、托盘、等待授权、远控与断开后的占用见[分阶段内存对照](Memory.md)。

后续测试详见[静止画面补清](Static.md)、[弱网自适应码率](Adaptive.md)、[画面内容自适应与文字增强](Detail.md)、[网络恢复升档](Recovery.md)、[GPU 加速与渲染](GPU.md)、[弱网丢包、抖动与停顿](Loss.md)、[键鼠控制与视频分离](Control.md)、[画面过期与操作回显](Feedback.md)和[独立视频传输与前向纠错](Fec.md)。

本轮关注两个问题。同尺寸切档是否还会重建 H.264 编码器，以及周期关键帧会让接收端等待多久。保留 SR/2、帧确认语义及原来的按帧计数的 GOP。没有通过丢弃已编码的参考帧来缩短排队。

## 本机结果

Windows 11、Qt 6.9.1、MinGW 13.1、Qt 随附的 FFmpeg 运行库。基线为 `e7fa297857453773e1b96cf700d13f3e3d99131a`。本机基线硬编由 FFmpeg 调用 NVIDIA H.264 MFT，新版优先直接使用 Windows MFT。软件组用 Windows CPU H.264。原始记录见[优化前](results/before.csv)和[优化后](results/after.csv)。

### TLS 动态限速

[bandwidthStep](../ui_tests.cpp) 使用同一新版二进制，先把两个回退开关都置 1，再恢复默认设置。两端通过本地 TCP 转发 TLS 密文。主机从 1080p60、12 Mbps 开始，开启自动降档，代码画面按墙钟时间滚动。前 3 秒主机到接收方限速 16 Mbps，随后 15 秒限速 4 Mbps。按 2 ms 定时转发，最多积累 10 ms 的发送额度。反向确认不限速。每组 3 轮，详见[原始结果](results/step.csv)。

| 限速后指标 | 原策略 | 新策略 |
| --- | ---: | ---: |
| 平均收帧率中位数 | 22.8 fps | 36.9 fps |
| 收帧间隔 P95 的中位数 | 93 ms | 60 ms |
| 每轮最长收帧间隔 | 763 / 1161 / 1321 ms | 240 / 245 / 241 ms |
| 超过 250 ms 的间隔合计 | 24 | 0 |
| 每轮最大帧的中位数 | 579538 B | 115024 B |
| 收到的视频负载中位数 | 3.55 Mbps | 3.32 Mbps |

六次连接都维持到测试结束。以上间隔按收到完整帧的时间计算。限速后的第一帧会与前一帧计算间隔，最后一帧至测试结束的空闲时间不计入。此处有真实的线程调度、加密传输、解码与确认反馈，输入画面为合成内容，未注入额外往返延迟或丢包。

原策略第二轮的采样目标一直为 12 Mbps。新版三轮都曾降至 3.6 Mbps，结束时分别为 6、6 和 9 Mbps。自动档位随反馈不同，因而这里衡量两项优化与现有自适应策略的合并效果。持续弱网下是否反复升降档需长测。

### 连续切档

对同一份 1080p 滚动代码画面连续编码和解码，每轮从 12 Mbps、60 fps 开始。下表为三个起始位置的中位数。耗时包括像素转换与编码器初始化或调参，单位为毫秒。大小只统计切档后第一帧，单位为字节。

| 编码 | 切档 Mbps | 耗时 前 → 后 | 大小 前 → 后 | 该段编码输出 Mbps 前 → 后 |
| --- | --- | ---: | ---: | ---: |
| 硬编 | 12 → 9 | 124.91 → 3.47 | 298471 → 1756 | 8.52 → 8.04 |
| 硬编 | 9 → 3.6，降至 45 fps | 131.45 → 3.36 | 196644 → 2351 | 3.58 → 3.09 |
| 硬编 | 3.6 → 12，恢复 60 fps | 140.12 → 4.84 | 334845 → 46196 | 11.97 → 10.21 |
| CPU | 12 → 9 | 21.37 → 3.94 | 360984 → 28788 | 9.03 → 9.83 |
| CPU | 9 → 3.6，降至 45 fps | 21.06 → 3.46 | 335753 → 12121 | 3.73 → 3.32 |
| CPU | 3.6 → 12，恢复 60 fps | 20.74 → 3.60 | 354527 → 10683 | 12.65 → 12.64 |

两组共 18 个切档点，切档首帧为 IDR 的次数从 18 变成 0。新版记录到 18 次动态调参、0 次拒绝和 0 次切档重建。每轮初始启动单独统计。另一项混合硬编、CPU、JPEG 的回归测试用同一新版二进制开关优化，H.264 启动从 9 次降为 3 次，余下 6 次在原流内生效。

### 周期大帧与文字误差

每组额外从空编码器开始，以固定档持续编码 13 秒，三轮各 6 个周期 IDR。使用实际输出大小模拟理想的单向 FIFO 链路。峰值及最长间隔均取每轮最大值的中位数，超时次数合计三轮。首帧序列化耗时与后续帧间隔分开统计。

| 硬编场景 | 首帧后最大帧 B | 最长收帧间隔 ms | 超过 250 ms | 实际视频 Mbps | 文字亮度 MAE ↓ |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1080p45，目标 3.6 Mbps，链路 4 Mbps | 426149 → 109297 | 852.30 → 222.21 | 18 → 0 | 3.59 → 3.11 | 23.74 → 25.91 |
| 720p30，目标 1.8 Mbps，链路 2 Mbps | 240474 → 55498 | 961.90 → 241.52 | 18 → 0 | 1.79 → 1.48 | 52.85 → 54.03 |

- 两档超过 150 ms 的间隔各有 18 次，优化前后次数相同。峰值明显减小，周期停顿仍在。
- 相同目标下，新版实际用的码率较低。1080p45 的首帧文字误差从 28.62 升到 36.04。初始 12 Mbps 的第一帧也从 24.03 升到 36.93。静止桌面若只发一帧，尤其需要检查小字清晰度。此处没有证明同码率画质提升。
- CPU 的周期峰值仍大。9 → 3.6 Mbps 后模拟最长间隔从 763.23 升到 806.95 ms。保留参考帧也会改变周期 IDR 在各段内出现的位置。不能用切档首帧变小推断整段一定更流畅。

### TLS 回环与延迟确认

以下使用同一新版二进制，分别关闭和开启两项优化。移动色块走真实媒体线程、TLS 和解码确认。每档预热 1 秒后计时 10 秒，单次结果用于检查吞吐。

| 档位 | 收帧 fps 前 → 后 | 收帧间隔 P95 ms 前 → 后 | 最大帧 B 前 → 后 |
| --- | ---: | ---: | ---: |
| 1080p60 | 59.99 → 60.00 | 17.86 → 19.50 | 110118 → 69563 |
| 1440p60 | 59.90 → 60.00 | 18.23 → 19.08 | 78955 → 60985 |
| 1080p120 | 119.99 → 120.00 | 10.09 → 9.26 | 146620 → 107126 |

另用新版在本地 TCP 中继上让接收端延后 105–215 ms 确认，15 秒 CPU 测试记录 28 fps，最低 1080p，收到 1500/1500 个音频包。该项仅做回归。以上测试均未采集物理屏幕，也未测量屏幕真正显示时间、真实公网丢包或 Android 真机。

## 复现方法

在 Windows PowerShell 7 下，安装 Consolas 并确保能读取基线 Git 对象。按本机路径调整 `-QtRoot`、`-FfmpegRoot` 和 `-Compiler`。脚本将旧源文件导出到独立的 `build-video-*` 目录，分别编译和运行同一份 [bench.cpp](bench.cpp)，工作树无需切换分支。传入 `-AfterFirst` 可调换运行顺序。

```powershell
.\tests\video\Compare.ps1
```

- 三轮起始偏移为 0、23、46 像素，16 像素 Consolas，以每秒 270 像素滚动。每个版本编码并解码 6723 帧，检查解码尺寸及是否意外退回 JPEG。切档四段依次为 18、120、315、180 帧。固定档 1080p 和 720p 各为 585、390 帧。
- 每秒取 15 个共同时间点，对原图亮度大于 75 的前景像素计算 8 位亮度绝对误差均值。720p 先平滑放回 1080p。数值越小越好，不能等同于阅读正确率。
- 理想回放每段从空队列开始。第 i 帧完成时间等于上一帧完成时间与计划产生时间的较大值，加上该帧字节数乘以 8 再除以链路 kbps，单位为毫秒。模型不叠加编码耗时、网络往返、协议开销或反馈。只用于比较大帧的影响。
- `starts`、`retunes`、`rejected` 是各段增量。旧版没有计数器，记为 -1。`first_idr` 是从 H.264 数据中解析的标记。`rest_peak_bytes` 包含首帧之后所有类型的帧。`tail_kbps` 覆盖最多最后两秒。

## 回退与诊断

在构建目录运行以下命令。使用与应用相同的 Qt、FFmpeg 和 OpenSSL 运行库。环境变量仅影响之后启动的进程。

```powershell
$env:QT_QPA_PLATFORM = 'offscreen'
$env:QT_QUICK_BACKEND = 'software'
$env:QT_QPA_FONTDIR = "$env:WINDIR\Fonts"
$env:SR_STREAM_BENCHMARK = '1'
$env:SR_STEP_BENCHMARK = '1'
$env:SR_VIDEO_DISABLE_RETUNE = '1'
$env:SR_VIDEO_DISABLE_HRD = '1'
.\ui_tests.exe syntheticThroughput bandwidthStep
$env:SR_VIDEO_DISABLE_RETUNE = $null
$env:SR_VIDEO_DISABLE_HRD = $null
.\ui_tests.exe syntheticThroughput bandwidthStep
$env:SR_RELAY_BENCHMARK = '1'
.\feature_tests.exe relayWithDelayedFeedback
$env:SR_REQUIRE_CPU_H264 = '1'
$env:SR_REQUIRE_LIVE_RATE = '1'
.\video_tests.exe bitrateAndCodecChanges cadenceAndRestart streamAndReconfigure burstBudget
$env:QT_LOGGING_RULES = 'smartremote.video.debug=true'
.\ui_tests.exe simulatedDesktop
```

只在同时具备两种动态调码能力的机器上启用 `SR_REQUIRE_LIVE_RATE`。硬件启动不成功时会继续尝试 FFmpeg 和软件后端。设置 `SR_VIDEO_DISABLE_RETUNE=1` 关闭动态调参并优先走原 FFmpeg 硬编路径。设置 `SR_VIDEO_DISABLE_HRD=1` 恢复原硬件缓冲请求。两个开关都置 1 可对照旧策略。

诊断默认关闭。按同一会话内的帧序号关联采集、发送、接收、解码、场景图纹理提交和 FIFO 确认。场景图未绘制就被替换的画面会记为 `overwrite`。确认仍在解码完成后发出。时间来自各自的单调时钟，跨机器不能直接相减。开启逐帧日志会影响性能。

## 实现边界

- 原生后端按 Windows [异步 MFT 事件](https://learn.microsoft.com/en-us/windows/win32/medfound/asynchronous-mfts)处理硬件输入输出，通过 [H.264 编码器属性](https://learn.microsoft.com/en-us/windows/win32/medfound/h-264-video-encoder)写入并回读平均码率。驱动接受属性仍需用实际输出验证。拒绝变化、分辨率或后端改变时重新起流。新起流要求有可独立解码的首帧。
- 采集调度器决定送帧速度。调帧率时按原标称帧率换算每帧预算，超出原帧率的 0.5–2 倍就重建。GOP 保留为启动帧率的两倍，因此从 60 降至 45 fps 后，120 帧在连续送帧时约为 2.67 秒。
- [H.264 的缓冲大小以字节计](https://learn.microsoft.com/en-us/windows/win32/codecapi/avenccommonbuffersize-property)，[FFmpeg MF 封装](https://www.ffmpeg.org/doxygen/7.1/mfenc_8c_source.html#l00706)会转交缓冲配置。新版以 320 ms 视频预算和 150000 字节中较小者为基础，至少保留两帧平均预算。它是驱动请求，单帧仍可能超出。Windows 软编单独保留默认缓冲。
