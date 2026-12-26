#Requires -Version 7.4
# Integration test for a private copy of SteamVR. The fixture installer
# refuses any destination outside its own new directory. It creates no
# start menu/registry entry and never starts WebView2 or SteamVR.
param(
    [string]$Build=(Join-Path $PSScriptRoot '../build/installer/viewer'),
    [string]$Tools=(Join-Path $PSScriptRoot '../build/installer-tools')
)
$ErrorActionPreference='Stop'
$buildRoot=(Resolve-Path -LiteralPath $Build).Path
$cache=(Resolve-Path -LiteralPath $Tools).Path
$version=(Get-Content -LiteralPath "$buildRoot/version.txt" -Raw).Trim()
$project=(Resolve-Path -LiteralPath "$PSScriptRoot/..").Path
$work=Join-Path $project 'build\installer'
$runtime=Join-Path $project 'build\motion-test\runtime\bin\win64'
foreach($dir in "$project\build",$work) {
    if((Test-Path -LiteralPath $dir) -and (Get-Item -LiteralPath $dir).LinkType){throw 'Unexpected fixture link'}
}
$lab=(New-Item -ItemType Directory -Path (Join-Path $work ('test-テスト フォルダー-'+[guid]::NewGuid().ToString('N')))).FullName
$bin=(New-Item -ItemType Directory -Path "$lab\steamvr\bin\win64").FullName
$viewer=Join-Path $lab 'viewer'
foreach($file in 'vrserver.exe','vrcompositor.exe','vrpathreg.exe') {
    Copy-Item -LiteralPath (Join-Path $runtime $file) -Destination $bin
}
$env:VR_OVERRIDE=Join-Path $lab 'steamvr'
$env:VR_RUNTIME_PATH=$env:VR_OVERRIDE
$env:VR_PATHREG_OVERRIDE=Join-Path $lab 'openvrpaths.vrpath'
$env:VR_CONFIG_PATH=$lab
$env:VR_LOG_PATH=$lab
@{runtime=@($env:VR_OVERRIDE);config=@($lab);log=@($lab);external_drivers=@();version=1;jsonid='vrpathreg'} |
    ConvertTo-Json | Set-Content -LiteralPath $env:VR_PATHREG_OVERRIDE -Encoding utf8NoBOM
$probe=& "$buildRoot/Release/steamvr-path.exe"
if($LASTEXITCODE -or $probe -ne $bin){throw 'The OpenVR test path is not isolated'}
& "$cache/inno/ISCC.exe" /Q /DFixture "/DProductVersion=$version" "/DBuild=$buildRoot" "/DTools=$cache" "/DDist=$lab" "$PSScriptRoot/OverlaySync.iss"
if($LASTEXITCODE){throw 'Fixture compilation failed'}
$setup=Join-Path $lab 'Fixture.exe'

function Invoke-Fixture([string]$Step,[switch]$Conflict,[switch]$Remove,
                        [switch]$DeclineMPL,[switch]$DeclineReShade) {
    $app=if($Remove){Join-Path $viewer 'unins000.exe'}else{$setup}
    $log=Join-Path $lab "$Step.log"
    $options=@('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART','/SP-',('/LOG="'+$log+'"'))
    if(!$Remove -and !$DeclineMPL){$options+='/TestMPL=1'}
    if(!$Remove -and !$DeclineReShade){$options+='/TestReShade=1'}
    $p=Start-Process -FilePath $app -ArgumentList $options -WindowStyle Hidden -Wait -PassThru
    $text=Get-Content -LiteralPath $log -Raw
    if($DeclineMPL -or $DeclineReShade) {
        if(!$p.ExitCode -or !$text.Contains('両方の利用規約への同意が必要')){throw "Missing license check at $Step. See $log"}
        if($text.Contains('steamvr-path.exe')){throw "SteamVR detection started without consent at $Step"}
    } elseif($Conflict) {
        if(!$p.ExitCode -or !$text.Contains('既存のファイル')){throw "Expected a conflict at $Step. See $log"}
    } elseif($p.ExitCode){throw "Unexpected status $($p.ExitCode) at $Step. See $log"}
    Write-Host "$Step OK"
}
function Assert-Same([string]$Left,[string]$Right) {
    if((Get-FileHash -LiteralPath $Left).Hash -ne (Get-FileHash -LiteralPath $Right).Hash) {throw "File mismatch at $Left"}
}
function Assert-Absent([string]$Path) {
    if(Test-Path -LiteralPath $Path){throw "Unexpected file at $Path"}
}
function Assert-Payload {
    # Fixture redirects both Start menu shortcuts into the private app folder.
    $shell=New-Object -ComObject WScript.Shell
    foreach($name in 'OverlaySync','OverlaySync ログインと設定'){
        $link=Join-Path $viewer "$name.lnk"
        if(!(Test-Path -LiteralPath $link -PathType Leaf)){throw "Missing shortcut $name"}
        $shortcut=$shell.CreateShortcut($link)
        $expected=if($name -eq 'OverlaySync'){''}else{'--settings'}
        if($shortcut.TargetPath -ne (Join-Path $viewer 'overlaysync.exe') -or
           $shortcut.Arguments -cne $expected -or $shortcut.WorkingDirectory -ne $viewer){
            throw "Wrong target, arguments or working directory in $name"
        }
    }
    foreach($name in 'overlaysync.exe','openvr_api.dll','OpenVR-LICENSE.txt','WebView2-LICENSE.txt','ZXing-LICENSE.txt','ZXing-NOTICES.txt','README.md'){
        Assert-Same "$viewer/$name" "$buildRoot/OverlaySync/$name"
    }
    Assert-Same "$viewer/steamvr-path.exe" "$buildRoot/Release/steamvr-path.exe"
    Assert-Same "$viewer/MPL-2.0.txt" "$project/LICENSE"
    Assert-Same "$viewer/ReShade-LICENSE.txt" "$cache/ReShade-LICENSE.txt"
    Assert-Same "$bin/ReShade.ini" "$PSScriptRoot/ReShade.ini"
    Assert-Same "$bin/dxgi.dll" "$cache/ReShade64.dll"
    Assert-Same "$bin/OverlaySync.addon64" "$buildRoot/Release/OverlaySync.addon64"
    Assert-Absent "$viewer/driver_sweep.dll"
    Assert-Absent "$viewer/dxgi.dll"
    Assert-Absent "$bin/driver_sweep.dll"
    Assert-Absent "$lab/steamvr/drivers"
}

Invoke-Fixture 'no-consent' -DeclineMPL -DeclineReShade
Invoke-Fixture 'mpl-only' -DeclineReShade
Invoke-Fixture 'reshade-only' -DeclineMPL
foreach($item in "$bin/dxgi.dll","$bin/OverlaySync.addon64","$bin/ReShade.ini",$viewer){
    Assert-Absent $item
}
$foreign=Join-Path $lab 'foreign.txt'
'Unrelated files must survive setup and removal.' | Set-Content -LiteralPath $foreign
Copy-Item -LiteralPath $foreign -Destination "$bin/dxgi.dll"
Invoke-Fixture 'foreign-runtime' -Conflict
Assert-Same "$bin/dxgi.dll" $foreign
Assert-Absent "$viewer/overlaysync.exe"
Move-Item -LiteralPath "$bin/dxgi.dll" -Destination "$lab/foreign-runtime.txt"
Invoke-Fixture 'install'
Assert-Payload
Assert-Same "$viewer/url-patterns.txt" "$project/url-patterns.txt"
# Simulate an earlier installation. A matching name alone is never ownership.
Copy-Item -LiteralPath $foreign -Destination "$bin/VRCOverlay.addon64"
Invoke-Fixture 'foreign-previous-addon' -Conflict
Assert-Same "$bin/VRCOverlay.addon64" $foreign
Move-Item -LiteralPath "$bin/VRCOverlay.addon64" -Destination "$lab/foreign-previous-addon.txt"
Rename-Item -LiteralPath "$bin/OverlaySync.addon64" -NewName 'VRCOverlay.addon64'
$oldManifest=@('[Installed]',"Bin=$bin")
foreach($name in 'VRCOverlay.addon64','dxgi.dll','ReShade.ini'){
    $oldManifest+="$name=$((Get-FileHash -LiteralPath "$bin/$name").Hash)"
}
Set-Content -LiteralPath "$viewer/steamvr.ini" -Value $oldManifest -Encoding unicode
Invoke-Fixture 'rename-upgrade'
Assert-Payload
Assert-Absent "$bin/VRCOverlay.addon64"
if([IO.File]::ReadAllText("$viewer/steamvr.ini").Contains('VRCOverlay.addon64')){throw 'Stale add-on entry'}
Invoke-Fixture 'uninstall' -Remove
foreach($item in "$bin/dxgi.dll","$bin/OverlaySync.addon64","$bin/ReShade.ini","$viewer/overlaysync.exe","$viewer/url-patterns.txt"){
    Assert-Absent $item
}
Assert-Absent "$viewer/steamvr.ini"
Assert-Absent "$viewer/OverlaySync.lnk"
Assert-Absent "$viewer/OverlaySync ログインと設定.lnk"
Assert-Absent "$viewer/MPL-2.0.txt"
Assert-Absent "$viewer/ReShade-LICENSE.txt"
Invoke-Fixture 'reinstall'
Copy-Item -LiteralPath $foreign -Destination "$viewer/url-patterns.txt" -Force
Invoke-Fixture 'update-without-consent' -DeclineMPL -DeclineReShade
Assert-Payload
Invoke-Fixture 'repair'
Assert-Payload
Assert-Same "$viewer/url-patterns.txt" $foreign
Copy-Item -LiteralPath $foreign -Destination "$bin/OverlaySync.addon64" -Force
Invoke-Fixture 'foreign-addon' -Conflict
Assert-Same "$bin/OverlaySync.addon64" $foreign
Invoke-Fixture 'preserve-changes' -Remove
Assert-Same "$bin/OverlaySync.addon64" $foreign
Assert-Same "$viewer/url-patterns.txt" $foreign
Assert-Absent "$bin/dxgi.dll"
Assert-Absent "$bin/ReShade.ini"
foreach($file in 'vrserver.exe','vrcompositor.exe','vrpathreg.exe') {Assert-Same "$bin/$file" "$runtime/$file"}
Write-Host 'Isolated license checks, setup, repair, conflict protection and removal passed.'
