param([string]$Sdk = "$env:ProgramFiles\PowerToys")
$ErrorActionPreference="Stop"
Add-Type -AssemblyName System.Windows.Forms
$env:PATH="$Sdk;$env:PATH"
Add-Type -Path "$Sdk\Microsoft.Web.WebView2.Core.dll"
Add-Type -Path "$Sdk\Microsoft.Web.WebView2.WinForms.dll"
$dir=[IO.Path]::GetFullPath("$PSScriptRoot/../build/eme-profile")
$form=[System.Windows.Forms.Form]::new()
$form.ShowInTaskbar=$false
$form.Opacity=0
$view=[Microsoft.Web.WebView2.WinForms.WebView2]::new()
$view.CreationProperties=[Microsoft.Web.WebView2.WinForms.CoreWebView2CreationProperties]::new()
$view.CreationProperties.UserDataFolder=$dir
$form.Controls.Add($view)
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
    $core.SetVirtualHostNameToFolderMapping('demo.example',$PSScriptRoot,[Microsoft.Web.WebView2.Core.CoreWebView2HostResourceAccessKind]::Deny)
    $script:result=$null
    $core.add_WebMessageReceived({param($sender,$eventArgs)
        if($eventArgs.Source -eq 'https://demo.example/eme.html'){$script:result=$eventArgs.TryGetWebMessageAsString()}
    })
    $core.Navigate('https://demo.example/eme.html')
    Wait-WebView { $script:result }
    $script:result
} finally {
    $form.Dispose()
}

