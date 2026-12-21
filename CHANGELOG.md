# Changelog

## v0.14.1-beta.1

Windows 0.14.1 pairs with Android 0.11.0. Update both ends for the new playback controls.

- Follow the Windows output picker when VB-CABLE is available. Keep independent device levels and return to an available local output on disconnect when TriLink controls routing.
- Preserve precise phone volume targets across Android volume steps. Reject stale volume reports and hold audio while startup volume or mute is awaiting confirmation.
- Stop transmitting sustained digital silence after the playback tail. Resume on the next non-silent block.
- Combine pending desktop status notifications and share the most recent preview frame between native and web viewers.
- Keep the pairing screen awake briefly and offer an optional keep-awake setting for the current foreground session.

## v0.11.0-beta.1

Desktop 0.11.0 pairs with the Android 0.9.0 companion. The interface is in Simplified Chinese.

- Added a one-time local setup check on launch and on-demand instructions for missing USB tools, Android authorization and optional drivers.
- Enabled independent playback, microphone and camera controls, horizontal mirroring, tray operation and automatic reconnection to the same authorized phone.
- Added 30 fps and 12 fps web preview targets, a latest-frame preview queue and hardware-assisted video decoding where available.
- Coordinated virtual audio routing with microphone use and restored temporary changes on a normal disconnect or exit.
- Removed machine-specific ADB discovery from the distribution. The public build searches standard SDK locations, platform-tools on PATH and app/tools beside the desktop executable.
- Added portable build scripts, device-free tests and explicit distribution file selection.

### Limits

Test coverage includes a Windows x64 PC and one Huawei phone in the original development setup. The public variant has local build and automated test coverage. Full cross-vendor, game-load and meeting-application validation remains open. See [compatibility notes](docs/TESTING.md).
