# TurnPair Native：远程桌面的原生采集与输入组件

turnpair-native 把桌面采集、手柄和剪贴板封装成独立的本地工具，供 turnpair 调用。工具运行时不依赖 Node.js；构建脚本需要 Node.js 22+，不需要 npm 依赖。

Windows x64 工具通过系统 API 采集桌面、编码 H.264 和读取系统音频。Windows 与 Linux 都有虚拟手柄支持，Linux 还提供 X11 剪贴板工具。鉴权、会话和控制权由上层网关负责。


独立的桌面原生组件仓库，供 `turnpair` 网关调用。运行时不需要 Node.js；下列构建脚本需要 Node.js 22+，没有 npm 依赖。

| 源码 | 产物 | 职责 |
| --- | --- | --- |
| `windows/capture.cpp` | `SharedDesktopCapture.exe` | Windows x64 DXGI/GDI 采集、Media Foundation H.264、WASAPI 音频、SDM1/WSS 上传 |
| `windows/frame-probe.c` | `SharedDesktopFrameProbe.exe` | Windows 动态帧号图案和 JSONL 检测 |
| `gamepad.c` | `SharedDesktopGamepad.exe` / `shared-desktop-gamepad-linux-x64` | stdin 完整 Xbox 状态、Windows ViGEm / Linux uinput、振动与诊断输出 |
| `linux/clipboard.c` | `shared-desktop-clipboard` | X11 UTF-8 剪贴板读取和所有权维护 |

## 构建与测试

Linux 构建机安装 `gcc`、`g++-mingw-w64-x86-64`、`libx11-dev`；剪贴板测试还需要 `Xvfb`。Windows 上可以使用 MinGW-w64，并通过 `WINDOWS_CC`、`WINDOWS_CXX` 指定编译器；Linux 编译器通过 `CC` 指定。

```sh
npm run build:windows
npm run build:linux
npm test
# 自定义输出目录：
node scripts/build.mjs windows /tmp/native-artifacts
```

默认输出到 `.local/releases/`。Windows 手柄构建会获取并校验固定 SHA256 的 MIT ViGEmClient.dll；已有正确缓存则不访问网络。ViGEmBus 驱动仍需单独安装，拆仓不改变驱动需求。

## 与网关的边界

这些是由网关/Agent 启动的本地子进程，不提供鉴权服务或控制权管理。视频接收可信 stdin `key=value` 配置（url/token/pin/width/height/fps/bitrate/audio），通过 WSS 发 SDM1；手柄使用固定二进制报告和 JSONL 输出；剪贴板 CLI 为 `read`/`write`。配置示例及端到端安装仍在网关仓库。

`turnpair` 以 Git submodule 固定本仓库提交，路径为 `native/desktop`。改动先在本仓库提交，再更新网关 gitlink 并跑跨组件回归。纯源码包应包含此提交的源码及通知，不能只打包 submodule 指针。

## 许可与来源

原始实现 MIT；第三方通知见 `licenses/`。Windows 静态构建涉及 GCC Runtime Library Exception 和 MinGW-w64 通知，不能因为本仓库 MIT 就省略运行库材料。ViGEmClient 和驱动保留各自许可证。

