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
├── Makefile                     # 一键 check / test / build / cdylib / c-test / integration / bench
├── pkg/
│   ├── a64_core/                # 零能力、零堆分配 ARM64 ISA 解码器、GuestState (896B)、Tier-0 解释器、Mach-O/dyld 解析器
│   ├── x64_jit/                 # 纯 Blood PIC x86-64 汇编器、寄存器钉扎+宏融合自循环 JIT、3 MiB 环形代码槽+空闲收缩、0.7ms 帧预算限流编译、FastDispatch、共享 .baot AOT 镜像、C ABI 导出
│   ├── mem_opt/                 # 自适应空闲/突发 MADV_DONTNEED 回收器、4 KiB 冷页零游程压缩器、页外位图 ChunkBitmap、无锁单机 Jetsam 守卫、@derive(std.SoA) 多设备池、零拷贝三缓冲 FrameRing + 8x8 稀疏运动检测
│   ├── sim_ctl/                 # x86sim.env & placement 表加载器、RESIDENT_WEIGHT=4 热点块 AOT 规划器、设备型号目录、Darling + mtlvk 隔离启动编排
│   └── android_rt/              # 纯 Blood 轻量级 Android 兼容层（零 QEMU/Docker/KVM）：ZIP+RFC1951 DEFLATE APK 解包、二进制 AXML 解码、ELF64/多 .so 动态重定位加载器、Linux/Bionic svc #0、DEX+Dalvik↔JNIEnv→x64_jit 混合执行、多实例/混合池规划器
├── runtime/                    # ELF 宿主、Darwin ABI、映像加载、线程和虚拟文件系统
├── guest/                      # ARM64 Objective-C、Foundation、UIKit、XCTest 等兼容库
├── examples/Tide/              # 示例应用和托管 UI 测试
├── tools/                      # 启动、构建、共享帧、运行时导入、分块 AOT 和分发工具
└── apps/
    └── bloodx86sim/             # 统一原生 CLI 二进制（info / check / app / pool / android-pool / run-macho / run-elf / run-dex / inspect-apk / run-apk / bench）
```

## 执行和内存管理

- **指令执行（~9.34 GIPS 宏融合自循环）**：优先查找共享 `.baot` AOT 与 JIT 代码；冷块由零堆分配 Tier-0 解释器执行，热点紧循环以预减批计数 + `jcc rel8` 宏融合回跳并钉扎 `X0..X3`，支持 **0.7 ms/帧** 的 UI 帧预算 JIT 限流（`FrameCompileBudget`）。
- **共享代码与 3 MiB 环形槽**：位置无关 `.baot` 镜像跨实例只读共享，零 CoW 私有脏页；私有 JIT 槽默认 3 MiB 环形回收，空闲超时后 `tick_idle_shrink` 自动收缩私有页至 `<= 512 KiB`（可降至 0 物理页）且保留共享 AOT 映射。
- **冷页压缩与空闲回收**：内置 4 KiB 稀疏冷页零游程压缩（`pack_page_4k`，~99× 压缩、0 堆分配）与页外 64 槽位图（`ChunkBitmap`）；`exec --trim-idle-ms 2000 --stats` 回收私有代码与 `FastDispatch` 物理页至 0 KiB。
- **单机多开（iOS + 轻量 Android 混跑）**：支持 `pool` / `android-pool` 内存预算规划、`daemon watch` 进程内存巡检、systemd `scope` 限额和共享帧环。纯 Blood 轻量 Android 原型零 Docker/QEMU/KVM，按 48 MiB 私有预算 + 64 MiB 共享 AOT 规划可在 32 GiB RAM 容纳 600+ 轻量实例或与 iOS 实例同机混跑。

## 快速开始

### 1. 安装 Blood 编译器（Linux x86-64 + Clang 16+ + Python 3.10+）

```sh
curl -fsSL https://blood-lang.org/install.sh | sh
export PATH="$HOME/.blood/bin:$PATH"
```

### 2. 检查、运行原生测试、C-ABI 联调、集成测试与基准测试

```sh
make all      # 检查、原生测试、CLI 和动态库构建、C 接口与 Python 集成测试
make bench    # 运行 Tier-0 / Tier-1 JIT / MADV_DONTNEED / FrameRing / 冷页压缩 / Dalvik VM 基准
```

### 3. CLI 用法

`exec` 由同目录的 `arm64host` 执行，加载受支持的 ARM64 程序。开发机没有 Apple 运行时时也能执行 `make all`，安装 LLVM 的 `ld64.lld` 后可运行包含分卷缓存、动态库和模拟器目录的集成测试。真实设备启动前先用 `check --darling` 检查内核接口。可在隔离的 Linux 虚拟机中用 `make scope-guest-test` 验证真实 systemd 作用域，用 `make darling-guest-test` 验证 Darling 自动加载 Blood 翻译器。[虚拟机测试说明](docs/DEVELOPMENT.md#离线-linux-虚拟机验收)列出了离线依赖和验收边界。


```sh
./target/bloodx86sim info                       # 查看引擎架构与内置设备列表
./target/bloodx86sim check                      # 查看本机工具与 Linux 功能
./target/bloodx86sim check --darling --json     # 自检 Darling 所需的进程内存系统调用
./target/bloodx86sim runtime inspect Demo.simruntime  # 检查本地模拟器运行时，也接受 .dmg
./target/bloodx86sim run-macho --demo           # 直接在 Linux 上以 x86-64 JIT + XNU svc 运行 ARM64 Mach-O
./target/bloodx86sim run-elf --demo             # 直接在 Linux 上以 3 MiB 环形槽 JIT + Linux/Bionic svc 运行 ARM64 Android ELF64
./target/bloodx86sim run-dex --demo             # 直接以零堆分配 Dalvik VM 解析并运行 Android DEX (dex\n035\0)
./target/bloodx86sim inspect-apk --demo         # 解包真实 APK (ZIP+DEFLATE) 并查看 AndroidManifest/DEX 类方法与 ARM64 .so JNI 符号
./target/bloodx86sim run-apk --demo             # 端到端运行真实 APK：DEFLATE 解压 -> classes.dex Dalvik -> JNI -> ARM64 .so 原生 JIT 执行
./target/bloodx86sim studio --listen 0.0.0.0:8080 # 启动低延迟多开 iOS/Android 云控台（支持 .apk / .app.zip / .ipa 上传安装、SSE 实时画面、Darling 诊断）
./target/bloodx86sim aot build /tmp/demo.baot   # 构建跨进程 MAP_SHARED 共享 PIC .baot 镜像
./target/bloodx86sim aot inspect /tmp/demo.baot # 以 MAP_SHARED PROT_READ|PROT_EXEC 校验 .baot 镜像
./target/bloodx86sim rss self                   # 查看 Linux /proc/<pid>/statm 共享/私有 RSS 明细
./target/bloodx86sim daemon                     # 运行低内存多设备 Guardian 守护巡检（单进程一次巡检）
./target/bloodx86sim pool 32                    # 计算 32 GiB RAM 下的 iOS 多开容量与共享 AOT 预算
./target/bloodx86sim android-pool 32 16         # 计算 32 GiB RAM 下纯 Android 及 16 iOS + Android 混合多开密度
./target/bloodx86sim boot [--exec] IPHONE-01    # 检查或拉起 Darling + mtlvk + iOS Runtime 隔离实例
./target/bloodx86sim bench                      # 运行完整速度与低内存基准套件
```