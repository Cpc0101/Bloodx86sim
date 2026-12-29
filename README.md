# Bloodx86sim

基于 **Blood 语言**（[`anomalyco/blood`](https://github.com/anomalyco/blood)）重新开发的超高速、极低内存占用的 [`x86sim`](https://github.com/x86sim/x86sim)（Linux 上运行 Apple iOS / iPadOS / watchOS / tvOS / visionOS 模拟器）核心引擎与控制面。

沿用 **Darling**（Darwin 系统调用层）与 **metal2vulkan**（Metal-on-Vulkan GPU 后端），用纯 Blood 重写两大决定速度与内存上限的核心层：
1. **ARM64 → x86-64 三层翻译执行引擎（`a64_core` + `x64_jit`）**：替代 C++ `libarm64jit` + `dynarmic`（可编译为 `103 KiB` 的 C ABI 动态库 `libblood_arm64jit.so` 与自动生成头文件 `blood_arm64jit.h` 供 Darling 接入）。
2. **多机内存优化与控制面（`mem_opt` + `sim_ctl` + `bloodx86sim`）**：替代 Rust `tools/launcher`（编译产物仅 `359 KiB`，启动 RSS 极低），面向单机 32 GB RAM 并行运行 44–48 台 iPhone 模拟器的极致内存控制。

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
└── apps/
    └── bloodx86sim/             # 统一原生 CLI 二进制（info / check / pool / plan / bench）
```

## 速度极快与低内存的核心设计

### 1. 极致执行速度
- **三层混合执行（Tier-2 Shared AOT → Tier-0 Cold Interp → Tier-1 x86-64 JIT）**：
  - **冷启动不浪费编译时间**：一次性引导块（命中 `< X86SIM_A64_INTERP`，默认 2 次）直接在零分配 Tier-0 解释器执行，不消耗 JIT 编译时间与代码内存。
  - **寄存器钉扎（Register Pinning）与零栈帧叶子块**：`RDI` 直指 `GuestState*`，将热点寄存器 `X0..X3` 钉扎在 `R8..R11`（全部 caller-saved，无需保存 callee-saved 寄存器）。
  - **自循环融合（Self-Loop Fusion）与标志位融合（Flag Fusion）**：`SUBS`/`ADDS`/`ANDS` + `B.cond` 直接编译为原生 x86-64 `sub`/`cmp` + 反向 `jcc rel32`，热循环全程驻留原生 CPU 寄存器，零调度器往返。
  - **O(1) FastDispatch**：`(guest_pc >> 2) ^ (guest_pc >> 16)` 哈希直映表，避免动态树/哈希表查找开销。

### 2. 多实例极致低内存
- **100% 位置无关代码（PIC）+ 共享只读 `.baot` AOT 镜像**：发射的 x86-64 机器码不含任何宿主绝对指针，40+ 台模拟器可共享同一份只读 `.baot` 页面缓存，零 CoW 私有脏页。
- **`MAP_NORESERVE` W^X 代码槽 + 尾页回收**：预留虚拟地址空间不消耗物理 RSS，空闲时 `madvise(MADV_DONTNEED)` 立即归还尾页。
- **256 KiB 可回收 FastDispatch 表**：通过 `prctl(PR_SET_VMA_ANON_NAME)` 标记为 `[anon:bloodx86:fastdispatch]`，设备空闲时整表 `MADV_DONTNEED` 降至 **0 KiB RSS**，唤醒后从共享 `.baot` 无缝重建。
- **自适应防抖 Trimmer + 无锁单机 Jetsam**：启动突发增量（>= 64 MiB）立即触发 `BurstTrim`，周期唤醒采用 2s → 60s 指数退避防抖；支持 Linux KSM（`MADV_MERGEABLE`）跨设备合并匿名脏页；每台设备独立运行无全局锁 Jetsam，保护 `SystemDaemon` / `SpringBoard`。
- **`@derive(std.SoA)` 紧凑数据结构与零拷贝帧环**：多机池采用列式存储提升 L1 命中率；iPhone 16 Pro（1206×2622 BGRA）采用 8×8 稀疏步长运动检测，静止画面零全帧拷贝与编码。

## 实测性能与体积（Linux x86-64, Blood 0.0.26 `--opt 3`）

| 指标 | 实测结果 |
|---|---|
| `bloodx86sim` 统一二进制体积 | **779 KiB** |
| `libblood_arm64jit.so` Darling C-ABI 动态库体积 | **251 KiB**（含自动生成 `blood_arm64jit.h`） |
| 守护进程私有常驻内存（`bloodx86sim daemon`） | **120 KiB**（执行 300M 指令 JIT 后峰值 RSS **1,364 KiB**） |
| Tier-0 冷解释器吞吐（ARM64 `sum(1..100000)`） | **~120–131 MIPS**（0 堆分配，0 代码槽内存） |
| Tier-1 原生 x86-64 JIT 吞吐（自循环融合 + 寄存器钉扎 + SSE2 FP/128 位 NEON） | **~9,500 MIPS（~79× 提速）**，0 堆分配，仅发射 444 B 机器码 |
| 1206×2622 iPhone 16 Pro 稀疏 8×8 画面运动扫描 | **~0.64 ms**（0 堆分配） |
| 32 GiB RAM 理论多开容量（512 MiB 共享 `.baot` + 600 MiB/台预算） | **48 台 iPhone 并发** |

## 快速开始

### 1. 安装 Blood 编译器（Linux x86-64 + Clang 16+）

```sh
curl -fsSL https://blood-lang.org/install.sh | sh
export PATH="$HOME/.blood/bin:$PATH"
```

### 2. 检查、运行原生测试、C-ABI 联调与基准测试

```sh
make all      # check + 23 项原生测试 + 构建 bloodx86sim & libblood_arm64jit.so + C-ABI 实机联调
make bench    # 运行速度与内存实测基准
```

### 3. CLI 用法

```sh
./target/bloodx86sim info                       # 查看引擎架构与内置设备列表
./target/bloodx86sim check                      # 检查宿主机 Linux / KSM / Vulkan / Darling / mtlvk 就绪状态
./target/bloodx86sim run-macho --demo           # 直接在 Linux 上以 x86-64 JIT + XNU svc 运行 ARM64 Mach-O
./target/bloodx86sim aot build /tmp/demo.baot   # 构建跨进程 MAP_SHARED 共享 PIC .baot 镜像
./target/bloodx86sim aot inspect /tmp/demo.baot # 以 MAP_SHARED PROT_READ|PROT_EXEC 校验 .baot 镜像
./target/bloodx86sim rss self                   # 查看 Linux /proc/<pid>/statm 共享/私有 RSS 明细
./target/bloodx86sim daemon                     # 运行低内存多设备 Guardian 守护巡检（单进程仅 ~120 KiB 私有内存）
./target/bloodx86sim pool 32                    # 计算 32 GiB RAM 下的多开容量与共享 AOT 预算
./target/bloodx86sim boot [--exec] IPHONE-01    # 检查或拉起 Darling + mtlvk + iOS Runtime 隔离实例
./target/bloodx86sim bench                      # 运行 Tier-0 / Tier-1 JIT / MADV_DONTNEED / FrameRing 基准
```