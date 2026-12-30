# Bloodx86sim 离线开发包

在 Linux x86-64 上解压，进入 `bloodx86sim-linux-x86_64` 目录。建议使用 glibc 2.38 或更新版本，需要 Python 3.10+、可写的 `/dev/shm` 和用于 PNG 编码的 `libz.so.1`。只运行随包示例无需编译器。非 ASCII 的界面文字可选安装 Pango/Cairo 和对应字体，例如中文使用 Noto Sans CJK SC。用 `app build` 编译源码时还要安装 Clang 和 LLVM 的 Darwin 链接器 `ld64.lld`。

```sh
sha256sum -c SHA256SUMS
B=./target/bloodx86sim
D="$(mktemp -d)"
"$B" app capture target/Tide.app -o "$D/tide.png"
"$B" app tree target/Tide.app --press break
"$B" app test target/TideTests.xctest --host target/Tide.app \
    --junit "$D/tide.xml" --json "$D/tide.json"
printf '%s\n' "$D"
```

在本机交互查看可运行 `"$B" app serve target/Tide.app`，在同一台机器的浏览器中访问终端输出的回环地址。按 Ctrl-C 退出。请将目录整体移动，CLI 从相邻路径寻找动态库和脚本。

[应用指南](docs/APPS.md)介绍如何编译、采集画面、通过 MCP 驱动程序和运行测试。[运行时说明](docs/RUNTIME.md)列出支持范围和约束。包内有 Blood 翻译器、项目自研的访客兼容库、Tide 示例与源代码。更多开发和设备控制命令需要完整源码或另行安装的后端。包内没有 Apple SDK、Simulator Runtime、Darling、x86Sim 或上游的私有框架。请只执行可信的本地开发程序和缓存。

代码许可见 [LICENSE](LICENSE)。界面使用由 DejaVu Sans 生成的字形数据，许可见 [guest/DejaVu-LICENSE](guest/DejaVu-LICENSE)。LZFSE 格式相关许可见 [runtime/LZFSE-LICENSE](runtime/LZFSE-LICENSE)。
