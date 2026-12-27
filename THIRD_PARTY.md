# Smart Remote 使用的第三方组件

当前 Windows x64 客户端使用动态链接库。下列文件位于程序目录的 `licenses` 子目录。安装版使用 [NSIS 3.13](https://nsis.sourceforge.io/Download) 制作，安装引擎与压缩组件的许可文本见安装目录中的 `licenses/NSIS.txt`。

| 组件 | 当前构建使用的版本与文件 |
| --- | --- |
| Qt | Qt 6.9.1，包含 Qt Core、Gui、Network、QML、Quick、Controls Basic、SVG 及相关插件。`COPYING3.LIB` 和 `COPYING3` 是 LGPLv3 与 GPLv3 文本。 |
| FFmpeg | 使用 Qt 套件提供的 FFmpeg 7.1.1 动态库 `avcodec-61.dll`、`avutil-59.dll`、`swscale-8.dll`、`swresample-5.dll`，未修改。Copyright (c) 2000–2023 the FFmpeg developers。LGPLv2.1 或更高版本，许可文本见 `COPYING.LIB`。 |
| OpenSSL | OpenSSL 3.5.10 的 `libssl-3-x64.dll` 和 `libcrypto-3-x64.dll`，随附 `OpenSSL.txt`。 |
| GCC 和 MinGW-w64 | Qt Tools MinGW 13.1.0 的 C++、GCC、线程运行库。许可文本见 `COPYING.RUNTIME`、`COPYING3`、`COPYING.MinGW-w64-runtime.txt` 和 `COPYING`。 |
| Microsoft VC 运行库 | OpenSSL 使用的 `vcruntime140.dll`。随附 `VC-Runtime.txt`。 |

Qt 模块以独立 DLL 和插件形式部署。可替换为接口兼容的构建。对应版本源码与完整第三方组件说明可从 [Qt 6.9.1 源码目录](https://download.qt.io/archive/qt/6.9/6.9.1/submodules/) 及 [Qt 组件许可清单](https://doc.qt.io/qt-6.9/licenses-used-in-qt.html) 查询。OpenSSL 的项目地址为 [openssl/openssl](https://github.com/openssl/openssl)。

FFmpeg 的来源和各部分声明见 [Qt 6.9 的 FFmpeg 归属与许可清单](https://doc.qt.io/archives/qt-6.9/qtmultimedia-attribution-ffmpeg.html)、[FFmpeg 7.1.1 源码](https://github.com/FFmpeg/FFmpeg/tree/n7.1.1) 和 [FFmpeg 发布说明](https://ffmpeg.org/legal.html)。本项目编译时使用 7.1 开发头文件和导入库，打包时仅从 Qt 的 bin 目录取运行库。

独立服务端包包含账号与中继程序、Qt Core、Qt Network、Qt OpenSSL 插件、OpenSSL、VC 和 MinGW 运行库及配套说明。以上清单对应本次构建，使用其他套件或运行库重新打包时请同步核对版本和随附的许可文件。

## Android M2 内部调试包

Android 端的 [Gradle 依赖](apps/android/app/build.gradle.kts)包括 Kotlin、AndroidX Activity、Lifecycle、Compose 和 Material 3。NDK r30 构建的 `libsmartremote.so` 静态链接 C++ 运行库、[OpenSSL 3.5.10](https://github.com/openssl/openssl/releases/tag/openssl-3.5.10) 和 [OpenH264 2.7.0](https://github.com/cisco/openh264/releases/tag/v2.7.0) 的通用代码与解码器。系统视频解码器无法输出独立关键帧时使用后者。

两个库的原始许可文本随 APK 保存在 `assets/licenses/`，对应 [OpenSSL](apps/android/app/src/main/assets/licenses/OpenSSL.txt) 和 [OpenH264](apps/android/app/src/main/assets/licenses/OpenH264.txt)。源码版本、下载校验和与构建选项分别见 [TLS 构建脚本](apps/android/build-openssl.sh)、[解码器准备脚本](apps/android/prepare-decoder.cmake)及 [JNI 构建文件](bindings/android/CMakeLists.txt)。
