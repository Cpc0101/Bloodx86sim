# 开发与验收

## 从 Linux x86-64 构建

工作区固定 Blood 0.0.26。安装 Clang 16+、make 和 Python 3.10+ 后执行 `make all`。非默认安装位置可使用 `make BLOOD="$(command -v blood)" all`。生成文件在 `target/`，原生测试和本地集成测试无需 Apple Runtime。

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

- `.live` 由小端 u64 缓存键和执行过的块地址组成，单次采集上限 1 MiB。维护命令按命中次数排序，复用同一程序和编译版本的块，剔除未观察到的块，最后原子替换输出。
- **仅使用可信的本地程序和缓存。** `.baot` 包含可执行机器码。版本、布局、边界和内容键检查不提供来源认证。生成器版本变化后需重新采集。
- 共享映射发生调度冲突或空闲回收后，下一次访问用二分查找恢复对应条目。常量分支经调度表校验后直接跳转，保持代码位置无关。运行预算限制跨块跳转次数。既有的块内自循环融合不提供异步抢占。
- C 程序先调用 `blood_thread_enter`，退出前调用 `blood_thread_leave`。可跨线程移交引擎句柄，同一时刻一个调用持有句柄。并行执行使用独立引擎。传入非零 `mem_base_ptr` 时，调用方须保证连续可访问范围覆盖 `mem_len`。基址为零时涉及访存的块回退到解释器。参考 `tests/c_harness/`。

### 按 dyld 镜像构建

```sh
"$B" aot images "$CACHE"
python3 tools/dyld_aot.py "$CACHE" target/shards -j 4
```

`CACHE` 指向主缓存文件。镜像目录输出依次为虚拟地址、当前文件内偏移和路径，偏移为 `-` 表示需检查子缓存。构建工具读取同目录数字后缀子缓存和带 `.dyld*` 后缀的分卷，定位可执行的 `__text`，每 256 KiB 调用一个 Blood 编译任务。编译器、地址或代码内容变化会使对应分块失效。全部完成后替换 `manifest.json`，旧分块保留。查看 `skipped` 了解无法编译的指令字数。

目前按顺序扫描块，未覆盖所有跳入块中间的入口。测试使用构造的主缓存和子缓存，覆盖高虚拟地址、并行构建、单块失效、损坏输入和共享映射执行。C 接口 `bloodx86_engine_load_aot` 每次加载一份可信镜像。真实系统缓存的全量装载、重定位及启动仍需开发验证。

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

这是 simctl 常用命令的适配层。设备名与模型名遵循上游约定。原有 `boot` 检查独立安装路径，使用 AppImage 时请用 `simctl boot`。开发工具通过 `dev`、`test`、`ax`、`net`、`inspect`、`mcp` 和 `serve` 继承标准流并返回后端状态。其他命令使用 `upstream` 前缀。后端继续使用自己的翻译器。

- `make backend-test` 验证上游设备目录、MCP 初始化与工具发现、回环 Web Hub 页面，不启动设备。
- `python3 tests/device.py` 先运行真实自检，再创建专用设备、启动、等待桌面、验证 PNG 并关闭设备。保留设备目录以供排查。传入 `--app PATH --bundle ID` 可安装并启动应用，`--xctestrun PATH` 可追加测试并输出 JUnit 文件。XCTest 需要兼容的 SDK 和测试框架。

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

发布者独占创建 POSIX 共享内存，使用三槽 SFBR v2 格式并唤醒 futex 等待者。读取器支持 v1–v3，可直接读取已有 simfb 文件，校验序号和尺寸，移除行填充，输出原始 BGRA。读取器不请求 v3 的持续帧率。发布者退出后保留最后一帧，使用完毕后由创建者移除对应的共享内存文件。不要在读取期间截断文件。
