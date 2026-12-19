; Built by "build.bat package", which passes Version. Needs Inno Setup 6.
#define App "WallpaperCuttlefish"
#define Run "Software\Microsoft\Windows\CurrentVersion\Run"
#define Approved "Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run"

[Setup]
AppId={#App}
AppName={#App}
AppVersion={#Version}
AppPublisher=SalvaCB-git
AppPublisherURL=https://github.com/SalvaCB-git/{#App}
VersionInfoVersion={#Version}
DefaultDirName={autopf}\{#App}
PrivilegesRequired=lowest
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0.22621
DisableProgramGroupPage=yes
DisableReadyPage=yes
LicenseFile=..\LICENSE
SetupIconFile=..\src\app.ico
UninstallDisplayIcon={app}\{#App}.exe
WizardStyle=modern
SolidCompression=yes
OutputDir=..\dist
OutputBaseFilename={#App}-{#Version}-setup
; --exit closes the app
CloseApplications=no

[Languages]
Name: en; MessagesFile: compiler:Default.isl
Name: es; MessagesFile: compiler:Languages\Spanish.isl

[CustomMessages]
en.StillRunning=WallpaperCuttlefish could not be closed. Close it from its icon and try again.
es.StillRunning=No se ha podido cerrar WallpaperCuttlefish. Ciérralo desde su icono y vuelve a intentarlo.
en.DeleteLibrary=Delete your library too? These are the light copies that WallpaperCuttlefish made. Your original videos are not touched.
es.DeleteLibrary=¿Borrar también tu biblioteca? Son las copias ligeras que creó WallpaperCuttlefish. Tus vídeos originales no se tocan.

[Files]
Source: ..\bin\{#App}.exe; DestDir: {app}; Flags: ignoreversion
Source: ..\bin\{#App}.Player.exe; DestDir: {app}; Flags: ignoreversion
Source: ..\bin\{#App}.Settings.exe; DestDir: {app}; Flags: ignoreversion
Source: ..\LICENSE; DestDir: {app}; Flags: ignoreversion

[Icons]
Name: {autoprograms}\{#App}; Filename: {app}\{#App}.exe

[Registry]
; An update keeps the choice the user made in the settings window.
Root: HKCU; Subkey: {#Run}; ValueType: string; ValueName: {#App}; ValueData: """{app}\{#App}.exe"" --startup"; Check: FirstInstall
Root: HKCU; Subkey: {#Run}; ValueType: none; ValueName: {#App}; Flags: dontcreatekey uninsdeletevalue
Root: HKCU; Subkey: {#Approved}; ValueType: none; ValueName: {#App}; Flags: dontcreatekey uninsdeletevalue
Root: HKCU; Subkey: Software\{#App}; Flags: dontcreatekey uninsdeletekey

[Run]
Filename: {app}\{#App}.exe; Flags: nowait

[UninstallRun]
Filename: {app}\{#App}.exe; Parameters: --exit; RunOnceId: Exit

[Code]
function FirstInstall: Boolean;
begin
  Result := not RegKeyExists(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{#App}_is1');
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Code: Integer;
begin
  if FileExists(ExpandConstant('{app}\{#App}.exe')) then
    if not Exec(ExpandConstant('{app}\{#App}.exe'), '--exit', '', SW_HIDE, ewWaitUntilTerminated, Code) or (Code <> 0) then
      Result := CustomMessage('StillRunning');
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Data: String;
begin
  Data := ExpandConstant('{localappdata}\{#App}');
  if (CurUninstallStep = usPostUninstall) and DirExists(Data) then
    if SuppressibleMsgBox(CustomMessage('DeleteLibrary'), mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES then
      DelTree(Data, True, True, True);
end;
