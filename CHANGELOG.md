# Changelog

## v0.11.0-beta.1 · Local release candidate

Desktop 0.11.0 pairs with the Android 0.9.0 companion. The interface is in Simplified Chinese.

- Added a one-time local setup check on launch and on-demand instructions for missing USB tools, Android authorization and optional drivers.
- Enabled independent playback, microphone and camera controls, horizontal mirroring, tray operation and automatic reconnection to the same authorized phone.
- Added 30 fps and 12 fps web preview targets, a latest-frame preview queue and hardware-assisted video decoding where available.
- Coordinated virtual audio routing with microphone use and restored temporary changes on a normal disconnect or exit.
- Removed machine-specific ADB discovery from the distribution. The public build searches standard SDK locations, platform-tools on PATH and app/tools beside the desktop executable.
- Added portable build scripts, device-free tests and explicit distribution file selection.

### Limits

Test coverage includes a Windows x64 PC and one Huawei phone in the original development setup. The public variant has local build and automated test coverage. Full cross-vendor, game-load and meeting-application validation remains open. See [compatibility notes](docs/TESTING.md).
