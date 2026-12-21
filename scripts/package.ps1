#requires -Version 7.3
<#
.SYNOPSIS
Assemble the desktop kit from a strict allowlist. Expects an existing build.
Use -DesktopOnly for CI, or provide the approved signed APK for a full release.
#>
[CmdletBinding(DefaultParameterSetName='Release')]
param(
    [string]$WindowsDir = (Join-Path $PSScriptRoot '../build/windows'),
    [string]$OutDir = (Join-Path $PSScriptRoot '../dist'),
    [Parameter(Mandatory,ParameterSetName='Release')][string]$SignedApk,
    [Parameter(ParameterSetName='Release')][string]$UnsignedApk = (Join-Path $PSScriptRoot '../build/android/TriLink-unsigned.apk'),
    [Parameter(Mandatory,ParameterSetName='Desktop')][switch]$DesktopOnly
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$win = (Resolve-Path -LiteralPath $WindowsDir).Path
$dest = [IO.Path]::GetFullPath($OutDir, $PWD.Path)
$version = '0.14.1'
$androidVersion = '0.11.0'
# Public file digest of the approved v2/v3-signed companion, never a signing secret.
$approved = '2190264ee13cf5ae194444b6cbc8bae2d9dd14af62a9c03d997e848373a74e2b'
$zipName = if ($DesktopOnly) { 'TriLink-CI-Windows-x64.zip' } else { "TriLink-v$version-beta.1-Windows-x64.zip" }
$apkName = "TriLink-Android-v$androidVersion.apk"
$names = @($zipName)
if (!$DesktopOnly) { $names += $apkName }
foreach ($file in ($names + 'SHA256SUMS.txt')) {
    if (Test-Path -LiteralPath (Join-Path $dest $file)) { throw "Destination already contains $file. Choose an empty output directory." }
}
if ([Diagnostics.FileVersionInfo]::GetVersionInfo("$win/TriLink.exe").ProductVersion -ne $version) {
    throw 'Unexpected Windows version.'
}
[xml]$manifest = Get-Content -Raw -LiteralPath "$root/android/AndroidManifest.xml"
if ($manifest.manifest.versionName -ne $androidVersion) { throw 'Unexpected Android version.' }

function Get-Payload([string]$Path) {
    $archive = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $Path).Path)
    try {
        $hashes = @{}
        foreach ($entry in $archive.Entries) {
            $name = $entry.FullName
            if ($name -cmatch '^META-INF/(MANIFEST\.MF|TRILINK\.(SF|RSA))$') { continue }
            if ($hashes.ContainsKey($name) -or $entry.Length -gt 32MB) { throw 'Invalid APK entry.' }
            $stream = $entry.Open()
            try { $hashes[$name] = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($stream)) }
            finally { $stream.Dispose() }
        }
        if (!$hashes.ContainsKey('classes.dex') -or !$hashes.ContainsKey('AndroidManifest.xml')) { throw 'Incomplete APK.' }
        return $hashes
    } finally { $archive.Dispose() }
}

$files = [ordered]@{
    'TriLink.exe' = "$win/TriLink.exe"
    'app/TriLink.ico' = "$root/windows/TriLink.ico"
    'app/tools/README.txt' = "$root/docs/ADB.txt"
    'START-HERE.txt' = "$root/docs/START-HERE.txt"
    'LICENSE' = "$root/LICENSE"
    'NOTICE.md' = "$root/docs/NOTICE.md"
}
foreach ($name in 'index.html','phone.html','host.js','phone.js','audio.js','style.css') {
    $files["app/web/$name"] = "$root/web/$name"
}
if (!$DesktopOnly) {
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $SignedApk).Hash -ne $approved) {
        throw 'The signed APK is not the approved companion. Check the release documentation.'
    }
    $expected = Get-Payload $UnsignedApk
    $actual = Get-Payload $SignedApk
    if ($expected.Count -ne $actual.Count) { throw 'APK file set changed.' }
    foreach ($path in $expected.Keys) {
        if ($expected[$path] -cne $actual[$path]) { throw "APK differs from the local build at $path." }
    }
    $files['TriLink.apk'] = (Resolve-Path -LiteralPath $SignedApk).Path
}
foreach ($path in $files.Values) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf) -or ((Get-Item -LiteralPath $path).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Expected regular file $path"
    }
}

[IO.Directory]::CreateDirectory($dest) | Out-Null
$zip = [IO.Compression.ZipFile]::Open((Join-Path $dest $zipName), 'Create')
try {
    foreach ($item in $files.GetEnumerator()) {
        [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,$item.Value,('TriLink/'+$item.Key),'Optimal') | Out-Null
    }
} finally { $zip.Dispose() }

$check = [IO.Compression.ZipFile]::OpenRead((Join-Path $dest $zipName))
try {
    if ($check.Entries.Count -ne $files.Count) { throw 'Release file count mismatch.' }
    foreach ($item in $files.GetEnumerator()) {
        $stream = $check.GetEntry('TriLink/'+$item.Key).Open()
        try { $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($stream)) }
        finally { $stream.Dispose() }
        if ($hash -ne (Get-FileHash -LiteralPath $item.Value -Algorithm SHA256).Hash) { throw 'Archive verification failed.' }
        if ($item.Key -eq 'TriLink.apk' -and $hash -ne $approved) { throw 'Unexpected packaged APK.' }
    }
} finally { $check.Dispose() }
if (!$DesktopOnly) {
    [IO.File]::Copy($files['TriLink.apk'],(Join-Path $dest $apkName),$false)
    if ((Get-FileHash -LiteralPath (Join-Path $dest $apkName)).Hash -ne $approved) { throw 'APK verification failed.' }
}
$lines = foreach ($name in $names) {
    $sha = (Get-FileHash -LiteralPath (Join-Path $dest $name) -Algorithm SHA256).Hash.ToLowerInvariant()
    "$sha  $name"
}
[IO.File]::WriteAllLines((Join-Path $dest 'SHA256SUMS.txt'), [string[]]$lines, [Text.Encoding]::ASCII)
$lines
