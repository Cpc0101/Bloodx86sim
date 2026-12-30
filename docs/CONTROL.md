# 设备控制、测试与画面采集

在 Linux x86-64 上执行 `make build`，再从仓库根目录运行以下示例。分发时将 `bloodx86sim`、`arm64host`、`libblood_arm64jit.so`、`simfb`、`simulator_runtime.py`、`runtime_image.py` 和 `dyld_aot.py` 放在同一目录。通过 `BLOODX86SIM_BACKEND` 指定 x86Sim 的可执行文件，缺省使用 PATH 中的 `x86sim`。路径允许包含空格，参数单独传递。

```sh
B="$PWD/target/bloodx86sim"
export BLOODX86SIM_BACKEND="$HOME/.local/opt/x86sim-0.23.0/AppRun"
"$B" upstream --version
"$B" check --json --no-aot
"$B" simctl help
```

Blood 负责命令适配、设备清单合并、内存监管和覆盖率统计。启动模拟器、安装应用、读取辅助功能树、运行 XCTest 和网络调试都需要可用的 x86Sim 后端及对应的 Apple 组件。启动设备仍使用后端配置的翻译器。前台命令以独立参数数组直接执行，继承终端和标准流。使用 `upstream COMMAND ...` 可访问后端的其余命令。

## 启动前检查与离线导入

`"$B" check --darling --json` 对进程自己的一个字节分别执行 `process_vm_readv` 和 `process_vm_writev`。成功返回 0，失败返回 1，并给出两个 errno。Linux 上 38 表示系统调用不可用，Darling 可能在等待 shell 时超时。成功只说明当前进程可使用这两个调用，还要用 `"$B" upstream check --no-aot` 检查后端和运行时。运行 `tests/device.py` 时先完成这两步。

可将有权使用、来源可信的本地 Apple Simulator Runtime 离线导入 x86Sim 数据目录。示例假设 `X86SIM_DATA` 已设为当前 AppRun 使用的数据目录。直接使用后端可执行文件时使用其 `X86SIM_ROOT`。导入目录的选择顺序为 `--data`、`X86SIM_ROOT`、`X86SIM_DATA`。使用两个不同的后端时应显式传入目录。

```sh
"$B" runtime inspect "/path/to/iOS.dmg"
"$B" runtime inspect "/path/to/iOS 27.2.simruntime"
"$B" simctl runtime add "/path/to/iOS 27.2.simruntime" --data "$X86SIM_DATA"
"$B" runtime installed --json
```

- `runtime import PATH` 和 `simctl runtime add PATH` 可读取包含一个 .simruntime 的本地未加密 UDIF 磁盘映像，也可读取已解包的 .simruntime、RuntimeRoot 及其安装目录。映像由 `BX_7Z`、`$BX_APP/bin/7zz` 或 PATH 上支持 DMG 的 7-Zip 解包，不挂载文件系统。映像检查同样需要临时解包空间，退出时清理，报告中 `runtimeRoot` 为 null。离线用例使用现场生成的 HFS+ 映像，尚未用 Apple APFS 映像验收。
- `runtime inspect` 报告 `cacheBuilder` 时，导入会在复制后运行本机 x86Sim 的缓存构建器。旧 dyld_sim 需要按实际 inode 与修改时间生成缓存，不能直接搬用另一目录中的缓存。缺省从 `$BX_APP/bin` 或 PATH 查找工具，亦可用 `X86SIM_DSC_BUILDER`、`X86SIM_DSC_BUILDER_1323` 和 `X86SIM_DSC_HOST_LIBS_DIR` 指定。仅允许使用可移植预建缓存时加 `--no-build-cache`。构建失败不发布半成品。
- 导入器读取 SystemVersion.plist，检查 dyld_sim、launchd_sim 及缓存映射表，复制文件并转换指向访客根目录的绝对链接。它保留 .simruntime 的目录布局与机型约束文件，在目标磁盘暂存后一次性发布，拒绝覆盖已有目录。请确保源文件在复制期间保持不变并预留完整副本所需空间。
- 输出 JSON 中的 `runtimeRoot` 可传给 `exec --runtime-root` 和 `aot cache`。后端列出运行时、成功创建设备档案、真正进入桌面是三项独立检查。

## 选择设备与运行时

```sh
"$B" simctl list -j
"$B" xcrun simctl list devicetypes -j "iPhone 16"
"$B" simctl list devices available shutdown
"$B" simctl list devices unavailable -j
"$B" simctl list pairs -j
"$B" simctl runtime list -j
"$B" runtime installed
```

- `simctl list -j` 输出 `devices`、`devicetypes`、`runtimes`、`pairs`。型号来自 `device models`，过滤了只支持实体机系统镜像的型号。设备类型标识由显示名生成，选型时优先采用本机清单的标识或完整名称。
- 保留后端 `xcrun simctl` 提供的设备字段。后端有时会略过缺少运行时的设备，Blood 会从已登记模拟器的 `sim.env` 恢复其 UDID，并根据安装状态显示可用性。
- `runtime installed --json` 与 `simctl runtime list -j` 列本地运行时。`runtime list ios --json` 查询 Apple 目录，`runtime url BUILD` 显示地址，`runtime fetch BUILD` 和 `simctl runtime add BUILD` 按构建号下载。清单合并 `device runtimes` 的本地构建号和 xcrun 的设备信息，因此新装的版本在创建首台设备前就能查到。
- `DEVICE` 可使用后端支持的名称、UDID 或目录。`booted` 仅在恰有一个设备已启动时解析。脚本宜保存新建设备的 UDID，避免误用其他设备。批量 `delete unavailable`、`delete all` 和 `erase all` 会实际删除或清除符合条件的档案。

以下示例需已安装兼容的 iOS 模拟器运行时。每次用新名称创建一个独立的设备。

```sh
NAME="demo-$(date +%s)"
"$B" simctl create "$NAME" "iPhone 16 Pro"
ID=$("$B" simctl getenv "$NAME" SIMULATOR_UDID)
"$B" plan "$ID" --json
"$B" boot "$ID"
"$B" simctl bootstatus "$ID" -b --timeout 240
"$B" simctl ui "$ID" appearance dark
"$B" simctl install "$ID" ./Demo.app
"$B" simctl launch "$ID" org.example.Demo
"$B" simctl appinfo "$ID" org.example.Demo
"$B" simctl get_app_container "$ID" org.example.Demo data
"$B" simctl listapps "$ID" -j
"$B" simctl io "$ID" screenshot target/demo.png --populated=30
```

`plan` 只打印准备执行的参数。`boot DEVICE` 查询档案并执行主机和资源限额检查。`boot --exec DEVICE` 与 `simctl boot DEVICE` 启动设备，返回时桌面可能尚未就绪。`bootstatus -b` 在关机时先启动，再等待主屏可接受输入。重命名用 `simctl rename DEVICE NAME`，它确认设备已登记后原子更新显示名文件，保留目录、数据和 UDID。完成下面的调试后执行 `"$B" simctl shutdown "$ID"`。

## 应用调试与测试

```sh
"$B" ax "$ID" snapshot --json
"$B" ax --phone "$ID" inspect --json
"$B" ax "$ID" find "Continue"
"$B" net "$ID" mock add https://example.invalid/demo --status 200 --body ok
"$B" net "$ID" mock list
"$B" inspect "$ID" --list
"$B" dev status --json
"$B" xcodebuild -version
"$B" xctest --help
```

`ax` 默认调用 `snapshot`，其 `inspect`、`action`、`audit` 分别映射到后端的 `ax-inspect`、`ax-action`、`ax-audit`。独立的 `inspect` 查看 WebKit 标记为可检查的页面。`net` 的 mock 规则保存在设备中，可用 `mock remove RULE_ID` 移除单条。捕获网络日志和辅助功能树时，请妥善保管其中的业务数据。

使用 `dev new`、`dev build`、`dev run` 或 `dev test --xctest` 前请检查 Swift、xtool 和目标平台 SDK。XCTest 还需要来自 Xcode 的测试框架，并且构建产物需适用于对应模拟器。以下命令使用已编译的测试包。

```sh
"$B" xctest "$ID" --xctestrun ./Demo.xctestrun --out target/test-logs \
  --junit target/junit.xml --json target/results.json --minimum-coverage 75
"$B" coverage summary target/results.json --minimum 75 --json
```

`xctest` 和 `test` 接受相同的参数。传入 `--minimum-coverage` 会启用 `--coverage` 并要求返回可执行行数。后端运行失败时保留其退出码。测试成功但没有有效数据，或覆盖率低于阈值时退出码为 1。省略 `--json FILE` 时带阈值的测试将 JSON 发送到标准输出，覆盖率摘要发送到标准错误。

`coverage summary` 接受 XCTest 结果、xccov 的 JSON 报告和 LLVM 的导出结果，按整数行数重算百分比。已插桩的程序也可直接与原始采样文件一起使用，无需开机。

```sh
"$B" coverage export target/report ./Demo one.profraw two.profraw \
  --object ./DemoTests --minimum 75 --json
```

指定 `coverage export --full` 时，LLVM JSON 还包含函数、区间和逐行统计。离线 ARM64 应用可使用[本地插桩和托管测试](APPS.md#clang-源码覆盖率)。

需要与编译器版本匹配的 `llvm-profdata` 和 `llvm-cov`，可用 `LLVM_PROFDATA`、`LLVM_COV` 覆盖其路径。输出目录必须是新目录。成功合并后目录包含 `Coverage.profdata`、`coverage.json`、`report.txt`、`lcov.info`。阈值未达标时仍保留整份报告以供诊断。

## Hub 与 MCP

```sh
"$B" hub run --listen 127.0.0.1:7380 --require-token
```

`hub` 与 `serve` 等价。前台命令直接交给 x86Sim，额外的参数由其解析。默认配置会信任本机回环连接，使用 `--require-token` 可要求授权。主令牌可执行构建并访问本地文件，请勿将它提交到配置库或分享给查看者。

- `GET /readyz` 检查服务是否启动。`/api/phones` 和 `/api/devices` 提供设备清单。已启动设备的 `/vendor/serve-sim/helper/UDID/stream.avcc` 是 Hub 封装的 H.264 流，`stream.mjpeg` 是边界名为 `frame` 的多段 JPEG 流。未知设备返回 404，尚未启动的已登记设备返回 409。
- 本地 MCP 客户端可将可执行文件配置为 `target/bloodx86sim`，参数数组配置为 `["mcp"]`。标准输入、输出原样传递 JSON-RPC。Hub 另提供 `/mcp` 的 Streamable HTTP 传输，沿用上游授权机制。

## 共享帧与录像

```sh
"$B" simctl io "$ID" enumerate
"$B" simctl io "$ID" screenshot --type jpeg - > target/screen.jpg
"$B" frame --phone "$ID" snapshot --fresh 500 --format png > target/screen.png
"$B" simctl io "$ID" stream --format multipart --frames 30 > target/mjpeg.body
"$B" frame --phone "$ID" record target/video.mp4 --fps 30 --secs 10
"$B" simctl io "$ID" recordVideo --codec h264 --secs 10 target/timed.mp4
```

`frame --phone DEVICE` 从后端查询 `SIMFB_RING` 并换算 Linux 路径。`simctl io enumerate` 和 `frame info` 输出环的尺寸、序号、复制和等待统计。可直接使用已知路径，无需后端。

```sh
"$B" frame publish /my-ring 640 480 < input.bgra
"$B" frame info /dev/shm/my-ring
"$B" frame snapshot /dev/shm/my-ring > target/frame.bgra
"$B" frame stream /dev/shm/my-ring --format fbring --frames 1 > target/frame.rgb
```

- 也可以用 `"$B" exec --frame-ring /my-screen.ring "$PROGRAM"` 运行遵循 simfb 协议的 ARM64 生产者。用 `"$B" frame snapshot /dev/shm/my-screen.ring --format png --output target/frame.png` 读取结果。普通程序需自行实现渲染和发布，该选项只提供显示通道。参见[访客帧环协议](RUNTIME.md#访客帧环)。
- 发布者独占创建 0600 的 POSIX 共享内存，用三个槽保存连续的 BGRA 帧，发布 SFBR v2 序号并通知 futex 等待者。生产者退出后，最后的完整帧仍可读取。使用者自行移除本次创建的共享内存，读取期间不要截断或替换文件。
- 读取器识别 SFBR v1 至 v3，校验帧大小和序号，移除行填充。读取当前用户的可写环时会更新 `want_ns`，使支持该字段的生产者保持活跃。`--fresh MS` 等待新序号，超时可返回上一帧并在标准错误标记 `fresh=false`。
- 原始 `bgra` 和 `fbring` 只输出更改的帧。后者以小端 `u64` 时间戳和两个 `u32` 像素尺寸开头，后接 RGB 数据。`--after SEQ` 从保留的首个更大序号开始读取，`--timeout MS` 限制等待时间。标准错误包含帧数和被覆盖的帧数。
- 直接从环读取的 PNG、JPEG、TIFF、BMP、GIF 以及 H.264、MP4 需要 FFmpeg。文件名为 `-` 的截图写到标准输出，直接从环读取时支持 `--fresh=MS`。需要上游的 `--populated`、标记或屏幕旋转处理时请使用默认的 PNG 文件输出。H.264 和 MP4 使用 libx264。`mjpeg` 输出连续 JPEG，`multipart` 增加 MIME 分段，`h264` 使用 Annex B。`frame record` 以固定帧率编码，画面静止时重复最后一帧。正常结束后原子发布 MP4，拒绝覆盖现有文件。需按原始帧时间录制时，使用后端的 `simctl io DEVICE recordVideo`。

## 内存与进程生命周期

```sh
"$B" rss self --tree --json
"$B" daemon watch 1000 600 "$PID"
"$B" daemon run 100 256 -- ./test-program "argument with spaces"
"$B" scope stats
"$B" scope run demo 512 ./test-program
```

`rss` 和 `daemon watch` 只读。后者以毫秒为采样周期，按根 PID 汇总后代，检测根进程退出或 PID 重用。即使输出 `TriggerJetsamKill`，也只报告建议。Linux `statm` 中的 RSS 减共享页用于估算私有内存，不能等同于 PSS 或整个 cgroup 的计费内存。

`daemon run` 主动监管由它启动的独立工作负载。采样周期为 10 至 60000 毫秒，预算单位为 MiB。达到预算的 70% 时报告内存压力，85% 时可选择挂起进程和空闲扩展，95% 时可选择后台进程。优先级相同则选择私有内存最大的进程。进程类别根据 Linux 状态和进程名估计。每次操作前通过 PID 描述符、进程启动时刻和父链核实归属。监管进程需要 Linux 子进程收养与 pidfd 支持。主工作负载退出后清理残留后代，因此用于前台运行的测试程序更合适。

`scope stats` 直接读取自身所属的 cgroup v2。以下操作需要运行中的 systemd 用户管理器。从另一个终端对上面的临时作用域执行 `scope status demo`、`scope stats demo`、`scope limit demo 768`、`scope pause demo`、`scope resume demo` 和 `scope stop demo`。`scope list` 仅列出 `bloodx86sim-*.scope`。作用域标识只允许英文字母、数字、下划线和短横线。内存上限按 MiB 设置，交换上限为零，结束后自动回收。

## 分层验证

```sh
python3 tests/control.py -v
BX_APP="${X86SIM_DATA:-${XDG_DATA_HOME:-$HOME/.local/share}/x86sim}/app/0.23.0" python3 tests/backend.py -v
BLOODX86SIM_TEST_SYSTEMD=1 python3 tests/control.py Guardian.test_user_scope_lifecycle
python3 tests/device.py --model "iPhone 16 Pro" --video-seconds 3 \
  --app ./Demo.app --bundle org.example.Demo --xctestrun ./Demo.xctestrun --minimum-coverage 75
```

`control.py` 用临时程序核对设备命令参数，同时运行真实的进程树、共享内存和可用的 FFmpeg、Clang、LLVM 测试。用户级 systemd 测试需显式启用。`backend.py` 调用已安装的后端，包括 MCP 工具发现、回环 Hub、离线设备元数据和共享帧互操作。需要独立设备目录的测试仅在 `BX_APP` 指向含有 `cli/x86sim` 的解包应用目录时运行，测试不会启动 iOS。

`device.py` 是单独的端到端验证。它会创建并启动一个随机命名的模拟器，检查桌面、截图、帧环、辅助功能，可选录屏并测试指定应用。结束后关闭该设备，保留设备档案和 `target/bx-test-*` 目录。需要可引导的 Apple 运行时，运行 XCTest 还需平台框架和测试产物。离线测试不验证这条链路。
