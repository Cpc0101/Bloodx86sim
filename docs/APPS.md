# 在 Linux 上离线开发 ARM64 应用

`bloodx86sim app` 用项目的访客库执行为其编译的 ARM64 Simulator 开发包。Clang 和 ld64.lld 生成 Mach-O 文件，Blood 翻译访客指令。Objective-C 运行时、Foundation、UIKit、XCTest 和绘图代码在访客中执行。主机 CLI 负责进程、共享帧、输入和报告。示例 Tide 是一个可以切换专注和休息、调整时长、开始和暂停的倒计时应用。

这条路径不需要 Apple SDK、设备运行时、x86Sim 后端、GPU 或 systemd。已有 Apple Simulator Runtime 并希望控制完整设备时，参见[设备控制](CONTROL.md)。Apple UIKit、SwiftUI、Storyboard、真实 iOS 桌面和 Apple XCTest 需要各自的运行环境。

## 运行示例

源码构建需要 Linux x86-64、Blood 0.0.26、make、Clang、LLVM Darwin 链接器 `ld64.lld` 和 Python 3.10+。构建 UI 字形还需要 Pillow 和 DejaVu Sans 常规与粗体字体，Debian 包为 `python3-pil` 和 `fonts-dejavu-core`。可通过 `FONTS=/path/to/dejavu` 指定字体目录。预编译开发包可以跳过 make 步骤。运行时需能在 `/dev/shm` 创建文件，建议安装 `libz.so.1` 加速 PNG 编码。

```sh
make ui-demo guest-xctest
B=./target/bloodx86sim
D="$(mktemp -d)"
"$B" app capture target/Tide.app -o "$D/start.png"
"$B" app tree target/Tide.app --press break
"$B" app capture target/Tide.app --press break --press toggle --wait 1100 -o "$D/active.png"
"$B" app capture target/Tide.app --size 320 640 --format bgra -o "$D/frame.bgra"
```

每次命令启动一个新实例，按参数顺序执行动作。上面的第二条命令会在树中看到 `id=time` 的文本变成 `05:00`。可用 `--tap X Y` 点击以左上角为原点的像素坐标，`--press ID` 按唯一且启用的控件标识点击，`--wait MS` 等待 0 到 60000 毫秒。帧大小默认 390 × 844，宽高分别为 1 到 4096，总像素不超过 8388608。输出必须是新文件。BGRA 文件按行存储，每像素四个字节。

要连续操作一个实例，可以运行下面的命令，再在同机浏览器打开终端输出的地址。按 Ctrl-C 结束。

```sh
"$B" app serve target/Tide.app
```

服务只监听 `127.0.0.1`，默认自动分配端口。页面可点击画面、选择控件、查看状态、切换前后台。请求有 Host、Origin、会话头和消息大小检查。可访问同一回环端口的用户能打开页面，请勿公开转发到不受信任的网络。

## 从源代码构建

在源码树中可单独运行 `make app-sdk` 构建主机工具和访客库。在开发包或源码根目录执行以下命令。输入源码和库必须可信。

```sh
B=./target/bloodx86sim
D="$(mktemp -d)"
"$B" app build -o "$D/Tide.app" --info-plist examples/Tide/Info.plist \
    examples/Tide/main.m examples/Tide/Coast.m
"$B" app build -o "$D/TideTests.xctest" examples/Tide/TideTests.m
"$B" app tree "$D/Tide.app" --press increase
"$B" app test "$D/TideTests.xctest" --host "$D/Tide.app" \
    --junit "$D/results.xml" --json "$D/results.json"
```

编译目标是 `arm64-apple-ios17.0-simulator`。支持 `.m`、`.c`、`.s`、`.S`、重复 `-I DIR`、`--no-arc` 和 `--debug`。默认 Objective-C 使用 ARC、Blocks 和异常。通过 `-o` 的后缀选择应用或 MH_BUNDLE 测试包。未提供 `--info-plist` 时生成默认元数据，可用 `--bundle-identifier` 指定标识符。编译、链接、复制资源和检查 Mach-O 全部成功后才发布新目录，已有输出不会被覆盖。这里不执行 Xcode 工程脚本，也不签发或安装设备证书。

通过 `--resources DIR` 把资源复制进包内的 `Resources/`。独立运行时只读登记 `Info.plist` 和这个目录，保留相对层级。上限为 192 个子项、16 层子目录、每个文件 32 MiB、资源合计 128 MiB。拒绝符号链接、设备、命名管道和带 setuid 或 setgid 位的文件。程序可用 `NSBundle.mainBundle` 查询标识符、路径和资源 URL。默认字符串表支持 `Localizable.strings` 或 `Base.lproj/Localizable.strings` 的二进制或支持的 XML plist 字典。示例见 `tests/guest/bundle.m`。运行中请勿替换或截断映射的文件。

## 在多次启动之间保存应用数据

默认情况下，每次启动都使用独立的临时文件系统。需要保留数据时，向 `app capture`、`tree`、`serve`、`mcp` 或带 `--host` 的 `app test` 传入同一个 `--data-dir DIR`。用 `exec` 启动时，把该选项放在 `--app` 之前。以下示例分别启动两个进程，第二次启动会检查第一次保存的文档、文件属性和设置。

```sh
"$B" app build -o "$D/Notes.app" tests/guest/persistence.m
"$B" exec --library-path "$PWD/target/guest" --data-dir "$D/state" --app "$D/Notes.app" write
"$B" exec --library-path "$PWD/target/guest" --data-dir "$D/state" --app "$D/Notes.app" read
```

每个 `CFBundleIdentifier` 独占一个私有子目录。同一标识的应用会共享数据，请给互不信任的应用使用不同目录。正常返回 0 时，运行时将访客的 `/var/mobile/Documents` 和 `/var/mobile/Library` 写入 `DIR/<CFBundleIdentifier>/Application.bxdata`，跳过 `Library/Caches` 和临时文件。非零退出或崩溃时保留上次提交的快照。并发写入、损坏的快照及链接文件会被拒绝。

`NSUserDefaults` 保存各套件中显式写入的属性列表值。`registerDefaults:` 只提供当前进程的回退值。`synchronize` 刷新访客中的偏好文件，宿主快照仍在正常退出时提交。

## 文件操作与子进程

本地头文件提供了管道、文件描述符、`posix_spawn` 文件动作和 `waitpid`。子进程数量需显式指定。下面的应用将子进程的标准输入重定向到临时文件，通过管道读取标准输出。操作受访客文件系统限制，子进程执行的也是已装载的 ARM64 映像。

```sh
"$B" app build -o "$D/Spawn.app" tests/guest/spawn_app.c
"$B" exec --children 1 --library-path "$PWD/target/guest" --app "$D/Spawn.app"
```

## 程序接口与自动化

- 公开头文件在 `guest/`。可从 `examples/Tide/main.m` 的应用代理、窗口和根控制器开始。启动阶段需要调用 `makeKeyAndVisible`，为可自动化的控件设置唯一的 `accessibilityIdentifier`。控制器负责在尺寸变化和状态更新时重新布局。绘图由 CPU 完成，内置字形覆盖可打印 ASCII。非 ASCII 单行文本优先用主机上的 Pango/Cairo 和已安装字体排版，中文推荐安装 `libpangocairo-1.0-0` 与 `fonts-noto-cjk`。缺少排版库时用问号替代，缺字时会显示所用字体的缺字符号。
- `app tree` 输出可见元素的 JSON。用 `app mcp target/Tide.app` 启动标准输入输出 JSON-RPC 会话。提供 `tree`、`snapshot`、`tap`、`swipe`、`adjust`、`press`、`type`、`key`、`foreground`、`background`，每行一条消息，单条上限 4 MiB。截图返回 base64 PNG。会话只控制启动时选定的应用，无法通过工具切换可执行文件。
- `app capture`、`tree`、`mcp` 和 `serve` 可以用 `--library-path DIR` 指定兼容库。已安装 x86Sim 时，`--simfb "$BX_APP/host/simfb/arm64/SimFramebuffer.framework"` 可改用其显示库。这四个命令和 `app test` 还支持 `--darling PREFIX`。先通过 `make darling-stage` 准备与当前 Blood 库匹配的安装目录，并设置专用的 `DPREFIX`。应用经 Darling 启动后仍可使用自定义尺寸和只读资源。启动器核对 SystemRoot 中的应用路径及文件标识，只转发界面尺寸、显示方式和测试选择等指定参数。
- 直接通过 `exec --library-path "$PWD/target/guest" --app BUNDLE.app` 可运行普通控制台程序。交互式 UIKit 应用另需 `--frame-ring /NAME`，这个底层接口的调用方负责清理共享文件。输入为换行分隔的命令，输出保留给 JSON 事件，应用日志用 `NSLog` 或 stderr。参见[运行时](RUNTIME.md)。

长时间运行 `app serve` 或 `app mcp` 时可加入 `--trim-idle-ms 2000`。该选项也适用于 `capture` 和 `tree`。空闲时可释放私有翻译代码，下一次交互可能因重新编译而变慢。参见[内存统计口径](RUNTIME.md#空闲回收)。

## 图片和位图上下文

用 `app build --resources DIR` 打包 PNG，在应用内用 `[UIImage imageNamed:@"icon"]` 读取。资源可带 `.png`、`@2x.png` 或 `@3x.png` 后缀。`UIImageView` 支持按比例适应、填充、居中和边缘对齐。使用 `UIGraphicsBeginImageContextWithOptions` 绘制离屏图像，`UIGraphicsGetImageFromCurrentImageContext` 生成独立快照，`UIGraphicsEndImageContext` 恢复上一上下文。调用 `UIImagePNGRepresentation` 获取 `NSData`。

解码器支持标准 PNG 的灰度、索引色、RGB 和透明通道、五种行过滤器、tRNS 与 Adam7 隔行扫描。每边上限 16,384 像素，总像素不超过 8,388,608，PNG 文件上限 32 MiB。依赖可用的 `libz.so.1`。位图使用预乘 BGRA8，导出为直通道 RGBA8。暂不读资源目录编译产物、CgBI 文件、JPEG 或多帧动画。测试示例见 `tests/guest/png.m`。

## 滚动和控件

```sh
"$B" app build -o "$D/Controls.app" tests/guest/controls.m
"$B" app tree "$D/Controls.app" --press alerts --adjust level 0.75
"$B" app tree "$D/Controls.app" --swipe 130 190 130 10 --press reset
"$B" app build -o "$D/ControlsTests.xctest" tests/guest/controls_tests.m
"$B" app test "$D/ControlsTests.xctest" --host "$D/Controls.app"
```

`UIScrollView` 支持二维偏移、内容边距、分页、滚动指示条、拖动回调和 `scrollRectToVisible:animated:`。可见元素按祖先的裁剪区域过滤。部分可见的控件在原有 `frame` 之外给出 `visibleFrame`。按标识点击会使用可见部分的中心，并在访客中重新命中测试。水平滑动会优先操作手指下的开关或滑块，竖直滑动可以滚动其父视图。滚动立即到达目标位置，尚无惯性、回弹或多点手势。

`UISwitch` 支持点击和左右滑动。对 `UISlider` 使用 `--adjust ID POSITION`，位置范围是 0 到 1，元素树同时给出实际数值 `value` 和归一化位置 `position`。直接用属性赋值不会触发 `UIControlEventValueChanged`。网页支持拖动屏幕、滚轮和独立的范围输入控件。MCP 的 `swipe` 接收 `{"x":130,"y":190,"x2":130,"y2":10}`，`adjust` 接收 `{"id":"level","position":0.75}`。托管测试支持 `app.switches`、`app.sliders`、`app.scrollViews`、四向滑动和 `adjustToNormalizedSliderPosition:`。

## 文本输入

```sh
"$B" app build -o "$D/Form.app" tests/guest/form.m
"$B" app tree "$D/Form.app" --press name --type "中文🌱" --key delete --key return
"$B" app build -o "$D/FormTests.xctest" tests/guest/form_tests.m
"$B" app test "$D/FormTests.xctest" --host "$D/Form.app"
```

`UITextField` 支持单行末尾插入、退格、回车、代理回调、编辑事件和焦点切换。点击输入框后，MCP 调用 `type` 传入 `{"text":"中文"}`，调用 `key` 传入 `{"name":"delete"}` 或 `{"name":"return"}`。每个字段编辑内容最多 4096 个 UTF-8 字节。网页查看器会显示输入区。托管测试可用 `textFields`、`secureTextFields`、`typeText:` 和 `XCUIKeyboardKeyDelete`。安全输入框在画面和元素树中用星号遮盖。命令行和调试接口仍能接触输入，只使用测试数据。

`NSString` 和 `NSMutableString` 的区间按 UTF-16 码元计数。删除操作将常见组合重音、变体选择符、旗帜和连接表情作为一组。尚不支持完整 Unicode 字素规则、光标选择范围、设备输入法或软键盘。

## 多页面应用

`UINavigationController` 可管理导航栈、返回按钮、标题和左右操作按钮。控制器支持父子包含、出现与消失回调、按控制器布局和全屏模态页。页面切换同步完成，`animated` 会传给回调，当前没有过渡动画。移除页面会结束其中的文本编辑。示例用 `NSUserDefaults` 共享标题，指定 `--data-dir` 后可在下次启动时恢复。

```sh
"$B" app build -o "$D/Notes.app" tests/guest/navigation.m
"$B" app capture "$D/Notes.app" --press open --press edit --press name \
    --type Forest --press save -o "$D/renamed.png"
"$B" app build -o "$D/NotesTests.xctest" tests/guest/navigation_tests.m
"$B" app test "$D/NotesTests.xctest" --host "$D/Notes.app"
```

## 定时器与事件循环

`NSDate` 支持 Unix 时间、2001 年参考时间、当前时间、间隔运算与日期比较。`NSTimer` 支持选择器、块、单次触发、重复、失效和修改下次触发时间。`UIApplication`、`NSRunLoop` 和 XCTest 期望等待共用循环。重复定时器使用单调时钟，回调慢时跳过错过的周期。主队列上的 GCD 定时器共用主线程的等待机制。默认模式属于 common modes，也可显式注册自定义模式。当前没有系统的节能合并策略，`tolerance` 作为属性保留。

```sh
"$B" app build -o "$D/Timers.xctest" tests/guest/timers.m
"$B" app test "$D/Timers.xctest" --json -
```

## 测试包

```sh
"$B" app test "$D/TideTests.xctest" --host "$D/Tide.app" --list
"$B" app test "$D/TideTests.xctest" --host "$D/Tide.app" \
    --only-testing TideTests/testDuration --repeat 3 --timeout 10 --json -
```

不带 `--host` 时使用 `target/guest/xctest.sim` 运行单元测试。托管测试在已启动的应用进程里发现测试类、执行方法并调用视图命中测试。`--list` 只列出测试方法。可重复 `--only-testing` 或 `--skip-testing` 指定类或 `类/test方法`。重复运行使用全新进程，单个进程默认超时 60 秒。`--json -` 写入标准输出，JUnit XML 和磁盘 JSON 必须使用不同的新文件。支持的断言、异常处理、期望和 UI 查询见 `guest/XCTest/XCTest.h`。完整 Apple 测试计划、Swift 测试工具链和 xcresult 仍需设备后端。

### Clang 源码覆盖率

下例同时统计宿主应用和测试包。只希望看到业务代码时，仅在构建应用时使用 `--coverage`。需要 Clang 的 `profile/InstrProfData.inc`，以及与 Clang 版本匹配的 `llvm-profdata` 和 `llvm-cov`，可用 `LLVM_PROFDATA`、`LLVM_COV` 指定路径。当前验证使用 LLVM 19。

```sh
"$B" app build --coverage -o "$D/Covered.app" examples/Tide/main.m examples/Tide/Coast.m
"$B" app build --coverage -o "$D/CoveredTests.xctest" examples/Tide/TideTests.m
"$B" app test "$D/CoveredTests.xctest" --host "$D/Covered.app" --repeat 2 \
    --coverage "$D/coverage" --minimum-coverage 75 --json "$D/covered.json"
"$B" coverage summary "$D/covered.json" --json
"$B" coverage summary "$D/coverage" --minimum 75
```

Clang 为 C 和 Objective-C 代码插入原子计数器。每次完成运行后，测试框架通过结果管道返回计数，Blood 合并各进程的记录。报告目录含 `Coverage.profdata`、`report.txt`、`lcov.info` 和带函数与区间数据的 `coverage.json`。统计包含编译器映射的内联头文件。阈值按覆盖行数和可执行行数计算，断言失败或低于阈值时退出码为 1，并保留报告。仅传 `--minimum-coverage` 可临时合并计数，汇总写入测试 JSON。目录必须不存在，失败或超时退出的访客不会发布未完成的计数。仅对信任的本地开发包启用该功能，原始数据总量上限为 128 MiB，单进程结果管道上限为 16 MiB。

## 回归和分发

```sh
make guest-test ui-test guest-xctest app-build-test
make package-test
```

`make package` 生成 `target/bloodx86sim-linux-x86_64.tar.gz`，包括示例、开发工具、头文件、许可和 `SHA256SUMS`。`package-test` 在源码树外校验每个文件，再运行示例、重新编译、比较帧并执行托管测试。已有上游安装时还可运行 `make guest-foundation-test guest-display-test ui-display-test`。用户提供的 Apple 运行时、上游二进制和本地缓存均不打包。
