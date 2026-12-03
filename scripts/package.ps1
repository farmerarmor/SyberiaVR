param(
    [string]$BinaryDirectory = (Join-Path $PSScriptRoot '../build/bin/Release'),
    [string]$Version = '0.1.0'
)

$ErrorActionPreference = 'Stop'
if ($Version -notmatch '^\d+\.\d+\.\d+(?:-[a-zA-Z0-9.]+)?$') {
    throw 'Invalid version'
}

$project = Split-Path -Parent $PSScriptRoot
$output = Join-Path $project 'dist'
$name = "SyberiaVR-$Version"
$payload = Join-Path $output $name
$archive = "$payload.zip"
if ((Test-Path -LiteralPath $payload) -or (Test-Path -LiteralPath $archive)) {
    throw "Package path already exists for $name"
}

$executables = @(
    'SyberiaVR.dll',
    'SyberiaVRLauncher.exe',
    'SyberiaShaderHunter.dll',
    'SyberiaShaderHunterControl.exe',
    'SyberiaShaderHunterLauncher.exe',
    'nvngx_dlss.dll'
)
$files = @(
    'Launch Syberia VR.cmd',
    'Shader Hunter.cmd',
    'SyberiaVR.ini',
    'ShaderBlocklist.txt',
    'README.md',
    'THIRD-PARTY.md',
    'vendor/minhook/LICENSE.txt',
    'vendor/openxr/LICENSE',
    'vendor/openxr/COPYING.adoc',
    'vendor/nvapi/License.txt',
    'vendor/nvapi/UPSTREAM.txt',
    'vendor/dlss/LICENSE.txt',
    'vendor/dlss/provenance.json'
)

foreach ($file in $executables) {
    if (!(Test-Path -LiteralPath (Join-Path $BinaryDirectory $file) -PathType Leaf)) {
        throw "Missing built file $file"
    }
}

New-Item -ItemType Directory -Path $payload -Force | Out-Null
foreach ($file in $executables) {
    Copy-Item -LiteralPath (Join-Path $BinaryDirectory $file) -Destination (Join-Path $payload $file)
}
foreach ($file in $files) {
    $target = Join-Path $payload $file
    New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $project $file) -Destination $target
}

$checksums = foreach ($file in ($executables + $files | Sort-Object)) {
    $hash = (Get-FileHash -LiteralPath (Join-Path $payload $file)).Hash.ToLowerInvariant()
    "$hash  $file"
}
$checksums | Set-Content -LiteralPath (Join-Path $payload 'SHA256SUMS.txt') -Encoding ASCII
Compress-Archive -LiteralPath $payload -DestinationPath $archive
$zipHash = (Get-FileHash -LiteralPath $archive).Hash.ToLowerInvariant()
"$zipHash  $name.zip" | Set-Content -LiteralPath "$archive.sha256" -Encoding ASCII
Write-Output "Packaged $archive"
