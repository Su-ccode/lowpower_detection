# **端侧 AI 工程笔记｜Linux 交叉编译与部署**

## **1. 交叉编译的基本概念**

交叉编译（Cross Compilation）指在一种架构的开发环境中，生成能够在另一种架构上运行的程序。

| 概念                 | 当前项目对应内容               |
| ------------------ | ---------------------- |
| Host（宿主机）          | WSL / x86_64 Linux     |
| Target（目标机）        | RK3588 / AArch64 Linux |
| Toolchain（工具链）     | Arm GNU 11.3.1         |
| Build System（构建系统） | CMake                  |
| Sysroot（目标系统根目录）   | 目标平台的系统头文件及基础库         |
| Artifact（构建产物）     | ARM64 ELF 可执行文件        |
| Deployment（部署）     | 通过 ADB 上传并在板端运行        |

交叉编译不仅需要生成目标 CPU 对应的机器指令，还需要保证系统 ABI、运行库及第三方依赖的兼容性。

## **2. 交叉编译工具链组成**

| 工具      | 作用               |
| ------- | ---------------- |
| gcc     | C 语言编译器          |
| g++     | C++ 编译器          |
| as      | 汇编器              |
| ld      | 链接器              |
| ar      | 静态库归档            |
| strip   | 移除不必要的符号，减少文件体积  |
| readelf | 查看 ELF 文件信息      |
| objdump | 反汇编及目标文件分析       |
| Sysroot | 提供目标平台的系统头文件和基础库 |

当前使用的工具链：

```
arm-gnu-toolchain-11.3.rel1-x86_64-aarch64-none-linux-gnu
```

名称含义：

| 字段        | 含义                |
| --------- | ----------------- |
| 11.3.rel1 | 工具链发布版本           |
| x86_64    | 工具链运行于 x86_64 宿主机 |
| aarch64   | 生成 ARM64 机器指令     |
| none      | 目标三元组中的厂商字段       |
| linux     | 目标操作系统为 Linux     |
| gnu       | 使用 GNU 用户空间 ABI   |

## **3. C/C++ 编译与运行流程**

```mermaid
flowchart LR
    A["源代码（.cpp / .h）<br/>应用程序源码"] --> B["预处理<br/>展开头文件、宏定义和条件编译"] --> C["编译<br/>将 C/C++ 转换为目标架构汇编代码"] --> D["汇编<br/>生成 ARM64 目标文件（.o）"] --> E["链接<br/>解析符号、链接静态库及共享库"] --> F["ELF 可执行文件<br/>生成可部署的 ARM64 程序"] --> G["动态加载<br/>板端加载器加载共享库并完成必要的重定位"] --> H["程序运行<br/>调用 CPU、NPU、RGA、MPP 等硬件资源"]

    classDef step fill:#e8f0fe,stroke:#4285f4,stroke-width:1px,color:#1a1a1a,rx:8,ry:8;
    class A,B,C,D,E,F,G,H step;
```

常用的 GCC 编译参数：

```
# 预处理
g++ -E main.cpp -o main.i

# 编译
g++ -S main.i -o main.s

# 汇编
g++ -c main.s -o main.o

# 链接
g++ main.o -o main
```

交叉编译时，将 `g++` 替换为对应的 ARM64 交叉编译器。

## **4. 静态库与动态库**

| 对比项     | 静态库（.a）       | 动态库（.so）     |
| ------- | ------------- | ------------ |
| 链接方式    | 链接时将所需代码合入程序  | 记录动态依赖及符号引用  |
| 可执行文件体积 | 相对较大          | 相对较小         |
| 运行时依赖   | 不需要对应的静态库文件   | 需要对应的共享库     |
| 库更新     | 通常需要重新链接      | ABI 兼容时可直接替换 |
| 内存共享    | 不同程序通常各自包含库代码 | 多进程可以共享只读代码页 |
| 部署难度    | 相对简单          | 需要管理库路径和版本   |

以 RKNN 为例：

- 编译阶段：通过 `rknn_api.h` 获取函数声明及结构体定义。
- 链接阶段：通过 `librknnrt.so` 解析所需符号并记录动态依赖。
- 运行阶段：由板端动态加载器加载 `librknnrt.so`，通过 Runtime 和驱动调用 NPU。

**头文件解决接口声明问题，库文件提供接口实现，驱动负责与硬件交互。**

## **5. API 与 ABI 兼容性**

| 概念  | 含义         |
| --- | ---------- |
| API | 源码层面的接口规范  |
| ABI | 二进制层面的接口规范 |

ABI 主要涉及 CPU 指令集、函数调用约定、寄存器使用、数据类型大小、结构体内存布局、符号命名及符号版本等。

即使两个库的 API 完全相同，也不代表它们的 ABI 一定兼容。

### **GLIBC 与 GLIBCXX**

| 概念            | 作用               |
| ------------- | ---------------- |
| glibc         | GNU C 标准库        |
| libstdc++     | GNU C++ 标准库      |
| GLIBC_x.x     | glibc 符号版本标识     |
| GLIBCXX_x.x.x | libstdc++ 符号版本标识 |
| CXXABI_x.x    | C++ ABI 相关符号版本标识 |

例如，假设目标板使用 glibc 2.35：

**程序 A**
- 要求 GLIBC_2.34
- glibc 2.35

**程序 B**
- 要求 GLIBC_2.38
- glibc 2.35

仅表示 glibc 符号版本兼容性，不代表所有运行条件均已满足。

常见错误：

```
GLIBC_2.38 not found
GLIBCXX_3.4.30 not found
undefined symbol: xxx
wrong ELF class
Exec format error
```

解决思路：固定交叉编译工具链、匹配目标系统 Sysroot、使用兼容的第三方库，并在实板进行验证。

## **6. Sysroot 与 CMake 交叉编译**

Sysroot 是交叉编译过程中使用的逻辑目标系统根目录，主要用于提供目标平台的系统头文件和库文件，避免错误使用宿主机的 x86 库。

CMake Toolchain File 示例：

```
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(TOOLCHAIN_ROOT "$ENV{TOOLCHAIN_ROOT}")

set(CMAKE_C_COMPILER
    ${TOOLCHAIN_ROOT}/bin/aarch64-none-linux-gnu-gcc)

set(CMAKE_CXX_COMPILER
    ${TOOLCHAIN_ROOT}/bin/aarch64-none-linux-gnu-g++)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
```

| CMake 变量               | 作用          |
| ---------------------- | ----------- |
| CMAKE_SYSTEM_NAME      | 目标操作系统      |
| CMAKE_SYSTEM_PROCESSOR | 目标 CPU 架构   |
| CMAKE_C_COMPILER       | C 编译器路径     |
| CMAKE_CXX_COMPILER     | C++ 编译器路径   |
| CMAKE_SYSROOT          | 指定目标系统根目录   |
| CMAKE_FIND_ROOT_PATH   | 指定目标依赖搜索根目录 |
| CMAKE_TOOLCHAIN_FILE   | 指定交叉编译配置文件  |

构建命令：

```
cmake -S . -B build-jammy \
    -DCMAKE_TOOLCHAIN_FILE=cmake/rk3588-toolchain.cmake

cmake --build build-jammy -j$(nproc)
```

实际工程还需要根据工具链自带的 Sysroot 和第三方依赖路径补充配置。以上是通用示例，并非当前项目构建文件的原文。

## **7. Linux 动态库加载机制**

Linux 程序启动时，由动态加载器根据 ELF 文件中的依赖信息寻找共享库。

需要掌握的核心概念：

| 概念              | 作用                    |
| --------------- | --------------------- |
| DT_NEEDED       | 记录程序需要的共享库            |
| SONAME          | 共享库的逻辑名称，通常包含 ABI 主版本 |
| RPATH           | ELF 中记录的旧式库搜索路径       |
| RUNPATH         | ELF 中记录的库搜索路径         |
| LD_LIBRARY_PATH | 通过环境变量指定库搜索路径         |
| ld.so.cache     | 系统共享库路径缓存             |
| $ORIGIN         | 当前 ELF 文件所在目录         |

在通常的非安全执行模式下，且依赖名称不包含路径时，glibc 动态加载器的搜索顺序可以概括为：

DT_RPATH（不存在 RUNPATH 时）

LD_LIBRARY_PATH

DT_RUNPATH

/etc/ld.so.cache

系统默认库目录

RUNPATH 通常只作用于当前 ELF 对象的直接依赖，不会自动传递给所有间接依赖。

工程中可以使用相对路径设置 RUNPATH：

```
set_target_properties(lowpower_detection PROPERTIES
    INSTALL_RPATH "$ORIGIN/lib"
)
```

这样，当可执行文件旁边存在 `lib/` 目录时，安装后的程序能够在该目录寻找共享库，减少对绝对路径的依赖。

## **8. RK3588 端侧 AI SDK 体系**

```mermaid
flowchart TB
    APP["C++ AI 应用程序<br/>视频检测 · 事件管理 · 录像保存"]

    subgraph USER["用户态软件层"]
        direction LR
        FF["FFmpeg"]
        CV["OpenCV"]
        MPP["MPP"]
        RGA["librga"]
        RKNN["RKNN Runtime"]
        LIBC["glibc / libstdc++"]
    end

    subgraph KERNEL["Linux 内核层"]
        direction LR
        SYS["系统调用 / 内存管理"]
        VD["视频编解码驱动"]
        RD["RGA Driver"]
        ND["RKNPU Driver"]
    end

    subgraph HW["RK3588 硬件层"]
        direction LR
        CPU["CPU"]
        VPU["VPU"]
        R["RGA"]
        NPU["NPU"]
    end

    APP --> FF & CV & MPP & RGA & RKNN & LIBC

    FF --> SYS
    CV --> SYS
    LIBC --> SYS
    MPP --> VD
    RGA --> RD
    RKNN --> ND

    SYS --> CPU
    VD --> VPU
    RD --> R
    ND --> NPU

    classDef app fill:#dbeafe,stroke:#60a5fa,color:#1e3a5f
    classDef lib fill:#dcfce7,stroke:#86c99c,color:#14532d
    classDef driver fill:#fef3c7,stroke:#d6b45c,color:#713f12
    classDef hardware fill:#e0e7ff,stroke:#818cf8,color:#312e81

    class APP app
    class FF,CV,MPP,RGA,RKNN,LIBC lib
    class SYS,VD,RD,ND driver
    class CPU,VPU,R,NPU hardware

```

需要区分两套工具链：

| 工具链               | 输入        | 输出         |
| ----------------- | --------- | ---------- |
| RKNN-Toolkit2     | ONNX 等模型  | RKNN 模型文件  |
| Arm GNU Toolchain | C/C++ 源代码 | ARM64 应用程序 |

模型转换与应用程序交叉编译是相互独立的过程，最终在板端结合运行。

## **9. 工具链与依赖管理**

工程管理原则：**工具链公共化、依赖版本项目化、构建自动化、环境可复现。**

推荐目录结构：

```
/opt/toolchains/
└── arm-gnu-toolchain-11.3.rel1-.../

lowpower_detection/
├── cmake/
│   └── rk3588-toolchain.cmake
├── thirdparty/
│   └── rk3588-jammy/
│       └── dependencies.tar.gz
├── src/
├── include/
├── docs/
├── build-jammy/
├── release/
├── CMakeLists.txt
├── build.sh
├── package.sh
└── run.sh
```

工具链统一存放在公共目录，方便多个项目复用；每个项目独立管理工具链版本、目标平台依赖、构建配置及校验信息。

工具链搜索优先级建议：

```
环境变量显式指定
    ↓
公共工具链目录
    ↓
用户级缓存目录
    ↓
自动下载并校验 SHA-256
```

## **10. 编译依赖与运行依赖**

编译阶段需要头文件及参与链接的库文件，运行阶段不需要头文件，只需要程序实际依赖的运行环境。

当前多路视频系统的依赖管理：

| 依赖           | 编译链接 | 随包发布 | 板端提供 |
| ------------ | ---- | ---- | ---- |
| OpenCV       | ✓    | ✓    | —    |
| RGA          | ✓    | ✓    | —    |
| FFmpeg       | ✓    | —    | ✓    |
| MPP          | ✓    | —    | ✓    |
| RKNN Runtime | ✓    | —    | ✓    |
| glibc        | ✓    | —    | ✓    |
| libstdc++    | ✓    | —    | ✓    |

发布包尽量利用板端已有的系统库，只补充缺失或需要固定版本的第三方库，从而降低发布包体积和部署成本。

但需要注意板端系统镜像、驱动及运行库的版本兼容性。

## **11. 常用排查命令**

| 命令                | 用途               |
| ----------------- | ---------------- |
| `uname -m`        | 查看当前系统 CPU 架构    |
| `file app`        | 查看可执行文件架构        |
| `readelf -h app`  | 查看 ELF 文件头       |
| `readelf -l app`  | 查看程序段及动态加载器      |
| `readelf -d app`  | 查看动态依赖、RUNPATH 等 |
| `readelf -V app`  | 查看符号版本信息         |
| `readelf -Ws app` | 查看符号表            |
| `ldd app`         | 查看动态库解析结果        |
| `ldd -r app`      | 检查重定位及未解析符号      |
| `ldd --version`   | 查看 glibc 版本      |
| `nm -D libxxx.so` | 查看动态库符号          |
| `ldconfig -p`     | 查看系统共享库缓存        |
| `sha256sum app`   | 检查文件完整性          |

动态库加载过程调试：

```
LD_DEBUG=libs ./lowpower_detection
```

注意：`readelf` 可以在 WSL 上直接分析 ARM64 ELF 文件，而 `ldd` 应优先在对应的目标板环境执行。

## **12. 常见部署问题及排查思路**

| 问题                             | 可能原因             | 排查方法            |
| ------------------------------ | ---------------- | --------------- |
| Exec format error              | CPU 架构不匹配        | file、readelf -h |
| No such file or directory      | 文件或 ELF 解释器缺失    | ls、readelf -l   |
| cannot open shared object file | 动态库缺失或路径错误       | ldd、readelf -d  |
| GLIBC not found                | glibc 符号版本不兼容    | readelf -V      |
| GLIBCXX not found              | libstdc++ 版本不兼容  | readelf -V      |
| undefined symbol               | 库版本或符号不匹配        | nm -D、ldd -r    |
| NPU 初始化失败                      | Runtime、驱动或模型不兼容 | RKNN 日志、内核日志    |
| Segmentation fault             | 内存访问异常、ABI 不兼容等  | GDB、Core Dump   |

排查原则：先检查 CPU 架构，再检查 ELF 解释器、动态库、符号及 ABI，最后检查应用程序逻辑与硬件运行环境。

## **13. 当前项目工程实践记录**

**项目：lowpower_detection 多路视频检测系统**

![alt text](image.png)

| 验收项目                | 验收结果 |
| ------------------- | ---- |
| WSL 从空构建目录交叉编译      | 通过   |
| 工具链下载及 SHA-256 校验机制 | 已建立  |
| 自动化构建及打包            | 通过   |
| 干净目录解压部署            | 通过   |
| 动态库依赖检查             | 通过   |
| ldd -r 符号解析检查       | 通过   |
| 三核 NPU 初始化          | 通过   |
| WATCH / ALERT 状态切换  | 通过   |
| MPP 事件录像            | 通过   |
| FFmpeg 完整解码验证       | 通过   |
| SIGINT 正常退出         | 通过   |
| 退出阶段额外单帧录像          | 待优化  |

以上验收结果来自已有项目实验记录，不代表重新进行了一次实板测试。


## **14. 面试问题整理**

**Q1：为什么端侧 AI 应用需要交叉编译？**

因为开发环境与目标平台的 CPU 架构及系统环境不同，需要通过交叉编译工具链生成目标平台的机器指令，同时保证系统 ABI 和运行库兼容。

**Q2：为什么交叉编译成功，板端却无法运行？**

可能是目标架构错误、动态加载器缺失、动态库缺失、GLIBC/GLIBCXX 版本不兼容、符号解析失败或 SDK 与硬件驱动不匹配。可以通过 file、readelf、ldd 等工具逐步定位。

**Q3：Sysroot 有什么作用？**

提供目标平台的系统头文件和基础库，使交叉编译器能够按照目标系统环境完成编译和链接，避免错误使用宿主机依赖。

**Q4：如何保证端侧 AI 项目的构建可复现？**

固定交叉编译器及第三方依赖版本，通过 SHA-256 校验下载内容，使用 CMake Toolchain File 统一编译配置，实现自动化构建和打包，并在干净的目标环境进行验收。

**Q5：你的项目是如何进行交叉编译与部署的？**

在 WSL 环境中使用 Arm GNU 11.3.1 和 CMake 完成 RK3588 C++ 应用的交叉编译，管理 OpenCV、RGA、MPP、FFmpeg、RKNN 等第三方依赖。通过自动化脚本进行构建、打包和部署，检查 ELF 架构、动态库解析及 GLIBC 符号版本兼容性，最终在实板完成 NPU 推理、事件检测、MPP 录像和视频完整性验证。

## **16. 核心知识总结**

- 交叉编译：解决目标平台机器指令与系统环境问题；
- Sysroot：解决目标系统头文件与基础库问题；
- 链接：解决程序符号引用与库依赖问题；
- ABI：解决二进制兼容性问题；
- 动态加载：解决运行时共享库定位及符号解析问题；
- 构建自动化：解决构建效率和环境可复现问题；
- 打包部署：解决应用程序工程交付问题；
- 实板验收：解决实际运行环境中的功能与兼容性验证问题。

**学习要求：** 对于现阶段的端侧 AI 求职规划，不需要深入 GCC 编译器内部实现，而是要做到能够独立搭建交叉编译环境、编写 CMake 配置、管理第三方依赖、排查 ABI 兼容问题，并完成端侧 AI 应用的完整工程交付。