#Requires -Version 7.4
# Local tool cache only. Never install a driver, WebView2 or SteamVR on
# a build machine. The signed compiler supports a portable installation.
param([string]$Tools=(Join-Path $PSScriptRoot '../build/installer-tools'))
$ErrorActionPreference='Stop'
$cache=[IO.Path]::GetFullPath($Tools,$PWD.Path)
$null=New-Item -ItemType Directory -Force $cache

function Get-VerifiedFile([string]$Name,[string]$Url,[string]$Hash,[string]$Signer) {
    $to=Join-Path $cache $Name
    if(!(Test-Path -LiteralPath $to -PathType Leaf)) {
        Write-Host "Downloading $Name"
        Invoke-WebRequest -Uri $Url -OutFile $to -TimeoutSec 120 -MaximumRedirection 6 -MaximumRetryCount 2
    }
    if($Hash -and (Get-FileHash -LiteralPath $to -Algorithm SHA256).Hash -cne $Hash) {
        throw "Unexpected SHA-256 for $Name. Check the file before updating the cache."
    }
    if($Signer) {
        $signature=Get-AuthenticodeSignature -LiteralPath $to
        if($signature.Status -ne 'Valid' -or
           $signature.SignerCertificate.GetNameInfo('SimpleName',$false) -cne $Signer) {
            throw "Invalid publisher signature on $Name."
        }
    }
    return $to
}

$inno=Get-VerifiedFile 'innosetup-6.7.4.exe' 'https://github.com/jrsoftware/issrc/releases/download/is-6_7_4/innosetup-6.7.4.exe' 'A549929319F9120716677C685535CA4671E4B937B5FDC87E2585F32D8EB30E8C' 'Pyrsys B.V.'
if(!(Test-Path -LiteralPath "$cache/inno/ISCC.exe")) {
    $argsList=@('/portable=1','/currentuser','/verysilent','/noicons','/norestart','/suppressmsgboxes',('/dir="'+$cache+'\inno"'))
    $p=Start-Process -FilePath $inno -ArgumentList $argsList -Wait -PassThru -WindowStyle Hidden
    if($p.ExitCode){throw "Portable compiler setup failed ($($p.ExitCode))"}
}
$null=Get-VerifiedFile 'inno/ISCC.exe' '' 'F02FA0E5F237B47D7ED1EDAE9B991866EC94FE02AF61EB6A73E94F92FE8E0604' 'Pyrsys B.V.'

# Evergreen is a rolling distribution. Verify the Authenticode chain,
# publisher and original filename instead of pinning an obsolete version.
$web=Get-VerifiedFile 'MicrosoftEdgeWebview2Setup.exe' 'https://go.microsoft.com/fwlink/p/?LinkId=2124703' '' 'Microsoft Corporation'
if((Get-Item -LiteralPath $web).VersionInfo.OriginalFilename -cne 'MicrosoftEdgeUpdateSetup.exe') {
    throw 'Unexpected WebView2 bootstrapper'
}

$headers=@{
    'reshade_api_device.hpp'='41D5E2F819C033144C3ABD1B241D932781F0081A3442E4B9EF1F501B8CA1C87A'
    'reshade_api_format.hpp'='5CDCE0D4B1C7B96AD95E6C2A8EBAAF8A58ED9F115E7844F4BEF0A7402C446360'
    'reshade_api_pipeline.hpp'='2FECFF385CA73CB7CFF26A2E4D646CD837E0EB9BCC4993880154CC80CD673ED8'
    'reshade_api_resource.hpp'='945125C3545BF44BEC1FA0D5B4F09E36B9546B1E74DCC47E692002718C7DF9AC'
    'reshade_api.hpp'='DEB83404A17A1749E87A2383BA463999F156E18DD01C25AB20F70120CB2AF265'
    'reshade_events.hpp'='99FE7C70D254E99D826A3D04DF9BAB3DA040D9403C7CBB038C0B884FCF471198'
    'reshade_overlay.hpp'='F1406BFDE57BC2C6D17EC859C480A4BE4E1723E76ABEFEAFA9064F1B92DE53CB'
    'reshade.hpp'='0FEDC0E39460628D7DEBA6E6AEC5FF684946BEE9499A5D6F4A36B30EBA902E7A'
}
foreach($name in $headers.Keys) {
    $null=Get-VerifiedFile $name "https://raw.githubusercontent.com/crosire/reshade/v6.9.1/include/$name" $headers[$name] ''
}
$null=Get-VerifiedFile 'ReShade-LICENSE.txt' 'https://raw.githubusercontent.com/crosire/reshade/v6.9.1/LICENSE.md' '237DED5B8344F820113EFAB1E65E91E1F159D9202C5B4856606A0590D3FFDAB0' ''
$setup=Get-VerifiedFile 'ReShade_Setup_6.9.1_Addon.exe' 'https://reshade.me/downloads/ReShade_Setup_6.9.1_Addon.exe' 'BBC176D567B1C4F68B91F1362FB24F3F607104A494F431D99427C2D819551F5A' ''
# The publisher's setup is a self-extracting ZIP with an Authenticode
# trailer. Read only the pinned x64 Redistributable without running setup.
$bytes=[IO.File]::ReadAllBytes($setup)
$end=[Text.Encoding]::ASCII.GetString($bytes).LastIndexOf("PK`u{5}`u{6}",[StringComparison]::Ordinal)
if($end -lt 0){throw 'Missing ZIP directory'}
$start=$end-[BitConverter]::ToUInt32($bytes,$end+12)-[BitConverter]::ToUInt32($bytes,$end+16)
$stream=[IO.MemoryStream]::new($bytes,$start,$end+22-$start,$false)
$zip=[IO.Compression.ZipArchive]::new($stream,[IO.Compression.ZipArchiveMode]::Read)
try {
    $dll=Join-Path $cache 'ReShade64.dll'
    [IO.Compression.ZipFileExtensions]::ExtractToFile($zip.GetEntry('ReShade64.dll'),$dll,$true)
} finally {
    $zip.Dispose()
    $stream.Dispose()
}
if((Get-FileHash -LiteralPath $dll).Hash -cne 'DF86E94E6ED75C8CC19866A33064CA6467E6122F8BCDB595F8D234241540852B') {
    throw 'Unexpected ReShade runtime'
}
Write-Host 'Verified WebView2 bootstrapper, ReShade SDK and runtime, and portable Inno Setup.'
