#ifndef ProductVersion
  #error Run installer/build.ps1
#endif
#define Bin Build + "\Release"
#define App Build + "\OverlaySync"
#define Runtime Tools + "\ReShade64.dll"
#define Addon Bin + "\OverlaySync.addon64"
#define Settings SourcePath + "\ReShade.ini"

[Setup]
AppName=OverlaySync
AppVersion={#ProductVersion}
AppPublisher=ootr
VersionInfoVersion={#ProductVersion}.0
VersionInfoProductVersion={#ProductVersion}.0
VersionInfoProductTextVersion={#ProductVersion}
VersionInfoDescription=OverlaySync Setup
SetupIconFile=..\cmake\OverlaySync.ico
ArchitecturesAllowed=x64
ArchitecturesInstallIn64BitMode=x64
MinVersion=10.0.22000
PrivilegesRequired=lowest
WizardStyle=modern
DisableProgramGroupPage=yes
DisableDirPage=no
DisableWelcomePage=no
CloseApplications=no
RestartApplications=no
UninstallDisplayIcon={app}\overlaysync.exe
Compression=lzma2
SolidCompression=yes
OutputDir={#Dist}
#ifdef Fixture
#define ShortcutDir "{app}"
AppId=OverlaySync.Test
DefaultDirName={src}\viewer
UninstallFilesDir={app}
CreateUninstallRegKey=no
UsePreviousAppDir=no
UsePreviousLanguage=no
OutputBaseFilename=Fixture
#else
#define ShortcutDir "{autoprograms}"
; Retain the installed product identity for upgrades.
AppId=ootr.VRCOverlay
DefaultDirName={autopf}\OverlaySync
OutputBaseFilename=OverlaySync-v{#ProductVersion}-windows-x64-setup
#endif

[Languages]
Name: "ja"; MessagesFile: "compiler:Languages\Japanese.isl"

[Messages]
WelcomeLabel1=OverlaySync のセットアップ
WelcomeLabel2=OverlaySync をインストールします。合成前の映像から QR を読み取るため、SteamVR に ReShade と専用アドオンも追加します。%n%nSteamVR と OverlaySync を終了してください。VRChat のファイルや HMD ドライバーは変更しません。%n%nWebView2 Runtime がない場合は、同梱の Microsoft 公式セットアップがインターネット経由でインストールします。
FinishedLabel=OverlaySync のインストールが完了しました。%n%nスタートメニューの「OverlaySync ログインと設定」は SteamVR を起動せずに使えます。視聴するときは「OverlaySync」を開き、SteamVR と VRChat を起動してください。

[Files]
Source: "{#App}\MPL-2.0.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Tools}\ReShade-LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Bin}\steamvr-path.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#App}\openvr_api.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Tools}\MicrosoftEdgeWebview2Setup.exe"; Flags: dontcopy
Source: "{#App}\overlaysync.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#App}\url-patterns.txt"; DestDir: "{app}"; Flags: onlyifdoesntexist uninsneveruninstall
Source: "{#App}\OpenVR-LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#App}\WebView2-LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#App}\ZXing-LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#App}\ZXing-NOTICES.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#App}\README.md"; DestDir: "{app}"; Flags: ignoreversion
; The uninstaller checks ownership and content before removing shared files.
Source: "{#Addon}"; DestDir: "{code:SteamBin}"; Flags: ignoreversion uninsneveruninstall; AfterInstall: RetirePreviousAddon
Source: "{#Settings}"; DestDir: "{code:SteamBin}"; Attribs: readonly; Flags: ignoreversion overwritereadonly uninsneveruninstall
Source: "{#Runtime}"; DestDir: "{code:SteamBin}"; DestName: "dxgi.dll"; Flags: ignoreversion uninsneveruninstall

[UninstallDelete]
Type: files; Name: "{app}\steamvr.ini"

[INI]
Filename: "{app}\steamvr.ini"; Section: "Installed"; Key: "Bin"; String: "{code:SteamBin}"; Flags: uninsdeleteentry uninsdeletesectionifempty
Filename: "{app}\steamvr.ini"; Section: "Installed"; Key: "OverlaySync.addon64"; String: "{#GetSHA256OfFile(Addon)}"; Flags: uninsdeleteentry uninsdeletesectionifempty
Filename: "{app}\steamvr.ini"; Section: "Installed"; Key: "dxgi.dll"; String: "{#GetSHA256OfFile(Runtime)}"; Flags: uninsdeleteentry uninsdeletesectionifempty
Filename: "{app}\steamvr.ini"; Section: "Installed"; Key: "ReShade.ini"; String: "{#GetSHA256OfFile(Settings)}"; Flags: uninsdeleteentry uninsdeletesectionifempty

#ifndef Fixture
[InstallDelete]
Type: files; Name: "{autoprograms}\VRCOverlay.lnk"; Check: PreviousViewer
Type: files; Name: "{app}\vrcoverlay.exe"; Check: PreviousViewer
#endif

[Icons]
Name: "{#ShortcutDir}\OverlaySync"; Filename: "{app}\overlaysync.exe"; WorkingDir: "{app}"
Name: "{#ShortcutDir}\OverlaySync ログインと設定"; Filename: "{app}\overlaysync.exe"; Parameters: "--settings"; WorkingDir: "{app}"

[Code]
const
  PreviousAddon = 'VRCOverlay.addon64';
  RuntimeKey = 'Software\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}';
  CloseApps = 'SteamVR と OverlaySync を終了してから、もう一度お試しください。';
  MissingSteam = 'SteamVR のインストール先を確認できません。SteamVR を一度起動して終了し、セットアップをやり直してください。';
  ForeignFile = '既存のファイルと競合するため、インストールを中止しました。上書きはしていません。';
  MissingAgreement = 'インストールには OverlaySync と ReShade の両方の利用規約への同意が必要です。';
var
  BinDir: String;
  AppTerms, ReShadeTerms: TOutputMsgMemoWizardPage;
  AcceptedApp, AcceptedReShade: Boolean;

function SteamBin(Param: String): String;
begin
  Result := BinDir;
end;

function LocateRuntime(const Folder: String): String;
var
  Output: TExecOutput;
  Code: Integer;
begin
  Result := '';
  if ExecAndCaptureOutput(AddBackslash(Folder) + 'steamvr-path.exe', '', Folder,
      SW_HIDE, ewWaitUntilTerminated, Code, Output) and (Code = 0) and
      (not Output.Error) and (GetArrayLength(Output.StdOut) = 1) then
    Result := Trim(Output.StdOut[0]);
end;

function Stopped(const Folder: String): Boolean;
var
  Code: Integer;
begin
  Result := Exec(AddBackslash(Folder) + 'steamvr-path.exe', '--busy "' + BinDir + '"', Folder,
                 SW_HIDE, ewWaitUntilTerminated, Code) and (Code = 0);
end;

function Present(const Root: Integer): Boolean;
var
  Pv: String;
  Version: Int64;
begin
  Result := RegQueryStringValue(Root, RuntimeKey, 'pv', Pv) and
            StrToVersion(Pv, Version) and (Version > 0);
end;

function HasWebView: Boolean;
begin
  Result := Present(HKCU32) or Present(HKLM32);
end;

function InstallWebView: String;
var
  Code, I: Integer;
begin
  Result := '';
  if HasWebView then exit;
#ifdef Fixture
  { Tests never invoke Microsoft's installer. }
  Log('Fixture skipped the WebView2 installation');
#else
  Result := 'WebView2 Runtime を導入できませんでした。ネットワークを確認し、再試行してください。';
  WizardForm.PreparingLabel.Caption := 'WebView2 Runtime をインストールしています…';
  ExtractTemporaryFile('MicrosoftEdgeWebview2Setup.exe');
  if not Exec(ExpandConstant('{tmp}\MicrosoftEdgeWebview2Setup.exe'), '/silent /install',
              ExpandConstant('{tmp}'), SW_HIDE, ewWaitUntilTerminated, Code) then exit;
  Log(Format('WebView2 setup exit code %d', [Code]));
  for I := 1 to 20 do begin
    if HasWebView then begin
      Result := '';
      exit;
    end;
    Sleep(250);
  end;
  Result := Result + ' (' + IntToStr(Code) + ')';
#endif
end;

function Installed(const Name: String): String;
begin
  Result := GetIniString('Installed', Name, '', ExpandConstant('{app}\steamvr.ini'));
end;

function HasHash(const Path, Expected: String): Boolean;
begin
  Result := FileExists(Path) and (Length(Expected) = 64) and
            (CompareText(GetSHA256OfFile(Path), Expected) = 0);
end;

function KnownFile(const Name: String): Boolean;
var
  Path: String;
begin
  Path := AddBackslash(BinDir) + Name;
  Result := (not FileExists(Path) and not DirExists(Path)) or
            ((CompareText(BinDir, Installed('Bin')) = 0) and HasHash(Path, Installed(Name)));
end;

#ifndef Fixture
function PreviousViewer: Boolean;
var
  Code: Integer;
begin
  Result := (CompareText(BinDir, Installed('Bin')) = 0) and
            HasHash(AddBackslash(BinDir) + PreviousAddon, Installed(PreviousAddon)) and
            Exec(ExpandConstant('{tmp}\steamvr-path.exe'), ExpandConstant('--previous "{app}"'),
                 ExpandConstant('{tmp}'), SW_HIDE, ewWaitUntilTerminated, Code) and (Code = 0);
end;
#endif

procedure RetirePreviousAddon;
var
  Path: String;
begin
  { ReShade loads every addon64. Only replace a copy owned by this setup. }
  Path := AddBackslash(BinDir) + PreviousAddon;
  if not FileExists(Path) then exit;
  if not KnownFile(PreviousAddon) then RaiseException(ForeignFile);
  if not DeleteFile(Path) then
    RaiseException('旧アドオンを削除できませんでした。' + #13#10 + Path);
  DeleteIniEntry('Installed', PreviousAddon, ExpandConstant('{app}\steamvr.ini'));
end;

function OtherAddons(const Pattern: String): Boolean;
var
  F: TFindRec;
begin
  Result := False;
  if FindFirst(AddBackslash(BinDir) + Pattern, F) then begin
    try
      repeat
        if (CompareText(F.Name, 'OverlaySync.addon64') <> 0) and
           (CompareText(F.Name, PreviousAddon) <> 0) then begin
          Result := True;
          exit;
        end;
      until not FindNext(F);
    finally
      FindClose(F);
    end;
  end;
end;

function Compatible: String;
var
  Previous: String;
begin
  Result := MissingSteam;
  if BinDir = '' then exit;
  Previous := Installed('Bin');
  if (Previous <> '') and (CompareText(Previous, BinDir) <> 0) then begin
    Result := 'SteamVR の場所が変わっています。前の OverlaySync をアンインストールしてから再実行してください。';
    exit;
  end;
  if CompareText(RemoveBackslashUnlessRoot(ExpandConstant('{app}')), BinDir) = 0 then begin
    Result := 'アプリの保存先には SteamVR と別のフォルダーを選んでください。';
    exit;
  end;
  Result := ForeignFile + #13#10 + BinDir;
  if not KnownFile('OverlaySync.addon64') or not KnownFile(PreviousAddon) or not KnownFile('dxgi.dll') or
     not KnownFile('ReShade.ini') or FileExists(BinDir + '\d3d11.dll') or
     FileExists(BinDir + '\ReShade64.dll') or OtherAddons('*.addon64') or
     OtherAddons('*.addon') then exit;
  Result := '';
end;

function AddTerms(AfterID: Integer; const Title, Description, FileName: String): TOutputMsgMemoWizardPage;
var
  Terms: AnsiString;
begin
  { Display the exact files that are installed with the application. }
  ExtractTemporaryFile(FileName);
  if not LoadStringFromFile(ExpandConstant('{tmp}\') + FileName, Terms) or (Terms = '') then
    RaiseException('利用規約を読み込めませんでした。' + #13#10 + FileName);
  Result := CreateOutputMsgMemoPage(AfterID, Title,
    '内容を確認し、同意する場合は「同意する」を押してください。', Description, Terms);
end;

procedure InitializeWizard;
begin
  AppTerms := AddTerms(wpWelcome, 'OverlaySync の利用規約（1/2）',
    'Mozilla Public License 2.0' + #13#10 + 'ソースコード   https://github.com/o-tr/overlaysync/tree/v{#ProductVersion}',
    'MPL-2.0.txt');
  ReShadeTerms := AddTerms(AppTerms.ID, 'ReShade の利用規約（2/2）',
    'SteamVR に追加する ReShade 6.9.1 には BSD 3-Clause ライセンスが適用されます。',
    'ReShade-LICENSE.txt');
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if CurPageID = AppTerms.ID then AcceptedApp := False;
  if CurPageID = ReShadeTerms.ID then AcceptedReShade := False;
  if (CurPageID = AppTerms.ID) or (CurPageID = ReShadeTerms.ID) then
    WizardForm.NextButton.Caption := '同意する(&A)';
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if (CurPageID <> AppTerms.ID) and (CurPageID <> ReShadeTerms.ID) then exit;
  { Inno simulates Next during silent installs. Only a real click grants consent. }
  Result := not WizardSilent;
#ifdef Fixture
  if WizardSilent then begin
    if WizardForm.NextButton.Caption <> '同意する(&A)' then RaiseException('Unexpected license button');
    if CurPageID = AppTerms.ID then Result := ExpandConstant('{param:TestMPL|0}') = '1'
    else Result := ExpandConstant('{param:TestReShade|0}') = '1';
  end;
#endif
  if not Result then begin
    Log(MissingAgreement);
    exit;
  end;
  if CurPageID = AppTerms.ID then begin
    AcceptedApp := True;
    exit;
  end;
  AcceptedReShade := True;
  if BinDir = '' then begin
    ExtractTemporaryFile('steamvr-path.exe');
    ExtractTemporaryFile('openvr_api.dll');
    BinDir := LocateRuntime(ExpandConstant('{tmp}'));
  end;
  Result := BinDir <> '';
  if not Result then SuppressibleMsgBox(MissingSteam, mbError, MB_OK, IDOK);
end;

function UpdateReadyMemo(Space, NewLine, MemoUserInfoInfo, MemoDirInfo, MemoTypeInfo,
  MemoComponentsInfo, MemoGroupInfo, MemoTasksInfo: String): String;
begin
  Result := MemoDirInfo + NewLine + NewLine +
    'SteamVR に追加するファイル' + NewLine + Space + BinDir + NewLine +
    Space + 'dxgi.dll    ReShade.ini    OverlaySync.addon64' + NewLine + NewLine +
    'ReShade は同じフォルダーのほかの SteamVR プロセスでも読み込まれます。' +
    'OverlaySync アドオンは vrcompositor.exe だけで動作します。';
end;

function OpenDirectory(Name: String; Access, Share: Cardinal; Security: Integer;
  Creation, Flags: Cardinal; Template: Integer): Integer;
  external 'CreateFileW@kernel32.dll stdcall';
function CloseDirectory(Handle: Integer): Boolean;
  external 'CloseHandle@kernel32.dll stdcall';
function ChangeAttributes(Name: String; Attributes: Cardinal): Boolean;
  external 'SetFileAttributesW@kernel32.dll stdcall';

function IsDirWritable(const Folder: String): Boolean;
var
  Handle: Integer;
begin
  { Ask for FILE_ADD_FILE on the existing directory without creating a file. }
  Handle := OpenDirectory(Folder, 2, 7, 0, 3, $02000000, 0);
  Result := Handle <> -1;
  if Result then CloseDirectory(Handle);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := MissingAgreement;
  if not AcceptedApp or not AcceptedReShade then exit;
  Result := MissingSteam;
#ifdef Fixture
  { This build is never distributed. Both paths must resolve inside the test tree. }
  if (CompareText(BinDir, ExpandConstant('{src}\steamvr\bin\win64')) <> 0) or
     (CompareText(ExpandConstant('{app}'), ExpandConstant('{src}\viewer')) <> 0) then exit;
#endif
  if (BinDir = '') or
     (CompareText(BinDir, LocateRuntime(ExpandConstant('{tmp}'))) <> 0) then exit;
  Result := CloseApps;
  if not Stopped(ExpandConstant('{tmp}')) then exit;
  Result := Compatible;
  if Result <> '' then exit;
  if not IsDirWritable(BinDir) then begin
    Result := 'SteamVR のフォルダーに書き込めません。フォルダーのアクセス権を確認してください。';
    exit;
  end;
  Result := InstallWebView;
end;

function InitializeUninstall: Boolean;
begin
  BinDir := Installed('Bin');
  Result := Stopped(ExpandConstant('{app}'));
  if not Result then SuppressibleMsgBox(CloseApps, mbError, MB_OK, IDOK);
end;

procedure RemoveOwned(const Name, Digest: String);
var
  Path: String;
begin
  Path := AddBackslash(BinDir) + Name;
  if HasHash(Path, Digest) then begin
    if Name = 'ReShade.ini' then ChangeAttributes(Path, $80);
    if not DeleteFile(Path) then
      SuppressibleMsgBox('ファイルを削除できませんでした。' + #13#10 + Path, mbError, MB_OK, IDOK);
  end;
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
begin
  if Step <> usUninstall then exit;
  BinDir := Installed('Bin');
  if (BinDir <> '') and (CompareText(BinDir, LocateRuntime(ExpandConstant('{app}'))) = 0) then begin
    RemoveOwned('dxgi.dll', '{#GetSHA256OfFile(Runtime)}');
    RemoveOwned('OverlaySync.addon64', '{#GetSHA256OfFile(Addon)}');
    RemoveOwned('ReShade.ini', '{#GetSHA256OfFile(Settings)}');
  end else if BinDir <> '' then
    SuppressibleMsgBox('SteamVR の場所が変わったため、次のフォルダーのファイルを残しました。' + #13#10 + BinDir, mbInformation, MB_OK, IDOK);
  if HasHash(ExpandConstant('{app}\url-patterns.txt'), '{#GetSHA256OfFile(App + "\url-patterns.txt")}') then
    DeleteFile(ExpandConstant('{app}\url-patterns.txt'));
end;
