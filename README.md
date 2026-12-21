# TriLink

[简体中文](README.zh-CN.md) · [Build](docs/BUILD.md) · [Compatibility](docs/TESTING.md) · [Security](SECURITY.md)

Use an Android phone as a Windows speaker, microphone or camera over a USB data cable. Select one channel or combine all three. The desktop controller is native Win32 C++20. The Android companion uses Java and Android platform APIs. A local web console is available on demand.

**[Download TriLink 0.14.1 Beta 1](https://github.com/JiyuPan/TriLink/releases/tag/v0.14.1-beta.1)** · Choose `TriLink-v0.14.1-beta.1-Windows-x64.zip` for the portable Windows app and signed Android 0.11.0 companion. Update both ends together. The interface is in Simplified Chinese. The Windows executable is unsigned.

## What you need

| Use | Requirements |
| --- | --- |
| Connect | Windows x64, preferably Windows 11, Android 8 or later, USB debugging and [Google Platform-Tools](https://developer.android.com/tools/releases/platform-tools) |
| Phone playback or local video preview | No virtual device driver required |
| Phone microphone in Windows apps | [VB-CABLE](https://vb-audio.com/Cable/), with CABLE Output selected as the app’s input |
| Camera in Windows apps | [OBS Virtual Camera](https://obsproject.com/download) installed, selected as the app’s camera |

## First connection

1. Extract the full ZIP to a trusted local fixed drive. Keep the `app` folder beside `TriLink.exe`. Open the executable. See [file verification](docs/RELEASING.md) before running an unfamiliar download.
2. TriLink checks local tools once on launch. If needed, open **配置指引** (Setup), follow [the ADB instructions](docs/ADB.txt) and click **重新检测** (Check again). It does not automatically install drivers or start a browser.
3. Install the included `TriLink.apk` on the phone. Enable [USB debugging](https://developer.android.com/tools/adb), connect one unlocked phone and authorize only a trusted computer.
4. Select **电脑声音** (Playback), **麦克风** (Microphone) or **摄像头** (Camera). Click **连接手机** (Connect). Check the codes and selected channels on both devices before choosing **同意连接** (Accept). Approve Android permissions on the phone when prompted.

Use **网页版** (Web) for the optional console or phone-browser fallback. The fallback still needs ADB. Android browser restrictions may require an on-phone interaction and may interrupt background playback.

## Everyday controls

- With VB-CABLE available, **跟随 Windows** (Follow Windows) is the default for playback. Start with your headphones selected. Once connected, press **Win + Ctrl + V** or open Sound settings. Select **CABLE Input** for the phone or your headphones for local sound. TriLink follows the default output, with separate volume levels. Set games and players to use the system default.
- Without VB-CABLE, select **仅手机** (Phone only). This may temporarily mute local output. You can also choose **电脑与手机** (Both) or **仅电脑** (PC only). Enabling the microphone reserves the cable and switches Follow Windows to Phone only. Avoid sending player audio into the virtual microphone.
- Screen-off playback is supported. Select **本次连接保持亮屏** on the phone to keep the screen awake while TriLink is visible for this session.
- **水平镜像** flips both preview and virtual camera output. The desktop preview targets 12 fps. The browser offers 30 or 12 fps. Close unnecessary previews during games or computation.
- **×** hides the window in the system tray. **断开连接** disconnects and **退出** exits. The app attempts to restore temporary routing and mute changes. After a forced shutdown, check the Windows output manually.

The public build omits ADB, drivers and toolchains. Python, a permanently open browser and a separately installed .NET runtime are unnecessary for desktop use. Read [the compatibility limits](docs/TESTING.md) before relying on a particular phone or conferencing app.

## Development

[Build and test](docs/BUILD.md) · [Release procedure](docs/RELEASING.md) · [Changes](CHANGELOG.md) · [External software](docs/NOTICE.md)

Distributed under the [MIT license](LICENSE).
