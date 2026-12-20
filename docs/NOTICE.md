# Distribution and external components

TriLink carries forward the MIT license of the TriLink 0.2.0 project, including its desktop icon. The distribution keeps the original license notice in LICENSE. The desktop uses the static Microsoft C++ runtime and Windows system APIs. Android uses platform APIs. The web pages use browser APIs without a third-party JavaScript runtime bundle.

The following products have separate terms. Their installers, binaries, drivers and source trees are not included in the public release archive.

| Component | Integration | Official source |
| --- | --- | --- |
| Android SDK Platform-Tools | The desktop invokes ADB for USB discovery, forwarding and launch. | [Google](https://developer.android.com/tools/releases/platform-tools) |
| VB-CABLE | Optional Windows virtual audio endpoints for microphone output and system routing. | [VB-Audio](https://vb-audio.com/Cable/) |
| OBS Studio | Optional consumer of the Windows virtual camera shared-memory layout. TriLink writes compatible frames without linking OBS. | [OBS Studio](https://obsproject.com/download) and [queue implementation](https://github.com/obsproject/obs-studio/blob/master/plugins/win-dshow/shared-memory-queue.c) |

Use the official downloads and review each supplier’s terms before installing or redistributing their software. Device support and trademarks remain with their respective owners. No sponsorship or endorsement is implied.
