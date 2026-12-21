#requires -Version 7.3
<#
.SYNOPSIS
Build an aligned unsigned APK with Android SDK 35, Build Tools 35.0.0 and JDK 17.
.EXAMPLE
pwsh -NoProfile -File ./scripts/build-android.ps1 -DebugSign
.NOTES
-BuildTools accepts a revision or a directory. Explicit paths are relative to the
calling directory. Debug signing uses a fresh disposable key on every invocation.
#>
[CmdletBinding()]
param(
    [string]$SdkRoot = ($env:ANDROID_HOME ?? $env:ANDROID_SDK_ROOT),
    [string]$BuildTools = '35.0.0',
    [string]$AndroidJar,
    [string]$JavaHome = $env:JAVA_HOME,
    [string]$OutDir = (Join-Path $PSScriptRoot '../build/android'),
    [switch]$DebugSign
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Get-BuildPath([string]$Path) {
    if ([string]::IsNullOrWhiteSpace($Path)) { throw 'An empty path is not valid.' }
    $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
}

function Require-BuildFile([string]$Path) {
    if (![IO.File]::Exists($Path)) { throw "Missing build input: $Path" }
    $Path
}

function Invoke-BuildTool([string]$Tool, [string[]]$Arguments) {
    & $Tool @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$(Split-Path $Tool -Leaf) exited with $LASTEXITCODE." }
}

$src = Get-BuildPath (Join-Path $PSScriptRoot '../android')
$out = [IO.Path]::TrimEndingDirectorySeparator((Get-BuildPath $OutDir))
if ($out -eq [IO.Path]::GetPathRoot($out) -or $out -eq $src -or
    $out.StartsWith($src + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Choose a dedicated output directory outside the source directory.'
}
if (!$JavaHome) { throw 'Set JAVA_HOME or pass -JavaHome with the path to JDK 17.' }
$jdk = Get-BuildPath $JavaHome
$release = Require-BuildFile (Join-Path $jdk 'release')
if ([IO.File]::ReadAllText($release) -notmatch '(?m)^JAVA_VERSION="17[."]') {
    throw 'This build requires JDK 17.'
}
$revision = $BuildTools -match '^\d+\.\d+\.\d+$'
if (!$AndroidJar -or $revision) {
    if (!$SdkRoot -and $IsWindows) {
        $SdkRoot = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Android/Sdk'
    }
    if (!$SdkRoot) { throw 'Set ANDROID_HOME or pass -SdkRoot for the Android SDK.' }
    $SdkRoot = Get-BuildPath $SdkRoot
    if (!$AndroidJar) { $AndroidJar = Join-Path $SdkRoot 'platforms/android-35/android.jar' }
    if ($revision) { $BuildTools = Join-Path $SdkRoot "build-tools/$BuildTools" }
}
$bt = Get-BuildPath $BuildTools
$platform = Require-BuildFile (Get-BuildPath $AndroidJar)
$ext = $IsWindows ? '.exe' : ''
$aapt = Require-BuildFile (Join-Path $bt "aapt2$ext")
$align = Require-BuildFile (Join-Path $bt "zipalign$ext")
$stubs = Require-BuildFile (Join-Path $bt 'core-lambda-stubs.jar')
$d8 = Require-BuildFile (Join-Path $bt 'lib/d8.jar')
$java = Require-BuildFile (Join-Path $jdk "bin/java$ext")
$javac = Require-BuildFile (Join-Path $jdk "bin/javac$ext")
$jar = Require-BuildFile (Join-Path $jdk "bin/jar$ext")
$manifest = Require-BuildFile (Join-Path $src 'AndroidManifest.xml')
$icon = Require-BuildFile (Join-Path $src 'drawable_trilink.xml')
$sources = @(Get-ChildItem -LiteralPath $src -File -Filter '*.java' | Sort-Object Name -CaseSensitive | ForEach-Object FullName)
if (!$sources.Count) { throw "No Java sources in $src" }
if ($DebugSign) {
    $keytool = Require-BuildFile (Join-Path $jdk "bin/keytool$ext")
    $signer = Require-BuildFile (Join-Path $bt 'lib/apksigner.jar')
}

# Never empty the destination. Each build owns exactly one fresh scratch directory.
[IO.Directory]::CreateDirectory($out) | Out-Null
if ([IO.File]::GetAttributes($out) -band [IO.FileAttributes]::ReparsePoint) {
    throw 'Specify the real output directory instead of a link or junction.'
}
$name = '.trilink-' + [Guid]::NewGuid().ToString('N')
$scratch = Join-Path $out $name
$saved = @{}
foreach ($key in 'TEMP','TMP','TMPDIR') { $saved[$key] = [Environment]::GetEnvironmentVariable($key) }
$pushed = $false
$outputs = @('TriLink-unsigned.apk')
New-Item -ItemType Directory -Path $scratch -ErrorAction Stop | Out-Null
try {
    Push-Location -LiteralPath $scratch
    $pushed = $true
    foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key, $scratch) }
    foreach ($path in 'classes','dex','res/drawable') {
        [IO.Directory]::CreateDirectory((Join-Path $scratch $path)) | Out-Null
    }
    $vm = @('-XX:-UsePerfData','-Djava.io.tmpdir=.','-Duser.home=.','-Duser.language=en')
    $toolVm = @($vm | ForEach-Object { "-J$_" })
    Copy-Item -LiteralPath $icon -Destination 'res/drawable/trilink.xml'
    Invoke-BuildTool $aapt @('compile','--dir','res','-o','res.zip')
    Invoke-BuildTool $aapt @('link','-I',$platform,'--manifest',$manifest,'-o','base.apk','res.zip')
    $boot = $stubs + [IO.Path]::PathSeparator + $platform
    Invoke-BuildTool $javac ($toolVm + @('-encoding','UTF-8','-source','8','-target','8',
        '-bootclasspath',$boot,'-d','classes') + $sources)
    Invoke-BuildTool $jar ($toolVm + @('cf','classes.jar','-C','classes','.'))
    # Run the volume tests against the compiled app classes, outside the APK.
    $test = Require-BuildFile (Get-BuildPath (Join-Path $PSScriptRoot '../tests/PlaybackLevelTest.java'))
    Invoke-BuildTool $javac ($toolVm + @('-encoding','UTF-8','-cp','classes','-d','.', $test))
    Invoke-BuildTool $java ($vm + @('-cp',('.' + [IO.Path]::PathSeparator + 'classes'),'io.trilink.usb.PlaybackLevelTest'))
    Invoke-BuildTool $java ($vm + @('-Xmx384m','-cp',$d8,'com.android.tools.r8.D8',
        '--release','--thread-count','1','--min-api','26','--lib',$platform,'--output','dex','classes.jar'))
    $apk = [IO.Compression.ZipFile]::Open((Join-Path $scratch 'base.apk'), 'Update')
    try {
        foreach ($file in Get-ChildItem -LiteralPath 'dex' -File -Filter 'classes*.dex') {
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($apk, $file.FullName, $file.Name) | Out-Null
        }
        if (!$apk.GetEntry('classes.dex')) { throw 'No classes.dex produced.' }
    } finally { $apk.Dispose() }
    Invoke-BuildTool $align @('4','base.apk','TriLink-unsigned.apk')
    Invoke-BuildTool $align @('-c','4','TriLink-unsigned.apk')

    if ($DebugSign) {
        # Pass the disposable password by environment variable, never by command line.
        $secretName = 'TRILINK_DEBUG_' + [Guid]::NewGuid().ToString('N')
        [Environment]::SetEnvironmentVariable($secretName,
            [Convert]::ToBase64String([Security.Cryptography.RandomNumberGenerator]::GetBytes(32)))
        try {
            Invoke-BuildTool $keytool ($toolVm + @('-genkeypair','-keystore','debug.p12',
                '-storetype','PKCS12','-storepass:env',$secretName,'-alias','trilink-debug',
                '-keyalg','RSA','-keysize','2048','-validity','365','-dname','CN=TriLink Temporary Debug'))
            Invoke-BuildTool $java ($vm + @('-jar',$signer,'sign','--ks','debug.p12',
                '--ks-pass',"env:$secretName",'--ks-key-alias','trilink-debug',
                '--v4-signing-enabled','false','--out','TriLink-debug.apk','TriLink-unsigned.apk'))
        } finally { [Environment]::SetEnvironmentVariable($secretName, $null) }
        Invoke-BuildTool $java ($vm + @('-jar',$signer,'verify','--verbose','TriLink-debug.apk'))
        Invoke-BuildTool $align @('-c','4','TriLink-debug.apk')
        $outputs += 'TriLink-debug.apk'
    }
    foreach ($file in $outputs) {
        $destination = Join-Path $out $file
        [IO.File]::Move((Join-Path $scratch $file), $destination, $true)
        Get-Item -LiteralPath $destination | Select-Object FullName, Length
    }
} finally {
    foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key, $saved[$key]) }
    if ($pushed) { Pop-Location }
    $dir = Get-Item -LiteralPath $scratch -Force
    if ($dir.Parent.FullName -eq $out -and $dir.Name -ceq $name -and
        !($dir.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        Remove-Item -LiteralPath $dir.FullName -Recurse -Force
    }
}
