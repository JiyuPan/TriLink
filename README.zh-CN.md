# TriLink

[English](README.md) · [构建说明](docs/BUILD.md) · [兼容性与实测](docs/TESTING.md) · [安全说明](SECURITY.md)

用 USB 数据线把安卓手机接到 Windows 电脑，可以单独或同时使用手机扬声器、麦克风和摄像头。电脑端使用原生 Win32 C++20，手机端使用 Java 和安卓系统接口。日常操作无需 Python、常驻浏览器或单独安装 .NET 运行时。

**[下载 TriLink 0.14.1 Beta 1](https://github.com/JiyuPan/TriLink/releases/tag/v0.14.1-beta.1)**，选择 `TriLink-v0.14.1-beta.1-Windows-x64.zip`。压缩包内含电脑端和已签名的安卓 0.11.0，建议两端一起更新。GitHub 的源码压缩包需要自行编译。

## 第一次连接

1. [核对下载文件](docs/RELEASING.md)后，完整解压到可信的本机固定磁盘。保留程序旁的 `app` 目录，打开 `TriLink.exe`。
2. 程序启动时只做一次本地检测。按需选择功能，缺少组件时点「配置指引」，按提示准备后点「重新检测」。已配置好可直接连接。
3. 在安卓手机安装随附的 `TriLink.apk`，在开发者选项开启 [USB 调试](https://developer.android.com/tools/adb)。只连接一台已解锁的手机，只授权可信电脑。
4. 勾选电脑声音、麦克风或摄像头，点「连接手机」。核对两端配对码与功能，再点「同意连接」。手机权限由你确认。换手机前先断开或取消重连，再检测规格和配对。

| 需要的功能 | 首次准备 |
| --- | --- |
| USB 连接 | Windows x64，建议 Windows 11。安卓 8 或以上。电脑需有 [Google 官方平台工具](https://developer.android.com/tools/releases/platform-tools)，也可按[说明](docs/ADB.txt)手动放入 ADB。 |
| 手机播放电脑声音、本机看画面 | 无需虚拟驱动。系统默认输出留在平时的耳机或显示器。 |
| 在会议中使用手机麦克风 | 安装 [VB-CABLE](https://vb-audio.com/Cable/)，会议软件的输入选 CABLE Output。 |
| 在会议中使用手机镜头 | 安装包含虚拟摄像头的 [OBS Studio](https://obsproject.com/download)，会议软件选 OBS Virtual Camera。无需在 OBS 内同时启动虚拟摄像头。 |

## 使用建议

- 装好 VB-CABLE 后，播放默认选「跟随 Windows」。连接前先选平时用的耳机，连接后按 **Win + Ctrl + V** 或打开系统声音设置。选 **CABLE Input** 听手机，选耳机听电脑。TriLink 会同步显示当前输出，两个设备各自保留音量。游戏和播放器请设为跟随系统默认输出。
- 没装 VB-CABLE 可选「仅手机」，此时程序可能会临时静音电脑。也可选「电脑与手机」或「仅电脑」。开启麦克风会占用虚拟线，「跟随 Windows」会自动切到「仅手机」。请避免把播放器绑定到虚拟线，以免将播放内容送进会议。
- 手机默认允许息屏播放。勾选「本次连接保持亮屏」后，手机端在本次连接的前台显示期间保持亮屏。
- 「水平镜像」同时影响预览和虚拟相机。原生预览目标 12 帧，网页预览可选 30 或 12 帧。游戏或高性能计算时建议关闭不用的预览和通道。
- 点 × 收进托盘，已开启的采集可能继续。点「断开连接」或「退出」结束传输，程序会尝试恢复临时修改的输出和静音状态。强制结束程序后请检查 Windows 声音设置。
- 「网页版」提供备用控制台，也可以从这里选择手机网页版。仍需 USB 调试和 ADB。手机浏览器可能要求手动确认声音播放，息屏稳定性取决于系统限制。

发布包不附带 ADB、虚拟设备驱动或开发工具。请妥善保管控制台链接、配对码及 USB 调试授权。Windows 程序未做发布者签名。实测范围见[测试记录](docs/TESTING.md)。

[MIT 许可证](LICENSE) · [外部组件](docs/NOTICE.md) · [更新记录](CHANGELOG.md)
