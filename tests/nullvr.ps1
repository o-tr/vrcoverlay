param([switch]$Interactive,[switch]$Evidence,[switch]$Showcase,[switch]$Record,[switch]$Direct,
      [switch]$Isolated,[switch]$Sweep,[switch]$Walk,[switch]$WalkFar,[switch]$Occlusion,[switch]$Bgra,[switch]$FullSize,[switch]$OffAxis,[switch]$MissingInput,
      [int]$ResizeWidth=0,[int]$ResizeHeight=0,[switch]$DynamicResolution,[switch]$ReuseTexture,[switch]$IgnoreRecommendation,
      [switch]$RestartViewer,[switch]$ViewerFirst,[switch]$CustomSettings,
      [ValidateRange(512,4096)][int]$EyeWidth=1536,[ValidateRange(512,4096)][int]$EyeHeight=1536,
      [string]$Build=(Join-Path $PSScriptRoot '../build'),[switch]$Hold,[switch]$SeekOnly,[ValidateRange(0,3600)][int]$PreviewSeconds=0)
$Walk=$Walk -or $WalkFar
$Direct=$Direct -or $Sweep -or $Occlusion -or $Walk -or $Hold -or (!$Interactive -and !$Showcase -and !$Record)
if(!$Isolated){throw 'Run only with -Isolated and the private test runtime'}
if($CustomSettings -and !$Occlusion){throw 'CustomSettings requires -Occlusion'}
if($ViewerFirst -and (!$Direct -or $RestartViewer -or $MissingInput -or $Occlusion)){throw 'ViewerFirst requires a direct scene and one probe'}
if($RestartViewer -and (!$Direct -or $MissingInput)){throw 'The viewer restart test needs the isolated direct scene and its input'}
if($Occlusion -and ($Walk -or $Sweep -or $Hold -or $MissingInput -or $DynamicResolution)){throw 'Use -Occlusion by itself'}
if($Sweep -and $Hold){throw 'Choose -Sweep or -Hold'}
if($Walk -and ($Sweep -or $Hold -or $MissingInput)){throw 'Use -Walk by itself'}
if(($ReuseTexture -or $IgnoreRecommendation) -and !$DynamicResolution){throw 'Use -ReuseTexture or -IgnoreRecommendation with -DynamicResolution'}
if($ReuseTexture -and $IgnoreRecommendation){throw 'Choose -ReuseTexture or -IgnoreRecommendation'}
if($DynamicResolution) {
    if(!$Direct -or $MissingInput -or $ResizeWidth -or $ResizeHeight){throw 'Use -DynamicResolution with a direct test and no manual resize'}
    if($EyeWidth -lt 640 -or $EyeHeight -lt 640 -or $EyeWidth%4 -or $EyeHeight%4){throw 'Use multiples of four >= 640 for the resolution cycle'}
    $FullSize=$true
}
if($MissingInput -and (!$Direct -or $Hold -or $Sweep)){throw 'Missing input requires the direct test'}
if(($ResizeWidth -or $ResizeHeight) -and ($ResizeWidth -lt 512 -or $ResizeWidth -gt 4096 -or
   $ResizeHeight -lt 512 -or $ResizeHeight -gt 4096 -or !$Direct)){throw 'Specify a valid second eye size for a direct test'}
if($SeekOnly -and !$Direct){throw 'Use -SeekOnly with -Direct or -Hold'}
$Showcase=$Showcase -or $Record
$raw=$null
if($Direct -and ($Interactive -or $Showcase)){throw 'Use -Direct separately'}
if($Showcase -and $Interactive){throw 'Choose -Showcase or -Interactive'}
$ErrorActionPreference='Stop'
$base=(Resolve-Path -LiteralPath $Build).Path
$bin=Join-Path $base Release
$driver='sweep'
$env:OVERLAYSYNC_TEST_SESSION=$null
$env:VR_OVERLAY_TEST_ROOT=$null
# Accept only the prepared local test fixture. No driver or add-on is
# ever registered or copied into an installed SteamVR installation.
$work=[IO.Path]::GetFullPath("$PSScriptRoot/../build/motion-test")
$vr=Join-Path $work 'runtime'
$root=Join-Path $work 'null-test'
foreach($p in @((Split-Path $work),$work,$vr,"$vr/bin","$vr/bin/win64","$vr/drivers",$root)) {
    if((Test-Path -LiteralPath $p) -and (Get-Item -LiteralPath $p).LinkType){throw 'Unexpected link in fixture'}
}
if((Get-ChildItem -LiteralPath "$vr/drivers" -Directory).Name | Where-Object {$_ -notin 'null','sweep'}) {
    throw 'Only dummy drivers are allowed in the test runtime'
}
$hasAddon=Test-Path -LiteralPath "$vr/bin/win64/OverlaySync.addon64"
if($MissingInput -eq $hasAddon){throw 'Check the add-on presence in the test runtime'}
$env:VR_RUNTIME_PATH=$vr
$env:VR_OVERRIDE=$vr
$env:VR_OVERLAY_TEST_ROOT=$root
$env:OVERLAYSYNC_TEST_SESSION=[guid]::NewGuid().ToString('N')
$env:OVERLAYSYNC_TEST_OFF_AXIS=if($OffAxis){'1'}else{$null}
$env:OVERLAYSYNC_TEST_DYNAMIC=if($DynamicResolution){'1'}else{$null}
$env:OVERLAYSYNC_TEST_RECOMMENDED=if($FullSize){"$([Math]::Max($EyeWidth,$ResizeWidth))x$([Math]::Max($EyeHeight,$ResizeHeight))"}else{$null}
if(!(Test-Path "$vr/drivers/$driver/bin/win64/driver_$driver.dll")){throw "Missing $driver test driver"}
foreach($p in @(Get-Process vrserver,vrmonitor,vrcompositor,vrstartup,steamvr_room_setup -ErrorAction SilentlyContinue)) {
    if(!$p.HasExited){throw 'Close the running SteamVR session first.'}
}
$env:VR_PATHREG_OVERRIDE="$root/openvrpaths.vrpath"
$env:VR_CONFIG_PATH="$root/config"
$env:VR_LOG_PATH="$root/logs"
New-Item -ItemType Directory -Force $env:VR_CONFIG_PATH,$env:VR_LOG_PATH | Out-Null
@{config=@($env:VR_CONFIG_PATH);runtime=@($vr);log=@($env:VR_LOG_PATH);external_drivers=@();version=1;jsonid='vrpathreg'} | ConvertTo-Json | Set-Content -Encoding utf8NoBOM $env:VR_PATHREG_OVERRIDE
$settings=@{
    steamvr=@{
        forcedDriver=$driver;requireHmd=$false;activateMultipleDrivers=$false;enableHomeApp=$false
        startOverlayAppsFromDashboard=$false;startDashboardFromAppLaunch=$false;startMonitorFromAppLaunch=$false
        # Keep the synthetic QR scene visible during test startup stalls.
        doNotFadeToGrid=$true
    }
    driver_sweep=@{enable=$true}
    driver_null=@{enable=$false}
    dashboard=@{enableDashboard=$false}
    notifications=@{DoNotDisturb=$true}
    power=@{pauseCompositorOnStandby=$false}
}
if($DynamicResolution) {
    $settings.steamvr.supersampleManualOverride=$true
    $settings.steamvr.supersampleScale=1.0
}
$settings | ConvertTo-Json | Set-Content -Encoding utf8NoBOM "$env:VR_CONFIG_PATH/steamvr.vrsettings"
$paths=& "$vr/bin/win64/vrpathreg.exe" show
if(!($paths -like "Config path = $root*") -or !($paths -like "Log path = $root*")){throw 'Path isolation unavailable'}
if($Isolated -and !($paths -like "Runtime path = $vr*")){throw 'Unexpected runtime path'}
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
    # A monitor may restart itself. Only shut down the process created
    # by this test, with a matching runtime, start time and session log.
    foreach($extra in Get-Process -Name vrmonitor -ErrorAction SilentlyContinue) {
        if($extra.StartTime -lt $started -or $extra.Path -ne (Join-Path $vr 'bin\win64\vrmonitor.exe')){continue}
        if(!(Select-String -LiteralPath "$root/logs/vrserver.txt" -SimpleMatch -Quiet -Pattern "(VRApplication_VRMonitor) (Args: ) $($extra.Id) ")){continue}
        $null=$extra.CloseMainWindow()
        if(!$extra.WaitForExit(4000)){Write-Warning 'The private SteamVR test monitor is still running.'}
    }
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
    if($Direct) {
        foreach($csv in 'timing.csv','stereo.csv') {
            Set-Content -LiteralPath (Join-Path $root $csv) -Value '' -NoNewline
        }
    }
    if($Sweep){Set-Content -LiteralPath "$root/optical.log" -Value '' -NoNewline}
    $sceneExe=Join-Path $bin 'anchor-scene.exe'
    $sceneArgs=@('--eye-size',"$EyeWidth","$EyeHeight")
    if($Bgra){$sceneArgs+='--bgra'}
    if($DynamicResolution){$sceneArgs+='--dynamic-resolution'}
    if($ReuseTexture){$sceneArgs+='--reuse-texture'}
    if($IgnoreRecommendation){$sceneArgs+='--ignore-recommendation'}
    if($ResizeWidth){$sceneArgs+=@('--resize',"$ResizeWidth","$ResizeHeight")}
    if($Interactive){$sceneArgs+=@('--seconds',"$PreviewSeconds")}
    if($Showcase) {
        $sceneArgs+=@('--showcase','--evidence',('"{0}"' -f $root))
        if($Record) {
            $null=Get-Command ffmpeg
            $raw=[System.IO.Path]::GetTempFileName()
            $sceneArgs+=@('--record',('"{0}"' -f $raw))
        }
    } elseif(!$Interactive) {
        $sceneArgs+=if($Occlusion){'--occlusion-test'}elseif($WalkFar){'--walk-far'}elseif($Walk){'--walk-test'}elseif($Sweep){'--sweep-test'}elseif($Hold){'--hold-test'}else{'--direct-test'}
        if($Evidence){$sceneArgs+=@('--evidence',('"{0}"' -f $root))}
    }
    $testRules=Join-Path $root 'test-patterns.txt'
    $page=if($Showcase){'showcase.html'}else{'index.html'}
    "https://qr.overlaysync.test/$page" | Set-Content -LiteralPath $testRules -Encoding utf8NoBOM
    # Always isolate preferences from the signed-in viewer, even for tests
    # that run without --probe to keep the scene alive through a long gap.
    $testSettings=Join-Path $root 'test-settings.ini'
    $hide=10
    $close=60
    $lines=@('trackMs=16')
    if($CustomSettings) {
        $hide=3
        $close=16
        $lines=@('trackMs=27','maxFps=25','clockMs=1100','searchSeconds=2','idleMs=1800',
                 "hideSeconds=$hide","closeSeconds=$close")
        $sceneArgs+=@('--expect-timeouts',"$hide","$close")
    }
    $lines | Set-Content -LiteralPath $testSettings -Encoding utf8NoBOM
    $playerArgs=@('--qr-patterns',('"{0}"' -f $testRules),'--settings-file',('"{0}"' -f $testSettings))
    if($Interactive -or $Occlusion) {
        $playerArgs+=@('--no-preview','--exit-with-scene')
    } else {
        $playerArgs+='--probe'
        if($SeekOnly){$playerArgs+=@('--seek-only','--content-seconds','66')}
    }
    function Start-TestViewer {
        Start-Process "$bin/overlaysync.exe" -ArgumentList $playerArgs -WindowStyle Hidden -PassThru -RedirectStandardOutput "$root/anchor.log" -RedirectStandardError "$root/anchor-err.log"
    }
    if($ViewerFirst) {
        $player=Start-TestViewer
        $deadline=[datetime]::Now.AddSeconds(6)
        while(!(Select-String -LiteralPath "$root/anchor.log" -SimpleMatch -Pattern 'Source: waiting for SteamVR startup' -Quiet)){
            if($player.HasExited -or [datetime]::Now -gt $deadline){throw 'Viewer failed to enter standby'}
            Start-Sleep -Milliseconds 100
        }
        # Cover a second startup check. Only the scene may start the private runtime.
        for($i=0;$i -lt 15;++$i){
            if($player.HasExited -or (Get-Process vrserver,vrmonitor,vrcompositor,vrstartup -ErrorAction SilentlyContinue)){
                throw 'Viewer started SteamVR or failed to stay in standby'
            }
            Start-Sleep -Milliseconds 100
        }
        Write-Host 'Viewer stayed in standby without launching SteamVR.'
    }
    $scene=Start-Process $sceneExe -ArgumentList $sceneArgs -WindowStyle Hidden -PassThru -RedirectStandardError "$root/scene-error.txt" -RedirectStandardOutput "$root/scene.log"
    $deadline=[datetime]::Now.AddSeconds(40)

    $expectedModel='HMD=OverlaySync Test HMD'
    while(!(Select-String -Path "$root/scene.log" -Pattern $expectedModel -Quiet -ErrorAction SilentlyContinue)) {
        if($scene.HasExited -or [datetime]::Now -gt $deadline) {
            Get-Content "$root/scene-error.txt"
            throw "Null driver did not start. See $root/scene-error.txt"
        }
        Start-Sleep -Milliseconds 200
    }
    if($Isolated) {
        $runtimeProcesses=@(Get-Process -Name vrcompositor,vrserver -ErrorAction Stop)
        foreach($proc in $runtimeProcesses) {
            if($proc.Path -ne (Join-Path $vr "bin/win64/$($proc.Name).exe")){throw 'Unexpected active runtime'}
        }
    }
    $startupLog=''
    if($RestartViewer) {
        # Stop only our disposable test client, before a WebView opens.
        # The producer must recover even though the client cannot detach.
        $client=Start-Process "$bin/overlaysync.exe" -ArgumentList $playerArgs -WindowStyle Hidden -PassThru -RedirectStandardOutput "$root/first.log" -RedirectStandardError "$root/first-err.log"
        $deadline=[datetime]::Now.AddSeconds(10)
        while(!(Select-String -LiteralPath "$root/first.log" -Pattern '^Anchor t=[012] QR' -Quiet)) {
            if($client.HasExited -or $scene.HasExited -or [datetime]::Now -gt $deadline){throw 'No active test viewer'}
            Start-Sleep -Milliseconds 25
        }
        if($client.HasExited -or $client.Path -ne (Join-Path $bin 'overlaysync.exe') -or
           (Select-String -LiteralPath "$root/first.log" -Pattern 'Opening QR player' -Quiet)){throw 'Unexpected first viewer state'}
        Stop-Process -InputObject $client -Force
        if(!$client.WaitForExit(5000)){throw 'Test client did not exit'}
        $startupLog=Get-Content -LiteralPath "$root/first.log" -Raw
        Write-Host 'Stopped the first test viewer during active GPU input.'
    }
    if(!$ViewerFirst){$player=Start-TestViewer}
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
        $sceneTimeout=if($Occlusion){100000}else{30000}
        if(!$scene.WaitForExit($sceneTimeout)){throw 'Test scene timeout'}
        foreach($proc in $runtimeProcesses) {
            if($proc.HasExited){throw 'SteamVR process exited during the test'}
        }
        if(!$player.WaitForExit(12000)){throw 'Anchor test timeout'}
        Write-Host 'Original compositor and server survived the scene.'
    }
    Get-Content "$root/scene.log" -Tail 9
    Get-Content "$root/anchor.log" | Select-String -Pattern 'Anchor|Searching|Opening QR player|Source:'
    Get-Content "$root/anchor-err.log","$root/scene-error.txt" -Tail 5
    "scene=$($scene.ExitCode) player=$($player.ExitCode)"
    $status=[int]($scene.ExitCode -or $player.ExitCode)
    if($Record -and !$status) {
        & ffmpeg -v error -y -f rawvideo -video_size 1280x400 -framerate 24 -pixel_format rgba -i $raw -c:v libx264 -crf 15 -preset fast -pix_fmt yuv420p -movflags +faststart "$root/comparison.mp4"
        if($LASTEXITCODE){throw 'Comparison encoding failed'}
        Write-Host "Recorded $root/comparison.mp4"
    }
    if($Interactive -and $PreviewSeconds -ge 6 -and !(Select-String -Path "$root/anchor.log" -Pattern 'Anchor in standing space' -Quiet)) {
        Write-Warning 'Interactive view was not tracked'
        $status=1
    }
    if($MissingInput) {
        $log=Get-Content -LiteralPath "$root/anchor.log" -Raw
        if($scene.ExitCode -ne 4 -or $player.ExitCode -ne 7 -or
           $log -notmatch 'Source: waiting for SteamVR scene input' -or
           $log -match 'Anchor locked|Opening QR player|Source: (add-on connected|pre-composition GPU stereo)' -or
           !(Select-String -LiteralPath "$root/scene.log" -Quiet -Pattern 'Before playback left_white=[1-9][0-9]{4,} .*scene=1')){
            throw 'Expected a visible synthetic board with no input, tracking or playback'
        }
        Write-Host 'No add-on: no fallback image, no anchor and no playback.'
        $status=0
    } elseif(!$Interactive -and !$Showcase) {
        $log=Get-Content "$root/anchor.log" -Raw
        $opens=@(Select-String -Path "$root/anchor.log" -Pattern 'Opening QR player')
        if($opens.Count -ne 1 -or ($startupLog+$log) -notmatch '(?s)Anchor t=[012] QR.*Anchor t=2\d QR.*Opening QR player') {
            throw 'Expected a blocked path, then exactly one authorized player'
        }
        if($log -notmatch 'Source: pre-composition GPU stereo' -or $log -notmatch "Source: eye ${EyeWidth}x${EyeHeight},"){
            throw 'Unexpected scene input or eye dimensions'
        }
        if($ResizeWidth -and ($log -notmatch "Source: eye ${ResizeWidth}x${ResizeHeight}," -or
           $log -match '(?s)Opening QR player.*?Source: scene input lost')) {
            throw 'The viewer did not adapt to a change in eye dimensions'
        }
        if($FullSize -and $log -notmatch "Source: eye ${EyeWidth}x${EyeHeight}, view ${EyeWidth}x${EyeHeight},") {
            throw 'Full eye image was not received'
        }
        if($FullSize -and (!$DynamicResolution -or $IgnoreRecommendation) -and ($log -match 'Source: eye (\d+x\d+), view (?!\1,)')) {
            throw 'Unexpected clipping of an eye buffer'
        }
        if($DynamicResolution) {
            $report=Get-Content -LiteralPath "$root/scene.log" -Raw
            $steps=[regex]::Matches($report,'(?m)^Resolution eye=(\d+x\d+) view=(\d+x\d+) recommended=(\d+x\d+) at_ms=(\d+)')
            $notices=[regex]::Matches($log,'(?m)^Source: recommended (\d+x\d+) at_ms=(\d+)')
            if($steps.Count -ne 7 -or $notices.Count -ne 6 -or $log -match '(?s)Opening QR player.*Source: (scene input lost|add-on disconnected)'){
                throw 'Missing resolution changes or lost the GPU input'
            }
            $initial="${EyeWidth}x${EyeHeight}"
            for($i=0;$i -lt $steps.Count;$i++){
                $values=$steps[$i].Groups
                $suggested=$values[3].Value
                $expected=if($IgnoreRecommendation){$initial}else{$suggested}
                $buffer=if($ReuseTexture){$initial}else{$expected}
                if($values[1].Value -ne $buffer -or $values[2].Value -ne $expected -or
                   ($i -and $notices[$i-1].Groups[1].Value -ne $suggested)){throw 'Unexpected size or resolution change order'}
            }
            if($steps[6].Groups[3].Value -ne $initial){throw 'Resolution did not return to the initial size'}
            if($Hold) {
                # While only a single corner remains, a change must hold
                # the old pose until the board is measurable again.
                $visible=$report.Substring($steps[1].Index)
                $overlap=@(foreach($pair in [regex]::Matches($visible,'overlap\(L,R\)=([\d.]+),([\d.]+)')){
                    [Math]::Min([double]$pair.Groups[1].Value,[double]$pair.Groups[2].Value)
                })
                $min=($overlap | Measure-Object -Minimum).Minimum
                if($overlap.Count -lt 30 -or $min -lt .985){throw "Misalignment after resize, minimum overlap $min"}
                Write-Host "Six resolution changes, $($overlap.Count) stereo checks, minimum overlap $min"
            }
        }
        if($OffAxis -and !(Select-String -LiteralPath "$root/scene.log" -Quiet -Pattern 'Test projection 0 bounds=-1\.14,0\.93,-0\.98,1\.09 origin=-0\.0345')){
            throw 'The test did not use the requested off-axis projection'
        }
        if($Occlusion) {
            if($CustomSettings -and $log -match 'Source: scene input lost'){
                throw 'A configured idle interval was mistaken for a scene input loss'
            }
            $hides=[regex]::Matches($log,'Player: hidden missing_ms=(\d+)')
            if($hides.Count -ne 2 -or !($log -match '(?s)QR missing, muted.*QR recovered, audio restored.*QR missing, muted.*Closing idle player missing_ms=(\d+)') -or
               [int]$Matches[1] -lt 1000*$close -or [int]$Matches[1] -gt 1000*$close+500) {
                throw "Expected two mutes, one recovery and one close at ${close}s without reopening"
            }
            foreach($event in $hides){
                $ms=[int]$event.Groups[1].Value
                if($ms -lt 1000*$hide -or $ms -gt 1000*$hide+250){throw "Unexpected mute after $ms ms"}
            }
            Write-Host "Verified hide and mute at ${hide}s, recovery and expiry at ${close}s."
        } elseif($Walk) {
            if($log -match '(?s)Opening QR player.*Anchor hidden' -or
               !(Select-String -Path "$root/scene.log" -Pattern '^Walk missing=0$' -Quiet)) {
                throw 'Lost the overlay during game movement'
            }
        } elseif($Sweep) {
            Get-Content -LiteralPath "$root/optical.log"
            if(!(Select-String -Path "$root/optical.log" -Pattern '^Optical pass$' -Quiet)){
                throw 'Synthetic HMD output failed the edge alignment test'
            }
            if($log -match '(?s)Opening QR player.*Anchor hidden'){
                throw 'Head movement displaced a stationary screen'
            }
        } else {
            if($SeekOnly -and ($log -match '\["adjusting",' -or $log -notmatch '\["content",')) {
                throw 'Expected a content check and no rate adjustment'
            }
            if($log -notmatch 'QR L=1 R=1 .*markers=1'){
                throw 'Expected tracking through an opaque movie with one visible corner'
            }
            if($Hold) {
                $sequence=if($DynamicResolution){'(?s)Opening QR player.*Source: recommended.*markers=4.*markers=1'}else{'(?s)Opening QR player.*markers=1.*markers=4.*markers=1'}
                if($log -match '(?s)Opening QR player.*Anchor hidden' -or
                   $log -notmatch $sequence){
                    throw 'The anchor must survive the loss and return of the center'
                }
                if($log -notmatch '(?s)motion=coast.*Anchor center clock t=\d+ markers=0.*motion=running.*motion=coast'){
                    throw 'Missing coast / reacquire / coast transition'
                }
            } elseif($log -match '(?s)Opening QR player.*(Anchor hidden|Player: QR missing)'){
                throw 'A short occlusion interrupted playback'
            }
            & "$PSScriptRoot/measure-sync.ps1" -Folder $root -Check -CheckStereo
        }
    }
} finally {
    Stop-TestRuntime
    if($Record -and $raw -and (Test-Path -LiteralPath $raw)){Remove-Item -LiteralPath $raw}
}
exit $status
