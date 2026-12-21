# Release procedure

## Verify a download

Compare the SHA-256 values of the ZIP and the standalone APK with the publisher’s SHA256SUMS.txt. Use a trusted channel for the expected values. In PowerShell, run this in the download directory.

```powershell
Get-FileHash -Algorithm SHA256 -LiteralPath ./TriLink-v0.14.1-beta.1-Windows-x64.zip
Get-FileHash -Algorithm SHA256 -LiteralPath ./TriLink-Android-v0.11.0.apk
```

The current Android 0.11.0 public signing certificate SHA-256 fingerprint is
`55cf1bd8db0716d941c2cae57d46a70ed0395ef6d2e50e3df554bd23567345c3`.
Check the APK using [apksigner](https://developer.android.com/tools/apksigner) from an installed Android SDK.

```powershell
apksigner verify --verbose --print-certs ./TriLink-Android-v0.11.0.apk
```

The Windows executable does not have a publisher signature. If the origin of a download is uncertain, stop and verify the source before running it.

## Maintainer checklist

1. Start from a clean checkout of the intended revision. Follow [Build](BUILD.md) including all tests. Check the Windows resource version and UI, Android manifest, package script, quick start and changelog together.
2. For the current release, supply the original signed 0.11.0 APK through a local path. No production signing key is needed to assemble this release. Verify the signer and SHA-256 before packaging. Store keys and recoverable backups outside the checkout and CI. See [Android signing guidance](https://developer.android.com/studio/publish/app-signing).
3. Run the command below with an empty destination. The script checks the approved APK digest and compares every non-signature payload entry with the new unsigned build. It writes a portable ZIP, a standalone APK and SHA256SUMS.txt. Review the ZIP entries and verify both hashes.

```powershell
pwsh -NoProfile -File ./scripts/package.ps1 -SignedApk $env:TRILINK_SIGNED_APK
```

Default input directories are `build/windows` and `build/android`. The default destination is `dist`. Override them with `-WindowsDir`, `-UnsignedApk` and `-OutDir`. The signed input stays outside the repository. `-DesktopOnly` produces a clearly named desktop CI archive without an APK.

4. For a future Android update, increase the version code, build and sign offline using the established certificate, verify the result and review the approved file digest in the packaging script. A different build tool revision can change the payload. Investigate mismatches before approving new binaries.
5. Exercise the [manual checks](TESTING.md) on a clean PC with a second phone when possible. Verify that only the intended public sources and documentation are tracked. Do not distribute ADB, SDK tools, driver installers, local reports, browser profiles, user configuration or signing materials.
6. For a public repository, configure a private reporting channel and enable available secret scanning and push protection. Review the initial owner, license, commit attribution and visibility before setting a remote. A local build or tag never authorizes publishing.

## Beta release notes

Windows 0.14.1 and Android 0.11.0 include Windows output switching with VB-CABLE, more precise volume control, silence suppression and lower preview overhead. The portable Windows ZIP includes the signed companion. Users should update both ends. The interface is in Simplified Chinese. USB debugging and ADB are required. Virtual audio and camera drivers are optional. See [testing limits](TESTING.md) and [security notes](../SECURITY.md).
