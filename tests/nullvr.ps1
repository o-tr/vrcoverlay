param([switch]$Interactive,[switch]$Anchor,[switch]$Evidence,[switch]$Showcase,[switch]$Record,[switch]$Direct,
      [string]$Build=(Join-Path $PSScriptRoot '../build'),[switch]$Hold,[switch]$SeekOnly,[ValidateRange(0,3600)][int]$PreviewSeconds=0)
$Direct=$Direct -or $Hold -or ($Anchor -and !$Interactive -and !$Showcase -and !$Record)
if($SeekOnly -and !$Direct){throw 'Use -SeekOnly with -Direct or -Hold'}
$Showcase=$Showcase -or $Record
$raw=$null
$Anchor=$Anchor -or $Showcase -or $Direct
if($Direct -and ($Interactive -or $Showcase)){throw 'Use -Direct separately'}
if($Showcase -and $Interactive){throw 'Choose -Showcase or -Anchor -Interactive'}
$ErrorActionPreference='Stop'
$base=(Resolve-Path -LiteralPath $Build).Path
$bin=Join-Path $base Release
$exe=(Resolve-Path "$bin/vr-mirror.exe").Path
$vr=(Get-Content "$env:LOCALAPPDATA/openvr/openvrpaths.vrpath" -Raw | ConvertFrom-Json).runtime[0]
if(!(Test-Path "$vr/drivers/null/bin/win64/driver_null.dll")){throw 'SteamVR Null Driver not installed'}
if(Get-Process vrserver,vrmonitor,vrcompositor,vrstartup,steamvr_room_setup -ErrorAction SilentlyContinue){throw 'Close the running SteamVR session first.'}
$root=[IO.Path]::GetFullPath("$base/nullvr")
$env:VR_PATHREG_OVERRIDE="$root/openvrpaths.vrpath"
$env:VR_CONFIG_PATH="$root/config"
$env:VR_LOG_PATH="$root/logs"
New-Item -ItemType Directory -Force $env:VR_CONFIG_PATH,$env:VR_LOG_PATH | Out-Null
@{config=@($env:VR_CONFIG_PATH);runtime=@($vr);log=@($env:VR_LOG_PATH);external_drivers=@();version=1;jsonid='vrpathreg'} | ConvertTo-Json | Set-Content -Encoding utf8NoBOM $env:VR_PATHREG_OVERRIDE
@{
    steamvr=@{
        forcedDriver='null';requireHmd=$false;activateMultipleDrivers=$false;enableHomeApp=$false
        startOverlayAppsFromDashboard=$false;startDashboardFromAppLaunch=$false;startMonitorFromAppLaunch=$false
        # Keep the synthetic QR scene visible during test startup stalls.
        doNotFadeToGrid=$true
    }
    driver_null=@{enable=$true;windowWidth=1280;windowHeight=720;renderWidth=1024;renderHeight=1024;displayFrequency=90.0}
    dashboard=@{enableDashboard=$false}
    notifications=@{DoNotDisturb=$true}
    power=@{pauseCompositorOnStandby=$false}
} | ConvertTo-Json | Set-Content -Encoding utf8NoBOM "$env:VR_CONFIG_PATH/steamvr.vrsettings"
$paths=& "$vr/bin/win64/vrpathreg.exe" show
if(!($paths -like "Config path = $root*") -or !($paths -like "Log path = $root*")){throw 'Path isolation unavailable'}
$paths
function Stop-TestRuntime {
    $server=Get-Process -Name vrserver -ErrorAction SilentlyContinue
    if(!$server -or $server.Count -gt 1 -or $server.StartTime -lt $started){return}
    $match=Select-String -Path "$root/logs/vrserver.txt" -SimpleMatch -Pattern "startup with PID=$($server.Id), config=$env:VR_CONFIG_PATH," -Quiet
    if(!$match){Write-Warning 'Unable to verify test runtime'; return}
    # The server normally exits on its own after the last client disconnects.
    # Starting a monitor while it is exiting can start a second runtime.
    if($server.WaitForExit(12000)){return}
    $monitor=Start-Process "$vr/bin/win64/vrmonitor.exe" -WindowStyle Hidden -PassThru
    for($i=0;$i -lt 6;$i++) {
        if($monitor.WaitForExit(1500)){break}
        $monitor.Refresh()
        if(!$monitor.HasExited){$null=$monitor.CloseMainWindow()}
    }
    if(!$monitor.HasExited -and (Select-String -Path "$root/logs/vrserver.txt" -SimpleMatch -Pattern "(VRApplication_VRMonitor) (Args: ) $($monitor.Id) " -Quiet)) {
        Stop-Process -InputObject $monitor
    }
    if(!$server.WaitForExit(4000)){Write-Warning 'Close the SteamVR status window before using a physical HMD.'}
    $null=$monitor.WaitForExit(4000)
    foreach($room in Get-Process -Name steamvr_room_setup -ErrorAction SilentlyContinue) {
        if($room.StartTime -lt $started -or
           $room.Path -ne (Join-Path $vr 'tools\steamvr_room_setup\win64\steamvr_room_setup.exe')){continue}
        if(Select-String -Path "$root/logs/vrserver.txt" -SimpleMatch -Quiet -Pattern "Refusing connect from $($room.Id): steamvr_room_setup because we are shutting down") {
            $null=$room.CloseMainWindow()
            if(!$room.WaitForExit(4000)){Write-Warning 'The Null Driver room setup window did not close.'}
        }
    }
}
$started=Get-Date
try {
    if($Anchor) {
        if($Direct) {
            foreach($csv in 'timing.csv','stereo.csv') {
                Set-Content -LiteralPath (Join-Path $root $csv) -Value '' -NoNewline
            }
        }
        $sceneExe=Join-Path $bin 'anchor-scene.exe'
        $sceneArgs=@()
        if($Interactive){$sceneArgs+=@('--seconds',"$PreviewSeconds")}
        if($Showcase) {
            $sceneArgs+=@('--showcase','--evidence',('"{0}"' -f $root))
            if($Record) {
                $null=Get-Command ffmpeg
                $raw=[System.IO.Path]::GetTempFileName()
                $sceneArgs+=@('--record',('"{0}"' -f $raw))
            }
        } elseif(!$Interactive) {
            $sceneArgs+=if($Hold){'--hold-test'}else{'--direct-test'}
            if($Evidence){$sceneArgs+=@('--evidence',('"{0}"' -f $root))}
        }
        $scene=Start-Process $sceneExe -ArgumentList $sceneArgs -WindowStyle Hidden -PassThru -RedirectStandardError "$root/scene-error.txt" -RedirectStandardOutput "$root/scene.log"
        $deadline=[datetime]::Now.AddSeconds(40)
        while(!(Select-String -Path "$root/scene.log" -Pattern 'HMD=Null' -Quiet -ErrorAction SilentlyContinue)) {
            if($scene.HasExited -or [datetime]::Now -gt $deadline) {
                Get-Content "$root/scene-error.txt"
                throw "Null driver did not start. See $root/scene-error.txt"
            }
            Start-Sleep -Milliseconds 200
        }
        Start-Sleep -Milliseconds 900
        $testRules=Join-Path $root 'test-patterns.txt'
        $page=if($Showcase){'showcase.html'}else{'index.html'}
        "https://qr.vrcoverlay.test/$page" | Set-Content -LiteralPath $testRules -Encoding utf8NoBOM
        $playerArgs=@('--qr-patterns',('"{0}"' -f $testRules))
        if($Interactive) {
            $playerArgs+=@('--scene-columns','3','--no-preview','--exit-with-scene')
        } else {
            $playerArgs+='--probe'
            if($SeekOnly){$playerArgs+=@('--seek-only','--content-seconds','66')}
        }
        $player=Start-Process "$bin/vrcoverlay.exe" -ArgumentList $playerArgs -WindowStyle Hidden -PassThru -RedirectStandardOutput "$root/anchor.log" -RedirectStandardError "$root/anchor-err.log"
        if($Interactive) {
            Write-Host 'Arrows: move, Q/E: turn, W/S: depth, H: hide, C: 4/3/1 QR codes, Esc: exit'
            $deadline=[datetime]::Now.AddSeconds($PreviewSeconds+5)
            while(!$scene.HasExited -and !$player.HasExited){
                if($PreviewSeconds -gt 0 -and [datetime]::Now -gt $deadline){break}
                Start-Sleep -Milliseconds 300
            }
            foreach($app in $scene,$player) {
                if(!$app.HasExited){$null=$app.CloseMainWindow();$null=$app.WaitForExit(3000)}
            }
        } else {
            if(!$Showcase) {
                $deadline=[datetime]::Now.AddSeconds(11)
                while(!(Select-String -Path "$root/anchor.log" -Pattern "Opening QR player" -Quiet -ErrorAction SilentlyContinue)) {
                    if($player.HasExited -or [datetime]::Now -gt $deadline){break}
                    Start-Sleep -Milliseconds 200
                }
                if($scene.HasExited -or $player.HasExited){throw 'The test scene or overlay exited before desktop verification'}
                & "$bin/vrcoverlay.exe" --scene-view --probe > "$root/desktop.log"
                $desktopStatus=$LASTEXITCODE
                Get-Content "$root/desktop.log" -Tail 2
            }
            if(!$player.WaitForExit(30000) -or !$scene.WaitForExit(12000)){throw 'Anchor test timeout'}
        }
        Get-Content "$root/scene.log" -Tail 9
        Get-Content "$root/anchor.log" | Select-String -Pattern 'Anchor|Searching|Opening QR player|Scene view|Desktop calibrated|Holding'
        Get-Content "$root/anchor-err.log","$root/scene-error.txt" -Tail 5
        "scene=$($scene.ExitCode) player=$($player.ExitCode)"
        $status=[int]($scene.ExitCode -or $player.ExitCode)
        if($Record -and !$status) {
            & ffmpeg -v error -y -f rawvideo -video_size 1280x400 -framerate 24 -pixel_format rgba -i $raw -c:v libx264 -crf 15 -preset fast -pix_fmt yuv420p -movflags +faststart "$root/comparison.mp4"
            if($LASTEXITCODE){throw 'Comparison encoding failed'}
            Write-Host "Recorded $root/comparison.mp4"
        }
        if($Interactive -and $PreviewSeconds -ge 6 -and !(Select-String -Path "$root/anchor.log" -Pattern 'm desktop' -Quiet)) {
            Write-Warning 'Interactive view was not tracked'
            $status=1
        }
        if(!$Interactive -and !$Showcase) {
            $expectedTags=if($Hold){1}else{4}
            if($desktopStatus -or !(Select-String -Path "$root/desktop.log" -Pattern "tags=$expectedTags vivid=0" -Quiet)) {
                Write-Warning 'No clean desktop signal'
                $status=1
            }
            $log=Get-Content "$root/anchor.log" -Raw
            $opens=@(Select-String -Path "$root/anchor.log" -Pattern 'Opening QR player')
            if($Direct) {
                $timing=Get-Content "$root/anchor.log" | Select-String -Pattern 'Media Session target='
                $timing
                $calls=[regex]::Matches($log,'Media Session target=([\d.]+)s player=\["called",')
                if($SeekOnly -and ($log -match '\["adjusting",' -or $log -notmatch '\["content",')) {
                    throw 'Expected a content check and no rate adjustment'
                }
                # A speed correction may still be in progress. Independently
                # verify every settled sample below against the scene clock.
                $verified=[regex]::Matches($log,'Media Session target=([\d.]+)s player=\["(?:aligned|adjusting)",([\d.]+),')
                $early=$false
                $late=$false
                foreach($hit in $verified){
                    $goal=[double]$hit.Groups[1].Value
                    $at=[double]$hit.Groups[2].Value
                    if([Math]::Abs($goal-$at) -gt 5){throw 'Invalid alignment report'}
                    if($goal -ge 23 -and $goal -lt 40){$early=$true}
                    if(($Hold -and $goal -lt 20) -or (!$Hold -and $goal -ge 40)){$late=$true}
                }
                $single=if($Hold){'Anchor t=\d+ desktop=1 holding pose'}else{'Anchor t=4\d desktop=1 holding pose'}
                if($calls.Count -lt 2 -or !$early -or !$late -or $opens.Count -ne 1 -or
                   $log -notmatch '(?s)Anchor t=[012] QR.*Anchor t=2\d QR.*Opening QR player' -or
                   $log -notmatch $single) {
                    Write-Warning 'Direct URL validation or seek verification failed'
                    $status=1
                }
                & "$PSScriptRoot/measure-sync.ps1" -Folder $root -Check -CheckStereo
            }
            if($Hold) {
                if($log -match 'Desktop calibrated' -or $log -match '(?s)Opening QR player.*Anchor hidden' -or
                   $log -notmatch '(?s)motion=coast.*desktop=1 holding pose.*motion=running.*motion=coast' -or
                   $log -notmatch '(?s)Opening QR player.*desktop=1 holding pose.*desktop=4 holding pose') {
                    Write-Warning 'Expected a stable world pose during desktop signal loss'
                    $status=1
                }
            } elseif($log -notmatch "(?s)Opening QR player.*desktop=[34].*m desktop.*desktop=1 holding pose.*Anchor hidden.*m desktop" -or $log -match 'Holding world pose') {
                Write-Warning 'Full-screen desktop tracking not confirmed'
                $status=1
            }
        }
    } else {
        $mode=if($Interactive){'--scene'}else{'--scene-test'}
        & $exe $mode
        $status=$LASTEXITCODE
    }
} finally {
    Stop-TestRuntime
    if($Record -and $raw -and (Test-Path -LiteralPath $raw)){Remove-Item -LiteralPath $raw}
}
exit $status
