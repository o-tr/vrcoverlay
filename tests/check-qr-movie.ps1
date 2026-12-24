# Compare a QR movie with its S3 object. Url is only the expected embedded text.
param([Parameter(Mandatory)][string]$Url,
      [Parameter(Mandatory)][ValidateRange(1,86400)][int]$Seconds,
      [Parameter(Mandatory)][string]$Movie,
      [string]$Build=(Join-Path $PSScriptRoot '../build'),
      [string]$Endpoint,[switch]$EveryFrame,
      [string]$PublicBaseUrl=$env:S3_NORMAL_PUBLIC_BASE_URL)
$ErrorActionPreference='Stop'
if($PSVersionTable.PSVersion -lt [Version]'7.4'){throw 'Requires pwsh 7.4 for binary pipes.'}
$decoder=(Resolve-Path "$Build/Release/anchor-tests.exe").Path
$file=Get-Item -LiteralPath $Movie
$media=ffprobe -v error -show_entries stream=codec_name,width,height,nb_frames,avg_frame_rate,duration:format=duration -of json $file.FullName | ConvertFrom-Json
$video=$media.streams[0]
$rate=switch($video.avg_frame_rate){'1/1'{1}; '5/1'{5}; default{0}}
# Older formats remain playable, so keep checking them.
$namespace=switch("$($video.width)x$($video.height)@$rate"){'1024x576@1'{'v6'}; '888x496@1'{'v5'}; '960x540@1'{'v4'}; '960x540@5'{'v3'}}
if($LASTEXITCODE -or $video.codec_name -ne 'h264' -or !$namespace -or [long]$video.nb_frames -ne $rate*$Seconds -or
   [double]$media.format.duration -ne $Seconds){throw 'Unexpected QR movie size or timing'}
"QR movie bytes=$($file.Length) frames=$($video.nb_frames) fps=$rate seconds=$Seconds SHA256=$((Get-FileHash -LiteralPath $file.FullName).Hash)"
if($Endpoint){
    $base=$PublicBaseUrl -as [uri]
    if(!$base -or !$base.IsAbsoluteUri -or !$base.Host -or $base.UserInfo -or $base.Query -or $base.Fragment -or
       ($base.Scheme -ne 'https' -and !($base.Scheme -eq 'http' -and $base.IsLoopback))){
        throw 'Set -PublicBaseUrl or S3_NORMAL_PUBLIC_BASE_URL to an HTTPS base URL or local test origin'
    }
    $prefix=[regex]::Escape($PublicBaseUrl.TrimEnd('/') + '/' + $namespace + '/')
    if($Endpoint -cnotmatch ('\A' + $prefix + '[a-f0-9]{64}\.mp4\z')){
        throw 'Expected the public URL of a QR object'
    }
    $options=@{Uri=$Endpoint;NoProxy=$true;MaximumRedirection=0;TimeoutSec=6}
    $header=Invoke-WebRequest @options -Method Head
    if($header.StatusCode -ne 200 -or $header.Headers['Content-Type'][0] -ne 'video/mp4' -or
       $header.Headers['Accept-Ranges'] -ne 'bytes' -or
       [long]$header.Headers['Content-Length'][0] -ne $file.Length){throw 'Unexpected S3 response'}
    $stream=$file.OpenRead()
    try {
        foreach($start in 0,[long]($file.Length/2),($file.Length-4096)){
            $end=$start+4095
            $part=Invoke-WebRequest @options -Headers @{Range="bytes=$start-$end"}
            $local=[byte[]]::new(4096)
            $stream.Position=$start
            $stream.ReadExactly($local,0,$local.Length)
            if($part.StatusCode -ne 206 -or $part.Headers['Content-Range'] -ne "bytes $start-$end/$($file.Length)" -or
               [Convert]::ToBase64String($part.Content) -cne [Convert]::ToBase64String($local)){throw "Incorrect data at offset $start"}
            "HTTP 206 verified bytes $start-$end"
        }
    } finally {$stream.Dispose()}
    $times=@(0,1,29,39,94,193,438,([int]($Seconds/2)),($Seconds-2),($Seconds-1))
    foreach($s in ($times|Where-Object {$_ -ge 0 -and $_ -lt $Seconds}|Sort-Object -Unique)){
        ffmpeg -nostdin -v error -rw_timeout 6000000 -ss "$s" -i $Endpoint -an -frames:v 1 -pix_fmt gray -f rawvideo pipe:1 |
            & $decoder --url-frames $Url $s 1 1 1 $video.width $video.height
        if($LASTEXITCODE){throw "Incorrect QR after a seek to $s seconds"}
    }
}
if(!$Endpoint -or $EveryFrame){
    if($EveryFrame -or $rate -eq 1){
        ffmpeg -nostdin -v error -threads 3 -i $file.FullName -an -fps_mode passthrough -pix_fmt gray -f rawvideo pipe:1 |
            & $decoder --url-frames $Url 0 1 $Seconds $rate $video.width $video.height
    } else {
        ffmpeg -nostdin -v error -threads 3 -i $file.FullName -an -vf fps=1 -pix_fmt gray -f rawvideo pipe:1 |
            & $decoder --url-frames $Url 0 1 $Seconds 1 $video.width $video.height
    }
    if($LASTEXITCODE){throw 'QR decoding check failed'}
}
