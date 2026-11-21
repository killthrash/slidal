#ifndef AppVersion
  #error AppVersion must be supplied
#endif
#ifndef NativeVersion
  #error NativeVersion must be supplied
#endif
#ifndef StageDirectory
  #error StageDirectory must be supplied
#endif

[Setup]
AppId={{4999C6F9-2416-4B42-BF3C-0B5BAF781425}
AppName=Slidal
AppVersion={#AppVersion}
VersionInfoVersion={#NativeVersion}
VersionInfoTextVersion={#AppVersion}
AppPublisher=szaaamerik
AppPublisherURL=https://github.com/szaaamerik/slidal
AppSupportURL=https://github.com/szaaamerik/slidal/issues
AppUpdatesURL=https://github.com/szaaamerik/slidal/releases
DefaultDirName={localappdata}\Programs\Slidal
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\slidal.exe
SetupIconFile=..\..\resources\slidal.ico
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Files]
Source: "{#StageDirectory}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{userprograms}\Slidal"; Filename: "{app}\slidal.exe"

[Run]
Filename: "{app}\slidal.exe"; Description: "Open Slidal"; Flags: postinstall nowait skipifsilent

[Code]
const
  RunKey = 'Software\Microsoft\Windows\CurrentVersion\Run';
  StartupApprovedKey = 'Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run';
  ValueName = 'slidal';

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Command: String;
begin
  if CurUninstallStep = usPostUninstall then
    if RegQueryStringValue(HKCU, RunKey, ValueName, Command) then
      if CompareText(Command, ExpandConstant('"{app}\slidal.exe"')) = 0 then
        if RegDeleteValue(HKCU, RunKey, ValueName) then
          RegDeleteValue(HKCU, StartupApprovedKey, ValueName);
end;
