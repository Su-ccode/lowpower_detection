# RK3588 Ubuntu 22.04 部署记录

排查日期为 2026 年 12 月 1 日。目标板为 RK3588 AArch64，Ubuntu 22.04.5，内核 5.10.160，glibc 2.35。

## USB ADB 枚举延迟

板端通过 configfs 的 FunctionFS ADB 功能暴露 USB 设备 `2207:0006`，Windows 设备名为 `rk3xxx`。正常时控制器 `fc000000.usb` 处于 `configured`，Windows 的 WinUSB 状态正常。

实测有一次在开机约 43 秒后才配置成功。上一轮开机超过 163 秒仍为 `addressed`。`usb-adb-watchdog.service` 会重新绑定 UDC 并重启 `adbd`，失败后增加重试间隔。日志确认了卡在 USB 地址分配到配置完成之间，线材、主机端口和板端控制器的具体影响仍待对照验证。

```powershell
adb wait-for-device
adb shell journalctl -b -u usb-adb-watchdog.service --no-pager -o short-monotonic
```

Windows 使用 WinUSB 直连时在 PowerShell 使用 `adb.exe`。在 `usbipd list` 中，`Shared` 表示设备允许共享给 WSL，`Attached` 表示已交给 WSL。

## 二进制和运行库兼容

最初的 WSL 发布包主程序引用 `__isoc23_strtol@GLIBC_2.38`，若干打包库也要求 glibc 2.38。板端加载器在应用初始化前就无法满足这些符号版本。另外，WSL 包里的 FFmpeg 依赖 `libx264.so.161` 与 `libx265.so.188`，板载 FFmpeg 使用 `.163` 与 `.199`。

首次 Jammy 发布版使用板端 GCC 11.4 原生编译以验证 ABI。日常发布改为在 WSL 用 Arm GNU 11.3 交叉编译。FFmpeg 4.4、MPP 和 RKNN 直接复用板端系统库。板端 RGA 用户库为 1.8.1，项目头文件为 1.10.1，因此发布包内使用 RKNN Toolkit2 2.3.0 SDK 的 Linux AArch64 `librga.so` 1.10.1，与头文件配对。

用 Ubuntu Jammy 的 OpenCV 4.5.4 预编译库验证时，混用仓库原有头文件的单独 `cv::Mat(cv::Size, ...)` 探针即可复现段错误。GDB 显示调用端把宽高放在寄存器 `x1` 中，预编译库却把 `x1` 当作指针解引用。最终使用板端原生构建的 OpenCV 库以及该次构建生成的头文件，保持调用 ABI 一致。

## 在 WSL 构建和打包

日常构建从 WSL 仓库根目录执行：

```bash
./build.sh
./package.sh
```

Arm GNU Toolchain 11.3.Rel1 安装在 `/opt/toolchains/`，可用 `TOOLCHAIN_DIR` 指定其他位置。工具链路径变化时，构建脚本会用 CMake 3.24 或更高版本刷新已有缓存。构建目录默认为 `build-jammy/`，发布目录为 `release/lowpower_detection/`。

`thirdparty/rk3588-jammy/dependencies.tar.gz` 保存链接用的板载版本与实板验收过的 OpenCV 头文件、OpenCV 库及 RGA 库。打包只带板端需要补齐的五个共享库。

在目标板解压后运行 `./run.sh --check`，再运行 `./run.sh --mp4-one`。

## 实板验收

- 从最终归档重新解压后，在干净目录运行 `./run.sh --check`，全部动态库可解析。归档只带四个 OpenCV 模块和配套的 `librga.so`。板端 FFmpeg、MPP 和 RKNN 由系统加载器定位。
- `./run.sh --mp4-one` 读入 `640×360@25fps` 样片，初始化三核 NPU。实测出现 `WATCH → ALERT` 和 `ALERT → WATCH`，MPP 保存了本地 MP4。主动发出 SIGINT 后，程序正常退出。
- 用板端 `ffprobe` 检查第一段录像，视频为 H.264、`1280×1080`、`25 fps`、`100 帧`、`4.0 秒`。用 `ffmpeg -xerror` 完整解码通过。
- 一次在 ALERT 期间退出时额外保存了 1 帧片段。完整录像有效，停止阶段处理中的帧可能触发额外片段，后续可单独收敛管道退出时序。

首次原生验证用的发布包大小 10,171,570 字节，SHA-256 为 `4ed1a45bfbd4a15c891c6ccfc0abe8a1556c583ce38195df50693baf51ef2860`。

## WSL 交叉构建复验

使用 Arm GNU 11.3.1 在 WSL 从空构建目录执行 `./build.sh` 和 `./package.sh`。主程序及随包库最高要求 `GLIBC_2.34`。通过 ADB 上传新包，在板端临时目录解压后，`./run.sh --check` 与 `ldd -r` 均通过。`./run.sh --mp4-one` 触发告警并正常退出，首段录像为 H.264、`1280×1080`、`25 fps`、`100 帧`、`4.0 秒`，完整解码通过。

本次 WSL 生成的归档为 `release/lowpower_detection-rk3588.tar.gz`，大小 10,167,235 字节，SHA-256 为 `72ee74579e6b834d2c2ef72c12ecaeaad9212cfc82224294891116883322bdb3`。
