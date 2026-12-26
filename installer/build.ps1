#Requires -Version 7.4
# A local build never installs the application or changes SteamVR.
param(
    [string]$Build=(Join-Path $PSScriptRoot '../build/installer/viewer'),
    [string]$Tools=(Join-Path $PSScriptRoot '../build/installer-tools'),
    [string]$Tag=''
)
$ErrorActionPreference='Stop'
$PSNativeCommandUseErrorActionPreference=$true
$root=[IO.Path]::GetFullPath($Build,$PWD.Path)
$cache=[IO.Path]::GetFullPath($Tools,$PWD.Path)
& "$PSScriptRoot/dependencies.ps1" -Tools $cache
& "$PSScriptRoot/../tests/ci.ps1" -Build $root -Tag $Tag -ReShadeSDK $cache

$dist=Join-Path $root 'dist'
$version=(Get-Content -LiteralPath "$root/version.txt" -Raw).Trim()
$installer="OverlaySync-v$version-windows-x64-setup.exe"
function Confirm-PublicBinary([string]$Path) {
    $file=Get-Item -LiteralPath $Path
    # Inno Setup pads the version string in its loader resource.
    if($file.VersionInfo.ProductVersion.Trim() -cne $version){throw "Wrong version for $($file.Name)"}
    $bytes=[IO.File]::ReadAllBytes($file.FullName)
    foreach($s in @([Text.Encoding]::UTF8.GetString($bytes),
                    [Text.Encoding]::Unicode.GetString($bytes),
                    [Text.Encoding]::Unicode.GetString($bytes,1,$bytes.Length-1))) {
        $pathText=$s.Replace('/','\')
        if($pathText -match '(?i)[a-z]:\\Users\\' -or $pathText.Contains($root,[StringComparison]::OrdinalIgnoreCase) -or
           $pathText.Contains($cache,[StringComparison]::OrdinalIgnoreCase) -or
           $pathText.Contains($PSScriptRoot,[StringComparison]::OrdinalIgnoreCase)) {
            throw "Build-machine path in $($file.Name)"
        }
    }
}
foreach($binary in 'OverlaySync.addon64','steamvr-path.exe','overlaysync.exe') {
    Confirm-PublicBinary "$root/Release/$binary"
}
& "$cache/inno/ISCC.exe" /Q "/DProductVersion=$version" "/DBuild=$root" "/DTools=$cache" "/DDist=$dist" "$PSScriptRoot/OverlaySync.iss"
$path=Join-Path $dist $installer
Confirm-PublicBinary $path
$sha=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
"$sha  $installer" | Set-Content -LiteralPath "$path.sha256" -Encoding ascii
Write-Host "Verified $path ($sha)"
