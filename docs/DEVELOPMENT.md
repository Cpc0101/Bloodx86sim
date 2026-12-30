# 开发与验收

## 从 Linux x86-64 构建

工作区固定 Blood 0.0.26。安装 Clang 16+、make 和 Python 3.10+ 后执行 `make all`。非默认安装位置可使用 `make BLOOD="$(command -v blood)" all`。生成文件在 `target/`，原生测试和本地集成测试无需 Apple Runtime。

## ARM64 调试

`python3 tests/debugger.py -v` 覆盖寄存器和内存读写、单步、线程、异常恢复、监视命令和报文重传。安装 `gdb-multiarch` 后还会用 GDB 实际连接。参见[调试和宿主调用](RUNTIME.md#调试和宿主调用)。`make c-test` 验证 x86-64 SysV 调用和备用栈，`python3 tests/standalone.py -k native_callbacks` 验证从宿主进入 ARM64 再返回主程序。

## 离线应用验证

`make app-build-test ui-test guest-xctest package-test` 从源文件构建 ARM64 模拟器应用与测试包，在独立进程中验证元数据、资源权限、画面、控件、前后台、主队列计时、测试选择、跳过、超时和报告，并检查解压后的开发包。需要 LLVM 的 `ld64.lld`、Python Pillow 与 DejaVu Sans。带上游框架的显示测试用 `make ui-display-test` 单独运行。使用方法见[离线开发指南](APPS.md)。

`make codec-test` 用独立实现交叉验证缓冲区编码与解码。若本地已准备 `external/x86sim`，还会编译其中的 LZFSE 参考解码器进行比对。`make guest-foundation-test` 使用 `BX_APP/tests/arm64` 的原始二进制，验证 Objective-C 返回值交接、异常、线程退出、属性表、保护元数据、进程替换和附件归档。

可用 `make offline-test` 串行运行本地引擎、差分、应用和开发包测试。除了常规构建依赖，还要准备 Unicorn 2、FFmpeg 和[压缩库](RUNTIME.md)。`make full-test` 再检查本地上游源码版本、后端、访客框架和两个 Linux 虚拟机。该目标不会下载依赖，需要先准备后文所述的源码、`BX_APP`、后端和 QEMU 环境。单独的 `make darling-codec-test` 使用已检出的 Darling 压缩测试源码，在不修改用例的情况下链接到访客 ABI。

## 自研执行引擎

```sh
B=./target/bloodx86sim
"$B" run-macho --demo --profile target/demo.live
"$B" aot maintain --demo target/demo.live target/demo.baot
"$B" aot maintain --demo target/demo.live target/demo.baot
"$B" aot inspect target/demo.baot
"$B" run-macho --demo --aot target/demo.baot
```

第二次更新应报告 `reused=2`，最后一次运行应打印问候语和 `jit_compiles=0, aot_hits=2`。可将 `--demo` 换成支持的独立 ARM64 Mach-O。当前加载器使用 2 MiB 平坦地址空间，提供有限的 XNU 系统调用，尚不能独立加载完整 UIKit App。

- `.live` 由小端 u64 缓存键和执行过的块地址组成，文件上限 1 MiB。`exec`、`run-macho` 和分片采集按原始顺序记录前 131071 次派发。超过上限后持续统计整个运行过程，给每个不同的 PC 至少保留一次，再按重复次数分配剩余空间。若连不同的 PC 都超过 131071 个，计数器统一递减，淘汰归零的项。此时命中次数和覆盖范围均为近似值。维护命令按命中次数排序，复用同一程序和编译版本的块，剔除未观察到的块，最后原子替换输出。
- **仅使用可信的本地程序和缓存。** `.baot` 包含可执行机器码。版本、布局、边界和内容键检查不提供来源认证。生成器版本变化后需重新采集。
- 共享映射发生调度冲突或空闲回收后，下一次访问用二分查找恢复对应条目。常量分支经调度表校验后直接跳转，保持代码位置无关。运行预算限制跨块跳转次数。既有的块内自循环融合不提供异步抢占。
- C 程序先调用 `blood_thread_enter`，退出前调用 `blood_thread_leave`。可跨线程移交引擎句柄，同一时刻一个调用持有句柄。并行执行使用独立引擎。传入非零 `mem_base_ptr` 时，调用方须保证连续可访问范围覆盖 `mem_len`。基址为零时涉及访存的块回退到解释器。参考 `tests/c_harness/`。

### 验证原生指令路径

`make c-test` 检查线程、发布、访存异常及原生调用接口。`test_exclusive` 在解释器和原生代码间传递单寄存器与成对的独占状态，覆盖 1 至 16 字节、带标签的地址、写保护及失败后再次写入。`test_threads` 让四个独立引擎在同一块对齐的内存上运行 LDADDAL 和独占更新循环。有 CX16 时也验证成对的 128 位更新。

同一任务内，有独占加载的块由调度器持有任务锁执行。与并行快照中任意普通写入竞争时，仅读取旧值无法检测其他核把数据写回原值的情况。外部嵌入者也应在切换 vCPU 或干预相关内存后清空 `CpuLocal.width`。共享 AOT 在执行需要 CMPXCHG16B 的块前检查 CPUID 和宿主地址对齐条件。不满足条件时交给解释器串行执行。

`make differential` 使用 QEMU 对照访客寄存器、内存和浮点状态。`--require-jit` 额外要求每种编码产生原生代码且没有解释器回退。清零组使用与 Blood 同样声明 64 字节块的 Cortex-A76，其他组使用 QEMU 的 max CPU。对本机 QEMU 10 未实现的扩展，使用 `--oracle interp` 比较 Blood 的两个执行路径，另有针对指令结果的单元测试。

```sh
python3 tests/isa.py --samples 32
python3 tests/isa.py --require-jit jit_vectors structures indexed shifts integer_ext boundaries
python3 tests/isa.py --require-jit cache_line mops jit_fp_bits jit_fp_compare
python3 tests/isa.py --require-jit --oracle interp cssc
# 以下两组强制原生执行的命令要求 x86-64 宿主有 CX16
python3 tests/isa.py --require-jit atomics rcpc
python3 tests/isa.py --require-jit --oracle interp rcpc3 lse128
```

浮点代码块以 vCPU 的 FPCR 设置宿主舍入方向，并在退出时恢复调用方的 MXCSR。状态寄存器读写在指令位置生效，包含本块的异常和 NEON 饱和标志。单、双精度运算仍会在需要处理特定 NaN、极小结果、非规格数清零或宿主缺少 FMA3 时回到精确解释路径。半精度的移动、取绝对值、取反和条件选择按位执行。其他半精度运算按支持的编码由解释器执行。

`test_mops` 对 CPY、CPYF、SET 整段执行的结果逐字节核对，检查地址标签、前后向重叠、源和目标分别缺页、主阶段及尾阶段的恢复。每段写入止于当前两个页面中较近的边界。DC ZVA 按 64 字节向下对齐并预检写权限。剩余字节数和异常现场可通过 C 接口的寄存器及退出状态核对。

`tests/standalone.py` 中的 `test_interleaved_pixel_kernel` 运行一个独立 ARM64 Mach-O。它循环处理 2,097,152 个 BGRA 像素，用 Python 逐字节核对结果，并验证采样维护后的 AOT 回放没有临时编译和解释执行。该测试不测量真实设备渲染帧率。

可选的 `make sanitizer-test` 用 Clang 的 AddressSanitizer 和 UndefinedBehaviorSanitizer 检查宿主 C 运行时，并启用泄漏检测。生成文件放在 `target/asan/`。独立测试进程退出时清理自身使用的 Pango 和 Fontconfig 缓存。未对 Blood 产物或动态生成的机器码插桩，跨语言调用关闭函数类型元数据检查。

### 按 dyld 镜像构建

```sh
"$B" aot images "$CACHE"
python3 tools/dyld_aot.py "$CACHE" target/shards -j 4
```

`CACHE` 指向主缓存文件。镜像目录输出依次为虚拟地址、当前文件内偏移和路径，偏移为 `-` 表示需检查子缓存。构建工具优先读取主头声明的分卷，校验各卷 UUID 和首个映射地址。仅在直接传入没有分卷表的缓存文件时，才按数字后缀查找同目录分卷。构建器定位可执行的 `__text`，每 256 KiB 调用一个 Blood 编译任务。编译器、地址或代码内容变化会使对应分块失效。全部完成后替换 `manifest.json`，旧分块保留。查看 `skipped` 了解无法编译的指令字数。

目前按顺序扫描块，未覆盖所有跳入块中间的入口。测试使用构造的主缓存和子缓存，覆盖高虚拟地址、并行构建、单块失效、损坏输入和共享映射执行。C 接口 `bloodx86_engine_load_aot` 每次加载一份可信镜像。真实系统缓存的全量装载、重定位及启动仍需开发验证。

### 持续维护热点分块

`aot cache` 可直接接收 RuntimeRoot、已解包的 .simruntime 或主缓存文件。以下命令使用已导入的 `$ROOT`。不同构建请分开存放采样和分块。

```sh
# 终端一，低优先级运行，等首份 manifest.json 发布后再采样
./target/bloodx86sim aot cache "$ROOT" target/shards --watch-live target/profiles -j 2

# 终端二，先为支持的 Mach-O 采样，再看下一次运行中的 aot_hits
./target/arm64host --runtime-root "$ROOT" --shards target/shards \
  --shard-profile target/profiles/app.live "$PROGRAM"
./target/arm64host --runtime-root "$ROOT" --shards target/shards --stats "$PROGRAM"
```

维护进程每秒检查一次目录中的普通 `.live` 文件，文件名以 `.resident.live` 结尾时按四倍权重计入。可通过 `--limit N` 限制热点入口总数。首次无采样且无目录清单时先发布空索引，采样改变后只编译热点，沿用未变化的分块。每次更新会输出一行 JSON。采样轮换期间目录为空或出现无效采样时，保留上一版清单，修正文件后自动再试。生产者应以原子替换方式发布文件。按 Ctrl+C 停止维护。

## 设备与开发工具

在支持 x86Sim 0.23.0 的 Linux 主机上，可直接指定现有可执行文件。也可运行以下命令下载官方 AppImage，校验固定 SHA-256 后解包。离线时设置 `X86SIM_APPIMAGE` 指向相同版本的本地文件。安装脚本拒绝覆盖已有目录。

```sh
tools/install-backend.sh
export BLOODX86SIM_BACKEND="$HOME/.local/opt/x86sim-0.23.0/AppRun"
make backend-test
"$B" upstream check --no-aot
"$B" runtime list ios
"$B" runtime fetch "$BUILD"
```

默认后端为 PATH 中的 `x86sim`。容器可设置 `X86SIM_DARLING_MODE=nonroot`。从目录中选择兼容的构建号作为 `BUILD`。下载需要访问 Apple 的 devimages-cdn.apple.com、gdmf.apple.com 和 updates.cdn-apple.com。后端检查会报告运行时、图形、音频和 systemd 状态。无 GPU 时可采用上游 CPU 渲染。

```sh
"$B" simctl list devicetypes
"$B" simctl create demo "iPhone 16 Pro"
"$B" simctl boot demo
"$B" upstream --phone demo wait home 240
"$B" simctl install demo ./Example.app
"$B" simctl launch demo org.example.app
"$B" simctl io demo screenshot target/app.png
"$B" simctl shutdown demo
```

这是 simctl 常用命令的适配层。设备名与模型名遵循上游约定。可在 `simctl boot` 前运行 `"$B" check --darling` 检查进程内存接口。开发工具通过 `dev`、`test`、`ax`、`net`、`inspect`、`mcp` 和 `serve` 继承标准流并返回后端状态。其他命令使用 `upstream` 前缀。后端继续使用自己的翻译器。

- `make backend-test` 验证上游设备目录、MCP 初始化与工具发现、回环 Web Hub 页面，不启动设备。
- `python3 tests/device.py` 先检查 Darling 系统调用与后端，任一失败时不创建设备。通过后创建专用设备、启动、等待桌面、验证 PNG 并关闭设备。保留设备目录以供排查。传入 `--app PATH --bundle ID` 可安装并启动应用，`--xctestrun PATH` 可追加测试并输出 JUnit 文件。XCTest 需要兼容的 SDK 和测试框架。

## 离线 Linux 虚拟机验收

两个可选目标在 x86-64 QEMU 的 TCG 模式中启动一次性 initramfs，禁用虚拟网卡，不挂载宿主目录。无需 root、KVM 或 Apple SDK。准备带 initramfs、tmpfs、devtmpfs 和 cgroup v2 内存控制器的 Linux 内核、静态 BusyBox、GNU cpio 和 `qemu-system-x86_64`。主机须为 x86-64，测试脚本会用 ldd 收集当前受信任的 Linux 程序的依赖。

```sh
export BX_KERNEL=/path/to/vmlinuz
export BX_BUSYBOX=/path/to/static/busybox
# QEMU 无法自动定位固件时，设置 BX_BIOS 和 BX_QEMU_DATA
make scope-guest-test
export BX_APP=/path/to/x86sim/app/0.23.0
make darling-guest-test
```

- `scope-guest-test` 使用 1 GiB 内存，依赖本机已安装的 systemd、systemd-run、systemctl 和 dbus-daemon，按 Debian 的路径收集。虚拟机运行 systemd PID 1、D-Bus 及 UID 1000 的用户管理器。通过 CLI 在临时作用域执行 ARM64 程序，对照内核数据检查内存计费、交换上限、冻结与恢复、96 到 128 MiB 的调整和最终回收。不会操作宿主用户服务。
- `darling-guest-test` 使用 4 GiB 内存，临时复制 x86Sim 的 Darling 运行目录，移除副本中的兼容翻译库，以普通用户启动 Darling。由真实 mldr 自动选择 Blood 库，逐项检查结果、退出码、翻译统计和热启动 AOT 命中。需要 Clang 和 ld64.lld。测试还从 `bloodx86sim exec --darling` 启动本地程序，验证由测试生成的双分卷缓存及两份 AOT 分片。覆盖在前缀内及外部挂载点上的 ARM64 程序、半精度、线程信号掩码、进程身份、文件系统和双栈套接字。还会在临时系统中调用 Python CLI，验证自定义分辨率、Tide 共享帧逐字节一致、应用元数据、两项托管界面测试及其 JSON 和 JUnit 报告。需要系统 Python 3.10+ 及标准库。该测试不加载 Apple 模拟器桌面。

## 内存与显示

```sh
"$B" check
"$B" daemon watch 1000 600 "$PID1" "$PID2"
"$B" scope run demo 1024 PROGRAM ARG
"$B" scope status demo
"$B" scope stop demo
```

`watch` 每隔指定毫秒读取各 PID 的私有内存并报告回收建议，进程退出或 PID 被复用时释放槽位。此模式不会执行杀进程操作。`scope run` 在 systemd 用户管理器中创建临时作用域，内存单位为 MiB，禁用交换并自动回收。状态和停止命令从另一个终端运行。对上游设备可使用其 `X86SIM_MEM_MAX` 和 `X86SIM_TOTAL_MEM_MAX`，需要正常工作的 systemd 用户管理器。

```sh
target/simfb publish /demo-ring 640 480 < frames.bgra
target/simfb snapshot /dev/shm/demo-ring > target/latest.bgra
```

发布者独占创建 POSIX 共享内存，使用三槽 SFBR v2 格式并唤醒 futex 等待者。读取器支持 v1–v3，可直接读取已有 simfb 文件，校验序号和尺寸，移除行填充，输出原始 BGRA。当读取器拥有可写权限时，截图和推流会更新 `want_ns`，仅查看元数据不会改变它。发布者退出后保留最后一帧，使用完毕后由创建者移除对应的共享内存文件。不要在读取期间截断文件。
