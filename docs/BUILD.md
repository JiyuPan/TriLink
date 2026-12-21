# Build from a clean checkout

Run the following from the repository root. Use PowerShell 7.3 or newer. Paths containing spaces are supported. The scripts do not need administrator access and do not install dependencies.

## Desktop and tests

Install a current Visual Studio edition or Build Tools with the **Desktop development with C++** workload, x64 MSVC, Windows SDK and C++/WinRT headers. Use a Windows x64 host and Node.js 22 or 24 for the browser tests. The desktop build uses the static C++ runtime, the Windows multimedia stack and delay-loaded D3D11 and Media Foundation.

```powershell
node tests/repository.test.cjs
node tests/audio.test.cjs
node tests/phone_power.cjs
pwsh -NoProfile -File ./scripts/build-windows.ps1 -Test
```

The build finds Visual Studio using vswhere and imports the developer shell into the child process. If needed, launch the x64 Developer PowerShell for Visual Studio first. The executable and runtime assets go to `build/windows`. Its `obj` subdirectory holds intermediates and a device-free console test. Pass `-OutDir` to redirect the entire build. Use the [packaging script](RELEASING.md) to select distributable files.

The web tests use Node built-ins. No npm install is required. The host test compiles the real parsers into a separate console binary. It does not start the application, listen on ports or contact ADB.

## Android

Install [JDK 17](https://adoptium.net/temurin/releases/?version=17) and an [Android SDK](https://developer.android.com/tools) containing Android 35 and Build Tools 35.0.0. Point `JAVA_HOME` at the JDK and `ANDROID_HOME` at the SDK. No Gradle daemon or extra repository dependency is needed.

```powershell
pwsh -NoProfile -File ./scripts/build-android.ps1
```

The build runs the device-free volume tests against the compiled Android classes. Test code stays outside the APK. The default result is an aligned, unsigned `build/android/TriLink-unsigned.apk`. For a disposable test installation, add `-DebugSign`. This also creates `TriLink-debug.apk` with a new temporary certificate. A debug build cannot replace an existing installation signed with another key. Use a separate test device or profile. Keep official signing materials out of the repository.

For custom tool locations, pass `-SdkRoot` or both `-BuildTools` (directory) and `-AndroidJar` (file). The script accepts `-JavaHome` and `-OutDir`. The minimum Android API is 26, target API 35. A Camera2 deprecation warning is expected from the current compatibility path.

## Automation

[CI](../.github/workflows/ci.yml) runs host, repository and browser checks on Windows and builds the unsigned companion on Ubuntu. The automatic jobs have read-only repository permissions and contain no release credentials. Only an explicit manual workflow run retains the desktop test ZIP as a short-lived Actions artifact. The workflow never publishes a GitHub Release. The full signed companion is checked locally during release preparation.
