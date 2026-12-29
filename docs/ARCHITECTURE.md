# Bloodx86sim Architecture

## Design Goals

Bloodx86sim re-architects [`x86sim`](https://github.com/x86sim/x86sim) in **Blood** (`anomalyco/blood`) to simultaneously maximize execution speed and minimize per-simulator physical RSS on Linux x86-64 while retaining compatibility with **Darling** (Darwin syscall layer) and **metal2vulkan** (Metal-on-Vulkan GPU).

## Package Boundaries & Capability Isolation

| Package | Capabilities (`caps` / `ffi`) | Responsibility |
|---|---|---|
| `pkg/a64_core` | `caps: []` (pure, zero host access) | 896-byte `@repr(C) @align(128)` `GuestState`, zero-alloc AArch64 decoder, Tier-0 cold-block interpreter, zero-copy Mach-O 64-bit & `dyld_shared_cache` parser |
| `pkg/x64_jit` | `mmap`, `munmap`, `mprotect`, `madvise`, `prctl`, `ioctl`, `@indirect`, `bloodx86_*` | PIC x86-64 assembler, register-pinned & self-loop-fusing ARM64→x86-64 compiler, W^X `MAP_NORESERVE` `CodeSlab`, 256 KiB trimmable `FastDispatch`, `.baot` shared AOT format, 3-tier `JitEngine`, C-ABI `cdylib` exports |
| `pkg/mem_opt` | `mmap`, `munmap`, `madvise`, `prctl`, `sysconf` | Exponential-backoff + burst `AdaptiveTrimmer`, lock-free per-device `Jetsam` guardian + zero-alloc `/proc/<pid>/statm` parser, `@derive(std.SoA)` `DevicePool`, zero-copy triple-buffered `FrameRing` + 8×8 sparse motion detector |
| `pkg/sim_ctl` | Linux monitoring and control plane | `x86sim.env` / `translator.conf` parser, fixed-address Mach-O placement table hasher, `RESIDENT_WEIGHT=4` AOT hot-block planner, isolated per-device Darling & `mtlvk` backend launcher plan |
| `apps/bloodx86sim` | Unified CLI entry | `info`, `check`, `pool`, `plan`, and built-in `bench` suite |

## Key Engineering Tradeoffs

1. **Position-Independent Code (PIC) for Multi-Instance Sharing**
   - Upstream C++ JITs often bake ASLR-sensitive host pointers into translated blocks, forcing per-process relocations that trigger Copy-on-Write (CoW) private pages across 40+ simulators.
   - Bloodx86sim's x86-64 emitter accesses all state relative to `RDI` (`GuestState*`) and guest memory relative to `RSI` after saving the incoming chain context with zero baked host pointers, so a single `.baot` image stays 100% shared and clean in the Linux page cache.
2. **W^X + `MAP_NORESERVE` + Named VMA Trimming**
   - Every executable code slab and `FastDispatch` table is allocated with `MAP_NORESERVE` and named via `prctl(PR_SET_VMA_ANON_NAME)` (`bloodx86:slab`, `bloodx86:fastdispatch`).
   - Idle processes drop the entire `FastDispatch` table and unused slab tails via `madvise(MADV_DONTNEED)` with zero correctness impact (zeroed dispatch entries seamlessly refill from shared `.baot` on wake).
3. **Darling & metal2vulkan Integration Path**
   - `make cdylib` emits `target/libblood_arm64jit.so` plus `target/blood_arm64jit.h` with `bloodx86_key_scheme`, `bloodx86_codegen_version`, and `bloodx86_compute_cache_key`. The cache format and entry points are specific to Bloodx86sim.
   - `sim_ctl.build_backend_plan` isolates `DPREFIX`, `X86SIM_MTLVK_SOCK`, `BLOODX86_AOT_IMAGE`, and `bloodx86sim-<N>.scope` per device with zero host-wide locks on the hot path.
