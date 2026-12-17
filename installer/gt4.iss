; GT4 ReGPU installer (Inno Setup 6). Built by build-release.ps1 into dist\GT4-ReGPU-Setup-<version>.exe.
;
; What it does:
;  - installs the port (gt4pc.exe, its font, the launcher) per user, no administrator rights
;  - asks for your own Gran Turismo 4 disc image and checks it is the exact one the port is built for
;    (nothing from the game ships with the port: the game runs from your image)
;  - points the launcher at that image (disc in gt4.ini)
;  - gets Microsoft Edge WebView2 when it is missing (Windows 10; Windows 11 has it)
; Updates after this come from the launcher's Updates tab (GitHub releases, GT4-<version>-patch.zip).

#define AppName "Gran Turismo 4 ReGPU"
#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif
#ifndef AppVersionName
  #define AppVersionName AppVersion
#endif
#define Payload "payload"

; The disc image the port is built and tested against: Gran Turismo 4, USA, v1.01 (SCUS-97328)
#define IsoBytes "5314478080"
#define IsoSha1 "5B1DBF056F45F8023E8E4958E6D7DEB31FC64A47"
#define IsoMd5 "b179e241b9e696063a8c915f1bde78e1"
#define IsoCrc "d1d25931"

[Setup]
AppId={{8C3F1E52-6A0D-4B7E-9F25-D41B7A6C2E90}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersionName}
AppPublisher=zer0ducksgiven
AppPublisherURL=https://github.com/zer0ducksgiven/Gran-Turismo-4-ReGPU
AppSupportURL=https://github.com/zer0ducksgiven/Gran-Turismo-4-ReGPU/issues
DefaultDirName={localappdata}\GT4 ReGPU
DisableProgramGroupPage=yes
DisableDirPage=no
PrivilegesRequired=lowest
OutputDir=dist
OutputBaseFilename=GT4-ReGPU-Setup-{#AppVersionName}
SetupIconFile=..\assets\gt4.ico
LicenseFile=..\LICENSE
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayName={#AppName}
UninstallDisplayIcon={app}\launcher\GT4Launcher.exe
CloseApplications=yes

[Messages]
WelcomeLabel2=This will install {#AppName} {#AppVersionName}, a native PC port of Gran Turismo 4.%n%nYou need your own Gran Turismo 4 disc image: the USA disc, version 1.01 (SCUS-97328), as an .iso (or a .chd made from it). Nothing from the game is included in this installer.%n%nPlease close the game and its launcher before continuing.

[Tasks]
Name: "desktop"; Description: "Create a desktop shortcut"; GroupDescription: "Shortcuts:"

[Files]
Source: "{#Payload}\gt4pc.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Payload}\gt4pc-x86.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Payload}\openxr_loader32.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Payload}\openxr_loader.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#Payload}\fonts\*"; DestDir: "{app}\fonts"; Flags: ignoreversion recursesubdirs
Source: "{#Payload}\launcher\*"; DestDir: "{app}\launcher"; Flags: ignoreversion recursesubdirs
Source: "{#Payload}\docs\*"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\{#AppName}"; Filename: "{app}\launcher\GT4Launcher.exe"; WorkingDir: "{app}\launcher"
Name: "{userdesktop}\{#AppName}"; Filename: "{app}\launcher\GT4Launcher.exe"; WorkingDir: "{app}\launcher"; Tasks: desktop

[Run]
Filename: "{app}\launcher\GT4Launcher.exe"; Description: "Open the launcher"; Flags: postinstall nowait skipifsilent

[UninstallDelete]
; written by the launcher and the game (memcard, the saves, and gt4.ini stay)
Type: files; Name: "{app}\version.txt"
Type: files; Name: "{app}\gt4.log"
Type: files; Name: "{app}\gt4_shaders.cache"
Type: files; Name: "{app}\gt4_shaders64.cache"
Type: files; Name: "{app}\launcher\*.old"
Type: files; Name: "{app}\*.old"

[Code]
var
  IsoPage: TInputFileWizardPage;
  CheckPage: TOutputMarqueeProgressWizardPage;
  DownloadPage: TDownloadWizardPage;

// The launcher shows its pages in Microsoft Edge WebView2 (part of Windows 11; Windows 10 may lack it).
function WebView2Installed: Boolean;
var
  V: String;
begin
  Result :=
    (RegQueryStringValue(HKLM, 'SOFTWARE\WOW6432Node\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}', 'pv', V) and (V <> '') and (V <> '0.0.0.0')) or
    (RegQueryStringValue(HKLM, 'SOFTWARE\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}', 'pv', V) and (V <> '') and (V <> '0.0.0.0')) or
    (RegQueryStringValue(HKCU, 'Software\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}', 'pv', V) and (V <> '') and (V <> '0.0.0.0'));
end;

procedure InitializeWizard;
begin
  IsoPage := CreateInputFilePage(wpSelectDir,
    'Game disc', 'Choose your Gran Turismo 4 disc image',
    'The port runs the game from your own disc image. It must be exactly this one:' + #13#10 +
    '  Gran Turismo 4, USA, version 1.01 (SCUS-97328)' + #13#10 +
    '  {#IsoBytes} bytes, SHA-1 {#IsoSha1}' + #13#10 +
    'Other versions and regions don''t work. The image stays where it is; checking it takes a minute.');
  IsoPage.Add('Disc image (.iso or .chd):', 'Disc images (*.iso;*.chd)|*.iso;*.chd|All files|*.*', '.iso');
  // /ISO="path": the image filled in (silent installs: unchecked, as the wizard's pages aren't shown)
  IsoPage.Values[0] := ExpandConstant('{param:ISO|}');
  CheckPage := CreateOutputMarqueeProgressPage('Checking the disc image', 'Reading the whole image to make sure it is the right one...');
  DownloadPage := CreateDownloadPage('Getting Microsoft Edge WebView2', 'The launcher needs the WebView2 runtime. Downloading it...', nil);
end;

// SHA-1 of the whole image, by Windows' own certutil (the wizard keeps drawing while it runs).
function IsoSha1Of(Path: String): String;
var
  ResultCode, I: Integer;
  Txt: String;
  Lines: TArrayOfString;
begin
  Result := '';
  Txt := ExpandConstant('{tmp}\isohash.txt');
  DeleteFile(Txt);
  if not Exec(ExpandConstant('{cmd}'), '/c certutil -hashfile "' + Path + '" SHA1 > "' + Txt + '" 2>&1', '', SW_HIDE,
    ewWaitUntilTerminated, ResultCode) or (ResultCode <> 0) then
    exit;
  if LoadStringsFromFile(Txt, Lines) then
    for I := 0 to GetArrayLength(Lines) - 1 do
    begin
      // the line with the hash: 40 hex digits (older Windows put spaces between the bytes)
      Txt := Uppercase(Trim(Lines[I]));
      StringChangeEx(Txt, ' ', '', True);
      if Length(Txt) = 40 then
      begin
        Result := Txt;
        exit;
      end;
    end;
end;

// A CHD image (MAME's compressed disc image, chdman createdvd): its version 5 header holds the image's size
// (logical bytes, big endian, at 32) and the SHA-1 of its unpacked data (at 64), which for a DVD is the .iso's own.
// Returns '' when it is no CHD; 'old' for another CHD version; else the size and hash as 'size:HASH'.
function ChdHeader(Path: String): String;
var
  F: TFileStream;
  H: AnsiString;
  I: Integer;
  Size: Int64;
begin
  Result := '';
  try
    F := TFileStream.Create(Path, fmOpenRead or fmShareDenyNone);
    try
      SetLength(H, 124);
      if F.Read(H, 124) <> 124 then exit;
    finally
      F.Free;
    end;
  except
    exit;
  end;
  if Copy(H, 1, 8) <> 'MComprHD' then exit;
  if (Ord(H[13]) <> 0) or (Ord(H[14]) <> 0) or (Ord(H[15]) <> 0) or (Ord(H[16]) <> 5) then
  begin
    Result := 'old';
    exit;
  end;
  Size := 0;
  for I := 33 to 40 do
    Size := Size * 256 + Ord(H[I]);
  Result := IntToStr(Size) + ':';
  for I := 65 to 84 do
    Result := Result + Format('%.2X', [Ord(H[I])]);
end;

function CheckChd(Header: String): Boolean;
begin
  Result := False;
  if Header = 'old' then
    MsgBox('This CHD image is an older CHD version. Make it again with a current chdman (createdvd), or choose the .iso.', mbError, MB_OK)
  else if Header <> '{#IsoBytes}:{#IsoSha1}' then
    MsgBox('This CHD image isn''t the USA version 1.01 disc (SCUS-97328): its contents differ (' + Header + ').' + #13#10#13#10 +
      'Make it from a fresh image of your disc with chdman createdvd, and choose it again.', mbError, MB_OK)
  else
    Result := True;
end;

function CheckIso(Path: String): Boolean;
var
  Size: Int64;
  Hash, Header: String;
begin
  Result := False;
  if not FileExists(Path) then
  begin
    MsgBox('Choose your disc image (.iso or .chd).', mbError, MB_OK);
    exit;
  end;
  if Pos('#', Path) > 0 then
  begin
    MsgBox('The game can''t read a path with # in it. Move or rename the image, then choose it again.', mbError, MB_OK);
    exit;
  end;
  Header := ChdHeader(Path);
  if Header <> '' then
  begin
    Result := CheckChd(Header);
    exit;
  end;
  if not FileSize64(Path, Size) or (Size <> {#IsoBytes}) then
  begin
    MsgBox('This isn''t the right disc image: it is ' + IntToStr(Size) + ' bytes, and the USA version 1.01 image (SCUS-97328) is {#IsoBytes} bytes.' + #13#10#13#10 +
      'Other versions and regions of Gran Turismo 4 don''t work with this port.', mbError, MB_OK);
    exit;
  end;
  CheckPage.Show;
  try
    CheckPage.Animate;
    Hash := IsoSha1Of(Path);
  finally
    CheckPage.Hide;
  end;
  if Hash = '' then
    Result := MsgBox('The image couldn''t be checked (certutil failed). Its size is right. Install with it anyway?', mbConfirmation, MB_YESNO) = IDYES
  else if Hash <> '{#IsoSha1}' then
    MsgBox('This image is the right size but its contents differ from the USA version 1.01 disc (SHA-1 ' + Hash + ', expected {#IsoSha1}).' + #13#10#13#10 +
      'It may be a modified or damaged dump. Make a fresh image of your disc and choose it again.', mbError, MB_OK)
  else
    Result := True;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  ResultCode: Integer;
begin
  Result := True;
  if CurPageID = IsoPage.ID then
    Result := CheckIso(IsoPage.Values[0])
  else if (CurPageID = wpReady) and not WebView2Installed then
  begin
    DownloadPage.Clear;
    DownloadPage.Add('https://go.microsoft.com/fwlink/p/?LinkId=2124703', 'MicrosoftEdgeWebview2Setup.exe', '');
    DownloadPage.Show;
    try
      try
        DownloadPage.Download;
        Exec(ExpandConstant('{tmp}\MicrosoftEdgeWebview2Setup.exe'), '/silent /install', '', SW_SHOW, ewWaitUntilTerminated, ResultCode);
      except
        MsgBox('WebView2 could not be downloaded: ' + GetExceptionMessage + #13#10#13#10 +
          'The game installs anyway. Get the "Evergreen" WebView2 runtime from https://developer.microsoft.com/microsoft-edge/webview2 to use the launcher.', mbError, MB_OK);
      end;
    finally
      DownloadPage.Hide;
    end;
  end;
end;

// gt4.ini beside gt4pc.exe: the disc line set (or added), everything else as it is.
procedure SetDisc(Ini, Disc: String);
var
  Lines: TArrayOfString;
  I, N: Integer;
  Key: String;
  Done: Boolean;
begin
  Done := False;
  if not LoadStringsFromFile(Ini, Lines) then
  begin
    SetArrayLength(Lines, 2);
    Lines[0] := '# Gran Turismo 4 (gt4pc) settings; the launcher edits this file.';
    Lines[1] := '';
  end;
  N := GetArrayLength(Lines);
  for I := 0 to N - 1 do
  begin
    Key := Lines[I];
    if Pos('#', Key) > 0 then
      Key := Copy(Key, 1, Pos('#', Key) - 1);
    if Pos('=', Key) > 0 then
      Key := Lowercase(Trim(Copy(Key, 1, Pos('=', Key) - 1)))
    else
      Key := '';
    if Key = 'disc' then
    begin
      Lines[I] := 'disc = ' + Disc;
      Done := True;
    end;
  end;
  if not Done then
  begin
    SetArrayLength(Lines, N + 1);
    Lines[N] := 'disc = ' + Disc;
  end;
  SaveStringsToUTF8FileWithoutBOM(Ini, Lines, False);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
  begin
    SetDisc(ExpandConstant('{app}\gt4.ini'), IsoPage.Values[0]);
    // what the updater compares a release with (gt4pc.exe's own version says the same)
    SaveStringToFile(ExpandConstant('{app}\version.txt'), '{#AppVersion}', False);
  end;
end;
