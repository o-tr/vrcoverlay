param([string]$Sdk = "$env:ProgramFiles\PowerToys", [switch]$Demo, [switch]$UseGpu)
$ErrorActionPreference="Stop"
Add-Type -AssemblyName System.Windows.Forms
$env:PATH="$Sdk;$env:PATH"
Add-Type -Path "$Sdk\Microsoft.Web.WebView2.Core.dll"
Add-Type -Path "$Sdk\Microsoft.Web.WebView2.WinForms.dll"
$dir=(Join-Path $env:LOCALAPPDATA "OverlaySync/WebView2")
if($Demo){$dir=Join-Path $PSScriptRoot "../build/webview-demo"}
$form=[System.Windows.Forms.Form]::new()
$form.Text="OverlaySync | Netflix | WebView2"
$form.ClientSize=[System.Drawing.Size]::new(1152,648)
$view=[Microsoft.Web.WebView2.WinForms.WebView2]::new()
$view.CreationProperties=[Microsoft.Web.WebView2.WinForms.CoreWebView2CreationProperties]::new()
$view.CreationProperties.UserDataFolder=$dir
if(!$UseGpu) {
    $view.CreationProperties.AdditionalBrowserArguments='--disable-gpu --disable-accelerated-video-decode'
}
$view.Dock="Fill"; $form.Controls.Add($view)
$deadline=[datetime]::Now.AddSeconds(45)
function Wait-WebView([scriptblock]$condition) {
    while(!(& $condition)){
        [System.Windows.Forms.Application]::DoEvents()
        Start-Sleep -Milliseconds 20
        if([datetime]::Now -gt $deadline){throw 'WebView2 timeout'}
    }
}
try {
    $form.Show()
    $init=$view.EnsureCoreWebView2Async($null)
    Wait-WebView { $init.IsCompleted }
    $null=$init.GetAwaiter().GetResult()
    $core=$view.CoreWebView2
    $core.Environment.BrowserVersionString
    if($Demo) {
        $form.Text="OverlaySync | WebView2 | RGB"
        $core.Navigate(([uri](Join-Path $PSScriptRoot "index.html")).AbsoluteUri)
    } else {
        $mode=if($UseGpu){"Default"}else{"GPU off"}
        $core.add_SourceChanged({param($sender,$eventArgs)
            $uri=[uri]$sender.Source
            $status=if($uri.Host -ne "www.netflix.com"){"External"}elseif($uri.AbsolutePath -match "/login"){"Login"}elseif($uri.AbsolutePath -match "/watch/"){"Watch"}else{"Loaded"}
            $form.Text="OverlaySync | Netflix | WebView2 | $mode | $status"
        })
        $core.Navigate('https://www.netflix.com/')
    }
    [System.Windows.Forms.Application]::Run($form)
} finally {
    $form.Dispose()
}

