#requires -Version 7.3
[CmdletBinding()]
param([string]$OutDir = (Join-Path $PSScriptRoot '../build/windows'), [switch]$Test)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
if (-not $IsWindows -or -not [Environment]::Is64BitOperatingSystem) {
    throw 'Use Windows x64 with MSVC and a Windows SDK.'
}
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$out = [IO.Path]::GetFullPath($OutDir, $PWD.Path)
$obj = Join-Path $out 'obj'
foreach ($dir in @($obj, "$out/app/web", "$out/app/tools")) {
    [IO.Directory]::CreateDirectory($dir) | Out-Null
}

# Use the installed Microsoft toolchain. No package downloads or machine-wide changes.
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x64' -or !(Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (!(Test-Path -LiteralPath $vswhere)) { throw 'Install the Visual Studio C++ desktop workload.' }
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (!$vs) { throw 'MSVC x64 tools were not found.' }
    Import-Module (Join-Path $vs 'Common7/Tools/Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=amd64 -host_arch=amd64 -no_logo' | Out-Null
}
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x64') { throw 'Wrong Visual Studio target architecture.' }
$flags = @('/nologo','/std:c++20','/O2','/MT','/EHsc','/utf-8','/DUNICODE','/D_UNICODE',
           '/DNOMINMAX','/D_WIN32_WINNT=0x0A00','/W4','/GS','/guard:cf','/c')
$linkFlags = @('/nologo','/INCREMENTAL:NO','/OPT:REF','/OPT:ICF','/MANIFEST:EMBED','/DYNAMICBASE',
               '/HIGHENTROPYVA','/NXCOMPAT','/guard:cf','/DELAYLOAD:mfplat.dll','/DELAYLOAD:d3d11.dll')
Push-Location -LiteralPath (Join-Path $root 'windows')
try {
    & rc.exe /nologo /fo "$obj/TriLink.res" TriLink.rc
    foreach ($name in 'NativeUI','NativeAudio','NativeVideo','Host') {
        & cl.exe @flags "/Fo$obj/$name.obj" "$name.cpp"
    }
    $objects = @("$obj/NativeAudio.obj","$obj/NativeVideo.obj")
    & link.exe @linkFlags /SUBSYSTEM:WINDOWS "/OUT:$out/TriLink.exe" @objects "$obj/Host.obj" "$obj/NativeUI.obj" "$obj/TriLink.res"
    if ($Test) {
        & cl.exe @flags "/Fo$obj/host.test.obj" "$root/tests/host.test.cpp"
        & link.exe @linkFlags /SUBSYSTEM:CONSOLE "/OUT:$obj/host.test.exe" @objects "$obj/host.test.obj" user32.lib runtimeobject.lib
        & "$obj/host.test.exe"
    }
} finally { Pop-Location }

Copy-Item -LiteralPath "$root/windows/TriLink.ico" -Destination "$out/app/"
foreach ($page in 'index.html','phone.html','audio.js','host.js','phone.js','style.css') {
    Copy-Item -LiteralPath "$root/web/$page" -Destination "$out/app/web/"
}
Copy-Item -LiteralPath "$root/docs/ADB.txt" -Destination "$out/app/tools/README.txt"
Write-Host "Windows x64 ready in $out"
