#Requires -Version 7.4
# Build the same distributable locally and on a Windows GitHub runner.
param(
    [string]$Build=(Join-Path $PSScriptRoot '../build/ci'),
    [string]$Tag='',
    [string]$ReShadeSDK=''
)
$ErrorActionPreference='Stop'
$PSNativeCommandUseErrorActionPreference=$true
$project=(Resolve-Path -LiteralPath "$PSScriptRoot/..").Path
$root=[IO.Path]::GetFullPath($Build,$PWD.Path)
$node=(Get-Command node.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
# CMake selects the installed Visual Studio version on each Windows image.
cmake -S $project -B $root -A x64 "-DNODE_EXECUTABLE:FILEPATH=$node" "-DOVERLAYSYNC_RESHADE_SDK:PATH=$ReShadeSDK"
$version=(Get-Content -LiteralPath "$root/version.txt" -Raw).Trim()
if($version -cnotmatch '^[0-9]+\.[0-9]+\.[0-9]+$'){throw 'Invalid CMake version'}
if($Tag -and $Tag -cne "v$version"){throw "Tag $Tag does not match project version v$version"}
$notes=Join-Path $project "releases/v$version.md"
if(!(Test-Path -LiteralPath $notes -PathType Leaf) -or !(Get-Content -LiteralPath $notes -Raw).Trim()){
    throw "Missing release notes for v$version"
}

cmake --build $root --config Release
ctest --test-dir $root -C Release --no-tests=error --output-on-failure
& "$PSScriptRoot/package.ps1" -Build $root

# Exercise the actual archive from an empty directory, not the compiler output.
$check=Join-Path $root ("check-"+[guid]::NewGuid().ToString('N'))
$app=Join-Path $check 'OverlaySync'
try {
    [IO.Compression.ZipFile]::ExtractToDirectory("$root/OverlaySync.zip",$check)
    $info=(Get-Item -LiteralPath "$app/overlaysync.exe").VersionInfo
    if($info.ProductVersion -cne $version -or $info.OriginalFilename -cne 'overlaysync.exe'){
        throw 'Version information mismatch in overlaysync.exe'
    }
    # A package must have no non-QR playback entry points.
    & {
        $PSNativeCommandUseErrorActionPreference=$false
        foreach($flag in '--url','--catalog','--anchor-id','--qr-origin','--firefox','--pick','--hwnd','--scene-view','--scene-columns') {
            & "$app/overlaysync.exe" $flag 'unsupported'
            if($LASTEXITCODE -ne 2){throw "Unexpected support for $flag"}
        }
    }
    $patterns=@(& "$root/Release/anchor-board.exe" --qr-patterns "$app/url-patterns.txt" --list-patterns)
    if(!$patterns.Count){throw 'No playback URL pattern in the package'}
    $url=$patterns[0].Replace('{digits}','7').Replace('{slug}','x')
    & "$root/Release/anchor-board.exe" --qr-patterns "$app/url-patterns.txt" --url $url --gray 3 |
        & "$root/Release/anchor-tests.exe" --url-frames $url 0 1 3
} finally {
    if((Test-Path -LiteralPath $check) -and
       [IO.Path]::GetDirectoryName($check) -eq $root -and
       [IO.Path]::GetFileName($check) -cmatch '^check-[a-f0-9]{32}$'){
        Remove-Item -LiteralPath $check -Recurse -Force
    }
}

$dist=Join-Path $root 'dist'
$null=New-Item -ItemType Directory -Force -Path $dist
$file="OverlaySync-v$version-windows-x64.zip"
Copy-Item -LiteralPath "$root/OverlaySync.zip" -Destination "$dist/$file" -Force
$sha=(Get-FileHash -LiteralPath "$dist/$file" -Algorithm SHA256).Hash.ToLowerInvariant()
"$sha  $file" | Set-Content -LiteralPath "$dist/$file.sha256" -Encoding ascii
Copy-Item -LiteralPath $notes -Destination "$dist/release-notes.md" -Force
Write-Host "Verified $dist/$file ($sha)"
