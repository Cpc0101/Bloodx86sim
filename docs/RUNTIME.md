# ARM64 Mach-O 运行时

`target/arm64host` 是 Linux 启动器，`target/libblood_arm64jit.so` 导出 `a64_host_main`。二者由 `make cdylib` 构建。运行时直接执行 ARM64 代码。Blood 负责 Mach-O、重定位、指令执行和翻译，`runtime/` 负责宿主内存、线程、文件描述符与 Darwin ABI。无需 Apple SDK 就能运行下文的自建程序。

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

## 加载与依赖解析

| 接口 | 行为 |
| --- | --- |
| `./target/arm64host IMAGE [ARG ...]` | 保留主程序链接地址，从 `LC_MAIN` 或支持的 ARM64 线程入口执行。 |
| `X86SIM_A64_EXE=/path/to/image` | 由启动器单独提供程序路径，原始参数向量从 `argv[0]` 开始传递。 |
| `X86SIM_A64_GENV_NAME=value` | 覆盖访客环境变量 `NAME`。运行时剔除宿主控制变量，将 `X86SIM_A64_DYLD_*` 转成访客 `DYLD_*`。 |
| `BLOODX86SIM_LIBRARY_PATH=/dir/a:/dir/b` | 允许主程序目录之外的库目录。使用绝对规范路径，依赖名也可在这些目录按文件名查找。 |
| `BLOODX86SIM_DYLD_TRACE=1` | 向标准错误输出映像序号、访客加载地址、路径和导出数。 |
| `BLOODX86SIM_DYLD_CACHE=/absolute/path` | 加载指定只读 ARM64 共享缓存及主头声明的分卷。运行期间须保持文件不变。 |
| `SIMULATOR_MODEL_IDENTIFIER`、`SIMULATOR_RUNTIME_BUILD_VERSION` | 为访客的机型和系统构建号查询提供值。未提供构建号时，独立运行模式返回不存在。 |

- 支持 ARM64 薄文件、通用二进制 32/64 位 fat 表、主程序和动态库。校验段、节、文件范围、页权限与入口。访客栈提供 `argc`、`argv`、`envp`、`apple` 向量，包含 `executable_path=`，不传递宿主函数指针。
- 解析 `@executable_path`、`@loader_path`、`@rpath` 及父依赖的运行路径。独立模式对规范路径检查根目录，并逐级拒绝跟随替换后的符号链接。按路径、安装名和文件身份复用映像。
- 优先读取导出 trie，也能读取普通映像中的外部定义符号表。处理二级命名空间、重导出、弱导入、自身、主程序及扁平查找序号。支持经典 rebase、bind、weak bind、lazy bind 流和 64 位普通、偏移式 chained fixups。加载期间完成绑定。
- 整组链接成功后按依赖顺序运行初始化器。支持 `dlopen`、`dlsym`、`dladdr`、`dlerror`、`dlclose` 和部分 dyld 映像查询、加载通知。失败时回收本次新增映像。`dlclose` 关闭句柄，保留已映射的代码与数据，直至任务结束。
- 每线程按需复制 TLV 模板，清零零填充节，运行 TLV 初始化器与析构函数。支持 `atexit` 和 C++ 退出回调。线程结束时动态 TSD 键先于静态键执行，最多四轮。
- 共享缓存按声明地址映射，核验分卷 UUID、映射范围、权限和散布在不同映射中的导出表。支持 slide info 2、3、5 的普通指针。拒绝需要认证的指针、未知重定位和加密映像。缓存必须来自可信来源。系统缓存通过私有文件映射读取，运行中截断可能造成宿主 I/O 故障。
- 主程序、依赖库、运行期插件和缓存各分卷均受采样文件冲突检查保护。映像退出前再次比较文件身份。

## Darwin 服务范围

实际导入表由 `runtime/calls.h` 与 `runtime/libsystem.c` 生成。每个库函数入口都是访客 ARM64 陷阱桩。宿主只接受来自这些入口的 `svc #0x81`。访客的 `svc #0x80` 通过独立的 BSD 或 Mach 分派，支持间接 BSD 调用以及进位标志和 errno 返回约定。

| 范围 | 当前实现 |
| --- | --- |
| libSystem | 有界字符串、格式化输出、数值转换、内存分配、时间、线程局部 errno、命令行和环境变量、进程身份与部分 sysctl。libz 的缓冲区接口通过固定的宿主 libz ABI 调用。 |
| 线程与异常 | pthread 创建、加入、分离、栈属性、互斥量、条件变量、一次初始化、TSD、信号掩码、信号栈、计时器、信号上下文、非局部跳转、Mach 线程状态与挂起恢复。 |
| 内存 | 匿名映射、临时文件映射、保护和释放，Mach 读写、复制、区域查询、内存条目及重映射。共享别名按 4 KiB 记录，可保留 16 KiB Darwin 页中不同的文件和保护属性。 |
| IPC | 任务内的端口名、收发权、单次发送权、消息队列、超时、带外内存和用户数据 voucher。支持 `mach_msg`、部分 `mach_msg2` 与 `thread_get_state` 的 MIG 消息。 |
| 事件 | `select`、`pselect`、`poll`、`kqueue`、`kevent` 和 `kevent64` 的常用路径，定时器、用户事件、读写及 Mach 端口过滤器。支持按地址等待和唤醒。 |
| Dispatch | 全局队列、串行队列、函数式异步与同步派发、组和信号量、定时回调、可取消的定时器源。工作项使用有上限的访客线程，时间戳区分启动时间、连续时间和墙上时钟。 |
| 文件 | 继承标准流，任务私有管道和临时文件，文件位置、复制描述符、fcntl 与元数据。AIO 对这些文件在提交时完成，保留完成队列直到 `aio_return`，支持列表验证、信号和跨线程等待。 |

## 安全边界和上限

- 访客指针、文件描述符和端口名均在任务内部验证。访客页的执行权限与宿主映射权限分开。自修改代码必须在写入前退出可执行状态，变更会使翻译失效。拒绝同时可写和可执行的页以及共享可执行别名。
- 访客只能读已获准的文件。临时路径由任务私有内存对象实现，创建、删除、截断或共享写入不会修改宿主同名文件。文件系统、IPC、信号和线程服务只覆盖当前访客任务，不能借访客句柄访问其它宿主进程。这些检查不能替代运行未知代码所需的系统沙箱。
- 默认 128 个映像、每映像 256 项直接依赖、64 条运行路径，普通动态库地址区 1 GiB，堆和私有对象池各 256 MiB，单个临时文件 32 MiB。任务最多 128 个线程、每线程 4 MiB TLV 区、主栈 8 MiB，工作线程默认栈 512 KiB。不能把保留的稀疏虚拟地址范围当作实际 RSS。
- 上限还包括 256 个描述符槽、256 个未取回的 AIO 请求、512 个 Mach 端口槽和 64 MiB 排队消息。超出能力的调用返回访客错误。无法加载或链接时通常退出 126，输入文件或 DarwinAPI 版本不可用时退出 127。

## Darling 与 Simulator Runtime

`runtime/arm64host.h` 声明 DarwinAPI v1。Darling 的启动器可以提供 Darwin 符号查找，通过受限接口读取映像、解析路径、查询身份和部分内核字符串。Darwin 打开失败时禁止回退到 Linux 同名路径。`tests/guest/darwin_api.c` 在 Linux 进程中提供测试回调，覆盖允许、拒绝和版本不匹配三种情形。

显式提供 DarwinAPI 和绝对路径 `BLOODX86SIM_COMPAT_JIT` 时，具有依赖的主程序在首条访客指令前交给指定的兼容库。该设置会加载宿主代码，只能使用可信本地文件。独立 ELF 启动器不启用这条路径。

本仓库的测试缓存只验证缓存格式和 ARM64 代码执行。完整的 Apple dyld、Objective-C / Swift 框架、UIKit App、跨进程 XPC 服务以及真实设备图形栈仍需相应运行时与可用的 Darling 宿主环境。测试桥和合成缓存不能证明这些外部组件已经启动。
