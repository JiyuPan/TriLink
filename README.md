# TriLink

[简体中文](README.zh-CN.md) · [Build](docs/BUILD.md) · [Compatibility](docs/TESTING.md) · [Security](SECURITY.md)

Use an Android phone as a Windows speaker, microphone or camera over a USB data cable. Select one channel or combine all three. The desktop controller is native Win32 C++20. The Android companion uses Java and Android platform APIs. A local web console is available on demand.

**Beta 1** pairs Windows 0.11.0 with Android 0.9.0. The app interface is in Simplified Chinese. For a ready-to-run build, look for `TriLink-v0.11.0-beta.1-Windows-x64.zip` in Releases once published. GitHub’s source download only contains development files.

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

- Keep the Windows default output on your normal speakers or headphones. Select **仅手机** (Phone only), **电脑与手机** (Both) or **仅电脑** (PC only) inside TriLink. Some older Windows systems fall back to playing on both devices.
- **跟随 Windows** uses virtual playback devices. Enabling the microphone while following Windows switches to phone-only routing. Avoid directing other players into the virtual microphone cable.
- **水平镜像** flips both preview and virtual camera output. The desktop preview targets 12 fps. The browser offers 30 or 12 fps. Close unnecessary previews during games or computation.
- **×** hides the window in the system tray. **断开连接** disconnects and **退出** exits. The app attempts to restore temporary routing and mute changes. After a forced shutdown, check the Windows output manually.

The public build omits ADB, drivers and toolchains. Python, a permanently open browser and a separately installed .NET runtime are unnecessary for desktop use. Read [the compatibility limits](docs/TESTING.md) before relying on a particular phone or conferencing app.

## Development

[Build and test](docs/BUILD.md) · [Release procedure](docs/RELEASING.md) · [Changes](CHANGELOG.md) · [External software](docs/NOTICE.md)

Distributed under the [MIT license](LICENSE).
