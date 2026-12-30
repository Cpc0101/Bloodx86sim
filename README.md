# Bloodx86sim

基于 **Blood 语言**（[`anomalyco/blood`](https://github.com/anomalyco/blood)）开发的 [`x86sim`](https://github.com/x86sim/x86sim)（Linux 上运行 Apple iOS / iPadOS / watchOS / tvOS / visionOS 模拟器）核心引擎与控制面。

项目有两条可独立验证的执行路径。

- **Blood 原生引擎**通过解释器、JIT 和共享 AOT 运行受支持的 ARM64 Mach-O。C 调用方使用生成的 `blood_arm64jit.h` 和 `libblood_arm64jit.so`。动态库已导出 `a64_host_main`，支持独立加载、部分 Darwin 服务、线程、调试和采样。[运行时文档](docs/RUNTIME.md)列出了支持范围。
- **设备控制**通过 Blood CLI 调用 x86Sim 后端，复用其 Darling、翻译器、metal2vulkan、Guest 组件和开发工具。引导设备需要兼容的 Apple Simulator Runtime 和支持 Darling 的 Linux 主机。参见[运行时导入和设备控制](docs/CONTROL.md)及[分块缓存和验收](docs/DEVELOPMENT.md)。

## 先在 Linux 上运行一个应用

安装 Blood 0.0.26、Clang、`ld64.lld`、Python 3.10+、Pillow 和 DejaVu Sans 后，在仓库根目录运行以下命令。

```sh
make ui-demo guest-xctest
B=./target/bloodx86sim
D="$(mktemp -d)"
"$B" app capture target/Tide.app -o "$D/tide.png"
"$B" app tree target/Tide.app --press break
"$B" app test target/TideTests.xctest --host target/Tide.app --junit "$D/tide.xml"
```

示例 Tide 由 ARM64 Objective-C 源码构建，经过 Blood 翻译、CPU 绘制和共享帧输出。可以用 `app serve` 在回环地址交互，或用 `app mcp` 接入自动化工具。运行 `make package-test` 可生成并在仓库外验证 Linux 开发包。

[离线开发指南](docs/APPS.md)提供构建新应用、打包资源和编写测试的方法。访客库实现了 UIKit 和 XCTest 的一部分。完整设备、Apple 框架和 Swift 应用仍需相应的运行时及后端。

## 核心架构

```
Bloodx86sim/
├── workspace.blood              # Blood 0.0.26 多包工作区
├── Makefile                     # 一键 check / test / build / cdylib / bench
├── pkg/
│   ├── a64_core/                # 零能力、零堆分配 ARM64 ISA 解码器、GuestState (896B)、Tier-0 解释器、Mach-O/dyld 解析器
│   ├── x64_jit/                 # 纯 Blood PIC x86-64 汇编器、寄存器钉扎+自循环融合 JIT、W^X MAP_NORESERVE 代码槽、FastDispatch、共享 .baot AOT 镜像、C ABI 导出
│   ├── mem_opt/                 # 自适应空闲/突发 MADV_DONTNEED 回收器、无锁单机 Jetsam 守卫、@derive(std.SoA) 多设备池、零拷贝三缓冲 FrameRing + 8x8 稀疏运动检测
│   └── sim_ctl/                 # x86sim.env & placement 表加载器、RESIDENT_WEIGHT=4 热点块 AOT 规划器、设备型号目录、Darling + mtlvk 隔离启动编排
├── runtime/                    # ELF 宿主、Darwin ABI、映像加载、线程和虚拟文件系统
├── guest/                      # ARM64 Objective-C、Foundation、UIKit、XCTest 等兼容库
├── examples/Tide/              # 示例应用和托管 UI 测试
├── tools/                      # 启动、构建、共享帧、运行时导入、分块 AOT 和分发工具
└── apps/
    └── bloodx86sim/             # 统一原生 CLI 二进制（info / check / pool / plan / bench）
```

## 执行和内存管理

- **指令执行** 会优先查找已有的 AOT 和 JIT 代码。冷块可先由解释器执行，热点块编译为 x86-64 代码。支持的紧循环可以固定寄存器、合并条件分支并直接回跳。
- **共享代码** 使用位置无关的 `.baot` 镜像和只读可执行文件映射。实例可以共享同一文件的代码页。私有 JIT 代码槽分开控制写入和执行权限。
- **空闲回收** 可用 `exec --trim-idle-ms 2000 --stats` 开启。所有访客线程进入等待后，运行时可以回收私有代码及快速分发表的物理页。唤醒后仍可命中共享代码，私有热点可能需要重新编译。
- **多实例** 支持按预算规划设备池、进程内存巡检、systemd 作用域和共享帧环。32 GiB 下的 48 个设备是预算规划示例，实际并发上限取决于应用和运行时工作集。

## 本地微基准

Linux x86-64 云机，Blood 0.0.26。以下吞吐量和扫描时间来自连续五次 `./target/bloodx86sim bench`，报告中位数及最小至最大值。两种执行方式使用同一小型整数循环，不能据此预测 UIKit 应用的速度或整机内存。

| 项目 | 本次测量 |
|---|---|
| 解释器，每轮 1,500,020 条访客指令 | 57 MIPS（41 至 65） |
| 原生 JIT，每轮 300,004,000 条访客指令 | 5,287 MIPS（4,020 至 5,419） |
| JIT 生成代码和提交内存 | 1,340 字节，提交 4 KiB |
| 空闲回收前后实际驻留 | 分发表、私有代码各从 4 KiB 降到 0 KiB |
| 1206×2622 BGRA 帧，8×8 稀疏扫描 | 660 微秒（642 至 759） |
| 基准进程峰值 RSS | 2,128 至 2,224 KiB |
| 单次 `daemon` 巡检的私有内存 | 184 KiB |

可执行文件和动态库分别构建。使用 `stat -c '%s %n' target/{bloodx86sim,arm64host,libblood_arm64jit.so}` 查看当前产物字节数。开发包还包含 ARM64 访客库、工具和示例应用。

## 快速开始

### 1. 安装 Blood 编译器（Linux x86-64 + Clang 16+ + Python 3.10+）

```sh
curl -fsSL https://blood-lang.org/install.sh | sh
export PATH="$HOME/.blood/bin:$PATH"
```

### 2. 检查、运行原生测试、C-ABI 联调与基准测试

```sh
make all      # 检查、原生测试、CLI 和动态库构建、C 接口与 Python 集成测试
make bench    # 运行速度与内存实测基准
```

### 3. CLI 用法

`exec` 由同目录的 `arm64host` 执行，加载受支持的 ARM64 程序。开发机没有 Apple 运行时时也能执行 `make all`，安装 LLVM 的 `ld64.lld` 后可运行包含分卷缓存、动态库和模拟器目录的集成测试。真实设备启动前先用 `check --darling` 检查内核接口。可在隔离的 Linux 虚拟机中用 `make scope-guest-test` 验证真实 systemd 作用域，用 `make darling-guest-test` 验证 Darling 自动加载 Blood 翻译器。[虚拟机测试说明](docs/DEVELOPMENT.md#离线-linux-虚拟机验收)列出了离线依赖和验收边界。


```sh
./target/bloodx86sim info                       # 查看引擎架构与内置设备列表
./target/bloodx86sim check                      # 查看本机工具与 Linux 功能
./target/bloodx86sim check --darling --json     # 自检 Darling 所需的进程内存系统调用
./target/bloodx86sim runtime inspect Demo.simruntime  # 检查本地模拟器运行时，也接受 .dmg
./target/bloodx86sim run-macho --demo           # 直接在 Linux 上以 x86-64 JIT + XNU svc 运行 ARM64 Mach-O
./target/bloodx86sim aot build /tmp/demo.baot   # 构建跨进程 MAP_SHARED 共享 PIC .baot 镜像
./target/bloodx86sim aot inspect /tmp/demo.baot # 以 MAP_SHARED PROT_READ|PROT_EXEC 校验 .baot 镜像
./target/bloodx86sim rss self                   # 查看 Linux /proc/<pid>/statm 共享/私有 RSS 明细
./target/bloodx86sim daemon                     # 运行低内存多设备 Guardian 守护巡检（单进程一次巡检）
./target/bloodx86sim pool 32                    # 计算 32 GiB RAM 下的多开容量与共享 AOT 预算
./target/bloodx86sim boot [--exec] IPHONE-01    # 检查或拉起 Darling + mtlvk + iOS Runtime 隔离实例
./target/bloodx86sim bench                      # 运行 Tier-0 / Tier-1 JIT / MADV_DONTNEED / FrameRing 基准
```