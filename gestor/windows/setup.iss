; The installer: for one user, without an administrator, in one step. `empaquetar.ps1` gives the names.
[Setup]
AppId={#Id}
AppName={#Name}
AppVersion={#Version}
AppVerName={#Name} {#Version}
AppPublisher={#Name}
AppPublisherURL=https://github.com/ismaelosuna7824/sanguina
AppSupportURL=https://github.com/ismaelosuna7824/sanguina/issues
DefaultDirName={userpf}\{#Name}
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
DisableProgramGroupPage=yes
DisableDirPage=yes
DisableReadyPage=yes
SetupIconFile=logo.ico
UninstallDisplayIcon={app}\sanguina.exe
UninstallDisplayName={#Name}
WizardStyle=modern
Compression=lzma2/ultra64
SolidCompression=yes
; Ours run without a window that Windows could ask to close: they are asked below.
CloseApplications=no
ShowLanguageDialog=auto

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "es"; MessagesFile: "compiler:Languages\Spanish.isl"

[CustomMessages]
en.DeleteData=Also delete the wallpapers, settings and pictures that {#Name} keeps?%n%nWallpapers in your own folders stay where they are.
es.DeleteData=¿Eliminar también los fondos, ajustes e imágenes que {#Name} guarda?%n%nLos fondos que están en tus propias carpetas se quedan donde están.

[Files]
Source: "{#Source}\*"; DestDir: "{app}"; Flags: recursesubdirs ignoreversion

[InstallDelete]
; What an older version had and this one does not.
Type: filesandordirs; Name: "{app}\assets"

[Icons]
Name: "{userprograms}\{#Name}"; Filename: "{app}\sanguina.exe"; AppUserModelID: "{#Id}"

[Run]
Filename: "{app}\sanguina.exe"; Description: "{cm:LaunchProgram,{#Name}}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
Type: filesandordirs; Name: "{app}\assets"

[Code]
function DeleteAppContainerProfile(Name: String): Integer;
  external 'DeleteAppContainerProfile@userenv.dll stdcall delayload';

// Asks the one that runs to quit, and waits until its files are free.
procedure Quit;
var
  Code, I: Integer;
begin
  if not FileExists(ExpandConstant('{app}\sanguina.exe')) then exit;
  Exec(ExpandConstant('{app}\sanguina.exe'), '--salir', '', SW_HIDE, ewWaitUntilTerminated, Code);
  for I := 1 to 20 do begin
    if RenameFile(ExpandConstant('{app}\fondo.exe'), ExpandConstant('{app}\fondo.exe')) then exit;
    Sleep(100);
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Quit;
  Result := '';
end;

function InitializeUninstall: Boolean;
begin
  Quit;
  Result := True;
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
begin
  if Step <> usPostUninstall then exit;
  RegDeleteValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', '{#Name}');
  // The container of the process that runs the scripts of wallpapers.
  try
    DeleteAppContainerProfile('Sanguina.Scripts');
  except
  end;
  // What the browser keeps is of no use to anybody.
  DelTree(ExpandConstant('{localappdata}\{#Name}\pages'), True, True, True);
  DelTree(ExpandConstant('{localappdata}\{#Name}\webview'), True, True, True);
  if not DirExists(ExpandConstant('{localappdata}\{#Name}')) then exit;
  if SuppressibleMsgBox(CustomMessage('DeleteData'), mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES then
    DelTree(ExpandConstant('{localappdata}\{#Name}'), True, True, True);
end;
