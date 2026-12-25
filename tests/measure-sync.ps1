param([Parameter(Mandatory)][string]$Folder, [switch]$Check, [switch]$CheckStereo)
$ErrorActionPreference='Stop'
# All times below come from the same monotonic system clock. The reference
# is recorded by the scene process, never sent to the overlay.
$refs=@(foreach($line in Get-Content -LiteralPath (Join-Path $Folder 'scene.log')){
    if($line -match '^Reference start_ms=(\d+) since_ms=(\d+) offset_s=(-?\d+)'){
        [pscustomobject]@{start=[long]$Matches[1];since=[long]$Matches[2];offset=[int]$Matches[3]}
    }
})
$expectedRefs=3
if($refs.Count -ne $expectedRefs){throw 'Unexpected scene timeline. Check the references in scene.log.'}
$firstSeek=0
$samples=@(foreach($line in Get-Content -LiteralPath (Join-Path $Folder 'anchor.log')){
    if($line -notmatch 'Media Session target=([0-9.]+)s player=(\[.+\]) sent_ms=(\d+) recv_ms=(\d+)(?: motion=(\w+) qr_age_ms=(\d+))?'){continue}
    $target=[double]$Matches[1]
    $data=ConvertFrom-Json -InputObject $Matches[2]
    $sent=[long]$Matches[3]
    $received=[long]$Matches[4]
    $motion=$Matches[5]
    $age=$Matches[6]
    $t=($sent+$received)/2
    $jump=$t -ge $refs[2].since
    $ref=if($jump){$refs[2]}else{$refs[1]}
    $actual=$data[1]
    $expected=($t-$ref.start)/1000+$ref.offset
    if(!$firstSeek -and $data[0] -in 'called','media-seek'){$firstSeek=$t}
    $elapsed=if($jump){$t-$ref.since}elseif($firstSeek){$t-$firstSeek}else{-1}
    # A fixed settling window includes every later sample irrespective of the
    # controller's own label. Do not select only "aligned" feedback.
    [pscustomobject]@{
        segment=if($jump){'jump'}else{'initial'}
        elapsed_ms=$elapsed
        roundtrip_ms=$received-$sent
        expected_s=[Math]::Round($expected,5)
        target_s=$target
        motion=$motion
        qr_age_ms=$age
        player_s=$actual
        state=$data[0]
        rate=$data[2]
        requested_s=$data[3]
        drift_s=if($null -ne $actual){[Math]::Round($actual-$expected,5)}
        settled=$elapsed -ge 1000
    }
})
if(!$firstSeek -or $samples.Count -lt 4){throw 'Incomplete timing log'}
$samples | Export-Csv -LiteralPath (Join-Path $Folder 'timing.csv') -Encoding utf8NoBOM
$segments='initial','jump','combined'
foreach($segment in $segments){
    $group=@($samples | Where-Object {$segment -eq 'combined' -or $_.segment -eq $segment})
    $errors=@($group | Where-Object { $_.settled -and $null -ne $_.drift_s } |
        ForEach-Object {[Math]::Abs($_.drift_s)} | Sort-Object)
    if(!$errors.Count){throw "No measurements for $segment"}
    $called=@($group | Where-Object state -in 'called','media-seek').Count
    $missing=@($group | Where-Object {$_.settled -and $null -eq $_.drift_s}).Count
    $p95=$errors[[Math]::Ceiling(.95*$errors.Count)-1]
    $mean=[Math]::Round(($errors|Measure-Object -Average).Average,5)
    "Sync $segment samples=$($errors.Count) missing=$missing calls=$called mean=$mean p95=$p95 max=$($errors[-1])"
    if($Check -and $segment -ne 'combined' -and ($errors.Count -lt 3 -or $missing -or
       $called -lt 1 -or $called -gt 2 -or $p95 -gt .5 -or $errors[-1] -gt 1)) {
        throw "Unexpected timing error or repeated seek in $segment"
    }
}

# Cross-check the visible stereo output without using the browser position.
# The muted video cycles R, G, B once every three seconds. It establishes
# subsecond timing only. The absolute movie position is checked above.
$edges=@(foreach($line in Get-Content -LiteralPath (Join-Path $Folder 'scene.log')){
    if($line -notmatch '^Stereo tick ([RGB]{2}) lo_ms=(\d+) hi_ms=(\d+)'){continue}
    $pair=$Matches[1]
    $lo=[long]$Matches[2]
    $hi=[long]$Matches[3]
    $mid=($lo+$hi)/2
    $jump=$mid -ge $refs[2].since
    $ref=if($jump){$refs[2]}else{$refs[1]}
    $since=if($jump){$refs[2].since}else{$firstSeek}
    $expected=($mid-$ref.start)/1000+$ref.offset
    $index='RGB'.IndexOf($pair[1])
    $second=$index+3*[Math]::Round(($expected-$index)/3)
    $boundary=$ref.start+1000*($second-$ref.offset)
    [pscustomobject]@{
        segment=if($jump){'jump'}else{'initial'}
        colors=$pair
        boundary_s=$second
        delay_ms=$mid-$boundary
        lower_ms=$lo-$boundary
        upper_ms=$hi-$boundary
        settled=($lo-$since -ge 1000 -and ($jump -or $hi -lt $refs[2].since))
    }
})
if($edges.Count -or $CheckStereo){
    $edges | Export-Csv -LiteralPath (Join-Path $Folder 'stereo.csv') -Encoding utf8NoBOM
    $ticks=@($edges | Where-Object settled)
    $errors=@($ticks | ForEach-Object {[Math]::Abs($_.delay_ms)} | Sort-Object)
    if(!$ticks.Count){throw 'No settled color transitions in the test display'}
    $mean=[Math]::Round(($errors|Measure-Object -Average).Average,2)
    $bound=($ticks | ForEach-Object {[Math]::Max([Math]::Abs($_.lower_ms),[Math]::Abs($_.upper_ms))} |
        Measure-Object -Maximum).Maximum
    "Stereo ticks=$($ticks.Count) mean_ms=$mean max_ms=$($errors[-1]) max_bracket_ms=$bound"
    if($CheckStereo -and ($ticks.Count -lt 3 -or $bound -gt 500 -or
       !($ticks | Where-Object segment -eq 'initial') -or (!($ticks | Where-Object segment -eq 'jump')) -or
       ($ticks | Where-Object {$_.colors -notin 'RG','GB','BR'}))) {
        throw 'Missing or mistimed color transitions in the stereo output'
    }
}
