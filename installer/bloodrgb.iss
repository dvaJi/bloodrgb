; The installer. package.ps1 compiles it with the folder and the version to pack:
; ISCC /DStage=<folder> /DVersion=<x.y.z> /O<where> installer/bloodrgb.iss
;
; It installs for the current user only and needs no administrator.
#define Autostart "Software\Microsoft\Windows\CurrentVersion"

[Setup]
AppId={{6B5D5C0E-0C5B-4D7E-9A43-7B1D0D6F2A51}
AppName=bloodrgb
AppVersion={#Version}
AppVerName=bloodrgb {#Version}
AppPublisher=bloodrgb
AppPublisherURL=https://github.com/dvaJi/bloodrgb
AppSupportURL=https://github.com/dvaJi/bloodrgb/issues
VersionInfoVersion={#Version}
DefaultDirName={autopf}\bloodrgb
PrivilegesRequired=lowest
DisableProgramGroupPage=yes
DisableReadyPage=yes
LicenseFile={#Stage}\LICENSE
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
WizardStyle=modern dynamic
SetupIconFile=..\assets\bloodrgb.ico
UninstallDisplayIcon={app}\bloodrgb.exe
SetupMutex=bloodrgb-setup
CloseApplications=no
Compression=lzma2/max
SolidCompression=yes
OutputBaseFilename=bloodrgb-{#Version}-setup

[Tasks]
Name: desktop; Description: "Put an icon on the desktop"; Flags: unchecked

[Files]
Source: "{#Stage}\*"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\bloodrgb"; Filename: "{app}\bloodrgb.exe"
Name: "{autodesktop}\bloodrgb"; Filename: "{app}\bloodrgb.exe"; Tasks: desktop

[Run]
Filename: "{app}\bloodrgb.exe"; Description: "Open bloodrgb"; Flags: postinstall nowait skipifsilent

[Code]
// bloodrgb may be running in the tray: asks it to exit, as its own menu does, so it turns
// the lights off properly. False when it is still there after ten seconds.
function QuitBloodrgb: Boolean;
var
  Tray: HWND;
  I: Integer;
begin
  for I := 0 to 99 do begin
    Result := not CheckForMutexes('Local\bloodrgb-window');
    if Result then exit;
    if I mod 20 = 0 then begin
      Tray := FindWindowByClassName('BloodRgbTrayWnd');
      if Tray <> 0 then PostMessage(Tray, RegisterWindowMessage('bloodrgb.quit'), 0, 0);
    end;
    Sleep(100);
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  if not QuitBloodrgb then
    Result := 'bloodrgb is still running. Exit it from its tray icon, then try again.';
end;

function InitializeUninstall: Boolean;
begin
  Result := QuitBloodrgb;
  if not Result then
    SuppressibleMsgBox('bloodrgb is still running. Exit it from its tray icon, then try again.', mbError, MB_OK, IDOK);
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
var
  Command, Settings: String;
begin
  if Step <> usPostUninstall then exit;
  // "Start with Windows" is turned on inside bloodrgb. Another copy's entry stays.
  if RegQueryStringValue(HKCU, '{#Autostart}\Run', 'bloodrgb', Command)
    and (Pos(Lowercase(ExpandConstant('"{app}\bloodrgb.exe"')), Lowercase(Command)) = 1) then begin
    RegDeleteValue(HKCU, '{#Autostart}\Run', 'bloodrgb');
    RegDeleteValue(HKCU, '{#Autostart}\Explorer\StartupApproved\Run', 'bloodrgb');
  end;
  Settings := ExpandConstant('{localappdata}\bloodrgb');
  if DirExists(Settings) and (SuppressibleMsgBox('Delete your bloodrgb settings too, with the plugins and effects it copied?' + #13#10#13#10 + Settings,
    mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES) then
    DelTree(Settings, True, True, True);
end;
