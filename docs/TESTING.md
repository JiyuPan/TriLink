# Compatibility and testing

## What was measured

During development one Windows x64 desktop and one Huawei Android phone ran simultaneous stereo PC playback, phone microphone and rear camera over USB. The camera used 1080p30 H.264 hardware encoding. The preview was a 306 × 544 portrait thumbnail. CPU figures are percentages of a ten-logical-processor machine. The test measured the host core, ADB and an isolated headless Edge browser separately. The native control window and third-party conference clients were excluded.

| Preview setting | Sample | Browser image loads/s | Host CPU | ADB CPU | Browser CPU |
| --- | ---: | ---: | ---: | ---: | ---: |
| 30 fps | 24 s | 29.72 | 0.48% | 0.86% | 2.90% |
| 30 fps mirrored | 10 s | 29.71 | 0.52% | 0.70% | 2.95% |
| 12 fps mirrored | 10 s | 9.49 | 0.36% | 0.58% | 1.06% |

These are historical 0.10.0 development samples, not new measurements of the public beta. The observed audio underrun and video error counters did not increase during these short runs. They do not establish long-session performance, end-to-end latency, perceived sound quality or power consumption. No recording or personal device identifiers are included.

## Automated coverage

The public beta includes browser audio and pacing tests, channel consent and setup diagnostics, browser preview lifecycle checks and C++ parser and routing tests. The packaging check compares the signed companion’s application payload with the source build. See [build instructions](BUILD.md).

## Manual release checks

| Scenario | Expected behavior |
| --- | --- |
| Clean Windows x64 PC | Missing ADB shows setup guidance. After adding official Platform-Tools, recheck clears the prompt. No automatic installation. |
| Missing virtual devices | Basic phone playback and local preview still work. Only affected features show setup instructions. |
| USB authorization | Check no-device, unauthorized, offline and multiple-device messages. Reconnect must stay bound to the same phone. |
| Android permissions | Deny a requested channel. Existing authorized channels should remain usable. Test on at least two vendors before broad compatibility claims. |
| Playback and mic | Test standard and 16-channel VB-CABLE starting routes. Confirm no virtual mic loop and restore the original device and mute state on disconnect. |
| Camera | Check front and rear, landscape and portrait, mirror output in a receiving application, 30/12 fps preview and hidden-tab behavior. |
| High load | Check idle, tray, audio only, high-motion camera, simultaneous use and recovery after sleep or unplugging. Measure ADB and browser separately. |

## Known limits

Automatic default-output changes use a Windows compatibility interface that may be unavailable. If no safe physical device is found, check the displayed warning and choose one manually. Applications pinned to an output can ignore changes to system defaults. A forced termination may leave a temporary mute or device selection in place.

Meeting output uses the OBS shared-memory interface. Competing writers, driver changes or a reader that cannot be detected can affect delivery or cause full-rate capture. Shut down other camera writers first. At a selected 60 fps source mode the 0.9.0 APK may still encode at 60 fps for a 30 fps preview. Prefer automatic mode for previews. Device-specific restrictions can affect background audio and USB debugging.

A fresh Windows installation, additional Android brands, Windows on ARM and real meeting clients still need separate validation. Only one phone at a time is supported.
