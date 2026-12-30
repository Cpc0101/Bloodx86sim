# ARM64 Mach-O 运行时

`target/arm64host` 是 Linux 启动器，`target/libblood_arm64jit.so` 导出 `a64_host_main`。二者由 `make cdylib` 构建。运行时直接执行 ARM64 代码。Blood 负责 Mach-O、重定位、指令执行和翻译，`runtime/` 负责宿主内存、线程、文件描述符与 Darwin ABI。无需 Apple SDK 就能运行下文的自建程序。

## 调试和宿主调用

对可信的独立程序，可用 `bloodx86sim exec --backtrace "$PROGRAM"` 在未处理异常时打印全部活动线程、寄存器及符号。回溯检查访客栈范围、帧指针递增关系与代码页权限，最多读取 32 层。没有帧指针、缺少符号或优化后的尾调用都可能使部分帧缺失。

在一个终端执行以下命令，另一个终端用同一用户连接打印的套接字路径。

```sh
d="$(mktemp -d)"
./target/bloodx86sim exec --gdb "$d/guest.sock" "$PROGRAM"
```

```gdb
target remote /替换为打印路径/guest.sock
monitor images
monitor gbt
info threads
stepi
continue
```

`monitor images` 列出已加载 Mach-O 的访客基址和路径。`monitor gbt` 的星号标识当前选择的线程，使用 `thread N` 切换。调试服务只在当前用户的 Unix 套接字接收一个连接。可用 `--profiler NEW.json --sample-us 1000` 单独输出 Speedscope 采样，采样计时不含调试等待。

`runtime/arm64host.h` 提供宿主 API。`bloodx86_arm64host_run` 在访客构造函数执行完毕、进入 main 前调用可选的 `ready`。只在该回调当前线程内使用 `bloodx86_guest_address("_symbol")`、`bloodx86_guest_invoke` 和 `a64_gbt_dump`。调用支持 x0 至 x7 和 d0 至 d7，返回 x0、x1、d0、d1 的位模式。错误需检查返回码。访客退出或无法恢复的异常会中止原始 main。回调返回 0 继续执行，1 至 255 指定退出状态。

宿主 SysV 的 `a64_ncall`、`a64_call_on_stack` 只接受可信的本地函数、参数数组和栈。汇编调用者可用 `a64_tramp_entry`，示例见 `tests/c_harness/test_native_abi.c`。这些接口没有导出给 Mach-O。Blood 使用独立版本的 `.baot`，`x86sim_a64_key_scheme` 和 `x86sim_a64_dyld_patches` 均为 0，不声明上游 `.x86t` 兼容性。

## 空闲回收

`exec --trim-idle-ms 2000 --stats` 在所有访客线程进入等待、持续 2 秒没有新指令调度后回收私有翻译代码和调度表。参数范围 1 至 86,400,000 毫秒，默认关闭。同一段空闲时间只回收一次，借用任务的条件变量等待，不另开计时线程。持续计算、停在调试器或未进入运行时等待的调用不触发回收。适合长时间等待输入的应用。恢复时要重编译私有代码，文件映射的 AOT 可按需重新命中。

`--stats` 的 `idle_trims` 记录回收次数，`measured_trims` 记录能在回收前后都用 `mincore` 采样的次数，`reclaimed_bytes` 累计这些采样中匿名调度表及私有代码的驻留字节减少量。多次回收同一页会重复计数。该值不含文件页缓存，也不能代表整个进程的 RSS 变化。宿主可直接调用 `bloodx86_engine_memory` 获取驻留与容量。调用 `bloodx86_engine_trim_idle` 前应停止使用旧的原生执行快照。返回量按成功通知内核或解除映射的范围计算。晚到的旧编译任务在发布时会按代次丢弃。

## 从一个可重复的程序开始

在仓库根目录执行以下命令。测试程序需要 Clang 和 LLVM 的 Darwin 链接器 `ld64.lld`。

```sh
make build
python3 tests/standalone.py
tmp="$(mktemp -d)"
python3 tests/guest/cache.py "$tmp"
BLOODX86SIM_DYLD_CACHE="$tmp/dyld_sim_shared_cache_arm64" \
BLOODX86SIM_DYLD_TRACE=1 ./target/arm64host "$tmp/cache"
```

最后一个程序从两个缓存分卷分别调用一个 ARM64 函数，返回值正确时退出码为 0。缓存和导出代码由测试现场生成。它可以验证映射、符号查找和执行，也可以用于 AOT 分片测试。Apple 的系统库和框架需要用户另行提供兼容运行时。

已有独立安装的 x86Sim 时，将 `BX_APP` 设为包含 `tests/arm64` 的目录。以下测试读取安装中的原始 Mach-O 与预期输出，不会启动上游 CPU 后端或改写安装目录。

```sh
make upstream-test
make upstream-bench
```

## 本地访客框架

`make guest-compat` 通过 Clang 和 ld64.lld 构建本仓库的 ARM64 动态库。运行 `make guest-test` 可检查 Objective-C 消息、属性、弱引用、自动释放池、异常展开、Block 捕获和释放、主队列、序列化、共享表面与绘图。动态加载时保留 Objective-C 类的非脆弱实例变量布局，类和方法查询入口见 `guest/objc/runtime.h`。Foundation 支持常用容器、文件读写、UTF-8、JSON、二进制和部分 XML plist。归档仅覆盖白名单数据类型，不会根据输入任意实例化类。

`make app-sdk` 进一步构建 UIKit 和 XCTest 兼容库。`app build` 生成独立的 ARM64 可执行文件或测试包。`exec --app` 会检查 Info.plist、Simulator 平台和可执行文件类型。独立模式在执行初始化器前登记包内的元数据和 `Resources/`，通过任务私有文件表只读访问。在 Darling 内不直接读 Linux 命名空间中的资源。交互、截图和测试见[应用指南](APPS.md)。

## 使用已解包的运行时

`./target/bloodx86sim exec --runtime-root "$ROOT" --stats "$PROGRAM"` 使用 `$ROOT/System/Library/Caches/com.apple.dyld/dyld_sim_shared_cache_arm64`。这里的 `ROOT` 是导入器输出的 RuntimeRoot，`PROGRAM` 是 Linux 路径下的 ARM64 Mach-O。该选项也可通过下文的 Darling 入口使用，不能与 `--dyld-cache` 同用。内建服务和缓存均未匹配时，加载器在访客根目录下查找以 `/usr/lib/` 或 `/System/Library/` 开头的安装名，核实规范路径仍在根目录内。此功能不启动 SpringBoard，也不保证 UIKit 或 Swift 框架可用。

## 从私有 Darling 启动

`make darling-stage` 将本地 x86Sim 安装中的 Darling 复制到新的独立目录，并装入本次构建的 Blood 翻译库。需要主机支持 `process_vm_readv` 和 `process_vm_writev`，且当前用户可以运行非 root Darling。使用自己控制的空目录或已初始化的专用数据目录。以下示例只执行指定程序，后续可以复用同一个实例。

```sh
./target/bloodx86sim check --darling
export DPREFIX="$HOME/.bloodx86sim-test"
export STAGE_PREFIX="$PWD/target/darling-blood"
make darling-stage
./target/bloodx86sim exec --darling "$STAGE_PREFIX" --stats "$BX_APP/tests/arm64/hello.sim" one two
# 上面的示例程序会主动返回 7
DARLING_NONROOT=1 "$STAGE_PREFIX/bin/darling" shutdown
```

此入口通过 Darling 的 exec 接口逐项传递参数。它验证安装内的翻译库与当前构建逐字节相同，要求主文件是有执行权限的 ARM64 单架构 Mach-O。更新翻译器后可选择新的 `STAGE_PREFIX` 重新暂存。主文件、`--runtime-root`、`--dyld-cache` 和 `--library-path` 使用 Linux 路径，由启动器转换为访客挂载点下的路径。`--load-dylib` 使用访客安装名。`--aot`、`--shards`、性能采样与调试输出使用 Linux 绝对路径。用 `--dyld-trace` 输出实际加载的映像。启动器不会关闭已有实例。

## 加载与依赖解析

| 接口 | 行为 |
| --- | --- |
| `./target/arm64host IMAGE [ARG ...]` | 保留主程序链接地址，从 `LC_MAIN` 或支持的 ARM64 线程入口执行。 |
| `X86SIM_A64_EXE=/path/to/image` | 由启动器单独提供程序路径，原始参数向量从 `argv[0]` 开始传递。 |
| `X86SIM_A64_GENV_NAME=value` | 覆盖访客环境变量 `NAME`。运行时剔除宿主控制变量，将 `X86SIM_A64_DYLD_*` 转成访客 `DYLD_*`。 |
| `BLOODX86SIM_LIBRARY_PATH=/dir/a:/dir/b` | 允许主程序目录之外的库目录。使用绝对规范路径，依赖名也可在这些目录按文件名查找。 |
| `exec --load-dylib /guest/A.dylib:/guest/B.dylib IMAGE` | 由加载器按已允许的目录或缓存解析并预加载，各映像的初始化器只执行一次。任一依赖无法链接时终止本次启动。 |
| `BLOODX86SIM_DYLD_TRACE=1` | 向标准错误输出映像序号、访客加载地址、路径和导出数。 |
| `BLOODX86SIM_DYLD_CACHE=/absolute/path` | 加载指定只读 ARM64 共享缓存及主头声明的分卷。运行期间须保持文件不变。 |
| `SIMULATOR_MODEL_IDENTIFIER`、`SIMULATOR_RUNTIME_BUILD_VERSION` | 为访客的机型和系统构建号查询提供值。未提供构建号时，独立运行模式返回不存在。 |

- 支持 ARM64 薄文件、通用二进制 32/64 位 fat 表、主程序和动态库。校验段、节、文件范围、页权限与入口。访客栈提供 `argc`、`argv`、`envp`、`apple` 向量，包含 `executable_path=`，不传递宿主函数指针。
- 解析 `@executable_path`、`@loader_path`、`@rpath` 及父依赖的运行路径。独立模式对规范路径检查根目录，并逐级拒绝跟随替换后的符号链接。按路径、安装名和文件身份复用映像。
- 优先读取导出 trie，也能读取普通映像中的外部定义符号表。为依赖项构建所需导入名索引，减少大批未引用导出占用的内存。处理二级命名空间、重导出、弱导入、自身、主程序及扁平查找序号。支持经典 rebase、bind、weak bind、lazy bind 流和 64 位普通、偏移式 chained fixups。加载期间完成绑定。
- 整组链接成功后按依赖顺序运行初始化器。支持 `dlopen`、`dlsym`、`dladdr`、`dlerror`、`dlclose` 和部分 dyld 映像查询、加载通知。失败时回收本次新增映像。`dlclose` 关闭句柄，保留已映射的代码与数据，直至任务结束。
- 每线程按需复制 TLV 模板，清零零填充节，运行 TLV 初始化器与析构函数。支持 `atexit` 和 C++ 退出回调。线程结束时动态 TSD 键先于静态键执行，最多四轮。
- 共享缓存按声明地址映射，核验分卷 UUID、映射范围、权限和散布在不同映射中的导出表。支持 slide info 2、3、5 的普通指针。拒绝需要认证的指针、未知重定位和加密映像。缓存必须来自可信来源。系统缓存通过私有文件映射读取，运行中截断可能造成宿主 I/O 故障。
- 主程序、依赖库、运行期插件和缓存各分卷均受采样文件冲突检查保护。映像退出前再次比较文件身份。

## Darwin 服务范围

实际导入表由 `runtime/calls.h` 与 `runtime/libsystem.c` 生成。每个库函数入口都是访客 ARM64 陷阱桩。宿主只接受来自这些入口的 `svc #0x81`。访客的 `svc #0x80` 通过独立的 BSD 或 Mach 分派，支持间接 BSD 调用以及进位标志和 errno 返回约定。

| 范围 | 当前实现 |
| --- | --- |
| libSystem | 有界字符串、格式化输出、数值转换、内存分配、时间、线程局部 errno、命令行和环境变量、进程身份与部分 sysctl。libz 的缓冲区接口通过固定的宿主 libz ABI 调用。常用压缩格式及依赖见 `runtime/codec.c`。文件保护等级是访客元数据，不提供设备加密。 |
| 线程与异常 | pthread 创建、加入、分离、栈属性、互斥量、条件变量、一次初始化、TSD、信号掩码、信号栈、计时器、信号上下文、非局部跳转、Mach 线程状态与挂起恢复。 |
| 内存 | 匿名映射、临时文件映射、保护和释放，Mach 读写、复制、区域查询、内存条目及重映射。共享别名按 4 KiB 记录，可保留 16 KiB Darwin 页中不同的文件和保护属性。 |
| IPC | 任务内的端口名、收发权、单次发送权、消息队列、超时、带外内存和用户数据 voucher。支持 `mach_msg`、部分 `mach_msg2` 与 `thread_get_state` 的 MIG 消息。 |
| 事件 | `select`、`pselect`、`poll`、`kqueue`、`kevent` 和 `kevent64` 的常用路径，定时器、用户事件、读写及 Mach 端口过滤器。支持按地址等待和唤醒。 |
| Dispatch | 全局队列、串行队列、函数式异步与同步派发、组和信号量、定时回调、可取消的定时器源。工作项使用有上限的访客线程，时间戳区分启动时间、连续时间和墙上时钟。 |
| 进程 | 默认可在独立启动器内用 `execv` 或 `execve` 重新装入同一主程序。可选的 `--children N` 启用 fork、wait、waitpid、wait4、kill 和启动同一程序的 posix_spawn。 |
| 网络 | 任务内的 IPv4 和 IPv6 回环 TCP、UDP、双栈绑定、Unix 域流套接字及 socketpair。支持非阻塞读写、关闭、轮询和部分套接字选项。地址和数据都保留在本任务，不能连接外部网络或宿主服务。 |
| 文件 | 继承标准流，任务私有管道和临时文件，重命名、复制描述符、fcntl 记录锁与 flock 锁。支持系统卷和可写卷的 statfs、部分文件属性列表和 Finder 元数据。AIO 对这些文件在提交时完成，保留完成队列直到 `aio_return`，支持列表验证、信号和跨线程等待。 |

## 压缩与文件属性

`guest/compression.h` 提供缓冲区和分段读写 API。解码器支持 LZFSE 的 `bvx1`、`bvx2`、LZVN 和存储块，编码时比较完整块大小，按需写出 `bvx2`、`bvxn` 或 `bvx-`。LZ4 支持 `bv41`、`bv4-` 和原始块。LZ4 与 LZFSE 的流解码保留前一段历史，能在收到结束标记时将后续输入留给调用方。LZVN 与 LZ4_RAW 仅提供缓冲区接口。

- 流对象由任务管理。最多同时持有 16 个流，其中 XZ 最多 2 个。LZFSE 和 LZ4 的输入输出缓冲区合计上限 128 MiB，单个原始块最大 32 MiB。流数据指针在每次调用时重新检查。访客可通过 `compression_stream_reinit` 重置流。
- 原始 DEFLATE、XZ 和 Brotli 使用固定的 Linux 动态库接口，分别需要 `libz.so.1`、`liblzma.so.5` 和 `libbrotlienc.so.1` / `libbrotlidec.so.1`。LZ4 编码使用 `liblz4.so.1`。验证 zlib 包装的文件压缩块时还需 `libdeflate.so.0`。LZFSE 格式许可见 `runtime/LZFSE-LICENSE`。
- 访客文件的 `com.apple.decmpfs` 和资源分支支持存储块、zlib、LZVN 和 LZFSE。类型 13 和 14 仅支持以存储形式写入的块，不支持 LZBITMAP 压缩数据。

## 访客进程和信号

```sh
B=./target/bloodx86sim
"$B" exec --children 2 "$BX_APP/tests/arm64/sigblock.sim" 2
"$B" exec --children 1 "$BX_APP/tests/arm64/forkstress.sim" 12 4
```

- 只对可信程序启用。Linux 需要 pidfd 支持，子孙进程总数上限为 1 至 32，最多两代。只允许主线程在调度锁内派生进程，父子共享管道和已打开的命名信号量计数器。未等待的子进程随宿主启动器退出而回收。多进程模式不能与 DarwinAPI、后台编译、分析采样、GDB 或访客帧环同时使用。路径表和网络队列仍归各个任务管理。模拟 Mach 端口可在当前启动器内传递。
- `kill` 仅接受本进程或当前启动器登记的直接子进程。普通信号通过共享待处理位图传递，强制终止通过所持子进程的 pidfd 发送。访客信号编号和退出码分别编码到 Darwin 等待状态。对可重启的阻塞调用，信号处理函数返回后按 `SA_RESTART` 重试，已成功发送的 Mach 消息不会重发。
- `setenv`、`unsetenv` 修改访客环境。重新执行只可使用已装入的主程序字节，保留非 close-on-exec 描述符，重新创建地址空间与线程局部状态。新参数和环境向量最多各 65535 项，字符串合计上限 2 MiB。访客字符串不会成为宿主配置。可执行的临时副本必须设置执行位、不含 setuid 或 setgid 位，且长度和每一个字节都与原始映像一致。加载器继续使用启动器提供的原始字节和依赖根目录。
- `posix_spawn` 支持 `SETSIGMASK`、`SETSIGDEF`、`SETEXEC` 和 `CLOEXEC_DEFAULT`，以及按顺序执行的 open、close、dup2 和 inherit_np 文件动作。`addopen` 在登记时复制路径，每组最多 256 个动作，路径合计上限 64 KiB。文件仅在访客命名空间打开。替换前先在虚拟表中验证全部动作，通过后再截断文件。动作验证失败时保留原描述符并清理此次新建的节点。关闭标准流后，打开文件、复制描述符、创建管道和套接字可以复用空出的编号。标准流、管道和错误输出遵守同一重定向规则。`SETEXEC` 不派生子进程。普通模式子进程向父进程报告装入结果，失败时由父进程回收。访客的环境和路径不会触发宿主 exec。
- `kevent64` 的 `EV_DISPATCH2` 端口已有排队消息时，删除监听项可返回 `EINPROGRESS`。后续带 `EV_DELETE` 的事件仍可读出最后一条消息。无自带缓冲区时，副本位于接收线程的专用区域，跨下一次接收保留数据时需先复制。

## Mach 端口和匿名 XPC

独立模式给每个模拟任务分配独立端口名。申请的发送权、一次性发送权和接收权可放在 Mach 消息中传递。支持 `DEAD_NAME`、`NO_SENDERS`、`PORT_DELETED`、`PORT_DESTROYED` 和 `SEND_POSSIBLE` 通知，以及 dispatch 的进程退出、Mach 收包和发送权失效事件源。接收缓冲区过小时，带 `MACH_RCV_LARGE` 的接收返回消息长度并保留待收权限。

启用 `--children` 后，`task_for_pid`、`task_name_for_pid` 和 `pid_for_task` 只查询当前启动器登记的任务。任务名端口不具备提取发送权的能力。`mach_port_extract_right` 支持对接收方持有的端口执行 MAKE_SEND 和 COPY_SEND。进程树只共享一份匿名映射，内部用代次区分复用的表项。没有将宿主的系统服务或其他进程开放给客户程序。

跨任务队列总计 128 个槽，每条消息最多 16 KiB，最多 32 个端口描述符及一个头部回复权。对象表限 4096 项。跨任务暂不支持 OOL 数据、voucher、转移受保护的接收权和带本地排队消息的接收权。进程间等待借用已有的 2 ms 轮询周期。任务内的 OOL 消息仍走本地队列。

`guest/xpc/xpc.h` 和 `libxpc.dylib` 实现匿名监听器、端点、同步及异步应答、断连事件和扁平字典。字典支持有符号或无符号 64 位整数、布尔值、字符串和二进制数据，最多 64 项，编码后不超过 12 KiB。两端需使用同一访客库，等待回复最多约 5 秒。尚未提供与 Apple XPC 线格式、命名服务、审计令牌或系统权限管理的互通。

```sh
make guest-test
make guest-foundation-test  # 需本地 BX_APP，包含上游 deadname.sim 的 85 项检查
./target/arm64host --children 2 --library-path "$PWD/target/guest" \
    --load-dylib /usr/lib/system/libsystem_blocks.dylib:/usr/lib/system/libxpc.dylib \
    "$BX_APP/tests/arm64/deadname.sim"
```

## 访客帧环

独立启动器的 `--frame-ring /NAME` 限定一个新文件，NAME 只能包含 ASCII 字母、数字、点、下划线和连字符，不能以点开头。访客从环境变量 `SIMFB_RING` 取得目标名。生产者按 simfb 的顺序创建 `目标名.PID`，按 4 KiB 对齐设置大小，用 `MAP_SHARED` 映射并填写 SFBR 头，再执行 rename 发布。仅此操作可将匿名 tmpfs 对象原子链接到 `/dev/shm/NAME`。目标已存在时返回 EEXIST，发布后尺寸固定。文件权限为 0600，受任务 256 MiB 存储上限约束。发布者退出后由使用者清理。

共享映射允许访客直接写入槽位。私有 `svc #0xfffe` 只接受该映射序号字段上的共享 futex 唤醒。协议布局见 `runtime/sfbr.h`，示例见 `tests/guest/frame.c`。运行 `python3 tests/standalone.py -k guest_frame_ring` 会构建生产者，验证连续帧、行填充、重名保护和可用时的 FFmpeg PNG 编码。

## 安全边界和上限

- 访客指针、文件描述符和端口名均在任务内部验证。访客页的执行权限与宿主映射权限分开。自修改代码必须在写入前退出可执行状态，变更会使翻译失效。拒绝同时可写和可执行的页以及共享可执行别名。
- 访客只能读已获准的文件。临时路径由任务私有内存对象实现，创建、删除、截断或共享写入不会修改宿主同名文件。默认关闭宿主帧环发布与子进程派生。显式选用时，仅可操作本次创建的对象。这些检查不能替代运行未知代码所需的系统沙箱。
- 默认 128 个映像、每映像 256 项直接依赖、64 条运行路径，普通动态库地址区 1 GiB，堆和私有对象池各 256 MiB，单个临时文件 32 MiB。任务最多 128 个线程、每线程 4 MiB TLV 区、主栈 8 MiB，工作线程默认栈 512 KiB。不能把保留的稀疏虚拟地址范围当作实际 RSS。
- 上限还包括 256 个描述符槽、256 个未取回的 AIO 请求、512 个 Mach 端口槽和 64 MiB 排队消息。超出能力的调用返回访客错误。无法加载或链接时通常退出 126，输入文件或 DarwinAPI 版本不可用时退出 127。

## Darling 与 Simulator Runtime

`runtime/arm64host.h` 声明 DarwinAPI v1。Darling 的启动器可以提供 Darwin 符号查找，通过受限接口读取映像、解析路径、查询身份和部分内核字符串。非 root 模式下，若 mldr 给出 Linux 写法的绝对路径且 Darwin 返回 ENOENT，会再用 Darling 的 /Volumes/SystemRoot 挂载点解析一次。权限拒绝时直接失败。所有重试仍走 Darwin 接口。`tests/guest/darwin_api.c` 在 Linux 进程中提供测试回调，覆盖允许、拒绝和版本不匹配三种情形。

显式提供 DarwinAPI 和绝对路径 `BLOODX86SIM_COMPAT_JIT` 时，具有依赖的主程序在首条访客指令前交给指定的兼容库。该设置会加载宿主代码，只能使用可信本地文件。独立 ELF 启动器不启用这条路径。

本仓库的测试缓存只验证缓存格式和 ARM64 代码执行。完整的 Apple dyld、Objective-C / Swift 框架、UIKit App、跨进程 XPC 服务以及真实设备图形栈仍需相应运行时与可用的 Darling 宿主环境。测试桥和合成缓存不能证明这些外部组件已经启动。
