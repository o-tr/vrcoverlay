# PowerShell 7, run after a Release build. Package only named public assets.
param([string]$Build=(Join-Path $PSScriptRoot '../build'))
$ErrorActionPreference='Stop'
$project=(Resolve-Path "$PSScriptRoot/..").Path
$buildRoot=(Resolve-Path $Build).Path
$bin=Join-Path $buildRoot 'Release'
$target=Join-Path $buildRoot 'OverlaySync'
$archive=Join-Path $buildRoot 'OverlaySync.zip'
$files=[ordered]@{}
$files['url-patterns.txt']=Join-Path $project 'url-patterns.txt'
foreach($name in 'overlaysync.exe','openvr_api.dll'){
    $files[$name]=Join-Path $bin $name
}
$files['MPL-2.0.txt']=Join-Path $project 'LICENSE'
# The Valve license applies to OpenVR. Do not present it as the app's license.
$files['OpenVR-LICENSE.txt']=Join-Path $project 'vendor/LICENSE'
$files['WebView2-LICENSE.txt']=Join-Path $project 'vendor/webview2/LICENSE.txt'
foreach($name in 'ZXing-LICENSE.txt','ZXing-NOTICES.txt'){
    $files[$name]=Join-Path $project "vendor/$name"
}
$files['README.md']=Join-Path $project 'README.md'
foreach($name in $files.Keys) {
    if(!(Test-Path -LiteralPath $files[$name] -PathType Leaf)){throw "Missing $name"}
}
# Source locations can survive optimization, even without a PDB.
$bytes=[IO.File]::ReadAllBytes($files['overlaysync.exe'])
foreach($text in @([Text.Encoding]::UTF8.GetString($bytes),
                   [Text.Encoding]::Unicode.GetString($bytes),
                   [Text.Encoding]::Unicode.GetString($bytes,1,$bytes.Length-1))) {
    $paths=$text.Replace('/','\')
    if($paths -match '[A-Za-z]:\\Users\\' -or
       $paths -match '[A-Za-z]:\\[^\x00\r\n]{0,200}\\cppwinrt\\winrt\\' -or
       $paths.Contains("$project\",[StringComparison]::OrdinalIgnoreCase) -or
       $paths.Contains("$buildRoot\",[StringComparison]::OrdinalIgnoreCase)) {
        throw 'Local path in overlaysync.exe. Rebuild Release with source path mapping before packaging.'
    }
}
$null=New-Item -ItemType Directory -Force $target
$temp=Join-Path $buildRoot ("bundle-"+[guid]::NewGuid().ToString('N')+".zip")
$zip=[IO.Compression.ZipFile]::Open($temp,[IO.Compression.ZipArchiveMode]::Create)
try {
    foreach($name in $files.Keys) {
        $to=Join-Path $target $name
        Copy-Item -LiteralPath $files[$name] -Destination $to
        $null=[IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,$to,"OverlaySync/$name")
    }
} finally {$zip.Dispose()}
$zip=[IO.Compression.ZipFile]::OpenRead($temp)
try {
    if($zip.Entries.Count -ne $files.Count){throw 'Incomplete archive'}
    foreach($name in $files.Keys) {
        $entry=$zip.GetEntry("OverlaySync/$name")
        $stream=$entry.Open()
        try {
            $stored=(Get-FileHash -InputStream $stream -Algorithm SHA256).Hash
            if($stored -ne (Get-FileHash -LiteralPath $files[$name]).Hash){throw "Invalid zip entry $name"}
        } finally {$stream.Dispose()}
    }
} finally {$zip.Dispose()}
Move-Item -LiteralPath $temp -Destination $archive -Force
Get-Item -LiteralPath $archive | Select-Object FullName,Length
Write-Host "Verified $($files.Count) files"
